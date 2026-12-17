// Unit tests: hand-built plugins and strings files, valid and damaged. Every
// damaged input must be refused or skipped cleanly, never crash or allocate
// what the file claims. build-assets: its readers on synthetic bytes (every
// truncation), path rules, and winners on a fixture tree (a Data folder with
// hardlinks, staging folders, BSAs, an MO2 instance) in %TEMP%.
//
//   skqe_tests [patterns.json]   (default: patterns.json next to the exe)
#ifdef _WIN32
#include <windows.h>  // a few checks only Windows can make (sharing modes)
#endif
#include "platform/platform.h"
#include "test_fs.h"
#include "platform/sqlite_open.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <random>
#include <set>
#include <sstream>
#include <thread>
#include <atomic>
#include <string>
#include <vector>

#include "asset_build.h"
#include "db_build.h"
#include "asset_readers.h"
#include "asset_search.h"
#include "db_build.h"
#include "db_schema.h"
#include "dbq.h"
#include "export_request.h"
#include "inflate.h"
#include "plugin.h"
#include "sqlite3.h"
#include "staging_find.h"
#include "settings.h"
#include "string_tables.h"
#include "test_db_sync.inc"
#include "test_db_watch.inc"

using namespace skqe;

namespace {

int g_failed = 0, g_passed = 0, g_skipped = 0;

// A test (or part of one) that cannot run here (no test server, say): prints why and is counted in the last line.
#define SKIP_TEST(...)          \
    do {                        \
        ++g_skipped;            \
        printf("  (skipped: "); \
        printf(__VA_ARGS__);    \
        printf(")\n");          \
    } while (0)

#define CHECK(cond)                                                       \
    do {                                                                  \
        if (cond) {                                                       \
            ++g_passed;                                                   \
        } else {                                                          \
            ++g_failed;                                                   \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        }                                                                 \
    } while (0)

// Little-endian byte builder for plugin structures.
struct Bytes {
    std::vector<uint8_t> b;
    Bytes& raw(const void* p, size_t n) {
        if (p && n) b.insert(b.end(), static_cast<const uint8_t*>(p), static_cast<const uint8_t*>(p) + n);
        return *this;
    }
    Bytes& sig(const char* s) { return raw(s, 4); }
    Bytes& u8(uint8_t v) { return raw(&v, 1); }
    Bytes& u16(uint16_t v) { return raw(&v, 2); }
    Bytes& u32(uint32_t v) { return raw(&v, 4); }
    Bytes& f32(float v) { return raw(&v, 4); }
    Bytes& add(const Bytes& o) { return raw(o.b.data(), o.b.size()); }
    size_t size() const { return b.size(); }
};

Bytes Sub(const char* sig, const Bytes& data) {
    Bytes s;
    s.sig(sig).u16(static_cast<uint16_t>(data.size())).add(data);
    return s;
}

Bytes Zstring(const char* text) {
    Bytes s;
    return s.raw(text, strlen(text) + 1);
}

Bytes Rec(const char* type, uint32_t formId, const Bytes& body, uint32_t flags = 0) {
    Bytes r;
    r.sig(type).u32(static_cast<uint32_t>(body.size())).u32(flags).u32(formId).u32(0).u16(44).u16(0).add(body);
    return r;
}

Bytes Group(const char* label, uint32_t type, const Bytes& content, uint32_t sizeOverride = 0) {
    Bytes g;
    g.sig("GRUP").u32(sizeOverride ? sizeOverride : static_cast<uint32_t>(24 + content.size())).raw(label, 4).u32(type);
    g.u32(0).u32(0).add(content);
    return g;
}

Bytes Header(const std::vector<const char*>& masters) {
    Bytes hedr;
    hedr.f32(1.71f).u32(1).u32(0x801);
    Bytes body = Sub("HEDR", hedr);
    for (const char* m : masters) body.add(Sub("MAST", Zstring(m))).add(Sub("DATA", Bytes().u32(0).u32(0)));
    return Rec("TES4", 0, body);
}

Bytes Weapon(uint32_t formId, const char* edid, uint16_t damage) {
    Bytes data;
    data.u32(25).f32(9.0f).u16(damage);
    return Rec("WEAP", formId, Sub("EDID", Zstring(edid)).add(Sub("DATA", data)));
}

#include "test_dbq_fields.inc"

std::unique_ptr<Plugin> Load(const Bytes& b, const PatternCatalog& cat, std::string* err) {
    err->clear();
    return Plugin::FromMemory(b.b.data(), b.size(), "Test.esp", cat, err);
}

const Field* FindField(const std::vector<Field>& fs, const char* sig) {
    for (const auto& f : fs)
        if (f.sig == sig) return &f;
    return nullptr;
}

// zlib stream with one stored (uncompressed) block, which the inflater must
// accept like any other.
Bytes StoredZlib(const Bytes& data) {
    Bytes z;
    z.u8(0x78).u8(0x01).u8(0x01).u16(static_cast<uint16_t>(data.size())).u16(static_cast<uint16_t>(~data.size()));
    z.add(data);
    uint32_t a = 1, b = 0;
    for (uint8_t c : data.b) {
        a = (a + c) % 65521;
        b = (b + a) % 65521;
    }
    uint32_t adler = (b << 16) | a;
    return z.u8(adler >> 24).u8((adler >> 16) & 0xFF).u8((adler >> 8) & 0xFF).u8(adler & 0xFF);
}

// TES4 header facts, including an ONAM too large for a 16-bit size (XXXX), with
// INTV and INCC after it.
void TestTextDecoding() {
    auto text = [](const std::string& s) {
        return TextToUtf8(reinterpret_cast<const uint8_t*>(s.data()), s.size());
    };
    CHECK(text("") == "");
    CHECK(text("Iron Sword") == "Iron Sword");
    CHECK(text("T\xC3\xA9st \xE2\x82\xAC") == "T\xC3\xA9st \xE2\x82\xAC");  // valid UTF-8 stays
    CHECK(text("\xDCnicode \xC4\xD6") == "\xC3\x9Cnicode \xC3\x84\xC3\x96");  // Windows-1252
    CHECK(text("\x80 \x93hi\x94 \x85") == "\xE2\x82\xAC \xE2\x80\x9Chi\xE2\x80\x9D \xE2\x80\xA6");
    CHECK(text("\x81") == "\xC2\x81");  // undefined in Windows-1252, but not lost
    CHECK(text("caf\xC3") == "caf\xC3\x83");  // cut off UTF-8 isn't UTF-8
    CHECK(text("\xC3\xA9 \xE9") == "\xC3\x83\xC2\xA9 \xC3\xA9");  // one bad byte: the whole string is 1252
    CHECK(text("\xED\xA0\x80").find("\xEF\xBF\xBD") == std::string::npos);  // no replacement characters
    for (int b = 0x80; b <= 0xFF; ++b) {
        const std::string one(1, static_cast<char>(b));
        CHECK(IsValidUtf8(reinterpret_cast<const uint8_t*>(text(one).data()), text(one).size()));
    }
}

void TestHeaderFacts(const PatternCatalog& cat) {
    Bytes hedr;
    hedr.f32(1.70f).u32(5).u32(0x1234);
    Bytes onam;
    for (uint32_t i = 0; i < 20000; ++i) onam.u32(i);
    Bytes body = Sub("HEDR", hedr).add(Sub("CNAM", Zstring("Someone")));
    body.add(Sub("MAST", Zstring("Skyrim.esm"))).add(Sub("DATA", Bytes().u32(0x89ABCDEF).u32(1)));
    body.add(Sub("MAST", Zstring("Update.esm"))).add(Sub("DATA", Bytes().u32(0).u32(0)));
    body.add(Sub("XXXX", Bytes().u32(static_cast<uint32_t>(onam.size()))));
    body.sig("ONAM").u16(0).add(onam);
    body.add(Sub("INTV", Bytes().u32(7))).add(Sub("INCC", Bytes().u32(9)));
    std::string err;
    {
        // A plugin name outside ASCII is UTF-8 in FormKeys (JSON must stay valid).
        Bytes own = Header({});
        auto named = Plugin::FromMemory(own.b.data(), own.size(), "T\xE9st.esp", cat, &err);
        CHECK(named != nullptr);
        if (named) {
            CHECK(named->nameUtf8() == "T\xC3\xA9st.esp");
            CHECK(named->FormKey(0x000800) == "T\xC3\xA9st.esp:000800");
        }
    }
    auto plugin = Load(Rec("TES4", 0, body, 0x281), cat, &err);
    CHECK(plugin != nullptr);
    if (!plugin) return;
    const PluginHeader& h = plugin->info();
    CHECK(h.version > 1.69f && h.version < 1.71f);
    CHECK(h.flags == 0x281 && h.esm && h.esl && h.localized);
    CHECK(h.nextObjectId == 0x1234 && h.numRecords == 5);
    CHECK(plugin->header().formVersion == 44);
    CHECK(h.author == "Someone");
    CHECK(plugin->masters().size() == 2 && h.masterSizes.size() == 2);
    CHECK(h.masterSizes[0] == 0x189ABCDEFull && h.masterSizes[1] == 0);
    CHECK(h.overrideCount == 20000);
    CHECK(h.intv && *h.intv == 7);
    CHECK(h.incc && *h.incc == 9);

    // A header without them, and an XXXX claiming more than the header holds.
    auto plain = Load(Header({}), cat, &err);
    CHECK(plain != nullptr);
    if (plain) CHECK(plain->info().overrideCount == 0 && !plain->info().intv && !plain->info().incc);
    Bytes lie = Sub("HEDR", hedr).add(Sub("XXXX", Bytes().u32(0xFFFFFFFF)));
    lie.sig("ONAM").u16(0);
    auto bad = Load(Rec("TES4", 0, lie), cat, &err);
    if (bad) CHECK(bad->info().overrideCount == 0);
}

// xEdit's names for subrecords: WEAP NAM7 is the loop sound, not a second "Attack Fail Sound" like TNAM.
void TestWeaponSoundNames(const PatternCatalog& cat) {
    CHECK(cat.Display("WEAP", "NAM7") == "Attack Loop Sound");
    CHECK(cat.Display("WEAP", "TNAM") == "Attack Fail Sound");
}

void TestExportRequest() {
    std::vector<ExportTarget> t;
    std::string err;
    std::string text =
        "\xEF\xBB\xBF# a comment\r\n\r\n[Skyrim.esm]\r\nSkyrim.esm:0132AA, Skyrim.esm:01367B\r\n  00012EB7 000800\r\n"
        "[C:\\mods\\My Mod [v2].esp]\nMy Mod [v2].esp:000800 , Skyrim.esm:01,\n[Empty.esp]\n";
    CHECK(ParseExportRequest(text, &t, &err));
    CHECK(t.size() == 3);
    if (t.size() == 3) {
        CHECK(t[0].plugin == "Skyrim.esm" && t[0].forms.size() == 4);
        if (t[0].forms.size() == 4)
            CHECK(t[0].forms[1] == "Skyrim.esm:01367B" && t[0].forms[2] == "00012EB7" && t[0].forms[3] == "000800");
        CHECK(t[1].plugin == "C:\\mods\\My Mod [v2].esp" && t[1].forms.size() == 2);
        if (t[1].forms.size() == 2) CHECK(t[1].forms[0] == "My Mod [v2].esp:000800");
        CHECK(t[2].plugin == "Empty.esp" && t[2].forms.empty());
    }
    std::vector<ExportTarget> none;
    CHECK(!ParseExportRequest("000800\n[A.esp]\n", &none, &err));
    none.clear();
    CHECK(!ParseExportRequest("[A.esp\n", &none, &err));
    none.clear();
    CHECK(!ParseExportRequest("# nothing\n", &none, &err));
}

void TestValidPlugin(const PatternCatalog& cat) {
    Bytes p = Header({"Skyrim.esm"});
    p.add(Group("WEAP", 0, Weapon(0x01000800, "TestSword", 7).add(Weapon(0x00012EB7, "IronSword", 9))));
    std::string err;
    auto plugin = Load(p, cat, &err);
    CHECK(plugin != nullptr);
    if (!plugin) return;
    CHECK(plugin->masters().size() == 1 && plugin->masters()[0] == "Skyrim.esm");
    CHECK(plugin->records().size() == 3);  // TES4 + 2
    const Record* r = plugin->Find(0x01000800);
    CHECK(r != nullptr);
    if (!r) return;
    auto fields = plugin->Fields(*r);
    const Field* edid = FindField(fields, "EDID");
    const Field* data = FindField(fields, "DATA");
    CHECK(edid && edid->decoded && edid->value.AsString() == "TestSword");
    CHECK(data && data->decoded);
    if (data && data->decoded) {
        const Value* dmg = data->value.Find("damage");
        CHECK(dmg && dmg->AsInt() == 7);
    }
    CHECK(plugin->FormKey(0x00012EB7) == "Skyrim.esm:012EB7");
    CHECK(plugin->FormKey(0x01000800) == "Test.esp:000800");

    // Header facts.
    const PluginHeader& h = plugin->info();
    CHECK(h.version > 1.70f && h.version < 1.72f);
    CHECK(h.numRecords == 1 && h.nextObjectId == 0x801);
    CHECK(!h.esm && !h.esl && !h.localized && !h.master && !h.light);

    // A Windows-1252 master name comes out as UTF-8 too.
    Bytes accented = Header({"Caf\xE9.esm"});
    accented.add(Group("WEAP", 0, Weapon(0x01000800, "A", 1)));
    auto pa = Load(accented, cat, &err);
    CHECK(pa && pa->masters()[0] == "Caf\xE9.esm" && pa->mastersUtf8()[0] == "Caf\xC3\xA9.esm");
}

void TestDamagedStructure(const PatternCatalog& cat) {
    std::string err;
    Bytes good = Header({}).add(Group("WEAP", 0, Weapon(0x800, "A", 1)));

    // Not a plugin / truncated header.
    CHECK(Load(Bytes().sig("ABCD").u32(0).u32(0).u32(0).u32(0).u32(0), cat, &err) == nullptr);
    Bytes shortHdr = Header({});
    shortHdr.b.resize(30);
    CHECK(Load(shortHdr, cat, &err) == nullptr);

    // A record cut off at the end of the file.
    Bytes cut = good;
    cut.b.resize(cut.size() - 3);
    CHECK(Load(cut, cat, &err) == nullptr && err.find("damaged") != std::string::npos);

    // Group size smaller than its own header, and larger than the file.
    CHECK(Load(Header({}).add(Group("WEAP", 0, Weapon(0x800, "A", 1), 10)), cat, &err) == nullptr);
    CHECK(Load(Header({}).add(Group("WEAP", 0, Weapon(0x800, "A", 1), 0x7FFFFFFF)), cat, &err) == nullptr);

    // A nested group that claims more than its parent holds.
    Bytes inner = Group("CELL", 6, Weapon(0x800, "A", 1));
    Bytes outerContent = inner;
    uint32_t badInner = static_cast<uint32_t>(inner.size() + 100);
    memcpy(outerContent.b.data() + 4, &badInner, 4);
    Bytes outer = Group("CELL", 0, outerContent);
    outer.add(Weapon(0x900, "Pad", 1)).add(Weapon(0x901, "Pad2", 1)).add(Weapon(0x902, "Pad3", 1));
    CHECK(Load(Header({}).add(outer), cat, &err) == nullptr);

    // Header MAST running past the header must not be read as a master.
    Bytes mastBody = Sub("HEDR", Bytes().f32(1.71f).u32(0).u32(0x800));
    mastBody.sig("MAST").u16(200).raw("Skyrim.esm", 10);
    Bytes mast = Rec("TES4", 0, mastBody).add(Group("WEAP", 0, Weapon(0x800, "A", 1)));
    auto pm = Load(mast, cat, &err);
    CHECK(pm == nullptr || pm->masters().empty());
}

void TestDamagedFields(const PatternCatalog& cat) {
    std::string err;
    // Compressed record claiming a 4 GB body.
    Bytes huge;
    huge.u32(0xFFFFFFF0u).add(StoredZlib(Sub("EDID", Zstring("X"))));
    Bytes p1 = Header({}).add(Group("WEAP", 0, Rec("WEAP", 0x800, huge, 0x00040000)));
    auto plugin = Load(p1, cat, &err);
    CHECK(plugin != nullptr);
    if (plugin) CHECK(plugin->Fields(*plugin->Find(0x800)).empty());

    // Compressed record with the right size decodes.
    Bytes inner = Sub("EDID", Zstring("Packed"));
    Bytes ok;
    ok.u32(static_cast<uint32_t>(inner.size())).add(StoredZlib(inner));
    Bytes p2 = Header({}).add(Group("WEAP", 0, Rec("WEAP", 0x800, ok, 0x00040000)));
    plugin = Load(p2, cat, &err);
    CHECK(plugin != nullptr);
    if (plugin) {
        auto fs = plugin->Fields(*plugin->Find(0x800));
        const Field* edid = FindField(fs, "EDID");
        CHECK(edid && edid->value.AsString() == "Packed");
    }

    // Compressed record with garbage instead of a zlib stream.
    Bytes junk;
    junk.u32(100).u32(0xDEADBEEF).u32(0x12345678);
    plugin = Load(Header({}).add(Group("WEAP", 0, Rec("WEAP", 0x800, junk, 0x00040000))), cat, &err);
    CHECK(plugin != nullptr);
    if (plugin) CHECK(plugin->Fields(*plugin->Find(0x800)).empty());

    // XXXX announcing a subrecord larger than the record.
    Bytes xxxx = Sub("EDID", Zstring("A"));
    xxxx.add(Sub("XXXX", Bytes().u32(0x7FFFFFFF))).sig("DATA").u16(0);
    plugin = Load(Header({}).add(Group("WEAP", 0, Rec("WEAP", 0x800, xxxx))), cat, &err);
    CHECK(plugin != nullptr);
    if (plugin) {
        auto fs = plugin->Fields(*plugin->Find(0x800));
        CHECK(fs.size() == 1 && fs[0].sig == "EDID");
    }

    // A subrecord length running past the record.
    Bytes over = Sub("EDID", Zstring("A"));
    over.sig("DATA").u16(5000).u32(1);
    plugin = Load(Header({}).add(Group("WEAP", 0, Rec("WEAP", 0x800, over))), cat, &err);
    CHECK(plugin != nullptr);
    if (plugin) CHECK(plugin->Fields(*plugin->Find(0x800)).size() == 1);

    // A list count (n_pfx) of 4 billion over 8 bytes: not decoded, kept raw.
    Bytes mo2s;
    mo2s.u32(0xFFFFFFFFu).u32(0);
    plugin = Load(Header({}).add(Group("ARMO", 0, Rec("ARMO", 0x800, Sub("MO2S", mo2s)))), cat, &err);
    CHECK(plugin != nullptr);
    if (plugin) {
        auto fs = plugin->Fields(*plugin->Find(0x800));
        CHECK(fs.size() == 1 && !fs[0].decoded && fs[0].value.AsString()[0] == '#');
    }

    // Data too short for the pattern: raw hex, not a crash.
    plugin = Load(Header({}).add(Group("WEAP", 0, Rec("WEAP", 0x800, Sub("DATA", Bytes().u8(1))))), cat, &err);
    CHECK(plugin != nullptr);
    if (plugin) {
        auto fs = plugin->Fields(*plugin->Find(0x800));
        CHECK(fs.size() == 1 && !fs[0].decoded);
    }
}

void TestInflate() {
    std::vector<uint8_t> out;
    Bytes data;
    data.raw("hello hello hello", 17);
    Bytes z = StoredZlib(data);
    CHECK(ZlibInflate(z.b.data(), z.size(), 17, &out) && out.size() == 17 && memcmp(out.data(), "hello", 5) == 0);
    CHECK(!ZlibInflate(z.b.data(), z.size(), 16, &out));           // wrong size
    CHECK(!ZlibInflate(z.b.data(), z.size(), 0xFFFFFFFFu, &out));  // impossible claim, refused before allocating
    CHECK(!ZlibInflate(z.b.data(), 1, 17, &out));                  // truncated
    Bytes bad = z;
    bad.b[0] = 0x00;  // not a zlib header
    CHECK(!ZlibInflate(bad.b.data(), bad.size(), 17, &out));
}

void TestStrings() {
    // Two entries: one fine, one pointing past the data.
    Bytes s;
    s.u32(2).u32(6).u32(1).u32(0).u32(2).u32(100).raw("Hello", 6);
    StringTables t;
    CHECK(t.Parse(0, s.b.data(), s.size()));
    const std::string* h = t.Find(1, "strings");
    CHECK(h && *h == "Hello");
    CHECK(t.Find(2, "strings") == nullptr);

    // A directory count that does not fit the file.
    Bytes huge;
    huge.u32(0x40000000).u32(0).u32(1).u32(0);
    StringTables t2;
    CHECK(!t2.Parse(0, huge.b.data(), huge.size()));

    // dlstrings entry whose length prefix runs past the data.
    Bytes dl;
    dl.u32(1).u32(8).u32(7).u32(0).u32(1000).raw("abcd", 4);
    StringTables t3;
    CHECK(t3.Parse(1, dl.b.data(), dl.size()));
    CHECK(t3.Find(7, "dlstrings") == nullptr);

    // Too short, wrong table index.
    StringTables t4;
    CHECK(!t4.Parse(0, s.b.data(), 4));
    CHECK(!t4.Parse(5, s.b.data(), s.size()));

    // A field's text a mod put in another table (FrontierSettlements.esp's ALCH DESC, ID 0x19 in its DLSTRINGS
    // while the field reads from STRINGS): read from there; FindOwn looks in the field's own table only.
    Bytes dl2;
    dl2.u32(1).u32(10).u32(0x19).u32(0).u32(6).raw("Bench", 6);
    StringTables t5;
    CHECK(t5.Parse(1, dl2.b.data(), dl2.size()));
    const std::string* other = t5.Find(0x19, "strings");
    CHECK(other && *other == "Bench");
    CHECK(t5.FindOwn(0x19, "strings") == nullptr && t5.FindOwn(0x19, "dlstrings") != nullptr);
}

// build-db with a plugin whose masters are in the Data folder but not in the load order: reported and kept (the
// missing masters rule), never a crash (it ended the run with no message when an inactive master's own master was not
// in the load order either).
void TestBuildDbInactiveMasters() {
    auto dir = tfs::temp_directory_path() / ("skqe_tests_bdb_" + std::to_string(skqe::platform::ProcessId()));
    std::error_code ec;
    tfs::remove_all(dir, ec);
    tfs::create_directories(dir / "Data");
    auto write = [&](const char* name, const Bytes& b) {
        std::ofstream f(dir / "Data" / name, std::ios::binary);
        f.write(reinterpret_cast<const char*>(b.b.data()), static_cast<std::streamsize>(b.size()));
    };
    Bytes skyrim = Header({});
    skyrim.b[8] = 1;  // ESM
    write("Skyrim.esm", skyrim);
    std::vector<const char*> masters = {"Skyrim.esm"};
    static const char* kInactive[] = {"A.esp", "B.esp", "C.esp", "D.esp", "E.esp", "F.esp", "G.esp", "H.esp"};
    for (const char* m : kInactive) {
        // The inactive masters have an inactive master of their own (Z.esp), as a patch's masters often do.
        write(m, Header({"Skyrim.esm", "Z.esp"}));
        masters.push_back(m);
    }
    write("Z.esp", Header({"Skyrim.esm"}));
    // Its own weapon and an override of a weapon of an inactive master (A.esp, index 1).
    write("X.esp", Header(masters).add(Group("WEAP", 0, Weapon(0x09000801, "XW", 3).add(Weapon(0x01000801, "AW", 4)))));
    BuildOptions o;
    o.out = (dir / "x.db").wstring();
    o.data = (dir / "Data").wstring();
    o.plugins = {"Skyrim.esm", "X.esp"};
    o.quiet = true;
    std::string err;
    int rc = BuildDb(o, &err);
    CHECK(rc == 0);
    sqlite3* db = nullptr;
    CHECK(sqlite3_open_v2(std::filesystem::path(o.out).string().c_str(), &db, SQLITE_OPEN_READONLY, nullptr) == SQLITE_OK);
    sqlite3_stmt* st = nullptr;
    int missing = -1;
    if (db && sqlite3_prepare_v2(db, "SELECT missing_masters FROM plugin_facts f JOIN plugins p ON p.plugin_no = f.plugin_no WHERE p.name = 'X.esp'", -1, &st,
                                 nullptr) == SQLITE_OK &&
        sqlite3_step(st) == SQLITE_ROW)
        missing = sqlite3_column_int(st, 0);
    if (st) sqlite3_finalize(st);
    auto count = [&](const char* sql) {
        sqlite3_stmt* q = nullptr;
        int n = -1;
        if (db && sqlite3_prepare_v2(db, sql, -1, &q, nullptr) == SQLITE_OK && sqlite3_step(q) == SQLITE_ROW) n = sqlite3_column_int(q, 0);
        if (q) sqlite3_finalize(q);
        return n;
    };
    // One file, one number: the eight inactive masters share Z.esp, which gets one row, and all eight links
    // point at that row.
    const int zRows = count("SELECT count(*) FROM plugins WHERE name = 'Z.esp'");
    const int zLinks = count("SELECT count(*) FROM plugin_masters pm JOIN plugins z ON z.plugin_no = pm.master_no WHERE z.name = 'Z.esp'");
    const int zTargets = count("SELECT count(DISTINCT pm.master_no) FROM plugin_masters pm JOIN plugins z ON z.plugin_no = pm.master_no WHERE z.name = 'Z.esp'");
    // REFR XLOC: the level (XLOC[0]) is an enumeration, the flags are XLOC[3] alone.
    const int xlocLevel = count("SELECT count(*) FROM st_columns WHERE path = 'XLOC[0]' AND table_name = 'refr' AND enum_kind = 'refr_xloc_level' AND flag_kind IS NULL");
    const int xlocFlags = count("SELECT count(*) FROM st_columns WHERE path = 'XLOC[3]' AND table_name = 'refr' AND flag_kind = 'refr_xloc' AND enum_kind IS NULL");
    const int xlocPlain = count("SELECT count(*) FROM st_columns WHERE path IN ('XLOC[5]', 'XLOC[6]') AND table_name = 'refr' AND flag_kind IS NULL AND enum_kind IS NULL");
    if (db) sqlite3_close(db);
    CHECK(xlocLevel == 1);
    CHECK(xlocFlags == 1);
    CHECK(xlocPlain == 2);
    CHECK(missing == 8);
    CHECK(zRows == 1);
    CHECK(zLinks == 8);
    CHECK(zTargets == 1);
    tfs::remove_all(dir, ec);
}

// ---- build-assets: readers, path rules, winners ----

// Big-endian builder (Papyrus).
struct BeBytes {
    std::vector<uint8_t> b;
    BeBytes& u8(uint8_t v) {
        b.push_back(v);
        return *this;
    }
    BeBytes& u16(uint16_t v) { return u8(static_cast<uint8_t>(v >> 8)).u8(static_cast<uint8_t>(v)); }
    BeBytes& u32(uint32_t v) { return u16(static_cast<uint16_t>(v >> 16)).u16(static_cast<uint16_t>(v)); }
    BeBytes& str(const char* s) {
        u16(static_cast<uint16_t>(strlen(s)));
        b.insert(b.end(), s, s + strlen(s));
        return *this;
    }
};

void TestAssetPaths() {
    using namespace assets;
    CHECK(NormalizePath("Textures/Armor/X.DDS") == "textures\\armor\\x.dds");
    CHECK(NormalizePath("\\Meshes\\A.nif") == "meshes\\a.nif");
    CHECK(NormalizePath("Textures/\xC3\x84rmel.dds") == "textures\\\xC3\xA4rmel.dds");  // Ä -> ä
    CHECK(NormalizeTexturePath("Armor\\Iron\\Cuirass.dds") == "textures\\armor\\iron\\cuirass.dds");
    CHECK(NormalizeTexturePath("Data\\Textures\\A.dds") == "textures\\a.dds");
    CHECK(NormalizeTexturePath("C:\\Skyrim\\Data\\textures\\b.dds") == "textures\\b.dds");
    CHECK(NormalizeTexturePath("  ") == "");
    CHECK(NormalizeAssetPath("Clutter\\Key01.NIF", "meshes\\") == "meshes\\clutter\\key01.nif");
    CHECK(NormalizeAssetPath("Meshes/Clutter/Key01.nif", "meshes\\") == "meshes\\clutter\\key01.nif");
    CHECK(NormalizeAssetPath("Sound\\FX\\a.wav", "sound\\") == "sound\\fx\\a.wav");
    CHECK(NormalizeAssetPath("C:\\Games\\Data\\Music\\x.wav", "music\\") == "music\\x.wav");
    // some plugins store a path with a trailing CR or CRLF (or a tab)
    CHECK(NormalizeAssetPath("Armor\\Circlets\\a.nif\r", "meshes\\") == "meshes\\armor\\circlets\\a.nif");
    CHECK(NormalizeAssetPath("Sound\\FX\\b.wav\r\n", "sound\\") == "sound\\fx\\b.wav");
    CHECK(NormalizeAssetPath("\tc.nif ", "meshes\\") == "meshes\\c.nif");
    PathParts p = SplitPath("textures\\armor\\x.dds");
    CHECK(p.dir == "textures\\armor" && p.name == "x.dds" && p.ext == "dds");
    CHECK(SplitPath("readme").ext == "" && SplitPath("readme").dir == "");
    CHECK(std::string(PathKind("textures\\a.dds")) == "texture");
    CHECK(std::string(PathKind("meshes\\a.nif")) == "mesh");
    CHECK(std::string(PathKind("meshes\\actors\\character\\animations\\a.hkx")) == "animation");
    CHECK(std::string(PathKind("sound\\voice\\skyrim.esm\\malenord\\a_0001_1.fuz")) == "voice");
    CHECK(std::string(PathKind("sound\\fx\\a.wav")) == "audio");
    CHECK(std::string(PathKind("scripts\\a.pex")) == "script");
    CHECK(std::string(PathKind("skyrim.esm")) == "plugin");
    CHECK(std::string(PathKind("skyrim - misc.bsa")) == "archive");
    CHECK(std::string(PathKind("meshes\\actors\\character\\facegendata\\facegeom\\a.esp\\00000800.nif")) == "facegen");
    CHECK(std::string(PathKind("calientetools\\bodyslide\\sliderpresets\\a.xml")) == "bodyslide");
    CHECK(std::string(PathKind("skse\\plugins\\a.dll")) == "other");

    VoicePath v;
    CHECK(ParseVoicePath("sound\\voice\\skyrim.esm\\malenord\\dialoguege_dialoguegener_00013ec5_1.fuz", &v));
    CHECK(v.plugin == "skyrim.esm" && v.voiceType == "malenord" && v.objectId == 0x013EC5 && v.response == 1);
    CHECK(ParseVoicePath("sound\\voice\\a.esp\\femaleyoung\\x_y_fe012345_12.lip", &v) && v.objectId == 0x012345 &&
          v.response == 12);
    CHECK(!ParseVoicePath("sound\\voice\\a.esp\\femaleyoung\\readme.txt", &v));
    CHECK(!ParseVoicePath("sound\\voice\\a.esp\\x_00013ec5_1.fuz", &v));          // no voice type folder
    CHECK(!ParseVoicePath("sound\\voice\\a.esp\\vt\\x_0001zec5_1.fuz", &v));      // not hex
    FaceGenPath g;
    CHECK(ParseFaceGenPath("meshes\\actors\\character\\facegendata\\facegeom\\skyrim.esm\\00013bb8.nif", &g));
    CHECK(g.kind == "geom" && g.plugin == "skyrim.esm" && g.objectId == 0x013BB8);
    CHECK(ParseFaceGenPath("textures\\actors\\character\\facegendata\\facetint\\a.esp\\fe000d64.dds", &g));
    CHECK(g.kind == "tint" && g.objectId == 0x000D64);
    CHECK(!ParseFaceGenPath("textures\\actors\\character\\facegendata\\facetint\\a.esp\\00000d64.tga", &g));
    CHECK(!ParseFaceGenPath("meshes\\actors\\character\\facegendata\\facegeom\\a.esp\\x.nif", &g));
    auto list = SplitArchiveList(" Skyrim - Misc.bsa,Skyrim - Shaders.bsa , ,x.bsa");
    CHECK(list.size() == 3 && list[0] == "Skyrim - Misc.bsa" && list[1] == "Skyrim - Shaders.bsa" && list[2] == "x.bsa");
}

void TestPlanArchives() {
    using assets::PlanArchives;
    // In Data: two ini archives (listed out of directory order), plugin
    // archives, one archive nobody loads, one claimed twice.
    std::vector<std::string> inData = {"Skyrim - Misc.bsa", "Skyrim - Textures0.bsa", "Mod.bsa", "Mod - Textures.bsa",
                                       "Orphan.bsa", "Late.BSA", "Dawnguard.bsa"};
    auto plan = PlanArchives(inData, {"skyrim - textures0.bsa", "Skyrim - Misc.bsa", "Missing.bsa", "Dawnguard.bsa"},
                             {"Skyrim.esm", "Dawnguard.esm", "Mod.esp", "late.esl"});
    CHECK(plan.size() == 6);
    auto find = [&](const char* n) -> const assets::ArchiveLoad* {
        for (const auto& a : plan)
            if (a.name == n) return &a;
        return nullptr;
    };
    CHECK(find("Skyrim - Textures0.bsa") && find("Skyrim - Textures0.bsa")->rank == 0);
    CHECK(find("Skyrim - Misc.bsa") && find("Skyrim - Misc.bsa")->rank == 1);
    CHECK(find("Dawnguard.bsa") && find("Dawnguard.bsa")->loadedBy == "ini" && find("Dawnguard.bsa")->rank == 2);
    CHECK(find("Mod.bsa") && find("Mod.bsa")->loadedBy == "plugin" && find("Mod.bsa")->plugin == "Mod.esp");
    CHECK(find("Mod - Textures.bsa") && find("Mod - Textures.bsa")->rank == find("Mod.bsa")->rank + 1);
    CHECK(find("Late.BSA") && find("Late.BSA")->rank == 5);
    CHECK(!find("Orphan.bsa"));
}

BeBytes Pex(const char* name, const char* parent, bool debug) {
    BeBytes p;
    p.u32(0xFA57C0DE).u8(3).u8(2).u16(1).u32(0).u32(0x5F000000).str("Test.psc").str("user").str("machine");
    p.u16(3).str(name).str(parent).str("GetState");
    p.u8(debug ? 1 : 0);
    if (debug) p.u32(0).u32(0).u16(1).u16(0).u16(0).u16(2).u8(0).u16(2).u16(10).u16(11);
    p.u16(1).u16(2).u8(0);              // one user flag
    p.u16(1).u16(0).u32(64).u16(1).u16(0);  // object: name, size, parent, docstring
    p.u32(0).u16(0);
    return p;
}

void TestPex() {
    assets::PexInfo i;
    std::string err;
    BeBytes p = Pex("MyQuestScript", "Quest", true);
    CHECK(assets::ReadPex(p.b.data(), p.b.size(), &i, &err));
    CHECK(i.scriptName == "MyQuestScript" && i.parentScript == "Quest" && i.gameId == 1 && err.empty());
    BeBytes q = Pex("Base", "", false);
    assets::PexInfo j;
    CHECK(assets::ReadPex(q.b.data(), q.b.size(), &j, &err) && j.scriptName == "Base" && j.parentScript.empty());
    // Every truncation is refused, never read past.
    int refused = 0;
    for (size_t n = 0; n + 8 < p.b.size(); ++n) {  // the last 8 bytes are not needed
        assets::PexInfo t;
        std::string e;
        std::vector<uint8_t> cut(p.b.begin(), p.b.begin() + n);
        if (!assets::ReadPex(cut.data(), cut.size(), &t, &e)) ++refused;
    }
    CHECK(refused == static_cast<int>(p.b.size()) - 8);
    // A string index past the table.
    BeBytes bad = Pex("A", "B", false);
    bad.b[bad.b.size() - 16] = 0x7F;  // object name index high byte
    assets::PexInfo k;
    CHECK(!assets::ReadPex(bad.b.data(), bad.b.size(), &k, &err));
    uint8_t le[] = {0xDE, 0xC0, 0x57, 0xFA, 3, 9};
    CHECK(!assets::ReadPex(le, sizeof(le), &k, &err) && err.find("little-endian") != std::string::npos);
}

Bytes FaceGenTri() {
    Bytes t;
    const uint32_t v = 3, tris = 1, x = 3, md = 2, ms = 1, k = 2;
    t.raw("FRTRI003", 8).u32(v).u32(tris).u32(0).u32(0).u32(0).u32(x).u32(1).u32(md).u32(ms).u32(k);
    for (int i = 0; i < 4; ++i) t.u32(0);
    for (uint32_t i = 0; i < (v + k) * 3; ++i) t.f32(0.5f);
    t.u32(0).u32(1).u32(2);                                 // triangle
    for (uint32_t i = 0; i < x * 2; ++i) t.f32(0.25f);      // texture coordinates
    t.u32(0).u32(1).u32(2);                                 // texture triangle
    const char* morphs[] = {"Aah", "BigAah"};
    for (const char* m : morphs) {
        t.u32(static_cast<uint32_t>(strlen(m) + 1)).raw(m, strlen(m) + 1).f32(0.001f);
        for (uint32_t i = 0; i < v * 3; ++i) t.u16(1);
    }
    t.u32(6).raw("Blink", 6).u32(2).u32(3).u32(4);
    return t;
}

void TestTri() {
    Bytes t = FaceGenTri();
    assets::TriInfo i;
    std::string err;
    CHECK(assets::ReadTri(t.b.data(), t.size(), &i, &err) && err.empty());
    CHECK(i.version == "FRTRI003" && i.vertexCount == 3 && i.triangleCount == 1 && i.uvCount == 3);
    CHECK(i.morphs.size() == 2 && i.morphs[1] == "BigAah" && i.modifiers.size() == 1 && i.modifiers[0] == "Blink");
    // Truncated bodies keep the header counts, drop the names, set an error.
    int ok = 0;
    for (size_t n = 64; n < t.size(); ++n) {
        assets::TriInfo c;
        std::string e;
        if (assets::ReadTri(t.b.data(), n, &c, &e) && c.morphs.empty() && c.modifiers.empty() && !e.empty() &&
            c.morphCount == 2)
            ++ok;
    }
    CHECK(ok == static_cast<int>(t.size()) - 64);
    assets::TriInfo h;
    CHECK(!assets::ReadTri(t.b.data(), 63, &h, &err));
    // A name length the file cannot hold.
    Bytes bad = FaceGenTri();
    size_t morph0 = 64 + 5 * 12 + 12 + 3 * 8 + 12;
    bad.b[morph0 + 3] = 0x7F;
    assets::TriInfo b;
    err.clear();
    CHECK(assets::ReadTri(bad.b.data(), bad.size(), &b, &err) && b.morphs.empty() && !err.empty());
    // BodySlide morphs.
    Bytes p;
    p.raw("PIRT", 4).u16(1).u8(3).raw("3BA", 3).u16(2);
    p.u8(4).raw("Arms", 4).f32(0.01f).u16(1).u16(5).u16(1).u16(2).u16(3);
    p.u8(4).raw("Legs", 4).f32(0.01f).u16(0);
    p.u16(0);
    assets::TriInfo s;
    err.clear();
    CHECK(assets::ReadTri(p.b.data(), p.size(), &s, &err) && s.bodySlide && s.morphCount == 2 &&
          s.morphs[0] == "3BA:Arms" && err.empty());
    for (size_t n = 0; n < p.size(); ++n) {  // no crash on any prefix
        assets::TriInfo c;
        std::string e;
        assets::ReadTri(p.b.data(), n, &c, &e);
    }
}


// ---- End to end: a Data folder, staging folders, an MO2 instance ----

std::string Utf8(const std::wstring& w) {
    return skqe::platform::ToUtf8(w);
}

std::string LowerPathForTest(std::string s) {
    for (char& c : s) c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
    return s;
}

// The same path as skqe writes it: on Windows the text itself; on Linux after ResolveCase ('\\' -> '/'), as skqe's paths
// there are built with '/'.
bool SamePath(const std::wstring& a, const std::wstring& b) { return tfs::P(a).wstring() == tfs::P(b).wstring(); }

std::wstring FullPathForTest(const std::wstring& p) {
    return skqe::platform::FullPath(p);
}

// Removes a fixture folder and everything in it.
void RemoveFixture(const std::wstring& dir) {
    std::error_code ec;
    tfs::remove_all(dir, ec);
}

void WriteFile(const std::wstring& path, const std::string& bytes) {
    const std::filesystem::path p = tfs::P(path);  // Linux: '\' -> '/' first, so the folder part is found
    tfs::create_directories(p.parent_path());
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
}

std::string Dds(uint32_t w, uint32_t h) {
    Bytes d;
    d.raw("DDS ", 4).u32(124).u32(0x1007).u32(h).u32(w).u32(w * h / 2).u32(0).u32(1);
    for (int i = 0; i < 11; ++i) d.u32(0);
    d.u32(32).u32(4).raw("DXT1", 4).u32(0).u32(0).u32(0).u32(0).u32(0);
    d.u32(0x1000).u32(0).u32(0).u32(0).u32(0);
    d.raw(std::string(w * h / 2, '\0').data(), w * h / 2);
    return std::string(d.b.begin(), d.b.end());
}

// A v105 BSA, uncompressed, one folder.
std::string Bsa(const char* folder, const std::vector<std::pair<std::string, std::string>>& files) {
    uint32_t namesLen = 0;
    for (const auto& f : files) namesLen += static_cast<uint32_t>(f.first.size() + 1);
    const uint32_t folderLen = static_cast<uint32_t>(strlen(folder) + 1);
    const uint32_t block = 36 + 24;
    const uint32_t dataStart = block + 1 + folderLen + 16 * static_cast<uint32_t>(files.size()) + namesLen;
    Bytes b;
    b.raw("BSA\0", 4).u32(105).u32(36).u32(3).u32(1).u32(static_cast<uint32_t>(files.size())).u32(folderLen)
        .u32(namesLen).u32(2);
    b.u32(1).u32(0).u32(static_cast<uint32_t>(files.size())).u32(0).u32(block + namesLen).u32(0);
    b.u8(static_cast<uint8_t>(folderLen)).raw(folder, folderLen);
    uint32_t off = dataStart;
    for (size_t i = 0; i < files.size(); ++i) {
        b.u32(static_cast<uint32_t>(i + 1)).u32(0).u32(static_cast<uint32_t>(files[i].second.size())).u32(off);
        off += static_cast<uint32_t>(files[i].second.size());
    }
    for (const auto& f : files) b.raw(f.first.c_str(), f.first.size() + 1);
    for (const auto& f : files) b.raw(f.second.data(), f.second.size());
    return std::string(b.b.begin(), b.b.end());
}

// One value from a query (first column of the first row), as text; "" = none.
std::string Query(sqlite3* db, const std::string& sql) {
    sqlite3_stmt* st = nullptr;
    std::string out;
    if (sqlite3_prepare_v2(db, sql.c_str(), -1, &st, nullptr) == SQLITE_OK && sqlite3_step(st) == SQLITE_ROW &&
        sqlite3_column_text(st, 0))
        out = reinterpret_cast<const char*>(sqlite3_column_text(st, 0));
    if (!out.size() && st == nullptr) out = std::string("SQL ERROR: ") + sqlite3_errmsg(db);
    sqlite3_finalize(st);
    return out;
}

// "root in_data is_winner" of the copy of `path` in `root` (archive name, or the root's name).
std::string Copy(sqlite3* db, const std::string& path, const std::string& where) {
    return Query(db, "SELECT in_data || ' ' || is_winner FROM conflicts_all WHERE path = '" + path +
                         "' AND src = '" + where + "'");
}

// The fixture lives in a folder of this run's own under %TEMP% (process ID and a random part), so runs at the same
// time never share it; removed at the end of the run.
std::wstring g_fixtureDir;

std::wstring FixtureDir() {
    if (g_fixtureDir.empty()) {
        const std::wstring tmp = skqe::platform::TempDir();
        std::random_device rd;
        for (int attempt = 0; attempt < 100 && g_fixtureDir.empty(); ++attempt) {
            wchar_t name[64];
            swprintf(name, 64, L"skqe_tests_%lu_%08x", skqe::platform::ProcessId(), rd());
            std::wstring dir = std::wstring(tmp) + name;
            if (skqe::platform::MakeDir(dir)) g_fixtureDir = dir + L"\\";
        }
    }
    return g_fixtureDir;
}

// Names that differ in case from the files on disk, Windows-style paths and CRLF lists, as in a real setup (and as on
// Linux under Proton): the load order, Skyrim.ccc, plugins.txt and Plugin::Open find the files whatever the case.
void TestCaseInsensitiveLookups(const PatternCatalog& cat) {
    const std::wstring root = FixtureDir() + L"case\\";
    const std::wstring data = root + L"Data\\";
    WriteFile(data + L"Skyrim.esm", std::string(reinterpret_cast<const char*>(Header({}).b.data()), Header({}).size()));
    const Bytes mod = Header({"Skyrim.esm"});
    WriteFile(data + L"MyMod.ESP", std::string(reinterpret_cast<const char*>(mod.b.data()), mod.size()));
    WriteFile(data + L"ccqdrsse001-survivalmode.esl", std::string(reinterpret_cast<const char*>(mod.b.data()), mod.size()));
    WriteFile(root + L"skyrim.CCC", "ccQDRSSE001-SurvivalMode.esl\r\n");
    WriteFile(root + L"Plugins.txt", "# This file is used by Skyrim to keep track of your downloaded content.\r\n*mymod.esp\r\n");
    BuildOptions o;
    o.data = root + L"DATA";                  // the folder's case differs too
    o.loadOrderFile = root + L"plugins.TXT";  // as is "plugins.txt" against "Plugins.txt"
    std::string err;
    const std::vector<std::string> order = LoadOrder(o, nullptr, &err);
    CHECK(err.empty());
    CHECK(order.size() == 3 && order[0] == "Skyrim.esm" && order[1] == "ccqdrsse001-survivalmode.esl" && order[2] == "MyMod.ESP");
    std::unique_ptr<Plugin> p = Plugin::Open(root + L"data\\mymod.esp", cat, &err);
    CHECK(p != nullptr);
    if (p) CHECK(p->masters().size() == 1 && p->masters()[0] == "Skyrim.esm");
    // The archives: ini names in any case match the files listed (PlanArchives compares names ignoring case).
    auto plan = assets::PlanArchives({"MyMod.BSA", "Skyrim - Misc.bsa"}, {"SKYRIM - MISC.BSA"}, order);
    CHECK(plan.size() == 2);
    for (const auto& a : plan) {
        if (a.name == "Skyrim - Misc.bsa") CHECK(a.loadedBy == "ini" && a.rank == 0);
        else CHECK(a.name == "MyMod.BSA" && a.loadedBy == "plugin" && a.plugin == "MyMod.ESP" && a.rank == 1);
    }
}

// Whether the volume itself ignores case (Windows, macOS's default APFS) or not (Linux), as the platform layer says, against what
// std::filesystem (no case lookup of its own) finds; and the stored spelling of a name asked for in another case.
void TestVolumeCase() {
    namespace fs = std::filesystem;
    const fs::path dir = tfs::P(FixtureDir() + L"volcase");
    tfs::create_directories(dir);
    WriteFile((dir / L"MixedCase.Txt").wstring(), "x");
    std::error_code ec;
    const bool fsIgnores = fs::exists(dir / L"mIXEDcASE.tXT", ec);
    const bool ignores = skqe::platform::NamesIgnoreCase(dir);
    CHECK(ignores == fsIgnores);
#ifdef _WIN32
    CHECK(ignores);
#elif defined(__linux__)
    CHECK(!ignores);
#endif
    CHECK(skqe::platform::NamesIgnoreCase(dir / L"not" / L"there") == ignores);  // the nearest folder that exists decides
    // The name as stored, whatever the case asked for (Windows: FindFirstFileW; Linux: the case lookup; macOS: getattrlist).
    CHECK(skqe::platform::NameOnDisk(dir / L"mixedcase.TXT") == L"MixedCase.Txt");
    CHECK(skqe::platform::NameOnDisk(dir / L"none.txt").empty());
    if (ignores) {
        // A change of case only is a rename (as MoveFileExW does), not "exists".
        CHECK(skqe::platform::MoveNoCopy(dir / L"MixedCase.Txt", dir / L"MIXEDCASE.txt"));
        CHECK(skqe::platform::NameOnDisk(dir / L"mixedcase.txt") == L"MIXEDCASE.txt");
        // A different file of that name is still never replaced.
        WriteFile((dir / L"Other.txt").wstring(), "y");
        CHECK(!skqe::platform::MoveNoCopy(dir / L"Other.txt", dir / L"mixedCASE.txt"));
        CHECK(skqe::platform::NameOnDisk(dir / L"mixedcase.txt") == L"MIXEDCASE.txt" && skqe::platform::Exists(dir / L"Other.txt"));
    }
}

// The Recycle Bin / Trash. A missing file is refused (no side effect, every POSIX system). The real move runs only where
// SKQE_TEST_TRASH=1 (set by the macOS CI jobs, never on a person's machine): a file of the test's own goes to the Finder's
// Trash through NSFileManager and is found there.
void TestRecycleFile() {
#ifndef _WIN32
    namespace fs = std::filesystem;
    std::string why;
    uint64_t over = 1;
    CHECK(!skqe::platform::RecycleFile(tfs::P(FixtureDir() + L"no_such_file_to_trash.txt"), 0, &why, &over) && !why.empty() && over == 0);
#endif
#ifdef __APPLE__
    std::string flag;
    if (!skqe::platform::GetEnvUtf8("SKQE_TEST_TRASH", &flag) || flag != "1") {
        SKIP_TEST("the Finder's Trash test runs only with SKQE_TEST_TRASH=1 (CI)");
        return;
    }
    wchar_t name[96];
    swprintf(name, 96, L"skqe_trash_test_%lu_%08x.txt", skqe::platform::ProcessId(), static_cast<unsigned>(std::random_device{}()));
    const fs::path f = tfs::P(FixtureDir() + name);
    WriteFile(f.wstring(), "trash me");
    CHECK(skqe::platform::Exists(f));
    why.clear();
    CHECK(skqe::platform::RecycleFile(f, 8, &why, &over));
    if (!why.empty()) printf("trash: %s\n", why.c_str());
    CHECK(!skqe::platform::Exists(f));
    CHECK(skqe::platform::Exists(fs::path(skqe::platform::HomeDir()) / L".Trash" / name));
#endif
}

// JSON numbers (pattern_value's parser): std::from_chars on Windows and Linux, a strtod_l fallback on macOS (from_chars for
// double needs macOS 26). Both must accept and refuse the same texts and give the same doubles.
void TestNumberParsing() {
    struct Case {
        const char* text;
        bool ok;
        double value;
    };
    const Case cases[] = {
        {"1.5", true, 1.5},
        {"-0.0", true, -0.0},
        {"1.", true, 1.0},
        {"-.5", true, -0.5},
        {"1e308", true, 1e308},
        {"1.7976931348623157e308", true, 1.7976931348623157e308},
        {"2.2250738585072014e-308", true, 2.2250738585072014e-308},  // the smallest normal
        {"4.9e-324", true, 4.9406564584124654e-324},                 // the smallest subnormal
        {"1e-320", true, 1e-320},                                    // subnormal
        {"0e999999", true, 0.0},
        {"1e309", false, 0},                    // overflow
        {"1.7976931348623159e308", false, 0},   // rounds past the largest double
        {"1e-400", false, 0},                   // underflows to zero
        {"-1e-400", false, 0},
        {"1e", false, 0},
        {"1e+", false, 0},
        {"--1", false, 0},
        {"-", false, 0},
    };
    for (const Case& c : cases) {
        Value v;
        std::string err;
        const bool ok = ParseJson(std::string("[") + c.text + "]", &v, &err);
        if (ok != c.ok) printf("number %s: %s\n", c.text, ok ? "accepted" : err.c_str());
        CHECK(ok == c.ok);
        if (!ok || !c.ok) continue;
        const Value& x = v.Items().at(0);
        const double d = x.kind() == Value::Kind::Int ? static_cast<double>(x.AsInt()) : x.AsFloat();
        CHECK(std::memcmp(&d, &c.value, sizeof d) == 0);  // bit for bit (the sign of -0.0 too)
    }
}

sqlite3* BuildFixture(AssetOptions opt, const std::wstring& out) {
    opt.out = out;
    opt.quiet = true;
    opt.threads = 3;
    std::string err;
    int rc = BuildAssets(opt, &err);
    if (rc) fprintf(stderr, "build-assets: %s\n", err.c_str());
    CHECK(rc == 0);
    sqlite3* db = nullptr;
    skqe::SqliteOpen16(out, &db);
    char* msg = nullptr;
    sqlite3_exec(db,
                 "CREATE TEMP VIEW conflicts_all AS SELECT p.path, coalesce(ap.name, r.name) AS src, f.in_data, "
                 "f.is_winner FROM files f JOIN paths p USING(path_id) JOIN roots r USING(root_id) "
                 "LEFT JOIN files af ON af.file_id = f.archive_id LEFT JOIN paths ap ON ap.path_id = af.path_id",
                 nullptr, nullptr, &msg);
    sqlite3_free(msg);
    return db;
}

void TestBuildAssetsStaging() {
    const std::wstring root = FixtureDir() + L"vortex\\";
    const std::wstring data = root + L"Data\\", staging = root + L"staging\\";
    const std::string ddsA = Dds(4, 4), ddsB = Dds(8, 8);
    // ModA's a.dds is deployed (hardlinked) into Data; ModB has a different
    // a.dds (not deployed) and a b.dds only it has.
    WriteFile(staging + L"ModA\\textures\\a.dds", ddsA);
    WriteFile(staging + L"ModB\\textures\\a.dds", ddsB);
    WriteFile(staging + L"ModB\\textures\\b.dds", ddsB);
    tfs::create_directories(data + L"textures");
    // The fixture folder is new on every run, so the link is always made here.
    CHECK(skqe::platform::HardLink((data + L"textures\\a.dds"), (staging + L"ModA\\textures\\a.dds")));
    WriteFile(data + L"meshes\\only.nif", "not a mesh");
    WriteFile(data + L"textures\\d.dds", ddsA);  // loose, also in Test.bsa: loose wins
    WriteFile(data + L"abc.txt", "abc");
    // Test.esp loads Test.bsa; Other.bsa has no plugin.
    WriteFile(data + L"Test.esp", "TES4");
    WriteFile(data + L"Test.bsa", Bsa("textures", {{"b.dds", ddsA}, {"c.dds", ddsA}, {"d.dds", ddsA}}));
    WriteFile(data + L"Other.bsa", Bsa("textures", {{"c.dds", ddsB}}));
    WriteFile(root + L"plugins.txt", "*Test.esp\r\n");

    AssetOptions opt;
    opt.data = data;
    opt.staging = staging;
    opt.loadOrderFile = root + L"plugins.txt";
    opt.hash = true;
    sqlite3* db = BuildFixture(opt, root + L"assets.db");
    // Hardlink: stored once, with ModA, in_data.
    CHECK(Query(db, "SELECT count(*) FROM files f JOIN paths p USING(path_id) WHERE path = 'textures\\a.dds'") == "2");
    CHECK(Copy(db, "textures\\a.dds", "ModA") == "1 1");
    CHECK(Copy(db, "textures\\a.dds", "ModB") == "0 0");
    CHECK(Query(db, "SELECT value FROM skqe_meta WHERE key = 'hardlink_matches'") == "1");
    // Data only: the Data root.
    CHECK(Copy(db, "meshes\\only.nif", "Data") == "1 1");
    CHECK(Query(db, "SELECT error FROM files JOIN paths USING(path_id) WHERE path = 'meshes\\only.nif'").find("nif") == 0);
    // No loose copy in Data: the loaded archive wins; staging-only is not seen.
    CHECK(Copy(db, "textures\\b.dds", "test.bsa") == "1 1");
    CHECK(Copy(db, "textures\\b.dds", "ModB") == "0 0");
    CHECK(Copy(db, "textures\\c.dds", "test.bsa") == "1 1");
    CHECK(Copy(db, "textures\\c.dds", "other.bsa") == "1 0");
    CHECK(Copy(db, "textures\\d.dds", "Data") == "1 1");
    CHECK(Copy(db, "textures\\d.dds", "test.bsa") == "1 0");
    CHECK(Query(db, "SELECT loaded_by || ' ' || plugin FROM archives JOIN files USING(file_id) JOIN paths USING(path_id) "
                    "WHERE path = 'test.bsa'") == "plugin Test.esp");
    CHECK(Query(db, "SELECT count(*) FROM archives WHERE loaded_by IS NULL") == "1");
    // Exactly one winner per path the game sees.
    CHECK(Query(db, "SELECT count(*) FROM (SELECT path_id FROM files GROUP BY path_id "
                    "HAVING sum(is_winner) <> (max(in_data AND archive_id IS NULL) OR "
                    "max(in_data AND archive_id IN (SELECT file_id FROM archives WHERE load_rank IS NOT NULL))))") == "0");
    // Headers inside the BSA; hashes.
    CHECK(Query(db, "SELECT count(*) FROM dds JOIN files USING(file_id) WHERE archive_id IS NOT NULL") == "4");
    CHECK(Query(db, "SELECT d.width FROM dds d JOIN files f USING(file_id) JOIN paths p USING(path_id) "
                    "JOIN roots r USING(root_id) WHERE p.path = 'textures\\b.dds' AND r.name = 'ModB'") == "8");
    CHECK(Query(db, "SELECT lower(hex(hash)) FROM files JOIN paths USING(path_id) WHERE path = 'abc.txt'") ==
          "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    CHECK(Query(db, "SELECT count(*) FROM winning_files") == Query(db, "SELECT count(*) FROM files WHERE is_winner"));
    sqlite3_close(db);
}

void TestBuildAssetsMo2() {
    const std::wstring root = FixtureDir() + L"mo2\\";
    const std::wstring data = root + L"Data\\", inst = root + L"instance\\";
    WriteFile(inst + L"ModOrganizer.ini", "[General]\r\ngameName=Skyrim Special Edition\r\n");
    WriteFile(inst + L"profiles\\Default\\modlist.txt", "# order\r\n+ModY\r\n+ModX\r\n-ModZ\r\n");
    WriteFile(inst + L"profiles\\Default\\plugins.txt", "*X.esp\r\n");
    WriteFile(data + L"textures\\t.dds", Dds(4, 4));
    WriteFile(data + L"textures\\real.dds", Dds(4, 4));
    WriteFile(inst + L"mods\\ModX\\textures\\t.dds", Dds(8, 8));
    WriteFile(inst + L"mods\\ModX\\textures\\u.dds", Dds(8, 8));
    WriteFile(inst + L"mods\\ModY\\textures\\u.dds", Dds(16, 16));
    WriteFile(inst + L"mods\\ModZ\\textures\\u.dds", Dds(16, 16));
    WriteFile(inst + L"mods\\ModZ\\textures\\z.dds", Dds(16, 16));
    WriteFile(inst + L"overwrite\\textures\\t.dds", Dds(16, 16));
    WriteFile(inst + L"mods\\ModX\\X.esp", "TES4");
    WriteFile(inst + L"mods\\ModX\\X.bsa", Bsa("textures", {{"x.dds", Dds(4, 4)}}));

    AssetOptions opt;
    opt.data = data;
    opt.mo2 = inst;
    opt.profile = L"Default";
    sqlite3* db = BuildFixture(opt, root + L"assets.db");
    CHECK(Query(db, "SELECT value FROM skqe_meta WHERE key = 'mo2_virtual_data'") == "1");
    CHECK(Query(db, "SELECT priority FROM roots WHERE name = 'ModY'") == "3");
    CHECK(Query(db, "SELECT priority FROM roots WHERE kind = 'overwrite'") == "4");
    CHECK(Query(db, "SELECT enabled FROM roots WHERE name = 'ModZ'") == "0");
    CHECK(Copy(db, "textures\\t.dds", "Overwrite") == "1 1");  // overwrite over mods over Data
    CHECK(Copy(db, "textures\\t.dds", "ModX") == "0 0");
    CHECK(Copy(db, "textures\\t.dds", "Data") == "0 0");
    CHECK(Copy(db, "textures\\u.dds", "ModY") == "1 1");  // higher in modlist.txt
    CHECK(Copy(db, "textures\\u.dds", "ModX") == "0 0");
    CHECK(Copy(db, "textures\\u.dds", "ModZ") == "0 0");  // disabled
    CHECK(Copy(db, "textures\\z.dds", "ModZ") == "0 0");
    CHECK(Copy(db, "textures\\real.dds", "Data") == "1 1");
    CHECK(Copy(db, "textures\\x.dds", "x.bsa") == "1 1");  // the profile's plugin loads its mod's archive
    CHECK(Query(db, "SELECT manager FROM roots WHERE name = 'ModX'") == "mo2");
    sqlite3_close(db);
}


// ---- assets sync: every change synced must equal a fresh build ----

// Syncs `db`, builds the same inputs fresh beside it, and compares the two.
AssetSyncResult SyncAndCompare(const char* step, const std::wstring& db, const AssetOptions& inputs,
                               double maxChange = 100.0) {
    AssetSyncOptions so;
    so.db = db;
    so.quiet = true;
    so.threads = 3;
    so.maxChange = maxChange;
    AssetSyncResult r;
    so.result = &r;
    std::string err;
    const int rc = SyncAssets(so, &err);
    if (rc) fprintf(stderr, "sync (%s): %s\n", step, err.c_str());
    CHECK(rc == 0);
    AssetOptions fresh = inputs;
    fresh.out = db + L".fresh";
    fresh.quiet = true;
    fresh.threads = 2;
    CHECK(BuildAssets(fresh, &err) == 0);
    std::string report;
    const bool same = CompareAssetDbs(db, fresh.out, &report);
    if (!same) fprintf(stderr, "sync (%s) differs from a fresh build:\n%s", step, report.c_str());
    CHECK(same);
    return r;
}

// Rewrites a file in place (same file ID), with new bytes and a later write time.
void Rewrite(const std::wstring& path, const std::string& bytes) {
    WriteFile(path, bytes);
    static int bump = 0;
    // a second later each time
    skqe::platform::SetWriteTime(path, skqe::platform::NowFileTime() + 10000000LL * ++bump);
}

void TestAssetSyncVortex() {
    const std::wstring root = FixtureDir() + L"sync\\";
    const std::wstring data = root + L"Data\\", staging = root + L"staging\\", db = root + L"assets.db";
    const std::string dds4 = Dds(4, 4), dds8 = Dds(8, 8), dds16 = Dds(16, 16);
    WriteFile(staging + L"__vortex_staging_folder", "");
    WriteFile(staging + L"ModA\\textures\\a.dds", dds4);
    WriteFile(staging + L"ModA\\textures\\keep.dds", dds4);
    WriteFile(staging + L"ModB\\textures\\a.dds", dds8);
    WriteFile(staging + L"ModB\\meshes\\m.nif", "not a mesh");
    tfs::create_directories(data + L"textures");
    CHECK(skqe::platform::HardLink((data + L"textures\\a.dds"), (staging + L"ModA\\textures\\a.dds")));
    CHECK(skqe::platform::HardLink((data + L"textures\\keep.dds"), (staging + L"ModA\\textures\\keep.dds")));
    WriteFile(data + L"textures\\d.dds", dds4);
    WriteFile(data + L"textures\\gone.dds", dds4);
    WriteFile(data + L"textures\\old name.dds", dds8);
    WriteFile(data + L"sound\\voice\\test.esp\\malenord\\x_00012345_1.fuz", "FUZE");
    WriteFile(data + L"abc.txt", "abc");
    WriteFile(data + L"Test.esp", "TES4");
    WriteFile(data + L"A.esp", "TES4");
    WriteFile(data + L"B.esp", "TES4");
    WriteFile(data + L"Test.bsa", Bsa("textures", {{"b.dds", dds4}, {"c.dds", dds4}, {"d.dds", dds4}}));
    WriteFile(data + L"A.bsa", Bsa("textures", {{"shared.dds", dds4}, {"a_only.dds", dds4}}));
    WriteFile(data + L"B.bsa", Bsa("textures", {{"shared.dds", dds8}}));
    WriteFile(data + L"Other.bsa", Bsa("textures", {{"c.dds", dds8}}));
    WriteFile(root + L"plugins.txt", "*Test.esp\r\n*A.esp\r\n*B.esp\r\n");

    AssetOptions in;
    in.data = data;
    in.staging = staging;
    in.loadOrderFile = root + L"plugins.txt";
    {
        AssetOptions b = in;
        b.out = db;
        b.quiet = true;
        b.threads = 3;
        std::string err;
        CHECK(BuildAssets(b, &err) == 0);
    }
    AssetSyncResult r = SyncAndCompare("no change", db, in);
    CHECK(!r.rebuilt && r.added == 0 && r.changed == 0 && r.removed == 0 && r.inDataChanged == 0 &&
          r.archivesReranked == 0);

    // A new mod, deployed (one file hardlinked), with its own plugin and archive.
    WriteFile(staging + L"ModC\\textures\\c1.dds", dds16);
    WriteFile(staging + L"ModC\\textures\\d.dds", dds16);
    WriteFile(staging + L"ModC\\C.esp", "TES4");
    WriteFile(staging + L"ModC\\C.bsa", Bsa("textures", {{"shared.dds", dds16}, {"c_only.dds", dds4}}));
    for (const wchar_t* f : {L"textures\\c1.dds", L"C.esp", L"C.bsa"})
        CHECK(skqe::platform::HardLink((data + f), (staging + L"ModC\\" + f)));
    WriteFile(root + L"plugins.txt", "*Test.esp\r\n*A.esp\r\n*B.esp\r\n*C.esp\r\n");
    r = SyncAndCompare("new mod", db, in);
    CHECK(!r.rebuilt && r.rootsAdded == 1 && r.added == 4 && r.inDataChanged == 0 && r.packedReread == 2);

    // A file changed: one with a new size, one with the same size and a later write time.
    Rewrite(data + L"textures\\d.dds", dds8);
    Rewrite(data + L"abc.txt", "xyz");
    r = SyncAndCompare("changed files", db, in);
    CHECK(r.changed == 2 && r.added == 0 && r.removed == 0);

    // A file deleted; a file renamed.
    skqe::platform::RemoveFile((data + L"textures\\gone.dds"));
    skqe::platform::MovePath((data + L"textures\\old name.dds"), (data + L"textures\\new name.dds"));
    r = SyncAndCompare("delete and rename", db, in);
    CHECK(r.removed == 2 && r.added == 1);

    // An archive replaced: other files in it.
    WriteFile(data + L"Test.bsa", Bsa("textures", {{"b.dds", dds8}, {"e.dds", dds4}}));
    r = SyncAndCompare("archive replaced", db, in);
    CHECK(r.changed == 1 && r.packedReread == 2);

    // plugins.txt reordered: archive ranks change, so does the winner of shared.dds.
    WriteFile(root + L"plugins.txt", "*Test.esp\r\n*C.esp\r\n*B.esp\r\n*A.esp\r\n");
    r = SyncAndCompare("reorder", db, in);
    CHECK(r.archivesReranked >= 2 && r.added == 0 && r.changed == 0);
    // A plugin deactivated: its archive no longer loads.
    WriteFile(root + L"plugins.txt", "*Test.esp\r\n*C.esp\r\nB.esp\r\n*A.esp\r\n");
    r = SyncAndCompare("deactivate", db, in);
    CHECK(r.archivesReranked >= 1);

    // A purge: the hardlinks in Data are gone; then a deploy by copy (a
    // different file with the same size and mtime), then by hardlink again.
    for (const wchar_t* f : {L"textures\\a.dds", L"textures\\keep.dds", L"textures\\c1.dds", L"C.esp", L"C.bsa"})
        skqe::platform::RemoveFile((data + f));
    r = SyncAndCompare("purge", db, in);
    CHECK(r.inDataChanged == 5 && r.removed == 0);
    CHECK(tfs::copy_file((staging + L"ModA\\textures\\a.dds"), (data + L"textures\\a.dds"), tfs::copy_options::overwrite_existing));
    r = SyncAndCompare("deploy by copy", db, in);
    CHECK(r.added == 1 && r.inDataChanged == 0);
    skqe::platform::RemoveFile((data + L"textures\\a.dds"));
    for (const wchar_t* f : {L"textures\\a.dds", L"textures\\keep.dds"})
        CHECK(skqe::platform::HardLink((data + f), (staging + L"ModA\\" + f)));
    r = SyncAndCompare("deploy by hardlink", db, in);
    CHECK(r.removed == 1 && r.inDataChanged == 2);

    // A mod folder removed.
    RemoveFixture(staging + L"ModC");
    r = SyncAndCompare("mod removed", db, in);
    CHECK(r.rootsRemoved == 1 && r.removed == 4);

    // A dry run changes nothing.
    sqlite3* h = nullptr;
    auto countFiles = [&] {
        skqe::SqliteOpen16(db, &h);
        std::string n = Query(h, "SELECT count(*) FROM files");
        sqlite3_close(h);
        return n;
    };
    const std::string before = countFiles();
    WriteFile(data + L"textures\\dry.dds", dds4);
    {
        AssetSyncOptions so;
        so.db = db;
        so.quiet = true;
        so.dryRun = true;
        so.maxChange = 100;
        AssetSyncResult dr;
        so.result = &dr;
        std::string err;
        CHECK(SyncAssets(so, &err) == 0 && dr.added == 1 && !dr.rebuilt);
    }
    CHECK(countFiles() == before);
    r = SyncAndCompare("after dry run", db, in);
    CHECK(r.added == 1);

    // Too big a change: a fresh build instead (the default threshold).
    for (int i = 0; i < 40; ++i) WriteFile(data + L"textures\\many\\" + std::to_wstring(i) + L".dds", dds4);
    r = SyncAndCompare("too big", db, in, 0.5);
    CHECK(r.rebuilt && r.reason.find("fresh build") != std::string::npos);

    // Built by an older version: --no-rebuild refuses, otherwise rebuilt.
    skqe::SqliteOpen16(db, &h);
    sqlite3_exec(h, "UPDATE skqe_meta SET value = '5' WHERE key = 'schema_version'", nullptr, nullptr, nullptr);
    sqlite3_close(h);
    {
        AssetSyncOptions so;
        so.db = db;
        so.quiet = true;
        so.noRebuild = true;
        std::string err;
        CHECK(SyncAssets(so, &err) == 1 && err.find("schema version 5") != std::string::npos);
    }
    r = SyncAndCompare("old schema", db, in);
    CHECK(r.rebuilt);

    // The comparison itself sees a difference.
    skqe::SqliteOpen16(db, &h);
    sqlite3_exec(h, "UPDATE files SET is_winner = 1 - is_winner WHERE file_id = (SELECT min(file_id) FROM files)", nullptr,
                 nullptr, nullptr);
    sqlite3_close(h);
    std::string report;
    CHECK(!CompareAssetDbs(db, db + L".fresh", &report) && report.find("table files") != std::string::npos);
}

void TestAssetSyncMo2() {
    const std::wstring root = FixtureDir() + L"syncmo2\\";
    const std::wstring data = root + L"Data\\", inst = root + L"instance\\", db = root + L"assets.db";
    const std::wstring prof = inst + L"profiles\\Default\\";
    WriteFile(inst + L"ModOrganizer.ini", "[General]\r\ngameName=Skyrim Special Edition\r\n");
    WriteFile(prof + L"modlist.txt", "+ModY\r\n+ModX\r\n-ModZ\r\n");
    WriteFile(prof + L"plugins.txt", "*X.esp\r\n");
    WriteFile(prof + L"Skyrim.ini", "[Archive]\r\nsResourceArchiveList=Extra.bsa\r\nsResourceArchiveList2=\r\n");
    WriteFile(data + L"textures\\t.dds", Dds(4, 4));
    WriteFile(data + L"Extra.bsa", Bsa("textures", {{"t.dds", Dds(8, 8)}, {"e.dds", Dds(8, 8)}}));
    WriteFile(data + L"Second.bsa", Bsa("textures", {{"e.dds", Dds(16, 16)}}));
    WriteFile(inst + L"mods\\ModX\\textures\\u.dds", Dds(8, 8));
    WriteFile(inst + L"mods\\ModY\\textures\\u.dds", Dds(16, 16));
    WriteFile(inst + L"mods\\ModZ\\textures\\u.dds", Dds(16, 16));
    WriteFile(inst + L"mods\\ModX\\X.esp", "TES4");
    WriteFile(inst + L"mods\\ModX\\X.bsa", Bsa("textures", {{"x.dds", Dds(4, 4)}}));

    AssetOptions in;
    in.data = data;
    in.mo2 = inst;
    in.profile = L"Default";
    in.hash = true;
    in.skip = {"files_path"};  // winners by the full recompute
    {
        AssetOptions b = in;
        b.out = db;
        b.quiet = true;
        std::string err;
        CHECK(BuildAssets(b, &err) == 0);
    }
    AssetSyncResult r = SyncAndCompare("mo2 no change", db, in);
    CHECK(!r.rebuilt && r.added == 0 && r.changed == 0);

    // The ini archive list: Second.bsa joins and outranks Extra.bsa.
    WriteFile(prof + L"Skyrim.ini", "[Archive]\r\nsResourceArchiveList=Extra.bsa, Second.bsa\r\nsResourceArchiveList2=\r\n");
    r = SyncAndCompare("ini list", db, in);
    CHECK(r.archivesReranked == 2);  // Second.bsa loads, X.bsa moves up one

    // modlist: ModZ enabled and on top; ModY disabled. Virtual Data moves.
    WriteFile(prof + L"modlist.txt", "+ModZ\r\n-ModY\r\n+ModX\r\n");
    r = SyncAndCompare("modlist", db, in);
    CHECK(r.inDataChanged >= 2 && r.added == 0);

    // A mod's file changed (hashed database: hashes follow).
    Rewrite(inst + L"mods\\ModX\\textures\\u.dds", Dds(4, 4));
    r = SyncAndCompare("mo2 changed", db, in);
    CHECK(r.changed == 1);
}

// build-db --mo2: plugins from the virtual Data (overwrite > mods by modlist.txt > Data).
void TestBuildDbMo2(const std::wstring& patterns) {
    const std::wstring root = FixtureDir() + L"mo2db\\";
    RemoveFixture(root);
    const std::wstring data = root + L"Data\\", inst = root + L"instance\\";
    auto plugin = [](const char* edid) {
        Bytes b = Header({});
        b.add(Group("WEAP", 0, Weapon(0x800, edid, 5)));
        return std::string(b.b.begin(), b.b.end());
    };
    WriteFile(inst + L"ModOrganizer.ini", "[General]\r\ngameName=Skyrim Special Edition\r\n");
    WriteFile(inst + L"profiles\\Default\\modlist.txt", "# order\r\n+ModY\r\n+ModX\r\n-ModZ\r\n");
    WriteFile(inst + L"profiles\\Default\\plugins.txt", "*A.esp\r\n*X.esp\r\n*Z.esp\r\n*O.esp\r\n");
    WriteFile(data + L"A.esp", plugin("FromData"));
    WriteFile(data + L"X.esp", plugin("XFromData"));
    WriteFile(inst + L"mods\\ModX\\X.esp", plugin("XFromModX"));
    WriteFile(inst + L"mods\\ModY\\X.esp", plugin("XFromModY"));
    WriteFile(inst + L"mods\\ModZ\\Z.esp", plugin("FromZ"));
    WriteFile(inst + L"overwrite\\O.esp", plugin("FromOverwrite"));

    BuildOptions opt;
    opt.out = root + L"mo2.db";
    opt.data = data;
    opt.patterns = patterns;
    opt.quiet = true;
    opt.threads = 2;
    std::wstring pluginsTxt;
    std::string err;
    CHECK(Mo2VirtualPlugins(data, inst, L"Default", &opt.present, &pluginsTxt, &err));
    CHECK(SamePath(pluginsTxt, inst + L"profiles\\Default\\plugins.txt"));
    opt.loadOrderFile = pluginsTxt;
    opt.dataSource = "MO2 test";
    int rc = BuildDb(opt, &err);
    if (rc) fprintf(stderr, "build-db: %s\n", err.c_str());
    CHECK(rc == 0);
    sqlite3* db = nullptr;
    skqe::SqliteOpen16(opt.out, &db);
    auto edid = [&](const char* name) {
        return Query(db, std::string("SELECT f.edid FROM forms f JOIN plugins p USING(plugin_no) WHERE p.name = '") + name + "'");
    };
    CHECK(edid("X.esp") == "XFromModY");  // the higher mod in modlist.txt, over ModX and Data
    CHECK(edid("A.esp") == "FromData");
    CHECK(edid("O.esp") == "FromOverwrite");
    // Z.esp's mod is disabled: like a plugins.txt entry with no file, it isn't loaded.
    CHECK(Query(db, "SELECT count(*) FROM plugins WHERE name = 'Z.esp'") == "0");
    CHECK(Query(db, "SELECT count(*) FROM plugins") == "3");
    CHECK(Query(db, "SELECT value FROM skqe_meta WHERE key = 'data_source'") == "MO2 test");
    sqlite3_close(db);
}

// db sync on a build-db --mo2 database: the plugins that live in MO2 mod folders stay (the database records its
// MO2 source), a new mod plugin is picked up, the result equals a fresh MO2 build, and a vanished instance is an error.
void TestSyncMo2(const std::wstring& patterns) {
    const std::wstring root = FixtureDir() + L"mo2sync\\";
    RemoveFixture(root);
    const std::wstring data = root + L"Data\\", inst = root + L"instance\\", prof = inst + L"profiles\\Default\\";
    auto plugin = [](const char* edid) {
        Bytes b = Header({});
        b.add(Group("WEAP", 0, Weapon(0x800, edid, 5)));
        return std::string(b.b.begin(), b.b.end());
    };
    WriteFile(inst + L"ModOrganizer.ini", "[General]\r\ngameName=Skyrim Special Edition\r\n");
    WriteFile(prof + L"modlist.txt", "# order\r\n+ModY\r\n+ModX\r\n-ModZ\r\n");
    WriteFile(prof + L"plugins.txt", "*A.esp\r\n*X.esp\r\n*O.esp\r\n");
    WriteFile(data + L"A.esp", plugin("FromData"));
    WriteFile(inst + L"mods\\ModX\\X.esp", plugin("XFromModX"));
    WriteFile(inst + L"mods\\ModY\\Y.esp", plugin("FromModY"));
    WriteFile(inst + L"overwrite\\O.esp", plugin("FromOverwrite"));

    auto mo2Options = [&](const std::wstring& out) {
        BuildOptions o;
        o.out = out;
        o.data = data;
        o.patterns = patterns;
        o.quiet = true;
        o.threads = 2;
        std::wstring txt;
        std::string err;
        const bool ok = Mo2VirtualPlugins(data, inst, L"Default", &o.present, &txt, &err);
        if (!ok) fprintf(stderr, "sync mo2 fixture: %s\n", err.c_str());
        CHECK(ok);
        o.loadOrderFile = txt;
        o.dataSource = "MO2 " + Utf8(inst) + ", profile Default";
        o.mo2Instance = inst;
        o.mo2Profile = L"Default";
        return o;
    };
    BuildOptions b = mo2Options(root + L"mo2.db");
    std::string err;
    CHECK(BuildDb(b, &err) == 0);

    auto value = [&](const std::wstring& dbPath, const char* sql) {
        sqlite3* d = nullptr;
        skqe::SqliteOpen16(dbPath, &d);
        const std::string v = Query(d, sql);
        sqlite3_close(d);
        return v;
    };
    const char* kLoaded = "SELECT count(*) FROM plugins WHERE load_order >= 0";
    CHECK(value(b.out, kLoaded) == "3");

    SyncOptions so;
    so.db = b.out;
    so.patterns = patterns;
    so.threads = 2;
    so.quiet = true;
    SyncResult r;
    CHECK(SyncDb(so, &err, &r) == 0);
    if (r.action != "up to date") fprintf(stderr, "sync mo2 no change: action '%s' (%s)\n", r.action.c_str(), r.reason.c_str());
    CHECK(r.action == "up to date");
    CHECK(r.removed == 0);
    CHECK(value(b.out, kLoaded) == "3");
    CHECK(value(b.out, "SELECT f.edid FROM forms f JOIN plugins p USING(plugin_no) WHERE p.name = 'X.esp'") == "XFromModX");
    CHECK(value(b.out, "SELECT value FROM skqe_meta WHERE key = 'data_source'").find("MO2") == 0);

    // A new plugin in an enabled mod folder, listed in the profile's plugins.txt, is picked up.
    WriteFile(inst + L"mods\\ModY\\N.esp", plugin("NewInMod"));
    WriteFile(prof + L"plugins.txt", "*A.esp\r\n*X.esp\r\n*O.esp\r\n*N.esp\r\n");
    r = SyncResult();
    CHECK(SyncDb(so, &err, &r) == 0);
    if (r.action != "synced") fprintf(stderr, "sync mo2 new plugin: action '%s' (%s)\n", r.action.c_str(), r.reason.c_str());
    CHECK(r.action == "synced" && r.added == 1 && r.removed == 0);
    CHECK(value(b.out, kLoaded) == "4");
    BuildOptions fresh = mo2Options(root + L"fresh.db");
    CHECK(BuildDb(fresh, &err) == 0);
    std::string report;
    const bool same = CompareDbs(b.out, fresh.out, &report, 2);
    if (!same) fprintf(stderr, "sync mo2: synced and fresh differ:\n%s", report.c_str());
    CHECK(same);

    // The instance is gone: an error, never a quiet fall back to the Data folder.
    skqe::platform::MovePath((root + L"instance"), (root + L"instance_away"));
    err.clear();
    CHECK(SyncDb(so, &err, &r) != 0);
    CHECK(err.find("MO2") != std::string::npos);
    CHECK(value(b.out, kLoaded) == "4");
    skqe::platform::MovePath((root + L"instance_away"), (root + L"instance"));
}

}  // namespace

// Writes valid hand-built inputs as fuzzing seeds (CI cannot ship real
// plugins): plain, compressed and nested-group plugins, a strings file and a
// zlib stream.
#include "test_dbq_textures.inc"
#include "test_vortex_skip.inc"
#include "invalid_refs.h"
#include "test_invalid_refs.inc"
#include "test_corpus.inc"
#include "test_dump_strings.inc"
#include "test_corpus_pg.inc"
#include "test_corpus_assets_pg.inc"
#include "test_asset_refs.inc"

// skqe_tests --make-tiny <dir> [patterns.json]: a tiny, made-up but self-consistent
// load order (two plugins, loose files and a BSA) and the two databases built from it,
// with their DDL. For panel and lookup tests that need a real database of the current
// schema; regenerate after every schema change.
int MakeTiny(const std::wstring& dir, const std::wstring& patterns) {
    const std::wstring root = dir + (dir.empty() || dir.back() == L'\\' ? L"" : L"\\");
    const std::wstring data = root + L"Data\\";
    auto save = [&](const std::wstring& path, const Bytes& b) { WriteFile(path, std::string(b.b.begin(), b.b.end())); };
    auto named = [](const char* sig, uint32_t id, const char* edid, const char* full) {
        Bytes body = Sub("EDID", Zstring(edid));
        if (full) body.add(Sub("FULL", Zstring(full)));
        return Rec(sig, id, body);
    };
    // Tiny.esm: a keyword, two weapons, an armor, an NPC
    Bytes master = Header({});
    master.b[8] = 1;  // ESM
    master.add(Group("KYWD", 0, named("KYWD", 0x800, "TinyKeyword", nullptr)))
        .add(Group("WEAP", 0, Weapon(0x801, "TinySword", 7).add(Weapon(0x802, "TinyAxe", 9))))
        .add(Group("ARMO", 0, named("ARMO", 0x803, "TinyCuirass", "Tiny Cuirass")))
        .add(Group("NPC_", 0, named("NPC_", 0x804, "TinyNpc", nullptr)));
    save(data + L"Tiny.esm", master);
    // TinyPatch.esp: overrides TinySword (more damage), adds a weapon of its own
    Bytes patch = Header({"Tiny.esm"});
    patch.add(Group("WEAP", 0, Weapon(0x00000801, "TinySword", 12).add(Weapon(0x01000800, "TinyDagger", 4))));
    save(data + L"TinyPatch.esp", patch);
    // assets: loose textures, and a BSA whose copy of one of them loses to the loose file
    WriteFile(data + L"textures\\tiny\\a.dds", Dds(4, 4));
    WriteFile(data + L"textures\\tiny\\b.dds", Dds(8, 8));
    WriteFile(data + L"Tiny.bsa", Bsa("textures\\tiny", {{"b.dds", Dds(4, 4)}, {"c.dds", Dds(4, 4)}}));
    WriteFile(root + L"plugins.txt", "*Tiny.esm\r\n*TinyPatch.esp\r\n");

    std::string err;
    BuildOptions o;
    o.out = root + L"tiny_plugins.db";
    o.data = data;
    o.loadOrderFile = root + L"plugins.txt";
    o.patterns = patterns;
    o.quiet = true;
    if (BuildDb(o, &err) != 0) {
        fprintf(stderr, "build-db: %s\n", err.c_str());
        return 1;
    }
    AssetOptions a;
    a.out = root + L"tiny_assets.db";
    a.data = data;
    a.loadOrderFile = root + L"plugins.txt";
    a.quiet = true;
    if (BuildAssets(a, &err) != 0) {
        fprintf(stderr, "build-assets: %s\n", err.c_str());
        return 1;
    }
    // the DDL of each, as SQLite stores it
    for (const auto& [db, sql] : {std::pair<std::wstring, std::wstring>{L"tiny_plugins.db", L"tiny_plugins.ddl.sql"},
                                  std::pair<std::wstring, std::wstring>{L"tiny_assets.db", L"tiny_assets.ddl.sql"}}) {
        sqlite3* h = nullptr;
        if (skqe::SqliteOpen16((root + db), &h) != SQLITE_OK) return 1;
        std::string ddl = "-- " + Utf8(db) + ": schema as built by skqe (sqlite_master)\n";
        sqlite3_stmt* st = nullptr;
        sqlite3_prepare_v2(h,
                           "SELECT type, name, sql FROM sqlite_master WHERE sql IS NOT NULL "
                           "ORDER BY CASE type WHEN 'table' THEN 0 WHEN 'view' THEN 1 WHEN 'index' THEN 2 ELSE 3 END, name",
                           -1, &st, nullptr);
        while (st && sqlite3_step(st) == SQLITE_ROW) ddl += std::string(reinterpret_cast<const char*>(sqlite3_column_text(st, 2))) + ";\n\n";
        if (st) sqlite3_finalize(st);
        sqlite3_close(h);
        WriteFile(root + sql, ddl);
    }
    printf("wrote %s: Data\\, plugins.txt, tiny_plugins.db, tiny_assets.db and their .ddl.sql\n", Utf8(root).c_str());
    return 0;
}

int WriteSeeds(const std::wstring& dir) {
    std::error_code ec;
    tfs::create_directories(dir, ec);  // parents too
    Bytes plain = Header({"Skyrim.esm"});
    plain.add(Group("WEAP", 0, Weapon(0x01000800, "TestSword", 7).add(Weapon(0x00012EB7, "IronSword", 9))));
    Bytes inner = Sub("EDID", Zstring("Packed")).add(Sub("DATA", Bytes().u32(25).f32(9.0f).u16(7)));
    Bytes packed;
    packed.u32(static_cast<uint32_t>(inner.size())).add(StoredZlib(inner));
    Bytes compressed = Header({}).add(Group("WEAP", 0, Rec("WEAP", 0x800, packed, 0x00040000)));
    Bytes refr = Rec("REFR", 0x801, Sub("NAME", Bytes().u32(0x800)).add(Sub("DATA", Bytes().f32(1).f32(2).f32(3).f32(0).f32(0).f32(0))));
    Bytes cell = Rec("CELL", 0x802, Sub("EDID", Zstring("TestCell")));
    Bytes cellKids = Group("\x02\x08\x00\x00", 6, Group("\x02\x08\x00\x00", 9, refr));
    Bytes nested = Header({}).add(Group("CELL", 0, Group("\x00\x00\x00\x00", 2, Group("\x00\x00\x00\x00", 3, cell.add(cellKids)))));
    Bytes armo = Header({}).add(Group("ARMO", 0, Rec("ARMO", 0x800, Sub("MO2S", Bytes().u32(1).u32(4).raw("Name", 4).u32(0x800).u32(0)))));
    Bytes strings;
    strings.u32(2).u32(12).u32(1).u32(0).u32(2).u32(6).raw("Hello", 6).raw("World", 6);
    Bytes zlib = Bytes().u32(17).add(StoredZlib(Bytes().raw("hello hello hello", 17)));
    const std::pair<const wchar_t*, const Bytes*> seeds[] = {
        {L"plain.esp", &plain}, {L"compressed.esp", &compressed}, {L"nested.esp", &nested},
        {L"armo.esp", &armo},   {L"strings.bin", &strings},       {L"zlib.bin", &zlib},
    };
    for (const auto& s : seeds) {
        std::ofstream out(skqe::platform::ResolveCase(dir + L"\\" + s.first), std::ios::binary);
        out.write(reinterpret_cast<const char*>(s.second->b.data()), static_cast<std::streamsize>(s.second->size()));
        if (!out) {
            fprintf(stderr, "cannot write seed %s\n", skqe::platform::ToUtf8(dir + L"\\" + s.first).c_str());
            return 1;
        }
    }
    printf("%zu seeds written\n", std::size(seeds));
    return 0;
}

// build-db --early: the early database's forms (winners too), form_names and plugins rows equal a full
// build's; a full build with --early ends as an ordinary database; sync and dbq refuse an early one.
// A TES4 header whose large ONAM is stored as XXXX + a subrecord of size 0 (like Unofficial Skyrim Special Edition
// Patch.esp): the header reader must take the ONAM's size from XXXX, not walk its data as subrecords. The ONAM data
// here holds bytes that read as a MAST and a CNAM subrecord.
void TestHeaderXxxx(const std::wstring& patterns) {
    const std::wstring root = FixtureDir() + L"hdrxxxx\\";
    RemoveFixture(root);
    const std::wstring data = root + L"Data\\";
    Bytes m;
    m.add(Weapon(0x800, "SwordM", 5));
    {
        Bytes b = Header({});
        b.add(Group("WEAP", 0, m));
        WriteFile(data + L"M.esm", std::string(b.b.begin(), b.b.end()));
    }
    Bytes onam;
    onam.sig("MAST").u16(5).raw("Evil ", 5).sig("CNAM").u16(4).raw("Bad ", 4);
    while (onam.size() < 70000) onam.u32(0x00000801);
    Bytes hedr;
    hedr.f32(1.71f).u32(123).u32(0x900);
    Bytes body = Sub("HEDR", hedr);
    body.add(Sub("CNAM", Zstring("RealAuthor"))).add(Sub("SNAM", Zstring("Real description")));
    body.add(Sub("MAST", Zstring("M.esm"))).add(Sub("DATA", Bytes().u32(0).u32(0)));
    body.add(Sub("XXXX", Bytes().u32(static_cast<uint32_t>(onam.size()))));
    body.sig("ONAM").u16(0).add(onam);
    body.add(Sub("INTV", Bytes().u32(1))).add(Sub("INCC", Bytes().u32(2)));
    {
        Bytes b = Rec("TES4", 0, body);
        Bytes recs;
        recs.add(Weapon(0x01000800, "SwordX", 6));
        b.add(Group("WEAP", 0, recs));
        WriteFile(data + L"X.esp", std::string(b.b.begin(), b.b.end()));
    }
    WriteFile(root + L"plugins.txt", "*M.esm\r\n*X.esp\r\n");
    BuildOptions opt;
    opt.out = root + L"x.db";
    opt.data = data;
    opt.loadOrderFile = root + L"plugins.txt";
    opt.patterns = patterns;
    opt.quiet = true;
    opt.threads = 2;
    std::string err;
    const int rc = BuildDb(opt, &err);
    if (rc) fprintf(stderr, "build-db (XXXX header): %s\n", err.c_str());
    CHECK(rc == 0);
    sqlite3* db = nullptr;
    skqe::SqliteOpen16(opt.out, &db);
    CHECK(Query(db, "SELECT author FROM plugins WHERE name = 'X.esp'") == "RealAuthor");
    CHECK(Query(db, "SELECT description FROM plugins WHERE name = 'X.esp'") == "Real description");
    CHECK(Query(db, "SELECT num_records FROM plugins WHERE name = 'X.esp'") == "123");
    CHECK(Query(db, "SELECT count(*) FROM plugin_masters WHERE plugin_no = (SELECT plugin_no FROM plugins WHERE name = 'X.esp')") == "1");
    CHECK(Query(db, "SELECT p.name FROM plugin_masters k JOIN plugins p ON p.plugin_no = k.master_no "
                    "WHERE k.plugin_no = (SELECT plugin_no FROM plugins WHERE name = 'X.esp')") == "M.esm");
    sqlite3_close(db);
}

void TestEarlyDb(const std::wstring& patterns) {
    const std::wstring root = FixtureDir() + L"early\\";
    RemoveFixture(root);
    const std::wstring data = root + L"Data\\";
    auto weapon = [](uint32_t id, const char* edid, const char* full, uint32_t flags = 0, std::vector<uint32_t> kw = {}) {
        Bytes d;
        d.u32(25).f32(9.0f).u16(7);
        Bytes body = Sub("EDID", Zstring(edid));
        if (full) body.add(Sub("FULL", Zstring(full)));
        if (!kw.empty()) {
            Bytes k;
            for (uint32_t v : kw) k.u32(v);
            body.add(Sub("KSIZ", Bytes().u32(static_cast<uint32_t>(kw.size())))).add(Sub("KWDA", k));
        }
        return Rec("WEAP", id, body.add(Sub("DATA", d)), flags);
    };
    auto plugin = [](const Bytes& header, const Bytes& recs) {
        Bytes b = header;
        b.add(Group("WEAP", 0, recs));
        return std::string(b.b.begin(), b.b.end());
    };
    Bytes a;
    a.add(weapon(0x800, "SwordA", "Iron Thing")).add(weapon(0x801, "AxeA", nullptr)).add(weapon(0x802, "GoneA", nullptr, 0x20));
    WriteFile(data + L"A.esm", plugin(Header({}), a));
    Bytes b;  // overrides A's sword with a new name, adds its own dagger
    b.add(weapon(0x000800, "SwordA", "Better Iron")).add(weapon(0x01000800, "DaggerB", "Dagger"));
    WriteFile(data + L"B.esp", plugin(Header({"A.esm"}), b));
    Bytes c;  // overrides A's axe: the winner (twice: a form occurring twice in one plugin, the later record wins)
    c.add(weapon(0x000801, "AxeA", "Axe of C", 0, {0x0A01, 0x0A02})).add(weapon(0x000801, "AxeA", "Axe of C again", 0, {0x0B01, 0x0B02, 0x0B03}));
    WriteFile(data + L"C.esp", plugin(Header({"A.esm"}), c));
    WriteFile(root + L"plugins.txt", "*A.esm\r\n*B.esp\r\n*C.esp\r\n");

    auto build = [&](const wchar_t* name, bool early, bool earlyOnly) {
        BuildOptions opt;
        opt.out = root + name;
        opt.data = data;
        opt.loadOrderFile = root + L"plugins.txt";
        opt.patterns = patterns;
        opt.quiet = true;
        opt.threads = 2;
        opt.early = early;
        opt.earlyOnly = earlyOnly;
        std::string err;
        const int rc = BuildDb(opt, &err);
        if (rc) fprintf(stderr, "build-db: %s\n", err.c_str());
        CHECK(rc == 0);
    };
    build(L"early.db", false, true);
    build(L"full.db", false, false);
    build(L"both.db", true, false);

    auto all = [](sqlite3* db, const std::string& select) {
        return Query(db, "SELECT group_concat(r, ';') FROM (" + select + ")");
    };
    const std::string forms =
        "SELECT id || ',' || form_key || ',' || plugin_no || ',' || type || ',' || coalesce(edid, '-') || ',' || flags || ',' || "
        "coalesce(form_version, '-') || ',' || coalesce(parent_key, '-') || ',' || stored_formid || ',' || is_winner AS r "
        "FROM forms ORDER BY form_key, plugin_no";
    const std::string names =
        "SELECT form_key || ',' || plugin_no || ',' || coalesce(edid, '-') || ',' || coalesce(name, '-') AS r "
        "FROM form_names ORDER BY form_key, plugin_no";
    const std::string plugins =
        "SELECT plugin_no || ',' || name || ',' || coalesce(load_order, '-') || ',' || is_light || ',' || is_master AS r "
        "FROM plugins ORDER BY plugin_no";
    sqlite3 *e = nullptr, *f = nullptr, *both = nullptr;
    skqe::SqliteOpen16((root + L"early.db"), &e);
    skqe::SqliteOpen16((root + L"full.db"), &f);
    skqe::SqliteOpen16((root + L"both.db"), &both);
    CHECK(!all(f, forms).empty());
    CHECK(all(e, forms) == all(f, forms));
    CHECK(all(e, names) == all(f, names));
    CHECK(all(e, plugins) == all(f, plugins));
    CHECK(Query(e, "SELECT edid FROM forms WHERE type = 'WEAP' AND is_winner AND form_key = 1") == "");  // keys, not stored ids
    CHECK(Query(e, "SELECT p.name FROM forms f JOIN plugins p USING(plugin_no) WHERE f.edid = 'AxeA' AND f.is_winner") == "C.esp");
    CHECK(Query(e, "SELECT n.name FROM form_names n JOIN plugins p USING(plugin_no) WHERE p.name = 'B.esp' AND n.edid = 'SwordA'") ==
          "Better Iron");
    CHECK(Query(e, "SELECT count(*) FROM form_names WHERE rowid IN (SELECT rowid FROM fts_names_tri WHERE fts_names_tri MATCH 'Iron')") ==
          "2");
    CHECK(Query(e, "SELECT value FROM skqe_meta WHERE key = 'build_state'") == "early");
    CHECK(Query(e, "SELECT count(*) FROM weap") == "0");  // the full build's tables are there, empty
    CHECK(Query(e, "SELECT count(*) FROM t_weap") == "0");
    // Schema 19: forms.id (2^40 + plugin_no * 2^24 + record index) is the same in the early and the full build; the
    // type table's view shows what its physical table holds, joined to forms by id.
    CHECK(Query(f, "SELECT count(*) FROM forms WHERE id < 1099511627776 + plugin_no * 16777216 + 1") == "0");
    CHECK(Query(f, "SELECT count(DISTINCT id) = count(*) FROM forms") == "1");
    CHECK(Query(f, "SELECT count(*) FROM weap") == Query(f, "SELECT count(*) FROM t_weap"));
    CHECK(Query(f, "SELECT count(*) FROM weap") != "0");
    CHECK(Query(f, "SELECT count(*) FROM t_weap t LEFT JOIN forms f ON f.id = t.id WHERE f.id IS NULL") == "0");
    // The copy of a form occurring twice in a plugin has an id of its own, and so do its type table rows.
    CHECK(Query(f, "SELECT count(*) || '|' || count(DISTINCT id) FROM forms WHERE edid = 'AxeA' AND plugin_no = "
                   "(SELECT plugin_no FROM plugins WHERE name = 'C.esp')") == "2|2");
    CHECK(Query(f, "SELECT group_concat(\"full\", ';') FROM (SELECT t.\"full\" FROM t_weap t JOIN forms f ON f.id = t.id "
                   "WHERE f.edid = 'AxeA' AND f.plugin_no = (SELECT plugin_no FROM plugins WHERE name = 'C.esp') ORDER BY t.id)") ==
          "Axe of C;Axe of C again");
    CHECK(Query(f, "SELECT t.\"full\" FROM t_weap t JOIN forms f ON f.id = t.id WHERE f.edid = 'AxeA' AND f.is_winner") ==
          "Axe of C again");
    // Child rows of the two copies: each sits under its own form_id; ordered by (form_id, idx) the first copy's rows come
    // first, then the second's (file order); the early build holds no child rows, the full and the early-then-full builds agree.
    const std::string cCopies =
        "FROM forms f WHERE f.edid = 'AxeA' AND f.plugin_no = (SELECT plugin_no FROM plugins WHERE name = 'C.esp')";
    CHECK(Query(f, "SELECT group_concat(n, ';') FROM (SELECT (SELECT count(*) FROM t_weap_kwda k WHERE k.form_id = f.id) AS n " +
                       cCopies + " ORDER BY f.id)") == "2;3");
    CHECK(Query(f, "SELECT group_concat(g, ';') FROM (SELECT (SELECT group_concat(k.idx, ',') FROM t_weap_kwda k WHERE k.form_id = f.id) "
                   "AS g " + cCopies + " ORDER BY f.id)") == "0,1;0,1,2");
    CHECK(Query(f, "SELECT count(*) FROM t_weap_kwda k JOIN forms f ON f.id = k.form_id WHERE f.edid = 'AxeA' AND f.plugin_no = "
                   "(SELECT plugin_no FROM plugins WHERE name = 'C.esp')") == "5");
    CHECK(Query(f, "SELECT group_concat(g, ';') FROM (SELECT (f.id - (SELECT min(id) FROM forms WHERE edid = 'AxeA' AND plugin_no = f.plugin_no)) || ':' || k.idx AS g "
                   "FROM t_weap_kwda k JOIN forms f ON f.id = k.form_id WHERE f.edid = 'AxeA' AND f.plugin_no = "
                   "(SELECT plugin_no FROM plugins WHERE name = 'C.esp') ORDER BY k.form_id, k.idx)") == "0:0;0:1;1:0;1:1;1:2");
    CHECK(Query(f, "SELECT count(*) FROM t_weap_kwda k LEFT JOIN forms f ON f.id = k.form_id WHERE f.id IS NULL") == "0");
    CHECK(Query(e, "SELECT count(*) FROM t_weap_kwda") == "0");
    // The keyword column (the first column after form_id, idx): the copies' values agree between the builds.
    const std::string kwCol = Query(f, "SELECT name FROM pragma_table_info('t_weap_kwda') WHERE cid = 2");
    CHECK(!kwCol.empty());
    const std::string kwDump = "SELECT group_concat(g, ';') FROM (SELECT k.form_id || ':' || k.idx || ':' || k.\"" + kwCol +
                               "\" AS g FROM t_weap_kwda k ORDER BY k.form_id, k.idx)";
    CHECK(Query(f, kwDump).find(";") != std::string::npos);
    CHECK(Query(both, kwDump) == Query(f, kwDump));
    CHECK(Query(f, "SELECT data_table FROM st_tables WHERE table_name = 'weap'") == "t_weap");
    CHECK(Query(f, "SELECT data_table FROM st_tables WHERE table_name = 'form_refs'") == "t_form_refs");
    CHECK(Query(f, "SELECT count(*) FROM form_refs") == Query(f, "SELECT count(*) FROM t_form_refs"));
    CHECK(Query(f, "SELECT count(*) FROM tes4") == Query(f, "SELECT count(*) FROM plugins WHERE load_order >= 0"));  // by plugin_no
    // --early then the full build: an ordinary database in the end.
    CHECK(all(both, forms) == all(f, forms));
    CHECK(Query(both, "SELECT count(*) FROM skqe_meta WHERE key = 'build_state'") == "0");
    CHECK(Query(both, "SELECT count(*) FROM weap") == Query(f, "SELECT count(*) FROM weap"));
    CHECK(!skqe::platform::Exists((root + L"both.db.early")));
    sqlite3_close(e);
    sqlite3_close(f);
    sqlite3_close(both);
    // Finding 2: a reader holding the early file's read lock while the full build finishes (ANALYZE used to scan and
    // write the attached early file and fail with SQLITE_BUSY after the full database was committed).
    // No timing: the build's test hook opens the read transaction right after the early pass, before the full build starts.
    {
        std::atomic<int> got{0};  // 1 = held the lock on an early database, 2 = it had no sqlite_stat1 when released
        std::atomic<bool> stop{false};
        const std::wstring out = root + L"held.db";
        sqlite3* r = nullptr;
        std::thread reader;
        BuildOptions opt;
        opt.afterEarlyForTest = [&](const std::wstring& early) {
            if (skqe::SqliteOpen16(early, &r) != SQLITE_OK) return;
            sqlite3_busy_timeout(r, 0);
            if (sqlite3_exec(r, "BEGIN", nullptr, nullptr, nullptr) == SQLITE_OK &&
                Query(r, "SELECT count(*) FROM skqe_meta WHERE key = 'build_state' AND value = 'early'") == "1" &&
                Query(r, "SELECT count(*) FROM forms") != "0")
                got = 1;
            if (got != 1) return;
            // Hold it until the full build has committed and closed its file (its lock is exclusive until then).
            // Polling X.db.building takes a shared lock on it every millisecond, so this also checks that a reader
            // peeking at the new file can't fail the build: before the build waited out such a lock, its schema
            // write failed with "database is locked" whenever a poll landed on it (about 1 run in 4).
            reader = std::thread([&] {
                const std::string tmp = Utf8(out + L".building");
                for (int i = 0; i < 120000 && !stop; ++i) {
                    sqlite3* t = nullptr;
                    bool done = false;
                    if (sqlite3_open_v2(tmp.c_str(), &t, SQLITE_OPEN_READONLY, nullptr) == SQLITE_OK) {
                        sqlite3_busy_timeout(t, 0);
                        done = Query(t, "SELECT count(*) FROM skqe_meta WHERE key = 'built_by'") == "1";
                    }
                    sqlite3_close(t);
                    if (done) break;
                    skqe::platform::SleepMs(1);
                }
                if (Query(r, "SELECT count(*) FROM sqlite_master WHERE name = 'sqlite_stat1'") == "0") got = 2;
                sqlite3_exec(r, "ROLLBACK", nullptr, nullptr, nullptr);
                sqlite3_close(r);
                r = nullptr;
            });
        };
        opt.out = out;
        opt.data = data;
        opt.loadOrderFile = root + L"plugins.txt";
        opt.patterns = patterns;
        opt.quiet = true;
        opt.threads = 2;
        opt.early = true;
        std::string err;
        const int rc = BuildDb(opt, &err);
        stop = true;
        if (reader.joinable()) reader.join();
        else if (r) sqlite3_close(r);
        if (rc) fprintf(stderr, "build-db (reader held): %s\n", err.c_str());
        CHECK(got == 2);  // the reader did hold an early database, and the early file got no sqlite_stat1
        CHECK(rc == 0);
        sqlite3* h = nullptr;
        skqe::SqliteOpen16(out, &h);
        CHECK(Query(h, "SELECT count(*) FROM skqe_meta WHERE key = 'build_state'") == "0");
        sqlite3_close(h);
    }
    // Finding 9: an early database that lacks one plugin's forms (a plugin pass B could not read) is not reused:
    // form_names in the final database is complete. The build's test hook removes B.esp's rows from the early file
    // right after the early pass (deterministic: no thread, no race).
    {
        bool cut = false;
        const std::wstring out = root + L"cut.db";
        BuildOptions opt;
        opt.afterEarlyForTest = [&](const std::wstring& early) {
            sqlite3* r = nullptr;
            if (skqe::SqliteOpen16(early, &r) == SQLITE_OK &&
                Query(r, "SELECT count(*) FROM skqe_meta WHERE key = 'build_state' AND value = 'early'") == "1" &&
                sqlite3_exec(r,
                             "DELETE FROM forms WHERE plugin_no = (SELECT plugin_no FROM plugins WHERE name = 'B.esp');"
                             "DELETE FROM form_names WHERE plugin_no = (SELECT plugin_no FROM plugins WHERE name = 'B.esp');",
                             nullptr, nullptr, nullptr) == SQLITE_OK)
                cut = true;
            sqlite3_close(r);
        };
        opt.out = out;
        opt.data = data;
        opt.loadOrderFile = root + L"plugins.txt";
        opt.patterns = patterns;
        opt.quiet = true;
        opt.threads = 2;
        opt.early = true;
        std::string err;
        const int rc = BuildDb(opt, &err);
        if (rc) fprintf(stderr, "build-db (early cut): %s\n", err.c_str());
        CHECK(rc == 0);
        CHECK(cut);  // the early file really lacked B.esp when the full build looked at it
        sqlite3 *c = nullptr, *g = nullptr;
        skqe::SqliteOpen16(out, &c);
        skqe::SqliteOpen16((root + L"full.db"), &g);
        CHECK(all(c, names) == all(g, names));
        CHECK(Query(c, "SELECT count(*) FROM form_names n JOIN plugins p USING(plugin_no) WHERE p.name = 'B.esp'") != "0");
        CHECK(Query(c, "SELECT count(*) FROM form_names WHERE rowid IN (SELECT rowid FROM fts_names_tri WHERE fts_names_tri MATCH 'Dagger')") == "1");
        sqlite3_close(c);
        sqlite3_close(g);
    }
    // db add / db drop / db sync on databases they must not touch.
    {
        auto copyTo = [&](const wchar_t* from, const wchar_t* to) {
            CHECK(tfs::copy_file((root + from), (root + to), tfs::copy_options::overwrite_existing));
        };
        auto setMeta = [&](const wchar_t* db, const char* key, const char* value) {
            sqlite3* h = nullptr;
            skqe::SqliteOpen16((root + db), &h);
            const std::string sql = std::string("DELETE FROM skqe_meta WHERE key = '") + key + "'; INSERT INTO skqe_meta VALUES('" + key +
                                    "', '" + value + "')";
            CHECK(sqlite3_exec(h, sql.c_str(), nullptr, nullptr, nullptr) == SQLITE_OK);
            sqlite3_close(h);
        };
        auto refused = [&](const wchar_t* db, const char* what) {
            AddOptions ao;
            ao.db = root + db;
            ao.modules = {"itm"};
            ao.patterns = patterns;
            ao.quiet = true;
            std::string err;
            CHECK(AddModules(ao, &err) != 0);
            CHECK(err.find(what) != std::string::npos);
            err.clear();
            CHECK(DropExtras(ao, &err) != 0);
            CHECK(err.find(what) != std::string::npos);
        };
        refused(L"early.db", "still being built");
        copyTo(L"full.db", L"failed.db");
        setMeta(L"failed.db", "build_state", "failed");
        refused(L"failed.db", "its build did not finish");
        copyTo(L"full.db", L"rowid.db");
        setMeta(L"rowid.db", "child_tables", "rowid");
        refused(L"rowid.db", "rebuild it with build-db");
        SyncOptions so;
        so.db = root + L"rowid.db";
        so.patterns = patterns;
        so.quiet = true;
        so.noRebuild = true;
        std::string err;
        SyncResult res;
        CHECK(SyncDb(so, &err, &res) != 0);
        CHECK(res.action == "refused" && err.find("child_tables") != std::string::npos);
    }
    // db sync leaves an early database to its build.
    {
        SyncOptions so;
        so.db = root + L"early.db";
        so.patterns = patterns;
        so.quiet = true;
        std::string err;
        CHECK(SyncDb(so, &err) != 0);
        CHECK(err.find("still being built") != std::string::npos);
    }
}

void TestFindStaging() {
    CHECK(QtIniDecode("@ByteArray(D:\\\\Games\\\\Skyrim)") == "D:\\Games\\Skyrim");
    CHECK(QtIniDecode("\"C:/a b\"") == "C:/a b");
    CHECK(QtIniDecode("@ByteArray(Caf\\xc3\\xa9)") == "Caf\xC3\xA9");
    CHECK(QtIniDecode("plain") == "plain");

    const std::wstring root = FixtureDir() + L"find\\";
    RemoveFixture(root);  // a previous run's instances would be found too
    const std::wstring game = root + L"Game\\", data = game + L"Data\\";
    const std::string rootA = Utf8(root);
    auto esc = [](std::string s) {
        std::string o;
        for (char c : s) {
            if (c == '\\') o += '\\';
            o += c;
        }
        return o;
    };
    const std::wstring custom = root + L"Custom\\Vortex Mods\\";
    WriteFile(data + L"Skyrim.esm", "TES4");
    WriteFile(custom + L"__vortex_staging_folder", "");
    WriteFile(custom + L"ModA\\a.esp", "x");
    auto manifest = [&](const std::string& files, const std::string& game_ = "skyrimse", const std::wstring& at = L"") {
        WriteFile(data + L"vortex.deployment.json",
                  "{\n \"instance\": \"x\",\n \"version\": 1,\n \"gameId\": \"" + game_ + "\",\n \"stagingPath\": \"" +
                      esc(Utf8(at.empty() ? custom.substr(0, custom.size() - 1) : at)) + "\",\n \"files\": " + files + "\n}\n");
    };
    StagingEnv env;
    env.appData = root + L"Roaming";
    env.localAppData = root + L"Local";
    env.programData = root + L"ProgramData";
    auto find = [&](const std::string& manager, StagingResult* r, std::string* err) {
        *r = StagingResult();
        err->clear();
        return FindStaging(data, manager, env, r, err);
    };
    StagingResult r;
    std::string err;

    // Nothing at all.
    CHECK(!find("", &r, &err) && err.find("no Vortex or MO2") != std::string::npos);

    // The manifest beats a default folder that has the marker and even a mod.
    WriteFile(env.appData + L"\\Vortex\\skyrimse\\mods\\__vortex_staging_folder", "");
    WriteFile(env.appData + L"\\Vortex\\skyrimse\\mods\\Old\\o.esp", "x");
    manifest("[{\"relPath\":\"a.esp\"}]");
    CHECK(find("", &r, &err) && r.chosen.manager == "vortex" && SamePath(r.chosen.staging, custom) && r.chosen.deployed);
    CHECK(r.all.size() == 1);

    // A manifest for another game, or pointing nowhere, isn't used; the default is.
    manifest("[]", "fallout4");
    CHECK(find("", &r, &err) && r.chosen.staging == FullPathForTest(env.appData + L"\\Vortex\\skyrimse\\mods\\"));
    manifest("[]", "skyrimse", root + L"Gone");
    CHECK(find("", &r, &err) && !r.chosen.deployed && r.chosen.staging != custom);

    // The marker with no mods doesn't count.
    skqe::platform::RemoveFile((env.appData + L"\\Vortex\\skyrimse\\mods\\Old\\o.esp"));
    skqe::platform::RemoveDir((env.appData + L"\\Vortex\\skyrimse\\mods\\Old"));
    CHECK(!find("vortex", &r, &err));

    // MO2: a global instance, stored the way Qt writes it, with a custom mods folder.
    const std::wstring inst = env.localAppData + L"\\ModOrganizer\\Skyrim Special Edition\\";
    auto ini = [&](const std::wstring& at, const std::wstring& gamePath, const std::string& extra = "") {
        WriteFile(at + L"ModOrganizer.ini", "[General]\r\ngameName=Skyrim Special Edition\r\nselected_profile=@ByteArray(Mine)\r\ngamePath=@ByteArray(" +
                                                esc(Utf8(gamePath)) + ")\r\n\r\n[Settings]\r\n" + extra);
        WriteFile(at + L"profiles\\Mine\\modlist.txt", "+A\r\n");
        WriteFile(at + L"profiles\\Other\\modlist.txt", "+A\r\n");
    };
    ini(inst, game.substr(0, game.size() - 1), "mod_directory=%BASE_DIR%/elsewhere\r\n");
    WriteFile(inst + L"elsewhere\\A\\a.esp", "x");
    CHECK(find("", &r, &err) && r.chosen.manager == "mo2" && r.chosen.profile == "Mine" && SamePath(r.chosen.staging, inst + L"elsewhere\\"));

    // Vortex with files deployed beats MO2, unless MO2 is asked for; a purged Vortex doesn't.
    manifest("[{\"relPath\":\"a.esp\"}]");
    CHECK(find("", &r, &err) && r.chosen.manager == "vortex" && r.all.size() == 2);
    CHECK(find("mo2", &r, &err) && r.chosen.manager == "mo2" && r.all.size() == 1);
    manifest("[ ]");
    CHECK(find("", &r, &err) && r.chosen.manager == "mo2");
    CHECK(find("vortex", &r, &err) && r.chosen.manager == "vortex" && !r.chosen.deployed);
    skqe::platform::RemoveFile((data + L"vortex.deployment.json"));

    // Another instance of the same game: can't tell, until MO2's current one says.
    const std::wstring second = env.localAppData + L"\\ModOrganizer\\Second\\";
    ini(second, game.substr(0, game.size() - 1));
    WriteFile(second + L"mods\\A\\a.esp", "x");
    CHECK(!find("", &r, &err) && err.find("more than one") != std::string::npos && r.all.size() == 2);
    env.mo2CurrentInstance = "second";
    CHECK(find("", &r, &err) && r.chosen.instanceName == "Second");
    env.mo2CurrentInstance.clear();
    RemoveFixture(second);

    // A portable instance, known only from nxmhandler.ini.
    RemoveFixture(inst);
    const std::wstring portable = root + L"Portable MO2\\";
    ini(portable, game.substr(0, game.size() - 1));
    WriteFile(portable + L"mods\\A\\a.esp", "x");
    WriteFile(env.localAppData + L"\\ModOrganizer\\nxmhandler.ini",
              "[handlers]\r\nsize=2\r\n1\\executable=" + esc(Utf8(portable)) + "ModOrganizer.exe\r\n2\\executable=C:\\\\Vortex\\\\Vortex.exe\r\n");
    CHECK(find("", &r, &err) && r.chosen.manager == "mo2" && r.chosen.instanceName.empty() && SamePath(r.chosen.staging, portable + L"mods\\"));

    // An instance of this game in another folder isn't chosen, but is reported.
    ini(portable, root.substr(0, root.size() - 1) + L"\\OtherGame");
    CHECK(!find("", &r, &err) && err.find("not for this Data") != std::string::npos && r.all.size() == 1 && !r.all[0].matchesData);
}

void TestSearch() {
    CHECK(AssetPathMatches("textures\\a\\iron.dds", "iron"));
    CHECK(AssetPathMatches("textures\\a\\iron.dds", "a\\iron"));
    CHECK(!AssetPathMatches("textures\\a\\iron.dds", "steel"));
    CHECK(AssetPathMatches("textures\\a\\iron.dds", "*.dds"));
    CHECK(AssetPathMatches("textures\\a\\iron.dds", "ir?n.*"));
    CHECK(!AssetPathMatches("textures\\a\\iron.dds", "textures*"));  // no \: file name only
    CHECK(AssetPathMatches("textures\\a\\iron.dds", "textures\\*\\iron.dds"));
    CHECK(AssetPathMatches("textures\\a\\iron.dds", "a\\iron*"));               // from any folder down
    CHECK(AssetPathMatches("textures\\a\\iron.dds", "textures\\a\\ir*.dds"));
    CHECK(!AssetPathMatches("textures\\a\\iron.dds", "b\\iron*"));
    CHECK(!AssetPathMatches("textures\\a\\iron.dds", "ures\\a\\iron*"));      // whole folder names only

    const std::wstring root = FixtureDir() + L"search\\";
    RemoveFixture(root);
    const std::wstring data = root + L"Data\\", staging = root + L"Staging\\";
    WriteFile(data + L"Textures\\Iron.dds", Dds(4, 4));
    WriteFile(staging + L"ModA\\Textures\\keep.dds", Dds(4, 4));
    WriteFile(staging + L"ModB\\textures\\iron.dds", Dds(4, 4));  // the same bytes, a separate file
    WriteFile(staging + L"__vortex_staging_folder", "");
    skqe::platform::MakeDir((staging + L"ModA\\Textures"));
    CHECK(skqe::platform::HardLink((staging + L"ModA\\Textures\\Iron.dds"), (data + L"Textures\\Iron.dds")));
    WriteFile(data + L"Pack.bsa", Bsa("textures", {{"iron.dds", Dds(4, 4)}, {"other.dds", Dds(4, 4)}}));
    WriteFile(staging + L"ModC\\Other.bsa", Bsa("textures", {{"iron.dds", Dds(4, 4)}}));
    skqe::platform::MakeDir((staging + L"ModA"));
    CHECK(skqe::platform::HardLink((staging + L"ModA\\Pack.bsa"), (data + L"Pack.bsa")));

    AssetSearchOptions opt;
    opt.threads = 3;
    opt.pattern = "iron.dds";
    opt.roots.push_back({data, "Data"});
    AssetSearchResult r;
    std::string err;
    CHECK(SearchAssets(opt, &r, &err));
    CHECK(r.files.size() == 1);
    if (r.files.size() == 1) {
        CHECK(r.files[0].path == "Textures\\Iron.dds");  // the loose file's spelling
        CHECK(r.files[0].copies.size() == 2);
        CHECK(r.files[0].copies[0].archive.empty() && r.files[0].copies[0].size > 0);
        CHECK(r.files[0].copies[1].archive == "Pack.bsa" && r.files[0].copies[1].in == std::vector<std::string>{"Data"});
    }
    CHECK(r.archivesRead == 1 && r.hardlinksMerged == 0);

    auto mods = StagingRoots(staging);
    CHECK(mods.size() == 3 && mods[0].name == "ModA");
    opt.roots.insert(opt.roots.end(), mods.begin(), mods.end());
    r = AssetSearchResult();
    CHECK(SearchAssets(opt, &r, &err));
    CHECK(r.files.size() == 1 && r.archivesRead == 2 && r.hardlinksMerged == 2);
    if (r.files.size() == 1) {
        const auto& c = r.files[0].copies;
        CHECK(c.size() == 4);  // Data+ModA hardlink, ModB, Pack.bsa (Data+ModA), ModC's archive
        if (c.size() == 4) {
            CHECK((c[0].in == std::vector<std::string>{"Data", "ModA"}) && c[0].archive.empty());
            CHECK((c[1].in == std::vector<std::string>{"ModB"}) && c[1].archive.empty());
            CHECK(c[2].archive == "Pack.bsa" && (c[2].in == std::vector<std::string>{"Data", "ModA"}));
            CHECK(c[3].archive == "Other.bsa" && (c[3].in == std::vector<std::string>{"ModC"}));
        }
    }

    // Wildcards reach into archives; a damaged archive warns and the rest still works.
    WriteFile(data + L"Broken.bsa", "not a bsa at all");
    opt.pattern = "oth*.dds";
    r = AssetSearchResult();
    CHECK(SearchAssets(opt, &r, &err));
    CHECK(r.files.size() == 1 && r.files[0].path == "textures\\other.dds" && r.warnings.size() == 1);

    // A regex: the whole path, any case, / between folders, classes intact.
    auto regexHits = [&](const char* p) {
        opt.pattern = p;
        opt.regex = true;
        r = AssetSearchResult();
        const bool ok = SearchAssets(opt, &r, &err);
        opt.regex = false;
        return ok ? static_cast<int>(r.files.size()) : -1;
    };
    CHECK(regexHits("TEXTURES/IRON\\.DDS$") == 1);
    CHECK(regexHits("textures/o.*\\.dds$") == 1);
    CHECK(regexHits("^iron") == 0);
    CHECK(regexHits("\\D+\\.dds$") >= 1);                                       // \D must not become \d
    CHECK(regexHits("[unclosed") == -1 && err.find("bad regex") != std::string::npos);

    opt.pattern = "";
    CHECK(!SearchAssets(opt, &r, &err));
    opt.pattern = "x";
    opt.roots.push_back({root + L"Nowhere", "Nowhere"});
    CHECK(!SearchAssets(opt, &r, &err));

    // Saved folders beat detection, and a saved staging folder gone missing is an error.
    StagingEnv env;
    env.appData = root + L"R";
    env.localAppData = root + L"L";
    env.programData = root + L"P";
    env.settingsFile = root + L"L\\skqe\\settings.json";
    skqe::platform::MakeDir((root + L"L"));
    CHECK(LoadStagingSettings(env).data.empty());
    StagingSettings saved;
    saved.data = data;
    saved.staging = staging;
    CHECK(SaveStagingSettings(env, saved, &err));
    CHECK(LoadStagingSettings(env).staging == staging);
    {
        // Saving the folders keeps every other setting in the file (it once rewrote the file with only these two).
        std::ofstream o(skqe::platform::ResolveCase(env.settingsFile), std::ios::binary);
        o << "{\"output.dir\": \"D:/out\", \"diagnostic\": true, \"data\": \"x\"}\n";
    }
    CHECK(SaveStagingSettings(env, saved, &err));
    {
        std::ifstream i(skqe::platform::ResolveCase(env.settingsFile), std::ios::binary);
        const std::string text((std::istreambuf_iterator<char>(i)), std::istreambuf_iterator<char>());
        CHECK(text.find("output.dir") != std::string::npos && text.find("diagnostic") != std::string::npos);
    }
    CHECK(LoadStagingSettings(env).data == data && LoadStagingSettings(env).staging == staging);
    CHECK(SaveStagingSettings(env, StagingSettings(), &err));  // --clear: only data and staging go
    {
        std::ifstream i(skqe::platform::ResolveCase(env.settingsFile), std::ios::binary);
        const std::string text((std::istreambuf_iterator<char>(i)), std::istreambuf_iterator<char>());
        CHECK(text.find("output.dir") != std::string::npos && text.find("\"data\"") == std::string::npos &&
              text.find("\"staging\"") == std::string::npos);
    }
    CHECK(SaveStagingSettings(env, saved, &err));
    int knowsBoth = 0;
    for (const auto& k : KnownSettings()) knowsBoth += std::string(k.key) == "data" || std::string(k.key) == "staging";
    CHECK(knowsBoth == 2);
    StagingResult found;
    CHECK(FindStaging(L"", "", env, &found, &err) && found.chosen.manager == "manual" && SamePath(found.chosen.staging, staging) && SamePath(found.data, data));
    CHECK(!FindStaging(L"", "vortex", env, &found, &err));  // asking for a manager skips the saved folder
    saved.staging = root + L"Gone";
    CHECK(SaveStagingSettings(env, saved, &err));
    found = StagingResult();
    CHECK(!FindStaging(L"", "", env, &found, &err) && err.find("saved staging") != std::string::npos);
}

// Field paths of skqe export --fields: [n] on a repeating subrecord picks an occurrence, [n] on a list value
// indexes inside it, and a sub-field name in the wrong case still finds the field.
void TestGatherField() {
    auto cond = [](int64_t func) {
        Value v = Value::Map();
        v.Set("func_idx", Value::Int(func));
        v.Set("Faction", Value::Str("Skyrim.esm:0F1ABC"));
        return v;
    };
    std::vector<Field> fields;
    auto add = [&](const char* sig, Value v) {
        Field f;
        f.sig = sig;
        f.value = std::move(v);
        f.decoded = true;
        fields.push_back(std::move(f));
    };
    add("EDID", Value::Str("X"));
    add("CTDA", cond(58));
    add("CTDA", cond(629));
    add("KWDA", Value::List({Value::Str("a"), Value::Str("b")}));
    add("CNTO", Value::List({Value::Str("item1"), Value::Int(3)}));
    add("CNTO", Value::List({Value::Str("item2"), Value::Int(1)}));
    add("SNAM", cond(1));
    CHECK(GatherField(fields, "CTDA", "[0].func_idx").AsInt() == 58);
    CHECK(GatherField(fields, "CTDA", "[1].func_idx").AsInt() == 629);
    CHECK(GatherField(fields, "CTDA", "[1]").kind() == Value::Kind::Map);
    CHECK(GatherField(fields, "CTDA", "[2]").IsNull());
    CHECK(GatherField(fields, "CTDA", "[x]").IsNull());
    CHECK(GatherField(fields, "CTDA", ".func_idx").Items().size() == 2);  // a name applies to every occurrence
    CHECK(GatherField(fields, "ctda", "[0].func_idx").AsInt() == 58);
    CHECK(GatherField(fields, "SNAM", "[0].func_idx").AsInt() == 1);      // a single occurrence is occurrence 0
    CHECK(GatherField(fields, "KWDA", "[1]").AsString() == "b");          // inside the value, as before
    const Value first = GatherField(fields, "CNTO", "[0]");               // list values: inside each, as before
    CHECK(first.kind() == Value::Kind::List && first.Items().size() == 2 && first.Items()[1].AsString() == "item2");
    CHECK(GatherField(fields, "SNAM", ".Faction").AsString() == "Skyrim.esm:0F1ABC");
    CHECK(GatherField(fields, "SNAM", ".faction").AsString() == "Skyrim.esm:0F1ABC");  // any case
    CHECK(GatherField(fields, "CTDA", "[0].FUNC_IDX").AsInt() == 58);
    CHECK(GatherField(fields, "SNAM", ".nope").IsNull());
    CHECK(GatherField(fields, "EDID", "").AsString() == "X");
    Value exact = Value::Map();  // an exact match wins over one in another case
    exact.Set("Rank", Value::Int(1));
    exact.Set("rank", Value::Int(2));
    CHECK(Select(exact, "rank").size() == 1 && Select(exact, "rank")[0].AsInt() == 2);
    CHECK(Select(exact, "RANK").size() == 1 && Select(exact, "RANK")[0].AsInt() == 1);
}

void TestSearchFilters() {
    const std::string rules =
        "# comment\nplugins, data\npex, scripts\npsc, scripts;source\nxml, a;b\n*_SUM.ini, seasons\n"
        "regex: _[A-Z]{3,5}\\.ini, data\n\nexclude: __folder_managed_by_vortex\n";
    SearchFilters f;
    std::string err;
    CHECK(f.Parse(rules, &err));
    CHECK(f.RuleCount() == 8 && f.ExcludeCount() == 1);
    CHECK(f.Allows("Skyrim.esm") && f.Allows("X.ESL"));
    CHECK(!f.Allows("sub\\X.esp"));
    CHECK(f.Allows("Scripts\\a.pex") && f.Allows("scripts\\deep\\a.pex"));
    CHECK(!f.Allows("textures\\a.pex") && !f.Allows("a.pex"));
    CHECK(f.Allows("source\\scripts\\a.psc") && f.Allows("scripts\\a.psc") && !f.Allows("other\\a.psc"));
    CHECK(f.Allows("anything\\a.wav") && f.Allows("a.wav"));                      // no rule: everywhere
    CHECK(f.Allows("Seasons\\Foo_SUM.ini") && !f.Allows("Foo_SUM.ini"));          // the earlier line wins over the regex
    CHECK(f.Allows("Foo_DISTR.ini") && !f.Allows("sub\\Foo_DISTR.ini"));          // regex: Data's top folder only
    CHECK(f.Allows("sub\\foo_distr.ini") && f.Allows("sub\\Foo_Toolong.ini"));    // the regex matches case, and 3 to 5 letters
    CHECK(!f.Allows("textures\\a\\__folder_managed_by_vortex"));

    std::vector<std::string> folders;
    bool root = false;
    CHECK(f.Narrow("*.pex", &folders, &root) && folders == std::vector<std::string>{"scripts"} && !root);
    CHECK(f.Narrow("x.xml", &folders, &root) && folders.size() == 2);
    CHECK(f.Narrow("*.esp", &folders, &root) && folders.empty() && root);
    CHECK(f.Narrow("*_SUM.ini", &folders, &root) && folders == std::vector<std::string>{"seasons"});
    CHECK(f.Narrow("*_DISTR.ini", &folders, &root) && folders.empty() && root);
    CHECK(!f.Narrow("barenziah", &folders, &root));
    CHECK(!f.Narrow("*.wav", &folders, &root));
    CHECK(!f.Narrow("textures\\iron*", &folders, &root));

    SearchFilters bad;
    CHECK(!bad.Parse("pex\n", &err) && err.find("line 1") != std::string::npos);
    CHECK(!bad.Parse("regex: [, data\n", &err) && err.find("bad regex") != std::string::npos);
    CHECK(!bad.Parse("pex, a;;b\n", &err));

    // The file that ships: any case fits the last rule, while seasons' lines win over it.
    const std::wstring exe = skqe::platform::ExePath();
    std::wstring shipped = exe;
    shipped = shipped.substr(0, shipped.find_last_of(L"\\/") + 1) + L"search_filters.txt";
    SearchFilters ship;
    CHECK(ship.LoadFile(shipped, &err));
    CHECK(ship.Allows("Foo_DISTR.ini") && ship.Allows("foo_distr.ini"));
    CHECK(!ship.Allows("sub\\Foo_DISTR.ini") && !ship.Allows("sub\\foo_distr.ini"));
    CHECK(ship.Allows("seasons\\foo_sum.ini") && !ship.Allows("foo_sum.ini"));
    CHECK(ship.Narrow("*_distr.ini", &folders, &root) && folders.empty() && root);

    // On real files: the rules, then the bypasses, then winners.
    const std::wstring root2 = FixtureDir() + L"filters\\";
    RemoveFixture(root2);
    const std::wstring data = root2 + L"Data\\";
    WriteFile(data + L"scripts\\good.pex", "x");
    WriteFile(data + L"textures\\stray.pex", "x");
    WriteFile(data + L"textures\\__folder_managed_by_vortex", "");
    WriteFile(data + L"meshes\\a.nif", "x");
    WriteFile(data + L"meshes\\both.nif", "x");
    WriteFile(data + L"A.bsa", Bsa("meshes", {{"both.nif", "aaa"}, {"packed.nif", "aaa"}, {"only.nif", "aaa"}}));
    WriteFile(data + L"B.bsa", Bsa("meshes", {{"packed.nif", "bbb"}}));
    WriteFile(data + L"Unloaded.bsa", Bsa("meshes", {{"unloaded.nif", "ccc"}, {"only.nif", "ccc"}}));
    WriteFile(data + L"Stray.bsa", Bsa("textures", {{"packed.pex", "ddd"}}));

    AssetSearchOptions opt;
    opt.threads = 3;
    opt.roots.push_back({data, "Data"});
    opt.filters = &f;
    auto run = [&](const char* pattern, AssetSearchResult* r) {
        *r = AssetSearchResult();
        opt.pattern = pattern;
        return SearchAssets(opt, r, &err);
    };
    AssetSearchResult r;
    CHECK(run("*.pex", &r) && r.files.size() == 1 && r.files[0].path == "scripts\\good.pex");
    opt.regex = true;
    CHECK(run("\\.pex$", &r) && r.files.size() == 1 && r.narrowedTo == std::vector<std::string>{"scripts"});  // narrows too
    CHECK(run("(a|good)\\.pex$", &r) && r.narrowedTo.empty() && r.files.size() == 1);                          // can't tell: walks all
    opt.regex = false;
    CHECK(run("*.pex", &r) && r.files.size() == 1);
    CHECK(r.narrowedTo == std::vector<std::string>{"scripts"});
    CHECK(r.looseScanned < 9);                               // textures and meshes weren't walked
    CHECK(run("vortex", &r) && r.files.empty());             // excluded
    opt.filters = nullptr;
    CHECK(run("*.pex", &r) && r.files.size() == 3);          // --anywhere: both loose and the packed one
    CHECK(run("vortex", &r) && r.files.size() == 1);
    opt.bsaOnly = true;
    CHECK(run("*.pex", &r) && r.files.size() == 1 && r.files[0].path == "textures\\packed.pex");
    CHECK(r.looseScanned < 7);                               // only Data's top folder was listed
    opt.bsaOnly = false;
    opt.filters = &f;

    std::unordered_map<std::string, int> ranks{{"a.bsa", 1}, {"b.bsa", 2}};
    opt.winnerRanks = &ranks;
    CHECK(run("*.nif", &r));
    auto copyOf = [&](const char* path) {
        for (const auto& file : r.files)
            if (LowerPathForTest(file.path) == path) return file.copies;
        return std::vector<AssetSearchCopy>();
    };
    CHECK(r.archivesRead == 2);                              // the unloaded archive wasn't read
    CHECK(copyOf("meshes\\both.nif").size() == 1 && copyOf("meshes\\both.nif")[0].archive.empty());  // loose first
    CHECK(copyOf("meshes\\packed.nif").size() == 1 && copyOf("meshes\\packed.nif")[0].archive == "B.bsa");  // later archive
    CHECK(copyOf("meshes\\only.nif").size() == 1 && copyOf("meshes\\only.nif")[0].archive == "A.bsa");
    CHECK(copyOf("meshes\\unloaded.nif").empty());           // the game doesn't load it
    opt.winnerRanks = nullptr;
}

// Equal pattern texts share one compiled pattern; an override of one key leaves the others that shared it.
void TestSharedPatterns(const PatternCatalog& cat) {
    const Pattern* a = cat.Find("ALCH", "CTDA");
    const Pattern* b = cat.Find("COBJ", "CTDA");
    CHECK(a && b && a == b);
    CHECK(cat.Find("ACHR", "NAME") == cat.Find("ACHR", "INAM"));  // both the bare primitive formid
    PatternCatalog own;
    std::string err;
    const std::string three = R"({"AAAA.EDID":"zstring","BBBB.EDID":"zstring","CCCC.DATA":"[{\"t\":\"uint32\",\"id\":\"x\"}]"})";
    const std::string uint32x = R"([{"t":"uint32","id":"x"}])";
    CHECK(own.Load(three, &err));
    CHECK(own.size() == 3 && own.Find("AAAA", "EDID") == own.Find("BBBB", "EDID"));
    CHECK(own.Override("AAAA.EDID", "formid", &err));
    CHECK(own.Find("AAAA", "EDID") != own.Find("BBBB", "EDID"));
    CHECK(own.Find("BBBB", "EDID") != nullptr);
    CHECK(own.Override("DDDD.DATA", uint32x, &err));
    CHECK(own.Find("DDDD", "DATA") == own.Find("CCCC", "DATA"));
    // A catalog loaded again starts with no shared patterns from before.
    const std::string one = R"({"AAAA.EDID":"zstring"})";
    CHECK(own.Load(one, &err) && own.size() == 1);
}

void TestSchema(const PatternCatalog& cat) {
    // Raw byte runs become BLOB columns, and nothing else does.
    Schema schema;
    schema.Build(cat, [](const std::string&) { return true; });
    int bytes = 0, mismatched = 0;
    for (const auto& t : schema.tables())
        for (const auto& c : t.columns) {
            if (c.kind == "bytes") ++bytes;
            if ((c.kind == "bytes") != (c.sqlType == "BLOB")) ++mismatched;
        }
    CHECK(bytes > 0);
    CHECK(mismatched == 0);
}

#include "test_snapshots.inc"
#include "test_asset_loaded.inc"
#include "test_asset_extra.inc"
#include "test_corpus_v2_pg.inc"  // (after the asset fixtures and the other corpus tests)

int TestsMain(int argc, wchar_t** argv) {
    if (argc > 2 && std::wstring(argv[1]) == L"--seeds") return WriteSeeds(argv[2]);
    if (argc > 2 && std::wstring(argv[1]) == L"--make-tiny") {
        std::wstring patterns = argc > 3 ? argv[3] : L"";
        if (patterns.empty()) {
            const std::wstring exe = skqe::platform::ExePath();
            patterns = exe;
            patterns = patterns.substr(0, patterns.find_last_of(L"\\/") + 1) + L"patterns.json";
        }
        return MakeTiny(argv[2], patterns);
    }
    std::wstring patterns;
    if (argc > 1) {
        patterns = argv[1];
    } else {
        const std::wstring exe = skqe::platform::ExePath();
        patterns = exe;
        patterns = patterns.substr(0, patterns.find_last_of(L"\\/") + 1) + L"patterns.json";
    }
    std::ifstream f(skqe::platform::ResolveCase(patterns), std::ios::binary);
    std::stringstream ss;
    ss << f.rdbuf();
    PatternCatalog cat;
    std::string err;
    if (!cat.Load(ss.str(), &err)) {
        fprintf(stderr, "cannot load patterns: %s\n", err.c_str());
        return 2;
    }
    // SKQE_TEST_ONLY=snapshots: just the snapshot tests (the rest takes minutes).
    if (const char* only = getenv("SKQE_TEST_ONLY"); only && std::string(only) == "snapshots") {
        TestSnapshots();
        printf("%d passed, %d failed\n", g_passed, g_failed);
        return g_failed ? 1 : 0;
    }
    if (const char* only = getenv("SKQE_TEST_ONLY"); only && std::string(only) == "vortexskip") {
        vortexskip::Run();
        printf("%d passed, %d failed\n", g_passed, g_failed);
        return g_failed ? 1 : 0;
    }
    if (const char* only = getenv("SKQE_TEST_ONLY"); only && std::string(only) == "dumpstrings") {
        dumpstringstest::Run(patterns);
        printf("%d passed, %d failed\n", g_passed, g_failed);
        return g_failed ? 1 : 0;
    }
    if (const char* only = getenv("SKQE_TEST_ONLY"); only && std::string(only) == "assetrefs") {  // the asset_refs / assets database tests
        assetrefs::Run();
    assetrefs::RunAssets();
    assetrefs::RunHkx();
    assetrefs::RunPex();
        printf("%d passed, %d failed\n", g_passed, g_failed);
        return g_failed ? 1 : 0;
    }
    if (const char* only = getenv("SKQE_TEST_ONLY"); only && std::string(only) == "assetloaded") {  // check-assets, database mode
        assetloaded::Run();
        printf("%d passed, %d failed\n", g_passed, g_failed);
        return g_failed ? 1 : 0;
    }
    if (const char* only = getenv("SKQE_TEST_ONLY"); only && std::string(only) == "assetextra") {  // the review fixes of check-assets
        assetextra::Run();
        printf("%d passed, %d failed\n", g_passed, g_failed);
        return g_failed ? 1 : 0;
    }
    if (const char* only = getenv("SKQE_TEST_ONLY"); only && std::string(only) == "corpus") {
        corpustest::Run(patterns);
        printf("%d passed, %d failed\n", g_passed, g_failed);
        return g_failed ? 1 : 0;
    }
    if (const char* only = getenv("SKQE_TEST_ONLY"); only && std::string(only) == "corpuspg") {  // corpus add (PostgreSQL)
        corpuspgtest::Run(patterns);
        printf("%d passed, %d failed, %d skipped\n", g_passed, g_failed, g_skipped);
        return g_failed ? 1 : 0;
    }
    if (const char* only = getenv("SKQE_TEST_ONLY"); only && std::string(only) == "corpusassets") {  // corpus add-files (PostgreSQL)
        corpusassetstest::Run();
        printf("%d passed, %d failed, %d skipped\n", g_passed, g_failed, g_skipped);
        return g_failed ? 1 : 0;
    }
    if (const char* only = getenv("SKQE_TEST_ONLY"); only && std::string(only) == "corpusv2") {  // schema core 8 (PostgreSQL)
        corpusv2test::Run(patterns);
        printf("%d passed, %d failed, %d skipped\n", g_passed, g_failed, g_skipped);
        return g_failed ? 1 : 0;
    }
    if (const char* only = getenv("SKQE_TEST_ONLY"); only && std::string(only) == "invalidrefs") {
        invalidrefs::Run(patterns);
        g_passed += synctest::passed;
        g_failed += synctest::failed;
        printf("%d passed, %d failed\n", g_passed, g_failed);
        return g_failed ? 1 : 0;
    }
    // SKQE_TEST_ONLY=mo2: just the MO2 database tests.
    if (const char* only = getenv("SKQE_TEST_ONLY"); only && std::string(only) == "mo2") {
        TestBuildDbMo2(patterns);
        TestSyncMo2(patterns);
        printf("%d passed, %d failed\n", g_passed, g_failed);
        return g_failed ? 1 : 0;
    }
    if (const char* only = getenv("SKQE_TEST_ONLY"); only && std::string(only) == "header") {  // the TES4 header reader test
        TestHeaderXxxx(patterns);
        printf("%d passed, %d failed\n", g_passed, g_failed);
        return g_failed ? 1 : 0;
    }
    if (const char* only = getenv("SKQE_TEST_ONLY"); only && std::string(only) == "dbwatch") {  // the database watcher tests
        watchtest::Run(patterns);
        g_passed += synctest::passed;
        g_failed += synctest::failed;
        printf("%d passed, %d failed\n", g_passed, g_failed);
        return g_failed ? 1 : 0;
    }
    if (const char* only = getenv("SKQE_TEST_ONLY"); only && std::string(only) == "dbqfields") {  // the dbq question tests
        dbqfields::Run();
        printf("%d passed, %d failed\n", g_passed, g_failed);
        return g_failed ? 1 : 0;
    }
    if (const char* only = getenv("SKQE_TEST_ONLY"); only && std::string(only) == "early") {  // the early database tests
        TestEarlyDb(patterns);
        printf("%d passed, %d failed\n", g_passed, g_failed);
        return g_failed ? 1 : 0;
    }
    const bool trace = getenv("SKQE_TEST_TRACE") != nullptr;  // which test was running when a run dies
    if (trace) setvbuf(stdout, nullptr, _IONBF, 0);
    if (trace) fprintf(stderr, "test: %s\n", "TestTextDecoding");
    TestTextDecoding();
    if (trace) fprintf(stderr, "test: %s\n", "TestHeaderFacts");
    TestHeaderFacts(cat);
    if (trace) fprintf(stderr, "test: %s\n", "TestWeaponSoundNames");
    TestWeaponSoundNames(cat);
    if (trace) fprintf(stderr, "test: %s\n", "TestExportRequest");
    TestExportRequest();
    if (trace) fprintf(stderr, "test: %s\n", "TestValidPlugin");
    TestValidPlugin(cat);
    if (trace) fprintf(stderr, "test: %s\n", "TestDamagedStructure");
    TestDamagedStructure(cat);
    if (trace) fprintf(stderr, "test: %s\n", "TestDamagedFields");
    TestDamagedFields(cat);
    if (trace) fprintf(stderr, "test: %s\n", "TestInflate");
    TestInflate();
    if (trace) fprintf(stderr, "test: %s\n", "TestStrings");
    TestStrings();
    if (trace) fprintf(stderr, "test: %s\n", "TestBuildDbInactiveMasters");
    TestBuildDbInactiveMasters();
    if (trace) fprintf(stderr, "test: %s\n", "dbqfields::Run");
    dbqfields::Run();
    if (trace) fprintf(stderr, "test: %s\n", "dbqtex::Run");
    dbqtex::Run();
    if (trace) fprintf(stderr, "test: %s\n", "assetrefs::Run");
    assetrefs::Run();
    assetrefs::RunAssets();
    assetrefs::RunHkx();
    assetrefs::RunPex();
    if (trace) fprintf(stderr, "test: %s\n", "assetloaded::Run");
    assetloaded::Run();
    if (trace) fprintf(stderr, "test: %s\n", "assetextra::Run");
    assetextra::Run();
    if (trace) fprintf(stderr, "test: %s\n", "vortexskip::Run");
    vortexskip::Run();
    if (trace) fprintf(stderr, "test: %s\n", "invalidrefs::Run");
    invalidrefs::Run(patterns);
    if (trace) fprintf(stderr, "test: %s\n", "corpustest::Run");
    corpustest::Run(patterns);
    if (trace) fprintf(stderr, "test: %s\n", "dumpstringstest::Run");
    dumpstringstest::Run(patterns);
    if (trace) fprintf(stderr, "test: %s\n", "corpuspgtest::Run");
    corpuspgtest::Run(patterns);
    if (trace) fprintf(stderr, "test: %s\n", "corpusassetstest::Run");
    corpusassetstest::Run();
    if (trace) fprintf(stderr, "test: %s\n", "corpusv2test::Run");
    corpusv2test::Run(patterns);
    // db sync: every step equal to a fresh build, with the default extras, and with every module and extra.
    if (trace) fprintf(stderr, "test: %s\n", "synctest::RunSequence");
    synctest::RunSequence(patterns, {}, "default");
    if (trace) fprintf(stderr, "test: %s\n", "synctest::RunSequence");
    synctest::RunSequence(patterns, {"rebuild", "itm", "idx_ref_base", "idx_persistent_type"}, "all");
    synctest::RunAddModule(patterns);
    watchtest::Run(patterns);  // the database watcher (same counters)
    g_passed += synctest::passed;
    g_failed += synctest::failed;
    if (trace) fprintf(stderr, "test: %s\n", "TestSchema");
    TestSchema(cat);
    TestSharedPatterns(cat);
    if (trace) fprintf(stderr, "test: %s\n", "TestAssetPaths");
    TestAssetPaths();
    if (trace) fprintf(stderr, "test: %s\n", "TestPlanArchives");
    TestPlanArchives();
    if (trace) fprintf(stderr, "test: %s\n", "TestPex");
    TestPex();
    if (trace) fprintf(stderr, "test: %s\n", "TestTri");
    TestTri();
    if (trace) fprintf(stderr, "test: %s\n", "TestBuildAssetsStaging");
    TestBuildAssetsStaging();
    TestCaseInsensitiveLookups(cat);
    TestVolumeCase();
    TestNumberParsing();
    TestRecycleFile();
    if (trace) fprintf(stderr, "test: %s\n", "TestBuildAssetsMo2");
    TestBuildAssetsMo2();
    if (trace) fprintf(stderr, "test: %s\n", "TestAssetSyncVortex");
    TestAssetSyncVortex();
    if (trace) fprintf(stderr, "test: %s\n", "TestAssetSyncMo2");
    TestAssetSyncMo2();
    if (trace) fprintf(stderr, "test: %s\n", "TestEarlyDb");
    TestHeaderXxxx(patterns);
    TestEarlyDb(patterns);
    if (trace) fprintf(stderr, "test: %s\n", "TestBuildDbMo2");
    TestBuildDbMo2(patterns);
    if (trace) fprintf(stderr, "test: %s\n", "TestSyncMo2");
    TestSyncMo2(patterns);
    if (trace) fprintf(stderr, "test: %s\n", "TestFindStaging");
    TestFindStaging();
    if (trace) fprintf(stderr, "test: %s\n", "TestSearch");
    TestSearch();
    if (trace) fprintf(stderr, "test: %s\n", "TestSearchFilters");
    TestSearchFilters();
    TestGatherField();
    if (trace) fprintf(stderr, "test: %s\n", "TestSnapshots");
    TestSnapshots();
    if (!g_fixtureDir.empty()) RemoveFixture(g_fixtureDir);
    if (g_skipped) printf("%d passed, %d failed, %d skipped\n", g_passed, g_failed, g_skipped);
    else printf("%d passed, %d failed\n", g_passed, g_failed);
    return g_failed ? 1 : 0;
}

#ifdef _WIN32
int wmain(int argc, wchar_t** argv) { return TestsMain(argc, argv); }
#else
int main(int argc, char** argv) {
    std::vector<std::wstring> args = skqe::platform::Arguments(argc, argv);
    std::vector<wchar_t*> wargv;
    for (auto& a : args) wargv.push_back(a.data());
    wargv.push_back(nullptr);
    return TestsMain(argc, wargv.data());
}
#endif
