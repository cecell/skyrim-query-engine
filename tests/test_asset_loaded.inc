// check-assets, database mode (src/asset_loaded.cpp): which problem files the game provably loads. A small load order built here
// (three plugins, loose files and one archive, one script) is built into a plugin and an assets database; every level is
// asserted with its `via` chain: a used placed object -> STAT -> mesh -> texture, an unused STAT, an override that changes MODL, a
// loose file that beats an archive copy, a GetFormFromFile literal and a computed one, a project -> character -> behaviour -> clip
// chain with ..\ , FaceGen / terrain / interface / DAR and OAR conventions. Then the command (skqe-w beside the tests): arguments,
// exit codes, tiers, --loaded, JSON, CSV, --build and the refusals. Included from tests/test_skqe.cpp after test_asset_refs.inc.
#include "asset_loaded.h"
#include "test_pex_fixture.inc"

namespace assetloaded {

namespace fs = std::filesystem;

inline std::string Sz(const std::string& s) {
    Bytes b;
    b.u32(static_cast<uint32_t>(s.size())).raw(s.data(), s.size());
    return std::string(b.b.begin(), b.b.end());
}

// A Skyrim NIF: a node, optionally a NiTriStrips shape (Skyrim LE's geometry), and a texture set naming `textures`.
inline std::string LoadedNif(const std::vector<std::string>& textures, bool le, bool se = false, bool skinned = false) {
    Bytes set;
    set.u32(static_cast<uint32_t>(textures.size()));
    for (const auto& t : textures) {
        const std::string z = Sz(t);
        set.raw(z.data(), z.size());
    }
    std::vector<Bytes> bodies = {Bytes().u32(0)};
    std::vector<std::string> types = {"NiNode"};
    std::vector<uint16_t> kinds = {0};
    if (le) {
        types.push_back("NiTriStrips");
        bodies.push_back(Bytes().u32(0));
        kinds.push_back(static_cast<uint16_t>(types.size() - 1));
    }
    if (skinned) {  // a skinned NiTriShape: the layout AS-NIF-004 is about (the header says so; the file's version stays "both")
        for (const char* t : {"NiTriShape", "NiSkinInstance"}) {
            types.push_back(t);
            bodies.push_back(Bytes().u32(0));
            kinds.push_back(static_cast<uint16_t>(types.size() - 1));
        }
    }
    if (se) {  // an SE shape: the header calls the mesh "se"
        types.push_back("BSTriShape");
        bodies.push_back(Bytes().u32(0).u32(0));
        kinds.push_back(static_cast<uint16_t>(types.size() - 1));
    }
    if (!textures.empty()) {
        types.push_back("BSShaderTextureSet");
        bodies.push_back(set);
        kinds.push_back(static_cast<uint16_t>(types.size() - 1));
    }
    Bytes b;
    const char* line = "Gamebryo File Format, Version 20.2.0.7\n";
    b.raw(line, strlen(line));
    b.u32(0x14020007).u8(1).u32(12).u32(static_cast<uint32_t>(bodies.size())).u32(le ? 83 : 100);
    for (const char* a : {"a", "p", "e"}) b.u8(1).raw(a, 1);
    b.u16(static_cast<uint16_t>(types.size()));
    for (const auto& t : types) {
        const std::string z = Sz(t);
        b.raw(z.data(), z.size());
    }
    for (uint16_t k : kinds) b.u16(k);
    for (const auto& body : bodies) b.u32(static_cast<uint32_t>(body.b.size()));
    b.u32(0).u32(0).u32(0);
    for (const auto& body : bodies) b.add(body);
    return std::string(b.b.begin(), b.b.end());
}

// A texture whose file ends inside its largest image (AS-DDS-002, tier 3): the header is good.
inline std::string DdsCut() {
    std::string d = Dds(64, 64);
    d.resize(128 + 100);
    return d;
}

// The smallest 32-bit (Skyrim LE) packfile the reader recognises.
inline std::string Hkx32() {
    std::string b(0x70, '\0');
    auto put = [&](size_t at, uint32_t v) { memcpy(&b[at], &v, 4); };
    put(0, 0x57E0E057);
    put(4, 0x10C0C010);
    put(12, 8);
    b[16] = 4;
    b[17] = 1;
    put(20, 1);
    memcpy(&b[40], "hk_2010.2.0-r1", 14);
    put(0x40 + 20, 0x70);
    return b;
}

// The compiled test scripts (tests/test_pex_fixture.inc).
using pexfx::CallArg;
using pexfx::N;
using pexfx::S;
using pexfx::ScriptOf;
using pexfx::StaticCall;
using pexfx::V;
using pexfx::Assign;
using pexfx::Call;
using pexfx::Fn;
using pexfx::ScriptWith;

// The lookups of the plain script: a literal, a literal for a form that is also placed, a computed id of Dyn.esp.
inline std::string FetchScript(const char* name) {
    return ScriptOf(name, {{"Game", "GetFormFromFile", {N(0x803), S("Used.esp")}},
                           {"Game", "GetFormFromFile", {N(0x807), S("Used.esp")}},
                           {"Game", "GetFormFromFile", {V("::temp1"), S("Dyn.esp")}}});
}

inline Bytes Stat(uint32_t id, const char* edid, const char* model) {
    return Rec("STAT", id, Sub("EDID", Zstring(edid)).add(Sub("MODL", Zstring(model))));
}
inline Bytes Placed(const char* type, uint32_t id, uint32_t base, uint32_t flags = 0) {
    return Rec(type, id, Sub("NAME", Bytes().u32(base)).add(Sub("DATA", Bytes().f32(1).f32(2).f32(3).f32(0).f32(0).f32(0))), flags);
}
inline std::string Label(uint32_t v) { return std::string(reinterpret_cast<const char*>(&v), 4); }

struct Found {
    std::string id, level, via, file, entry;
    int tier = 0;
    int64_t records = 0;
};

inline std::string DetailOf(const skqe::assets::LoadedReport& rep, const std::string& path, const char* id) {
    for (const auto& f : rep.findings)
        if (f.path == path && std::string(f.rule->id) == id) return f.detail;
    return "MISSING";
}

// "path id" -> the finding.
inline std::map<std::string, Found> Index(const skqe::assets::LoadedReport& rep) {
    std::map<std::string, Found> m;
    for (const auto& f : rep.findings) m[f.path + " " + f.rule->id] = {f.rule->id, skqe::assets::LoadedName(f.loaded), f.via, f.file, f.entry, f.tier, f.records};
    return m;
}

inline bool Has(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

struct World {
    fs::path dir;
    std::wstring root, data, pluginDb, assetsDb;
};

// The fixture: plugins, files, databases.
inline bool Build(World* w, const char* name, bool skipAssetRefs = false) {
    w->dir = tfs::temp_directory_path() / (std::string("skqe_tests_loaded_") + name + "_" + std::to_string(skqe::platform::ProcessId()));
    std::error_code ec;
    tfs::remove_all(w->dir, ec);
    tfs::create_directories(w->dir / "Data");
    w->root = w->dir.wstring() + L"\\";
    w->data = w->root + L"Data\\";
    auto mesh = [&](const char* rel, std::vector<std::string> tex, bool le = false) {
        WriteFile(w->data + L"meshes\\" + skqe::platform::FromUtf8(rel), LoadedNif(tex, le));
    };
    auto tex = [&](const char* rel, const std::string& bytes) { WriteFile(w->data + L"textures\\" + skqe::platform::FromUtf8(rel), bytes); };

    // Used.esp
    Bytes used = Header({});
    Bytes stats = Stat(0x800, "UsedStat", "ref\\used.nif");
    stats.add(Stat(0x801, "UnusedStat", "ref\\unusedstat.nif"));
    stats.add(Stat(0x802, "OverStat", "ref\\orig.nif"));
    stats.add(Stat(0x803, "ScriptStat", "ref\\scriptstat.nif"));
    stats.add(Stat(0x804, "LoadStat", "ref\\loadstat.nif"));
    stats.add(Stat(0x805, "DeletedRefStat", "ref\\deletedref.nif"));
    stats.add(Stat(0x806, "DisabledRefStat", "ref\\disabledref.nif"));
    stats.add(Stat(0x807, "BothStat", "ref\\bothstat.nif"));
    // the script roots: GetForm with a load order byte, a name two forms share (a quest / keyword and a static), a lookup of any type,
    // a form only a loose script that computes its plugin names
    stats.add(Stat(0x808, "LoadByteStat", "ref\\lbstat.nif"));
    stats.add(Stat(0x809, "SharedName", "ref\\sharedstat.nif"));
    stats.add(Stat(0x80A, "LooseStat", "ref\\loosestat.nif"));
    stats.add(Stat(0x80B, "AnyStat", "ref\\anystat.nif"));
    stats.add(Stat(0x80C, "SharedKw", "ref\\sharedkw.nif"));
    used.add(Group("STAT", 0, stats));
    {
        // ACTIs whose VMAD attaches the Game.GetForm test scripts: a placed one (its scripts are proven loaded), one nothing places, and one
        // Over.esp overrides without the script.
        Bytes actis = Rec("ACTI", 0x8A0, Sub("EDID", Zstring("GfActi")).add(Sub("VMAD", assetrefs::Vmad({"GfLit", "GfChild", "GfArch"}))));
        actis.add(Rec("ACTI", 0x8A1, Sub("EDID", Zstring("GfUnusedActi")).add(Sub("VMAD", assetrefs::Vmad({"GfUnused"})))));
        actis.add(Rec("ACTI", 0x8A2, Sub("EDID", Zstring("GfOverActi")).add(Sub("VMAD", assetrefs::Vmad({"GfOver"})))));
        used.add(Group("ACTI", 0, actis));
    }
    used.add(Group("QUST", 0, Rec("QUST", 0x870, Sub("EDID", Zstring("SharedName")))));
    used.add(Group("KYWD", 0, Rec("KYWD", 0x872, Sub("EDID", Zstring("SharedKw")))));
    Bytes kids = Placed("REFR", 0x811, 0x800);
    kids.add(Placed("REFR", 0x812, 0x802));
    kids.add(Placed("ACHR", 0x813, 0x820));
    kids.add(Placed("REFR", 0x814, 0x805, 0x20));    // deleted: no root
    kids.add(Placed("REFR", 0x815, 0x806, 0x800));   // initially disabled: still placed
    kids.add(Placed("REFR", 0x816, 0x807));          // placed, and a script fetches it too
    kids.add(Placed("REFR", 0x817, 0x8A0));          // an ACTI whose scripts call Game.GetForm
    const std::string cl = Label(0x810);
    Bytes cell = Rec("CELL", 0x810, Sub("EDID", Zstring("UsedCell")).add(Sub("DATA", Bytes().u16(1))));
    cell.add(Group(cl.c_str(), 6, Group(cl.c_str(), 9, kids)));
    used.add(Group("CELL", 0, Group("\0\0\0\0", 2, Group("\0\0\0\0", 3, cell))));
    used.add(Group("NPC_", 0, Rec("NPC_", 0x820, Sub("EDID", Zstring("UsedNpc"))).add(Rec("NPC_", 0x821, Sub("EDID", Zstring("UnusedNpc"))))));
    used.add(Group("WRLD", 0, Rec("WRLD", 0x840, Sub("EDID", Zstring("TestWorld")))));
    used.add(Group("IDLE", 0, Rec("IDLE", 0x850, Sub("EDID", Zstring("XIdle")).add(Sub("DNAM", Zstring("Actors\\X\\XProject.hkx"))))));
    used.add(Group("LSCR", 0, Rec("LSCR", 0x860, Sub("EDID", Zstring("Loading")).add(Sub("NNAM", Bytes().u32(0x804))))));
    Bytes heads = Rec("HDPT", 0x830, Sub("EDID", Zstring("PlayableHead")).add(Sub("DATA", Bytes().u8(1))).add(Sub("MODL", Zstring("ref\\headplay.nif"))));
    heads.add(Rec("HDPT", 0x831, Sub("EDID", Zstring("HiddenHead")).add(Sub("DATA", Bytes().u8(0))).add(Sub("MODL", Zstring("ref\\headno.nif")))));
    used.add(Group("HDPT", 0, heads));
    const std::string dl = Label(0x900);
    used.add(Group("DIAL", 0, Rec("DIAL", 0x900, Sub("EDID", Zstring("Talk"))).add(Group(dl.c_str(), 7, Rec("INFO", 0x901, Sub("ENAM", Bytes().u16(0).u16(0)))))));
    WriteFile(w->data + L"Used.esp", std::string(used.b.begin(), used.b.end()));
    // Over.esp: overrides OverStat's model.
    Bytes over = Header({"Used.esp"});
    over.add(Group("STAT", 0, Stat(0x00000802, "OverStat", "ref\\other.nif")));
    over.add(Group("ACTI", 0, Rec("ACTI", 0x000008A2, Sub("EDID", Zstring("GfOverActi")))));  // (no VMAD: GfOver is no longer attached)
    WriteFile(w->data + L"Over.esp", std::string(over.b.begin(), over.b.end()));
    // Dyn.esp: its forms may be fetched by a script that computes the id.
    Bytes dyn = Header({});
    dyn.add(Group("STAT", 0, Stat(0x800, "DynStat", "ref\\dynstat.nif")));
    WriteFile(w->data + L"Dyn.esp", std::string(dyn.b.begin(), dyn.b.end()));
    // Light.esl (a light plugin: 12-bit object IDs) and Own.esp (its archive holds a script that computes its plugin).
    {
        Bytes hedr;
        hedr.f32(1.71f).u32(1).u32(0x801);
        Bytes light = Rec("TES4", 0, Sub("HEDR", hedr), 0x200);
        Bytes lstats = Stat(0x801, "LightStat", "ref\\lightstat.nif");
        lstats.add(Stat(0x802, "LightMaskStat", "ref\\lightmask.nif"));
        lstats.add(Stat(0x803, "NoGetFormStat", "ref\\nogetform.nif"));  // only a Game.GetForm names it (0x80000000 or above: None)
        light.add(Group("STAT", 0, lstats));
        WriteFile(w->data + L"Light.esl", std::string(light.b.begin(), light.b.end()));
        Bytes own = Header({});
        Bytes ostats = Stat(0x800, "OwnStat", "ref\\ownstat.nif");
        ostats.add(Stat(0x801, "OwnOther", "ref\\ownother.nif"));
        own.add(Group("STAT", 0, ostats));
        WriteFile(w->data + L"Own.esp", std::string(own.b.begin(), own.b.end()));
    }
    WriteFile(w->root + L"plugins.txt", "*Used.esp\r\n*Over.esp\r\n*Dyn.esp\r\n*Light.esl\r\n*Own.esp\r\n");

    // Meshes and their textures (every texture is broken: DDS-002, tier 3).
    mesh("ref\\used.nif", {"ref\\used_d.dds", "ref\\inbsa_d.dds", "ref\\shadow_d.dds"});
    mesh("ref\\unusedstat.nif", {"ref\\unusedstat_d.dds"});
    mesh("ref\\orig.nif", {"ref\\orig_d.dds"});
    mesh("ref\\other.nif", {"ref\\other_d.dds"});
    mesh("ref\\scriptstat.nif", {"ref\\scriptstat_d.dds"});
    mesh("ref\\loadstat.nif", {"ref\\loadstat_d.dds"});
    mesh("ref\\deletedref.nif", {"ref\\deletedref_d.dds"});
    mesh("ref\\disabledref.nif", {"ref\\disabledref_d.dds"});
    mesh("ref\\dynstat.nif", {"ref\\dynstat_d.dds"});
    mesh("ref\\bothstat.nif", {"ref\\bothstat_d.dds"});
    for (const char* t : {"lbstat", "sharedstat", "loosestat", "anystat", "sharedkw", "lightstat", "lightmask", "nogetform", "ownstat", "ownother"}) {
        mesh((std::string("ref\\") + t + ".nif").c_str(), {std::string("ref\\") + t + "_d.dds"});
        tex((std::string("ref\\") + t + "_d.dds").c_str(), DdsCut());
    }
    mesh("ref\\headplay.nif", {"ref\\headplay_d.dds"});
    mesh("ref\\headno.nif", {"ref\\headno_d.dds"});
    mesh("ref\\orphan.nif", {}, true);  // LE geometry, named by nothing
    for (const char* t : {"used", "unusedstat", "orig", "scriptstat", "loadstat", "deletedref", "disabledref", "dynstat", "headplay", "headno", "bothstat"})
        tex((std::string("ref\\") + t + "_d.dds").c_str(), DdsCut());
    tex("ref\\other_d.dds", Dds(64, 64));
    tex("ref\\shadow_d.dds", Dds(64, 64));  // the loose copy beats the archive's broken one
    WriteFile(w->data + L"Used.bsa", Bsa("textures\\ref", {{"inbsa_d.dds", DdsCut()}, {"shadow_d.dds", DdsCut()}}));
    // The conventions.
    const std::string facegen = "meshes\\actors\\character\\facegendata\\facegeom\\Used.esp\\";
    WriteFile(w->data + skqe::platform::FromUtf8(facegen + "00000820.nif"), LoadedNif({}, true));
    WriteFile(w->data + skqe::platform::FromUtf8(facegen + "00000821.nif"), LoadedNif({}, true));
    tex("terrain\\testworld\\testworld.4.0.0.dds", DdsCut());
    tex("terrain\\otherworld\\otherworld.4.0.0.dds", DdsCut());
    tex("interface\\ref\\panel.dds", DdsCut());
    WriteFile(w->data + L"sound\\voice\\Used.esp\\femaleeven\\talk_talk_00000901_1.fuz", "x");
    // The Havok chain: IDLE.DNAM -> project -> character -> behaviour -> clip (..\ in a character's animation list).
    {
        assetrefs::HkxPack project;
        project.objects = {{0, "hkbProjectData"}, {64, "hkbProjectStringData"}};
        project.strings(64 + 48, 400, 440, {"Characters\\XCharacter.hkx"});
        assetrefs::HkxPack character;
        character.objects = {{0, "hkbCharacterStringData"}};
        character.strings(48, 300, 320, {"Animations\\Walk.hkx", "..\\..\\shared\\Wave.HKX"});
        character.name(168, 520, "Character Assets\\skeleton.HKX");
        character.name(176, 560, "Character Assets\\skeleton.HKX");
        character.name(184, 600, "Behaviors\\XBehavior.hkx");
        assetrefs::HkxPack behavior;
        behavior.objects = {{0, "hkbBehaviorReferenceGenerator"}, {160, "BGSGamebryoSequenceGenerator"}, {320, "hkbClipGenerator"}};
        behavior.name(72, 500, "Behaviors\\Other.hkx");
        behavior.name(160 + 72, 540, "Idle\\Pose.kf");
        behavior.name(320 + 72, 580, "Animations\\Clip.hkx");
        behavior.need(700);
        WriteFile(w->data + L"meshes\\actors\\x\\xproject.hkx", project.Build());
        WriteFile(w->data + L"meshes\\actors\\x\\characters\\xcharacter.hkx", character.Build());
        WriteFile(w->data + L"meshes\\actors\\x\\behaviors\\xbehavior.hkx", behavior.Build());
        WriteFile(w->data + L"meshes\\actors\\x\\behaviors\\other.hkx", "not a packfile");
        WriteFile(w->data + L"meshes\\actors\\x\\animations\\clip.hkx", Hkx32());
        WriteFile(w->data + L"meshes\\shared\\wave.hkx", "not a packfile");
        WriteFile(w->data + L"meshes\\actors\\z\\orphan.hkx", Hkx32());
        WriteFile(w->data + L"meshes\\actors\\character\\animations\\dynamicanimationreplacer\\_customconditions\\1\\a.hkx", Hkx32());
        WriteFile(w->data + L"meshes\\actors\\character\\animations\\openanimationreplacer\\mymod\\b.hkx", "not a packfile");
    }
    WriteFile(w->data + L"scripts\\fixer.pex", FetchScript("Fixer"));
    // A skinned mesh in an archive that a loose copy beats: the copy does not win, but the file mode would report it
    WriteFile(w->data + L"meshes\\ref\\skinshadow.nif", LoadedNif({}, false));
    WriteFile(w->data + L"Over.bsa", Bsa("meshes\\ref", {{"skinshadow.nif", LoadedNif({}, false, false, true)}}));
    {
        const std::string whole = FetchScript("BadCalls");  // a script whose header reads and whose body does not (the Papyrus reader refuses it)
        WriteFile(w->data + L"scripts\\badcalls.pex", whole.substr(0, whole.size() - 4));
    }
    WriteFile(w->data + L"scripts\\fixer2.pex", FetchScript("Fixer2"));  // the same lookups again: the counts are of distinct forms
    // A mesh whose header reads and whose body is cut off (build-assets: files.error "nif body: truncated"), and a Havok tagfile:
    // nothing names them, so no filter shows them by default, yet every run must find them the same way.
    {
        std::string cut = LoadedNif({}, false, true);
        cut.resize(cut.size() - 3);
        WriteFile(w->data + L"meshes\\ref\\truncbody.nif", cut);
        std::string tag(16, '\0');
        const uint32_t m1 = 0xCAB00D1E, m2 = 0xD011FACE;
        memcpy(&tag[0], &m1, 4);
        memcpy(&tag[4], &m2, 4);
        WriteFile(w->data + L"meshes\\actors\\z\\tagfile.hkx", tag);
    }

    w->pluginDb = w->root + L"1_plugin.db";
    w->assetsDb = w->root + L"1_assets.db";
    std::string err;
    BuildOptions o;
    o.out = w->pluginDb;
    o.data = w->data;
    o.loadOrderFile = w->root + L"plugins.txt";
    o.quiet = true;
    if (skipAssetRefs) o.skip = {"asset_refs"};
    o.stamp = "2026-01-01_000000";
    CHECK(BuildDb(o, &err) == 0);
    // The scripts that need the load order bytes (the plugin database says them): GetForm / GetFormEx with the byte, a light plugin
    // with the 0xFE slot, a 12-bit object id with junk above it, EditorID lookups (the callee in any spelling), a script that computes
    // its plugin: one loose (its mod is unknown), one in Own.bsa (the mod is Own.esp).
    {
        sqlite3* h = nullptr;
        int64_t usedByte = -1, lightSlot = -1;
        CHECK(skqe::SqliteOpen16(w->pluginDb, &h) == SQLITE_OK);
        if (h) {
            sqlite3_stmt* st = nullptr;
            CHECK(sqlite3_prepare_v2(h, "SELECT lower(name), mod_index FROM plugins", -1, &st, nullptr) == SQLITE_OK);
            while (st && sqlite3_step(st) == SQLITE_ROW) {
                const std::string n = reinterpret_cast<const char*>(sqlite3_column_text(st, 0));
                if (n == "used.esp") usedByte = sqlite3_column_int64(st, 1);
                if (n == "light.esl") lightSlot = sqlite3_column_int64(st, 1);
            }
            sqlite3_finalize(st);
            sqlite3_close(h);
        }
        CHECK(usedByte >= 0 && lightSlot >= 0);
        WriteFile(w->data + L"scripts\\fixer3.pex",
                  ScriptOf("Fixer3", {{"Game", "GetForm", {N(static_cast<uint32_t>(usedByte) << 24 | 0x808)}},
                                      {"Game", "GetFormEx", {N(0xFE000000u | static_cast<uint32_t>(lightSlot) << 12 | 0x801)}},
                                      {"Game", "GetFormFromFile", {N(0x00AB5802), S("Light.esl")}},
                                      {"Game", "GetForm", {N(0xFE000000u | static_cast<uint32_t>(lightSlot) << 12 | 0x803)}},
                                      {"quest", "getQuest", {S("sharedname")}},
                                      {"keyword", "getkeyword", {S("SharedKw")}},
                                      {"Game", "GetFormFromEditorID", {S("AnyStat")}}}));
        WriteFile(w->data + L"scripts\\loose.pex", ScriptOf("Loose", {{"Game", "GetFormFromFile", {N(0x80A), V("::pl")}}}));
        // The Game.GetForm / GetFormEx scripts (AS-PEX-*). GfLit has every kind of call (three of each rule); GfChild extends GfParent; GfArch
        // is in Own.bsa; GfShadow is in Own.bsa too, with a loose copy that beats it (and has no such call).
        WriteFile(w->data + L"scripts\\gflit.pex",
                  ScriptWith("GfLit", {{"::MyId_var", 0x0C00ABCD}, {"myId", 0x0D00ABCD}},
                             {{"OnInit", {Call({"Game", "GetForm", {N(0x00001234)}}),
                                          Call({"Game", "GetForm", {N(0x04001234)}}),
                                          Call({"Game", "GetFormEx", {N(0x00000F00)}}),
                                          Call({"Game", "GetForm", {N(0x05001234)}}),
                                          Call({"Game", "GetForm", {N(0xFD001234)}}),
                                          Call({"Game", "GetFormEx", {N(0xFE005801u)}}),
                                          Call({"Game", "GetForm", {V("::x")}}),
                                          Call({"Game", "GetFormEx", {V("::y")}}),
                                          Call({"Game", "GetFormFromFile", {N(0x05001234), S("Used.esp")}}),  // not a GetForm: AS-PEX-* ignore it
                                          Call({"MyLib", "GetForm", {N(0x05001234)}}),                        // nor a GetForm of another class
                                          Assign("::id", N(0x0B00ABCD)),
                                          Call({"Game", "GetForm", {V("::id")}}),        // propagated
                                          Call({"Game", "GetForm", {V("::MyId_var")}}),  // an auto property's default
                                          Call({"Game", "GetForm", {V("myId")}})}}}));   // a script variable's initial value
        WriteFile(w->data + L"scripts\\gfchild.pex", ScriptOf("GfChild", {{"Game", "GetForm", {N(0x07001234)}}}, "GfParent"));
        WriteFile(w->data + L"scripts\\gfparent.pex", ScriptOf("GfParent", {{"Game", "GetFormEx", {V("::z")}}}));
        WriteFile(w->data + L"scripts\\gfunused.pex", ScriptOf("GfUnused", {{"Game", "GetForm", {N(0x06000800)}}}));
        WriteFile(w->data + L"scripts\\gfover.pex", ScriptOf("GfOver", {{"Game", "GetForm", {V("::o")}}}));
        WriteFile(w->data + L"scripts\\gflone.pex", ScriptOf("GfLone", {{"Game", "GetForm", {N(0x08000800)}}}));
        WriteFile(w->data + L"scripts\\gfshadow.pex", ScriptOf("GfShadow", {{"Debug", "Trace", {S("no form lookup here")}}}));
        WriteFile(w->data + L"Own.bsa", Bsa("scripts", {{"ownscript.pex", ScriptOf("OwnScript", {{"Game", "GetFormFromFile", {N(0x800), V("::pl")}}})},
                                                        {"gfarch.pex", ScriptOf("GfArch", {{"Game", "GetForm", {N(0x09001234)}}})},
                                                        {"gfshadow.pex", ScriptOf("GfShadow", {{"Game", "GetForm", {N(0x0A001234)}}})}}));
    }
    AssetOptions a;
    a.out = w->assetsDb;
    a.data = w->data;
    a.loadOrderFile = w->root + L"plugins.txt";
    a.quiet = true;
    a.stamp = "2026-01-01_000000";
    CHECK(BuildAssets(a, &err) == 0);
    return true;
}

// The levels, with every tier and every level asked for.
inline void RunLevels(const World& w) {
    skqe::assets::LoadedOptions opt;
    opt.pluginDb = w.pluginDb;
    opt.assetsDb = w.assetsDb;
    opt.tiers = skqe::checks::kDefaultTiers | skqe::checks::TierBit(1);
    opt.show = skqe::assets::LoadedFilter::All;
    skqe::assets::LoadedReport rep;
    std::string err;
    CHECK(skqe::assets::CheckAssetsLoaded(opt, &rep, &err));
    if (!err.empty()) fprintf(stderr, "loaded: %s\n", err.c_str());
    const auto m = Index(rep);
    auto level = [&](const char* path, const char* id) -> std::string {
        auto it = m.find(std::string(path) + " " + id);
        return it == m.end() ? "MISSING" : it->second.level;
    };
    auto via = [&](const char* path, const char* id) -> std::string {
        auto it = m.find(std::string(path) + " " + id);
        return it == m.end() ? "" : it->second.via;
    };
    for (const auto& kv : m)
        if (getenv("SKQE_TEST_TRACE")) fprintf(stderr, "  %s -> %s | %s\n", kv.first.c_str(), kv.second.level.c_str(), kv.second.via.c_str());
    // a used placed object -> STAT -> mesh -> texture
    CHECK(level("textures\\ref\\used_d.dds", "AS-DDS-002") == "proven");
    {
        const std::string v = via("textures\\ref\\used_d.dds", "AS-DDS-002");
        CHECK(v == "REFR Used.esp:000811 -> STAT Used.esp:000800 (UsedStat) MODL -> meshes\\ref\\used.nif -> textures\\ref\\used_d.dds");
        CHECK(m.at("textures\\ref\\used_d.dds AS-DDS-002").records == 1 && m.at("textures\\ref\\used_d.dds AS-DDS-002").tier == 3);
    }
    // in an archive: the entry and the archive are named
    CHECK(level("textures\\ref\\inbsa_d.dds", "AS-DDS-002") == "proven");
    if (m.count("textures\\ref\\inbsa_d.dds AS-DDS-002")) {
        const Found& f = m.at("textures\\ref\\inbsa_d.dds AS-DDS-002");
        CHECK(Has(f.file, "used.bsa") && f.entry == "textures\\ref\\inbsa_d.dds");
    }
    // a loose file beats the archive copy: the archive's broken copy does not win
    CHECK(level("textures\\ref\\shadow_d.dds", "AS-DDS-002") == "not-winner");
    // an unused STAT
    CHECK(level("textures\\ref\\unusedstat_d.dds", "AS-DDS-002") == "unused-records");
    CHECK(Has(via("textures\\ref\\unusedstat_d.dds", "AS-DDS-002"), "unused STAT Used.esp:000801 (UnusedStat) MODL -> meshes\\ref\\unusedstat.nif"));
    CHECK(m.at("textures\\ref\\unusedstat_d.dds AS-DDS-002").tier == 1);  // not proven: tier 1
    // an override that changes MODL: the old mesh is named only by the version that lost; the new one is clean
    CHECK(level("textures\\ref\\orig_d.dds", "AS-DDS-002") == "overridden-only");
    CHECK(Has(via("textures\\ref\\orig_d.dds", "AS-DDS-002"), "overridden: STAT Used.esp:000802 (OverStat), the version in Used.esp is overridden by Over.esp"));
    CHECK(level("textures\\ref\\other_d.dds", "AS-DDS-002") == "MISSING");  // (it is a good texture)
    // deleted and initially disabled placed references
    CHECK(level("textures\\ref\\deletedref_d.dds", "AS-DDS-002") == "unused-records");
    CHECK(level("textures\\ref\\disabledref_d.dds", "AS-DDS-002") == "proven");
    // a root type (LSCR), a playable head part, one that is not
    CHECK(level("textures\\ref\\loadstat_d.dds", "AS-DDS-002") == "proven");
    CHECK(Has(via("textures\\ref\\loadstat_d.dds", "AS-DDS-002"), "LSCR Used.esp:000860 (Loading) -> STAT Used.esp:000804 (LoadStat) MODL"));
    CHECK(level("textures\\ref\\headplay_d.dds", "AS-DDS-002") == "proven");
    CHECK(level("textures\\ref\\headno_d.dds", "AS-DDS-002") == "unused-records");
    // scripts: a literal GetFormFromFile fetches ScriptStat; a computed id of Dyn.esp may fetch any of its forms
    CHECK(level("textures\\ref\\scriptstat_d.dds", "AS-DDS-002") == "proven");
    CHECK(Has(via("textures\\ref\\scriptstat_d.dds", "AS-DDS-002"), "(Game.GetFormFromFile in OnInit) fetches it by number -> STAT Used.esp:000803 (ScriptStat) MODL"));
    CHECK(Has(via("textures\\ref\\scriptstat_d.dds", "AS-DDS-002"), "script scripts\\fixer"));
    // a form that is placed and also fetched by a script: the placement is the chain, not the script
    CHECK(level("textures\\ref\\bothstat_d.dds", "AS-DDS-002") == "proven");
    CHECK(via("textures\\ref\\bothstat_d.dds", "AS-DDS-002") == "REFR Used.esp:000816 -> STAT Used.esp:000807 (BothStat) MODL -> meshes\\ref\\bothstat.nif -> textures\\ref\\bothstat_d.dds");
    // a mesh whose body is cut off is AS-NIF-002 whatever the filter, with the file mode's own detail
    {
        const std::string path = "meshes\\ref\\truncbody.nif";
        CHECK(level(path.c_str(), "AS-NIF-002") == "unreferenced");
        std::string bytes = LoadedNif({}, false, true);  // (the fixture's bytes: the same recipe as in Build)
        bytes.resize(bytes.size() - 3);
        const auto probs = skqe::assets::CheckAsset("nif", reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size(), bytes.size(), path);
        CHECK(probs.size() == 1 && std::string(probs[0].rule->id) == "AS-NIF-002" && Has(probs[0].detail, "blocks: truncated"));
        auto it = m.find(path + " AS-NIF-002");
        CHECK(it != m.end() && !probs.empty());
        if (it != m.end() && !probs.empty()) CHECK(rep.findings.size() > 0 && Has(DetailOf(rep, path, "AS-NIF-002"), probs[0].detail));
    }
    // a copy that loses is judged like the file mode judges it (a skinned NiTriShape needs the file read)
    CHECK(level("meshes\\ref\\skinshadow.nif", "AS-NIF-004") == "not-winner");
    CHECK(level("meshes\\actors\\z\\tagfile.hkx", "AS-HKX-003") == "unreferenced" && level("meshes\\actors\\z\\tagfile.hkx", "AS-HKX-002") == "MISSING");
    CHECK(level("textures\\ref\\dynstat_d.dds", "AS-DDS-002") == "possible-script");
    CHECK(Has(via("textures\\ref\\dynstat_d.dds", "AS-DDS-002"), "takes a computed id of Dyn.esp -> STAT Dyn.esp:000800 (DynStat) MODL"));
    // GetForm / GetFormEx: the load order byte names the plugin (Used.esp's byte; a light plugin's 0xFE slot)
    CHECK(level("textures\\ref\\lbstat_d.dds", "AS-DDS-002") == "proven");
    CHECK(Has(via("textures\\ref\\lbstat_d.dds", "AS-DDS-002"), "(Game.GetForm in OnInit) fetches it by load order number -> STAT Used.esp:000808 (LoadByteStat) MODL -> meshes\\ref\\lbstat.nif"));
    CHECK(level("textures\\ref\\lightstat_d.dds", "AS-DDS-002") == "proven");
    CHECK(Has(via("textures\\ref\\lightstat_d.dds", "AS-DDS-002"), "(Game.GetFormEx in OnInit) fetches it by load order number -> STAT Light.esl:000801 (LightStat) MODL"));
    // the same kind of id through Game.GetForm (0x80000000 or above) returns None at run time: it roots nothing
    CHECK(level("textures\\ref\\nogetform_d.dds", "AS-DDS-002") == "unused-records");
    CHECK(Has(via("textures\\ref\\nogetform_d.dds", "AS-DDS-002"), "unused STAT Light.esl:000803 (NoGetFormStat)"));
    // a light plugin keeps 12 bits of the id a script names (0x00AB5802 is Light.esl:000802)
    CHECK(level("textures\\ref\\lightmask_d.dds", "AS-DDS-002") == "proven");
    CHECK(Has(via("textures\\ref\\lightmask_d.dds", "AS-DDS-002"), "(Game.GetFormFromFile in OnInit) fetches it by number -> STAT Light.esl:000802 (LightMaskStat) MODL"));
    // EditorID lookups: the callee in any spelling, Quest.GetQuest / Keyword.GetKeyword only find their own type (the static of the same
    // name stays unrooted), any other lookup finds any type
    CHECK(level("textures\\ref\\sharedstat_d.dds", "AS-DDS-002") == "unused-records");
    CHECK(level("textures\\ref\\sharedkw_d.dds", "AS-DDS-002") == "unused-records");
    CHECK(level("textures\\ref\\anystat_d.dds", "AS-DDS-002") == "proven");
    CHECK(Has(via("textures\\ref\\anystat_d.dds", "AS-DDS-002"), "(Game.GetFormFromEditorID) looks it up by EditorID \"AnyStat\" -> STAT Used.esp:00080B (AnyStat) MODL"));
    // a script that computes its plugin counts for the plugin of its own mod (the one whose archive holds it), not for the others
    CHECK(level("textures\\ref\\ownstat_d.dds", "AS-DDS-002") == "possible-script");
    CHECK(Has(via("textures\\ref\\ownstat_d.dds", "AS-DDS-002"), "script scripts\\ownscript.pex (Game.GetFormFromFile in OnInit) names its id and a computed plugin; its own mod's Own.esp -> STAT Own.esp:000800 (OwnStat) MODL"));
    CHECK(level("textures\\ref\\ownother_d.dds", "AS-DDS-002") == "unused-records");
    // a loose script has no known mod: nothing is rooted, and the note says how many lookups that is (Loose.pex' one, and the four computed
    // Game.GetForm / GetFormEx calls of the loose GfLit, GfParent and GfOver: no plugin is named, so the plugin counts as computed)
    CHECK(level("textures\\ref\\loosestat_d.dds", "AS-DDS-002") == "unused-records");
    {
        bool note = false;
        for (const auto& n : rep.notes) note = note || n.rfind("5 script lookup(s) compute the plugin or the EditorID and sit in a script whose mod is not known", 0) == 0;
        CHECK(note);
    }
    // a script the Papyrus reader refuses: the note says how many
    {
        bool note = false;
        for (const auto& n : rep.notes) note = note || n.rfind("1 winning script(s) could not be read for their form lookups (files.error 'pex calls: ...')", 0) == 0;
        CHECK(note);
    }
    // the Havok chain: IDLE.DNAM -> project -> character -> behaviour -> clip, and the ..\ in the character's animation list
    CHECK(level("meshes\\actors\\x\\animations\\clip.hkx", "AS-HKX-001") == "proven");
    CHECK(via("meshes\\actors\\x\\animations\\clip.hkx", "AS-HKX-001") ==
          "IDLE Used.esp:000850 (XIdle) DNAM -> meshes\\actors\\x\\xproject.hkx -> meshes\\actors\\x\\characters\\xcharacter.hkx -> meshes\\actors\\x\\behaviors\\xbehavior.hkx -> "
          "meshes\\actors\\x\\animations\\clip.hkx");
    CHECK(level("meshes\\shared\\wave.hkx", "AS-HKX-002") == "proven");
    CHECK(Has(via("meshes\\shared\\wave.hkx", "AS-HKX-002"), "xproject.hkx -> meshes\\actors\\x\\characters\\xcharacter.hkx -> meshes\\shared\\wave.hkx"));
    CHECK(level("meshes\\actors\\x\\behaviors\\other.hkx", "AS-HKX-002") == "proven");
    CHECK(level("meshes\\actors\\z\\orphan.hkx", "AS-HKX-001") == "unreferenced");
    // DAR and OAR folders are loaded by convention
    CHECK(level("meshes\\actors\\character\\animations\\dynamicanimationreplacer\\_customconditions\\1\\a.hkx", "AS-HKX-001") == "proven");
    CHECK(via("meshes\\actors\\character\\animations\\dynamicanimationreplacer\\_customconditions\\1\\a.hkx", "AS-HKX-001") ==
          "DAR/OAR animation folder -> meshes\\actors\\character\\animations\\dynamicanimationreplacer\\_customconditions\\1\\a.hkx");
    CHECK(level("meshes\\actors\\character\\animations\\openanimationreplacer\\mymod\\b.hkx", "AS-HKX-002") == "proven");
    // FaceGen (tied to its NPC_): the placed NPC's is proven, the other's is not
    const std::string g = "meshes\\actors\\character\\facegendata\\facegeom\\used.esp\\";
    CHECK(level((g + "00000820.nif").c_str(), "AS-NIF-001") == "proven");
    CHECK(Has(via((g + "00000820.nif").c_str(), "AS-NIF-001"), "ACHR Used.esp:000813 -> NPC_ Used.esp:000820 (UsedNpc)") || Has(via((g + "00000820.nif").c_str(), "AS-NIF-001"), "FaceGen of NPC_ Used.esp:000820 (UsedNpc)"));
    CHECK(Has(via((g + "00000820.nif").c_str(), "AS-NIF-001"), "FaceGen of NPC_ Used.esp:000820 (UsedNpc) -> " + g + "00000820.nif"));
    CHECK(level((g + "00000821.nif").c_str(), "AS-NIF-001") == "unused-records");
    // terrain LOD (tied to the worldspace), interface (the engine's)
    CHECK(level("textures\\terrain\\testworld\\testworld.4.0.0.dds", "AS-DDS-002") == "proven");
    CHECK(Has(via("textures\\terrain\\testworld\\testworld.4.0.0.dds", "AS-DDS-002"), "terrain LOD of WRLD Used.esp:000840 (TestWorld)"));
    CHECK(level("textures\\terrain\\otherworld\\otherworld.4.0.0.dds", "AS-DDS-002") == "unreferenced");
    CHECK(level("textures\\interface\\ref\\panel.dds", "AS-DDS-002") == "proven");
    CHECK(Has(via("textures\\interface\\ref\\panel.dds", "AS-DDS-002"), "engine: interface texture"));
    // a mesh with LE geometry that no record names
    CHECK(level("meshes\\ref\\orphan.nif", "AS-NIF-001") == "unreferenced");
    CHECK(via("meshes\\ref\\orphan.nif", "AS-NIF-001").empty());
    // Game.GetForm / GetFormEx call sites (AS-PEX-*): the script is as loaded as a record that attaches it (VMAD) makes it
    {
        struct Site {
            std::string id, level, detail, via, file, entry;
            int tier = 0;
        };
        auto sites = [&](const char* path) {
            std::vector<Site> v;
            for (const auto& f : rep.findings)
                if (f.path == path && std::string(f.rule->type) == "pex") v.push_back({f.rule->id, skqe::assets::LoadedName(f.loaded), f.detail, f.via, f.file, f.entry, f.tier});
            return v;
        };
        auto count = [&](const std::vector<Site>& v, const char* id, const char* lvl, int tier) {
            int n = 0;
            for (const Site& x : v) n += x.id == id && x.level == lvl && x.tier == tier;
            return n;
        };
        auto detailOf = [&](const std::vector<Site>& v, const char* part) {
            for (const Site& x : v)
                if (Has(x.detail, part)) return x.detail;
            return std::string("MISSING ") + part;
        };
        // a placed ACTI attaches GfLit: proven; three calls of each kind, the GetFormFromFile and the other class' GetForm are not sites
        const std::vector<Site> lit = sites("scripts\\gflit.pex");
        CHECK(lit.size() == 11);
        CHECK(count(lit, "AS-PEX-001", "proven", 2) == 5 && count(lit, "AS-PEX-004", "proven", 2) == 1 && count(lit, "AS-PEX-002", "proven", 2) == 2 && count(lit, "AS-PEX-003", "proven", 1) == 3);
        for (const Site& x : lit) CHECK(x.via == "REFR Used.esp:000817 -> ACTI Used.esp:0008A0 (GfActi) VMAD -> scripts\\gflit.pex");
        CHECK(detailOf(lit, "0x00001234") == "Game.GetForm(0x00001234) in GfLit.OnInit, instruction 0: load-order byte 00 is Skyrim.esm, a fixed position, so it works; "
                                              "Game.GetFormFromFile(0x001234, \"Skyrim.esm\") would be clearer");
        CHECK(Has(detailOf(lit, "0x04001234"), "instruction 1: load-order byte 04 is Dragonborn.esm"));
        CHECK(Has(detailOf(lit, "Game.GetFormEx(0x00000F00)"), "instruction 2: load-order byte 00 is Skyrim.esm"));
        CHECK(detailOf(lit, "0x05001234") == "Game.GetForm(0x05001234) in GfLit.OnInit, instruction 3: load-order byte 05 (which plugin holds it depends on the load order); "
                                              "use Game.GetFormFromFile(0x001234, \"<plugin>.esp\")");
        CHECK(Has(detailOf(lit, "0xFD001234"), "instruction 4: load-order byte FD; Game.GetForm takes a signed int") && Has(detailOf(lit, "0xFD001234"), "always returns None"));
        CHECK(Has(detailOf(lit, "Game.GetFormEx(0xFE005801)"), "instruction 5: load-order byte FE, light slot 0x005 (which plugin holds it depends on the load order); use Game.GetFormFromFile(0x801, \"<plugin file name>\")"));
        CHECK(Has(detailOf(lit, "0x0B00ABCD"), "instruction 11: load-order byte 0B"));
        CHECK(Has(detailOf(lit, "0x0C00ABCD"), "instruction 12 (the default of a property: the plugin can set another)"));
        CHECK(Has(detailOf(lit, "0x0D00ABCD"), "instruction 13 (a script variable's initial value)"));
        CHECK(Has(detailOf(lit, "Game.GetForm(<computed FormID>)"), "instruction 6: the argument is not a constant, so its load-order byte cannot be checked statically"));
        CHECK(Has(detailOf(lit, "Game.GetFormEx(<computed FormID>)"), "instruction 7"));
        // a script that extends another: the parent is loaded with the child
        const std::vector<Site> child = sites("scripts\\gfchild.pex"), parent = sites("scripts\\gfparent.pex");
        CHECK(child.size() == 1 && child[0].level == "proven" && child[0].id == "AS-PEX-001" && child[0].tier == 2);
        CHECK(parent.size() == 1 && parent[0].level == "proven" && parent[0].id == "AS-PEX-002" && parent[0].tier == 2);
        CHECK(parent.size() == 1 && Has(parent[0].via, "VMAD -> scripts\\gfchild.pex -> scripts\\gfparent.pex"));
        // the other levels: an ACTI nothing places, an override that dropped the script, a script nothing attaches (tier 1: not proven)
        const std::vector<Site> unusedS = sites("scripts\\gfunused.pex"), overS = sites("scripts\\gfover.pex"), loneS = sites("scripts\\gflone.pex");
        CHECK(unusedS.size() == 1 && unusedS[0].level == "unused-records" && unusedS[0].tier == 1 && Has(unusedS[0].via, "unused ACTI Used.esp:0008A1 (GfUnusedActi) VMAD"));
        CHECK(overS.size() == 1 && overS[0].level == "overridden-only" && overS[0].tier == 1 && Has(overS[0].via, "overridden: ACTI Used.esp:0008A2 (GfOverActi)"));
        CHECK(loneS.size() == 1 && loneS[0].level == "unreferenced" && loneS[0].tier == 1 && loneS[0].via.empty());
        // in an archive: the archive and the entry are named; a loose copy that beats the archive's leaves the archive copy not-winner
        const std::vector<Site> arch = sites("scripts\\gfarch.pex"), shadow = sites("scripts\\gfshadow.pex");
        CHECK(arch.size() == 1 && arch[0].level == "proven" && arch[0].id == "AS-PEX-001" && Has(arch[0].file, "own.bsa") && arch[0].entry == "scripts\\gfarch.pex");
        CHECK(shadow.size() == 1 && shadow[0].level == "not-winner" && shadow[0].tier == 1 && Has(shadow[0].file, "own.bsa") && Has(shadow[0].detail, "Game.GetForm(0x0A001234)"));
        // Fixer3's calls (GetForm with the byte of Used.esp, which is the first plugin here, GetFormEx with a light slot): nothing attaches it
        const std::vector<Site> fix = sites("scripts\\fixer3.pex");
        CHECK(fix.size() == 3 && fix[0].level == "unreferenced" && fix[1].level == "unreferenced" && fix[2].level == "unreferenced");
        CHECK(count(fix, "AS-PEX-004", "unreferenced", 1) == 1);
        CHECK(rep.checkedScripts >= 12 && rep.scriptCalls == 11 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 3);
    }
    // what was found in the world
    CHECK(rep.conventions[1] == 2);  // FaceGen: two NPCs
    CHECK(rep.conventions[2] == 1);  // voice: one line
    CHECK(rep.conventions[3] == 1);  // terrain LOD of a worldspace that exists (the other folder has none)
    CHECK(rep.conventions[4] == 1 && rep.conventions[5] == 2);
    // distinct forms, however many scripts and call sites name them: ScriptStat and BothStat (two scripts each); Dyn.esp's one form
    // (ScriptStat, BothStat, LoadByteStat, LightStat, LightMaskStat, AnyStat, the quest and the keyword; Dyn.esp's form and OwnStat)
    CHECK(rep.scriptExact == 8 && rep.scriptPossibleRoots == 2);
    CHECK(rep.scriptPossibleRoots <= rep.winnerForms && rep.scriptExact <= rep.winnerForms);
    CHECK(rep.perLevel[static_cast<int>(skqe::assets::Loaded::NotWinner)] == 3);  // (the skinned mesh, a texture, and the archive copy of GfShadow)
    CHECK(rep.reread > 0 && rep.errors.empty());
    CHECK(rep.counts.size() == skqe::assets::AssetRules().size());
}

// Only what the default asks for: proven findings of tiers 2-4.
inline void RunDefaults(const World& w) {
    skqe::assets::LoadedOptions opt;
    opt.pluginDb = w.pluginDb;
    opt.assetsDb = w.assetsDb;
    skqe::assets::LoadedReport rep;
    std::string err;
    CHECK(skqe::assets::CheckAssetsLoaded(opt, &rep, &err));
    for (const auto& f : rep.findings) {
        CHECK(f.loaded == skqe::assets::Loaded::Proven && f.tier >= 2 && f.shown);
        CHECK(!f.via.empty() && f.records >= 1);
    }
    const auto m = Index(rep);
    CHECK(m.count("textures\\ref\\used_d.dds AS-DDS-002") == 1 && m.count("textures\\ref\\dynstat_d.dds AS-DDS-002") == 0 && m.count("textures\\ref\\unusedstat_d.dds AS-DDS-002") == 0);
    CHECK(m.count("meshes\\actors\\x\\animations\\clip.hkx AS-HKX-001") == 1);
    // the script checks: the warnings of a proven script show (tier 2), the reliable GetForm (tier 1) and the unattached script do not
    {
        int p1 = 0, p2 = 0, p3 = 0, p4 = 0, other = 0;
        for (const auto& f : rep.findings) {
            if (std::string(f.rule->type) != "pex") continue;
            p1 += std::string(f.rule->id) == "AS-PEX-001";
            p2 += std::string(f.rule->id) == "AS-PEX-002";
            p3 += std::string(f.rule->id) == "AS-PEX-003";
            p4 += std::string(f.rule->id) == "AS-PEX-004";
            other += f.path != "scripts\\gflit.pex" && f.path != "scripts\\gfchild.pex" && f.path != "scripts\\gfparent.pex" && f.path != "scripts\\gfarch.pex";
        }
        CHECK(p1 == 7 && p2 == 3 && p3 == 0 && p4 == 1 && other == 0);  // GfLit 5 + 2 + 1, GfChild 1, GfParent 1, GfArch 1
    }
    // the first finding is the highest tier
    CHECK(!rep.findings.empty() && rep.findings.front().tier == 4);
    // --loaded possible adds the possible-script ones, flagged, with their own tier
    opt.show = skqe::assets::LoadedFilter::Possible;
    skqe::assets::LoadedReport rep2;
    CHECK(skqe::assets::CheckAssetsLoaded(opt, &rep2, &err));
    const auto m2 = Index(rep2);
    CHECK(m2.count("textures\\ref\\dynstat_d.dds AS-DDS-002") == 1 && m2.at("textures\\ref\\dynstat_d.dds AS-DDS-002").tier == 3);
    CHECK(m2.count("textures\\ref\\unusedstat_d.dds AS-DDS-002") == 0 && rep2.findings.size() == rep.findings.size() + 2);  // (DynStat and OwnStat)
    // the counts do not depend on what is shown
    CHECK(rep.counts == rep2.counts && rep.perLevel[0] == rep2.perLevel[0]);
}

// --loaded and --tier only choose what is shown: every run finds the same files with the same verdict, so the counts per check ID
// and level are the same, and every finding a run shows is, field for field, the one the fullest run has.
inline void RunFilters(const World& w) {
    using skqe::assets::LoadedFilter;
    struct Mode {
        LoadedFilter show;
        skqe::checks::TierSet tiers;
    };
    const skqe::checks::TierSet all = skqe::checks::kDefaultTiers | skqe::checks::TierBit(1);
    std::vector<Mode> modes;
    for (LoadedFilter f : {LoadedFilter::All, LoadedFilter::Possible, LoadedFilter::Proven})
        for (skqe::checks::TierSet t : {all, skqe::checks::kDefaultTiers, skqe::checks::TierBit(4), skqe::checks::TierBit(3), skqe::checks::TierBit(1)})
            modes.push_back({f, t});
    skqe::assets::LoadedReport base;
    std::map<std::string, Found> baseIndex;
    std::map<std::string, std::string> baseDetail;
    for (size_t i = 0; i < modes.size(); ++i) {
        skqe::assets::LoadedOptions opt;
        opt.pluginDb = w.pluginDb;
        opt.assetsDb = w.assetsDb;
        opt.show = modes[i].show;
        opt.tiers = modes[i].tiers;
        skqe::assets::LoadedReport rep;
        std::string err;
        CHECK(skqe::assets::CheckAssetsLoaded(opt, &rep, &err));
        if (i == 0) {
            base = rep;
            for (const auto& f : rep.findings) {
                const std::string key = f.path + " " + f.rule->id + " " + f.detail;  // (a script has several call sites of one check)
                baseIndex[key] = {f.rule->id, skqe::assets::LoadedName(f.loaded), f.via, f.file, f.entry, f.tier, f.records};
                baseDetail[key] = f.detail;
            }
            CHECK(!base.findings.empty() && base.counts.size() == skqe::assets::AssetRules().size());
            continue;
        }
        CHECK(rep.counts == base.counts && rep.byRuleLevel == base.byRuleLevel);
        for (int l = 0; l < 7; ++l) CHECK(rep.perLevel[l] == base.perLevel[l]);
        CHECK(rep.reread == base.reread);
        for (const auto& f : rep.findings) {
            const std::string key = f.path + " " + f.rule->id + " " + f.detail;
            auto it = baseIndex.find(key);
            CHECK(it != baseIndex.end());
            if (it == baseIndex.end()) continue;
            const Found& b = it->second;
            CHECK(b.level == skqe::assets::LoadedName(f.loaded) && b.via == f.via && b.records == f.records && b.tier == f.tier && baseDetail[key] == f.detail);
        }
    }
}

inline void RunRefusals(const World& w) {
    std::string err;
    CHECK(skqe::assets::CheckLoadedPair(w.pluginDb, w.assetsDb, &err));
    // missing files
    CHECK(!skqe::assets::CheckLoadedPair(w.root + L"none.db", w.assetsDb, &err) && Has(err, "no such database"));
    // the two the wrong way round
    CHECK(!skqe::assets::CheckLoadedPair(w.assetsDb, w.pluginDb, &err) && Has(err, "is not a build-db database"));
    CHECK(!skqe::assets::CheckLoadedPair(w.pluginDb, w.pluginDb, &err) && Has(err, "is not a build-assets database"));
    // a schema from before
    auto patched = [&](const std::wstring& src, const wchar_t* name, const char* sql) {
        const std::wstring dst = w.root + name;
        tfs::copy_file(src, dst, tfs::copy_options::overwrite_existing);
        sqlite3* h = nullptr;
        CHECK(skqe::SqliteOpen16(dst, &h) == SQLITE_OK);
        CHECK(sqlite3_exec(h, sql, nullptr, nullptr, nullptr) == SQLITE_OK);
        sqlite3_close(h);
        return dst;
    };
    CHECK(!skqe::assets::CheckLoadedPair(patched(w.pluginDb, L"old19.db", "UPDATE skqe_meta SET value = '19' WHERE key = 'schema_version'"), w.assetsDb, &err) &&
          Has(err, "schema version 19") && Has(err, "rebuild it with skqe build-db"));
    CHECK(!skqe::assets::CheckLoadedPair(w.pluginDb, patched(w.assetsDb, L"old6.db", "UPDATE skqe_meta SET value = '6' WHERE key = 'schema_version'"), &err) &&
          Has(err, "schema version 6") && Has(err, "rebuild it with skqe build-assets"));
    // another Data folder, another load order, another number of plugins, an early database, asset_refs left out
    CHECK(!skqe::assets::CheckLoadedPair(w.pluginDb, patched(w.assetsDb, L"otherdata.db", "UPDATE skqe_meta SET value = 'C:\\Elsewhere\\Data\\' WHERE key = 'data_dir'"), &err) && Has(err, "different Data folders"));
    CHECK(!skqe::assets::CheckLoadedPair(w.pluginDb, patched(w.assetsDb, L"otherlo.db", "UPDATE skqe_meta SET value = 'C:\\Other\\plugins.txt' WHERE key = 'load_order_source'"), &err) && Has(err, "different load orders"));
    CHECK(!skqe::assets::CheckLoadedPair(w.pluginDb, patched(w.assetsDb, L"count.db", "UPDATE skqe_meta SET value = '7' WHERE key = 'load_order_count'"), &err) && Has(err, "was built for 7"));
    CHECK(!skqe::assets::CheckLoadedPair(patched(w.pluginDb, L"early.db", "INSERT OR REPLACE INTO skqe_meta VALUES('build_state', 'early')"), w.assetsDb, &err) && Has(err, "early database"));
    CHECK(!skqe::assets::CheckLoadedPair(patched(w.pluginDb, L"noref.db", "UPDATE skqe_meta SET value = 'itm,asset_refs' WHERE key = 'modules_not_built'"), w.assetsDb, &err) && Has(err, "--skip asset_refs"));
    CHECK(!skqe::assets::CheckLoadedPair(w.pluginDb, patched(w.assetsDb, L"notex.db", "UPDATE skqe_meta SET value = 'nif_textures' WHERE key = 'modules_not_built'"), &err) && Has(err, "--skip nif_textures"));
    // Two snapshots of one Data folder: both databases record the plugin files of the load order (name, size, write time), and a pair
    // whose plugin files differ is refused, whatever the load order file and the plugin count say.
    {
        sqlite3* h = nullptr;
        CHECK(skqe::SqliteOpen16(w.assetsDb, &h) == SQLITE_OK);
        std::string recorded, stamp;
        auto one = [&](const char* sql) {
            std::string v;
            sqlite3_stmt* st = nullptr;
            if (sqlite3_prepare_v2(h, sql, -1, &st, nullptr) == SQLITE_OK && sqlite3_step(st) == SQLITE_ROW && sqlite3_column_text(st, 0)) v = reinterpret_cast<const char*>(sqlite3_column_text(st, 0));
            sqlite3_finalize(st);
            return v;
        };
        recorded = one("SELECT value FROM skqe_meta WHERE key = 'load_order_plugins'");
        sqlite3_close(h);
        CHECK(Has(recorded, "used.esp|") && Has(recorded, "light.esl|") && Has(recorded, "own.esp|") && Has(recorded, "\nover.esp|"));
        CHECK(recorded.back() == '\n');
    }
    CHECK(!skqe::assets::CheckLoadedPair(w.pluginDb, patched(w.assetsDb, L"norec.db", "DELETE FROM skqe_meta WHERE key = 'load_order_plugins'"), &err) &&
          Has(err, "does not record the plugin files") && Has(err, "rebuild it with skqe build-assets"));
    CHECK(!skqe::assets::CheckLoadedPair(patched(w.pluginDb, L"size.db", "UPDATE plugins SET size = size + 1 WHERE name = 'Over.esp'"), w.assetsDb, &err) &&
          Has(err, "not built from the same plugin files") && Has(err, "over.esp|"));
    CHECK(!skqe::assets::CheckLoadedPair(patched(w.pluginDb, L"time.db", "UPDATE plugins SET mtime = mtime + 60 WHERE name = 'Dyn.esp'"), w.assetsDb, &err) &&
          Has(err, "not built from the same plugin files") && Has(err, "dyn.esp|"));
    CHECK(!skqe::assets::CheckLoadedPair(patched(w.pluginDb, L"order.db",
                                                 "UPDATE plugins SET load_order = load_order + CASE name WHEN 'Over.esp' THEN 1 WHEN 'Dyn.esp' THEN -1 ELSE 0 END"),
                                         w.assetsDb, &err) &&
          Has(err, "not built from the same plugin files") && Has(err, "position 3"));
    // The refusal says what each side saw (R2-2) and no longer tells the user to match stamps (they are not compared).
    {
        CHECK(!skqe::assets::CheckLoadedPair(patched(w.pluginDb, L"msg1.db", "UPDATE plugins SET size = size + 1 WHERE name = 'Over.esp'"), w.assetsDb, &err));
        CHECK(Has(err, "The plugin database read ") && Has(err, "Over.esp, size ") && Has(err, "the assets database read ") && Has(err, "written 20"));
        CHECK(!Has(err, "--stamp") && Has(err, "no plugin changed in between"));
        // MO2 with files deployed into Data: the assets database read the deployed Data, the plugin database the profile. A rebuild of
        // both the same way gives the same refusal, so the message says so and what to do instead.
        const std::wstring p1 = patched(w.pluginDb, L"mo2p.db",
                                        "UPDATE plugins SET size = size + 1 WHERE name = 'Over.esp';"
                                        "INSERT OR REPLACE INTO skqe_meta VALUES('mo2_instance', 'C:\\MO2\\Inst');"
                                        "INSERT OR REPLACE INTO skqe_meta VALUES('mo2_profile', 'Default')");
        const std::wstring a1 = patched(w.assetsDb, L"mo2a.db",
                                        "INSERT OR REPLACE INTO skqe_meta VALUES('mo2_instance', 'C:\\MO2\\Inst');"
                                        "INSERT OR REPLACE INTO skqe_meta VALUES('mo2_virtual_data', '0');"
                                        "INSERT OR REPLACE INTO skqe_meta VALUES('hardlink_matches', '12')");
        CHECK(!skqe::assets::CheckLoadedPair(p1, a1, &err));
        CHECK(Has(err, "read different views of the files") && Has(err, "the plugin database read the MO2 profile Default of C:\\MO2\\Inst"));
        CHECK(Has(err, "the assets database read the Data folder ") && Has(err, "as deployed by MO2 (12 hard links"));
        CHECK(Has(err, "Plugin database: ") && Has(err, "Over.esp, size ") && Has(err, "; assets database: ") && Has(err, "Rebuilding as before gives this again"));
        CHECK(Has(err, "from the MO2 virtual Data with nothing deployed") && Has(err, "no --mo2"));
    }
    // The real thing: a mod update between the two builds (same plugins.txt, same count, same names).
    {
        const std::wstring over = w.data + L"Over.esp";
        std::vector<uint8_t> keep;
        CHECK(skqe::platform::ReadWholeFile(over, &keep));
        Bytes upd = Header({"Used.esp"});
        upd.add(Group("STAT", 0, Stat(0x00000802, "OverStat", "ref\\other_updated.nif")));
        WriteFile(over, std::string(upd.b.begin(), upd.b.end()));
        BuildOptions o;
        o.out = w.root + L"2_plugin.db";
        o.data = w.data;
        o.loadOrderFile = w.root + L"plugins.txt";
        o.quiet = true;
        o.stamp = "2026-01-02_030405";
        std::string berr;
        CHECK(BuildDb(o, &berr) == 0);
        CHECK(!skqe::assets::CheckLoadedPair(o.out, w.assetsDb, &err) && Has(err, "not built from the same plugin files") && Has(err, "over.esp|"));
        CHECK(Has(err, "build stamps 2026-01-02_030405 and 2026-01-01_000000"));  // the stamps are in the message when both databases have one
        WriteFile(over, std::string(keep.begin(), keep.end()));
    }
}

inline void RunCli(const World& w) {
    const fs::path exe = fs::path(skqe::platform::ExePath()).parent_path() / (std::wstring(L"skqe-w") + skqe::platform::kExeSuffix);
    if (!tfs::exists(exe)) {
        SKIP_TEST("skqe-w is not built beside the tests");
        return;
    }
    snaptest::ScopedEnv settings(L"SKQE_SETTINGS_DIR", (w.dir / "settings").wstring());
    snaptest::ScopedEnv journal(L"SKQE_W_JOURNAL", (w.dir / "journal").wstring());
    snaptest::ScopedEnv state(L"SKQE_DBQ_STATE", (w.dir / "dbq").wstring());
    auto run = [&](const std::wstring& args, std::string* out, std::string* err) {
        const fs::path o = w.dir / "run.out", e = w.dir / "run.err";
        const int rc = skqe::platform::RunCommandLineIO(L"\"" + exe.wstring() + L"\" check-assets " + args, {}, o, e, 600000);
        *out = snaptest::ReadAll(o);
        *err = snaptest::ReadAll(e);
        out->erase(std::remove(out->begin(), out->end(), '\r'), out->end());
        return rc;
    };
    const std::wstring dataArg = (w.dir / "Data").wstring();  // (no trailing backslash: it would escape the closing quote)
    const std::wstring pair = L"--plugin-db \"" + w.pluginDb + L"\" --assets-db \"" + w.assetsDb + L"\"";
    std::string out, err;
    // the default: proven findings of tiers 2-4, exit 1 (a proven tier 4 finding)
    int rc = run(pair + L" --json", &out, &err);
    CHECK(rc == 1);
    skqe::Value v;
    std::string why;
    CHECK(skqe::ParseJson(out, &v, &why));
    CHECK(v.Find("mode") && v.Find("mode")->AsString() == "database" && v.Find("loaded_filter")->AsString() == "proven" && v.Find("tiers")->AsString() == "2-4");
    int n4 = 0, n3 = 0;
    if (const skqe::Value* list = v.Find("findings"))
        for (const skqe::Value& f : list->Items()) {
            CHECK(f.Find("loaded")->AsString() == "proven" && !f.Find("via")->AsString().empty() && f.Find("records")->AsInt() >= 1);
            CHECK(f.Find("tier")->AsInt() == f.Find("rule_tier")->AsInt());
            n4 += f.Find("tier")->AsInt() == 4;
            n3 += f.Find("tier")->AsInt() == 3;
        }
    CHECK(n4 >= 5 && n3 >= 6);
    CHECK(v.Find("levels") && v.Find("levels")->Find("proven")->AsInt() > 0 && v.Find("graph")->Find("used_forms")->AsInt() > 0);
    // tier 3 alone: only a tier 4 proven finding fails, so exit 0; with --strict it fails
    rc = run(pair + L" --tier 3 --json", &out, &err);
    CHECK(rc == 0);
    rc = run(pair + L" --tier 3 --strict", &out, &err);
    CHECK(rc == 1);
    // --loaded possible: the possible-script finding shows with its tier and does not fail the run by itself
    rc = run(pair + L" --loaded possible --tier 3", &out, &err);
    CHECK(rc == 0 && Has(out, "loaded: possible-script (a script may fetch it)"));
    // --loaded all with --tier 1-4: not-proven findings are tier 1, and fail nothing
    rc = run(pair + L" --loaded all --tier 1 --json", &out, &err);
    CHECK(rc == 0);
    CHECK(skqe::ParseJson(out, &v, &why));
    bool sawUnused = false;
    if (const skqe::Value* list = v.Find("findings"))
        for (const skqe::Value& f : list->Items()) {
            const bool ruleIsTier1 = f.Find("rule_tier")->AsInt() == 1;  // (AS-PEX-003 is tier 1 of its own: proven or not)
            CHECK(f.Find("tier")->AsInt() == 1 && (ruleIsTier1 || (f.Find("loaded")->AsString() != "proven" && f.Find("loaded")->AsString() != "possible-script")));
            sawUnused = sawUnused || f.Find("loaded")->AsString() == "unused-records";
        }
    CHECK(sawUnused);
    // the text report says what it shows and what it hides
    rc = run(pair, &out, &err);
    CHECK(rc == 1 && Has(out, "tier 4 critical  AS-HKX-001") && Has(out, "loaded: proven, 1 record(s)") && Has(out, "via: IDLE Used.esp:000850"));
    CHECK(Has(out, "loaded: proven") && Has(out, "not shown because the game does not provably load the file"));
    // one header per check, however the findings split by level: AS-DDS-002 has proven (tier 3) and not-proven (tier 1) findings
    rc = run(pair + L" --loaded all --tier 1-4", &out, &err);
    CHECK(rc == 1);
    {
        int headers = 0, proven = 0, notProven = 0;
        std::stringstream ss(out);
        for (std::string line; std::getline(ss, line);) {
            if (line.rfind("tier ", 0) == 0 && Has(line, "  AS-DDS-002  ")) ++headers;
            proven += Has(line, "loaded: proven");
            notProven += Has(line, "loaded: unused-records");
        }
        CHECK(headers == 1 && proven > 0 && notProven > 0);
    }
    // CSV: the new columns
    const fs::path csv = w.dir / "report.csv";
    rc = run(pair + L" --csv \"" + csv.wstring() + L"\"", &out, &err);
    CHECK(rc == 1);
    {
        std::ifstream f(csv, std::ios::binary);
        std::stringstream ss;
        ss << f.rdbuf();
        const std::string t = ss.str();
        CHECK(t.rfind("tier,id,file,entry,detail,what,loaded,via,records\n", 0) == 0 && Has(t, ",proven,\"IDLE Used.esp:000850") || Has(t, ",proven,IDLE Used.esp:000850"));
    }
    // the pex literal is signed; the assets database holds it unsigned
    {
        sqlite3* h = nullptr;
        CHECK(skqe::SqliteOpen16(w.assetsDb, &h) == SQLITE_OK);
        if (h) {
            CHECK(assetrefs::Q(h, "SELECT count(*) FROM pex_form_refs WHERE raw_id = 4244640308")[0][0] == "1");  // 0xFD001234
            CHECK(assetrefs::Q(h, "SELECT count(*) FROM pex_form_refs WHERE raw_id < 0")[0][0] == "0");
            sqlite3_close(h);
        }
    }
    // the script checks (AS-PEX-*): tier 2 never fails the run, even with --strict; tier 1 (the reliable GetForm) shows only when asked
    rc = run(pair + L" --tier 2 --strict --json", &out, &err);
    CHECK(rc == 0);
    CHECK(skqe::ParseJson(out, &v, &why));
    {
        int p1 = 0, p2 = 0, p4 = 0, others = 0;
        if (const skqe::Value* list = v.Find("findings"))
            for (const skqe::Value& f : list->Items()) {
                const std::string id = f.Find("id")->AsString();
                p1 += id == "AS-PEX-001";
                p2 += id == "AS-PEX-002";
                p4 += id == "AS-PEX-004";
                others += id.rfind("AS-PEX-", 0) != 0;
                CHECK(f.Find("tier")->AsInt() == 2);
            }
        CHECK(p1 == 7 && p2 == 3 && p4 == 1);
        CHECK(v.Find("checked") && v.Find("checked")->Find("pex") && v.Find("checked")->Find("pex")->AsInt() >= 12 && v.Find("checked")->Find("script_form_calls")->AsInt() == 21);
        (void)others;
    }
    rc = run(pair + L" --tier 1 --loaded all --json", &out, &err);
    CHECK(rc == 0 && skqe::ParseJson(out, &v, &why));
    {
        int p3 = 0, p1 = 0;
        if (const skqe::Value* list = v.Find("findings"))
            for (const skqe::Value& f : list->Items()) {
                p3 += f.Find("id")->AsString() == "AS-PEX-003" && f.Find("loaded")->AsString() == "proven";
                p1 += f.Find("id")->AsString() == "AS-PEX-001" && f.Find("loaded")->AsString() == "proven";
            }
        CHECK(p3 == 3 && p1 == 0);  // GfLit's three byte 00-04 calls; the tier 2 ones are not in tier 1
    }
    rc = run(pair + L" --tier 2 --summary", &out, &err);
    CHECK(rc == 0 && Has(out, "AS-PEX-001") && Has(out, "AS-PEX-002") && Has(out, "AS-PEX-004") && Has(out, "pex winning file(s)"));
    {
        const fs::path pcsv = w.dir / "pex.csv";
        rc = run(pair + L" --tier 2 --csv \"" + pcsv.wstring() + L"\"", &out, &err);
        CHECK(rc == 0);
        std::ifstream f(pcsv, std::ios::binary);
        std::stringstream ss;
        ss << f.rdbuf();
        const std::string t = ss.str();
        CHECK(t.rfind("tier,id,file,entry,detail,what,loaded,via,records\n", 0) == 0);
        CHECK(Has(t, "2,AS-PEX-001,") && Has(t, "scripts\\gflit.pex") && Has(t, ",proven,") && Has(t, "Game.GetForm(0x05001234) in GfLit.OnInit, instruction 3"));
        CHECK(Has(t, "2,AS-PEX-002,") && Has(t, "Game.GetFormEx(<computed FormID>)") && Has(t, "own.bsa") && Has(t, "scripts\\gfarch.pex"));
    }
    // arguments
    for (const std::wstring& bad : {std::wstring(L"--plugin-db \"") + w.pluginDb + L"\"", std::wstring(L"--assets-db \"") + w.assetsDb + L"\"", pair + L" --loaded some",
                                    pair + L" --loaded", pair + L" \"" + dataArg + L"\"", L"\"" + dataArg + L"\" --loaded all", pair + L" --data \"" + dataArg + L"\"",
                                    L"--build --plugin-db \"" + w.pluginDb + L"\"", pair + L" --tier 7", L"--plugin-db \"" + w.root + L"missing.db\" --assets-db \"" + w.assetsDb + L"\"",
                                    L"--assets-db \"" + w.pluginDb + L"\" --plugin-db \"" + w.assetsDb + L"\"", pair + L" --csv \"" + w.root + L"x.db\""}) {
        rc = run(bad, &out, &err);
        CHECK(rc == 2 && out.empty() && !err.empty());
    }
    // --build: the pair is made first, with the data folder and load order given
    {
        const fs::path outDir = w.dir / "built";
        rc = run(L"--build --data \"" + dataArg + L"\" --load-order \"" + w.root + L"plugins.txt\" --out-dir \"" + outDir.wstring() + L"\" --json", &out, &err);
        if (rc != 1) fprintf(stderr, "check-assets --build: rc %d\n%s\n%s\n", rc, out.substr(0, 400).c_str(), err.substr(0, 800).c_str());
        CHECK(rc == 1);
        int dbs = 0;
        std::error_code ec;
        for (fs::directory_iterator it(outDir, ec), end; !ec && it != end; it.increment(ec)) {
            const std::string name = it->path().filename().string();
            dbs += name.size() > 11 && (name.find("_plugin.db") != std::string::npos || name.find("_assets.db") != std::string::npos);
        }
        CHECK(dbs == 2);
        CHECK(skqe::ParseJson(out, &v, &why) && v.Find("mode") && v.Find("findings"));
        rc = run(L"--build --data \"" + dataArg + L"\" --load-order \"" + w.root + L"plugins.txt\"", &out, &err);  // no output folder, none in the settings
        CHECK(rc == 2 && Has(err, "--out-dir"));
        rc = run(L"--build --load-order \"" + w.root + L"plugins.txt\" --out-dir \"" + outDir.wstring() + L"\"", &out, &err);  // no Data folder anywhere
        CHECK(rc == 2 && Has(err, "--data"));
    }
    // the Data folder is never written: not by --build's output folder, not by the report
    {
        rc = run(L"--build --data \"" + dataArg + L"\" --load-order \"" + w.root + L"plugins.txt\" --out-dir \"" + dataArg + L"\\dbs\"", &out, &err);
        CHECK(rc == 2 && Has(err, "inside the Data folder") && !tfs::exists(w.dir / "Data" / "dbs"));
        rc = run(L"--build --data \"" + dataArg + L"\" --load-order \"" + w.root + L"plugins.txt\" --out-dir \"" + (w.dir / "built2").wstring() + L"\" --csv \"" + dataArg + L"\\r.csv\"", &out, &err);
        CHECK(rc == 2 && Has(err, "inside --data") && !tfs::exists(w.dir / "Data" / "r.csv") && !tfs::exists(w.dir / "built2"));
        rc = run(pair + L" --csv \"" + dataArg + L"\\r.csv\"", &out, &err);  // the pair's own Data folder, which --data would not have named
        CHECK(rc == 2 && Has(err, "inside the Data folder the databases were built from") && !tfs::exists(w.dir / "Data" / "r.csv"));
        // ... before the run starts: with an assets database that does not even exist the refusal is still this one (the pair is never
        // opened for the check, nothing is read beyond the recorded Data folder, nothing is written), not "no such database"
        rc = run(L"--plugin-db \"" + w.pluginDb + L"\" --assets-db \"" + w.root + L"missing.db\" --csv \"" + dataArg + L"\\r2.csv\"", &out, &err);
        CHECK(rc == 2 && out.empty() && Has(err, "inside the Data folder the databases were built from") && !Has(err, "no such database") && !tfs::exists(w.dir / "Data" / "r2.csv"));
        CHECK(err.find("used set") == std::string::npos && err.find("file graph") == std::string::npos);
        rc = run(L"--plugin-db \"" + w.pluginDb + L"\" --assets-db \"" + w.root + L"missing.db\" --csv \"" + w.root + L"ok.csv\"", &out, &err);  // outside Data: the run goes on (and fails on the missing database)
        CHECK(rc == 2 && Has(err, "no such database") && !tfs::exists(w.dir / "ok.csv"));
    }
    // file mode is unchanged, but says `loaded: unknown`
    rc = run(L"\"" + w.data + L"textures\\ref\\used_d.dds\" --json", &out, &err);
    CHECK(rc == 0);
    CHECK(skqe::ParseJson(out, &v, &why) && v.Find("mode")->AsString() == "files");
    if (const skqe::Value* list = v.Find("findings"))
        for (const skqe::Value& f : list->Items()) CHECK(f.Find("loaded")->AsString() == "unknown");
    CHECK(v.Find("findings") && v.Find("findings")->Items().size() == 1);
}

// R2-1: a load-order plugin that is a hard link or a symlink, rewritten in place through one name. build-db and build-assets must both
// record the size and write time of the FILE (not of a directory entry that can be stale for the other name of a hard link), so the
// pair is accepted, whichever name the rewrite went through, with a different size and with the same size and a new write time.
inline void RunLinkedPlugin(const char* tag, bool symlink) {
    World w;
    Build(&w, tag);
    const fs::path ext = w.dir / "ext";
    tfs::create_directories(ext);
    const fs::path inData = w.dir / "Data" / "Over.esp", outside = ext / "Over.esp";
    std::error_code ec;
    tfs::copy_file(inData, outside, tfs::copy_options::overwrite_existing, ec);
    tfs::remove(inData, ec);
    if (symlink) {
        fs::create_symlink(outside, inData, ec);
        if (ec) {
            SKIP_TEST("cannot create a symbolic link here");
            tfs::remove_all(w.dir, ec);
            return;
        }
    } else {
        CHECK(skqe::platform::HardLink(inData, outside));
    }
    auto rewrite = [&](const fs::path& through, const char* nif) {
        Bytes upd = Header({"Used.esp"});
        upd.add(Group("STAT", 0, Stat(0x00000802, "OverStat", nif)));
        std::ofstream f(through, std::ios::binary | std::ios::trunc);  // in place: the link (or symlink) stays
        f.write(reinterpret_cast<const char*>(upd.b.data()), static_cast<std::streamsize>(upd.b.size()));
    };
    int round = 0;
    auto buildAndCheck = [&](const char* what) {
        ++round;
        BuildOptions o;
        o.out = w.root + L"r" + std::to_wstring(round) + L"_plugin.db";
        o.data = w.data;
        o.loadOrderFile = w.root + L"plugins.txt";
        o.quiet = true;
        o.stamp = "2026-02-0" + std::to_string(round) + "_000000";
        std::string err;
        CHECK(BuildDb(o, &err) == 0);
        AssetOptions a;
        a.out = w.root + L"r" + std::to_wstring(round) + L"_assets.db";
        a.data = w.data;
        a.loadOrderFile = w.root + L"plugins.txt";
        a.quiet = true;
        a.stamp = o.stamp;
        CHECK(BuildAssets(a, &err) == 0);
        err.clear();
        const bool ok = skqe::assets::CheckLoadedPair(o.out, a.out, &err);
        if (!ok) fprintf(stderr, "%s (%s): %s\n", tag, what, err.c_str());
        CHECK(ok);
        // the recorded line is the file's own size and time
        skqe::platform::FileInfo fi;
        CHECK(skqe::platform::StatFile(outside, &fi));
        sqlite3* h = nullptr;
        CHECK(skqe::SqliteOpen16(a.out, &h) == SQLITE_OK);
        std::string recorded;
        sqlite3_stmt* st = nullptr;
        if (sqlite3_prepare_v2(h, "SELECT value FROM skqe_meta WHERE key = 'load_order_plugins'", -1, &st, nullptr) == SQLITE_OK && sqlite3_step(st) == SQLITE_ROW)
            recorded = reinterpret_cast<const char*>(sqlite3_column_text(st, 0));
        sqlite3_finalize(st);
        sqlite3_close(h);
        const std::string want = "\nover.esp|" + std::to_string(fi.size) + "|" + std::to_string(skqe::platform::UnixFromFileTime(fi.writeTime)) + "\n";
        CHECK(Has(recorded, want));
    };
    buildAndCheck("untouched");
    rewrite(inData, "ref\\other_updated_a_longer_name.nif");  // through Data, another size
    buildAndCheck("rewritten through Data");
    skqe::platform::FileInfo before;
    CHECK(skqe::platform::StatFile(outside, &before));
    rewrite(outside, "ref\\other_updated_a_longer_nam2.nif");  // through the other name, the same size ...
    CHECK(skqe::platform::SetWriteTime(outside, before.writeTime + int64_t{36000} * 10000000));  // ... and a new write time
    skqe::platform::FileInfo after;
    CHECK(skqe::platform::StatFile(inData, &after) && after.size == before.size && after.writeTime != before.writeTime);
    buildAndCheck("same size, new time, through the other name");
    if (!getenv("SKQE_TEST_KEEP")) tfs::remove_all(w.dir, ec);
}

inline void Run() {
    World w;
    Build(&w, "main");
    RunLevels(w);
    RunDefaults(w);
    RunFilters(w);
    RunRefusals(w);
    RunCli(w);
    std::error_code ec;
    if (!getenv("SKQE_TEST_KEEP")) tfs::remove_all(w.dir, ec);
    {
        // A plugin whose path is over 260 characters (mod manager staging folders) is stat-ed by its plain path.
        namespace fs = std::filesystem;
        fs::path deep = fs::temp_directory_path() / L"skqe_statfile_long";
        for (int i = 0; i < 6; ++i) deep /= std::wstring(50, L'a' + i);
        std::error_code lec;
        fs::create_directories(skqe::platform::LongFsPath(deep), lec);
        const fs::path plug = deep / L"Long.esp";
        CHECK(plug.wstring().size() > 280);
        {
            std::ofstream f(skqe::platform::LongFsPath(plug), std::ios::binary);
            f << "abcdef";
        }
        skqe::platform::FileInfo fi;
        CHECK(skqe::platform::StatFile(plug, &fi) && fi.size == 6 && !fi.isDir);
        fs::remove_all(skqe::platform::LongFsPath(fs::temp_directory_path() / L"skqe_statfile_long"), lec);
    }
    RunLinkedPlugin("hardlink", false);
    RunLinkedPlugin("symlink", true);
    // asset_refs left out: the pair is refused (the plugin database holds no record -> file names)
    World n;
    Build(&n, "noref", true);
    std::string err;
    CHECK(!skqe::assets::CheckLoadedPair(n.pluginDb, n.assetsDb, &err) && Has(err, "--skip asset_refs"));
    if (!getenv("SKQE_TEST_KEEP")) tfs::remove_all(n.dir, ec);
}

}  // namespace assetloaded
