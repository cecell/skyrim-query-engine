// skqe-w check-assets: every check on small files built here, the --tier filter, and the command (exit codes, JSON,
// CSV, the inputs it takes, the guards on its report file). Nothing comes from a game file. Included from test_edit.cpp.
#include "test_pex_fixture.inc"

namespace checkassets_tests {

namespace fs = std::filesystem;
using skqe::assets::AssetProblem;
using skqe::checks::TierSet;

void SetU32(Bytes* b, size_t at, uint32_t v) {
    for (int i = 0; i < 4; ++i) (*b)[at + i] = static_cast<uint8_t>(v >> (8 * i));
}
Bytes Chars(const std::string& s) { return Bytes(s.begin(), s.end()); }
bool Has(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

// ---- DDS ----

struct DdsSpec {
    uint32_t w = 64, h = 64, mips = 1;
    const char* fourcc = "DXT1";  // nullptr: uncompressed with `bits`
    uint32_t bits = 0;
    uint32_t caps2 = 0;
};

// The bytes the levels of a DDS need (one face).
size_t DdsData(const DdsSpec& s) {
    size_t all = 0;
    const size_t block = s.fourcc && std::string(s.fourcc) == "DXT1" ? 8 : 16;
    uint32_t w = s.w, h = s.h;
    for (uint32_t m = 0; m < s.mips; ++m) {
        all += s.fourcc ? size_t{(w + 3) / 4} * ((h + 3) / 4) * block : size_t{(w * s.bits + 7) / 8} * h;
        w = w > 1 ? w / 2 : 1;
        h = h > 1 ? h / 2 : 1;
        if (m > 20) break;
    }
    return all;
}

// A DDS with `data` bytes after the header (by default what its levels need).
Bytes Dds(const DdsSpec& s, long long data = -1) {
    Bytes b(128, 0);
    memcpy(b.data(), "DDS ", 4);
    SetU32(&b, 4, 124);
    SetU32(&b, 8, 0x1007u | (s.mips > 1 ? 0x20000u : 0u));
    SetU32(&b, 12, s.h);
    SetU32(&b, 16, s.w);
    SetU32(&b, 28, s.mips);
    SetU32(&b, 76, 32);
    if (s.fourcc) {
        SetU32(&b, 80, 0x4);
        memcpy(b.data() + 84, s.fourcc, 4);
    } else {
        SetU32(&b, 80, 0x40);  // RGB
        SetU32(&b, 88, s.bits);
        SetU32(&b, 92, 0x00FF0000);
        SetU32(&b, 96, 0x0000FF00);
        SetU32(&b, 100, 0x000000FF);
    }
    SetU32(&b, 112, s.caps2);
    b.resize(128 + (data < 0 ? DdsData(s) : static_cast<size_t>(data)), 0x55);
    return b;
}

// ---- HKX ----

// The smallest packfile the reader takes: a header and one empty section.
Bytes Hkx(int pointerSize, bool littleEndian = true) {
    Bytes b(0x70, 0);
    SetU32(&b, 0, 0x57E0E057);
    SetU32(&b, 4, 0x10C0C010);
    SetU32(&b, 12, 8);  // file version
    b[16] = static_cast<uint8_t>(pointerSize);
    b[17] = littleEndian ? 1 : 0;
    SetU32(&b, 20, 1);  // sections
    SetU32(&b, 32, 0);  // the class names are in the first
    memcpy(b.data() + 40, "hk_2010.2.0-r1", 14);
    SetU32(&b, 0x40 + 20, 0x70);  // the section starts at the end of the file and is empty
    return b;
}

Bytes Tagfile() {
    Bytes b(0x70, 0);
    SetU32(&b, 0, 0xCAB00D1E);
    SetU32(&b, 4, 0xD011FACE);
    return b;
}

// ---- NIF ----

Bytes Cube() { return Bytes(nif_tests::kCubeNif, nif_tests::kCubeNif + sizeof nif_tests::kCubeNif); }

// A header with two blocks of 4 zero bytes each: `first` (a node) and `second`.
Bytes Nif(const char* second, uint32_t userVersion = 12, uint32_t bsVersion = 83, const char* first = "NiNode") {
    Bytes b = Chars("Gamebryo File Format, Version 20.2.0.7\n");
    U32(&b, 0x14020007);
    b.push_back(1);  // little endian
    U32(&b, userVersion);
    U32(&b, 2);  // blocks
    U32(&b, bsVersion);
    for (int i = 0; i < 3; ++i) {  // author, process script, export script
        b.push_back(1);
        b.push_back('a');
    }
    U16(&b, 2);  // block types
    for (const std::string& t : {std::string(first), std::string(second)}) {
        U32(&b, static_cast<uint32_t>(t.size()));
        b.insert(b.end(), t.begin(), t.end());
    }
    U16(&b, 0);
    U16(&b, 1);
    U32(&b, 4);  // block sizes
    U32(&b, 4);
    U32(&b, 0);  // strings
    U32(&b, 0);
    U32(&b, 0);  // groups
    b.resize(b.size() + 8, 0);
    return b;
}

// The IDs a file gets, joined: "AS-NIF-001" or "AS-DDS-007,AS-DDS-008", "" for none.
std::string Ids(const std::string& ext, const Bytes& b, const std::string& path = {}) {
    std::set<std::string> ids;
    const size_t n = std::min(b.size(), skqe::assets::AssetBytesNeeded(ext));
    for (const AssetProblem& p : skqe::assets::CheckAsset(ext, b.data(), n, b.size(), path)) ids.insert(p.rule->id);
    std::string out;
    for (const auto& i : ids) out += (out.empty() ? "" : ",") + i;
    return out;
}

void TestRuleTable() {
    std::set<std::string> ids;
    for (const auto& r : skqe::assets::AssetRules()) {
        CHECK(ids.insert(r.id).second);
        CHECK(r.tier >= 1 && r.tier <= 4);
        CHECK(skqe::assets::IsCheckedAsset(r.type));
        CHECK(std::string(r.what).size() > 3 && std::string(r.why).size() > 3 && std::string(r.why).find('\n') == std::string::npos);
        // Tier 4: the two Skyrim LE checks, and a mesh or Havok file the game cannot load at all.
        const std::string id = r.id;
        CHECK((r.tier == 4) == (id == "AS-NIF-001" || id == "AS-NIF-002" || id == "AS-NIF-003" || id == "AS-HKX-001" || id == "AS-HKX-002"));
        // The script checks: a hard-coded id that depends on the load order and a computed one are warnings, the fixed official masters are tier 1.
        if (id.rfind("AS-PEX-", 0) == 0) {
            CHECK(std::string(r.type) == "pex" && r.tier == (id == "AS-PEX-003" ? 1 : 2));
            CHECK(id != "AS-PEX-004" || std::string(r.what) == "Game.GetForm with a literal FormID of 0x80000000 or above always returns None");
            CHECK(std::string(r.why).find("GetFormFromFile") != std::string::npos);
        }
    }
    CHECK(ids.size() == 20 && ids.count("AS-PEX-001") && ids.count("AS-PEX-002") && ids.count("AS-PEX-003") && ids.count("AS-PEX-004"));
}

// The AS-PEX-* classification of one call site, byte by byte.
void TestScriptCalls() {
    using skqe::assets::CheckScriptCall;
    using skqe::assets::ScriptFormCall;
    auto id = [&](const char* callee, const char* kind, uint32_t raw) {
        ScriptFormCall c;
        c.callee = callee;
        c.object = "Obj";
        c.function = "Fn";
        c.ip = 7;
        c.kind = kind;
        c.rawId = raw;
        AssetProblem p;
        return CheckScriptCall(c, &p) ? std::string(p.rule->id) : std::string("none");
    };
    for (uint32_t b : {0x00u, 0x01u, 0x02u, 0x03u, 0x04u}) CHECK(id("Game.GetForm", "literal", (b << 24) | 0x1234) == "AS-PEX-003");
    for (uint32_t b : {0x05u, 0x06u, 0x7Fu}) CHECK(id("Game.GetForm", "literal", (b << 24) | 0x1234) == "AS-PEX-001");
    for (uint32_t b : {0x80u, 0xFDu, 0xFEu, 0xFFu}) CHECK(id("Game.GetForm", "literal", (b << 24) | 0x1234) == "AS-PEX-004");
    for (uint32_t b : {0x05u, 0x06u, 0x7Fu, 0x80u, 0xFDu, 0xFEu, 0xFFu}) CHECK(id("Game.GetFormEx", "literal", (b << 24) | 0x1234) == "AS-PEX-001");
    // the edge of GetForm's signed int: 0x7FFFFFFF is the last id it takes
    CHECK(id("Game.GetForm", "literal", 0x7FFFFFFF) == "AS-PEX-001" && id("Game.GetForm", "literal", 0x80000000u) == "AS-PEX-004");
    CHECK(id("Game.GetForm", "literal", 0x80000001u) == "AS-PEX-004" && id("Game.GetFormEx", "literal", 0x80000001u) == "AS-PEX-001");
    CHECK(id("game.getform", "propagated", 0xFE000800u) == "AS-PEX-004" && id("Game.GetForm", "property_default", 0xFE000800u) == "AS-PEX-004");
    CHECK(id("game.getformex", "propagated", 0x04000800) == "AS-PEX-003" && id("GAME.GETFORM", "property_default", 0x05000800) == "AS-PEX-001");
    CHECK(id("Game.GetForm", "property-default", 0x00000800) == "AS-PEX-003");
    CHECK(id("Game.GetForm", "dynamic", 0) == "AS-PEX-002" && id("Game.GetFormEx", "dynamic", 0x05000800) == "AS-PEX-002");
    CHECK(id("Game.GetFormFromFile", "literal", 0x05000800) == "none" && id("MyLib.GetForm", "literal", 0x05000800) == "none" && id("GetForm", "literal", 0x05000800) == "none");
    ScriptFormCall c;
    c.callee = "Game.GetForm";
    c.object = "Obj";
    c.state = "Busy";
    c.function = "Fn";
    c.ip = 7;
    c.kind = "property_default";
    c.variable = "::MyId_var";
    c.rawId = 0x05012345;
    AssetProblem p;
    CHECK(CheckScriptCall(c, &p) && p.detail == "Game.GetForm(0x05012345) in Obj.Fn (state Busy), instruction 7 (the default of a property: the plugin can set another): load-order byte 05 "
                                                "(which plugin holds it depends on the load order); use Game.GetFormFromFile(0x012345, \"<plugin>.esp\")");
    // AS-PEX-004: the call, the literal, its byte and the advice
    c.state = "";
    c.kind = "literal";
    c.variable = "";
    const std::string never = "; Game.GetForm takes a signed int and cannot take a FormID of 0x80000000 or above, so this call always returns None; use Game.GetFormEx";
    auto detail = [&](uint32_t raw) {
        c.rawId = raw;
        AssetProblem q;
        return CheckScriptCall(c, &q) ? q.detail : std::string();
    };
    CHECK(detail(0x80000001u) == "Game.GetForm(0x80000001) in Obj.Fn, instruction 7: load-order byte 80" + never + ", or better Game.GetFormFromFile(0x000001, \"<plugin>.esp\")");
    CHECK(detail(0xFE005801u) == "Game.GetForm(0xFE005801) in Obj.Fn, instruction 7: load-order byte FE, light slot 0x005" + never + ", or better Game.GetFormFromFile(0x801, \"<plugin file name>\")");
    CHECK(detail(0xFF000800u) == "Game.GetForm(0xFF000800) in Obj.Fn, instruction 7: load-order byte FF" + never);
}

void TestNifChecks() {
    CHECK(Ids("nif", Cube()) == "");
    CHECK(Ids("nif", Nif("NiTriShape")) == "");  // legacy geometry without strips: SE loads it
    CHECK(Ids("nif", Nif("NiTriStrips")) == "AS-NIF-001");
    CHECK(Ids("nif", Chars("not a mesh at all, just text that goes on for a while\n")) == "AS-NIF-002");
    CHECK(Ids("nif", Bytes()) == "AS-NIF-002");
    Bytes cut = Cube();
    cut.resize(60);
    CHECK(Ids("nif", cut) == "AS-NIF-002");  // the header ends early
    cut = Cube();
    cut.resize(cut.size() - 100);
    CHECK(Ids("nif", cut) == "AS-NIF-002");  // the header is whole, the blocks are not
    CHECK(Ids("nif", Nif("NiTriShape", 11, 34)) == "AS-NIF-003");  // Fallout 3
    // Skinned and still NiTriShape: not converted for SE. A skinned BSTriShape is SE's own.
    CHECK(Ids("nif", Nif("NiSkinInstance", 12, 83, "NiTriShape")) == "AS-NIF-004");
    CHECK(Ids("nif", Nif("BSDismemberSkinInstance", 12, 83, "NiTriShape")) == "AS-NIF-004");
    CHECK(Ids("nif", Nif("NiSkinInstance", 12, 100, "BSTriShape")) == "");
    CHECK(Ids("nif", Nif("NiSkinInstance", 12, 83, "NiTriStrips")) == "AS-NIF-001");
}

void TestHkxChecks() {
    CHECK(Ids("hkx", Hkx(8)) == "");
    CHECK(Ids("hkx", Hkx(4)) == "AS-HKX-001");
    Bytes damaged = Hkx(4);
    SetU32(&damaged, 20, 200);  // too many sections
    CHECK(Ids("hkx", damaged) == "AS-HKX-001");  // still LE's
    damaged = Hkx(8);
    SetU32(&damaged, 20, 200);
    CHECK(Ids("hkx", damaged) == "AS-HKX-002");
    CHECK(Ids("hkx", Chars("<?xml version=\"1.0\" encoding=\"ascii\"?><hkpackfile></hkpackfile>                    ")) == "AS-HKX-002");
    CHECK(Ids("hkx", Chars(std::string(200, 'x'))) == "AS-HKX-002");
    CHECK(Ids("hkx", Bytes()) == "AS-HKX-002");
    CHECK(Ids("hkx", Hkx(4, false)) == "AS-HKX-002");  // a console's big-endian file is not LE
    CHECK(Ids("hkx", Tagfile()) == "AS-HKX-003");
}

void TestDdsChecks() {
    CHECK(Ids("dds", Dds({64, 64, 7})) == "");
    CHECK(Ids("dds", Dds({64, 64, 1})) == "");  // no mip chain is fine
    CHECK(Ids("dds", Dds({64, 64, 3})) == "");  // a partial one too
    CHECK(Ids("dds", Dds({256, 64, 9})) == "AS-DDS-008");
    CHECK(Ids("dds", Dds({1280, 720, 1})) == "AS-DDS-007,AS-DDS-008");
    CHECK(Ids("dds", Dds({6, 6, 1})) == "AS-DDS-004,AS-DDS-007");
    CHECK(Ids("dds", Dds({6, 6, 1, nullptr, 32})) == "AS-DDS-007");  // uncompressed: no rule of four
    CHECK(Ids("dds", Chars("PNG? no: " + std::string(200, 'x'))) == "AS-DDS-001");
    CHECK(Ids("dds", Bytes()) == "AS-DDS-001");
    Bytes shortHeader = Dds({64, 64, 1});
    shortHeader.resize(60);
    CHECK(Ids("dds", shortHeader) == "AS-DDS-001");
    CHECK(Ids("dds", Dds({0, 64, 1}, 0)) == "AS-DDS-001");
    CHECK(Ids("dds", Dds({64, 64, 7}, 100)) == "AS-DDS-002");
    CHECK(Ids("dds", Dds({64, 64, 7}, 2048)) == "AS-DDS-005");  // the largest mip is whole
    CHECK(Ids("dds", Dds({64, 64, 7}, static_cast<long long>(DdsData({64, 64, 7})) - 1)) == "AS-DDS-005");
    CHECK(Ids("dds", Dds({64, 64, 12})) == "AS-DDS-006");  // 64x64 has 7 levels
    CHECK(Ids("dds", Dds({64, 64, 1, "ZZZZ"}, 4096)) == "AS-DDS-003");
    CHECK(Ids("dds", Dds({32768, 32768, 1, "DXT1"}, 0)) == "AS-DDS-002,AS-DDS-003");
    CHECK(Ids("dds", Dds({64, 64, 1, nullptr, 24})) == "AS-DDS-009");
    CHECK(Ids("dds", Dds({64, 64, 1, nullptr, 24}), "textures\\actors\\character\\character assets\\tintmasks\\a.dds") == "");
    CHECK(Ids("dds", Dds({64, 64, 1, nullptr, 24}), "C:/mods/x/Textures/TintMasks/a.dds") == "");
    CHECK(Ids("dds", Dds({64, 64, 1, nullptr, 24}), "textures\\tintmasks.dds") == "AS-DDS-009");
    // A cube map needs six faces.
    DdsSpec cube{64, 64, 1, "DXT1", 0, 0xFE00};
    CHECK(Ids("dds", Dds(cube, static_cast<long long>(DdsData(cube)) * 6)) == "");
    CHECK(Ids("dds", Dds(cube)) == "AS-DDS-005");
    // Only the header is needed: the size says whether the file is long enough.
    const Bytes big = Dds({512, 512, 10});
    CHECK(skqe::assets::CheckAsset("dds", big.data(), 148, big.size()).empty());
}

void TestTierFilter() {
    using namespace skqe::checks;
    auto parse = [](const char* s) {
        TierSet t = 0;
        std::string err;
        return ParseTierFilter(s, &t, &err) ? t : 0u;
    };
    CHECK(parse("3") == TierBit(3));
    CHECK(parse("1,2,4") == (TierBit(1) | TierBit(2) | TierBit(4)));
    CHECK(parse("2-4") == kDefaultTiers);
    CHECK(parse("1,3-4") == (TierBit(1) | TierBit(3) | TierBit(4)));
    CHECK(parse("4,1-2,2") == (TierBit(1) | TierBit(2) | TierBit(4)));
    CHECK(parse("3-3") == TierBit(3));
    for (const char* bad : {"", "0", "5", "4-2", "1,,2", "1,", ",1", "a", "2-", "-2", "1 ,2", "12", "1-5", "1-2-3"}) {
        TierSet t = 77;
        std::string err;
        CHECK(!ParseTierFilter(bad, &t, &err) && t == 77 && err.find("--tier") == 0);
    }
    CHECK(TierSetText(kDefaultTiers) == "2-4");
    CHECK(TierSetText(parse("1,3-4")) == "1,3,4");
    CHECK(TierSetText(parse("1-4")) == "1-4");
    CHECK(TierSetText(parse("3")) == "3");
    CHECK(std::string(TierName(1)) == "benign" && std::string(TierName(4)) == "critical");
}

void Put(const fs::path& p, const Bytes& b) {
    std::error_code ec;
    fs::create_directories(skqe::platform::LongFsPath(p.parent_path()), ec);
    std::ofstream f(skqe::platform::LongFsPath(p), std::ios::binary);
    f.write(reinterpret_cast<const char*>(b.data()), static_cast<std::streamsize>(b.size()));
}

// check-assets with --json: the document, its exit code in *rc.
Value Json(const std::wstring& args, int* rc) {
    std::string err;
    const std::string out = nif_tests::RunSkqeeditRc(L"check-assets " + args + L" --json", rc, &err);
    Value v;
    std::string why;
    if (!ParseJson(out, &v, &why)) {
        printf("  check-assets %ls: not JSON (%s): %s%s\n", args.c_str(), why.c_str(), out.c_str(), err.c_str());
        return Value::Map();
    }
    return v;
}

int64_t Count(const Value& v, const char* key) {
    const Value* c = v.Find("checked");
    const Value* n = c ? c->Find(key) : nullptr;
    return n ? n->AsInt() : -1;
}

// "id file" of every finding, the file as its last part ("a.bsa:meshes\x.nif" for one in an archive).
std::set<std::string> Findings(const Value& v) {
    std::set<std::string> out;
    const Value* list = v.Find("findings");
    if (!list) return out;
    for (const Value& f : list->Items()) {
        std::string file = f.Find("file")->AsString();
        const size_t cut = file.find_last_of("\\/");
        if (cut != std::string::npos) file = file.substr(cut + 1);
        if (const Value* e = f.Find("entry")) file += ":" + e->AsString();
        out.insert(f.Find("id")->AsString() + " " + file);
    }
    return out;
}

// Scripts in files mode: loose and in an archive, every byte class, a computed id, a script the reader refuses; the tiers, exit codes, JSON, CSV.
void TestScriptFiles() {
    using namespace pexfx;
    const fs::path dir = TestTemp() / L"checkassets_pex";
    std::error_code ec;
    fs::remove_all(dir, ec);
    const fs::path mod = dir / L"mod";
    auto script = [&](const char* file, const char* name, const char* fn, std::vector<CallArg> args) {
        Put(mod / L"scripts" / skqe::platform::FromUtf8(file), Chars(ScriptOf(name, {{"Game", fn, std::move(args)}})));
    };
    script("lit00.pex", "Lit00", "GetForm", {N(0x00012345)});
    script("lit04.pex", "Lit04", "GetFormEx", {N(0x04000800)});
    script("lit05.pex", "Lit05", "GetForm", {N(0x05000800)});
    script("litfd.pex", "LitFd", "GetForm", {N(0xFD000800)});
    script("litfe.pex", "LitFe", "GetFormEx", {N(0xFE001801u)});
    script("comp.pex", "Comp", "GetForm", {V("::x")});
    Put(mod / L"scripts" / L"ok.pex", Chars(ScriptOf("Ok", {{"Game", "GetFormFromFile", {N(0x05000800), S("My.esp")}}})));
    Put(mod / L"scripts" / L"broken.pex", Chars("this is not a compiled script"));
    Put(mod / L"packed.bsa", eslify5::MakeBsa({{"scripts\\inbsa.pex", Chars(ScriptOf("InBsa", {{"Game", "GetForm", {N(0x06000800)}}}))},
                                               {"scripts\\inbsa00.pex", Chars(ScriptOf("InBsa00", {{"Game", "GetFormEx", {N(0x01000800)}}}))},
                                               {"scripts\\badinbsa.pex", Chars("not a script either")}}));
    int rc = -1;
    // Default tiers 2-4: the warnings only. Tier 2 never fails the run, a script the reader refuses is a note.
    Value v = Json(Q(mod), &rc);
    CHECK(rc == 0);
    CHECK(Count(v, "pex") == 9 && Count(v, "nif") == 0 && Count(v, "archives") == 1 && Count(v, "loose_files") == 8);
    CHECK(Findings(v) == (std::set<std::string>{"AS-PEX-001 lit05.pex", "AS-PEX-004 litfd.pex", "AS-PEX-001 litfe.pex", "AS-PEX-002 comp.pex", "AS-PEX-001 packed.bsa:scripts\\inbsa.pex"}));
    if (const Value* list = v.Find("findings"))
        for (const Value& f : list->Items()) CHECK(f.Find("tier")->AsInt() == 2 && f.Find("loaded")->AsString() == "unknown");
    CHECK(v.Find("notes") && v.Find("notes")->Items().size() == 1 && v.Find("notes")->Items()[0].AsString().rfind("2 script(s) could not be read by the Papyrus reader", 0) == 0);
    CHECK(v.Find("errors") && v.Find("errors")->Items().empty());
    // The wording of a finding: the script, where, the literal with its byte, the advice.
    {
        std::string lit05, comp, fe;
        for (const Value& f : v.Find("findings")->Items()) {
            const std::string file = f.Find("file")->AsString();
            if (file.find("lit05.pex") != std::string::npos) lit05 = f.Find("detail")->AsString();
            if (file.find("comp.pex") != std::string::npos) comp = f.Find("detail")->AsString();
            if (file.find("litfe.pex") != std::string::npos) fe = f.Find("detail")->AsString();
        }
        CHECK(lit05 == "Game.GetForm(0x05000800) in Lit05.OnInit, instruction 0: load-order byte 05 (which plugin holds it depends on the load order); use Game.GetFormFromFile(0x000800, \"<plugin>.esp\")");
        CHECK(comp == "Game.GetForm(<computed FormID>) in Comp.OnInit, instruction 0: the argument is not a constant, so its load-order byte cannot be checked statically; if it is built from a hard-coded id, "
                      "use Game.GetFormFromFile(<object id>, \"<plugin>.esp\"); Game.GetForm cannot take ids of 0x80000000 or above (light-plugin FE ids included), so if the id can reach them use Game.GetFormEx");
        CHECK(Has(fe, "Game.GetFormEx(0xFE001801) in LitFe.OnInit") && Has(fe, "light slot 0x001") && Has(fe, "Game.GetFormFromFile(0x801, \"<plugin file name>\")"));
    }
    // Tier 1 (the reliable ones: the official masters' bytes) shows only when asked; --strict does not change what tier 2 does.
    v = Json(Q(mod) + L" --tier 1", &rc);
    CHECK(rc == 0 && Findings(v) == (std::set<std::string>{"AS-PEX-003 lit00.pex", "AS-PEX-003 lit04.pex", "AS-PEX-003 packed.bsa:scripts\\inbsa00.pex"}));
    v = Json(Q(mod) + L" --tier 1-4 --strict", &rc);
    CHECK(rc == 0 && Findings(v).size() == 8);
    CHECK(v.Find("counts") && v.Find("counts")->Items().size() == 4);
    v = Json(Q(mod) + L" --summary", &rc);
    CHECK(rc == 0 && !v.Find("findings") && v.Find("counts")->Items().size() == 4);
    // One script named alone, and the same file named twice is read once.
    v = Json(Q(mod / L"scripts" / L"lit05.pex") + L" " + Q(mod / L"scripts" / L"lit05.pex"), &rc);
    CHECK(rc == 0 && Findings(v) == (std::set<std::string>{"AS-PEX-001 lit05.pex"}) && Count(v, "pex") == 1);
    // The text report.
    std::string err;
    const std::string text = nif_tests::RunSkqeeditRc(L"check-assets " + Q(mod), &rc, &err);
    CHECK(rc == 0 && Has(text, "tier 2 warning  AS-PEX-001") && Has(text, "tier 2 warning  AS-PEX-002") && Has(text, "tier 2 warning  AS-PEX-004") && Has(text, "Game.GetFormFromFile(<object id>") && Has(text, " pex ("));
    // CSV: the usual columns.
    const fs::path csv = dir / L"pex.csv";
    nif_tests::RunSkqeeditRc(L"check-assets " + Q(mod) + L" --csv " + Q(csv), &rc, &err);
    {
        std::ifstream f(csv, std::ios::binary);
        std::stringstream ss;
        ss << f.rdbuf();
        const std::string t = ss.str();
        CHECK(t.rfind("tier,id,file,entry,detail,what,loaded,via,records\n", 0) == 0 && Has(t, "2,AS-PEX-002,") && Has(t, ",unknown,,\n"));
    }
    // A plugin means its archive: the script in Mine.bsa is read.
    const fs::path data = dir / L"data";
    Put(data / L"Mine.esp", Chars("TES4"));
    Put(data / L"Mine.bsa", eslify5::MakeBsa({{"scripts\\mine.pex", Chars(ScriptOf("Mine", {{"Game", "GetForm", {N(0x05000800)}}}))}}));
    v = Json(Q(data / L"Mine.esp"), &rc);
    CHECK(rc == 0 && Findings(v) == (std::set<std::string>{"AS-PEX-001 Mine.bsa:scripts\\mine.pex"}) && Count(v, "pex") == 1);
    // What the real reader makes of the other operand kinds, a call in a named state and one in a property accessor.
    const fs::path kinds = dir / L"kinds";
    auto one = [&](const char* name, const std::vector<Var>& vars, const std::vector<Fn>& fns) {
        Put(kinds / L"scripts" / (skqe::platform::FromUtf8(name) + L".pex"), Chars(ScriptWith(name, vars, fns)));
    };
    auto getForm = [](CallArg a) { return Call({"Game", "GetForm", {std::move(a)}}); };
    one("prop", {}, {{"OnInit", {Assign("::id", N(0x05000800)), getForm(V("::id"))}}});
    // a jump lands on the call and there is a second write: not known
    one("joined", {}, {{"OnInit", {Assign("::id", N(0x05000800)), Jmp(2), Assign("::id", N(0x05000801)), getForm(V("::id"))}}});
    one("cast", {}, {{"OnInit", {Cast("::id", N(0x05000800)), getForm(V("::id"))}}});
    one("autoprop", {{"::MyId_var", 0x05000800}}, {{"OnInit", {getForm(V("::MyId_var"))}}});
    one("plainvar", {{"myId", 0x05000800}}, {{"OnInit", {getForm(V("myId"))}}});
    one("litff", {}, {{"OnInit", {getForm(N(0xFF000800u))}}});
    one("stated", {}, {{"OnActivate", {getForm(N(0x05000800))}, "Busy"}});
    one("getter", {}, {{"Target", {getForm(N(0x05000800))}, "", true}});
    v = Json(Q(kinds), &rc);
    std::map<std::string, std::string> got;
    if (const Value* list = v.Find("findings"))
        for (const Value& f : list->Items()) {
            const std::string file = f.Find("file")->AsString();
            const size_t at = file.find_last_of("/\\");
            got[file.substr(at == std::string::npos ? 0 : at + 1)] = f.Find("id")->AsString() + " " + f.Find("detail")->AsString();
        }
    const std::string advice = ": load-order byte 05 (which plugin holds it depends on the load order); use Game.GetFormFromFile(0x000800, \"<plugin>.esp\")";
    const std::string computed = ": the argument is not a constant";
    CHECK(rc == 0 && got.size() == 8);
    CHECK(got["prop.pex"] == "AS-PEX-001 Game.GetForm(0x05000800) in prop.OnInit, instruction 1" + advice);
    CHECK(Has(got["joined.pex"], "AS-PEX-002 ") && Has(got["joined.pex"], "instruction 3" + computed));
    CHECK(Has(got["cast.pex"], "AS-PEX-002 ") && Has(got["cast.pex"], "instruction 1" + computed));
    CHECK(got["autoprop.pex"] == "AS-PEX-001 Game.GetForm(0x05000800) in autoprop.OnInit, instruction 0 (the default of a property: the plugin can set another)" + advice);
    CHECK(got["plainvar.pex"] == "AS-PEX-001 Game.GetForm(0x05000800) in plainvar.OnInit, instruction 0 (a script variable's initial value)" + advice);
    CHECK(got["litff.pex"] == "AS-PEX-004 Game.GetForm(0xFF000800) in litff.OnInit, instruction 0: load-order byte FF; Game.GetForm takes a signed int and cannot take a FormID of 0x80000000 or "
                              "above, so this call always returns None; use Game.GetFormEx");
    CHECK(got["stated.pex"] == "AS-PEX-001 Game.GetForm(0x05000800) in stated.OnActivate (state Busy), instruction 0" + advice);
    CHECK(got["getter.pex"] == "AS-PEX-001 Game.GetForm(0x05000800) in getter.Target.get, instruction 0" + advice);
    // The edge of GetForm's signed int, through the real reader (the pex literal is stored signed): 0x7F.., 0x80000000 and
    // 0x80000001, 0xFE.., 0xFF.. for both calls.
    const fs::path limit = dir / L"limit";
    const std::pair<const char*, uint32_t> ids[] = {{"7f", 0x7F000800u}, {"80", 0x80000000u}, {"81", 0x80000001u}, {"fe", 0xFE000800u}, {"ff", 0xFF000800u}};
    for (const auto& [tag, raw] : ids)
        for (const char* fn : {"GetForm", "GetFormEx"}) {
            const std::string name = std::string(fn) + "_" + tag;
            Put(limit / L"scripts" / (skqe::platform::FromUtf8(name) + L".pex"), Chars(ScriptOf(name.c_str(), {{"Game", fn, {N(raw)}}})));
        }
    v = Json(Q(limit), &rc);
    CHECK(rc == 0 && Count(v, "pex") == 10);
    CHECK(Findings(v) == (std::set<std::string>{"AS-PEX-001 GetForm_7f.pex", "AS-PEX-004 GetForm_80.pex", "AS-PEX-004 GetForm_81.pex", "AS-PEX-004 GetForm_fe.pex", "AS-PEX-004 GetForm_ff.pex",
                                               "AS-PEX-001 GetFormEx_7f.pex", "AS-PEX-001 GetFormEx_80.pex", "AS-PEX-001 GetFormEx_81.pex", "AS-PEX-001 GetFormEx_fe.pex", "AS-PEX-001 GetFormEx_ff.pex"}));
    if (const Value* list = v.Find("findings"))
        for (const Value& f : list->Items())
            if (f.Find("id")->AsString() == "AS-PEX-004") CHECK(f.Find("tier")->AsInt() == 2 && Has(f.Find("detail")->AsString(), "always returns None"));
    v = Json(Q(limit) + L" --summary", &rc);
    CHECK(rc == 0 && v.Find("counts") && v.Find("counts")->Items().size() == 2);
    fs::remove_all(dir, ec);
}

void TestCommand() {
    const fs::path dir = TestTemp() / L"checkassets";
    std::error_code ec;
    fs::remove_all(dir, ec);
    const fs::path mod = dir / L"mod";
    Put(mod / L"meshes" / L"good.nif", Cube());
    Put(mod / L"meshes" / L"deep" / L"er" / L"old.NIF", Nif("NiTriStrips"));
    Put(mod / L"meshes" / L"anim.hkx", Hkx(8));
    Put(mod / L"textures" / L"wide.dds", Dds({256, 64, 1}));
    Put(mod / L"textures" / L"bad.dds", Chars(std::string(200, 'x')));
    Put(mod / L"readme.txt", Chars("not an asset"));
    Put(mod / L"packed.bsa", eslify5::MakeBsa({{"meshes\\a\\le.hkx", Hkx(4)}, {"meshes\\a\\se.hkx", Hkx(8)}, {"textures\\t\\cut.dds", Dds({64, 64, 7}, 2048)},
                                               {"sound\\x.wav", Chars("no")}}));
    int rc = -1;
    // A folder: loose files and its archive; default tiers 2-4; a tier 4 finding fails.
    Value v = Json(Q(mod), &rc);
    CHECK(rc == 1);
    CHECK(Count(v, "nif") == 2 && Count(v, "hkx") == 3 && Count(v, "dds") == 3 && Count(v, "archives") == 1 && Count(v, "loose_files") == 5);
    CHECK(Findings(v) == (std::set<std::string>{"AS-NIF-001 old.NIF", "AS-HKX-001 packed.bsa:meshes\\a\\le.hkx", "AS-DDS-001 bad.dds",
                                                "AS-DDS-005 packed.bsa:textures\\t\\cut.dds"}));
    CHECK(v.Find("tiers") && v.Find("tiers")->AsString() == "2-4");
    // Highest tier first.
    if (const Value* list = v.Find("findings"); list && list->Items().size() == 4) {
        CHECK(list->Items()[0].Find("tier")->AsInt() == 4 && list->Items()[3].Find("tier")->AsInt() == 2);
        CHECK(list->Items()[0].Find("tier_name")->AsString() == "critical");
    }
    // The counts name the hidden tier 1 finding too.
    bool hidden = false;
    if (const Value* counts = v.Find("counts"))
        for (const Value& c : counts->Items())
            if (c.Find("id")->AsString() == "AS-DDS-008") hidden = !c.Find("shown")->AsBool() && c.Find("files")->AsInt() == 1;
    CHECK(hidden);
    // The filter, and what fails: only a reported tier 4; with --strict a reported tier 3 too.
    v = Json(Q(mod) + L" --tier 3", &rc);
    CHECK(rc == 0 && Findings(v) == (std::set<std::string>{"AS-DDS-001 bad.dds"}));
    v = Json(Q(mod) + L" --tier 3 --strict", &rc);
    CHECK(rc == 1);
    v = Json(Q(mod) + L" --tier 1-2", &rc);
    CHECK(rc == 0 && Findings(v) == (std::set<std::string>{"AS-DDS-008 wide.dds", "AS-DDS-005 packed.bsa:textures\\t\\cut.dds"}));
    v = Json(Q(mod) + L" --tier 1,4", &rc);
    CHECK(rc == 1 && Findings(v).size() == 3);
    // A mesh or Havok file the game cannot load is tier 4: exit 1 without --strict.
    {
        const fs::path unl = dir / L"unloadable";
        Put(unl / L"junk.nif", Chars("not a mesh at all, just text that goes on for a while\n"));
        Put(unl / L"fo3.nif", Nif("NiTriShape", 11, 34));
        Put(unl / L"xml.hkx", Chars(std::string(200, 'x')));
        v = Json(Q(unl), &rc);
        CHECK(rc == 1 && Findings(v) == (std::set<std::string>{"AS-NIF-002 junk.nif", "AS-NIF-003 fo3.nif", "AS-HKX-002 xml.hkx"}));
        if (const Value* list = v.Find("findings"))
            for (const Value& f : list->Items()) CHECK(f.Find("tier")->AsInt() == 4);
        v = Json(Q(unl / L"junk.nif"), &rc);
        CHECK(rc == 1);
    }
    // --summary: no list.
    v = Json(Q(mod) + L" --summary", &rc);
    CHECK(rc == 1 && !v.Find("findings") && v.Find("counts"));
    // One thread finds the same.
    CHECK(Findings(Json(Q(mod) + L" --threads 1", &rc)) == Findings(Json(Q(mod), &rc)));
    // Single files; strict on a clean one is clean.
    v = Json(Q(mod / L"meshes" / L"good.nif") + L" " + Q(mod / L"meshes" / L"anim.hkx") + L" --strict", &rc);
    CHECK(rc == 0 && Findings(v).empty() && Count(v, "nif") == 1 && Count(v, "hkx") == 1);
    // The same file named twice is checked once.
    v = Json(Q(mod / L"packed.bsa") + L" " + Q(mod / L"packed.bsa"), &rc);
    CHECK(rc == 1 && Count(v, "hkx") == 2 && Count(v, "archives") == 1);
    // The text report.
    std::string err;
    std::string out = nif_tests::RunSkqeeditRc(L"check-assets " + Q(mod), &rc, &err);
    CHECK(rc == 1 && out.find("tier 4 critical  AS-NIF-001") != std::string::npos && out.find("old.NIF") != std::string::npos);
    CHECK(out.find("findings in tiers 2-4: 4 (1 more in other tiers: --tier 1-4)") != std::string::npos);

    // CSV.
    const fs::path csv = dir / L"report.csv";
    nif_tests::RunSkqeeditRc(L"check-assets " + Q(mod) + L" --csv " + Q(csv), &rc, &err);
    CHECK(rc == 1);
    const std::string table = eslify5::TextOf(csv);
    CHECK(table.rfind("tier,id,file,entry,detail,what,loaded,via,records\n", 0) == 0 && std::count(table.begin(), table.end(), '\n') == 5);
    CHECK(table.find("4,AS-HKX-001,") != std::string::npos && table.find("meshes\\a\\le.hkx") != std::string::npos);

    // The report file never lands in a game folder, in --data, or on a name of a game file.
    const fs::path game = dir / L"game" / L"Skyrim Special Edition" / L"Data";
    fs::create_directories(game, ec);
    out = nif_tests::RunSkqeeditRc(L"check-assets " + Q(mod) + L" --csv " + Q(game / L"r.csv"), &rc, &err);
    CHECK(rc == 2 && out.empty() && err.find("refused") != std::string::npos && !fs::exists(game / L"r.csv"));
    out = nif_tests::RunSkqeeditRc(L"check-assets " + Q(mod) + L" --data " + Q(mod) + L" --csv " + Q(mod / L"sub" / L"r.csv"), &rc, &err);
    CHECK(rc == 2 && err.find("inside --data") != std::string::npos && !fs::exists(mod / L"sub"));
    const Bytes before = ReadBytes(mod / L"packed.bsa");
    out = nif_tests::RunSkqeeditRc(L"check-assets " + Q(mod) + L" --csv " + Q(mod / L"packed.bsa"), &rc, &err);
    CHECK(rc == 2 && err.find("name of a game") != std::string::npos && ReadBytes(mod / L"packed.bsa") == before);

    // Usage and inputs that cannot be checked: exit 2, nothing on stdout.
    for (const std::wstring& bad : {std::wstring(L""), Q(mod) + L" --tier 5", Q(mod) + L" --tier", Q(mod) + L" --nope", Q(dir / L"missing"),
                                    Q(mod / L"readme.txt"), Q(mod) + L" --threads many", std::wstring(L"Missing.esp --data ") + Q(mod)}) {
        out = nif_tests::RunSkqeeditRc(L"check-assets " + bad, &rc, &err);
        CHECK(rc == 2 && out.empty() && !err.empty());
    }
    // An archive that is not one: said, exit 2; with a failing finding beside it, exit 1.
    Put(dir / L"broken.bsa", Chars("this is no archive"));
    v = Json(Q(dir / L"broken.bsa"), &rc);
    CHECK(rc == 2 && v.Find("errors") && v.Find("errors")->Items().size() == 1);
    v = Json(Q(dir / L"broken.bsa") + L" " + Q(mod), &rc);
    CHECK(rc == 1);

    // A plugin: <name>.bsa, <name> - Textures.bsa and its FaceGen folders; nothing else beside it.
    const fs::path data = dir / L"Data";
    Put(data / L"My Mod.esp", Chars("TES4"));
    Put(data / L"My Mod.bsa", eslify5::MakeBsa({{"meshes\\m\\a.nif", Nif("NiTriStrips")}}));
    Put(data / L"My Mod - Textures.bsa", eslify5::MakeBsa({{"textures\\m\\a.dds", Dds({6, 6, 1})}}));
    Put(data / L"Other.bsa", eslify5::MakeBsa({{"meshes\\o\\a.hkx", Hkx(4)}}));
    Put(data / L"meshes" / L"actors" / L"character" / L"facegendata" / L"facegeom" / L"My Mod.esp" / L"00000800.nif", Nif("NiTriStrips"));
    Put(data / L"textures" / L"actors" / L"character" / L"facegendata" / L"facetint" / L"My Mod.esp" / L"00000800.dds", Dds({64, 64, 1}));
    Put(data / L"meshes" / L"actors" / L"character" / L"facegendata" / L"facegeom" / L"Other.esp" / L"00000801.nif", Nif("NiTriStrips"));
    Put(data / L"meshes" / L"loose.nif", Nif("NiTriStrips"));
    const std::set<std::string> mine = {"AS-NIF-001 My Mod.bsa:meshes\\m\\a.nif", "AS-DDS-004 My Mod - Textures.bsa:textures\\m\\a.dds", "AS-NIF-001 00000800.nif"};
    v = Json(Q(data / L"My Mod.esp"), &rc);
    CHECK(rc == 1 && Findings(v) == mine && Count(v, "nif") == 2 && Count(v, "dds") == 2 && Count(v, "archives") == 2);
    // A bare name is looked for in --data.
    v = Json(L"\"My Mod.esp\" --data " + Q(data), &rc);
    CHECK(rc == 1 && Findings(v) == mine);
    Put(data / L"Empty.esp", Chars("TES4"));
    v = Json(Q(data / L"Empty.esp"), &rc);
    CHECK(rc == 0 && v.Find("notes") && v.Find("notes")->Items().size() == 1);

    // A path over 260 characters is read.
    fs::path deep = dir / L"long";
    for (int i = 0; i < 6; ++i) deep /= std::wstring(50, static_cast<wchar_t>(L'a' + i));
    Put(deep / L"old.nif", Nif("NiTriStrips"));
    v = Json(Q(dir / L"long"), &rc);
    CHECK(rc == 1 && Findings(v) == (std::set<std::string>{"AS-NIF-001 old.nif"}));
    fs::remove_all(skqe::platform::LongFsPath(dir / L"long"), ec);

    // The list of checks.
    out = nif_tests::RunSkqeeditRc(L"check-assets --list-checks", &rc, &err);
    CHECK(rc == 0);
    for (const auto& r : skqe::assets::AssetRules()) CHECK(out.find(r.id) != std::string::npos);
    fs::remove_all(dir, ec);
}

void Run() {
    TestRuleTable();
    TestTierFilter();
    TestNifChecks();
    TestHkxChecks();
    TestDdsChecks();
    TestScriptCalls();
    TestScriptFiles();
    TestCommand();
}

}  // namespace checkassets_tests

void RunCheckAssetsTests() { checkassets_tests::Run(); }
