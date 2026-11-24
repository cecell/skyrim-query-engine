// skqe db sync against fresh builds: a small load order of hand-built plugins
// in a Data folder of its own under %TEMP%, changed step by step (touch, edit,
// add, remove, reorder, light flag, missing master, strings file, a broken
// plugin, a catalog change, a mode-switch-sized change). After each step the
// synced database must hold what a fresh build of the same inputs holds
// (CompareDbs: every table, plugin numbers and ids compared by what they
// name). Included by tests/test_skqe.cpp (and test_edit.cpp for the rebuild
// check); everything is in namespace synctest.
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <string>
#include <vector>

#include "db_build.h"
#include "sqlite3.h"
#include "strings.h"

namespace synctest {

namespace fs = std::filesystem;

inline int passed = 0, failed = 0;

#define SYNC_CHECK(cond, what)                                                       \
    do {                                                                            \
        if (cond) {                                                                 \
            ++synctest::passed;                                                     \
        } else {                                                                    \
            ++synctest::failed;                                                     \
            fprintf(stderr, "FAIL %s:%d: %s (%s)\n", __FILE__, __LINE__, #cond, (what)); \
        }                                                                           \
    } while (0)

struct B {
    std::vector<uint8_t> b;
    B& raw(const void* p, size_t n) {
        b.insert(b.end(), static_cast<const uint8_t*>(p), static_cast<const uint8_t*>(p) + n);
        return *this;
    }
    B& sig(const char* s) { return raw(s, 4); }
    B& u16(uint16_t v) { return raw(&v, 2); }
    B& u32(uint32_t v) { return raw(&v, 4); }
    B& f32(float v) { return raw(&v, 4); }
    B& add(const B& o) { return raw(o.b.data(), o.b.size()); }
    B& z(const std::string& s) { return raw(s.c_str(), s.size() + 1); }
};

inline B Sub(const char* sig, const B& data) {
    B s;
    s.sig(sig).u16(static_cast<uint16_t>(data.b.size())).add(data);
    return s;
}

inline B Rec(const char* type, uint32_t id, const B& body) {
    B r;
    r.sig(type).u32(static_cast<uint32_t>(body.b.size())).u32(0).u32(id).u32(0).u16(44).u16(0).add(body);
    return r;
}

struct Weap {
    uint32_t id;
    std::string edid, full;  // full: text, or "#n" = lstring id n (localized plugin)
    std::string model;
    std::vector<uint32_t> keywords;
    uint16_t damage = 7;
};

struct Spec {
    uint32_t flags = 0;  // 1 ESM, 0x80 localized, 0x200 light
    std::vector<std::string> masters;
    std::vector<std::pair<uint32_t, std::string>> keywords;  // KYWD id, edid
    std::vector<Weap> weapons;
    std::vector<std::pair<uint32_t, std::string>> npcs, globals;
    // CONT id, item, COED owner, COED +4
    struct Cont {
        uint32_t id, item, owner, second;
    };
    std::vector<Cont> conts;
};

inline B Group(const char* label, const B& content) {
    B g;
    g.sig("GRUP").u32(static_cast<uint32_t>(24 + content.b.size())).raw(label, 4).u32(0).u32(0).u32(0).add(content);
    return g;
}

inline std::vector<uint8_t> Plugin(const Spec& s) {
    B hedr;
    hedr.f32(1.71f).u32(1).u32(0x900);
    B body = Sub("HEDR", hedr);
    body.add(Sub("CNAM", B().z("sync test")));
    for (const auto& m : s.masters) body.add(Sub("MAST", B().z(m))).add(Sub("DATA", B().u32(0).u32(0)));
    B out;
    out.sig("TES4").u32(static_cast<uint32_t>(body.b.size())).u32(s.flags).u32(0).u32(0).u16(44).u16(0).add(body);
    auto simple = [&](const char* type, const std::vector<std::pair<uint32_t, std::string>>& recs) {
        if (recs.empty()) return;
        B g;
        for (const auto& k : recs) g.add(Rec(type, k.first, Sub("EDID", B().z(k.second))));
        out.add(Group(type, g));
    };
    simple("KYWD", s.keywords);
    simple("GLOB", s.globals);
    simple("NPC_", s.npcs);
    if (!s.weapons.empty()) {
        B g;
        for (const auto& w : s.weapons) {
            B r = Sub("EDID", B().z(w.edid));
            if (!w.full.empty()) {
                if (w.full[0] == '#') r.add(Sub("FULL", B().u32(static_cast<uint32_t>(std::stoul(w.full.substr(1))))));
                else r.add(Sub("FULL", B().z(w.full)));
            }
            if (!w.model.empty()) r.add(Sub("MODL", B().z(w.model)));
            if (!w.keywords.empty()) {
                r.add(Sub("KSIZ", B().u32(static_cast<uint32_t>(w.keywords.size()))));
                B k;
                for (uint32_t id : w.keywords) k.u32(id);
                r.add(Sub("KWDA", k));
            }
            r.add(Sub("DATA", B().u32(25).f32(9.0f).u16(w.damage)));
            g.add(Rec("WEAP", w.id, r));
        }
        out.add(Group("WEAP", g));
    }
    if (!s.conts.empty()) {
        B g;
        for (const auto& c : s.conts) {
            B r = Sub("EDID", B().z("Chest" + std::to_string(c.id)));
            r.add(Sub("COCT", B().u32(1)));
            r.add(Sub("CNTO", B().u32(c.item).u32(1)));
            r.add(Sub("COED", B().u32(c.owner).u32(c.second).f32(1.0f)));
            g.add(Rec("CONT", c.id, r));
        }
        out.add(Group("CONT", g));
    }
    return out.b;
}

// A new file at `p`. The old one is moved aside first: in this process a
// plugin can still be mapped (itm keeps masters loaded), and a mapped file
// can be renamed but not rewritten.
inline void WriteBytes(const fs::path& p, const std::vector<uint8_t>& bytes) {
    static int aside = 0;
    fs::create_directories(p.parent_path());
    std::error_code ec;
    if (fs::exists(p)) fs::rename(p, fs::path(p.wstring() + L".old" + std::to_wstring(++aside)), ec);
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    f.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    f.close();
    SYNC_CHECK(f.good() && fs::file_size(p, ec) == bytes.size(), "fixture file written");
}

// A plugin's file time moved by `seconds` (a tool touching it).
inline void Touch(const fs::path& p, int seconds) {
    HANDLE h = CreateFileW(p.wstring().c_str(), FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    FILETIME ft;
    GetFileTime(h, nullptr, nullptr, &ft);
    ULARGE_INTEGER u;
    u.LowPart = ft.dwLowDateTime;
    u.HighPart = ft.dwHighDateTime;
    u.QuadPart += static_cast<uint64_t>(seconds) * 10000000ULL;
    ft.dwLowDateTime = u.LowPart;
    ft.dwHighDateTime = u.HighPart;
    SetFileTime(h, nullptr, nullptr, &ft);
    CloseHandle(h);
}

struct Fixture {
    fs::path dir, data, lo;
    std::wstring patterns;
    std::vector<std::string> modules;  // build-db --with
    std::map<std::string, Spec> specs;  // what is on disk
    std::vector<std::string> active;

    void Put(const std::string& name, const Spec& s) {
        specs[name] = s;
        WriteBytes(data / name, Plugin(s));
    }
    void WriteLoadOrder() {
        std::ofstream f(lo, std::ios::binary | std::ios::trunc);
        for (const auto& n : active) f << "*" << n << "\r\n";
    }
    int Build(const fs::path& out, std::wstring patternsPath = L"") {
        skqe::BuildOptions o;
        o.out = out.wstring();
        o.data = data.wstring();
        o.loadOrderFile = lo.wstring();
        o.patterns = patternsPath.empty() ? patterns : patternsPath;
        o.modules = modules;
        o.threads = 3;
        o.quiet = true;
        std::string err;
        int rc = skqe::BuildDb(o, &err);
        if (rc) fprintf(stderr, "sync test: build-db: %s\n", err.c_str());
        return rc;
    }
};


// One text value of a query (first column of the first row; "" for none).
inline std::string One(sqlite3* db, const std::string& sql) {
    std::string v;
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db, sql.c_str(), -1, &st, nullptr) == SQLITE_OK && sqlite3_step(st) == SQLITE_ROW &&
        sqlite3_column_text(st, 0))
        v = reinterpret_cast<const char*>(sqlite3_column_text(st, 0));
    sqlite3_finalize(st);
    return v;
}

// forms.id is 2^40 + plugin_no * 2^24 + the record's index in its file: every form's (plugin name, stored FormID, record
// index) as text, sorted.
inline std::string IdsByFile(const fs::path& db) {
    sqlite3* d = nullptr;
    std::string r;
    if (sqlite3_open_v2(db.string().c_str(), &d, SQLITE_OPEN_READONLY, nullptr) == SQLITE_OK)
        r = One(d, "SELECT group_concat(x, ';') FROM (SELECT p.name || ',' || f.stored_formid || ',' || "
                   "(f.id - (1099511627776 + f.plugin_no * 16777216)) AS x FROM forms f JOIN plugins p USING(plugin_no) "
                   "WHERE f.id >= 1099511627776 ORDER BY 1)");
    sqlite3_close(d);
    return r;
}

// Every table with a form_id column: its rows name forms that exist.
inline int OrphanChildTables(const fs::path& db, std::string* names) {
    sqlite3* d = nullptr;
    int bad = 0;
    if (sqlite3_open_v2(db.string().c_str(), &d, SQLITE_OPEN_READONLY, nullptr) != SQLITE_OK) return -1;
    std::vector<std::string> tables;
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(d, "SELECT m.name FROM sqlite_master m WHERE m.type = 'table' AND EXISTS "
                              "(SELECT 1 FROM pragma_table_info(m.name) WHERE name = 'form_id')", -1, &st, nullptr) == SQLITE_OK)
        while (sqlite3_step(st) == SQLITE_ROW) tables.push_back(reinterpret_cast<const char*>(sqlite3_column_text(st, 0)));
    sqlite3_finalize(st);
    for (const auto& t : tables)
        if (One(d, "SELECT count(*) FROM \"" + t + "\" c LEFT JOIN forms f ON f.id = c.form_id WHERE f.id IS NULL") != "0") {
            ++bad;
            if (names) *names += t + " ";
        }
    sqlite3_close(d);
    return bad;
}

// Syncs `synced`, builds `fresh` from the same inputs, and compares them.
inline void Step(Fixture& fx, const fs::path& synced, const char* name, const char* expect, double maxShare = 1.0,
                 std::wstring patternsPath = L"") {
    if (getenv("SKQE_TEST_TRACE")) fprintf(stderr, "sync step: %s\n", name);
    skqe::SyncOptions so;
    so.db = synced.wstring();
    so.loadOrderFile = fx.lo.wstring();
    so.patterns = patternsPath.empty() ? fx.patterns : patternsPath;
    so.threads = 3;
    so.quiet = getenv("SKQE_SYNC_TEST_VERBOSE") == nullptr;
    so.maxShare = maxShare;
    std::string err;
    skqe::SyncResult r;
    int rc = skqe::SyncDb(so, &err, &r);
    if (rc) fprintf(stderr, "sync test %s: %s\n", name, err.c_str());
    SYNC_CHECK(rc == 0, name);
    if (r.action != expect) fprintf(stderr, "sync test %s: action '%s' (%s), expected '%s'\n", name, r.action.c_str(), r.reason.c_str(), expect);
    SYNC_CHECK(r.action == expect, name);
    const fs::path fresh = fx.dir / "fresh.db";
    SYNC_CHECK(fx.Build(fresh, patternsPath) == 0, name);
    std::string report;
    const bool same = skqe::CompareDbs(synced.wstring(), fresh.wstring(), &report, 2);
    if (!same) fprintf(stderr, "sync test %s: synced and fresh differ:\n%s", name, report.c_str());
    SYNC_CHECK(same, name);
    // forms.id follows file order: the same (plugin, form_key, record index) rows in the synced and the fresh database.
    const std::string idsSynced = IdsByFile(synced), idsFresh = IdsByFile(fresh);
    SYNC_CHECK(!idsFresh.empty() && idsSynced == idsFresh, name);
    std::string orphans;
    SYNC_CHECK(OrphanChildTables(synced, &orphans) == 0, orphans.c_str());
}

inline std::wstring CopyCatalogChanged(const Fixture& fx) {
    // The catalog with one more space: the same decode, another fingerprint.
    const fs::path src = fs::path(fx.patterns).parent_path();
    const fs::path dst = fx.dir / "catalog2";
    fs::create_directories(dst);
    fs::copy_file(src / "patterns.json", dst / "patterns.json", fs::copy_options::overwrite_existing);
    fs::copy_file(src / "ut_reference.sql", dst / "ut_reference.sql", fs::copy_options::overwrite_existing);
    std::ofstream(dst / "patterns.json", std::ios::binary | std::ios::app) << " ";
    return (dst / "patterns.json").wstring();
}

inline std::vector<uint8_t> StringsFile(const std::map<uint32_t, std::string>& m) { return skqe::WriteStringFile(0, m); }

// The fixture's starting load order: masters, a light-able master with a dependent, a localized plugin, a plugin
// whose master is not active, a container whose COED +4 is a Global.
inline void Seed(Fixture& fx) {
    Spec sky;
    sky.flags = 1;
    sky.keywords = {{0x801, "KwA"}, {0x802, "KwB"}};
    sky.globals = {{0x840, "GlobX"}};
    sky.npcs = {{0x830, "Owner"}};
    sky.weapons = {{0x810, "IronSword", "Iron Sword", "Weapons\\Iron\\Sword.nif", {0x801}, 7},
                   {0x811, "SteelSword", "Steel Sword", "Weapons\\Steel\\Sword.nif", {0x9FF}, 8}};  // 0x9FF: undefined
    sky.conts = {{0x820, 0x810, 0x830, 0x840}};
    fx.Put("Skyrim.esm", sky);
    Spec m0;
    m0.flags = 1;
    m0.masters = {"Skyrim.esm"};
    m0.keywords = {{0x01000801, "M0Kw"}};
    fx.Put("M0.esm", m0);
    Spec b;
    b.flags = 1;
    b.masters = {"Skyrim.esm"};
    b.keywords = {{0x01000801, "BKw"}};
    b.weapons = {{0x01000802, "BSword", "B Sword", "Weapons\\B.nif", {0x00000801}, 5}};
    fx.Put("B.esm", b);
    Spec a;
    a.masters = {"Skyrim.esm"};
    a.weapons = {{0x00000810, "IronSword", "Iron Sword", "Weapons\\Iron\\Sword.nif", {0x801}, 9},
                 {0x01000800, "AshSword", "Ash Sword", "Weapons\\Ash.nif", {0x00000802}, 6}};
    fx.Put("A.esp", a);
    Spec c;
    c.masters = {"Skyrim.esm", "B.esm"};
    c.weapons = {{0x02000800, "CSword", "C Sword", "", {0x01000801}, 4},
                 {0x01000802, "BSword", "B Sword Plus", "Weapons\\B2.nif", {0x00000801, 0x01000801}, 6},
                 // The same form again (the later record wins): its keywords differ from the first copy's.
                 {0x01000802, "BSword", "B Sword Plus again", "Weapons\\B2.nif", {0x01000801, 0x00000801, 0x00000802}, 8}};
    fx.Put("C.esp", c);
    Spec l;
    l.flags = 0x80;
    l.masters = {"Skyrim.esm"};
    l.weapons = {{0x01000800, "LunarSword", "#1", "", {}, 3}};
    fx.Put("L.esp", l);
    WriteBytes(fx.data / "Strings" / "L_english.STRINGS", StringsFile({{1, "Lunar Blade"}}));
    Spec g;
    g.masters = {"Skyrim.esm"};
    g.keywords = {{0x01000801, "GKw"}};
    fx.Put("G.esp", g);
    Spec f;
    f.masters = {"Skyrim.esm", "G.esp"};
    f.weapons = {{0x02000800, "FSword", "F Sword", "", {0x01000801}, 2}};
    fx.Put("F.esp", f);
    fx.active = {"Skyrim.esm", "M0.esm", "B.esm", "A.esp", "C.esp", "L.esp", "F.esp"};
    fx.WriteLoadOrder();
}

// The whole sequence with the given build-db modules. `afterRenumber`, when given, runs right after the step that
// takes a master out ahead of another (the fresh build renumbers B.esm; sync keeps its number).
inline void RunSequence(const std::wstring& patterns, const std::vector<std::string>& modules, const char* tag,
                        const std::function<void(Fixture&, const fs::path&)>& afterRenumber = nullptr) {
    Fixture fx;
    wchar_t tmp[MAX_PATH];
    GetTempPathW(MAX_PATH, tmp);
    fx.dir = fs::path(tmp) / (L"skqe_tests_sync_" + std::to_wstring(GetCurrentProcessId()) + L"_" + std::wstring(tag, tag + strlen(tag)));
    std::error_code ec;
    fs::remove_all(fx.dir, ec);
    fx.data = fx.dir / "Data";
    fx.lo = fx.dir / "plugins.txt";
    fx.patterns = patterns;
    fx.modules = modules;
    fs::create_directories(fx.data);
    Seed(fx);
    const fs::path synced = fx.dir / "synced.db";
    SYNC_CHECK(fx.Build(synced) == 0, "seed build");

    Step(fx, synced, "no change", "up to date");

    Touch(fx.data / "A.esp", 10);
    Step(fx, synced, "touched", "synced");

    {
        Spec a = fx.specs["A.esp"];
        a.weapons[0].damage = 11;
        a.weapons.push_back({0x01000801, "AxeOfA", "Axe of A", "Weapons\\AxeA.nif", {0x00000801}, 12});
        fx.Put("A.esp", a);
    }
    Step(fx, synced, "edited", "synced");

    {
        Spec d;
        d.masters = {"Skyrim.esm"};
        d.weapons = {{0x01000800, "DSword", "D Sword", "Weapons\\D.nif", {0x00000802}, 1},
                     {0x00000811, "SteelSword", "Steel Sword D", "Weapons\\Steel\\Sword.nif", {0x00000801}, 8}};
        fx.Put("D.esp", d);
        Spec e;
        e.masters = {"Skyrim.esm", "A.esp"};
        e.weapons = {{0x01000800, "AshSword", "Ash Sword E", "Weapons\\AshE.nif", {0x00000802}, 7}};
        fx.Put("E.esp", e);
        fx.active = {"Skyrim.esm", "M0.esm", "B.esm", "A.esp", "E.esp", "C.esp", "L.esp", "F.esp", "D.esp"};
        fx.WriteLoadOrder();
    }
    Step(fx, synced, "added", "synced");

    fx.active = {"Skyrim.esm", "M0.esm", "B.esm", "L.esp", "C.esp", "A.esp", "E.esp", "D.esp", "F.esp"};
    fx.WriteLoadOrder();
    Step(fx, synced, "reordered", "synced");

    // M0.esm out (B.esm's fresh number drops by one) and a new plugin in.
    {
        Spec n;
        n.masters = {"Skyrim.esm", "B.esm"};
        n.weapons = {{0x01000802, "BSword", "B Sword N", "Weapons\\BN.nif", {0x01000801}, 9}};
        fx.Put("N.esp", n);
        fx.active = {"Skyrim.esm", "B.esm", "L.esp", "C.esp", "A.esp", "E.esp", "D.esp", "F.esp", "N.esp"};
        fx.WriteLoadOrder();
    }
    Step(fx, synced, "master removed, plugin added", "synced");
    if (afterRenumber) afterRenumber(fx, synced);

    // A.esp out while E.esp still needs it: a placeholder row, references to it missing_master.
    fx.active = {"Skyrim.esm", "B.esm", "L.esp", "C.esp", "E.esp", "D.esp", "F.esp", "N.esp"};
    fx.WriteLoadOrder();
    Step(fx, synced, "removed (still a master)", "synced");

    {
        Spec b = fx.specs["B.esm"];
        b.flags |= 0x200;  // light: its dependents' keys change
        fx.Put("B.esm", b);
    }
    Step(fx, synced, "light flag", "synced");

    fx.active = {"Skyrim.esm", "B.esm", "L.esp", "C.esp", "E.esp", "D.esp", "G.esp", "F.esp", "N.esp"};
    fx.WriteLoadOrder();
    Step(fx, synced, "missing master appears", "synced");

    WriteBytes(fx.data / "Strings" / "L_english.STRINGS", StringsFile({{1, "Lunar Blade of the Night"}}));
    Step(fx, synced, "strings file", "synced");

    WriteBytes(fx.data / "X.esp", std::vector<uint8_t>{'n', 'o', 't', ' ', 'a', ' ', 'p', 'l', 'u', 'g', 'i', 'n'});
    fx.active.push_back("X.esp");
    fx.WriteLoadOrder();
    Step(fx, synced, "broken plugin", "synced");

    fs::remove(fx.data / "D.esp", ec);  // listed, not on disk
    Step(fx, synced, "listed but gone", "synced");

    // An owner of a COED changes type (NPC_ -> KYWD) in a new plugin: unchanged plugins' COED references depend on
    // it, so sync builds fresh.
    {
        Spec k;
        k.masters = {"Skyrim.esm"};
        k.keywords = {{0x00000830, "NotAnNpc"}};
        fx.Put("K.esp", k);
        fx.active.push_back("K.esp");
        fx.WriteLoadOrder();
    }
    Step(fx, synced, "COED owner type", "rebuilt");

    Step(fx, synced, "catalog changed", "rebuilt", 1.0, CopyCatalogChanged(fx));
    fx.Build(synced);  // back to the usual catalog

    fx.active = {"Skyrim.esm", "B.esm"};  // a mode switch: most of the load order gone
    fx.WriteLoadOrder();
    Step(fx, synced, "mode switch", "rebuilt", -1);

    fs::remove_all(fx.dir, ec);
}


// skqe db add: a module added to a built database fills child rows under existing forms ids (no orphan form_id), and
// forms.id is the file-order id a database built with the module has.
inline void RunAddModule(const std::wstring& patterns) {
    Fixture fx;
    wchar_t tmp[MAX_PATH];
    GetTempPathW(MAX_PATH, tmp);
    fx.dir = fs::path(tmp) / (L"skqe_tests_sync_" + std::to_wstring(GetCurrentProcessId()) + L"_add");
    std::error_code ec;
    fs::remove_all(fx.dir, ec);
    fx.data = fx.dir / "Data";
    fx.lo = fx.dir / "plugins.txt";
    fx.patterns = patterns;
    fs::create_directories(fx.data);
    Seed(fx);
    const fs::path added = fx.dir / "added.db";
    SYNC_CHECK(fx.Build(added) == 0, "add: base build");
    skqe::AddOptions ao;
    ao.db = added.wstring();
    ao.modules = {"navmesh", "landscape", "wrld_large_refs", "itm"};
    ao.patterns = patterns;
    ao.threads = 3;
    ao.quiet = true;
    std::string err;
    const int rc = skqe::AddModules(ao, &err);
    if (rc) fprintf(stderr, "sync test: db add: %s\n", err.c_str());
    SYNC_CHECK(rc == 0, "db add");
    std::string orphans;
    SYNC_CHECK(OrphanChildTables(added, &orphans) == 0, orphans.c_str());
    fx.modules = {"navmesh", "landscape", "wrld_large_refs"};
    const fs::path full = fx.dir / "full.db";
    SYNC_CHECK(fx.Build(full) == 0, "add: full build");
    const std::string ids = IdsByFile(added);
    SYNC_CHECK(!ids.empty() && ids == IdsByFile(full), "db add: forms.id equals a full build's");
    sqlite3* d = nullptr;
    if (sqlite3_open_v2(added.string().c_str(), &d, SQLITE_OPEN_READONLY, nullptr) == SQLITE_OK) {
        // The weapons' keyword child rows (from the base build) and the added tables' rows all name existing forms.
        SYNC_CHECK(One(d, "SELECT count(*) FROM t_weap_kwda") != "0", "db add: child rows exist");
        // The duplicated weapon in C.esp: both copies' child rows under their own form ids.
        SYNC_CHECK(One(d, "SELECT count(*) FROM forms f JOIN plugins p USING(plugin_no) WHERE p.name = 'C.esp' AND f.edid = 'BSword'") == "2",
                   "db add: duplicated form has two ids");
    }
    sqlite3_close(d);
}
}  // namespace synctest
