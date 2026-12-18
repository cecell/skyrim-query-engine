// Unit tests for the plugin writer, on hand-built plugins.
//
//   skqeedit_tests <data folder>   (holds patterns.json, field_order.csv, catalog_open.csv)
#include "platform/platform.h"
#include "test_compat.h"
#include "test_fs.h"
#include "platform/sqlite_open.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <condition_variable>
#include <mutex>
#include <random>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <tuple>
#include <vector>

#include <papyrus/pex.hpp>  // (before the test files that are included inside a namespace: the check-assets pex fixtures)

#include "data_files.h"
#include "edit/persistence.h"
#include "bash_tags_run.h"
#include "plugin_skip.h"
#include "bashed_patch.h"
#include "patch_decisions.h"
#include "profile.h"
#include "edit/counts.h"
#include "edit/check.h"
#include "edit/cycles.h"
#include "edit/env_names.h"
#include "edit/pw.h"
#include "edit/eslify.h"
#include "edit/journal.h"
#include "edit/eslify_files.h"
#include "edit/esmify.h"
#include "edit/eslmap.h"
#include "edit/document.h"
#include "edit/nav_doormarker.h"
#include "edit/nav_finalize.h"
#include "edit/nav_finalize_view.h"
#include "edit/nav_nvpp.h"
#include "edit/nav_ops.h"
#include "edit/nav_prims.h"
#include "edit/nav_integrity.h"
#include "edit/nav_overlap.h"
#include "edit/nav_report.h"
#include "edit/nav_scan.h"
#include "edit/ops.h"
#include "db_build.h"
#include "edit/roundtrip.h"
#include "edit/seq.h"
#include "edit/strings_json.h"
#include "edit/vmad.h"
#include "edit/rebuild.h"
#include "asset_readers.h"
#include "asset_check.h"
#include "itm.h"
#include "nif/nif_lib.h"
#include "nif/nif_source.h"
#include "plugin.h"
#include "sqlite3.h"
#include <asset/metadata.hpp>
#include <bsa/reader.hpp>
#ifdef SKQE_NIF_FFI
#include "nif_api.h"
#endif

using namespace skqe;
using namespace skqe::edit;

namespace {

int g_failed = 0, g_passed = 0;

// Every run keeps its fixtures in a folder of its own under %TEMP% (process ID and a random part), so runs from
// several build folders or of one build at the same time never share a file. The folder is also this process's
// TMP / TEMP, so skqe-w.exe started by a test keeps its temporary files there too. Removed at the end of the run.
std::filesystem::path g_testTemp;
std::wstring g_testDataDir;  // the data folder the tests were given (patterns.json, ...), ending in a backslash
std::wstring g_realLocalAppData;  // %LOCALAPPDATA% before the tests replaced it (for the opt-in real-data tests only)

std::filesystem::path TestTemp() { return g_testTemp; }

bool MakeTestTemp() {
    std::random_device rd;
    std::filesystem::path base = std::filesystem::temp_directory_path();
    for (int attempt = 0; attempt < 100; ++attempt) {
        wchar_t name[64];
        swprintf(name, 64, L"skqeedit_tests_%u_%08x", CurrentProcessId(), rd());
        std::filesystem::path p = base / name;
        std::error_code ec;
        if (std::filesystem::create_directory(p, ec) && !ec) {
            g_testTemp = p;
            std::wstring env = p.wstring();
            PutEnvW(L"TMP", env.c_str());
            PutEnvW(L"TEMP", env.c_str());
            PutEnvW(L"TMPDIR", env.c_str());
            return true;
        }
    }
    return false;
}

void RemoveTestTemp() {
    if (GetEnvW(L"SKQE_KEEP_TEMP")) return;  // (debugging: keep the fixtures)
    std::error_code ec;
    if (!g_testTemp.empty()) std::filesystem::remove_all(g_testTemp, ec);
}

#define CHECK(cond)                                                       \
    do {                                                                  \
        if (cond) {                                                       \
            ++g_passed;                                                   \
        } else {                                                          \
            ++g_failed;                                                   \
            printf("FAILED %s:%d: %s\n", __FILE__, __LINE__, #cond);      \
        }                                                                 \
    } while (0)

void U16(Bytes* b, uint16_t v) {
    b->push_back(static_cast<uint8_t>(v));
    b->push_back(static_cast<uint8_t>(v >> 8));
}
void U32(Bytes* b, uint32_t v) {
    for (int i = 0; i < 4; ++i) b->push_back(static_cast<uint8_t>(v >> (8 * i)));
}
void Text(Bytes* b, const char* s, size_t n) { b->insert(b->end(), s, s + n); }

Bytes Sub(const char* sig, const Bytes& data) {
    Bytes out;
    Text(&out, sig, 4);
    U16(&out, static_cast<uint16_t>(data.size()));
    out.insert(out.end(), data.begin(), data.end());
    return out;
}
Bytes Str(const char* s) {
    Bytes b(s, s + strlen(s));
    b.push_back(0);
    return b;
}
Bytes Join(std::initializer_list<Bytes> parts) {
    Bytes out;
    for (const Bytes& p : parts) out.insert(out.end(), p.begin(), p.end());
    return out;
}

Bytes Rec(const char* type, uint32_t flags, uint32_t id, const Bytes& body, uint16_t version = 44) {
    Bytes out;
    Text(&out, type, 4);
    U32(&out, static_cast<uint32_t>(body.size()));
    U32(&out, flags);
    U32(&out, id);
    U32(&out, 0xABCD1234);  // VC info, which must survive
    U16(&out, version);
    U16(&out, 0x77);
    out.insert(out.end(), body.begin(), body.end());
    return out;
}

Bytes Group(uint32_t label, uint32_t type, const Bytes& content) {
    Bytes out;
    Text(&out, "GRUP", 4);
    U32(&out, static_cast<uint32_t>(content.size() + 24));
    U32(&out, label);
    U32(&out, type);
    U32(&out, 0x11223344);  // stamp, which must survive
    U32(&out, 0x01010101);
    out.insert(out.end(), content.begin(), content.end());
    return out;
}

uint32_t Label(const char* s) { return static_cast<uint32_t>(s[0]) | s[1] << 8 | s[2] << 16 | static_cast<uint32_t>(s[3]) << 24; }

Bytes Hedr(float version, uint32_t count, uint32_t next) {
    Bytes b;
    uint32_t v;
    std::memcpy(&v, &version, 4);
    U32(&b, v);
    U32(&b, count);
    U32(&b, next);
    return b;
}

// One master, a WEAP of its own, an override of the master's KYWD, an interior
// cell with a reference. Non-localized, HEDR 1.71.
Bytes SamplePlugin() {
    Bytes data(34, 0);  // WEAP.DATA is short; keep bytes the pattern may not name
    data[0] = 25;  // value
    Bytes weap = Join({Sub("EDID", Str("TestSword")), Sub("FULL", Str("Test Sword")),
                       Sub("KSIZ", Bytes{1, 0, 0, 0}), Sub("KWDA", Bytes{0x18, 0xE7, 0x01, 0x00}), Sub("DATA", Bytes{25, 0, 0, 0, 0, 0, 0x40, 0x40, 7, 0})});
    Bytes kywd = Join({Sub("EDID", Str("Overridden")), Sub("CNAM", Bytes{1, 2, 3, 4})});
    Bytes cell = Join({Sub("EDID", Str("TestCell")), Sub("DATA", Bytes{1, 0})});
    Bytes refrBody(28, 0);
    Bytes refr = Join({Sub("NAME", Bytes{0x00, 0x08, 0x00, 0x01}), Sub("DATA", refrBody)});
    uint32_t cellId = 0x01000801;
    Bytes cellKids = Group(cellId, 6, Group(cellId, 9, Rec("REFR", 0, 0x01000802, refr)));
    Bytes interior = Group(Label("CELL"), 0, Group(1, 2, Group(0, 3, Join({Rec("CELL", 0, cellId, cell), cellKids}))));
    Bytes groups = Join({Group(Label("KYWD"), 0, Rec("KYWD", 0, 0x00000900, kywd)),
                         Group(Label("WEAP"), 0, Rec("WEAP", 0, 0x01000800, weap)), interior});
    Bytes tes4 = Join({Sub("HEDR", Hedr(1.71f, 10, 0x803)), Sub("CNAM", Str("me")), Sub("MAST", Str("Skyrim.esm")),
                       Sub("DATA", Bytes(8, 0)), Sub("INTV", Bytes{1, 0, 0, 0})});
    return Join({Rec("TES4", 0, 0, tes4), groups});
}

std::string g_dataFolder;
PatternCatalog g_catalog;
EditData g_data;

Value Op(const char* json) {
    Value v;
    std::string err;
    if (!ParseJson(json, &v, &err)) printf("bad test JSON: %s\n", err.c_str());
    return v;
}

struct Fixture {
    std::unique_ptr<Document> doc;
    std::unique_ptr<Editor> ed;
    explicit Fixture(const Bytes& bytes, const char* name = "Test.esp") {
        std::string err;
        doc = Document::FromMemory(bytes.data(), bytes.size(), name, &err);
        if (doc) ed = std::make_unique<Editor>(doc.get(), &g_data);
    }
    Bytes Out() {
        Bytes o;
        doc->Serialize(&o);
        return o;
    }
    std::vector<Field> FieldsOf(const Bytes& bytes, uint32_t id) {
        std::string err;
        auto p = Plugin::FromMemory(bytes.data(), bytes.size(), "Test.esp", g_catalog, &err);
        if (!p) return {};
        const Record* r = p->Find(id);
        return r ? p->Fields(*r) : std::vector<Field>{};
    }
};

std::string ListJson(const Value& v) {
    std::string s;
    WriteJson(v, &s);
    return s;
}

bool Same(const Bytes& a, const Bytes& b) { return a == b; }

// Bytes in `out` not in `in`, as the only difference: `in` with [at, at+oldSize)
// replaced by `now`, ignoring listed 4-byte size fields.
size_t CountDiffs(const Bytes& a, const Bytes& b) {
    size_t n = a.size() > b.size() ? a.size() - b.size() : b.size() - a.size();
    for (size_t i = 0; i < std::min(a.size(), b.size()); ++i) n += a[i] != b[i];
    return n;
}

void TestRoundTrip() {
    Bytes in = SamplePlugin();
    Fixture f(in);
    CHECK(f.doc != nullptr);
    Bytes out;
    CHECK(f.doc->Serialize(&out));
    CHECK(Same(in, out));
    WriteOptions l1;
    l1.rebuildGroups = true;
    CHECK(f.doc->Serialize(&out, l1));
    CHECK(Same(in, out));
    WriteOptions l2;
    l2.rebuildGroups = true;
    l2.rebuildRecords = true;
    CHECK(f.doc->Serialize(&out, l2));
    CHECK(Same(in, out));
    // Trailing bytes after the last group survive.
    Bytes withTail = in;
    withTail.push_back(0xEE);
    Fixture g(withTail);
    CHECK(g.doc != nullptr);
    CHECK(g.doc->trailingSize() == 1);
    CHECK(Same(withTail, g.Out()));
}

void TestDamaged() {
    Bytes in = SamplePlugin();
    std::string err;
    CHECK(!Document::FromMemory(in.data(), 10, "x", &err));
    // Every truncation: refused cleanly or read, never a crash, and what is
    // read writes back as it came.
    for (size_t n = 0; n < in.size(); n += 3) {
        auto d = Document::FromMemory(in.data(), n, "x", &err);
        if (d) {
            Bytes out;
            d->Serialize(&out);
            CHECK(out.size() == n);
        }
    }
    // A flipped size byte anywhere must not crash or read out of bounds.
    for (size_t i = 0; i < in.size(); i += 5) {
        Bytes bad = in;
        bad[i] ^= 0xFF;
        auto d = Document::FromMemory(bad.data(), bad.size(), "x", &err);
        if (d) {
            Bytes out;
            d->Serialize(&out);
            CHECK(Same(bad, out));
        }
    }
    Bytes deep;
    for (int i = 0; i < 64; ++i) {
        Text(&deep, "GRUP", 4);
        U32(&deep, static_cast<uint32_t>(24 * (64 - i)));
        U32(&deep, 0);
        U32(&deep, 0);
        U32(&deep, 0);
        U32(&deep, 0);
    }
    Bytes withDeep = Join({Rec("TES4", 0, 0, Sub("HEDR", Hedr(1.71f, 0, 0x800))), deep});
    CHECK(!Document::FromMemory(withDeep.data(), withDeep.size(), "x", &err));
    CHECK(err.find("nested") != std::string::npos);
}

void TestBodyParser() {
    // XXXX with a non-zero size field and an unneeded XXXX re-emit exactly.
    Bytes big(70000, 7);
    Bytes body;
    Text(&body, "XXXX", 4);
    U16(&body, 4);
    U32(&body, 70000);
    Text(&body, "DATA", 4);
    U16(&body, 0x1234);
    body.insert(body.end(), big.begin(), big.end());
    Text(&body, "XXXX", 4);
    U16(&body, 4);
    U32(&body, 2);
    Text(&body, "EDID", 4);
    U16(&body, 2);
    body.push_back('a');
    body.push_back(0);
    ParsedBody p = ParseBody(body.data(), body.size());
    CHECK(p.issue == BodyIssue::None);
    CHECK(p.subs.size() == 2);
    CHECK(p.subs[0].size == 70000);
    CHECK(p.subs[0].sizeField == 0x1234);
    Bytes out;
    EmitBody(p.subs, &out);
    CHECK(Same(body, out));
    // Damage is reported, not guessed at.
    Bytes tail = Sub("EDID", Str("x"));
    tail.push_back(1);
    CHECK(ParseBody(tail.data(), tail.size()).issue == BodyIssue::TrailingBytes);
    Bytes over = Sub("EDID", Str("abc"));
    over[4] = 200;
    CHECK(ParseBody(over.data(), over.size()).issue == BodyIssue::Overrun);
    Bytes x;
    Text(&x, "XXXX", 4);
    U16(&x, 3);
    x.insert(x.end(), 3, 0);
    CHECK(ParseBody(x.data(), x.size()).issue == BodyIssue::BadXxxx);
    // A new big subrecord gets XXXX with a zero size field.
    SubView s;
    s.sig = MakeSig("DATA");
    s.data = big.data();
    s.size = big.size();
    Bytes emitted;
    EmitBody({s}, &emitted);
    CHECK(emitted.size() == 10 + 6 + 70000);
    CHECK(emitted[14] == 0 && emitted[15] == 0);
    CHECK(std::memcmp(emitted.data(), "XXXX", 4) == 0);
}

void TestSetValue() {
    Bytes in = SamplePlugin();
    Fixture f(in);
    OpResult r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"EDID","value":"NewName"})"));
    CHECK(r.ok);
    Bytes out = f.Out();
    CHECK(out != in);
    auto fields = f.FieldsOf(out, 0x01000800);
    CHECK(!fields.empty() && fields[0].sig == "EDID" && fields[0].value.AsString() == "NewName");
    // Other records are byte-identical: the KYWD and the cell tree appear unchanged.
    auto find = [](const Bytes& h, const char* needle, size_t n) {
        return std::search(h.begin(), h.end(), needle, needle + n) != h.end();
    };
    CHECK(find(out, "Overridden", 10));
    CHECK(find(out, "TestCell", 8));
    CHECK(f.ed->Dirty());
    CHECK(f.ed->Undo());
    CHECK(Same(f.Out(), in));
    CHECK(!f.ed->Dirty());
    CHECK(f.ed->Redo());
    CHECK(Same(f.Out(), out));
}

void TestSetIsMinimal() {
    Bytes in = SamplePlugin();
    Fixture f(in);
    // A fixed-size value: exactly the bytes of that value change.
    CHECK(f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"DATA.value","value":26})")).ok ||
          f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"DATA","raw":"1A0000000000404007 00"})")).code.size());
    Bytes out = f.Out();
    CHECK(out.size() == in.size());
    CHECK(CountDiffs(in, out) == 1);
}

void TestSetSeveralValues() {
    Bytes in = SamplePlugin();
    // One op with an object gives the same file as one set per value.
    Fixture a(in), b(in);
    CHECK(a.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"DATA","value":{"value":26,"damage":9}})")).ok);
    CHECK(b.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"DATA.value","value":26})")).ok);
    CHECK(b.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"DATA.damage","value":9})")).ok);
    CHECK(Same(a.Out(), b.Out()));
    CHECK(CountDiffs(in, a.Out()) == 2);
    // ... and is one undo step.
    CHECK(a.ed->Undo());
    CHECK(Same(a.Out(), in));
    // One unknown name refuses the whole op, though an earlier name was fine: nothing changes.
    Fixture c(in);
    OpResult r = c.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"DATA","value":{"value":26,"nope":1}})"));
    CHECK(!r.ok && r.code == "not_found");
    CHECK(Same(c.Out(), in));
    CHECK(!c.ed->Dirty());
    // A list sets by position.
    Fixture l(in);
    CHECK(l.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"KWDA","value":["Skyrim.esm:012345"]})")).ok);
    // add-sub builds a structure from named values; what was not named stays zero and is named in a warning.
    Fixture d(in);
    CHECK(d.ed->Apply(Op(R"({"op":"remove-sub","form":"Test.esp:000800","sig":"DATA"})")).ok);
    r = d.ed->Apply(Op(R"({"op":"add-sub","form":"Test.esp:000800","sig":"DATA","value":{"value":26,"damage":9}})"));
    CHECK(r.ok);
    bool warned = false;
    for (const auto& w : r.warnings) warned = warned || (w.find("left at zero") != std::string::npos && w.find("weight") != std::string::npos);
    CHECK(warned);
    bool sawData = false;
    for (const auto& fd : d.FieldsOf(d.Out(), 0x01000800)) {
        if (fd.sig != "DATA") continue;
        sawData = true;
        const Value* v = fd.value.Find("value");
        const Value* dm = fd.value.Find("damage");
        CHECK(v && v->AsInt() == 26 && dm && dm->AsInt() == 9);
    }
    CHECK(sawData);
    // An empty object is refused.
    r = d.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"DATA","value":{}})"));
    CHECK(!r.ok && r.code == "bad_value");
}

void TestNoOpAndRefusals() {
    Bytes in = SamplePlugin();
    Fixture f(in);
    OpResult r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"EDID","value":"TestSword"})"));
    CHECK(r.ok);
    CHECK(r.changes.size() == 1 && r.changes[0].what == "unchanged");
    CHECK(!f.ed->Dirty());
    CHECK(Same(f.Out(), in));

    r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:00ABCD","field":"EDID","value":"x"})"));
    CHECK(!r.ok && r.code == "not_found");
    r = f.ed->Apply(Op(R"({"op":"set","form":"Other.esm:000800","field":"EDID","value":"x"})"));
    CHECK(!r.ok && r.code == "master_missing");
    r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"NOPE","value":"x"})"));
    CHECK(!r.ok && r.code == "not_found");
    r = f.ed->Apply(Op(R"({"op":"nonsense"})"));
    CHECK(!r.ok && r.code == "unknown_op");
    // A failed op leaves everything as it was.
    CHECK(Same(f.Out(), in));
    CHECK(!f.ed->Dirty());
}

void TestAddRemoveSub() {
    Bytes in = SamplePlugin();
    Fixture f(in);
    OpResult r = f.ed->Apply(Op(R"({"op":"add-item","form":"Test.esp:000800","sig":"KWDA","item":"Skyrim.esm:012345"})"));
    CHECK(r.ok);
    Bytes out = f.Out();
    auto fields = f.FieldsOf(out, 0x01000800);
    bool sawKsiz = false;
    for (const auto& fd : fields) {
        if (fd.sig == "KSIZ") {
            sawKsiz = true;
            CHECK(fd.value.kind() == Value::Kind::Int && fd.value.AsInt() == 2);
        }
    }
    CHECK(sawKsiz);
    r = f.ed->Apply(Op(R"({"op":"remove-sub","form":"Test.esp:000800","sig":"KSIZ"})"));
    CHECK(!r.ok && r.code == "linked_subrecord");
    r = f.ed->Apply(Op(R"({"op":"remove-sub","form":"Test.esp:000800","sig":"KWDA"})"));
    CHECK(r.ok);
    fields = f.FieldsOf(f.Out(), 0x01000800);
    for (const auto& fd : fields) CHECK(fd.sig != "KSIZ" && fd.sig != "KWDA");
    // A new subrecord lands in the Creation Kit's order, nothing else moves.
    r = f.ed->Apply(Op(R"({"op":"add-sub","form":"Test.esp:000800","sig":"DESC","value":"A sword"})"));
    CHECK(r.ok);
    fields = f.FieldsOf(f.Out(), 0x01000800);
    std::string order;
    for (const auto& fd : fields) order += fd.sig + " ";
    CHECK(order == "EDID FULL DESC DATA ");
}

void TestAddRecord() {
    Bytes in = SamplePlugin();
    Fixture f(in);
    OpResult r = f.ed->Apply(Op(R"({"op":"add-record","type":"GLOB","edid":"MyGlobal","subs":[{"sig":"FNAM","raw":"66"},{"sig":"FLTV","raw":"0000803F"}]})"));
    CHECK(r.ok);
    CHECK(r.newForm == "Test.esp:000803");
    Bytes out = f.Out();
    std::string err;
    auto p = Plugin::FromMemory(out.data(), out.size(), "Test.esp", g_catalog, &err);
    CHECK(p != nullptr);
    if (!p) return;
    const Record* rec = p->Find(0x01000803);
    CHECK(rec != nullptr && rec->type == "GLOB");
    CHECK(p->info().nextObjectId == 0x804);
    // 3 new things would be one record and a GLOB top group.
    auto reread = Document::FromMemory(out.data(), out.size(), "Test.esp", &err);
    CHECK(reread != nullptr);
    CHECK(reread != nullptr && p->info().numRecords == reread->CountForHedr());
    // The GLOB group goes where the top-group order puts it: after KYWD, before WEAP.
    if (reread) {
        const Node& root = reread->root();
        CHECK(root.children.size() == 5);
        if (root.children.size() == 5) {
            CHECK(root.children[2]->groupLabel() == Label("GLOB"));
            CHECK(root.children[3]->groupLabel() == Label("WEAP"));
        }
    }
    // A reference under an existing cell, in the temporary group.
    r = f.ed->Apply(Op(R"({"op":"add-record","type":"REFR","parent":"Test.esp:000801","subs":[{"sig":"NAME","raw":"00080001"},{"sig":"DATA","raw":"000000000000000000000000000000000000000000000000"}]})"));
    CHECK(r.ok);
    out = f.Out();
    p = Plugin::FromMemory(out.data(), out.size(), "Test.esp", g_catalog, &err);
    CHECK(p != nullptr);
    if (!p) return;
    rec = p->Find(0x01000804);
    CHECK(rec != nullptr && rec->parent == 0x01000801);
    // A persistent one opens the persistent group before the temporary one.
    r = f.ed->Apply(Op(R"({"op":"add-record","type":"REFR","parent":"Test.esp:000801","flags":1024,"subs":[{"sig":"NAME","raw":"00080001"}]})"));
    CHECK(r.ok);
    Bytes o2 = f.Out();
    auto reread2 = Document::FromMemory(o2.data(), o2.size(), "Test.esp", &err);
    CHECK(reread2 != nullptr);
    if (reread2) {
        const Node* cellKids = nullptr;
        std::function<void(const Node&)> walk = [&](const Node& n) {
            for (const auto& c : n.children) {
                if (c->isGroup && c->groupType() == 6) cellKids = c.get();
                if (c->isGroup) walk(*c);
            }
        };
        walk(reread2->root());
        CHECK(cellKids != nullptr && cellKids->children.size() == 2);
        if (cellKids && cellKids->children.size() == 2) {
            CHECK(cellKids->children[0]->groupType() == 8);
            CHECK(cellKids->children[1]->groupType() == 9);
        }
    }
    // A light plugin runs out at 0xFFF.
    Bytes lightTes4 = Join({Sub("HEDR", Hedr(1.71f, 0, 0xFFF)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0))});
    Bytes light = Rec("TES4", 0x200, 0, lightTes4);
    Fixture l(light, "Light.esl");
    r = l.ed->Apply(Op(R"({"op":"add-record","type":"GLOB","edid":"A"})"));
    CHECK(r.ok);
    r = l.ed->Apply(Op(R"({"op":"add-record","type":"GLOB","edid":"B"})"));
    CHECK(!r.ok && r.code == "light_full");
}

void TestHedrRules() {
    // HEDR below 1.71: low object IDs refused.
    Bytes tes4 = Join({Sub("HEDR", Hedr(1.7f, 0, 0x800)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0)), Sub("MAST", Str("Other.esm")), Sub("DATA", Bytes(8, 0))});
    Bytes weap = Join({Sub("EDID", Str("A"))});
    Bytes in = Join({Rec("TES4", 0, 0, tes4), Group(Label("WEAP"), 0, Rec("WEAP", 0, 0x02000800, weap))});
    Fixture f(in);
    OpResult r = f.ed->Apply(Op(R"({"op":"add-item","form":"Test.esp:000800","sig":"KWDA","item":"Other.esm:000123"})"));
    CHECK(!r.ok && r.code == "low_id_needs_171");
    r = f.ed->Apply(Op(R"({"op":"add-item","form":"Test.esp:000800","sig":"KWDA","item":"Skyrim.esm:000123"})"));
    CHECK(r.ok);
    r = f.ed->Apply(Op(R"({"op":"add-record","type":"GLOB","objectId":"000100"})"));
    CHECK(!r.ok && r.code == "low_id_needs_171");
    // A light master's IDs stop at 0xFFF.
    Bytes tes4b = Join({Sub("HEDR", Hedr(1.71f, 0, 0x800)), Sub("MAST", Str("Other.esl")), Sub("DATA", Bytes(8, 0))});
    Bytes inb = Join({Rec("TES4", 0, 0, tes4b), Group(Label("WEAP"), 0, Rec("WEAP", 0, 0x01000800, weap))});
    Fixture g(inb);
    r = g.ed->Apply(Op(R"({"op":"add-item","form":"Test.esp:000800","sig":"KWDA","item":"Other.esl:001000"})"));
    CHECK(!r.ok && r.code == "light_master_range");

    auto FlagsOf = [](const Bytes& x) { return uint32_t(x[8]) | uint32_t(x[9]) << 8 | uint32_t(x[10]) << 16 | uint32_t(x[11]) << 24; };
    // The light flag: HEDR 1.70 can't hold object IDs below 0x800; 1.71 in the same op can. Clearing always works.
    Bytes tes4c = Join({Sub("HEDR", Hedr(1.7f, 1, 0x800)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0))});
    Bytes inc = Join({Rec("TES4", 0, 0, tes4c), Group(Label("WEAP"), 0, Rec("WEAP", 0, 0x01000100, weap))});
    Fixture h(inc);
    r = h.ed->Apply(Op(R"({"op":"set-header","esl":true})"));
    CHECK(!r.ok && r.code == "low_id_needs_171");
    CHECK(Same(h.Out(), inc));
    r = h.ed->Apply(Op(R"({"op":"set-header","version":1.71,"esl":true})"));
    CHECK(r.ok);
    CHECK((FlagsOf(h.Out()) & 0x200) != 0);
    r = h.ed->Apply(Op(R"({"op":"set-header","esl":false,"esm":true})"));
    CHECK(r.ok);
    CHECK((FlagsOf(h.Out()) & 0x201) == 0x001);
    // Past 0xFFF: compact first.
    Bytes ind = Join({Rec("TES4", 0, 0, tes4b), Group(Label("WEAP"), 0, Rec("WEAP", 0, 0x01001000, weap))});
    Fixture k(ind);
    r = k.ed->Apply(Op(R"({"op":"set-header","esl":true})"));
    CHECK(!r.ok && r.code == "light_full");
}

void TestAddMaster() {
    Bytes in = SamplePlugin();
    Fixture f(in);
    OpResult r = f.ed->Apply(Op(R"({"op":"add-master","name":"Dawnguard.esm"})"));
    CHECK(!r.ok && r.code == "needs_data");  // placing it needs the masters' files
    r = f.ed->Apply(Op(R"({"op":"add-master","name":"Dawnguard.esm","at":"end"})"));
    CHECK(r.ok);
    Bytes out = f.Out();
    std::string err;
    auto p = Plugin::FromMemory(out.data(), out.size(), "Test.esp", g_catalog, &err);
    CHECK(p != nullptr);
    if (!p) return;
    CHECK(p->masters().size() == 2 && p->masters()[1] == "Dawnguard.esm");
    // Own forms moved to the new self index, master references did not.
    CHECK(p->Find(0x02000800) != nullptr);
    CHECK(p->Find(0x01000800) == nullptr);
    CHECK(p->Find(0x00000900) != nullptr);
    const Record* rec = p->Find(0x02000802);
    CHECK(rec != nullptr && rec->parent == 0x02000801);  // group labels moved too
    // The REFR's NAME pointed at its own plugin (self index 01): now 02.
    if (rec) {
        auto fields = p->Fields(*rec);
        bool saw = false;
        for (const auto& fd : fields) {
            if (fd.sig == "NAME") {
                saw = true;
                CHECK(fd.value.IsString() && fd.value.AsString() == "Test.esp:000800");
            }
        }
        CHECK(saw);
    }
    // Keywords point at Skyrim.esm and stay.
    auto kw = p->Fields(*p->Find(0x02000800));
    for (const auto& fd : kw) {
        if (fd.sig == "KWDA") CHECK(ListJson(fd.value).find("Skyrim.esm:01E718") != std::string::npos);
    }
    // Asking again is a no-op, in any case spelling.
    r = f.ed->Apply(Op(R"({"op":"add-master","name":"dawnguard.ESM"})"));
    CHECK(r.ok && r.changes[0].what == "unchanged");
}

// A plugin file with only a header: record flags (1 = ESM, 0x200 = ESL) and masters.
void WriteStub(const std::filesystem::path& path, uint32_t flags, std::initializer_list<const char*> masters, const Bytes& groups = {}) {
    Bytes tes4 = Sub("HEDR", Hedr(1.71f, 0, 0x800));
    for (const char* m : masters) tes4 = Join({tes4, Sub("MAST", Str(m)), Sub("DATA", Bytes(8, 0))});
    Bytes file = Join({Rec("TES4", flags, 0, tes4), groups});
    std::ofstream o(path, std::ios::binary);
    o.write(reinterpret_cast<const char*>(file.data()), static_cast<std::streamsize>(file.size()));
}

std::string JsonPath(const std::filesystem::path& p) {
    std::string out;
    for (char c : p.u8string()) out += c == '\\' ? '/' : c;
    return out;
}

// The load order rules for masters: the masters group (.esm, .esl, or the ESM flag) before every .esp
// without the ESM flag, and every master before the plugins that depend on it.
// Clean Masters: unused masters leave, indexes above them move down, a null FormID points at nothing.
void TestCleanMasters() {
    Bytes weap = Join({Sub("EDID", Str("W")), Sub("KSIZ", Bytes{3, 0, 0, 0}),
                       Sub("KWDA", Bytes{0x18, 0xE7, 0x01, 0x00, 0x22, 0x08, 0x00, 0x03, 0x00, 0x00, 0x00, 0x00})});
    Bytes tes4 = Join({Sub("HEDR", Hedr(1.71f, 1, 0x801)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0)),
                       Sub("MAST", Str("Update.esm")), Sub("DATA", Bytes(8, 0)), Sub("MAST", Str("Dawnguard.esm")), Sub("DATA", Bytes(8, 0)),
                       Sub("MAST", Str("Other.esp")), Sub("DATA", Bytes(8, 0)), Sub("INTV", Bytes{1, 0, 0, 0})});
    Fixture f(Join({Rec("TES4", 0x200, 0, tes4), Group(Label("WEAP"), 0, Rec("WEAP", 0, 0x04000800, weap))}));
    OpResult r = f.ed->Apply(Op(R"({"op":"clean-masters"})"));
    CHECK(r.ok);
    std::vector<std::string> want{"Skyrim.esm", "Other.esp"};
    CHECK(f.ed->masters() == want);
    Bytes out = f.Out();
    std::string err;
    auto p = Plugin::FromMemory(out.data(), out.size(), "Test.esp", g_catalog, &err);
    CHECK(p != nullptr);
    if (p) {
        const Record* rec = p->Find(0x02000800);
        CHECK(rec != nullptr);
        if (rec)
            for (const auto& fd : p->Fields(*rec))
                if (fd.sig == "KWDA") {
                    std::string list = ListJson(fd.value);
                    CHECK(list.find("Skyrim.esm:01E718") != std::string::npos);
                    CHECK(list.find("Other.esp:000822") != std::string::npos);
                }
    }
    // Nothing left to clean: unchanged.
    r = f.ed->Apply(Op(R"({"op":"clean-masters"})"));
    CHECK(r.ok && f.ed->masters() == want);
}

// apply-map: a FormID map document applied to its plugin (records renumbered, HEDR's next object ID follows) and to
// a dependent (references and overrides follow); the document read and written as JSON and CSV.
void WriteText(const std::filesystem::path& p, const std::string& text) {
    std::ofstream o(p, std::ios::binary);
    o << text;
}

// compact-light: the plugin's own records renumbered into the light range by skqe-w itself. Records in range keep
// their IDs; the rest, lowest old ID first, take the lowest free IDs from 0x800 (up to 2,048 own records; the 0x001
// range needs 2,049 or more, see TestEslifyRange); with HEDR 1.70 records below 0x800 are not the plugin's own and
// stay; references follow; the ESL flag is left alone.
void TestCompactLight() {
    Bytes kywd = Join({Sub("EDID", Str("K"))});
    auto weapNaming = [](uint32_t kw) {
        Bytes id{static_cast<uint8_t>(kw), static_cast<uint8_t>(kw >> 8), static_cast<uint8_t>(kw >> 16), static_cast<uint8_t>(kw >> 24)};
        return Join({Sub("EDID", Str("W")), Sub("KSIZ", Bytes{1, 0, 0, 0}), Sub("KWDA", id)});
    };
    auto plugin = [&](float version, bool master, uint32_t nextId) {
        uint32_t self = master ? 0x01000000 : 0;
        Bytes tes4 = Sub("HEDR", Hedr(version, 5, nextId));
        if (master) tes4 = Join({tes4, Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0))});
        tes4 = Join({tes4, Sub("INTV", Bytes{1, 0, 0, 0})});
        return Join({Rec("TES4", 0, 0, tes4),
                     Group(Label("KYWD"), 0, Join({Rec("KYWD", 0, self | 0x002, kywd), Rec("KYWD", 0, self | 0x005, kywd), Rec("KYWD", 0, self | 0x901, kywd),
                                                   Rec("KYWD", 0, self | 0x1000, kywd)})),
                     Group(Label("WEAP"), 0, Rec("WEAP", 0, self | 0x900, weapNaming(self | 0x1000)))});
    };
    auto newOf = [](const OpResult& r, uint32_t old) -> int64_t {
        if (!r.mapApplied) return -1;
        for (const auto& row : r.mapApplied->source.rows)
            if (row.oldId == old) return row.newId;
        return -1;
    };
    // HEDR 1.71 with a master and few records: 0x800 up. 0x900 and 0x901 are in range and stay; 0x002, 0x005, 0x1000
    // take 0x800, 0x801, 0x802.
    {
        Bytes in = plugin(1.71f, true, 0x1001);
        Fixture f(in);
        OpResult r = f.ed->Apply(Op(R"({"op":"compact-light"})"));
        CHECK(r.ok);
        CHECK(r.mapApplied && r.mapApplied->asTarget && r.mapApplied->source.mapSource == "skqe-w compact-light");
        CHECK(newOf(r, 0x002) == 0x800 && newOf(r, 0x005) == 0x801);
        CHECK(newOf(r, 0x900) == 0x900 && newOf(r, 0x901) == 0x901 && newOf(r, 0x1000) == 0x802);
        if (r.mapApplied) {
            CHECK(r.mapApplied->source.rows.size() == 5);
            for (const auto& row : r.mapApplied->source.rows)
                CHECK(row.how == (row.oldId == row.newId ? "unchanged" : "skqe-w compact-light"));
        }
        Bytes out = f.Out();
        std::string err;
        auto p = Plugin::FromMemory(out.data(), out.size(), "Test.esp", g_catalog, &err);
        CHECK(p != nullptr);
        if (p) {
            CHECK(p->Find(0x01000800) && p->Find(0x01000801) && p->Find(0x01000802) && p->Find(0x01000900) && !p->Find(0x01001000));
            CHECK(!p->info().light);  // the ESL flag is set-header's job
            // Past every own record: 0x901 is kept (integration-7: this used to expect 0x800, below the kept 0x900
            // and 0x901, which check reports as NEXT_OBJECT_ID).
            CHECK(p->info().nextObjectId == 0x902);
            bool saw = false;
            if (const Record* w = p->Find(0x01000900))
                for (const auto& fd : p->Fields(*w))
                    if (fd.sig == "KWDA") saw = ListJson(fd.value).find("Test.esp:000802") != std::string::npos;
            CHECK(saw);  // the reference followed
        }
        // Again: everything in range, nothing to renumber.
        r = f.ed->Apply(Op(R"({"op":"compact-light"})"));
        CHECK(r.ok && newOf(r, 0x800) == 0x800);
        CHECK(Same(f.Out(), out));
    }
    // HEDR 1.70: 0x002 and 0x005 name Skyrim.esm forms (not own records): they stay, and only 0x1000 moves.
    {
        Fixture f(plugin(1.70f, true, 0x1001));
        OpResult r = f.ed->Apply(Op(R"({"op":"compact-light"})"));
        CHECK(r.ok);
        CHECK(newOf(r, 0x900) == 0x900 && newOf(r, 0x901) == 0x901);
        CHECK(newOf(r, 0x002) == 0x002 && newOf(r, 0x005) == 0x005 && newOf(r, 0x1000) == 0x800);
        Bytes out = f.Out();
        std::string err;
        auto p = Plugin::FromMemory(out.data(), out.size(), "Test.esp", g_catalog, &err);
        CHECK(p && p->info().nextObjectId == 0x902);  // past the kept 0x901 (integration-7: was 0x803)
        // reserved IDs are skipped
        Fixture g(plugin(1.70f, true, 0x1001));
        r = g.ed->Apply(Op(R"({"op":"compact-light","reserve":["000800","000802"]})"));
        CHECK(r.ok && newOf(r, 0x002) == 0x002 && newOf(r, 0x005) == 0x005 && newOf(r, 0x1000) == 0x801);
        // a reserved ID one of its own records holds: refused, nothing changes
        Bytes in = plugin(1.70f, true, 0x1001);
        Fixture h(in);
        r = h.ed->Apply(Op(R"({"op":"compact-light","reserve":["000900"]})"));
        CHECK(!r.ok && r.code == "reserved_id");
        CHECK(Same(h.Out(), in));
        r = h.ed->Apply(Op(R"({"op":"compact-light","reserve":"000900"})"));
        CHECK(!r.ok && r.code == "bad_op");
    }
    // HEDR 1.71 without masters: stored IDs below 0x800 are the engine's hard-coded forms, not this plugin's own: they
    // stay (and aren't counted); the range is 0x800 up.
    {
        Fixture f(plugin(1.71f, false, 0x1001));
        OpResult r = f.ed->Apply(Op(R"({"op":"compact-light"})"));
        CHECK(r.ok);
        CHECK(newOf(r, 0x002) == 0x002 && newOf(r, 0x005) == 0x005 && newOf(r, 0x1000) == 0x800 && newOf(r, 0x900) == 0x900);
    }
    // Too many records for the range: refused, nothing changes.
    {
        Bytes recs;
        for (uint32_t i = 0; i < 0x801; ++i) recs = Join({recs, Rec("KYWD", 0, 0x01001000 + i, kywd)});
        Bytes tes4 = Join({Sub("HEDR", Hedr(1.70f, 0x801, 0x2000)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0))});
        Bytes in = Join({Rec("TES4", 0, 0, tes4), Group(Label("KYWD"), 0, recs)});
        Fixture f(in);
        OpResult r = f.ed->Apply(Op(R"({"op":"compact-light"})"));
        CHECK(!r.ok && r.code == "too_many_records");
        CHECK(Same(f.Out(), in));
        // with HEDR 1.71 they fit (0x001-0x801)
        Bytes tes71 = Join({Sub("HEDR", Hedr(1.71f, 0x801, 0x2000)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0))});
        Fixture g(Join({Rec("TES4", 0, 0, tes71), Group(Label("KYWD"), 0, recs)}));
        r = g.ed->Apply(Op(R"({"op":"compact-light"})"));
        CHECK(r.ok && newOf(r, 0x1000) == 0x001 && newOf(r, 0x1800) == 0x801 && newOf(r, 0x17FF) == 0x800);
    }
}

// Where each interior CELL of a file sits: "<FormID> <block>/<sub-block>[+kids]", in file order, and whether every
// block and sub-block is non-empty.
std::string CellPlaces(const Document& d, bool* noEmpty = nullptr) {
    std::string out;
    if (noEmpty) *noEmpty = true;
    for (const auto& top : d.root().children) {
        if (!top->isGroup || top->groupType() != 0 || top->groupLabel() != Label("CELL")) continue;
        for (const auto& b : top->children) {
            if (noEmpty && b->children.empty()) *noEmpty = false;
            for (const auto& s : b->children) {
                if (noEmpty && s->children.empty()) *noEmpty = false;
                for (size_t i = 0; i < s->children.size(); ++i) {
                    const Node& c = *s->children[i];
                    if (c.isGroup) continue;
                    char buf[64];
                    snprintf(buf, sizeof buf, "%s%08X %u/%u", out.empty() ? "" : " ", c.formId(), b->groupLabel(), s->groupLabel());
                    out += buf;
                    if (i + 1 < s->children.size() && s->children[i + 1]->isGroup && s->children[i + 1]->groupLabel() == c.formId()) out += "+kids";
                }
            }
        }
    }
    return out;
}

// Interior cells renumbered by compact-light or apply-map move to the block (ID mod 10) and sub-block ((ID / 10) mod
// 10) of their new ID, their child group with them, in the renumbered plugin and in a dependent's overrides of them.
void TestCellBlocks() {
    Bytes cell = Join({Sub("EDID", Str("C")), Sub("DATA", Bytes{1, 0})});
    Bytes refrBody(28, 0);
    auto refr = [&](uint32_t base) {
        Bytes name{static_cast<uint8_t>(base), static_cast<uint8_t>(base >> 8), static_cast<uint8_t>(base >> 16), static_cast<uint8_t>(base >> 24)};
        return Join({Sub("NAME", name), Sub("DATA", refrBody)});
    };
    // Cells 0x5000 (block 0, sub-block 8), 0x5001 (1/8) and 0x812 (2066: 6/6, in range: stays), a KYWD 0x4FFF.
    auto withKids = [&](uint32_t id, uint32_t ref) {
        return Join({Rec("CELL", 0, id, cell), Group(id, 6, Group(id, 9, Rec("REFR", 0, ref, refr(0x0001E718))))});
    };
    Bytes cells = Group(Label("CELL"), 0,
                        Join({Group(0, 2, Group(8, 3, withKids(0x01005000, 0x01005002))), Group(1, 2, Group(8, 3, Rec("CELL", 0, 0x01005001, cell))),
                              Group(6, 2, Group(6, 3, Rec("CELL", 0, 0x01000812, cell)))}));
    Bytes tes4 = Join({Sub("HEDR", Hedr(1.70f, 12, 0x5003)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0)), Sub("INTV", Bytes{1, 0, 0, 0})});
    Bytes target = Join({Rec("TES4", 0, 0, tes4), Group(Label("KYWD"), 0, Rec("KYWD", 0, 0x01004FFF, Join({Sub("EDID", Str("K"))}))), cells});
    {
        Fixture f(target);
        bool noEmpty = false;
        CHECK(CellPlaces(*f.doc) == "01005000 0/8+kids 01005001 1/8 01000812 6/6");
        OpResult r = f.ed->Apply(Op(R"({"op":"compact-light"})"));
        CHECK(r.ok);
        // 0x4FFF -> 0x800, 0x5000 -> 0x801 (2049: block 9, sub-block 4), 0x5001 -> 0x802 (2050: 0/5), 0x5002 (REFR) -> 0x803
        CHECK(CellPlaces(*f.doc, &noEmpty) == "01000802 0/5 01000812 6/6 01000801 9/4+kids");
        CHECK(noEmpty);
        Bytes out = f.Out();
        std::string err;
        auto p = Plugin::FromMemory(out.data(), out.size(), "Test.esp", g_catalog, &err);
        CHECK(p && p->Find(0x01000801) && p->Find(0x01000803) && p->Find(0x01000812));
        // the HEDR count follows the groups: 1 KYWD group + 1 record, CELL top + 3 blocks + 3 sub-blocks + 3 cells,
        // the child group pair + 1 REFR
        if (p) CHECK(p->info().numRecords == 2 + 10 + 3);
    }
    // A dependent: its overrides of the cells (in their old blocks) move the same way.
    auto temp = TestTemp() / L"skqeedit_cellblocks";
    std::filesystem::create_directories(temp);
    WriteText(temp / L"map.csv",
              "# plugin: Test.esp\n# map source: test\nold_id,new_id,type,editor_id,how\n"
              "004FFF,000800,KYWD,K,test\n005000,000801,CELL,C,test\n005001,000802,CELL,C,test\n005002,000803,REFR,,test\n000812,000812,CELL,C,unchanged\n");
    Bytes dtes4 = Join({Sub("HEDR", Hedr(1.70f, 8, 0x800)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0)), Sub("MAST", Str("Test.esp")),
                        Sub("DATA", Bytes(8, 0)), Sub("INTV", Bytes{1, 0, 0, 0})});
    Bytes dcells = Group(Label("CELL"), 0,
                         Join({Group(0, 2, Group(8, 3, Join({Rec("CELL", 0, 0x01005000, cell), Group(0x01005000, 6, Group(0x01005000, 9, Rec("REFR", 0, 0x02000800, refr(0x0001E718))))}))),
                               Group(1, 2, Group(8, 3, Rec("CELL", 0, 0x01005001, cell)))}));
    Bytes dep = Join({Rec("TES4", 0, 0, dtes4), dcells});
    {
        Fixture f(dep, "Dep.esp");
        OpResult r = f.ed->Apply(Op((R"({"op":"apply-map","map":")" + JsonPath(temp / L"map.csv") + R"("})").c_str()));
        CHECK(r.ok);
        bool noEmpty = false;
        CHECK(CellPlaces(*f.doc, &noEmpty) == "01000802 0/5 01000801 9/4+kids");
        CHECK(noEmpty);
    }
    std::filesystem::remove_all(temp);
}

void TestApplyMap() {
    auto temp = TestTemp() / L"skqeedit_applymap";
    std::filesystem::create_directories(temp);
    WriteText(temp / L"map.csv",
              "# plugin: Test.esp\n# map source: test\nold_id,new_id,type,editor_id,how\n"
              "000900,000800,,,test\n000901,000801,,,test\n000950,000950,,,unchanged\n");
    const std::string mapCsv = JsonPath(temp / L"map.csv");

    // The target: a weapon whose keywords name its own keyword and one of Skyrim's.
    Bytes weap = Join({Sub("EDID", Str("W")), Sub("KSIZ", Bytes{2, 0, 0, 0}),
                       Sub("KWDA", Bytes{0x01, 0x09, 0x00, 0x01, 0x18, 0xE7, 0x01, 0x00})});
    Bytes kywd = Join({Sub("EDID", Str("K"))});
    Bytes keep = Join({Sub("EDID", Str("Keep"))});
    Bytes tes4 = Join({Sub("HEDR", Hedr(1.71f, 4, 0x951)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0)),
                       Sub("INTV", Bytes{1, 0, 0, 0})});
    Bytes target = Join({Rec("TES4", 0, 0, tes4), Group(Label("KYWD"), 0, Join({Rec("KYWD", 0, 0x01000901, kywd), Rec("KYWD", 0, 0x01000950, keep)})),
                         Group(Label("WEAP"), 0, Rec("WEAP", 0, 0x01000900, weap))});
    {
        Fixture f(target);
        OpResult r = f.ed->Apply(Op((R"({"op":"apply-map","map":")" + mapCsv + R"("})").c_str()));
        CHECK(r.ok);
        CHECK(r.mapApplied && r.mapApplied->asTarget);
        if (r.mapApplied) {
            // rows completed from the plugin, sorted by old ID
            const auto& rows = r.mapApplied->source.rows;
            CHECK(rows.size() == 3 && rows[0].type == "WEAP" && rows[0].editorId == "W" && rows[1].editorId == "K");
        }
        Bytes out = f.Out();
        std::string err;
        auto p = Plugin::FromMemory(out.data(), out.size(), "Test.esp", g_catalog, &err);
        CHECK(p != nullptr);
        if (p) {
            CHECK(p->Find(0x01000800) != nullptr && p->Find(0x01000801) != nullptr && p->Find(0x01000950) != nullptr);
            CHECK(p->Find(0x01000900) == nullptr && p->Find(0x01000901) == nullptr);
            // the next object ID is past every own record: the kept 0x950 (integration-7: was 0x802, after the last
            // new ID only)
            CHECK(p->info().nextObjectId == 0x951);
            if (const Record* w = p->Find(0x01000800))
                for (const auto& fd : p->Fields(*w))
                    if (fd.sig == "KWDA") {
                        std::string list = ListJson(fd.value);
                        CHECK(list.find("Test.esp:000801") != std::string::npos);
                        CHECK(list.find("Skyrim.esm:01E718") != std::string::npos);
                    }
        }
    }
    // The dependent: overrides the weapon, and a record of its own names the keyword.
    Bytes dweap = Join({Sub("EDID", Str("W")), Sub("KSIZ", Bytes{1, 0, 0, 0}), Sub("KWDA", Bytes{0x01, 0x09, 0x00, 0x01})});
    Bytes own = Join({Sub("EDID", Str("Mine")), Sub("KSIZ", Bytes{2, 0, 0, 0}),
                      Sub("KWDA", Bytes{0x01, 0x09, 0x00, 0x01, 0x50, 0x09, 0x00, 0x01})});
    Bytes dtes4 = Join({Sub("HEDR", Hedr(1.71f, 3, 0x801)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0)),
                        Sub("MAST", Str("Test.esp")), Sub("DATA", Bytes(8, 0)), Sub("INTV", Bytes{1, 0, 0, 0})});
    Bytes dep = Join({Rec("TES4", 0, 0, dtes4), Group(Label("WEAP"), 0, Join({Rec("WEAP", 0, 0x01000900, dweap), Rec("WEAP", 0, 0x02000800, own)}))});
    {
        Fixture f(dep, "Dep.esp");
        OpResult r = f.ed->Apply(Op((R"({"op":"apply-map","map":")" + mapCsv + R"("})").c_str()));
        CHECK(r.ok);
        CHECK(r.mapApplied && !r.mapApplied->asTarget);
        if (r.mapApplied) {
            CHECK(r.mapApplied->usesRecords == 3);  // 000900 (override), 000901, 000950
            CHECK(r.mapApplied->used.size() == 2);  // the renumbered ones
        }
        Bytes out = f.Out();
        std::string err;
        auto p = Plugin::FromMemory(out.data(), out.size(), "Dep.esp", g_catalog, &err);
        CHECK(p != nullptr);
        if (p) {
            CHECK(p->Find(0x01000800) != nullptr && p->Find(0x01000900) == nullptr);
            CHECK(p->info().nextObjectId == 0x801);  // a dependent's own counter is not touched
            if (const Record* w = p->Find(0x02000800))
                for (const auto& fd : p->Fields(*w))
                    if (fd.sig == "KWDA") {
                        std::string list = ListJson(fd.value);
                        CHECK(list.find("Test.esp:000801") != std::string::npos);
                        CHECK(list.find("Test.esp:000950") != std::string::npos);
                    }
        }
        // A record injected into Test.esp (its index, not one of its records): refused, nothing changes.
        Bytes injected = Join({Rec("TES4", 0, 0, dtes4), Group(Label("WEAP"), 0, Join({Rec("WEAP", 0, 0x01000900, dweap), Rec("WEAP", 0, 0x01000ABC, own)}))});
        Fixture inj(injected, "Dep.esp");
        r = inj.ed->Apply(Op((R"({"op":"apply-map","map":")" + mapCsv + R"(","force":true})").c_str()));
        CHECK(!r.ok && r.code == "injected_records" && r.possibleMisses.size() == 1);
        CHECK(Same(inj.Out(), injected));
        // The injected record, listed; and once the user accepts it (a row "injected by ..."), it follows the map.
        {
            MapDocument mm;
            std::string e2;
            CHECK(ReadMapDocument(std::filesystem::u8path(mapCsv).wstring(), &mm, &e2));
            auto list = InjectedRecordsOf(*inj.doc, "Test.esp", mm);
            CHECK(list.size() == 1 && list[0].objectId == 0xABC && list[0].type == "WEAP" && list[0].editorId == "Mine");
            WriteText(temp / L"accepted.csv", "# plugin: Test.esp\nold_id,new_id,type,editor_id,how\n000900,000800,,,test\n000901,000801,,,test\n"
                                              "000950,000950,,,unchanged\n000ABC,000FFF,WEAP,Mine,injected by Dep.esp; accepted by the user\n");
            Fixture acc(injected, "Dep.esp");
            OpResult ra = acc.ed->Apply(Op((R"({"op":"apply-map","map":")" + JsonPath(temp / L"accepted.csv") + R"("})").c_str()));
            CHECK(ra.ok);
            Bytes out = acc.Out();
            auto p = Plugin::FromMemory(out.data(), out.size(), "Dep.esp", g_catalog, &e2);
            CHECK(p && p->Find(0x01000FFF) != nullptr && p->Find(0x01000ABC) == nullptr);
            // the target's next object ID ignores the accepted row (0xFFF is not one of its records); past the kept 0x950
            Fixture tgt(target);
            ra = tgt.ed->Apply(Op((R"({"op":"apply-map","map":")" + JsonPath(temp / L"accepted.csv") + R"("})").c_str()));
            CHECK(ra.ok);
            out = tgt.Out();
            p = Plugin::FromMemory(out.data(), out.size(), "Test.esp", g_catalog, &e2);
            CHECK(p && p->info().nextObjectId == 0x951);
        }
        // A plugin that neither is Test.esp nor has it as a master.
        Fixture other(target, "Other.esp");
        r = other.ed->Apply(Op((R"({"op":"apply-map","map":")" + mapCsv + R"("})").c_str()));
        CHECK(!r.ok && r.code == "not_a_dependent");
    }
    // Refusals: a new ID another record keeps; an old ID twice.
    WriteText(temp / L"collide.csv", "# plugin: Test.esp\nold_id,new_id\n000900,000950\n");
    WriteText(temp / L"twice.csv", "# plugin: Test.esp\nold_id,new_id\n000900,000800\n000900,000801\n");
    {
        Fixture f(target);
        OpResult r = f.ed->Apply(Op((R"({"op":"apply-map","map":")" + JsonPath(temp / L"collide.csv") + R"("})").c_str()));
        CHECK(!r.ok && r.code == "map_collision");
        r = f.ed->Apply(Op((R"({"op":"apply-map","map":")" + JsonPath(temp / L"twice.csv") + R"("})").c_str()));
        CHECK(!r.ok && r.code == "bad_map");
        CHECK(Same(f.Out(), target));  // nothing happened
    }
    // HEDR's next object ID steps past an ID a kept record holds.
    WriteText(temp / L"low.csv", "# plugin: Test.esp\nold_id,new_id\n000900,000001\n000901,000002\n");
    {
        Bytes t2 = target;
        Fixture f(Join({Rec("TES4", 0, 0, tes4), Group(Label("KYWD"), 0, Join({Rec("KYWD", 0, 0x01000901, kywd), Rec("KYWD", 0, 0x01000800, keep)})),
                        Group(Label("WEAP"), 0, Rec("WEAP", 0, 0x01000900, weap))}));
        OpResult r = f.ed->Apply(Op((R"({"op":"apply-map","map":")" + JsonPath(temp / L"low.csv") + R"("})").c_str()));
        CHECK(r.ok);
        Bytes out = f.Out();
        std::string err;
        auto p = Plugin::FromMemory(out.data(), out.size(), "Test.esp", g_catalog, &err);
        CHECK(p && p->info().nextObjectId == 0x801);  // 0x800 is held by the kept keyword
    }
    // The document: written as JSON and CSV, read back the same from either.
    MapDocument d;
    d.plugin = "Test.esp";
    d.mapSource = "test";
    d.original = {true, 10, "2020-01-01T00:00:00Z", 1577836800, "0000ABCD"};
    d.compacted = {true, 12, "2026-11-17T00:00:00Z", 1794873600, "1234ABCD"};
    d.rows = {{0x900, 0x800, true, "WEAP", "Sword, \"big\"", "test"}, {0x950, 0, false, "KYWD", "K", "not placed"}};
    DependentSection ds;
    ds.plugin = "Dep.esp";
    ds.original = d.original;
    ds.updated = d.compacted;
    ds.usesRecords = 3;
    ds.map = {{0x900, 0x800}};
    d.dependents = {ds};
    AnomalousPatch ap;
    ap.plugin = "Old Patch.esp";
    ap.identity = d.original;
    ap.records = {"REFR Test.esp:009999 ", "WEAP Test.esp:000ABC Stray"};
    d.anomalous = {ap};
    std::string err;
    CHECK(WriteMapDocument((temp / L"doc").wstring(), d, &err));
    for (const wchar_t* ext : {L"doc.json", L"doc.csv"}) {
        MapDocument back;
        CHECK(ReadMapDocument((temp / ext).wstring(), &back, &err));
        CHECK(back.plugin == "Test.esp" && back.mapSource == "test" && back.original.crc32 == "0000ABCD" && back.compacted.size == 12);
        CHECK(back.rows.size() == 2 && back.rows[0].editorId == "Sword, \"big\"" && !back.rows[1].placed);
        CHECK(back.dependents.size() == 1 && back.dependents[0].usesRecords == 3 && back.dependents[0].map.size() == 1 &&
              back.dependents[0].map[0].newId == 0x800 && back.dependents[0].updated.crc32 == "1234ABCD");
        CHECK(back.anomalous.size() == 1 && back.anomalous[0].plugin == "Old Patch.esp" && back.anomalous[0].records.size() == 2 &&
              back.anomalous[0].records[1] == "WEAP Test.esp:000ABC Stray" && back.anomalous[0].identity.crc32 == "0000ABCD");
    }
}

// --- apply-map: the rules from the review of the ESLification code ---------------------------------------

void WriteBytes(const std::filesystem::path& p, const Bytes& b) {
    std::ofstream o(p, std::ios::binary | std::ios::trunc);
    o.write(reinterpret_cast<const char*>(b.data()), static_cast<std::streamsize>(b.size()));
}

Bytes ReadBytes(const std::filesystem::path& p) {
    std::ifstream f(skqe::platform::ResolveCase(p), std::ios::binary);  // (names are case-insensitive, as on Windows)
    return Bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

// Test.esp: WEAP 900 "W" (keywords 901 and Skyrim's), KYWD 901 "K", KYWD 950 "Keep".
Bytes MapTarget(float version = 1.71f) {
    Bytes weap = Join({Sub("EDID", Str("W")), Sub("KSIZ", Bytes{2, 0, 0, 0}), Sub("KWDA", Bytes{0x01, 0x09, 0x00, 0x01, 0x18, 0xE7, 0x01, 0x00})});
    Bytes tes4 = Join({Sub("HEDR", Hedr(version, 4, 0x951)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0)), Sub("INTV", Bytes{1, 0, 0, 0})});
    return Join({Rec("TES4", 0, 0, tes4),
                 Group(Label("KYWD"), 0, Join({Rec("KYWD", 0, 0x01000901, Sub("EDID", Str("K"))), Rec("KYWD", 0, 0x01000950, Sub("EDID", Str("Keep")))})),
                 Group(Label("WEAP"), 0, Rec("WEAP", 0, 0x01000900, weap))});
}

// A dependent of Test.esp (masters Skyrim.esm, Test.esp: Test.esp's index is 01, its own 02) with these WEAPs.
Bytes MapDependent(const Bytes& weaps) {
    Bytes tes4 = Join({Sub("HEDR", Hedr(1.71f, 3, 0x801)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0)), Sub("MAST", Str("Test.esp")),
                       Sub("DATA", Bytes(8, 0)), Sub("INTV", Bytes{1, 0, 0, 0})});
    return Join({Rec("TES4", 0, 0, tes4), Group(Label("WEAP"), 0, weaps)});
}

Bytes Weap(const char* edid, std::initializer_list<uint32_t> keywords, const Bytes& extra = {}) {
    Bytes kw;
    for (uint32_t k : keywords) U32(&kw, k);
    Bytes body = Join({Sub("EDID", Str(edid))});
    if (keywords.size()) body = Join({body, Sub("KSIZ", Bytes{static_cast<uint8_t>(keywords.size()), 0, 0, 0}), Sub("KWDA", kw)});
    return Join({body, extra});
}

std::string MapOp(const std::filesystem::path& map, const char* more = "") {
    return R"({"op":"apply-map","map":")" + JsonPath(map) + "\"" + more + "}";
}

bool HasText(const std::vector<std::string>& v, const char* text) {
    for (const auto& s : v)
        if (s.find(text) != std::string::npos) return true;
    return false;
}

struct FileFixture {
    std::unique_ptr<Document> doc;
    std::unique_ptr<Editor> ed;
    explicit FileFixture(const std::filesystem::path& p) {
        std::string err;
        doc = Document::Open(p.wstring(), &err);
        if (doc) ed = std::make_unique<Editor>(doc.get(), &g_data);
    }
};

void TestApplyMapRules() {
    auto temp = TestTemp() / L"skqeedit_applymap_rules";
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
    std::filesystem::create_directories(temp);
    const auto typed = temp / L"typed.csv";
    WriteText(typed, "# plugin: Test.esp\nold_id,new_id,type,editor_id,how\n000900,000800,WEAP,W,test\n000901,000801,KYWD,K,test\n000950,000950,KYWD,Keep,unchanged\n");
    MapDocument typedDoc;
    std::string err;
    CHECK(ReadMapDocument(typed.wstring(), &typedDoc, &err));

    // H1: a record with Test.esp's index at 0x800, which is only a new ID of the map (WEAP 900 goes there), and is
    // not that record: injected, also for --accept-injections.
    {
        Bytes dep = MapDependent(Join({Rec("WEAP", 0, 0x01000900, Weap("W", {0x01000901})), Rec("WEAP", 0, 0x01000800, Weap("Other", {}))}));
        Fixture f(dep, "Dep.esp");
        OpResult r = f.ed->Apply(Op(MapOp(typed).c_str()));
        CHECK(!r.ok && r.code == "injected_records");
        CHECK(r.possibleMisses.size() == 1 && HasText(r.possibleMisses, "Test.esp:000800 Other"));
        CHECK(r.message.find("1 of them on IDs the map gives other records") != std::string::npos);
        CHECK(Same(f.Out(), dep));
        auto list = InjectedRecordsOf(*f.doc, "Test.esp", typedDoc);
        CHECK(list.size() == 1 && list[0].objectId == 0x800 && list[0].editorId == "Other");
    }
    // H4: the record at 0x800 has the type and editor ID of the map's record there: made for a compacted copy.
    {
        Bytes dep = MapDependent(Rec("WEAP", 0, 0x01000800, Weap("W", {0x01000801})));
        Fixture f(dep, "Compacted.esp");
        OpResult r = f.ed->Apply(Op(MapOp(typed).c_str()));
        CHECK(!r.ok && r.code == "made_for_compacted_copy");
        CHECK(r.message.find("made for a compacted copy of Test.esp") != std::string::npos);
        CHECK(Same(f.Out(), dep));
        CHECK(InjectedRecordsOf(*f.doc, "Test.esp", typedDoc).empty());  // not an injection
        // A map without types can't tell: injected.
        WriteText(temp / L"untyped.csv", "# plugin: Test.esp\nold_id,new_id\n000900,000800\n000901,000801\n000950,000950\n");
        r = f.ed->Apply(Op(MapOp(temp / L"untyped.csv").c_str()));
        CHECK(!r.ok && r.code == "injected_records");
        // The copy the map lists as updated (by CRC32) keeps its records at new IDs: unchanged.
        WriteBytes(temp / L"Compacted.esp", dep);
        FileIdentity id;
        CHECK(IdentityOf((temp / L"Compacted.esp").wstring(), &id));
        MapDocument withDep = typedDoc;
        DependentSection ds;
        ds.plugin = "Compacted.esp";
        ds.updated = id;
        withDep.dependents = {ds};
        CHECK(WriteMapDocument((temp / L"withdep.json").wstring(), withDep, &err));
        FileFixture ff(temp / L"Compacted.esp");
        r = ff.ed->Apply(Op(MapOp(temp / L"withdep.json").c_str()));
        CHECK(r.ok && !r.changes.empty() && r.changes[0].what == "unchanged" && r.changes[0].after.find("already updated") != std::string::npos);
        CHECK(InjectedRecordsOf(*ff.doc, "Test.esp", withDep).empty());
    }
    // M1: references (not records). To an ID that is only a new ID: refused. To an ID inside the new IDs the map
    // doesn't give out: refused. Outside them: a warning, and the op goes ahead.
    {
        Fixture f(MapDependent(Rec("WEAP", 0, 0x02000800, Weap("Mine", {0x01000901, 0x01000800}))), "Dep.esp");
        OpResult r = f.ed->Apply(Op(MapOp(typed).c_str()));
        CHECK(!r.ok && r.code == "new_id_references" && HasText(r.possibleMisses, "Test.esp:000800"));
        Fixture g(MapDependent(Rec("WEAP", 0, 0x02000800, Weap("Mine", {0x01000901, 0x01001234}))), "Dep.esp");
        r = g.ed->Apply(Op(MapOp(typed).c_str()));
        CHECK(r.ok && HasText(r.warnings, "Test.esp:001234"));
        WriteText(temp / L"gap.csv", "# plugin: Test.esp\nold_id,new_id,type,editor_id,how\n000900,000800,WEAP,W,\n000901,000802,KYWD,K,\n000950,000950,KYWD,Keep,unchanged\n");
        Fixture h(MapDependent(Rec("WEAP", 0, 0x02000800, Weap("Mine", {0x01000901, 0x01000801}))), "Dep.esp");
        r = h.ed->Apply(Op(MapOp(temp / L"gap.csv").c_str()));
        CHECK(!r.ok && r.code == "dangling_references" && HasText(r.possibleMisses, "Test.esp:000801"));
    }
    // M2: map rows. ParseHexId, then new IDs against the light range.
    {
        uint32_t v = 0;
        CHECK(ParseHexId("000800", &v) && v == 0x800);
        CHECK(ParseHexId("00000800", &v) && v == 0x800);
        CHECK(ParseHexId("0000800", &v) && v == 0x800);
        CHECK(ParseHexId("abc", &v) && v == 0xABC);
        CHECK(!ParseHexId("01000800", &v));
        CHECK(!ParseHexId("-1", &v));
        CHECK(!ParseHexId(" 801", &v));
        CHECK(!ParseHexId("801 ", &v));
        CHECK(!ParseHexId("+801", &v));
        CHECK(!ParseHexId("0x801", &v));
        CHECK(!ParseHexId("80G", &v));
        CHECK(!ParseHexId("", &v));
        struct Case {
            const char* newId;
            float version;
            const char* why;  // in the message
        } cases[] = {{"000000", 1.71f, "null FormID"}, {"000005", 1.70f, "HEDR 1.70"}, {"001000", 1.71f, "past 0xFFF"},
                     {"-1", 1.71f, "bad new_id"}, {" 801", 1.71f, "bad new_id"}, {"01000800", 1.71f, "bad new_id"}};
        int k = 0;
        for (const auto& c : cases) {
            auto path = temp / (L"row" + std::to_wstring(k++) + L".csv");
            WriteText(path, std::string("# plugin: Test.esp\nold_id,new_id\n000900,") + c.newId + "\n");
            Fixture f(MapTarget(c.version));
            OpResult r = f.ed->Apply(Op(MapOp(path).c_str()));
            CHECK(!r.ok && r.code == "bad_map" && r.message.find(c.why) != std::string::npos);
            if (r.message.find(c.why) == std::string::npos) printf("  case %s: %s\n", c.newId, r.message.c_str());
            CHECK(Same(f.Out(), MapTarget(c.version)));
        }
        // JSON too.
        WriteText(temp / L"badjson.json", R"({"plugin":"Test.esp","map":[{"old_id":"000900","new_id":"-1"}]})");
        Fixture f(MapTarget());
        OpResult r = f.ed->Apply(Op(MapOp(temp / L"badjson.json").c_str()));
        CHECK(!r.ok && r.code == "bad_map");
        // 0x005 with HEDR 1.71 is fine.
        WriteText(temp / L"low171.csv", "# plugin: Test.esp\nold_id,new_id\n000900,000005\n");
        Fixture g(MapTarget(1.71f));
        CHECK(g.ed->Apply(Op(MapOp(temp / L"low171.csv").c_str())).ok);
        // A renumbering (map source or row how says "renumber") may go past 0xFFF; a compaction may not, and a
        // light plugin can't take one.
        WriteText(temp / L"ren.csv", "# plugin: Test.esp\n# map source: another tool\nold_id,new_id,type,editor_id,how\n000900,200000,,,another tool: renumber\n");
        Fixture h(MapTarget(1.71f));
        OpResult rh = h.ed->Apply(Op(MapOp(temp / L"ren.csv").c_str()));
        CHECK(rh.ok);
        if (!rh.ok) printf("  renumber map: %s\n", rh.message.c_str());
        WriteText(temp / L"ren2.csv", "# plugin: Test.esp\n# map source: skqe-w renumber\nold_id,new_id\n000900,001000\n");
        Fixture h2(MapTarget(1.71f));
        CHECK(h2.ed->Apply(Op(MapOp(temp / L"ren2.csv").c_str())).ok);
        WriteText(temp / L"cl.csv", "# plugin: Test.esp\n# map source: skqe-w compact-light\nold_id,new_id,type,editor_id,how\n000900,001000,,,skqe-w compact-light\n");
        Fixture h3(MapTarget(1.71f));
        OpResult r3 = h3.ed->Apply(Op(MapOp(temp / L"cl.csv").c_str()));
        CHECK(!r3.ok && r3.code == "bad_map" && r3.message.find("past 0xFFF") != std::string::npos);
        Bytes lightT = MapTarget(1.71f);
        lightT[9] |= 0x02;  // TES4 flags: ESL
        Fixture h4(lightT);
        OpResult r4 = h4.ed->Apply(Op(MapOp(temp / L"ren.csv").c_str()));
        CHECK(!r4.ok && r4.code == "bad_map" && r4.message.find("is light") != std::string::npos);
    }
    // M5: force-identity and force-possible. A value no catalog pattern covers holds a renumbered ID.
    {
        Bytes stray = Sub("ZZZZ", Bytes{0x00, 0x09, 0x00, 0x01});
        Bytes dep = MapDependent(Rec("WEAP", 0, 0x02000800, Weap("Mine", {0x01000901}, stray)));
        for (const char* more : {"", R"(,"force":true)", R"(,"force-identity":true)"}) {
            Fixture f(dep, "Dep.esp");
            OpResult r = f.ed->Apply(Op(MapOp(typed, more).c_str()));
            CHECK(!r.ok && r.code == "possible_formids" && !r.possibleMisses.empty());
        }
        Fixture f(dep, "Dep.esp");
        OpResult r = f.ed->Apply(Op(MapOp(typed, R"(,"force-possible":true)").c_str()));
        CHECK(r.ok && HasText(r.warnings, "possible FormIDs left as they were"));
        // The identity check: a target file the map wasn't made from.
        WriteBytes(temp / L"Test.esp", MapTarget());
        MapDocument other = typedDoc;
        other.original = {true, 1, "2020-01-01T00:00:00Z", 0, "DEADBEEF"};
        CHECK(WriteMapDocument((temp / L"other.json").wstring(), other, &err));
        for (const char* more : {"", R"(,"force-possible":true)"}) {
            FileFixture t(temp / L"Test.esp");
            r = t.ed->Apply(Op(MapOp(temp / L"other.json", more).c_str()));
            CHECK(!r.ok && r.code == "map_mismatch");
        }
        for (const char* more : {R"(,"force-identity":true)", R"(,"force":true)"}) {
            FileFixture t(temp / L"Test.esp");
            r = t.ed->Apply(Op(MapOp(temp / L"other.json", more).c_str()));
            CHECK(r.ok);
        }
    }
    // M6: renumbered NPC_, INFO and QUST name files: listed, for the target and in the map document; a dependent
    // overriding a renumbered NPC_ is told too.
    {
        Bytes tes4 = Join({Sub("HEDR", Hedr(1.71f, 5, 0x905)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0)), Sub("INTV", Bytes{1, 0, 0, 0})});
        Bytes plugin = Join({Rec("TES4", 0, 0, tes4), Group(Label("NPC_"), 0, Rec("NPC_", 0, 0x01000900, Sub("EDID", Str("Npc")))),
                             Group(Label("QUST"), 0, Rec("QUST", 0, 0x01000904, Sub("EDID", Str("Quest")))),
                             Group(Label("DIAL"), 0, Join({Rec("DIAL", 0, 0x01000902, Sub("EDID", Str("Topic"))),
                                                           Group(0x01000902, 7, Rec("INFO", 0, 0x01000903, Bytes{}))}))});
        WriteText(temp / L"actors.csv", "# plugin: Test.esp\nold_id,new_id\n000900,000800\n000902,000802\n000903,000801\n000904,000803\n");
        Fixture f(plugin);
        OpResult r = f.ed->Apply(Op(MapOp(temp / L"actors.csv").c_str()));
        CHECK(r.ok);
        CHECK(HasText(r.filesToRename, "meshes\\actors\\character\\facegendata\\facegeom\\Test.esp\\00000900.nif -> meshes\\actors\\character\\facegendata\\facegeom\\Test.esp\\00000800.nif"));
        CHECK(HasText(r.filesToRename, "textures\\actors\\character\\facegendata\\facetint\\Test.esp\\00000900.dds -> "));
        CHECK(HasText(r.filesToRename, "sound\\voice\\Test.esp\\*\\*_00000903_* -> sound\\voice\\Test.esp\\*\\*_00000801_*"));
        CHECK(HasText(r.filesToRename, "seq\\Test.seq -> (regenerate"));
        CHECK(HasText(r.warnings, "1 NPC_ (FaceGen), 1 INFO (voice files) and QUST (the seq file) renumbered"));
        CHECK(r.filesToRename.size() == 4);
        CHECK(r.mapApplied && WriteMapDocument((temp / L"actors_doc").wstring(), r.mapApplied->source, &err));
        std::string json, csv;
        {
            std::ifstream a(temp / L"actors_doc.json", std::ios::binary), b(temp / L"actors_doc.csv", std::ios::binary);
            json.assign(std::istreambuf_iterator<char>(a), std::istreambuf_iterator<char>());
            csv.assign(std::istreambuf_iterator<char>(b), std::istreambuf_iterator<char>());
        }
        CHECK(json.find("\"files_named_by_ids\"") != std::string::npos && json.find("00000800.nif") != std::string::npos);
        CHECK(csv.find("# file named by an ID: INFO sound\\voice\\Test.esp\\*\\*_00000903_* -> ") != std::string::npos);
        MapDocument back;
        CHECK(ReadMapDocument((temp / L"actors_doc.csv").wstring(), &back, &err) && back.rows.size() == 4);
        // A dependent overriding the NPC_.
        Bytes dtes4 = Join({Sub("HEDR", Hedr(1.71f, 1, 0x800)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0)), Sub("MAST", Str("Test.esp")),
                            Sub("DATA", Bytes(8, 0)), Sub("INTV", Bytes{1, 0, 0, 0})});
        Fixture d(Join({Rec("TES4", 0, 0, dtes4), Group(Label("NPC_"), 0, Rec("NPC_", 0, 0x01000900, Sub("EDID", Str("Npc"))))}), "Dep.esp");
        r = d.ed->Apply(Op(MapOp(temp / L"actors.csv").c_str()));
        CHECK(r.ok && r.filesToRename.size() == 2 && HasText(r.warnings, "FaceGen or voice files"));
    }
    // L1: accepted injections at 0xFFF down; the result and the document say how many IDs the next object ID has left.
    {
        WriteText(temp / L"accepted.csv", "# plugin: Test.esp\nold_id,new_id,type,editor_id,how\n000900,000800,,,test\n000901,000801,,,test\n"
                                          "000950,000950,,,unchanged\n000ABC,000FFF,WEAP,Mine,injected by Dep.esp; accepted by the user\n");
        Fixture f(MapTarget());
        OpResult r = f.ed->Apply(Op(MapOp(temp / L"accepted.csv").c_str()));
        // The next object ID is past the kept 0x950 (integration-7: was 0x802, 2045 IDs left).
        CHECK(r.ok && HasText(r.warnings, "1710 object ID(s) remain between the next object ID 000951 and the accepted injections at 000FFF"));
        CHECK(r.mapApplied && r.mapApplied->source.nextObjectId == 0x951);
        if (r.mapApplied) {
            CHECK(WriteMapDocument((temp / L"accepted_doc").wstring(), r.mapApplied->source, &err));
            for (const wchar_t* ext : {L"accepted_doc.json", L"accepted_doc.csv"}) {
                MapDocument back;
                CHECK(ReadMapDocument((temp / ext).wstring(), &back, &err) && back.nextObjectId == 0x951);
            }
            std::ifstream a(temp / L"accepted_doc.json", std::ios::binary);
            std::string json((std::istreambuf_iterator<char>(a)), std::istreambuf_iterator<char>());
            CHECK(json.find("\"ids_before_accepted_injections\":1710") != std::string::npos);
        }
    }
    // M8: a dependent checks the user's copy of the target (target_file, else the data folder's).
    {
        Bytes dep = MapDependent(Rec("WEAP", 0, 0x02000800, Weap("Mine", {0x01000901})));
        WriteBytes(temp / L"Test.esp", MapTarget());  // the uncompacted copy
        // The compacted copy: the map applied to it.
        Fixture c(MapTarget());
        CHECK(c.ed->Apply(Op(MapOp(typed).c_str())).ok);
        std::filesystem::create_directories(temp / L"compacted");
        WriteBytes(temp / L"compacted" / L"Test.esp", c.Out());
        auto withTarget = [&](const std::filesystem::path& file, const char* more = "") {
            return MapOp(typed, (R"(,"target_file":")" + JsonPath(file) + "\"" + more).c_str());
        };
        Fixture a(dep, "Dep.esp");
        OpResult r = a.ed->Apply(Op(withTarget(temp / L"Test.esp").c_str()));
        CHECK(!r.ok && r.code == "target_mismatch" && r.message.find("000800 should be WEAP W, nothing is there") != std::string::npos);
        r = a.ed->Apply(Op(withTarget(temp / L"Test.esp", R"(,"force-identity":true)").c_str()));
        CHECK(r.ok && HasText(r.warnings, "is not the compacted copy"));
        Fixture b(dep, "Dep.esp");
        CHECK(b.ed->Apply(Op(withTarget(temp / L"compacted" / L"Test.esp").c_str())).ok);
        // By CRC32: the map's original copy is named as such.
        FileIdentity orig, comp;
        CHECK(IdentityOf((temp / L"Test.esp").wstring(), &orig) && IdentityOf((temp / L"compacted" / L"Test.esp").wstring(), &comp));
        MapDocument ids = typedDoc;
        ids.original = orig;
        ids.compacted = comp;
        CHECK(WriteMapDocument((temp / L"ids.json").wstring(), ids, &err));
        Fixture d(dep, "Dep.esp");
        r = d.ed->Apply(Op((R"({"op":"apply-map","map":")" + JsonPath(temp / L"ids.json") + R"(","target_file":")" + JsonPath(temp / L"Test.esp") + "\"}").c_str()));
        CHECK(!r.ok && r.code == "target_mismatch" && r.message.find("not renumbered yet") != std::string::npos);
        // The data folder serves when no target_file is given.
        Fixture e(dep, "Dep.esp");
        e.ed->SetDataFolder(temp.wstring());
        r = e.ed->Apply(Op(MapOp(typed).c_str()));
        CHECK(!r.ok && r.code == "target_mismatch");
        Fixture g(dep, "Dep.esp");
        g.ed->SetDataFolder((temp / L"compacted").wstring());
        CHECK(g.ed->Apply(Op(MapOp(typed).c_str())).ok);
        // A data folder without it: a warning.
        Fixture h(dep, "Dep.esp");
        h.ed->SetDataFolder((temp / L"nowhere").wstring());
        r = h.ed->Apply(Op(MapOp(typed).c_str()));
        CHECK(r.ok && HasText(r.warnings, "not in the data folder"));
    }
    // SameRenumbering: unchanged rows and types don't count; another new ID does.
    {
        MapDocument a = typedDoc, b = typedDoc;
        b.rows.push_back({0x960, 0x960, true, "KYWD", "", "unchanged"});
        b.rows[0].type.clear();
        CHECK(SameRenumbering(a, b));
        b.rows[0].newId = 0x810;
        CHECK(!SameRenumbering(a, b));
    }
    std::filesystem::remove_all(temp, ec);
}

// The skqe-w command: --dependents and the map document, on scratch files.
std::string RunSkqeedit(const std::wstring& args) {
    const std::filesystem::path p = ToolPath(L"skqe-w");
    if (!skqe::platform::Exists(p)) return {};
    static std::atomic<unsigned> counter{0};
    const std::filesystem::path outFile = TestTemp() / (L"run_" + std::to_wstring(++counter) + L".out");
    const std::filesystem::path errFile = TestTemp() / (L"run_" + std::to_wstring(counter) + L".err");  // (stderr is not returned)
    skqe::platform::RunCommandLineIO(L"\"" + p.wstring() + L"\" " + args, {}, outFile, errFile, 600000);
    Bytes o = ReadBytes(outFile.wstring());
    std::error_code ec;
    std::filesystem::remove(outFile, ec);
    std::filesystem::remove(errFile, ec);
    return std::string(o.begin(), o.end());
}

Value RunJson(const std::wstring& args) {
    Value v;
    std::string err;
    std::string out = RunSkqeedit(args);
    if (!ParseJson(out, &v, &err)) {
        printf("  skqe-w %ls: not JSON: %s\n", PW(args), PW(out.substr(0, 300)));
        return Value::Map();
    }
    return v;
}

bool OkOf(const Value& v) {
    const Value* ok = v.Find("ok");
    return ok && ok->kind() == Value::Kind::Bool && ok->AsBool();
}

std::string StrAt(const Value& v, const char* key) {
    const Value* x = v.Find(key);
    return x && x->IsString() ? x->AsString() : std::string();
}

std::wstring Q(const std::filesystem::path& p) { return L"\"" + p.wstring() + L"\""; }

size_t FilesIn(const std::filesystem::path& dir) {
    std::error_code ec;
    if (!std::filesystem::exists(dir, ec)) return 0;
    size_t n = 0;
    for (auto it = std::filesystem::recursive_directory_iterator(dir, ec); it != std::filesystem::recursive_directory_iterator(); it.increment(ec))
        n += it->is_regular_file(ec);
    return n;
}

void TestApplyMapCli() {
    auto temp = TestTemp() / L"skqeedit_applymap_cli";
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
    auto data = temp / L"Data";
    std::filesystem::create_directories(data);
    const auto map = temp / L"map.csv";
    WriteText(map, "# plugin: Test.esp\nold_id,new_id,type,editor_id,how\n000900,000800,WEAP,W,test\n000901,000801,KYWD,K,test\n000950,000950,KYWD,Keep,unchanged\n");
    WriteBytes(data / L"Test.esp", MapTarget());
    WriteBytes(data / L"Dep.esp", MapDependent(Join({Rec("WEAP", 0, 0x01000900, Weap("W", {0x01000901})), Rec("WEAP", 0, 0x02000800, Weap("Mine", {0x01000901, 0x01000950}))})));
    WriteBytes(data / L"Compacted.esp", MapDependent(Rec("WEAP", 0, 0x01000800, Weap("W", {0x01000801}))));
    WriteText(temp / L"plugins.txt", "*Test.esp\n*Dep.esp\n*Compacted.esp\n");
    WriteText(temp / L"plugins_missing.txt", "*Test.esp\n*Dep.esp\n*Compacted.esp\n*Missing.esp\n");
    if (RunSkqeedit(L"help").empty()) {
        printf("FAILED: skqe-w.exe not found next to the tests\n");
        ++g_failed;
        return;
    }
    auto deps = [&](const std::filesystem::path& plugin, const std::filesystem::path& out, const wchar_t* lo, const wchar_t* more) {
        return L"apply-map " + Q(plugin) + L" --map " + Q(map) + L" --dependents --load-order " + Q(temp / lo) + L" --data " + Q(data) + L" --out " + Q(out) + L" " + more;
    };
    // H2: --dependents on a dependent is refused; nothing written.
    {
        auto out = temp / L"out_h2";
        Value v = RunJson(deps(data / L"Dep.esp", out / L"Dep.esp", L"plugins.txt", L""));
        CHECK(!OkOf(v) && StrAt(v, "code") == "not_the_map_plugin");
        CHECK(FilesIn(out) == 0);
    }
    // M4: a plugin of the load order missing from --data refuses it unless --allow-missing.
    {
        auto out = temp / L"out_m4";
        Value v = RunJson(deps(data / L"Test.esp", out / L"Test.esp", L"plugins_missing.txt", L""));
        CHECK(!OkOf(v) && StrAt(v, "code") == "plugins_missing");
        const Value* m = v.Find("missing_plugins");
        CHECK(m && m->kind() == Value::Kind::List && m->Items().size() == 1 && m->Items()[0].AsString() == "Missing.esp");
        CHECK(FilesIn(out) == 0);
        v = RunJson(deps(data / L"Test.esp", out / L"Test.esp", L"plugins_missing.txt", L"--allow-missing"));
        CHECK(OkOf(v) && v.Find("missing_plugins") != nullptr);
        CHECK(std::filesystem::exists(out / L"Test.esp") && std::filesystem::exists(out / L"Dep.esp"));
    }
    // The full run: Dep.esp updated (against the target just written), Compacted.esp reported as made for a compacted
    // copy and left alone, in the result and the map document.
    {
        auto out = temp / L"out_full";
        Value v = RunJson(deps(data / L"Test.esp", out / L"Test.esp", L"plugins.txt", L""));
        CHECK(OkOf(v));
        const Value* an = v.Find("anomalous_patches");
        CHECK(an && an->kind() == Value::Kind::List && an->Items().size() == 1 && StrAt(an->Items()[0], "plugin") == "Compacted.esp" &&
              StrAt(an->Items()[0], "code") == "made_for_compacted_copy");
        CHECK(std::filesystem::exists(out / L"Dep.esp") && !std::filesystem::exists(out / L"Compacted.esp"));
        MapDocument doc;
        std::string err;
        CHECK(ReadMapDocument((out / L"skqe-ESLification" / L"Test.esp.json").wstring(), &doc, &err));
        CHECK(doc.dependents.size() == 1 && doc.anomalous.size() == 1 && doc.anomalous[0].status.find("made for a compacted copy") != std::string::npos);
        CHECK(doc.compacted.known && doc.nextObjectId == 0x951);  // past the kept 0x950 (integration-7: was 0x802)
        // The updated Dep.esp now fits the compacted Test.esp: checked with --target-file, and with --data.
        v = RunJson(L"apply-map " + Q(data / L"Dep.esp") + L" --map " + Q(out / L"skqe-ESLification" / L"Test.esp.json") + L" --target-file " +
                    Q(out / L"Test.esp") + L" --out " + Q(temp / L"out_tf" / L"Dep.esp") + L" --no-map-doc");
        CHECK(OkOf(v));
        v = RunJson(L"apply-map " + Q(data / L"Dep.esp") + L" --map " + Q(map) + L" --data " + Q(data) + L" --dry-run");
        CHECK(!OkOf(v));
        const Value* res = v.Find("results");
        CHECK(res && res->kind() == Value::Kind::List && !res->Items().empty() && StrAt(res->Items()[0], "code") == "target_mismatch");
    }
    // H3: an output that exists (no --overwrite) is found before anything is written.
    {
        auto out = temp / L"out_h3";
        std::filesystem::create_directories(out);
        WriteText(out / L"Dep.esp", "older run");
        Value v = RunJson(deps(data / L"Test.esp", out / L"Test.esp", L"plugins.txt", L""));
        CHECK(!OkOf(v) && StrAt(v, "code") == "cannot_write");
        CHECK(FilesIn(out) == 1 && !std::filesystem::exists(out / L"Test.esp") && !std::filesystem::exists(out / L"skqe-ESLification"));
        // An output over an input (the Data folder as --out, with --overwrite): refused the same way.
        v = RunJson(deps(data / L"Test.esp", data / L"Test.esp", L"plugins.txt", L"--overwrite"));
        CHECK(!OkOf(v) && StrAt(v, "code") == "cannot_write");
        CHECK(FilesIn(data) == 3);
    }
    // M3: a dependent's section is never added to the document of another map of the same plugin.
    {
        auto out = temp / L"out_m3";
        Value v = RunJson(L"apply-map " + Q(data / L"Dep.esp") + L" --map " + Q(map) + L" --out " + Q(out / L"Dep.esp"));
        CHECK(OkOf(v));
        auto docPath = out / L"skqe-ESLification" / L"Test.esp.json";
        Bytes before = ReadBytes(docPath);
        CHECK(!before.empty());
        WriteText(temp / L"mapB.csv", "# plugin: Test.esp\nold_id,new_id,type,editor_id,how\n000900,000900,WEAP,W,unchanged\n000901,000A01,KYWD,K,test\n000950,000950,KYWD,Keep,unchanged\n");
        v = RunJson(L"apply-map " + Q(data / L"Dep.esp") + L" --map " + Q(temp / L"mapB.csv") + L" --out " + Q(out / L"Dep.esp") + L" --overwrite");
        CHECK(!OkOf(v) && StrAt(v, "save_error").find("another map of Test.esp") != std::string::npos);
        CHECK(Same(ReadBytes(docPath), before));
        // The same map again: reused.
        v = RunJson(L"apply-map " + Q(data / L"Dep.esp") + L" --map " + Q(map) + L" --out " + Q(out / L"Dep.esp") + L" --overwrite");
        CHECK(OkOf(v));
    }
    std::filesystem::remove_all(temp, ec);
}

// A plugin Test.esp, HEDR 1.70, master Skyrim.esm, with these records in one KYWD group.
Bytes KywdTarget(std::initializer_list<std::pair<uint32_t, const char*>> recs) {
    Bytes body;
    for (const auto& [id, edid] : recs) body = Join({body, Rec("KYWD", 0, id, Join({Sub("EDID", Str(edid)), Sub("CNAM", Bytes{0, 0, 0, 0})}))});
    Bytes tes4 = Join({Sub("HEDR", Hedr(1.70f, static_cast<uint32_t>(recs.size() + 1), 0x6000)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0)),
                       Sub("INTV", Bytes{1, 0, 0, 0})});
    return Join({Rec("TES4", 0, 0, tes4), Group(Label("KYWD"), 0, body)});
}

// Area E follow-ups: editor IDs in map documents (UTF-8), duplicate FormIDs, injected records named with the record
// the map puts on their ID, and an edited compacted copy of the target.
void TestEslFixes2() {
    auto temp = TestTemp() / L"skqeedit_eslfixes2";
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
    std::filesystem::create_directories(temp);
    std::string err;
    // B2: an editor ID with a Windows-1252 byte (0xE9) is UTF-8 in the map and in its documents (JSON and CSV), and an
    // older document holding the raw byte reads as UTF-8 too.
    {
        Fixture f(KywdTarget({{0x01005000, "Caf\xE9"}, {0x01005001, "Plain"}}));
        OpResult r = f.ed->Apply(Op(R"({"op":"compact-light"})"));
        CHECK(r.ok && r.mapApplied);
        if (r.mapApplied) {
            const auto& rows = r.mapApplied->source.rows;
            CHECK(rows.size() == 2 && rows[0].editorId == "Caf\xC3\xA9");
            CHECK(WriteMapDocument((temp / L"utf8").wstring(), r.mapApplied->source, &err));
            for (const wchar_t* ext : {L"utf8.json", L"utf8.csv"}) {
                Bytes b = ReadBytes(temp / ext);
                CHECK(!b.empty() && IsValidUtf8(b.data(), b.size()));
                std::string s(b.begin(), b.end());
                CHECK(s.find("Caf\xC3\xA9") != std::string::npos);
                MapDocument back;
                CHECK(ReadMapDocument((temp / ext).wstring(), &back, &err) && back.rows.size() == 2 && back.rows[0].editorId == "Caf\xC3\xA9");
            }
        }
        WriteText(temp / L"raw.csv", "# plugin: Test.esp\nold_id,new_id,type,editor_id,how\n005000,000800,KYWD,Caf\xE9,test\n");
        MapDocument raw;
        CHECK(ReadMapDocument((temp / L"raw.csv").wstring(), &raw, &err) && raw.rows.size() == 1 && raw.rows[0].editorId == "Caf\xC3\xA9");
    }
    // B7: two records with one FormID: compact-light and apply-map refuse the plugin, nothing changes.
    {
        Bytes in = KywdTarget({{0x01005000, "A"}, {0x01005000, "B"}, {0x01005001, "C"}});
        Fixture f(in);
        OpResult r = f.ed->Apply(Op(R"({"op":"compact-light"})"));
        CHECK(!r.ok && r.code == "duplicate_formids" && r.message.find("005000") != std::string::npos);
        CHECK(Same(f.Out(), in));
        WriteText(temp / L"dup.csv", "# plugin: Test.esp\nold_id,new_id\n005000,000800\n005001,000801\n");
        Fixture g(in);
        r = g.ed->Apply(Op(MapOp(temp / L"dup.csv").c_str()));
        CHECK(!r.ok && r.code == "duplicate_formids");
        CHECK(Same(g.Out(), in));
    }
    // B5: an injected record on an ID the map gives another record is named with that record.
    {
        WriteText(temp / L"inj.csv", "# plugin: Test.esp\nold_id,new_id,type,editor_id,how\n005000,000800,KYWD,R5000,test\n");
        Bytes tes4 = Join({Sub("HEDR", Hedr(1.71f, 2, 0x801)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0)), Sub("MAST", Str("Test.esp")),
                           Sub("DATA", Bytes(8, 0)), Sub("INTV", Bytes{1, 0, 0, 0})});
        Bytes dep = Join({Rec("TES4", 0, 0, tes4), Group(Label("KYWD"), 0, Rec("KYWD", 0, 0x01000800, Join({Sub("EDID", Str("Inj800")), Sub("CNAM", Bytes{0, 0, 0, 0})})))});
        Fixture f(dep, "Dep.esp");
        OpResult r = f.ed->Apply(Op(MapOp(temp / L"inj.csv").c_str()));
        CHECK(!r.ok && r.code == "injected_records");
        CHECK(r.possibleMisses.size() == 1 && r.possibleMisses[0].find("Inj800") != std::string::npos &&
              r.possibleMisses[0].find("KYWD R5000") != std::string::npos && r.possibleMisses[0].find("005000") != std::string::npos);
        CHECK(r.message.find("000800") != std::string::npos && r.message.find("R5000") != std::string::npos);
    }
    // B6: the user's target is not the compacted copy by CRC32 but holds every renumbered record at its new ID (an
    // edited compacted copy: a record added): applied, with a warning that names the difference.
    {
        WriteText(temp / L"tm.json",
                  R"({"plugin":"Test.esp","original":{"crc32":"11111111"},"compacted":{"crc32":"22222222"},"map":[)"
                  R"({"old_id":"005000","new_id":"000800","type":"KYWD","editor_id":"A"},{"old_id":"005001","new_id":"000801","type":"KYWD","editor_id":"B"}]})");
        WriteBytes(temp / L"Test.esp", KywdTarget({{0x01000800, "A"}, {0x01000801, "B"}, {0x01000900, "Extra"}}));
        Bytes tes4 = Join({Sub("HEDR", Hedr(1.71f, 2, 0x801)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0)), Sub("MAST", Str("Test.esp")),
                           Sub("DATA", Bytes(8, 0)), Sub("INTV", Bytes{1, 0, 0, 0})});
        Bytes dep = Join({Rec("TES4", 0, 0, tes4), Group(Label("WEAP"), 0, Rec("WEAP", 0, 0x02000800, Weap("Mine", {0x01005000})))});
        Fixture f(dep, "Dep.esp");
        OpResult r = f.ed->Apply(Op(MapOp(temp / L"tm.json", (R"(,"target_file":")" + JsonPath(temp / L"Test.esp") + "\"").c_str()).c_str()));
        CHECK(r.ok);
        CHECK(HasText(r.warnings, "not the compacted copy") && HasText(r.warnings, "000900"));
    }
    std::filesystem::remove_all(temp, ec);
}

// Area E follow-ups through skqe-w.exe: compact-light --dependents with --force-possible reaches the dependents (no
// torn pair), --force alone writes nothing; --accept-injections finds the injections the same run reports.
void TestEslFixes2Cli() {
    auto temp = TestTemp() / L"skqeedit_eslfixes2_cli";
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
    auto data = temp / L"Data";
    std::filesystem::create_directories(data);
    WriteBytes(data / L"Test.esp", KywdTarget({{0x01005000, "K"}}));
    // B3: Dep.esp points at 005000 from a keyword and from a value the catalog marks no FormID (a stray ZZZZ).
    WriteBytes(data / L"Dep.esp", MapDependent(Rec("WEAP", 0, 0x02000800, Weap("Mine", {0x01005000}, Sub("ZZZZ", Bytes{0x00, 0x50, 0x00, 0x01})))));
    WriteText(temp / L"lo_b3.txt", "*Test.esp\n*Dep.esp\n");
    auto run = [&](const wchar_t* lo, const std::filesystem::path& out, const wchar_t* more) {
        return RunJson(L"compact-light " + Q(data / L"Test.esp") + L" --dependents --load-order " + Q(temp / lo) + L" --data " + Q(data) + L" --out " +
                       Q(out / L"Test.esp") + L" " + more);
    };
    {
        Value v = run(L"lo_b3.txt", temp / L"out_b3_force", L"--force");
        CHECK(!OkOf(v));
        CHECK(FilesIn(temp / L"out_b3_force") == 0);
        v = run(L"lo_b3.txt", temp / L"out_b3_possible", L"--force-possible");
        CHECK(OkOf(v));
        CHECK(std::filesystem::exists(temp / L"out_b3_possible" / L"Test.esp") && std::filesystem::exists(temp / L"out_b3_possible" / L"Dep.esp"));
    }
    // B4: Inj.esp injects Test.esp:000800 with the type and editor ID of the record compact-light puts there.
    std::filesystem::remove(data / L"Dep.esp");
    {
        Bytes tes4 = Join({Sub("HEDR", Hedr(1.71f, 2, 0x801)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0)), Sub("MAST", Str("Test.esp")),
                           Sub("DATA", Bytes(8, 0)), Sub("INTV", Bytes{1, 0, 0, 0})});
        WriteBytes(data / L"Inj.esp",
                   Join({Rec("TES4", 0, 0, tes4), Group(Label("KYWD"), 0, Rec("KYWD", 0, 0x01000800, Join({Sub("EDID", Str("K")), Sub("CNAM", Bytes{0, 0, 0, 0})})))}));
        WriteText(temp / L"lo_b4.txt", "*Test.esp\n*Inj.esp\n");
        Value v = run(L"lo_b4.txt", temp / L"out_b4_plain", L"");
        CHECK(OkOf(v));
        const Value* an = v.Find("anomalous_patches");
        CHECK(an && an->kind() == Value::Kind::List && an->Items().size() == 1 && StrAt(an->Items()[0], "plugin") == "Inj.esp");
        v = run(L"lo_b4.txt", temp / L"out_b4_accept", L"--accept-injections Inj.esp");
        CHECK(OkOf(v));
        const Value* acc = v.Find("accepted_injections");
        CHECK(acc && acc->kind() == Value::Kind::List && acc->Items().size() == 1 && StrAt(acc->Items()[0], "old_id") == "000800" &&
              StrAt(acc->Items()[0], "new_id") == "000FFF");
        CHECK(std::filesystem::exists(temp / L"out_b4_accept" / L"Inj.esp"));
    }
    std::filesystem::remove_all(temp, ec);
}

// renumber: own records into the window [start, start + N - 1]; in-window records keep their IDs, the rest take the
// free IDs from start upward, lowest old ID first. HEDR 1.70 (or no masters): records below 0x800 are left alone.
void TestRenumber() {
    auto plugin = [](float version, uint32_t tes4Flags = 0, uint32_t next = 0x5002) {
        Bytes body;
        for (uint32_t id : {0x01000002u, 0x01005000u, 0x01005001u, 0x01000900u})
            body = Join({body, Rec("KYWD", 0, id, Join({Sub("EDID", Str("K")), Sub("CNAM", Bytes{0, 0, 0, 0})}))});
        Bytes w = Weap("W", {0x01005001});
        Bytes tes4 = Join({Sub("HEDR", Hedr(version, 6, next)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0)), Sub("INTV", Bytes{1, 0, 0, 0})});
        return Join({Rec("TES4", tes4Flags, 0, tes4), Group(Label("KYWD"), 0, body), Group(Label("WEAP"), 0, Rec("WEAP", 0, 0x01005002, w))});
    };
    auto newOf = [](const OpResult& r, uint32_t old) -> int64_t {
        if (!r.mapApplied) return -1;
        for (const auto& row : r.mapApplied->source.rows)
            if (row.oldId == old) return row.newId;
        return -1;
    };
    auto nextId = [](Fixture& f) {
        Bytes out = f.Out();
        std::string err;
        auto p = Plugin::FromMemory(out.data(), out.size(), "Test.esp", g_catalog, &err);
        return p ? static_cast<int64_t>(p->info().nextObjectId) : -1;
    };
    // HEDR 1.71 with a master: every record counts (N = 5), window 0x900-0x904; 0x900 stays.
    {
        Fixture f(plugin(1.71f));
        OpResult r = f.ed->Apply(Op(R"({"op":"renumber","start":"000900"})"));
        CHECK(r.ok);
        CHECK(newOf(r, 0x900) == 0x900 && newOf(r, 0x002) == 0x901 && newOf(r, 0x5000) == 0x902 && newOf(r, 0x5001) == 0x903 && newOf(r, 0x5002) == 0x904);
        CHECK(r.mapApplied && r.mapApplied->source.mapSource == "skqe-w renumber");
        CHECK(nextId(f) == 0x905);
        bool saw = false;
        std::string err;
        Bytes out = f.Out();
        auto p = Plugin::FromMemory(out.data(), out.size(), "Test.esp", g_catalog, &err);
        if (p)
            if (const Record* w = p->Find(0x01000904))
                for (const auto& fd : p->Fields(*w))
                    if (fd.sig == "KWDA") saw = ListJson(fd.value).find("Test.esp:000903") != std::string::npos;
        CHECK(saw);  // references follow
    }
    // HEDR 1.70: 0x002 is below the floor, left alone and not counted (N = 4, window 0x900-0x903).
    {
        Fixture f(plugin(1.70f));
        OpResult r = f.ed->Apply(Op(R"({"op":"renumber","start":"000900"})"));
        CHECK(r.ok && newOf(r, 0x002) == 0x002 && newOf(r, 0x900) == 0x900 && newOf(r, 0x5000) == 0x901 && newOf(r, 0x5002) == 0x903);
        // a start below the floor is refused
        Fixture g(plugin(1.70f));
        r = g.ed->Apply(Op(R"({"op":"renumber","start":"000005"})"));
        CHECK(!r.ok && r.code == "bad_op");
    }
    // Past 0xFFF, up to the last object ID exactly; one more is refused. The next object ID stays at FFFFFF (the
    // add-record rule: no wrapping back to 0x800), so the next add-record is refused id_exhausted.
    {
        Fixture f(plugin(1.71f));
        OpResult r = f.ed->Apply(Op(R"({"op":"renumber","start":"010000"})"));
        CHECK(r.ok && newOf(r, 0x002) == 0x10000 && newOf(r, 0x900) == 0x10001 && newOf(r, 0x5002) == 0x10004);
        Fixture g(plugin(1.71f));
        r = g.ed->Apply(Op(R"({"op":"renumber","start":"FFFFFB"})"));
        CHECK(r.ok && newOf(r, 0x002) == 0xFFFFFB && newOf(r, 0x5002) == 0xFFFFFF);
        CHECK(nextId(g) == 0xFFFFFF);
        r = g.ed->Apply(Op(R"({"op":"add-record","type":"KYWD","edid":"After"})"));
        CHECK(!r.ok && r.code == "id_exhausted");
        // The high byte of the next object ID is kept as found (the Bethesda masters store FF there).
        Fixture hi(plugin(1.71f, 0, 0xFF005002));
        r = hi.ed->Apply(Op(R"({"op":"renumber","start":"000900"})"));
        CHECK(r.ok && nextId(hi) == 0xFF000905);
        Fixture h(plugin(1.71f));
        r = h.ed->Apply(Op(R"({"op":"renumber","start":"FFFFFC"})"));
        CHECK(!r.ok && r.code == "too_many_records");
        // a light plugin holds 0x000-0xFFF only
        Fixture l(plugin(1.71f, 0x200));
        r = l.ed->Apply(Op(R"({"op":"renumber","start":"000FFD"})"));
        CHECK(!r.ok && r.code == "too_many_records" && r.message.find("light") != std::string::npos);
        Fixture l2(plugin(1.71f, 0x200));
        CHECK(l2.ed->Apply(Op(R"({"op":"renumber","start":"000A00"})")).ok);
    }
    // A record at start + N stays: 0x900, 0x905, 0x4000, 0x5000, 0x6000 from 0x900 (N = 5): 0x905 kept.
    {
        Bytes body;
        for (uint32_t id : {0x01006000u, 0x01005000u, 0x01004000u, 0x01000905u, 0x01000900u})
            body = Join({body, Rec("KYWD", 0, id, Join({Sub("EDID", Str("K")), Sub("CNAM", Bytes{0, 0, 0, 0})}))});
        Bytes tes4 = Join({Sub("HEDR", Hedr(1.70f, 6, 0x6001)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0))});
        Fixture f(Join({Rec("TES4", 0, 0, tes4), Group(Label("KYWD"), 0, body)}));
        OpResult r = f.ed->Apply(Op(R"({"op":"renumber","start":"000900"})"));
        CHECK(r.ok && newOf(r, 0x900) == 0x900 && newOf(r, 0x905) == 0x905 && newOf(r, 0x4000) == 0x901 && newOf(r, 0x5000) == 0x902 &&
              newOf(r, 0x6000) == 0x903);
    }
    // Reserved IDs widen the window and are not given out.
    {
        Fixture f(plugin(1.71f));
        OpResult r = f.ed->Apply(Op(R"({"op":"renumber","start":"000900","reserve":["000901"]})"));
        CHECK(r.ok && newOf(r, 0x900) == 0x900 && newOf(r, 0x002) == 0x902 && newOf(r, 0x5002) == 0x905);
        Fixture g(plugin(1.71f));
        r = g.ed->Apply(Op(R"({"op":"renumber","start":"000900","reserve":["000900"]})"));
        CHECK(!r.ok && r.code == "reserved_id");
        Fixture h(plugin(1.71f));
        r = h.ed->Apply(Op(R"({"op":"renumber"})"));
        CHECK(!r.ok && r.code == "bad_op");
    }
}

// skqe-w list-dependents, the dependents listed by a renumbering without --dependents, renumber --dependents.
void TestDependentsCli() {
    auto temp = TestTemp() / L"skqeedit_dependents_cli";
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
    auto data = temp / L"Data";
    std::filesystem::create_directories(data);
    WriteBytes(data / L"Test.esp", KywdTarget({{0x01005000, "K"}, {0x01005001, "L"}}));
    // Dep.esp: an override of 005000, a weapon pointing at 005001, an injected 000900. Other.esp: no master Test.esp.
    Bytes dtes4 = Join({Sub("HEDR", Hedr(1.71f, 4, 0x801)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0)), Sub("MAST", Str("Test.esp")),
                        Sub("DATA", Bytes(8, 0)), Sub("INTV", Bytes{1, 0, 0, 0})});
    Bytes kw = Join({Sub("EDID", Str("K")), Sub("CNAM", Bytes{1, 0, 0, 0})});
    WriteBytes(data / L"Dep.esp", Join({Rec("TES4", 0, 0, dtes4), Group(Label("KYWD"), 0, Rec("KYWD", 0, 0x01005000, kw)),
                                        Group(Label("WEAP"), 0, Rec("WEAP", 0, 0x02000800, Weap("Mine", {0x01005001})))}));
    WriteBytes(data / L"Clean.esp", Join({Rec("TES4", 0, 0, dtes4), Group(Label("KYWD"), 0, Rec("KYWD", 0, 0x01005001, kw))}));
    WriteBytes(data / L"Other.esp", KywdTarget({{0x01000800, "O"}}));
    WriteText(temp / L"plugins.txt", "*Test.esp\n*Other.esp\n*Dep.esp\n*Clean.esp\n");
    {
        Value v = RunJson(L"list-dependents " + Q(data / L"Test.esp") + L" --load-order " + Q(temp / L"plugins.txt"));
        CHECK(OkOf(v));
        const Value* d = v.Find("dependents");
        CHECK(d && d->kind() == Value::Kind::List && d->Items().size() == 2);
        if (d && d->Items().size() == 2) {
            CHECK(StrAt(d->Items()[0], "plugin") == "Dep.esp" && StrAt(d->Items()[1], "plugin") == "Clean.esp");
            const Value* o = d->Items()[0].Find("overrides");
            CHECK(o && o->AsInt() == 1);
        }
    }
    // compact-light with --load-order and --data but no --dependents: the dependents are listed as not updated.
    {
        Value v = RunJson(L"compact-light " + Q(data / L"Test.esp") + L" --load-order " + Q(temp / L"plugins.txt") + L" --data " + Q(data) + L" --out " +
                          Q(temp / L"out_g1" / L"Test.esp"));
        CHECK(OkOf(v));
        const Value* d = v.Find("dependents_not_updated");
        CHECK(d && d->kind() == Value::Kind::List && d->Items().size() == 2 && StrAt(v, "dependents_note").find("not updated") != std::string::npos);
    }
    // renumber --dependents: Clean.esp follows the new IDs (Dep.esp is no dependent here: remove it first).
    std::filesystem::remove(data / L"Dep.esp");
    WriteText(temp / L"plugins2.txt", "*Test.esp\n*Other.esp\n*Clean.esp\n");
    {
        auto out = temp / L"out_ren";
        Value v = RunJson(L"renumber " + Q(data / L"Test.esp") + L" --start 010000 --dependents --load-order " + Q(temp / L"plugins2.txt") + L" --data " +
                          Q(data) + L" --out " + Q(out / L"Test.esp"));
        CHECK(OkOf(v) && v.Find("renumber") != nullptr);
        std::string err;
        Bytes b = ReadBytes(out / L"Clean.esp");
        auto p = Plugin::FromMemory(b.data(), b.size(), "Clean.esp", g_catalog, &err);
        CHECK(p && p->Find(0x01010001) != nullptr && p->Find(0x01005001) == nullptr);
        MapDocument doc;
        CHECK(ReadMapDocument((out / L"skqe-ESLification" / L"Test.esp.json").wstring(), &doc, &err) && doc.mapSource == "skqe-w renumber");
    }
    std::filesystem::remove_all(temp, ec);
}

void TestMasterOrder() {
    auto temp = TestTemp() / L"skqeedit_order";
    std::filesystem::create_directories(temp);
    WriteStub(temp / L"Skyrim.esm", 1, {});
    WriteStub(temp / L"Update.esm", 1, {"Skyrim.esm"});
    WriteStub(temp / L"Patch.esp", 1, {"Skyrim.esm", "Update.esm"});         // ESM-flagged .esp: masters group
    WriteStub(temp / L"Assets.esl", 0, {"Skyrim.esm"});                      // .esl: masters group, no flag needed
    WriteStub(temp / L"Child.esp", 0x200, {"Skyrim.esm"});                   // ESL flag only: not a master
    WriteStub(temp / L"Town.esp", 0, {"Skyrim.esm", "Update.esm", "Patch.esp", "Assets.esl"});
    WriteStub(temp / L"NeedsTown.esm", 1, {"Skyrim.esm", "Town.esp"});      // can't go anywhere below
    std::string dir = JsonPath(temp);

    // The target: Skyrim, Update, Child, Town; a weapon of its own with keywords from Skyrim and Town.
    Bytes weap = Join({Sub("EDID", Str("W")), Sub("KSIZ", Bytes{2, 0, 0, 0}),
                       Sub("KWDA", Bytes{0x18, 0xE7, 0x01, 0x00, 0x22, 0x08, 0x00, 0x03})});
    Bytes tes4 = Join({Sub("HEDR", Hedr(1.71f, 1, 0x801)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0)),
                       Sub("MAST", Str("Update.esm")), Sub("DATA", Bytes(8, 0)), Sub("MAST", Str("Child.esp")), Sub("DATA", Bytes(8, 0)),
                       Sub("MAST", Str("Town.esp")), Sub("DATA", Bytes(8, 0)), Sub("INTV", Bytes{1, 0, 0, 0})});
    Bytes in = Join({Rec("TES4", 0x200, 0, tes4), Group(Label("WEAP"), 0, Rec("WEAP", 0, 0x04000800, weap))});
    Fixture f(in);

    std::string op = R"({"op":"add-master","name":"Patch.esp","data":")" + dir + R"("})";
    OpResult r = f.ed->Apply(Op(op.c_str()));
    CHECK(r.ok);
    op = R"({"op":"add-master","name":"Assets.esl","data":")" + dir + R"("})";
    r = f.ed->Apply(Op(op.c_str()));
    CHECK(r.ok);
    Bytes out = f.Out();
    std::string err;
    auto p = Plugin::FromMemory(out.data(), out.size(), "Test.esp", g_catalog, &err);
    CHECK(p != nullptr);
    if (p) {
        std::vector<std::string> want{"Skyrim.esm", "Update.esm", "Patch.esp", "Assets.esl", "Child.esp", "Town.esp"};
        CHECK(p->masters() == want);
        // Its own weapon moved from index 04 to 06, Town's keyword from 03 to 05, Skyrim's stayed.
        const Record* rec = p->Find(0x06000800);
        CHECK(rec != nullptr);
        if (rec) {
            bool saw = false;
            for (const auto& fd : p->Fields(*rec)) {
                if (fd.sig == "KWDA") {
                    saw = true;
                    std::string list = ListJson(fd.value);
                    CHECK(list.find("Skyrim.esm:01E718") != std::string::npos);
                    CHECK(list.find("Town.esp:000822") != std::string::npos);
                }
            }
            CHECK(saw);
        }
    }

    // No valid place: it's in the masters group but depends on a plugin that isn't.
    op = R"({"op":"add-master","name":"NeedsTown.esm","data":")" + dir + R"("})";
    r = f.ed->Apply(Op(op.c_str()));
    CHECK(!r.ok && r.code == "master_order");
    // A master whose file isn't there, and no folder at all.
    op = R"({"op":"add-master","name":"Nowhere.esp","data":")" + dir + R"("})";
    r = f.ed->Apply(Op(op.c_str()));
    CHECK(!r.ok && r.code == "master_not_found");
    r = f.ed->Apply(Op(R"({"op":"add-master","name":"Nowhere.esp"})"));
    CHECK(!r.ok && r.code == "needs_data");
    // A non-master with no dependents goes last.
    WriteStub(temp / L"Last.esp", 0, {"Skyrim.esm"});
    op = R"({"op":"add-master","name":"Last.esp","data":")" + dir + R"("})";
    r = f.ed->Apply(Op(op.c_str()));
    CHECK(r.ok);
    CHECK(f.ed->masters().size() == 7 && f.ed->masters()[6] == "Last.esp");

    // With a load order, masters that don't depend on one another follow it, whatever order they're added in;
    // the rules still come first.
    {
        Bytes t = Join({Sub("HEDR", Hedr(1.71f, 0, 0x800)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0))});
        Fixture g(Rec("TES4", 0x200, 0, t));
        g.ed->SetLoadOrder({"Assets.esl", "Patch.esp", "Child.esp", "Last.esp"});
        for (const char* m : {"Last.esp", "Patch.esp", "Child.esp", "Assets.esl"}) {
            std::string o = std::string(R"({"op":"add-master","name":")") + m + R"(","data":")" + dir + R"("})";
            r = g.ed->Apply(Op(o.c_str()));
            CHECK(r.ok);
        }
        std::vector<std::string> want{"Skyrim.esm", "Assets.esl", "Patch.esp", "Child.esp", "Last.esp"};
        CHECK(g.ed->masters() == want);
        // A load order that contradicts the rules loses: Last.esp listed first still goes after the masters group.
        Fixture h(Rec("TES4", 0x200, 0, t));
        h.ed->SetLoadOrder({"Last.esp", "Assets.esl"});
        for (const char* m : {"Assets.esl", "Last.esp"}) {
            std::string o = std::string(R"({"op":"add-master","name":")") + m + R"(","data":")" + dir + R"("})";
            r = h.ed->Apply(Op(o.c_str()));
            CHECK(r.ok);
        }
        std::vector<std::string> want2{"Skyrim.esm", "Assets.esl", "Last.esp"};
        CHECK(h.ed->masters() == want2);
    }

    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
}

// Sort Masters: rules first, then the load order; FormIDs follow their masters.
void TestSortMasters() {
    auto temp = TestTemp() / L"skqeedit_sort";
    std::filesystem::create_directories(temp);
    WriteStub(temp / L"Skyrim.esm", 1, {});
    WriteStub(temp / L"Update.esm", 1, {"Skyrim.esm"});
    WriteStub(temp / L"Patch.esp", 1, {"Skyrim.esm", "Update.esm"});
    WriteStub(temp / L"Child.esp", 0x200, {"Skyrim.esm"});
    std::string dir = JsonPath(temp);
    // Out of order: Skyrim, Child.esp, Patch.esp, Update.esm; a weapon of its own pointing at Child (01) and Update (03).
    Bytes weap = Join({Sub("EDID", Str("W")), Sub("KSIZ", Bytes{2, 0, 0, 0}),
                       Sub("KWDA", Bytes{0x22, 0x08, 0x00, 0x01, 0x33, 0x08, 0x00, 0x03})});
    Bytes tes4 = Join({Sub("HEDR", Hedr(1.71f, 1, 0x801)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0)),
                       Sub("MAST", Str("Child.esp")), Sub("DATA", Bytes(8, 0)), Sub("MAST", Str("Patch.esp")), Sub("DATA", Bytes(8, 0)),
                       Sub("MAST", Str("Update.esm")), Sub("DATA", Bytes(8, 0)), Sub("INTV", Bytes{1, 0, 0, 0})});
    Fixture f(Join({Rec("TES4", 0x200, 0, tes4), Group(Label("WEAP"), 0, Rec("WEAP", 0, 0x04000800, weap))}));
    std::string op = R"({"op":"sort-masters","data":")" + dir + R"("})";
    OpResult r = f.ed->Apply(Op(op.c_str()));
    CHECK(r.ok);
    std::vector<std::string> want{"Skyrim.esm", "Update.esm", "Patch.esp", "Child.esp"};
    CHECK(f.ed->masters() == want);
    Bytes out = f.Out();
    std::string err;
    auto p = Plugin::FromMemory(out.data(), out.size(), "Test.esp", g_catalog, &err);
    CHECK(p != nullptr);
    if (p) {
        const Record* rec = p->Find(0x04000800);
        CHECK(rec != nullptr);
        if (rec)
            for (const auto& fd : p->Fields(*rec))
                if (fd.sig == "KWDA") {
                    std::string list = ListJson(fd.value);
                    CHECK(list.find("Child.esp:000822") != std::string::npos);
                    CHECK(list.find("Update.esm:000833") != std::string::npos);
                }
    }
    // Sorted already: nothing to do.
    r = f.ed->Apply(Op(op.c_str()));
    CHECK(r.ok && f.ed->masters() == want);
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
}

void TestCopyAsOverride() {
    // Source: Skyrim-like, no masters, with a REFR in a cell (compressed record included).
    Bytes cell = Join({Sub("EDID", Str("SrcCell")), Sub("DATA", Bytes{1, 0})});
    Bytes refr = Join({Sub("NAME", Bytes{0x00, 0x10, 0x00, 0x00}), Sub("DATA", Bytes(24, 0))});
    Bytes npcPlain = Join({Sub("EDID", Str("SrcNpc")), Sub("RNAM", Bytes{0x00, 0x10, 0x00, 0x00})});
    Bytes npcZ;
    CHECK(ZlibDeflate(npcPlain.data(), npcPlain.size(), &npcZ));
    Bytes npcBody;
    U32(&npcBody, static_cast<uint32_t>(npcPlain.size()));
    npcBody.insert(npcBody.end(), npcZ.begin(), npcZ.end());
    uint32_t cellId = 0x00002000;
    Bytes kids = Group(cellId, 6, Group(cellId, 9, Rec("REFR", 0, 0x00002001, refr)));
    Bytes srcBytes = Join({Rec("TES4", 1, 0, Join({Sub("HEDR", Hedr(0.94f, 7, 0x3000))})),
                           Group(Label("NPC_"), 0, Rec("NPC_", kFlagCompressed, 0x00002002, npcBody)),
                           Group(Label("CELL"), 0, Group(0, 2, Group(0, 3, Join({Rec("CELL", 0, cellId, cell), kids}))))});
    auto temp = TestTemp() / L"skqeedit_tests";
    std::filesystem::create_directories(temp);
    auto srcPath = temp / L"Skyrim.esm";
    {
        std::ofstream o(srcPath, std::ios::binary);
        o.write(reinterpret_cast<const char*>(srcBytes.data()), static_cast<std::streamsize>(srcBytes.size()));
    }
    WriteStub(temp / L"Update.esm", 1, {"Skyrim.esm"});
    std::string pathText;
    {
        std::string u = srcPath.u8string();
        for (char c : u) {
            pathText += c == '\\' ? '/' : c;
        }
    }

    // Target whose master 0 is the source: identical bytes, even compressed.
    Bytes targetTes4 = Join({Sub("HEDR", Hedr(1.71f, 0, 0x800)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0))});
    Fixture f(Rec("TES4", 0, 0, targetTes4));
    std::string op = R"({"op":"copy-as-override","from":")" + pathText + R"(","form":"Skyrim.esm:002002"})";
    OpResult r = f.ed->Apply(Op(op.c_str()));
    CHECK(r.ok);
    Bytes out = f.Out();
    CHECK(std::search(out.begin(), out.end(), npcBody.begin(), npcBody.end()) != out.end());
    // A reference brings its cell and the groups.
    op = R"({"op":"copy-as-override","from":")" + pathText + R"(","form":"Skyrim.esm:002001"})";
    r = f.ed->Apply(Op(op.c_str()));
    CHECK(r.ok);
    out = f.Out();
    std::string err;
    auto p = Plugin::FromMemory(out.data(), out.size(), "Test.esp", g_catalog, &err);
    CHECK(p != nullptr);
    if (p) {
        CHECK(p->Find(0x00002000) != nullptr);
        const Record* rec = p->Find(0x00002001);
        CHECK(rec != nullptr && rec->parent == 0x00002000);
        auto again = Document::FromMemory(out.data(), out.size(), "Test.esp", &err);
        CHECK(again != nullptr && again->CountForHedr() == p->info().numRecords);
    }
    r = f.ed->Apply(Op(op.c_str()));
    CHECK(!r.ok && r.code == "already_here");

    // A target that lists only Update.esm: Skyrim.esm is added before it (Update.esm depends on it), and the
    // FormIDs pointing at Update.esm move up one.
    Bytes t2 = Join({Sub("HEDR", Hedr(1.71f, 0, 0x800)), Sub("MAST", Str("Update.esm")), Sub("DATA", Bytes(8, 0))});
    Fixture g(Rec("TES4", 0, 0, t2));
    op = R"({"op":"copy-as-override","from":")" + pathText + R"(","form":"Skyrim.esm:002002"})";
    r = g.ed->Apply(Op(op.c_str()));
    CHECK(r.ok);
    out = g.Out();
    p = Plugin::FromMemory(out.data(), out.size(), "Test.esp", g_catalog, &err);
    CHECK(p != nullptr);
    if (p) {
        CHECK(p->masters().size() == 2 && p->masters()[0] == "Skyrim.esm" && p->masters()[1] == "Update.esm");
        const Record* rec = p->Find(0x00002002);
        CHECK(rec != nullptr);
        if (rec) {
            bool saw = false;
            for (const auto& fd : p->Fields(*rec)) {
                if (fd.sig == "RNAM") {
                    saw = true;
                    CHECK(fd.value.IsString() && fd.value.AsString() == "Skyrim.esm:001000");
                }
            }
            CHECK(saw);
        }
    }
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
}

void TestCopyConvertsText() {
    // A localized source, its strings beside it, a target that isn't localized.
    Bytes weap = Join({Sub("EDID", Str("S")), Sub("FULL", Bytes{9, 0, 0, 0}), Sub("DESC", Bytes{0, 0, 0, 0})});
    Bytes srcBytes = Join({Rec("TES4", 0x81, 0, Sub("HEDR", Hedr(1.71f, 2, 0x900))),
                           Group(Label("WEAP"), 0, Rec("WEAP", 0, 0x00000800, weap))});
    auto temp = TestTemp() / L"skqeedit_tests_text";
    std::filesystem::create_directories(temp / L"Strings");
    auto srcPath = temp / L"Loc.esm";
    {
        std::ofstream o(srcPath, std::ios::binary);
        o.write(reinterpret_cast<const char*>(srcBytes.data()), static_cast<std::streamsize>(srcBytes.size()));
    }
    Bytes table;
    U32(&table, 1);
    U32(&table, 6);
    U32(&table, 9);
    U32(&table, 0);
    Text(&table, "Hello", 6);
    {
        std::ofstream o(temp / L"Strings" / L"Loc_english.strings", std::ios::binary);
        o.write(reinterpret_cast<const char*>(table.data()), static_cast<std::streamsize>(table.size()));
    }
    std::string pathText;
    for (char c : srcPath.u8string()) pathText += c == '\\' ? '/' : c;
    Bytes t = Join({Sub("HEDR", Hedr(1.71f, 0, 0x800)), Sub("MAST", Str("Loc.esm")), Sub("DATA", Bytes(8, 0))});
    Fixture f(Rec("TES4", 0, 0, t));
    std::string op = R"({"op":"copy-as-override","from":")" + pathText + R"(","form":"Loc.esm:000800"})";
    OpResult r = f.ed->Apply(Op(op.c_str()));
    CHECK(r.ok);
    Bytes out = f.Out();
    std::string err;
    auto p = Plugin::FromMemory(out.data(), out.size(), "Test.esp", g_catalog, &err);
    CHECK(p != nullptr);
    if (p) {
        const Record* rec = p->Find(0x00000800);
        CHECK(rec != nullptr);
        if (rec) {
            std::string seen;
            for (const auto& fd : p->Fields(*rec)) {
                if (fd.sig == "FULL" && fd.value.IsString()) seen = fd.value.AsString();
            }
            CHECK(seen == "Hello");
        }
    }
    // An ID the strings don't hold is refused rather than guessed at.
    Bytes weap2 = Join({Sub("EDID", Str("S")), Sub("FULL", Bytes{8, 0, 0, 0})});
    f.ed.reset();  // it maps the source, which is about to be rewritten
    f.doc.reset();
    Bytes src2 = Join({Rec("TES4", 0x81, 0, Sub("HEDR", Hedr(1.71f, 2, 0x900))),
                       Group(Label("WEAP"), 0, Rec("WEAP", 0, 0x00000800, weap2))});
    {
        std::ofstream o(srcPath, std::ios::binary);
        o.write(reinterpret_cast<const char*>(src2.data()), static_cast<std::streamsize>(src2.size()));
    }
    Fixture g(Rec("TES4", 0, 0, t));
    r = g.ed->Apply(Op(op.c_str()));
    CHECK(!r.ok && r.code == "string_missing");
    g.ed.reset();
    g.doc.reset();
    f.ed.reset();
    f.doc.reset();
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
}

void TestDelete() {
    Bytes in = SamplePlugin();
    Fixture f(in);
    OpResult r = f.ed->Apply(Op(R"({"op":"delete-record","form":"Test.esp:000801"})"));
    CHECK(!r.ok && r.code == "has_children");
    // An override stays as a deleted header.
    r = f.ed->Apply(Op(R"({"op":"delete-record","form":"Skyrim.esm:000900"})"));
    CHECK(r.ok);
    Bytes out = f.Out();
    std::string err;
    auto p = Plugin::FromMemory(out.data(), out.size(), "Test.esp", g_catalog, &err);
    CHECK(p != nullptr);
    if (p) {
        const Record* rec = p->Find(0x00000900);
        CHECK(rec != nullptr && (rec->flags & kFlagDeleted) != 0);
        if (rec) CHECK(p->Fields(*rec).empty());
    }
    // A form of its own goes away, with its children and the groups left empty.
    r = f.ed->Apply(Op(R"({"op":"delete-record","form":"Test.esp:000801","withChildren":true})"));
    CHECK(r.ok);
    out = f.Out();
    p = Plugin::FromMemory(out.data(), out.size(), "Test.esp", g_catalog, &err);
    CHECK(p != nullptr);
    if (p) {
        CHECK(p->Find(0x01000801) == nullptr);
        CHECK(p->Find(0x01000802) == nullptr);
        auto again = Document::FromMemory(out.data(), out.size(), "Test.esp", &err);
        CHECK(again != nullptr);
        if (again) {
            CHECK(again->root().children.size() == 3);  // TES4, KYWD, WEAP
            CHECK(p->info().numRecords == again->CountForHedr());
        }
    }
}

// A field's value of a record in serialized bytes, as JSON text ("" when absent).
std::string FieldJson(const Bytes& bytes, uint32_t id, const char* sig, const char* name = "Test.esp") {
    std::string err;
    auto p = Plugin::FromMemory(bytes.data(), bytes.size(), name, g_catalog, &err);
    if (!p) return "";
    const Record* r = p->Find(id);
    if (!r) return "";
    for (const auto& fd : p->Fields(*r))
        if (fd.sig == sig) return ListJson(fd.value);
    return "";
}

// Group labels from the root down to a record ({type, label} of each group), read from the editor's own tree.
std::vector<std::pair<uint32_t, uint32_t>> GroupsAbove(const Document& d, uint32_t id) {
    std::vector<std::pair<uint32_t, uint32_t>> out;
    const auto* paths = d.Find(id);
    if (!paths || paths->size() != 1) return out;
    std::vector<const Node*> chain;
    d.At((*paths)[0], &chain);
    for (size_t i = 1; i + 1 < chain.size(); ++i) out.emplace_back(chain[i]->groupType(), chain[i]->groupLabel());
    return out;
}

bool HedrCountTrue(const Bytes& out) {
    std::string err;
    auto p = Plugin::FromMemory(out.data(), out.size(), "Test.esp", g_catalog, &err);
    auto d = Document::FromMemory(out.data(), out.size(), "Test.esp", &err);
    return p && d && p->info().numRecords == d->CountForHedr();
}

void TestDuplicate() {
    Bytes in = SamplePlugin();
    Fixture f(in);
    // Keeping the editor ID would make two records of one name (without edid the copy is named: test_duplicate_names).
    OpResult r = f.ed->Apply(Op(R"({"op":"duplicate","form":"Test.esp:000800","edid":"TestSword"})"));
    CHECK(!r.ok && r.code == "duplicate_edid");
    CHECK(Same(f.Out(), in));
    r = f.ed->Apply(Op(R"({"op":"duplicate","form":"Test.esp:000800","edid":"testsword"})"));  // case doesn't make it new
    CHECK(!r.ok && r.code == "duplicate_edid");
    r = f.ed->Apply(Op(R"({"op":"duplicate","form":"Test.esp:000800","edid":"TestSword2"})"));
    CHECK(r.ok && r.newForm == "Test.esp:000803");
    Bytes out = f.Out();
    CHECK(FieldJson(out, 0x01000803, "EDID") == "\"TestSword2\"");
    CHECK(FieldJson(out, 0x01000803, "KWDA") == FieldJson(out, 0x01000800, "KWDA"));
    CHECK(FieldJson(out, 0x01000803, "DATA") == FieldJson(out, 0x01000800, "DATA"));
    {
        std::string err;
        auto p = Plugin::FromMemory(out.data(), out.size(), "Test.esp", g_catalog, &err);
        CHECK(p && p->info().nextObjectId == 0x804);
        CHECK(p && p->info().overrideCount == 0);
    }
    CHECK(GroupsAbove(*f.doc, 0x01000803) == GroupsAbove(*f.doc, 0x01000800));
    CHECK(HedrCountTrue(out));
    // The record header (flags, VC bytes, form version) is the original's but for the FormID.
    {
        const Node* a = f.doc->At((*f.doc->Find(0x01000800))[0]);
        const Node* b = f.doc->At((*f.doc->Find(0x01000803))[0]);
        CHECK(a && b && std::equal(a->header.begin() + 16, a->header.end(), b->header.begin() + 16) && a->flags() == b->flags());
    }
    // A reference without an editor ID: same cell, same group kind.
    r = f.ed->Apply(Op(R"({"op":"duplicate","form":"Test.esp:000802"})"));
    CHECK(r.ok && r.newForm == "Test.esp:000804");
    out = f.Out();
    {
        std::string err;
        auto p = Plugin::FromMemory(out.data(), out.size(), "Test.esp", g_catalog, &err);
        const Record* rec = p ? p->Find(0x01000804) : nullptr;
        CHECK(rec && rec->parent == 0x01000801);
    }
    CHECK(GroupsAbove(*f.doc, 0x01000804) == GroupsAbove(*f.doc, 0x01000802));
    CHECK(FieldJson(out, 0x01000804, "NAME") == "\"Test.esp:000800\"");  // still the original weapon
    // An interior cell: the block and sub-block of its new ID, no children.
    r = f.ed->Apply(Op(R"({"op":"duplicate","form":"Test.esp:000801","edid":"TestCell2"})"));
    CHECK(r.ok && r.newForm == "Test.esp:000805");
    {
        auto g = GroupsAbove(*f.doc, 0x01000805);  // 0x805 = 2053: block 3, sub-block 5
        CHECK(g.size() == 3 && g[1] == std::make_pair(2u, 3u) && g[2] == std::make_pair(3u, 5u));
    }
    out = f.Out();
    CHECK(HedrCountTrue(out));
    // An override: a new own record from its body.
    r = f.ed->Apply(Op(R"({"op":"duplicate","form":"Skyrim.esm:000900","edid":"Ov2"})"));
    CHECK(r.ok && r.newForm == "Test.esp:000806");
    CHECK(FieldJson(f.Out(), 0x01000806, "CNAM") == FieldJson(f.Out(), 0x00000900, "CNAM"));
    // Refusals: a deleted override; objectId in use.
    r = f.ed->Apply(Op(R"({"op":"delete-record","form":"Skyrim.esm:000900"})"));
    CHECK(r.ok);
    r = f.ed->Apply(Op(R"({"op":"duplicate","form":"Skyrim.esm:000900","edid":"Ov3"})"));
    CHECK(!r.ok && r.code == "deleted_record");
    r = f.ed->Apply(Op(R"({"op":"duplicate","form":"Test.esp:000802","objectId":"000800"})"));
    CHECK(!r.ok && r.code == "id_in_use");
    r = f.ed->Apply(Op(R"({"op":"duplicate","form":"Test.esp:000802","objectId":"000A00"})"));
    CHECK(r.ok && r.newForm == "Test.esp:000A00");

    // Game settings: a new name with the same type letter.
    Bytes gmst = Join({Sub("EDID", Str("fTestSetting")), Sub("DATA", Bytes{0, 0, 0x80, 0x3F})});
    Bytes tes4 = Join({Sub("HEDR", Hedr(1.71f, 2, 0x801)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0))});
    Bytes gin = Join({Rec("TES4", 0, 0, tes4), Group(Label("GMST"), 0, Rec("GMST", 0, 0x01000800, gmst))});
    Fixture g(gin);
    r = g.ed->Apply(Op(R"({"op":"duplicate","form":"Test.esp:000800","edid":""})"));
    CHECK(!r.ok && r.code == "gmst_edid");
    r = g.ed->Apply(Op(R"({"op":"duplicate","form":"Test.esp:000800","edid":"iTestSetting2"})"));
    CHECK(!r.ok && r.code == "gmst_edid");
    r = g.ed->Apply(Op(R"({"op":"duplicate","form":"Test.esp:000800","edid":"fTestSetting2"})"));
    CHECK(r.ok);
    // A light plugin with no room left.
    Bytes ltes4 = Join({Sub("HEDR", Hedr(1.71f, 2, 0x1000)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0))});
    Fixture l(Join({Rec("TES4", 0x200, 0, ltes4), Group(Label("GMST"), 0, Rec("GMST", 0, 0x01000FFF, gmst))}));
    r = l.ed->Apply(Op(R"({"op":"duplicate","form":"Test.esp:000FFF","edid":"fOther"})"));
    CHECK(!r.ok && r.code == "light_full");
    // Undo gives the input back, byte for byte.
    Fixture u(in);
    r = u.ed->Apply(Op(R"({"op":"duplicate","form":"Test.esp:000802"})"));
    CHECK(r.ok && u.ed->Undo() && Same(u.Out(), in));
}

void TestCopyAsNew() {
    // Source: Skyrim-like, no masters: a compressed NPC_, an interior cell with a reference, a deleted GLOB.
    Bytes cell = Join({Sub("EDID", Str("SrcCell")), Sub("DATA", Bytes{1, 0})});
    Bytes refr = Join({Sub("NAME", Bytes{0x00, 0x10, 0x00, 0x00}), Sub("DATA", Bytes(24, 0))});
    Bytes npcPlain = Join({Sub("EDID", Str("SrcNpc")), Sub("RNAM", Bytes{0x00, 0x10, 0x00, 0x00})});
    Bytes npcZ;
    CHECK(ZlibDeflate(npcPlain.data(), npcPlain.size(), &npcZ));
    Bytes npcBody;
    U32(&npcBody, static_cast<uint32_t>(npcPlain.size()));
    npcBody.insert(npcBody.end(), npcZ.begin(), npcZ.end());
    uint32_t cellId = 0x00002000;
    Bytes kids = Group(cellId, 6, Group(cellId, 9, Rec("REFR", 0, 0x00002001, refr)));
    Bytes srcBytes = Join({Rec("TES4", 1, 0, Join({Sub("HEDR", Hedr(0.94f, 9, 0x3000))})),
                           Group(Label("GLOB"), 0, Rec("GLOB", kFlagDeleted, 0x00002003, Bytes{})),
                           Group(Label("NPC_"), 0, Rec("NPC_", kFlagCompressed | 0x200000, 0x00002002, npcBody, 43)),
                           Group(Label("CELL"), 0, Group(0, 2, Group(0, 3, Join({Rec("CELL", 0, cellId, cell), kids}))))});
    auto temp = TestTemp() / L"skqeedit_tests_cn";
    std::filesystem::create_directories(temp);
    auto srcPath = temp / L"Skyrim.esm";
    {
        std::ofstream o(srcPath, std::ios::binary);
        o.write(reinterpret_cast<const char*>(srcBytes.data()), static_cast<std::streamsize>(srcBytes.size()));
    }
    std::string from = JsonPath(srcPath);
    Bytes targetTes4 = Join({Sub("HEDR", Hedr(1.71f, 0, 0x800)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0))});
    Bytes in = Rec("TES4", 0, 0, targetTes4);
    {
        Fixture f(in);
        auto op = [&](const char* form, const char* extra = "") {
            return Op((R"({"op":"copy-as-new","from":")" + from + R"(","form":")" + form + "\"" + extra + "}").c_str());
        };
        OpResult r = f.ed->Apply(op("Skyrim.esm:002002"));
        CHECK(r.ok && r.newForm == "Test.esp:000800");
        CHECK(!r.warnings.empty());  // the editor ID is also the master's record's
        Bytes out = f.Out();
        // A new form: no override of the source record; the stored (compressed) bytes kept as they were.
        CHECK(std::search(out.begin(), out.end(), npcBody.begin(), npcBody.end()) != out.end());
        CHECK(FieldJson(out, 0x00002002, "EDID").empty());
        CHECK(FieldJson(out, 0x01000800, "EDID") == "\"SrcNpc\"");
        CHECK(FieldJson(out, 0x01000800, "RNAM") == "\"Skyrim.esm:001000\"");
        {
            std::string err;
            auto p = Plugin::FromMemory(out.data(), out.size(), "Test.esp", g_catalog, &err);
            const Record* rec = p ? p->Find(0x01000800) : nullptr;
            CHECK(rec && rec->flags == (kFlagCompressed | 0x200000) && rec->formVersion == 43);
            CHECK(p && p->info().nextObjectId == 0x801 && p->info().overrideCount == 0);
        }
        CHECK(HedrCountTrue(out));
        // Its editor ID is now this plugin's.
        r = f.ed->Apply(op("Skyrim.esm:002002"));
        CHECK(!r.ok && r.code == "duplicate_edid");
        r = f.ed->Apply(op("Skyrim.esm:002002", R"(,"edid":"SrcNpc2")"));
        CHECK(r.ok && r.newForm == "Test.esp:000801");
        CHECK(FieldJson(f.Out(), 0x01000801, "EDID") == "\"SrcNpc2\"");
        CHECK(FieldJson(f.Out(), 0x01000801, "RNAM") == "\"Skyrim.esm:001000\"");
        r = f.ed->Apply(op("Skyrim.esm:002002", R"(,"edid":"")"));
        CHECK(r.ok && FieldJson(f.Out(), 0x01000802, "EDID").empty() && !FieldJson(f.Out(), 0x01000802, "RNAM").empty());
        // A reference: into an override of its cell, brought along.
        r = f.ed->Apply(op("Skyrim.esm:002001"));
        CHECK(r.ok && r.newForm == "Test.esp:000803");
        out = f.Out();
        {
            std::string err;
            auto p = Plugin::FromMemory(out.data(), out.size(), "Test.esp", g_catalog, &err);
            CHECK(p && p->Find(0x00002000) != nullptr && p->Find(0x00002001) == nullptr);
            const Record* rec = p ? p->Find(0x01000803) : nullptr;
            CHECK(rec && rec->parent == 0x00002000);
        }
        auto gr = GroupsAbove(*f.doc, 0x01000803);
        CHECK(gr.size() == 5 && gr[3] == std::make_pair(6u, 0x00002000u) && gr[4] == std::make_pair(9u, 0x00002000u));
        CHECK(HedrCountTrue(out));
        // An interior cell: the override above holds its editor ID; with a new one it gets the block of its new ID.
        r = f.ed->Apply(op("Skyrim.esm:002000"));
        CHECK(!r.ok && r.code == "duplicate_edid");
        r = f.ed->Apply(op("Skyrim.esm:002000", R"(,"edid":"NewCell","objectId":"000815")"));
        CHECK(r.ok && r.newForm == "Test.esp:000815");
        gr = GroupsAbove(*f.doc, 0x01000815);  // 0x815 = 2069: block 9, sub-block 6
        CHECK(gr.size() == 3 && gr[1] == std::make_pair(2u, 9u) && gr[2] == std::make_pair(3u, 6u));
        out = f.Out();
        {
            std::string err;
            auto p = Plugin::FromMemory(out.data(), out.size(), "Test.esp", g_catalog, &err);
            CHECK(p && p->info().nextObjectId == 0x816);
        }
        // Refusals: a deleted source; nothing changes.
        Bytes before = f.Out();
        r = f.ed->Apply(op("Skyrim.esm:002003"));
        CHECK(!r.ok && r.code == "deleted_source");
        r = f.ed->Apply(op("Skyrim.esm:009999"));
        CHECK(!r.ok && r.code == "not_found");
        CHECK(Same(f.Out(), before));
    }
    {
        // A light target whose next ID is past 0xFFF: light_full, as add-record.
        Bytes lt = Join({Sub("HEDR", Hedr(1.71f, 0, 0x5900)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0))});
        Fixture f(Rec("TES4", 0x200, 0, lt));
        OpResult r = f.ed->Apply(Op((R"({"op":"copy-as-new","from":")" + from + R"(","form":"Skyrim.esm:002002"})").c_str()));
        CHECK(!r.ok && r.code == "light_full");
        // A target without the source as a master: the source is added only when the body points at its records.
        Bytes nm = Join({Sub("HEDR", Hedr(1.71f, 0, 0x800)), Sub("MAST", Str("Other.esm")), Sub("DATA", Bytes(8, 0))});
        WriteStub(temp / L"Other.esm", 1, {});
        Fixture g(Rec("TES4", 0, 0, nm));
        r = g.ed->Apply(Op((R"({"op":"copy-as-new","from":")" + from + R"(","form":"Skyrim.esm:002002","edid":"N"})").c_str()));
        CHECK(r.ok && r.newForm == "Test.esp:000800");  // RNAM points at Skyrim.esm:001000: added, Test.esp stays index 2
        CHECK(g.ed->masters().size() == 2 && g.ed->masters()[1] == "Skyrim.esm");  // no load order: after Other.esm
        CHECK(FieldJson(g.Out(), 0x02000800, "RNAM") == "\"Skyrim.esm:001000\"");
    }
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
}

void TestChangeFormId() {
    Bytes in = SamplePlugin();
    {
        Fixture f(in);
        OpResult r = f.ed->Apply(Op(R"({"op":"change-formid","form":"Test.esp:000800","objectId":"000900"})"));
        CHECK(r.ok && r.newForm == "Test.esp:000900");
        Bytes out = f.Out();
        CHECK(FieldJson(out, 0x01000800, "EDID").empty());
        CHECK(FieldJson(out, 0x01000900, "EDID") == "\"TestSword\"");
        CHECK(FieldJson(out, 0x01000802, "NAME") == "\"Test.esp:000900\"");  // the reference follows
        {
            std::string err;
            auto p = Plugin::FromMemory(out.data(), out.size(), "Test.esp", g_catalog, &err);
            CHECK(p && p->info().nextObjectId == 0x901);
        }
        CHECK(GroupsAbove(*f.doc, 0x01000900).size() == 1);  // same top group, same place
        CHECK(r.mapApplied && r.mapApplied->asTarget && r.mapApplied->renumbering == "change-formid");
        if (r.mapApplied) {
            const auto& rows = r.mapApplied->source.rows;
            CHECK(rows.size() == 3);
            if (rows.size() == 3) {
                CHECK(rows[0].oldId == 0x800 && rows[0].newId == 0x900 && rows[0].how == "change-formid" && rows[0].type == "WEAP" &&
                      rows[0].editorId == "TestSword");
                CHECK(rows[1].oldId == 0x801 && rows[1].newId == 0x801 && rows[1].how == "unchanged");
            }
        }
        // Lower than the next ID: HEDR's next stays.
        r = f.ed->Apply(Op(R"({"op":"change-formid","form":"Test.esp:000900","objectId":"000850"})"));
        CHECK(r.ok);
        {
            Bytes o2 = f.Out();
            std::string err;
            auto p = Plugin::FromMemory(o2.data(), o2.size(), "Test.esp", g_catalog, &err);
            CHECK(p && p->info().nextObjectId == 0x901);
            CHECK(FieldJson(o2, 0x01000802, "NAME") == "\"Test.esp:000850\"");
        }
        // The same ID: nothing to do, no map.
        r = f.ed->Apply(Op(R"({"op":"change-formid","form":"Test.esp:000850","objectId":"850"})"));
        CHECK(r.ok && !r.mapApplied && !r.changes.empty() && r.changes[0].what == "unchanged");
        // Undo twice: the input again.
        CHECK(f.ed->Undo() && f.ed->Undo() && Same(f.Out(), in));
    }
    {
        // Refusals.
        Fixture f(in);
        OpResult r = f.ed->Apply(Op(R"({"op":"change-formid","form":"Test.esp:000800","objectId":"000801"})"));
        CHECK(!r.ok && r.code == "id_in_use");
        r = f.ed->Apply(Op(R"({"op":"change-formid","form":"Skyrim.esm:000900","objectId":"000A00"})"));
        CHECK(!r.ok && r.code == "not_own");
        r = f.ed->Apply(Op(R"({"op":"change-formid","form":"Test.esp:000800","objectId":"1000000"})"));
        CHECK(!r.ok && r.code == "bad_op");
        r = f.ed->Apply(Op(R"({"op":"change-formid","form":"Test.esp:000800"})"));
        CHECK(!r.ok && r.code == "bad_op");
        r = f.ed->Apply(Op(R"({"op":"change-formid","form":"Test.esp:000999","objectId":"000A00"})"));
        CHECK(!r.ok && r.code == "not_found");
        CHECK(Same(f.Out(), in));
        // 1.71 with masters: 0x7FF is allowed.
        r = f.ed->Apply(Op(R"({"op":"change-formid","form":"Test.esp:000800","objectId":"0007FF"})"));
        CHECK(r.ok);
    }
    {
        // Light: past 0xFFF refused. HEDR 1.70: below 0x800 refused.
        Bytes light = in;
        light[8] |= 0x00;
        light[9] |= 0x02;  // TES4 flags 0x200
        Fixture f(light);
        OpResult r = f.ed->Apply(Op(R"({"op":"change-formid","form":"Test.esp:000800","objectId":"001001"})"));
        CHECK(!r.ok && r.code == "light_full");
        r = f.ed->Apply(Op(R"({"op":"change-formid","form":"Test.esp:000800","objectId":"000FFF"})"));
        CHECK(r.ok);
        Fixture g(in);
        CHECK(g.ed->Apply(Op(R"({"op":"set-header","version":1.7})")).ok);
        r = g.ed->Apply(Op(R"({"op":"change-formid","form":"Test.esp:000800","objectId":"0007FF"})"));
        CHECK(!r.ok && r.code == "low_id_needs_171");
    }
    {
        // An interior cell: its child group follows (relabelled) into the block of the new ID; the old one goes.
        Fixture f(in);
        OpResult r = f.ed->Apply(Op(R"({"op":"change-formid","form":"Test.esp:000801","objectId":"000805"})"));
        CHECK(r.ok);
        auto g = GroupsAbove(*f.doc, 0x01000805);
        CHECK(g.size() == 3 && g[1] == std::make_pair(2u, 3u) && g[2] == std::make_pair(3u, 5u));
        auto k = GroupsAbove(*f.doc, 0x01000802);
        CHECK(k.size() == 5 && k[1] == std::make_pair(2u, 3u) && k[3] == std::make_pair(6u, 0x01000805u) && k[4] == std::make_pair(9u, 0x01000805u));
        Bytes out = f.Out();
        std::string err;
        auto p = Plugin::FromMemory(out.data(), out.size(), "Test.esp", g_catalog, &err);
        const Record* rec = p ? p->Find(0x01000802) : nullptr;
        CHECK(rec && rec->parent == 0x01000805);
        auto d = Document::FromMemory(out.data(), out.size(), "Test.esp", &err);
        CHECK(d && d->root().children.size() == 4);  // TES4, KYWD, WEAP, CELL
        if (d && d->root().children.size() == 4) CHECK(d->root().children[3]->children.size() == 1);  // the old block is gone
        CHECK(HedrCountTrue(out));
    }
    {
        // A value holding the old ID where the catalog marks no FormID: refused unless force.
        Bytes weap = Join({Sub("EDID", Str("W")), Sub("DATA", Bytes{0x00, 0x08, 0x00, 0x01, 0, 0, 0x40, 0x40, 7, 0})});
        Bytes tes4 = Join({Sub("HEDR", Hedr(1.71f, 2, 0x801)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0))});
        Bytes b = Join({Rec("TES4", 0, 0, tes4), Group(Label("WEAP"), 0, Rec("WEAP", 0, 0x01000800, weap))});
        Fixture f(b);
        OpResult r = f.ed->Apply(Op(R"({"op":"change-formid","form":"Test.esp:000800","objectId":"000900"})"));
        CHECK(!r.ok && r.code == "possible_formids" && !r.possibleMisses.empty());
        r = f.ed->Apply(Op(R"({"op":"change-formid","form":"Test.esp:000800","objectId":"000900","force":true})"));
        CHECK(r.ok && !r.warnings.empty());
    }
    {
        // possibleMisses is the same on every run: in file order, at most 200, whatever thread read which record.
        Bytes weaps;
        for (uint32_t i = 0; i < 600; ++i) {
            Bytes w = Join({Sub("EDID", Str("W")), Sub("DATA", Bytes{0x00, 0x08, 0x00, 0x01, 0, 0, 0x40, 0x40, 7, 0})});
            weaps = Join({weaps, Rec("WEAP", 0, 0x01000800 + i, w)});
        }
        Bytes tes4 = Join({Sub("HEDR", Hedr(1.71f, 600, 0x1000)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0))});
        Bytes b = Join({Rec("TES4", 0, 0, tes4), Group(Label("WEAP"), 0, weaps)});
        std::vector<std::string> first;
        for (int run = 0; run < 3; ++run) {
            Fixture f(b);
            OpResult r = f.ed->Apply(Op(R"({"op":"change-formid","form":"Test.esp:000800","objectId":"001000"})"));
            CHECK(!r.ok && r.code == "possible_formids");
            CHECK(r.possibleMisses.size() == 200);
            if (r.possibleMisses.size() == 200) {
                CHECK(r.possibleMisses[0].find("WEAP 000800 ") == 0);
                CHECK(r.possibleMisses[199].find("WEAP 0008C7 ") == 0);
            }
            if (run == 0) first = r.possibleMisses;
            else CHECK(r.possibleMisses == first);
        }
    }
}

void TestRemoveOverride() {
    Bytes in = SamplePlugin();
    {
        Fixture f(in);
        // An own record something points at: refused, with the referencer.
        OpResult r = f.ed->Apply(Op(R"({"op":"remove-override","form":"Test.esp:000800"})"));
        CHECK(!r.ok && r.code == "referenced" && r.referencedBy.size() == 1 && r.referencedBy[0] == "REFR Test.esp:000802");
        CHECK(ResultJson(r).find("referencedBy") != std::string::npos);
        // An override: gone entirely, with its now empty top group.
        r = f.ed->Apply(Op(R"({"op":"remove-override","form":"Skyrim.esm:000900"})"));
        CHECK(r.ok);
        Bytes out = f.Out();
        {
            std::string err;
            auto p = Plugin::FromMemory(out.data(), out.size(), "Test.esp", g_catalog, &err);
            CHECK(p && p->Find(0x00000900) == nullptr);
            auto d = Document::FromMemory(out.data(), out.size(), "Test.esp", &err);
            CHECK(d && d->root().children.size() == 3);  // TES4, WEAP, CELL
        }
        CHECK(HedrCountTrue(out));
        // An own record nothing points at: removed (a warning says so); its groups left empty go too.
        r = f.ed->Apply(Op(R"({"op":"remove-override","form":"Test.esp:000802"})"));
        CHECK(r.ok && !r.warnings.empty());
        auto g = GroupsAbove(*f.doc, 0x01000801);
        CHECK(g.size() == 3);
        {
            const auto* paths = f.doc->Find(0x01000801);
            std::vector<const Node*> chain;
            f.doc->At((*paths)[0], &chain);
            CHECK(chain[chain.size() - 2]->children.size() == 1);  // the cell's child group is gone
        }
        // Now the weapon is free to go.
        r = f.ed->Apply(Op(R"({"op":"remove-override","form":"Test.esp:000800"})"));
        CHECK(r.ok);
        r = f.ed->Apply(Op(R"({"op":"remove-override","form":"Test.esp:000800"})"));
        CHECK(!r.ok && r.code == "not_found");
        CHECK(HedrCountTrue(f.Out()));
    }
    {
        // An ESM-flagged plugin with ONAM: a cell override with a temporary reference override under it.
        Bytes cell = Join({Sub("EDID", Str("C")), Sub("DATA", Bytes{1, 0})});
        Bytes refr = Join({Sub("NAME", Bytes{0x00, 0x10, 0x00, 0x00}), Sub("DATA", Bytes(24, 0))});
        Bytes onam;
        U32(&onam, 0x00002001);
        U32(&onam, 0x00002005);
        Bytes tes4 = Join({Sub("HEDR", Hedr(1.71f, 7, 0x800)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0)), Sub("ONAM", onam),
                           Sub("INTV", Bytes{1, 0, 0, 0}), Sub("INCC", Bytes{1, 0, 0, 0})});
        Bytes kids = Group(0x2000, 6, Group(0x2000, 9, Join({Rec("REFR", 0, 0x00002001, refr), Rec("REFR", 0, 0x00002005, refr)})));
        Bytes b = Join({Rec("TES4", 1, 0, tes4), Group(Label("CELL"), 0, Group(0, 2, Group(0, 3, Join({Rec("CELL", 0, 0x2000, cell), kids}))))});
        Fixture f(b);
        OpResult r = f.ed->Apply(Op(R"({"op":"remove-override","form":"Skyrim.esm:002000"})"));
        CHECK(!r.ok && r.code == "has_children");
        r = f.ed->Apply(Op(R"({"op":"remove-override","form":"Skyrim.esm:002001"})"));
        CHECK(r.ok);
        Bytes out = f.Out();
        {
            std::string err;
            auto p = Plugin::FromMemory(out.data(), out.size(), "Test.esp", g_catalog, &err);
            CHECK(p && p->info().overrideCount == 1 && p->Find(0x00002001) == nullptr && p->Find(0x00002005) != nullptr);
        }
        r = f.ed->Apply(Op(R"({"op":"remove-override","form":"Skyrim.esm:002000","withChildren":true})"));
        CHECK(r.ok);
        out = f.Out();
        {
            std::string err;
            auto p = Plugin::FromMemory(out.data(), out.size(), "Test.esp", g_catalog, &err);
            CHECK(p && p->info().overrideCount == 0 && p->Find(0x00002005) == nullptr && p->Find(0x00002000) == nullptr);
            CHECK(p && p->info().incc && *p->info().incc == 0);
            auto d = Document::FromMemory(out.data(), out.size(), "Test.esp", &err);
            CHECK(d && d->root().children.size() == 1);  // only TES4
        }
        CHECK(HedrCountTrue(out));
    }
}

// remove-override withChildren: the own records of the child group go too, so what else points at them is
// checked as for the form itself. References from inside the removed group don't count.
void TestRemoveOverrideOwnChildren() {
    Bytes cell = Join({Sub("EDID", Str("C")), Sub("DATA", Bytes{1, 0})});
    Bytes refr = Join({Sub("NAME", Bytes{0x00, 0x10, 0x00, 0x00}), Sub("DATA", Bytes(24, 0))});
    Bytes refrToOwn = Join({Sub("NAME", Bytes{0x00, 0x08, 0x00, 0x01}), Sub("DATA", Bytes(24, 0))});  // points at 000800
    Bytes flst = Join({Sub("EDID", Str("cxList")), Sub("LNAM", Bytes{0x00, 0x08, 0x00, 0x01})});
    auto build = [&](bool withList) {
        Bytes kids = Group(0x2000, 6, Group(0x2000, 9, Join({Rec("REFR", 0, 0x01000800, refr), Rec("REFR", 0, 0x01000801, refrToOwn)})));
        Bytes tes4 = Join({Sub("HEDR", Hedr(1.71f, withList ? 4 : 3, 0x803)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0))});
        Bytes lists = withList ? Group(Label("FLST"), 0, Rec("FLST", 0, 0x01000802, flst)) : Bytes{};
        return Join({Rec("TES4", 0, 0, tes4), lists, Group(Label("CELL"), 0, Group(0, 2, Group(0, 3, Join({Rec("CELL", 0, 0x2000, cell), kids}))))});
    };
    {
        Bytes in = build(true);
        Fixture f(in);
        // Directly: refused.
        OpResult r = f.ed->Apply(Op(R"({"op":"remove-override","form":"Test.esp:000800"})"));
        CHECK(!r.ok && r.code == "referenced");
        // With the cell override: refused the same way, naming the referencer and what it points at.
        r = f.ed->Apply(Op(R"({"op":"remove-override","form":"Skyrim.esm:002000","withChildren":true})"));
        CHECK(!r.ok && r.code == "referenced");
        CHECK(r.referencedBy.size() == 1 && r.referencedBy[0] == "FLST Test.esp:000802 cxList -> REFR Test.esp:000800");
        CHECK(Same(f.Out(), in));
    }
    {
        // Only the removed group points at it: removed, with a warning.
        Fixture f(build(false));
        OpResult r = f.ed->Apply(Op(R"({"op":"remove-override","form":"Skyrim.esm:002000","withChildren":true})"));
        CHECK(r.ok && !r.warnings.empty());
        Bytes out = f.Out();
        std::string err;
        auto p = Plugin::FromMemory(out.data(), out.size(), "Test.esp", g_catalog, &err);
        CHECK(p && p->Find(0x01000800) == nullptr && p->Find(0x01000801) == nullptr && p->Find(0x00002000) == nullptr);
        CHECK(HedrCountTrue(out));
    }
}

// The interior CELL top group's blocks (type 2) and each block's sub-blocks (type 3), in label order 0..9,
// whatever order the cells came in. {type, label} of each group child.
std::vector<std::pair<uint32_t, uint32_t>> GroupKids(const Node& g) {
    std::vector<std::pair<uint32_t, uint32_t>> out;
    for (const auto& c : g.children)
        if (c->isGroup) out.emplace_back(c->groupType(), c->groupLabel());
    return out;
}

void TestNewBlockOrder() {
    Fixture f(SamplePlugin());  // one interior block, label 1
    // 0x80A = 2058: block 8, sub-block 5. 0x80C = 2060: block 0, sub-block 6. 0x811 = 2065: block 5, sub-block 6.
    // 0x807 = 2055: block 5, sub-block 5.
    CHECK(f.ed->Apply(Op(R"({"op":"duplicate","form":"Test.esp:000801","edid":"C2","objectId":"00080A"})")).ok);
    CHECK(f.ed->Apply(Op(R"({"op":"duplicate","form":"Test.esp:000801","edid":"C3","objectId":"00080C"})")).ok);
    CHECK(f.ed->Apply(Op(R"({"op":"change-formid","form":"Test.esp:00080A","objectId":"000811"})")).ok);
    CHECK(f.ed->Apply(Op(R"({"op":"duplicate","form":"Test.esp:000801","edid":"C4","objectId":"000807"})")).ok);
    const Node* top = nullptr;
    for (const auto& c : f.doc->root().children)
        if (c->isGroup && c->groupType() == 0 && c->groupLabel() == Label("CELL")) top = c.get();
    CHECK(top != nullptr);
    if (!top) return;
    auto blocks = GroupKids(*top);
    std::vector<std::pair<uint32_t, uint32_t>> want{{2u, 0u}, {2u, 1u}, {2u, 5u}};
    CHECK(blocks == want);
    if (blocks == want) {
        std::vector<std::pair<uint32_t, uint32_t>> subs{{3u, 5u}, {3u, 6u}};
        CHECK(GroupKids(*top->children[2]) == subs);
    }
}

// A map composed from two change-formid runs: a record made between them that took a freed ID is not in the input,
// so it is not in the map (one old ID, one row).
void TestComposedMap() {
    Fixture f(SamplePlugin());
    OpResult a = f.ed->Apply(Op(R"({"op":"change-formid","form":"Test.esp:000800","objectId":"000900"})"));
    OpResult b = f.ed->Apply(Op(R"({"op":"duplicate","form":"Test.esp:000802","objectId":"000800"})"));
    OpResult c = f.ed->Apply(Op(R"({"op":"change-formid","form":"Test.esp:000900","objectId":"000950"})"));
    CHECK(a.ok && b.ok && c.ok && a.mapApplied && c.mapApplied);
    if (!a.mapApplied || !c.mapApplied) return;
    MapDocument m = a.mapApplied->source;
    ComposeMapRows(&m, c.mapApplied->source);
    std::set<uint32_t> olds;
    bool unique = true;
    for (const auto& row : m.rows) unique = olds.insert(row.oldId).second && unique;
    CHECK(unique);
    CHECK(m.rows.size() == 3);
    for (const auto& row : m.rows)
        if (row.oldId == 0x800) CHECK(row.newId == 0x950 && row.type == "WEAP");
}

// Runs skqe-w.exe (next to this test exe) with `args`; its exit code (-1 if it could not start).
int RunTool(const std::wstring& args) {
    const std::wstring cmd = L"\"" + ToolPath(L"skqe-w").wstring() + L"\" " + args;
    static std::atomic<unsigned> counter{0};
    const std::filesystem::path outFile = TestTemp() / (L"tool_" + std::to_wstring(++counter) + L".out");
    const int code = skqe::platform::RunCommandLineIO(cmd, {}, outFile, {}, 600000);
    if (code != 0 && GetEnvW(L"SKQE_TEST_DEBUG")) {
        std::vector<uint8_t> text;
        if (skqe::platform::ReadWholeFile(outFile, &text)) fprintf(stderr, "RunTool rc=%d: %.*s\n", code, static_cast<int>(text.size() < 1500 ? text.size() : 1500), reinterpret_cast<const char*>(text.data()));
    }
    std::error_code ec;
    std::filesystem::remove(outFile, ec);
    return code;
}

// change-formid through the CLI: the map document is written before the plugin. When the map can't be written,
// no output plugin is left behind; when it can, the map describes the output as saved.
void TestMapBeforePlugin() {
    auto temp = TestTemp() / L"skqeedit_tests_mapfirst";
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
    std::filesystem::create_directories(temp);
    Bytes in = SamplePlugin();
    {
        std::ofstream o(temp / L"Test.esp", std::ios::binary);
        o.write(reinterpret_cast<const char*>(in.data()), static_cast<std::streamsize>(in.size()));
        std::ofstream ops(temp / L"ops.json", std::ios::binary);
        ops << R"([{"op":"change-formid","form":"Test.esp:000800","objectId":"000900"}])";
        std::ofstream blocker(temp / L"blocker", std::ios::binary);
        blocker << "a file, so no folder can be made under it";
    }
    auto q = [](const std::filesystem::path& p) { return L"\"" + p.wstring() + L"\""; };
    std::wstring base = L"apply " + q(temp / L"Test.esp") + L" --ops " + q(temp / L"ops.json");
    int code = RunTool(base + L" --out " + q(temp / L"Out.esp") + L" --map-doc " + q(temp / L"blocker" / L"map"));
    CHECK(code == 1);
    CHECK(!std::filesystem::exists(temp / L"Out.esp"));
    size_t leftovers = 0;
    for (const auto& e : std::filesystem::directory_iterator(temp))
        if (e.path().filename().wstring().find(L"Out.esp") != std::wstring::npos) ++leftovers;
    CHECK(leftovers == 0);
    code = RunTool(base + L" --out " + q(temp / L"Out.esp") + L" --map-doc " + q(temp / L"map"));
    CHECK(code == 0);
    CHECK(std::filesystem::exists(temp / L"Out.esp"));
    MapDocument m;
    std::string err;
    FileIdentity now;
    CHECK(ReadMapDocument((temp / L"map.json").wstring(), &m, &err) && IdentityOf((temp / L"Out.esp").wstring(), &now));
    CHECK(m.compacted.crc32 == now.crc32 && m.compacted.size == now.size && m.compacted.mtime == now.mtime);
    std::filesystem::remove_all(temp, ec);
}

// Nothing skqe-w writes goes over a file it did not write: a report or a saved plugin named as the load order or the
// input, or a map document's .json / .csv that is someone's own file (src/side_files.h).
void TestNeverOverAForeignFile() {
    auto temp = TestTemp() / L"skqeedit_tests_foreign";
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
    std::filesystem::create_directories(temp);
    const Bytes in = SamplePlugin();
    auto put = [&](const wchar_t* name, const std::string& text) {
        std::ofstream o(temp / name, std::ios::binary);
        o << text;
    };
    auto text = [&](const wchar_t* name) {
        const Bytes b = ReadBytes((temp / name).wstring());
        return std::string(b.begin(), b.end());
    };
    const std::string plugin(in.begin(), in.end());
    put(L"Test.esp", plugin);
    put(L"plugins.txt", "*Test.esp\n");
    put(L"ops.json", R"([{"op":"change-formid","form":"Test.esp:000800","objectId":"000900"}])");
    put(L"map.csv", "my,own,table\n");
    auto q = [&](const wchar_t* name) { return L"\"" + (temp / name).wstring() + L"\""; };
    CHECK(RunTool(L"roundtrip " + q(L"Test.esp") + L" --csv " + q(L"plugins.txt")) == 2);
    CHECK(RunTool(L"roundtrip " + q(L"Test.esp") + L" --csv " + q(L"Test.esp")) == 2);
    CHECK(RunTool(L"mastercheck " + q(L"Test.esp") + L" --csv " + q(L"plugins.txt")) == 2);
    CHECK(text(L"plugins.txt") == "*Test.esp\n" && text(L"Test.esp") == plugin);
    CHECK(RunTool(L"roundtrip " + q(L"Test.esp") + L" --csv " + q(L"report.csv")) == 0);
    CHECK(RunTool(L"roundtrip " + q(L"Test.esp") + L" --csv " + q(L"report.csv")) == 0);  // any other file: as asked
    const std::wstring base = L"apply " + q(L"Test.esp") + L" --ops " + q(L"ops.json");
    CHECK(RunTool(base + L" --out " + q(L"plugins.txt") + L" --overwrite") != 0);
    CHECK(RunTool(base + L" --out " + q(L"ops.json") + L" --overwrite") != 0);
    CHECK(text(L"plugins.txt") == "*Test.esp\n" && text(L"ops.json").find("change-formid") != std::string::npos);
    CHECK(RunTool(base + L" --out " + q(L"Out.esp") + L" --map-doc " + q(L"map")) != 0);
    CHECK(text(L"map.csv") == "my,own,table\n" && !std::filesystem::exists(temp / L"Out.esp") && !std::filesystem::exists(temp / L"map.json"));
    std::filesystem::remove_all(temp, ec);
}

void TestCompressedEdit() {
    Bytes plain = Join({Sub("EDID", Str("SomeNpcWithALongEnoughNameToCompressWellEnoughForTheTest_AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA"))});
    Bytes z;
    CHECK(ZlibDeflate(plain.data(), plain.size(), &z));
    Bytes body;
    U32(&body, static_cast<uint32_t>(plain.size()));
    body.insert(body.end(), z.begin(), z.end());
    Bytes untouched = Join({Sub("EDID", Str("Untouched_AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA"))});
    Bytes z2;
    ZlibDeflate(untouched.data(), untouched.size(), &z2);
    // A stored form a recompress could not reproduce (padded zlib stored block is out of scope:
    // a marker byte in the unused size field is enough to tell it was kept).
    Bytes body2;
    U32(&body2, static_cast<uint32_t>(untouched.size()));
    body2.insert(body2.end(), z2.begin(), z2.end());
    Bytes in = Join({Rec("TES4", 0, 0, Join({Sub("HEDR", Hedr(1.71f, 2, 0x900))})),
                     Group(Label("NPC_"), 0, Join({Rec("NPC_", kFlagCompressed, 0x00000800, body), Rec("NPC_", kFlagCompressed, 0x00000801, body2)}))});
    Fixture f(in);
    OpResult r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"EDID","value":"Short_AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA"})"));
    CHECK(r.ok);
    Bytes out = f.Out();
    CHECK(std::search(out.begin(), out.end(), body2.begin(), body2.end()) != out.end());
    std::string err;
    auto p = Plugin::FromMemory(out.data(), out.size(), "Test.esp", g_catalog, &err);
    CHECK(p != nullptr);
    if (p) {
        const Record* rec = p->Find(0x00000800);
        CHECK(rec != nullptr && (rec->flags & kFlagCompressed) != 0);
        if (rec) {
            auto fields = p->Fields(*rec);
            CHECK(!fields.empty() && fields[0].value.AsString().rfind("Short_", 0) == 0);
        }
    }
    // Too short to shrink: stored plain, flag cleared.
    r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"EDID","value":"x"})"));
    CHECK(r.ok);
    out = f.Out();
    p = Plugin::FromMemory(out.data(), out.size(), "Test.esp", g_catalog, &err);
    CHECK(p != nullptr);
    if (p) {
        const Record* rec = p->Find(0x00000800);
        CHECK(rec != nullptr && (rec->flags & kFlagCompressed) == 0);
    }
}

void TestLocalized() {
    // A localized plugin read from memory has no string tables: text and IDs can't be checked, so both are refused.
    Bytes weap = Join({Sub("EDID", Str("A")), Sub("FULL", Bytes{5, 0, 0, 0})});
    Bytes in = Join({Rec("TES4", 0x80, 0, Join({Sub("HEDR", Hedr(1.71f, 2, 0x900))})),
                     Group(Label("WEAP"), 0, Rec("WEAP", 0, 0x00000800, weap))});
    Fixture f(in);
    OpResult r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"FULL","value":"Text"})"));
    CHECK(!r.ok && r.code == "strings_missing");
    r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"FULL","value":7})"));
    CHECK(!r.ok && r.code == "string_dangling");
    r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"FULL","value":7,"force":true})"));
    CHECK(r.ok);
    CHECK(Same(f.Out(), in) == false);
    // A plugin that isn't localized holds text: a string ID is refused (it would be written as the text "[LSTRING:..]").
    Fixture p(SamplePlugin());
    r = p.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"FULL","value":5})"));
    CHECK(!r.ok && r.code == "bad_value" && r.message.find("not localized") != std::string::npos);
    r = p.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"FULL","value":"[LSTRING:0x00000005]"})"));
    CHECK(!r.ok && r.code == "bad_value");
    r = p.ed->Apply(Op(R"({"op":"add-sub","form":"Test.esp:000800","sig":"DESC","value":5})"));
    CHECK(!r.ok && r.code == "bad_value");
    CHECK(p.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"FULL","value":"5"})")).ok);
}

void TestDependency() {
    // PLDT's type byte chooses how the value reads: changing it alone is refused.
    Bytes pldt{0, 0, 0, 0, 0x00, 0x08, 0x00, 0x00, 5, 0, 0, 0};
    Bytes body = Join({Sub("EDID", Str("P")), Sub("PLDT", pldt)});
    Bytes in = Join({Rec("TES4", 0, 0, Join({Sub("HEDR", Hedr(1.71f, 2, 0x900))})),
                     Group(Label("PACK"), 0, Rec("PACK", 0, 0x00000800, body))});
    Fixture f(in);
    OpResult r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"PLDT.type","value":5})"));
    CHECK(!r.ok && r.code == "layout_dependency");
    CHECK(Same(f.Out(), in));
    // The whole subrecord by raw is the way.
    r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"PLDT","raw":"050000000008000005000000"})"));
    CHECK(r.ok);
    CHECK(CountDiffs(f.Out(), in) == 1);
}

void TestEncodeRoundTrip() {
    // Every leaf type: encode what decode shows and it reads back as shown.
    Bytes weapData{25, 0, 0, 0, 0, 0, 0x40, 0x40, 7, 0};
    Bytes body = Join({Sub("EDID", Str("A")), Sub("DATA", weapData)});
    Bytes in = Join({Rec("TES4", 0, 0, Join({Sub("HEDR", Hedr(1.71f, 2, 0x900))})),
                     Group(Label("WEAP"), 0, Rec("WEAP", 0, 0x00000800, body))});
    Fixture f(in);
    std::string json;
    CHECK(f.ed->Describe("Test.esp:000800", &json).ok);
    CHECK(json.find("\"path\":\"value\"") != std::string::npos);
    CHECK(json.find("\"offset\":4") != std::string::npos);
}

void TestSaveGuards() {
    auto temp = TestTemp() / L"skqeedit_tests_save";
    std::filesystem::create_directories(temp);
    auto input = temp / L"In.esp";
    Bytes in = SamplePlugin();
    {
        std::ofstream o(input, std::ios::binary);
        o.write(reinterpret_cast<const char*>(in.data()), static_cast<std::streamsize>(in.size()));
    }
    std::string err;
    {
        auto doc = Document::Open(input.wstring(), &err);
        CHECK(doc != nullptr);
        Editor ed(doc.get(), &g_data);
        SaveOptions so;
        std::string why;
        CHECK(!ed.Save(input.wstring(), so, &why));
        so.overwrite = true;
        CHECK(!ed.Save(input.wstring(), so, &why));
        CHECK(why.find("input") != std::string::npos);
        // A hard link of the input is the input.
        auto link = temp / L"Link.esp";
        CHECK(skqe::platform::HardLink(link, input));
        CHECK(!ed.Save(link.wstring(), so, &why));
        CHECK(why.find("input") != std::string::npos);
        auto data = temp / L"Skyrim Special Edition" / L"Data";
        std::filesystem::create_directories(data);
        CHECK(!ed.Save((data / L"X.esp").wstring(), so, &why));
        CHECK(why.find("Data") != std::string::npos);
        auto out = temp / L"Out.esp";
        SaveOptions plain;
        CHECK(ed.Save(out.wstring(), plain, &why));
        std::ifstream back(out, std::ios::binary);
        Bytes got((std::istreambuf_iterator<char>(back)), std::istreambuf_iterator<char>());
        CHECK(Same(got, in));
        CHECK(!ed.Save(out.wstring(), plain, &why));  // exists now
        back.close();
        CHECK(ed.Save(out.wstring(), so, &why));
        CHECK(!std::filesystem::exists(temp / L"Out.esp.skqe-w.tmp"));
    }
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
}

// A field goes through CaptureSubrecord and comes back from EncodeSubrecord,
// byte for byte, even where the value alone can't say what the bytes were.
void TestRebuildEncode() {
    const FormIdCanon canon = [](uint32_t) { return true; };
    const std::function<bool(int64_t, uint32_t*)> formKey = [](int64_t k, uint32_t* s) {
        *s = static_cast<uint32_t>(k);
        return true;
    };
    auto check = [&](const char* rt, const char* fs, Bytes in, bool localized = false) {
        const Pattern* p = g_catalog.Find(rt, fs);
        CHECK(p != nullptr);
        if (!p) return;
        DecodeContext ctx;
        ctx.rt = rt;
        ctx.fsig = fs;
        ctx.localized = localized;
        FieldCapture cap;
        Value v = CaptureSubrecord(*p, in.data(), in.size(), ctx, canon, &cap);
        Bytes out;
        std::string err;
        std::optional<uint32_t> size;
        if (cap.hasSize) size = cap.size;
        CHECK(EncodeSubrecord(*p, v, ctx, cap.events, formKey, size, &out, &err));
        out.insert(out.end(), cap.tail.begin(), cap.tail.end());
        CHECK(out == in);
    };
    // Floats with a negative zero: SQLite would make it 0.0, so it is noted.
    Bytes data(24, 0);
    data[23] = 0x80;
    check("REFR", "DATA", data);
    // Text with no terminator.
    check("WEAP", "EDID", {'A', 'b', 'c'});
    // Text with a terminator.
    check("WEAP", "EDID", {'A', 'b', 'c', 0});
    // A field the union decides by its size, and bytes past the end of the pattern.
    check("CELL", "DATA", {0x12});
    check("CELL", "DATA", {0x12, 0x34});
    check("CELL", "DATA", {0x12, 0x34, 0x56, 0x78, 0x9A});
    // A localized name: only its string ID is in the file.
    check("WEAP", "FULL", {0x21, 0x43, 0x65, 0x87}, true);
}

// --- upgrade-le --------------------------------------------------------------

Bytes F32Bytes(float f) {
    Bytes b(4);
    std::memcpy(b.data(), &f, 4);
    return b;
}
// ---- lists, counts and items of several subrecords ------------------------------

Bytes U32Bytes(uint32_t v) {
    Bytes b;
    U32(&b, v);
    return b;
}

Bytes Tes4WithSkyrim() {
    return Rec("TES4", 0, 0, Join({Sub("HEDR", Hedr(1.71f, 2, 0x801)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0))}));
}

// A plugin with one record of its own, Test.esp:000800.
Bytes OneRecord(const char* type, const Bytes& body, uint32_t flags = 0) {
    return Join({Tes4WithSkyrim(), Group(Label(type), 0, Rec(type, flags, 0x01000800, body))});
}

// A record's subrecords in a written file: signature and bytes.
std::vector<std::pair<std::string, Bytes>> SubsOf(const Bytes& file, uint32_t id) {
    std::vector<std::pair<std::string, Bytes>> out;
    std::string err;
    auto d = Document::FromMemory(file.data(), file.size(), "Test.esp", &err);
    if (!d) return out;
    const auto* found = d->Find(id);
    if (!found || found->empty()) return out;
    const Node* n = d->At((*found)[0]);
    Bytes scratch;
    const uint8_t* body;
    size_t size;
    if (!Document::PlainBody(*n, &scratch, &body, &size)) return out;
    ParsedBody p = ParseBody(body, size);
    for (const SubView& s : p.subs) out.emplace_back(SigText(s.sig), Bytes(s.data, s.data + s.size));
    return out;
}

std::string SigsOf(const Bytes& file, uint32_t id) {
    std::string s;
    for (const auto& sub : SubsOf(file, id)) s += (s.empty() ? "" : " ") + sub.first;
    return s;
}

// The n-th occurrence of a subrecord, read as a little-endian number of its first bytes (up to 4).
int64_t NumOf(const Bytes& file, uint32_t id, const char* sig, int nth = 0) {
    for (const auto& sub : SubsOf(file, id)) {
        if (sub.first != sig || nth-- > 0) continue;
        uint32_t v = 0;
        for (size_t i = 0; i < sub.second.size() && i < 4; ++i) v |= static_cast<uint32_t>(sub.second[i]) << (8 * i);
        return v;
    }
    return -1;
}

Bytes BytesOf(const Bytes& file, uint32_t id, const char* sig, int nth = 0) {
    for (const auto& sub : SubsOf(file, id))
        if (sub.first == sig && nth-- == 0) return sub.second;
    return {};
}

bool HasWarning(const OpResult& r, const char* text) {
    for (const auto& w : r.warnings)
        if (w.find(text) != std::string::npos) return true;
    return false;
}

void TestBoolIsNoNumber() {
    // true / false fit a bool value only; a number field refuses them and nothing changes.
    Bytes in = SamplePlugin();
    Fixture f(in);
    OpResult r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"DATA.value","value":true})"));
    CHECK(!r.ok && r.code == "bad_value");
    r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"DATA.value","value":false})"));
    CHECK(!r.ok && r.code == "bad_value");
    CHECK(Same(f.Out(), in));
}

void TestPerkCount() {
    const uint32_t id = 0x01000800;
    Bytes perk1 = Join({U32Bytes(0x00012345), Bytes{1, 0, 0, 0}});
    Bytes perk2 = Join({U32Bytes(0x00012346), Bytes{1, 0, 0, 0}});
    Bytes body = Join({Sub("EDID", Str("Npc")), Sub("PRKZ", U32Bytes(2)), Sub("PRKR", perk1), Sub("PRKR", perk2), Sub("AIDT", Bytes(20, 0))});
    Fixture f(OneRecord("NPC_", body));
    OpResult r = f.ed->Apply(Op(R"({"op":"add-sub","form":"Test.esp:000800","sig":"PRKR","raw":"4723010001000000"})"));
    CHECK(r.ok);
    CHECK(NumOf(f.Out(), id, "PRKZ") == 3);
    CHECK(SigsOf(f.Out(), id) == "EDID PRKZ PRKR PRKR PRKR AIDT");
    r = f.ed->Apply(Op(R"({"op":"remove-sub","form":"Test.esp:000800","sig":"PRKR","occurrence":0})"));
    CHECK(r.ok);
    CHECK(NumOf(f.Out(), id, "PRKZ") == 2);
    r = f.ed->Apply(Op(R"({"op":"remove-sub","form":"Test.esp:000800","sig":"PRKZ"})"));
    CHECK(!r.ok && r.code == "linked_subrecord");
    // The first perk brings its count, where the Creation Kit writes it.
    Fixture g(OneRecord("NPC_", Join({Sub("EDID", Str("Npc")), Sub("AIDT", Bytes(20, 0))})));
    r = g.ed->Apply(Op(R"({"op":"add-sub","form":"Test.esp:000800","sig":"PRKR","raw":"4723010001000000"})"));
    CHECK(r.ok);
    CHECK(SigsOf(g.Out(), id) == "EDID PRKZ PRKR AIDT");
    CHECK(NumOf(g.Out(), id, "PRKZ") == 1);
}

void TestCountOverflow() {
    // A one-byte count holds 255: the 256th item is refused, nothing changes.
    Bytes ids;
    for (uint32_t i = 0; i < 255; ++i) U32(&ids, 0x00012000 + i);
    Bytes idlm = Join({Sub("EDID", Str("Marker")), Sub("IDLF", Bytes{0}), Sub("IDLC", Bytes{255}), Sub("IDLT", Bytes(4, 0)), Sub("IDLA", ids)});
    Bytes in = OneRecord("IDLM", idlm);
    Fixture f(in);
    OpResult r = f.ed->Apply(Op(R"({"op":"add-item","form":"Test.esp:000800","sig":"IDLA","item":"Skyrim.esm:013000"})"));
    CHECK(!r.ok && r.code == "count_overflow");
    CHECK(Same(f.Out(), in));
    Bytes lvli = Join({Sub("EDID", Str("List")), Sub("LVLD", Bytes{0}), Sub("LVLF", Bytes{1}), Sub("LLCT", Bytes{255})});
    for (uint32_t i = 0; i < 255; ++i) lvli = Join({lvli, Sub("LVLO", Join({Bytes{1, 0, 0, 0}, U32Bytes(0x00012000 + i), Bytes{1, 0, 0, 0}}))});
    Bytes in2 = OneRecord("LVLI", lvli);
    Fixture g(in2);
    r = g.ed->Apply(Op(R"({"op":"add-sub","form":"Test.esp:000800","sig":"LVLO","raw":"010000000030010001000000"})"));
    CHECK(!r.ok && r.code == "count_overflow");
    CHECK(Same(g.Out(), in2));
}

void TestStoryNodeCount() {
    // SMQN: QNAM counts the NNAM quests, and the Creation Kit always writes it.
    const uint32_t id = 0x01000800;
    Bytes body = Join({Sub("EDID", Str("Node")), Sub("QNAM", U32Bytes(2)), Sub("NNAM", U32Bytes(0x00012345)), Sub("NNAM", U32Bytes(0x00012346))});
    Fixture f(OneRecord("SMQN", body));
    OpResult r = f.ed->Apply(Op(R"({"op":"remove-sub","form":"Test.esp:000800","sig":"NNAM","occurrence":1})"));
    CHECK(r.ok);
    CHECK(NumOf(f.Out(), id, "QNAM") == 1);
    r = f.ed->Apply(Op(R"({"op":"remove-sub","form":"Test.esp:000800","sig":"NNAM"})"));
    CHECK(r.ok);
    CHECK(SigsOf(f.Out(), id) == "EDID QNAM");
    CHECK(NumOf(f.Out(), id, "QNAM") == 0);
}

void TestEffectTakesItsConditions() {
    const uint32_t id = 0x01000800;
    Bytes body = Join({Sub("EDID", Str("Ench")), Sub("ENIT", Bytes(36, 0)), Sub("EFID", U32Bytes(0x00012345)), Sub("EFIT", Bytes(12, 0)),
                       Sub("CTDA", Bytes(32, 1)), Sub("CIS1", Str("x")), Sub("EFID", U32Bytes(0x00012346)), Sub("EFIT", Bytes(12, 0)),
                       Sub("CTDA", Bytes(32, 2))});
    Fixture f(OneRecord("ENCH", body));
    OpResult r = f.ed->Apply(Op(R"({"op":"remove-sub","form":"Test.esp:000800","sig":"EFID","occurrence":0})"));
    CHECK(r.ok);
    CHECK(SigsOf(f.Out(), id) == "EDID ENIT EFID EFIT CTDA");
    CHECK(NumOf(f.Out(), id, "EFID") == 0x00012346);
    CHECK(BytesOf(f.Out(), id, "CTDA") == Bytes(32, 2));
    Fixture g(OneRecord("ENCH", body));
    r = g.ed->Apply(Op(R"({"op":"remove-sub","form":"Test.esp:000800","sig":"EFID","occurrence":1})"));
    CHECK(r.ok);
    CHECK(SigsOf(g.Out(), id) == "EDID ENIT EFID EFIT CTDA CIS1");
}

void TestGroupItemsRemoved() {
    // remove-sub of an item's first subrecord takes the whole item: a faction rank, a quest stage, objective or alias,
    // a dialogue response, a perk entry (the shapes every Bethesda record has).
    const uint32_t id = 0x01000800;
    Bytes fact = Join({Sub("EDID", Str("Fact")), Sub("DATA", U32Bytes(0)), Sub("CRVA", Bytes(20, 0)), Sub("RNAM", U32Bytes(0)), Sub("MNAM", Str("Rank0 male")),
                       Sub("FNAM", Str("Rank0 female")), Sub("RNAM", U32Bytes(1)), Sub("MNAM", Str("Rank1 male")), Sub("FNAM", Str("Rank1 female")),
                       Sub("VENV", Bytes(12, 0))});
    Fixture f(OneRecord("FACT", fact));
    OpResult r = f.ed->Apply(Op(R"({"op":"remove-sub","form":"Test.esp:000800","sig":"RNAM","occurrence":1})"));
    CHECK(r.ok);
    CHECK(SigsOf(f.Out(), id) == "EDID DATA CRVA RNAM MNAM FNAM VENV");
    CHECK(BytesOf(f.Out(), id, "MNAM") == Str("Rank0 male"));
    r = f.ed->Apply(Op(R"({"op":"remove-sub","form":"Test.esp:000800","sig":"RNAM"})"));
    CHECK(r.ok);
    CHECK(SigsOf(f.Out(), id) == "EDID DATA CRVA VENV");

    Bytes qust = Join({Sub("EDID", Str("Quest")), Sub("DNAM", Bytes(12, 0)), Sub("NEXT", Bytes{}), Sub("CTDA", Bytes(32, 1)), Sub("INDX", Bytes(4, 0)),
                       Sub("QSDT", Bytes{0}), Sub("CNAM", Str("log 0")), Sub("INDX", Bytes{10, 0, 0, 0}), Sub("QSDT", Bytes{0}), Sub("CTDA", Bytes(32, 2)),
                       Sub("CNAM", Str("log 10")), Sub("QOBJ", Bytes{10, 0}), Sub("FNAM", U32Bytes(0)), Sub("NNAM", Str("Obj 10")),
                       Sub("QSTA", Bytes(8, 0)), Sub("CTDA", Bytes(32, 3)), Sub("QOBJ", Bytes{20, 0}), Sub("FNAM", U32Bytes(0)), Sub("NNAM", Str("Obj 20")),
                       Sub("ANAM", U32Bytes(2)), Sub("ALST", U32Bytes(0)), Sub("ALID", Str("A0")), Sub("FNAM", U32Bytes(0)), Sub("CTDA", Bytes(32, 4)),
                       Sub("VTCK", U32Bytes(0)), Sub("ALED", Bytes{}), Sub("ALLS", U32Bytes(1)), Sub("ALID", Str("A1")), Sub("FNAM", U32Bytes(0)),
                       Sub("ALED", Bytes{})});
    Fixture q(OneRecord("QUST", qust));
    r = q.ed->Apply(Op(R"({"op":"remove-sub","form":"Test.esp:000800","sig":"INDX","occurrence":1})"));
    CHECK(r.ok);
    CHECK(SigsOf(q.Out(), id) == "EDID DNAM NEXT CTDA INDX QSDT CNAM QOBJ FNAM NNAM QSTA CTDA QOBJ FNAM NNAM ANAM ALST ALID FNAM CTDA VTCK ALED ALLS ALID FNAM ALED");
    r = q.ed->Apply(Op(R"({"op":"remove-sub","form":"Test.esp:000800","sig":"QOBJ","occurrence":0})"));
    CHECK(r.ok);
    CHECK(SigsOf(q.Out(), id) == "EDID DNAM NEXT CTDA INDX QSDT CNAM QOBJ FNAM NNAM ANAM ALST ALID FNAM CTDA VTCK ALED ALLS ALID FNAM ALED");
    CHECK(BytesOf(q.Out(), id, "NNAM") == Str("Obj 20"));
    r = q.ed->Apply(Op(R"({"op":"remove-sub","form":"Test.esp:000800","sig":"ALST"})"));
    CHECK(r.ok);
    CHECK(SigsOf(q.Out(), id) == "EDID DNAM NEXT CTDA INDX QSDT CNAM QOBJ FNAM NNAM ANAM ALLS ALID FNAM ALED");
    r = q.ed->Apply(Op(R"({"op":"remove-sub","form":"Test.esp:000800","sig":"ALLS"})"));
    CHECK(r.ok);
    r = q.ed->Apply(Op(R"({"op":"remove-sub","form":"Test.esp:000800","sig":"QOBJ"})"));
    CHECK(r.ok);
    r = q.ed->Apply(Op(R"({"op":"remove-sub","form":"Test.esp:000800","sig":"INDX"})"));
    CHECK(r.ok);
    CHECK(SigsOf(q.Out(), id) == "EDID DNAM NEXT CTDA ANAM");

    Bytes info = Join({Sub("ENAM", Bytes(4, 0)), Sub("CNAM", Bytes{0}), Sub("TRDT", Bytes(24, 0)), Sub("NAM1", Str("one")), Sub("NAM2", Str("")),
                       Sub("NAM3", Str("")), Sub("TRDT", Bytes(24, 1)), Sub("NAM1", Str("two")), Sub("NAM2", Str("")), Sub("NAM3", Str("")),
                       Sub("CTDA", Bytes(32, 0))});
    Fixture i(OneRecord("INFO", info));
    r = i.ed->Apply(Op(R"({"op":"remove-sub","form":"Test.esp:000800","sig":"TRDT","occurrence":0})"));
    CHECK(r.ok);
    CHECK(SigsOf(i.Out(), id) == "ENAM CNAM TRDT NAM1 NAM2 NAM3 CTDA");
    CHECK(BytesOf(i.Out(), id, "NAM1") == Str("two"));

    Bytes perk = Join({Sub("EDID", Str("Perk")), Sub("DATA", Bytes(5, 0)), Sub("PRKE", Bytes{2, 0, 0}), Sub("DATA", Bytes{1, 2, 3}), Sub("PRKC", Bytes{0}),
                       Sub("CTDA", Bytes(32, 0)), Sub("EPFT", Bytes{1}), Sub("EPFD", U32Bytes(0)), Sub("PRKF", Bytes{}), Sub("PRKE", Bytes{0, 0, 0}),
                       Sub("DATA", Bytes(8, 0)), Sub("PRKF", Bytes{})});
    Fixture p(OneRecord("PERK", perk));
    r = p.ed->Apply(Op(R"({"op":"remove-sub","form":"Test.esp:000800","sig":"PRKE","occurrence":0})"));
    CHECK(r.ok);
    CHECK(SigsOf(p.Out(), id) == "EDID DATA PRKE DATA PRKF");
    // A new entry after an entry goes past its PRKF.
    r = p.ed->Apply(Op(R"({"op":"add-sub","form":"Test.esp:000800","sig":"PRKE","raw":"000000","after":"PRKE"})"));
    CHECK(r.ok);
    CHECK(SigsOf(p.Out(), id) == "EDID DATA PRKE DATA PRKF PRKE");
    // With a VMAD that has no fragments: nothing names the entry, nothing else changes.
    Fixture pv(OneRecord("PERK", Join({Sub("EDID", Str("Perk")), Sub("VMAD", Bytes{5, 0, 2, 0, 0, 0}), Sub("DATA", Bytes(5, 0)), Sub("PRKE", Bytes{2, 0, 0}),
                                        Sub("DATA", Bytes{1, 2, 3}), Sub("PRKF", Bytes{})})));
    r = pv.ed->Apply(Op(R"({"op":"remove-sub","form":"Test.esp:000800","sig":"PRKE"})"));
    CHECK(r.ok && r.warnings.empty());
    CHECK(SigsOf(pv.Out(), id) == "EDID VMAD DATA");
}

std::string HexText(const Bytes& b);

void TestAddSubEmptyVmad() {
    // add-sub VMAD with no value: an empty script list (version 5, object format 2, no scripts), as the Creation Kit
    // writes one; a type whose VMAD has a fragment part: refused.
    const uint32_t id = 0x01000800;
    Fixture f(OneRecord("ACTI", Join({Sub("EDID", Str("Act")), Sub("MODL", Str("a.nif"))})));
    OpResult r = f.ed->Apply(Op(R"({"op":"add-sub","form":"Test.esp:000800","sig":"VMAD"})"));
    CHECK(r.ok);
    CHECK(BytesOf(f.Out(), id, "VMAD") == (Bytes{5, 0, 2, 0, 0, 0}));
    CHECK(SigsOf(f.Out(), id) == "EDID VMAD MODL");
    Bytes q = OneRecord("QUST", Join({Sub("EDID", Str("Quest")), Sub("DNAM", Bytes(12, 0))}));
    Fixture g(q);
    r = g.ed->Apply(Op(R"({"op":"add-sub","form":"Test.esp:000800","sig":"VMAD"})"));
    CHECK(!r.ok && r.code == "bad_value");
    CHECK(Same(g.Out(), q));
}

void TestAddSubOccurrence() {
    // add-sub with after / before and occurrence: placed at that one; occurrence alone, or past the last: refused.
    const uint32_t id = 0x01000800;
    Bytes body = Join({Sub("EDID", Str("Recipe")), Sub("CTDA", Bytes(32, 1)), Sub("CTDA", Bytes(32, 2)), Sub("CTDA", Bytes(32, 3)), Sub("CNAM", U32Bytes(0x00012345)),
                       Sub("NAM1", Bytes{1, 0})});
    Bytes in = OneRecord("COBJ", body);
    for (int k = 0; k < 3; ++k) {
        Fixture f(in);
        std::string op = "{\"op\":\"add-sub\",\"form\":\"Test.esp:000800\",\"sig\":\"CTDA\",\"raw\":\"" + HexText(Bytes(32, 9)) +
                         "\",\"after\":\"CTDA\",\"occurrence\":" + std::to_string(k) + "}";
        OpResult r = f.ed->Apply(Op(op.c_str()));
        CHECK(r.ok);
        CHECK(BytesOf(f.Out(), id, "CTDA", k + 1) == Bytes(32, 9));
        Fixture g(in);
        op = "{\"op\":\"add-sub\",\"form\":\"Test.esp:000800\",\"sig\":\"CTDA\",\"raw\":\"" + HexText(Bytes(32, 9)) + "\",\"before\":\"CTDA\",\"occurrence\":" +
             std::to_string(k) + "}";
        r = g.ed->Apply(Op(op.c_str()));
        CHECK(r.ok);
        CHECK(BytesOf(g.Out(), id, "CTDA", k) == Bytes(32, 9));
    }
    Fixture h(in);
    OpResult r = h.ed->Apply(Op(R"({"op":"add-sub","form":"Test.esp:000800","sig":"CTDA","raw":"00","after":"CTDA","occurrence":3})"));
    CHECK(!r.ok && r.code == "not_found");
    r = h.ed->Apply(Op(R"({"op":"add-sub","form":"Test.esp:000800","sig":"CTDA","raw":"00","occurrence":1})"));
    CHECK(!r.ok && r.code == "bad_op");
    CHECK(Same(h.Out(), in));
}

void TestItemsOfSeveralSubrecords() {
    const uint32_t id = 0x01000800;
    // A furniture marker is ENAM + NAM0: removing one removes both.
    Bytes furn = Join({Sub("EDID", Str("Chair")), Sub("ENAM", U32Bytes(0)), Sub("NAM0", U32Bytes(0x00020000)), Sub("ENAM", U32Bytes(1)),
                       Sub("NAM0", U32Bytes(0x00080000)), Sub("ENAM", U32Bytes(2)), Sub("NAM0", U32Bytes(0x00060000))});
    Fixture f(OneRecord("FURN", furn));
    OpResult r = f.ed->Apply(Op(R"({"op":"remove-sub","form":"Test.esp:000800","sig":"ENAM","occurrence":1})"));
    CHECK(r.ok);
    CHECK(SigsOf(f.Out(), id) == "EDID ENAM NAM0 ENAM NAM0");
    CHECK(NumOf(f.Out(), id, "NAM0", 1) == 0x00060000);
    // A new marker goes after the last one's parts; without its NAM0 that is said.
    r = f.ed->Apply(Op(R"({"op":"add-sub","form":"Test.esp:000800","sig":"ENAM","raw":"03000000","after":"ENAM"})"));
    CHECK(r.ok);
    CHECK(SigsOf(f.Out(), id) == "EDID ENAM NAM0 ENAM NAM0 ENAM");
    CHECK(HasWarning(r, "NAM0"));
    // Debris: DATA + MODT per model.
    Bytes debr = Join({Sub("EDID", Str("Debris")), Sub("DATA", Bytes{10, 'a', 0, 0}), Sub("MODT", Bytes(12, 1)), Sub("DATA", Bytes{20, 'b', 0, 0}),
                       Sub("MODT", Bytes(12, 2))});
    Fixture g(OneRecord("DEBR", debr));
    r = g.ed->Apply(Op(R"({"op":"remove-sub","form":"Test.esp:000800","sig":"DATA","occurrence":0})"));
    CHECK(r.ok);
    CHECK(SigsOf(g.Out(), id) == "EDID DATA MODT");
    CHECK(BytesOf(g.Out(), id, "MODT") == Bytes(12, 2));
    // A head part's extra part: NAM0 + NAM1.
    Bytes hdpt = Join({Sub("EDID", Str("Brows")), Sub("NAM0", U32Bytes(0)), Sub("NAM1", Str("a.tri")), Sub("NAM0", U32Bytes(1)), Sub("NAM1", Str("b.tri"))});
    Fixture h(OneRecord("HDPT", hdpt));
    r = h.ed->Apply(Op(R"({"op":"remove-sub","form":"Test.esp:000800","sig":"NAM0","occurrence":0})"));
    CHECK(r.ok);
    CHECK(SigsOf(h.Out(), id) == "EDID NAM0 NAM1");
    CHECK(BytesOf(h.Out(), id, "NAM1") == Str("b.tri"));
}

void TestSetCountRefused() {
    // A list's length follows the list; setting it alone needs force.
    Bytes in = SamplePlugin();
    Fixture f(in);
    OpResult r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"KSIZ","value":9})"));
    CHECK(!r.ok && r.code == "linked_subrecord");
    CHECK(Same(f.Out(), in));
    // The value it already holds: unchanged, as for any field (value or the same raw bytes).
    int64_t now = NumOf(in, 0x01000800, "KSIZ");
    std::string same = "{\"op\":\"set\",\"form\":\"Test.esp:000800\",\"field\":\"KSIZ\",\"value\":" + std::to_string(now) + "}";
    r = f.ed->Apply(Op(same.c_str()));
    CHECK(r.ok && !r.changes.empty() && r.changes[0].what == "unchanged");
    same = "{\"op\":\"set\",\"form\":\"Test.esp:000800\",\"field\":\"KSIZ\",\"raw\":\"" + HexText(BytesOf(in, 0x01000800, "KSIZ")) + "\"}";
    r = f.ed->Apply(Op(same.c_str()));
    CHECK(r.ok);
    CHECK(Same(f.Out(), in));
    r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"KSIZ","raw":"09000000"})"));
    CHECK(!r.ok && r.code == "linked_subrecord");
    r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"KSIZ","value":9,"force":true})"));
    CHECK(r.ok);
    CHECK(NumOf(f.Out(), 0x01000800, "KSIZ") == 9);
}

// MGEF: DATA.counter_effect_count (uint16 at 0x14) counts the ESCE subrecords.
Bytes MgefData(uint16_t count) {
    Bytes d(152, 0);
    d[0x14] = static_cast<uint8_t>(count);
    d[0x15] = static_cast<uint8_t>(count >> 8);
    d[0x16] = 0xAB;  // the unused bytes after the count stay as they are
    d[0x17] = 0xCD;
    return d;
}

std::string HexText(const Bytes& b) {
    static const char* d = "0123456789ABCDEF";
    std::string s;
    for (uint8_t c : b) {
        s += d[c >> 4];
        s += d[c & 15];
    }
    return s;
}

int MgefCount(const Bytes& file) {
    Bytes d = BytesOf(file, 0x01000800, "DATA");
    if (d.size() < 0x18 || d[0x16] != 0xAB || d[0x17] != 0xCD) return -1;
    return d[0x14] | (d[0x15] << 8);
}

void TestMgefCounterEffects() {
    const uint32_t id = 0x01000800;
    Bytes body = Join({Sub("EDID", Str("Effect")), Sub("DATA", MgefData(2)), Sub("ESCE", U32Bytes(0x00012345)), Sub("ESCE", U32Bytes(0x00012346)),
                       Sub("SNDD", Bytes{}), Sub("DNAM", Str(""))});
    Bytes in = OneRecord("MGEF", body);
    Fixture f(in);
    OpResult r = f.ed->Apply(Op(R"({"op":"add-sub","form":"Test.esp:000800","sig":"ESCE","raw":"47230100","after":"ESCE"})"));
    CHECK(r.ok);
    CHECK(SigsOf(f.Out(), id) == "EDID DATA ESCE ESCE ESCE SNDD DNAM");
    CHECK(MgefCount(f.Out()) == 3);
    r = f.ed->Apply(Op(R"({"op":"remove-sub","form":"Test.esp:000800","sig":"ESCE","occurrence":0})"));
    CHECK(r.ok);
    CHECK(MgefCount(f.Out()) == 2);
    r = f.ed->Apply(Op(R"({"op":"remove-sub","form":"Test.esp:000800","sig":"ESCE","occurrence":1})"));
    CHECK(r.ok);
    r = f.ed->Apply(Op(R"({"op":"remove-sub","form":"Test.esp:000800","sig":"ESCE"})"));
    CHECK(r.ok);
    CHECK(SigsOf(f.Out(), id) == "EDID DATA SNDD DNAM");
    CHECK(MgefCount(f.Out()) == 0);
    // The first counter effect of an effect that had none.
    r = f.ed->Apply(Op(R"({"op":"add-sub","form":"Test.esp:000800","sig":"ESCE","raw":"47230100"})"));
    CHECK(r.ok);
    CHECK(SigsOf(f.Out(), id) == "EDID DATA ESCE SNDD DNAM");
    CHECK(MgefCount(f.Out()) == 1);

    // The count alone follows the list: set needs force, as for KSIZ.
    Fixture g(in);
    r = g.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"DATA.counter_effect_count","value":9})"));
    CHECK(!r.ok && r.code == "linked_subrecord");
    CHECK(Same(g.Out(), in));
    // A whole DATA that changes the count: the same; one that keeps it: fine.
    Bytes other = MgefData(5);
    r = g.ed->Apply(Op(("{\"op\":\"set\",\"form\":\"Test.esp:000800\",\"field\":\"DATA\",\"raw\":\"" + HexText(other) + "\"}").c_str()));
    CHECK(!r.ok && r.code == "linked_subrecord");
    CHECK(Same(g.Out(), in));
    Bytes same = MgefData(2);
    same[0] = 1;
    r = g.ed->Apply(Op(("{\"op\":\"set\",\"form\":\"Test.esp:000800\",\"field\":\"DATA\",\"raw\":\"" + HexText(same) + "\"}").c_str()));
    CHECK(r.ok);
    r = g.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"DATA.counter_effect_count","value":9,"force":true})"));
    CHECK(r.ok && !r.warnings.empty());
    CHECK(MgefCount(g.Out()) == 9);
    // A DATA too short to hold the count: the list changes, the count is said not to.
    Fixture h(OneRecord("MGEF", Join({Sub("EDID", Str("Effect")), Sub("DATA", Bytes(8, 0)), Sub("ESCE", U32Bytes(0x00012345))})));
    r = h.ed->Apply(Op(R"({"op":"remove-sub","form":"Test.esp:000800","sig":"ESCE"})"));
    CHECK(r.ok && HasWarning(r, "counter_effect_count"));
}

void TestAddSubAtEndOfRun() {
    const uint32_t id = 0x01000800;
    // A new item goes after the last one of its run (and after that item's COED), not before the first.
    Bytes npc = Join({Sub("EDID", Str("Npc")), Sub("COCT", U32Bytes(2)), Sub("CNTO", Join({U32Bytes(0x00012345), U32Bytes(1)})),
                      Sub("CNTO", Join({U32Bytes(0x00012346), U32Bytes(1)})), Sub("COED", Bytes(12, 0)), Sub("AIDT", Bytes(20, 0))});
    Fixture f(OneRecord("NPC_", npc));
    OpResult r = f.ed->Apply(Op(R"({"op":"add-sub","form":"Test.esp:000800","sig":"CNTO","raw":"4723010001000000"})"));
    CHECK(r.ok);
    CHECK(SigsOf(f.Out(), id) == "EDID COCT CNTO CNTO COED CNTO AIDT");
    CHECK(NumOf(f.Out(), id, "CNTO", 2) == 0x00012347);
    CHECK(NumOf(f.Out(), id, "COCT") == 3);
    // after: an item, so past its followers.
    Fixture g(OneRecord("NPC_", npc));
    r = g.ed->Apply(Op(R"({"op":"add-sub","form":"Test.esp:000800","sig":"CNTO","raw":"4723010001000000","after":"CNTO"})"));
    CHECK(r.ok);
    CHECK(SigsOf(g.Out(), id) == "EDID COCT CNTO CNTO COED CNTO AIDT");
    // NPC_ spells, shouts and leveled spells are one SPLO run: no position to choose.
    Bytes spells = Join({Sub("EDID", Str("Npc")), Sub("SPCT", U32Bytes(2)), Sub("SPLO", U32Bytes(0x00012345)), Sub("SPLO", U32Bytes(0x00012346)),
                         Sub("AIDT", Bytes(20, 0))});
    Fixture h(OneRecord("NPC_", spells));
    r = h.ed->Apply(Op(R"({"op":"add-sub","form":"Test.esp:000800","sig":"SPLO","raw":"47230100"})"));
    CHECK(r.ok);
    CHECK(SigsOf(h.Out(), id) == "EDID SPCT SPLO SPLO SPLO AIDT");
    CHECK(NumOf(h.Out(), id, "SPLO", 2) == 0x00012347);
    CHECK(NumOf(h.Out(), id, "SPCT") == 3);
    Fixture k(OneRecord("NPC_", Join({Sub("EDID", Str("Npc")), Sub("AIDT", Bytes(20, 0))})));
    r = k.ed->Apply(Op(R"({"op":"add-sub","form":"Test.esp:000800","sig":"SPLO","raw":"47230100"})"));
    CHECK(r.ok);
    CHECK(SigsOf(k.Out(), id) == "EDID SPCT SPLO AIDT");
}

void TestIdleCount() {
    const uint32_t id = 0x01000800;
    Bytes idla = Join({U32Bytes(0x00012345), U32Bytes(0x00012346)});
    Bytes body = Join({Sub("EDID", Str("Marker")), Sub("IDLF", Bytes{0}), Sub("IDLC", Bytes{2}), Sub("IDLT", Bytes(4, 0)), Sub("IDLA", idla)});
    Fixture f(OneRecord("IDLM", body));
    OpResult r = f.ed->Apply(Op(R"({"op":"add-item","form":"Test.esp:000800","sig":"IDLA","item":"Skyrim.esm:012347"})"));
    CHECK(r.ok);
    CHECK(NumOf(f.Out(), id, "IDLC") == 3);
    CHECK(BytesOf(f.Out(), id, "IDLC").size() == 1);
    r = f.ed->Apply(Op(R"({"op":"remove-item","form":"Test.esp:000800","sig":"IDLA","item":"Skyrim.esm:012345"})"));
    CHECK(r.ok);
    CHECK(NumOf(f.Out(), id, "IDLC") == 2);
    // A package's first idle: the count goes where the Creation Kit writes it (IDLF, IDLC, IDLT, IDLA).
    Bytes pack = Join({Sub("EDID", Str("Pack")), Sub("PKDT", Bytes(12, 0)), Sub("IDLF", Bytes{0}), Sub("IDLT", Bytes(4, 0))});
    Fixture g(OneRecord("PACK", pack));
    r = g.ed->Apply(Op(R"({"op":"add-item","form":"Test.esp:000800","sig":"IDLA","item":"Skyrim.esm:012347"})"));
    CHECK(r.ok);
    CHECK(SigsOf(g.Out(), id) == "EDID PKDT IDLF IDLC IDLT IDLA");
    CHECK(NumOf(g.Out(), id, "IDLC") == 1);
}

void TestAddItemRefusals() {
    // Arrays of structures and fixed-size arrays are no FormID lists.
    Bytes clmt = OneRecord("CLMT", Join({Sub("EDID", Str("Climate")), Sub("WLST", Join({U32Bytes(0x00012345), U32Bytes(100), U32Bytes(0)}))}));
    Fixture f(clmt);
    OpResult r = f.ed->Apply(Op(R"({"op":"add-item","form":"Test.esp:000800","sig":"WLST","item":"Skyrim.esm:01E718"})"));
    CHECK(!r.ok && r.code == "not_a_list");
    CHECK(Same(f.Out(), clmt));
    Bytes wthr = OneRecord("WTHR", Join({Sub("EDID", Str("Weather")), Sub("JNAM", Bytes(512, 0))}));
    Fixture g(wthr);
    r = g.ed->Apply(Op(R"({"op":"add-item","form":"Test.esp:000800","sig":"JNAM","item":"Skyrim.esm:01E718"})"));
    CHECK(!r.ok && r.code == "not_a_list");
    Bytes npc = OneRecord("NPC_", Join({Sub("EDID", Str("Npc")), Sub("SPCT", U32Bytes(1)), Sub("SPLO", U32Bytes(0x00012345))}));
    Fixture h(npc);
    r = h.ed->Apply(Op(R"({"op":"add-item","form":"Test.esp:000800","sig":"SPLO","item":"Skyrim.esm:012346"})"));
    CHECK(!r.ok && r.code == "not_a_list");

    // The item must exist and be of a kind the list holds: own forms always, a master's with the data folder.
    auto temp = TestTemp() / L"skqeedit_tests_items";
    std::filesystem::create_directories(temp);
    {
        Bytes master = Join({Rec("TES4", 1, 0, Sub("HEDR", Hedr(1.71f, 4, 0x903))),
                             Group(Label("KYWD"), 0, Rec("KYWD", 0, 0x00000901, Sub("EDID", Str("Kw")))),
                             Group(Label("WEAP"), 0, Rec("WEAP", 0, 0x00000902, Sub("EDID", Str("Sword"))))});
        std::ofstream o(temp / L"Skyrim.esm", std::ios::binary);
        o.write(reinterpret_cast<const char*>(master.data()), static_cast<std::streamsize>(master.size()));
    }
    Bytes in = SamplePlugin();
    Fixture k(in);
    r = k.ed->Apply(Op(R"({"op":"add-item","form":"Test.esp:000800","sig":"KWDA","item":"Test.esp:000ABC"})"));
    CHECK(!r.ok && r.code == "form_missing");
    r = k.ed->Apply(Op(R"({"op":"add-item","form":"Test.esp:000800","sig":"KWDA","item":"Test.esp:000800"})"));
    CHECK(!r.ok && r.code == "wrong_type");
    // Without the data folder a master's form can't be checked: written, with a warning.
    r = k.ed->Apply(Op(R"({"op":"add-item","form":"Test.esp:000800","sig":"KWDA","item":"Skyrim.esm:000903"})"));
    CHECK(r.ok && HasWarning(r, "not checked"));
    CHECK(k.ed->Undo());
    k.ed->SetDataFolder(temp.wstring());
    r = k.ed->Apply(Op(R"({"op":"add-item","form":"Test.esp:000800","sig":"KWDA","item":"Skyrim.esm:000903"})"));
    CHECK(!r.ok && r.code == "form_missing");
    r = k.ed->Apply(Op(R"({"op":"add-item","form":"Test.esp:000800","sig":"KWDA","item":"Skyrim.esm:000902"})"));
    CHECK(!r.ok && r.code == "wrong_type");
    CHECK(Same(k.Out(), in));
    r = k.ed->Apply(Op(R"({"op":"add-item","form":"Test.esp:000800","sig":"KWDA","item":"Skyrim.esm:000901"})"));
    CHECK(r.ok && r.warnings.empty());
    std::filesystem::remove_all(temp);

    // A quest's alias keyword lists: which one must be named; its own count follows.
    const uint32_t id = 0x01000800;
    Bytes qust = Join({Sub("EDID", Str("Quest")), Sub("ALST", U32Bytes(0)), Sub("KSIZ", U32Bytes(1)), Sub("KWDA", U32Bytes(0x00012345)), Sub("ALED", Bytes{}),
                       Sub("ALST", U32Bytes(1)), Sub("KSIZ", U32Bytes(1)), Sub("KWDA", U32Bytes(0x00012346)), Sub("ALED", Bytes{})});
    Bytes qin = OneRecord("QUST", qust);
    Fixture q(qin);
    r = q.ed->Apply(Op(R"({"op":"add-item","form":"Test.esp:000800","sig":"KWDA","item":"Skyrim.esm:012347"})"));
    CHECK(!r.ok && r.code == "ambiguous_field");
    CHECK(Same(q.Out(), qin));
    r = q.ed->Apply(Op(R"({"op":"add-item","form":"Test.esp:000800","sig":"KWDA","item":"Skyrim.esm:012347","occurrence":1})"));
    CHECK(r.ok);
    CHECK(NumOf(q.Out(), id, "KSIZ", 0) == 1 && NumOf(q.Out(), id, "KSIZ", 1) == 2);
    CHECK(BytesOf(q.Out(), id, "KWDA", 0).size() == 4 && BytesOf(q.Out(), id, "KWDA", 1).size() == 8);
    r = q.ed->Apply(Op(R"({"op":"remove-item","form":"Test.esp:000800","sig":"KWDA","item":"Skyrim.esm:012345","occurrence":0})"));
    CHECK(r.ok);
    CHECK(SigsOf(q.Out(), id) == "EDID ALST ALED ALST KSIZ KWDA ALED");
}

// ---- records: groups, flags, new records ------------------------------------------

// The groups a record sits in, innermost first: (type, label).
std::vector<std::pair<uint32_t, uint32_t>> GroupsOf(const Bytes& file, uint32_t id) {
    std::vector<std::pair<uint32_t, uint32_t>> out;
    std::string err;
    auto d = Document::FromMemory(file.data(), file.size(), "Test.esp", &err);
    if (!d) return out;
    const auto* found = d->Find(id);
    if (!found || found->empty()) return out;
    std::vector<const Node*> chain;
    d->At((*found)[0], &chain);
    for (size_t i = chain.size() - 1; i-- > 1;) out.emplace_back(chain[i]->groupType(), chain[i]->groupLabel());
    return out;
}

std::string Tes4SigsOf(const Bytes& file) {
    std::string err, s;
    auto d = Document::FromMemory(file.data(), file.size(), "Test.esp", &err);
    if (!d) return s;
    Bytes scratch;
    const uint8_t* body;
    size_t size;
    if (!Document::PlainBody(*d->tes4(), &scratch, &body, &size)) return s;
    for (const SubView& sv : ParseBody(body, size).subs) s += (s.empty() ? "" : " ") + SigText(sv.sig);
    return s;
}

uint32_t FlagsOf(const Bytes& file, uint32_t id) {
    std::string err;
    auto p = Plugin::FromMemory(file.data(), file.size(), "Test.esp", g_catalog, &err);
    const Record* r = p ? p->Find(id) : nullptr;
    return r ? r->flags : 0xFFFFFFFF;
}

void TestBlockOrder() {
    // Interior cells' blocks and sub-blocks come out 0 to 9, whatever order the cells were added in.
    Bytes tes4 = Rec("TES4", 0, 0, Join({Sub("HEDR", Hedr(1.71f, 0, 0x5900)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0))}));
    Fixture f(tes4);
    for (int i = 0; i < 7; ++i) CHECK(f.ed->Apply(Op(R"({"op":"add-record","type":"CELL"})")).ok);
    Bytes out = f.Out();
    std::string err;
    auto d = Document::FromMemory(out.data(), out.size(), "Test.esp", &err);
    CHECK(d != nullptr);
    if (!d) return;
    const Node* cells = nullptr;
    for (const auto& c : d->root().children)
        if (c->isGroup && c->groupType() == 0 && c->groupLabel() == Label("CELL")) cells = c.get();
    CHECK(cells != nullptr);
    if (!cells) return;
    std::vector<uint32_t> blocks;
    for (const auto& b : cells->children) {
        blocks.push_back(b->groupLabel());
        uint32_t last = 0;
        for (const auto& s : b->children) {
            CHECK(s->groupLabel() >= last);
            last = s->groupLabel();
        }
    }
    CHECK((blocks == std::vector<uint32_t>{0, 4, 5, 6, 7, 8, 9}));
}

void TestPersistentRegroup() {
    // Interior: the reference moves between its cell's persistent (8) and temporary (9) groups.
    Bytes in = SamplePlugin();
    Fixture f(in);
    OpResult r = f.ed->Apply(Op(R"({"op":"set-flags","form":"Test.esp:000802","set":"0x400"})"));
    CHECK(r.ok);
    auto groups = GroupsOf(f.Out(), 0x01000802);
    CHECK(!groups.empty() && groups[0].first == 8 && groups[0].second == 0x01000801);
    CHECK(groups.size() > 1 && groups[1].first == 6);
    CHECK((FlagsOf(f.Out(), 0x01000802) & 0x400) != 0);
    r = f.ed->Apply(Op(R"({"op":"set-flags","form":"Test.esp:000802","clear":"0x400"})"));
    CHECK(r.ok);
    groups = GroupsOf(f.Out(), 0x01000802);
    CHECK(!groups.empty() && groups[0].first == 9);
    CHECK(FlagsOf(f.Out(), 0x01000802) == 0);
    {
        // The emptied persistent group is gone.
        Bytes o = f.Out();
        std::string err;
        auto d = Document::FromMemory(o.data(), o.size(), "Test.esp", &err);
        const auto* found = d ? d->Find(0x01000802) : nullptr;
        std::vector<const Node*> chain;
        if (found) d->At((*found)[0], &chain);
        CHECK(chain.size() >= 3 && chain[chain.size() - 3]->children.size() == 1);
    }

    // An override in an ESM-flagged plugin: its ONAM entry goes when it turns persistent, and comes back.
    Bytes tes4 = Rec("TES4", 1, 0, Join({Sub("HEDR", Hedr(1.71f, 6, 0x800)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0)),
                                         Sub("ONAM", U32Bytes(0x00012345)), Sub("INTV", U32Bytes(1))}));
    Bytes refr = Join({Sub("NAME", U32Bytes(0x00000F00)), Sub("DATA", Bytes(24, 0))});
    Bytes cell = Join({Sub("EDID", Str("Cell")), Sub("DATA", Bytes{1, 0})});
    Bytes kids = Group(0x00000900, 6, Group(0x00000900, 9, Rec("REFR", 0, 0x00012345, refr)));
    Bytes esm = Join({tes4, Group(Label("CELL"), 0, Group(4, 2, Group(0, 3, Join({Rec("CELL", 0, 0x00000900, cell), kids}))))});
    Fixture g(esm, "Test.esm");
    r = g.ed->Apply(Op(R"({"op":"set-flags","form":"Skyrim.esm:012345","set":"0x400"})"));
    CHECK(r.ok);
    CHECK(Tes4SigsOf(g.Out()) == "HEDR MAST DATA INTV");
    CHECK(!GroupsOf(g.Out(), 0x00012345).empty() && GroupsOf(g.Out(), 0x00012345)[0].first == 8);
    r = g.ed->Apply(Op(R"({"op":"set-flags","form":"Skyrim.esm:012345","clear":"0x400"})"));
    CHECK(r.ok);
    CHECK(Tes4SigsOf(g.Out()) == "HEDR MAST DATA ONAM INTV");
    CHECK(!GroupsOf(g.Out(), 0x00012345).empty() && GroupsOf(g.Out(), 0x00012345)[0].first == 9);

    // Exterior: into the world's persistent cell (TestExteriorPersistentRegroup). A master's world whose
    // persistent cell can't be looked up (no data folder): refused, force sets the flag only.
    Bytes wrld = Sub("EDID", Str("World"));
    Bytes ext = Join({Rec("CELL", 0, 0x00000801, Sub("XCLC", Bytes(12, 0))),
                      Group(0x00000801, 6, Group(0x00000801, 9, Rec("REFR", 0, 0x00000802, refr)))});
    Bytes world = Join({Rec("WRLD", 0, 0x00000800, wrld), Group(0x00000800, 1, Group(0, 4, Group(0, 5, ext)))});
    Bytes extIn = Join({Tes4WithSkyrim(), Group(Label("WRLD"), 0, world)});
    Fixture h(extIn);
    r = h.ed->Apply(Op(R"({"op":"set-flags","form":"Skyrim.esm:000802","set":"0x400"})"));
    CHECK(!r.ok && r.code == "needs_data");
    CHECK(Same(h.Out(), extIn));
    r = h.ed->Apply(Op(R"({"op":"set-flags","form":"Skyrim.esm:000802","set":"0x400","force":true})"));
    CHECK(r.ok && !r.warnings.empty());
    CHECK(!GroupsOf(h.Out(), 0x00000802).empty() && GroupsOf(h.Out(), 0x00000802)[0].first == 9);
    CHECK((FlagsOf(h.Out(), 0x00000802) & 0x400) != 0);
}

void TestExteriorCells() {
    Fixture f(Tes4WithSkyrim());
    CHECK(f.ed->Apply(Op(R"({"op":"add-record","type":"WRLD","edid":"World"})")).ok);  // 000801
    // An exterior cell's XCLC holds its grid.
    OpResult r = f.ed->Apply(Op(R"({"op":"add-record","type":"CELL","edid":"Ext","parent":"Test.esp:000801","grid":[3,-2]})"));
    CHECK(r.ok);  // 000802
    CHECK(BytesOf(f.Out(), 0x01000802, "XCLC") == Join({U32Bytes(3), U32Bytes(0xFFFFFFFE), U32Bytes(0)}));
    r = f.ed->Apply(Op(R"({"op":"add-record","type":"CELL","parent":"Test.esp:000801","grid":[1,1],"subs":[{"sig":"XCLC","raw":"020000000100000000000000"}]})"));
    CHECK(!r.ok && r.code == "bad_op");
    // One persistent cell per world.
    r = f.ed->Apply(Op(R"({"op":"add-record","type":"CELL","edid":"P1","parent":"Test.esp:000801","persistentCell":true})"));
    CHECK(r.ok);  // 000803
    CHECK((FlagsOf(f.Out(), 0x01000803) & 0x400) != 0);
    CHECK(BytesOf(f.Out(), 0x01000803, "XCLC").empty());
    r = f.ed->Apply(Op(R"({"op":"add-record","type":"CELL","edid":"P2","parent":"Test.esp:000801","persistentCell":true})"));
    CHECK(!r.ok && r.code == "persistent_cell_exists");
    // One LAND per exterior cell.
    r = f.ed->Apply(Op(R"({"op":"add-record","type":"LAND","parent":"Test.esp:000802"})"));
    CHECK(r.ok);
    r = f.ed->Apply(Op(R"({"op":"add-record","type":"LAND","parent":"Test.esp:000802"})"));
    CHECK(!r.ok && r.code == "already_here");
    // None in an interior cell.
    Fixture g(SamplePlugin());
    r = g.ed->Apply(Op(R"({"op":"add-record","type":"LAND","parent":"Test.esp:000801"})"));
    CHECK(!r.ok && r.code == "bad_parent");
}

void TestAddRecordRefusals() {
    Bytes in = SamplePlugin();
    Fixture f(in);
    OpResult r = f.ed->Apply(Op(R"({"op":"add-record","type":"PLYR","edid":"x"})"));
    CHECK(!r.ok && r.code == "bad_op");
    r = f.ed->Apply(Op(R"({"op":"add-record","type":"NAVI"})"));
    CHECK(!r.ok && r.code == "bad_op");
    r = f.ed->Apply(Op(R"({"op":"add-record","type":"GMST"})"));
    CHECK(!r.ok && r.code == "gmst_edid");
    r = f.ed->Apply(Op(R"({"op":"add-record","type":"GMST","edid":""})"));
    CHECK(!r.ok && r.code == "gmst_edid");
    // A top-level type takes no parent.
    r = f.ed->Apply(Op(R"({"op":"add-record","type":"WEAP","edid":"w","parent":"Test.esp:000801"})"));
    CHECK(!r.ok && r.code == "bad_parent");
    // Editor IDs are unique in the plugin, without regard to case.
    r = f.ed->Apply(Op(R"({"op":"add-record","type":"GLOB","edid":"testsword"})"));
    CHECK(!r.ok && r.code == "duplicate_edid");
    r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"EDID","value":"TestCell"})"));
    CHECK(!r.ok && r.code == "duplicate_edid");
    CHECK(Same(f.Out(), in));
    r = f.ed->Apply(Op(R"({"op":"add-record","type":"GLOB","edid":"Fresh"})"));
    CHECK(r.ok);
    r = f.ed->Apply(Op(R"({"op":"add-record","type":"GMST","edid":"fMyValue"})"));
    CHECK(r.ok);
    // A GMST override keeps its EDID: that is what it overrides.
    Bytes gmst = Join({Tes4WithSkyrim(), Group(Label("GMST"), 0, Rec("GMST", 0, 0x00000E9D, Join({Sub("EDID", Str("fOld")), Sub("DATA", Bytes(4, 0))})))});
    Fixture g(gmst);
    r = g.ed->Apply(Op(R"({"op":"set","form":"Skyrim.esm:000E9D","field":"EDID","value":"fNew"})"));
    CHECK(!r.ok && r.code == "gmst_edid");
    r = g.ed->Apply(Op(R"({"op":"set","form":"Skyrim.esm:000E9D","field":"EDID","value":"fNew","force":true})"));
    CHECK(r.ok);
}

void TestEmptyEditorId() {
    // The Creation Kit writes no EDID for an empty editor ID: never a one-byte EDID.
    Fixture f(SamplePlugin());
    OpResult r = f.ed->Apply(Op(R"({"op":"add-record","type":"WEAP","edid":""})"));
    CHECK(r.ok);
    CHECK(SigsOf(f.Out(), 0x01000803).find("EDID") == std::string::npos);
    r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"EDID","value":""})"));
    CHECK(r.ok);
    CHECK(SigsOf(f.Out(), 0x01000800) == "FULL KSIZ KWDA DATA");
}

void TestObjectIdExhaustion() {
    // The last object ID is FFFFFF: after it, refused, never wrapped back to 000800.
    Bytes tes4 = Rec("TES4", 0, 0, Join({Sub("HEDR", Hedr(1.71f, 0, 0xFFFFFE)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0))}));
    Fixture f(tes4);
    OpResult r = f.ed->Apply(Op(R"({"op":"add-record","type":"GLOB","edid":"A"})"));
    CHECK(r.ok && r.newForm == "Test.esp:FFFFFE");
    r = f.ed->Apply(Op(R"({"op":"add-record","type":"GLOB","edid":"B"})"));
    CHECK(r.ok && r.newForm == "Test.esp:FFFFFF");
    Bytes before = f.Out();
    r = f.ed->Apply(Op(R"({"op":"add-record","type":"GLOB","edid":"C"})"));
    CHECK(!r.ok && r.code == "id_exhausted");
    CHECK(Same(f.Out(), before));
}

void TestDeletedCellIsPlain() {
    // A deleted CELL override keeps its body, written plain: the compressed flag goes.
    Bytes plain = Join({Sub("EDID", Str("SomeCell")), Sub("DATA", Bytes{1, 0}), Sub("XCLL", Bytes(92, 7))});
    Bytes z;
    CHECK(ZlibDeflate(plain.data(), plain.size(), &z));
    Bytes body = U32Bytes(static_cast<uint32_t>(plain.size()));
    body.insert(body.end(), z.begin(), z.end());
    Bytes in = Join({Tes4WithSkyrim(), Group(Label("CELL"), 0, Group(4, 2, Group(0, 3, Rec("CELL", kFlagCompressed, 0x00000900, body))))});
    Fixture f(in);
    OpResult r = f.ed->Apply(Op(R"({"op":"delete-record","form":"Skyrim.esm:000900"})"));
    CHECK(r.ok);
    uint32_t flags = FlagsOf(f.Out(), 0x00000900);
    CHECK((flags & kFlagDeleted) != 0 && (flags & kFlagCompressed) == 0);
    CHECK(SigsOf(f.Out(), 0x00000900) == "EDID DATA XCLL");
}

void TestDiffShowsVcBytes() {
    // skqe diff --raw names a record whose header's version-control bytes alone differ (skqe.exe beside this test).
    auto exe = ToolPath(L"skqe");
    if (!std::filesystem::exists(exe)) {
        SKIP_TEST("no skqe.exe beside the test");
        return;
    }
    auto temp = TestTemp() / L"skqeedit_tests_vc";
    std::filesystem::create_directories(temp / L"a");
    std::filesystem::create_directories(temp / L"b");
    Bytes a = SamplePlugin();
    Bytes b = a;
    // The WEAP record: its header starts where "WEAP" is followed by its size, past the WEAP group header.
    std::string text(b.begin(), b.end());
    size_t grp = text.find("WEAP");
    size_t rec = text.find("WEAP", grp + 4);
    CHECK(rec != std::string::npos);
    b[rec + 16] ^= 0x55;  // vc1
    b[rec + 22] ^= 0x01;  // vc2
    auto write = [](const std::filesystem::path& p, const Bytes& x) {
        std::ofstream o(p, std::ios::binary);
        o.write(reinterpret_cast<const char*>(x.data()), static_cast<std::streamsize>(x.size()));
    };
    write(temp / L"a" / L"Test.esp", a);
    write(temp / L"b" / L"Test.esp", b);
    auto out = temp / L"diff.json";
    std::wstring cmd = L"\"" + exe.wstring() + L"\" diff \"" + (temp / L"a" / L"Test.esp").wstring() + L"\" \"" +
                       (temp / L"b" / L"Test.esp").wstring() + L"\" --raw --out \"" + out.wstring() + L"\"";
    skqe::platform::RunCommandLineIO(cmd, {}, temp / L"diff.stdout", {}, 600000);
    std::ifstream in(out, std::ios::binary);
    std::string json((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    in.close();
    CHECK(json.find("\"Test.esp:000800\"") != std::string::npos);
    CHECK(json.find("\"vc1\"") != std::string::npos && json.find("\"vc2\"") != std::string::npos);
    CHECK(json.find("forms_with_only_byte_differences") != std::string::npos);
    std::filesystem::remove_all(temp);
}

// ---- values: second pass ----------------------------------------------------

void TestAddSubWithoutValue() {
    // A structure added with no value gets the catalog's smallest layout, zero-filled, as add-sub with values does.
    const uint32_t id = 0x01000800;
    Bytes in = OneRecord("WEAP", Join({Sub("EDID", Str("Sword")), Sub("DATA", Bytes{25, 0, 0, 0, 0, 0, 0x40, 0x40, 7, 0})}));
    Fixture f(in);
    OpResult r = f.ed->Apply(Op(R"({"op":"add-sub","form":"Test.esp:000800","sig":"CRDT"})"));
    CHECK(r.ok);
    CHECK(BytesOf(f.Out(), id, "CRDT") == Bytes(16, 0));
    CHECK(HasWarning(r, "left at zero"));
    CHECK(!HasWarning(r, "do not fit"));
    // The same size as add-sub with values.
    Fixture g(in);
    CHECK(g.ed->Apply(Op(R"({"op":"add-sub","form":"Test.esp:000800","sig":"CRDT","value":{"damage":3}})")).ok);
    CHECK(BytesOf(g.Out(), id, "CRDT").size() == 16);
    // A single value: its zero bytes (a FormID: NULL).
    CHECK(f.ed->Apply(Op(R"({"op":"add-sub","form":"Test.esp:000800","sig":"ETYP"})")).ok);
    CHECK(BytesOf(f.Out(), id, "ETYP") == Bytes(4, 0));
    // raw stays exact, even when empty.
    Fixture h(in);
    CHECK(h.ed->Apply(Op(R"({"op":"add-sub","form":"Test.esp:000800","sig":"CRDT","raw":""})")).ok);
    CHECK(BytesOf(h.Out(), id, "CRDT").empty());
}

void TestBoundValueSameLayout() {
    // BOOK.DATA.flags bit 4 picks how teaches reads: other bits may change, a change of bit 4 is refused.
    const uint32_t id = 0x01000800;
    Bytes data{4, 0, 0, 0, 0x45, 0x23, 0x01, 0x00, 10, 0, 0, 0, 0, 0, 0x80, 0x3F};
    Bytes in = OneRecord("BOOK", Join({Sub("EDID", Str("Tome")), Sub("DATA", data)}));
    Fixture f(in);
    OpResult r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"DATA.flags","value":5})"));
    CHECK(r.ok);
    Bytes want = data;
    want[0] = 5;
    CHECK(BytesOf(f.Out(), id, "DATA") == want);
    Bytes mid = f.Out();
    r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"DATA.flags","value":1})"));
    CHECK(!r.ok && r.code == "layout_dependency");
    CHECK(Same(f.Out(), mid));
    r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"DATA.flags","value":1,"force":true})"));
    CHECK(r.ok && !r.warnings.empty());
    want[0] = 1;
    CHECK(BytesOf(f.Out(), id, "DATA") == want);
    // PLDT: type 0 and 1 both read a FormID (allowed); 5 reads a number (refused).
    Bytes pldt{0, 0, 0, 0, 0x00, 0x08, 0x00, 0x00, 5, 0, 0, 0};
    Bytes pin = Join({Rec("TES4", 0, 0, Join({Sub("HEDR", Hedr(1.71f, 2, 0x900))})),
                      Group(Label("PACK"), 0, Rec("PACK", 0, 0x00000800, Join({Sub("EDID", Str("P")), Sub("PLDT", pldt)})))});
    Fixture p(pin);
    CHECK(p.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"PLDT.type","value":1})")).ok);
    r = p.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"PLDT.type","value":5})"));
    CHECK(!r.ok && r.code == "layout_dependency");
}

void TestSetFormIdChecks() {
    // set of a FormID: the form must exist and be of a kind the field holds, as add-item checks a list item.
    auto temp = TestTemp() / L"skqeedit_tests_setfid";
    std::filesystem::create_directories(temp);
    {
        Bytes master = Join({Rec("TES4", 1, 0, Sub("HEDR", Hedr(1.71f, 4, 0x905))),
                             Group(Label("KYWD"), 0, Rec("KYWD", 0, 0x00000901, Sub("EDID", Str("Kw")))),
                             Group(Label("EQUP"), 0, Join({Rec("EQUP", 0, 0x00000903, Sub("EDID", Str("Hand"))),
                                                           Rec("EQUP", 0, 0x00000904, Sub("EDID", Str("Both")))})),
                             Group(Label("MISC"), 0, Rec("MISC", 0, 0x00000905, Sub("EDID", Str("Gold"))))});
        std::ofstream o(temp / L"Skyrim.esm", std::ios::binary);
        o.write(reinterpret_cast<const char*>(master.data()), static_cast<std::streamsize>(master.size()));
    }
    const uint32_t id = 0x01000800;
    Bytes cnto = Join({U32Bytes(0x00000905), U32Bytes(1)});
    Bytes in = OneRecord("WEAP", Join({Sub("EDID", Str("Sword")), Sub("ETYP", U32Bytes(0x00000903)), Sub("DATA", Bytes{25, 0, 0, 0, 0, 0, 0x40, 0x40, 7, 0})}));
    Fixture f(in);
    // A stored FormID whose index is past the master list (05 with one master) names no file: refused, as add-item
    // refuses it; force writes it as given.
    OpResult r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"ETYP","value":83888387})"));
    CHECK(!r.ok && r.code == "index_past_masters");
    CHECK(Same(f.Out(), in));
    r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"ETYP","value":83888387,"force":true})"));
    CHECK(r.ok && HasWarning(r, "past the master list"));
    CHECK(f.ed->Undo());
    // Own forms are checked always.
    r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"ETYP","value":"Test.esp:000ABC"})"));
    CHECK(!r.ok && r.code == "form_missing");
    r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"ETYP","value":"Test.esp:000800"})"));
    CHECK(!r.ok && r.code == "wrong_type");
    // Without the data folder a master's form is written with a warning.
    r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"ETYP","value":"Skyrim.esm:000901"})"));
    CHECK(r.ok && HasWarning(r, "not checked"));
    CHECK(f.ed->Undo());
    f.ed->SetDataFolder(temp.wstring());
    r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"ETYP","value":"Skyrim.esm:000901"})"));
    CHECK(!r.ok && r.code == "wrong_type");
    r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"ETYP","value":"Skyrim.esm:FFFFFE"})"));
    CHECK(!r.ok && r.code == "form_missing");
    r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"ETYP","value":"00000ABC"})"));
    CHECK(!r.ok && r.code == "form_missing");
    CHECK(Same(f.Out(), in));
    r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"ETYP","value":"Skyrim.esm:000904"})"));
    CHECK(r.ok && r.warnings.empty());
    CHECK(BytesOf(f.Out(), id, "ETYP") == U32Bytes(0x00000904));
    // NULL and raw bytes are not looked up.
    CHECK(f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"ETYP","value":"raw:01090000"})")).ok);
    CHECK(f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"ETYP","value":""})")).ok);
    // add-sub with a value takes the same checks.
    Fixture g(OneRecord("WEAP", Join({Sub("EDID", Str("Sword")), Sub("DATA", Bytes{25, 0, 0, 0, 0, 0, 0x40, 0x40, 7, 0})})));
    g.ed->SetDataFolder(temp.wstring());
    r = g.ed->Apply(Op(R"({"op":"add-sub","form":"Test.esp:000800","sig":"ETYP","value":"Skyrim.esm:000901"})"));
    CHECK(!r.ok && r.code == "wrong_type");
    CHECK(g.ed->Apply(Op(R"({"op":"add-sub","form":"Test.esp:000800","sig":"ETYP","value":"Skyrim.esm:000903"})")).ok);
    // A container item: an inventory object.
    Fixture c(OneRecord("CONT", Join({Sub("EDID", Str("Chest")), Sub("COCT", U32Bytes(1)), Sub("CNTO", cnto)})));
    c.ed->SetDataFolder(temp.wstring());
    r = c.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"CNTO[0][0]","value":"Skyrim.esm:000901"})"));
    CHECK(!r.ok && r.code == "wrong_type");
    r = c.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"CNTO[0][0]","value":"Skyrim.esm:000907"})"));
    CHECK(!r.ok && r.code == "form_missing");
    // The player's reference, Skyrim.esm:000014, is in no file: it exists (a reference, not an equip type).
    r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"ETYP","value":"Skyrim.esm:000014"})"));
    CHECK(!r.ok && r.code == "wrong_type");
    // A record a later master adds under an earlier master's ID exists.
    {
        Bytes update = Join({Rec("TES4", 1, 0, Join({Sub("HEDR", Hedr(1.71f, 1, 0x800)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0))})),
                             Group(Label("EQUP"), 0, Rec("EQUP", 0, 0x00000ABD, Sub("EDID", Str("Added"))))});
        std::ofstream o(temp / L"Update.esm", std::ios::binary);
        o.write(reinterpret_cast<const char*>(update.data()), static_cast<std::streamsize>(update.size()));
    }
    Bytes tes4two = Rec("TES4", 0, 0, Join({Sub("HEDR", Hedr(1.71f, 1, 0x801)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0)),
                                            Sub("MAST", Str("Update.esm")), Sub("DATA", Bytes(8, 0))}));
    Fixture u(Join({tes4two, Group(Label("WEAP"), 0, Rec("WEAP", 0, 0x02000800, Join({Sub("EDID", Str("Sword")), Sub("ETYP", U32Bytes(0x00000903))})))}));
    u.ed->SetDataFolder(temp.wstring());
    CHECK(u.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"ETYP","value":"Skyrim.esm:000ABD"})")).ok);
    r = u.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"ETYP","value":"Skyrim.esm:000ABE"})"));
    CHECK(!r.ok && r.code == "form_missing");
    std::filesystem::remove_all(temp);
}

void TestEnumNames() {
    // Enum names in any case; an unknown name lists the names.
    const uint32_t id = 0x01000800;
    Bytes in = OneRecord("APPA", Join({Sub("EDID", Str("Tool")), Sub("QUAL", U32Bytes(1))}));
    Fixture f(in);
    OpResult r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"QUAL","value":"expert"})"));
    CHECK(r.ok);
    CHECK(BytesOf(f.Out(), id, "QUAL") == U32Bytes(3));
    CHECK(f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"QUAL","value":"MASTER"})")).ok);
    CHECK(BytesOf(f.Out(), id, "QUAL") == U32Bytes(4));
    r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"QUAL","value":"master"})"));
    CHECK(r.ok && !r.changes.empty() && r.changes[0].what == "unchanged");
    r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"QUAL","value":"Grandmaster"})"));
    CHECK(!r.ok && r.code == "bad_value");
    CHECK(r.message.find("Grandmaster") != std::string::npos && r.message.find("Journeyman") != std::string::npos);
    CHECK(r.message.find("expected an integer") == std::string::npos);
    // Numbers still work, named ones only: another number is refused (bad_value, the values named), and force writes it.
    CHECK(f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"QUAL","value":2})")).ok);
    CHECK(BytesOf(f.Out(), id, "QUAL") == U32Bytes(2));
    r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"QUAL","value":7})"));
    CHECK(!r.ok && r.code == "bad_value" && r.message.find("Journeyman") != std::string::npos);
    CHECK(BytesOf(f.Out(), id, "QUAL") == U32Bytes(2));
    CHECK(f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"QUAL","value":7,"force":true})")).ok);
    CHECK(BytesOf(f.Out(), id, "QUAL") == U32Bytes(7));
    Bytes glob = OneRecord("GLOB", Join({Sub("EDID", Str("G")), Sub("FNAM", Bytes{'f'}), Sub("FLTV", U32Bytes(0))}));
    Fixture g(glob);
    CHECK(g.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"FNAM","value":"short"})")).ok);
    CHECK(BytesOf(g.Out(), id, "FNAM") == Bytes{'s'});
}

void TestColourComponent() {
    // One component of a colour by its index, as in a list.
    const uint32_t id = 0x00000900;
    Bytes in = SamplePlugin();
    Fixture f(in);
    OpResult r = f.ed->Apply(Op(R"({"op":"set","form":"Skyrim.esm:000900","field":"CNAM[2]","value":9})"));
    CHECK(r.ok);
    CHECK(BytesOf(f.Out(), id, "CNAM") == (Bytes{1, 2, 9, 4}));
    CHECK(f.ed->Apply(Op(R"({"op":"set","form":"Skyrim.esm:000900","field":"CNAM.[0]","value":200})")).ok);
    CHECK(BytesOf(f.Out(), id, "CNAM") == (Bytes{200, 2, 9, 4}));
    r = f.ed->Apply(Op(R"({"op":"set","form":"Skyrim.esm:000900","field":"CNAM[2]","value":9})"));
    CHECK(r.ok && !r.changes.empty() && r.changes[0].what == "unchanged");
    Bytes mid = f.Out();
    r = f.ed->Apply(Op(R"({"op":"set","form":"Skyrim.esm:000900","field":"CNAM[4]","value":9})"));
    CHECK(!r.ok && r.code == "not_found");
    r = f.ed->Apply(Op(R"({"op":"set","form":"Skyrim.esm:000900","field":"CNAM[1]","value":256})"));
    CHECK(!r.ok && r.code == "bad_value");
    CHECK(Same(f.Out(), mid));
    // A colour inside a structure.
    Fixture g(OneRecord("LGTM", Join({Sub("EDID", Str("Light")), Sub("DATA", Bytes(64, 0))})));
    CHECK(g.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"DATA.directional[1]","value":7})")).ok);
    Bytes want(64, 0);
    want[5] = 7;
    CHECK(BytesOf(g.Out(), 0x01000800, "DATA") == want);
}

// ---- masters and header --------------------------------------------------------------

// A TES4 subrecord's bytes in a written file (empty when absent).
Bytes Tes4Sub(const Bytes& file, const char* sig) {
    std::string err;
    auto d = Document::FromMemory(file.data(), file.size(), "Test.esp", &err);
    if (!d) return {};
    Bytes scratch;
    const uint8_t* body;
    size_t size;
    if (!Document::PlainBody(*d->tes4(), &scratch, &body, &size)) return {};
    for (const SubView& sv : ParseBody(body, size).subs)
        if (SigText(sv.sig) == sig) return Bytes(sv.data, sv.data + sv.size);
    return {};
}

uint32_t U32At(const Bytes& b, size_t off) {
    if (b.size() < off + 4) return 0xFFFFFFFF;
    return uint32_t(b[off]) | uint32_t(b[off + 1]) << 8 | uint32_t(b[off + 2]) << 16 | uint32_t(b[off + 3]) << 24;
}

Bytes Ids(std::initializer_list<uint32_t> ids) {
    Bytes b;
    for (uint32_t v : ids) U32(&b, v);
    return b;
}

void WriteFileBytes(const std::filesystem::path& p, const Bytes& b) {
    std::ofstream o(p, std::ios::binary);
    o.write(reinterpret_cast<const char*>(b.data()), static_cast<std::streamsize>(b.size()));
}

// An ESM-flagged Test.esm overriding Skyrim.esm's interior cell 000900, with the given references in its
// persistent (8) and temporary (9) groups, and its header subrecords after HEDR and the master.
Bytes EsmWithCell(const Bytes& persistent, const Bytes& temporary, const Bytes& headerExtra = {}) {
    Bytes tes4 = Rec("TES4", 1, 0, Join({Sub("HEDR", Hedr(1.71f, 9, 0x800)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0)), headerExtra,
                                         Sub("INTV", U32Bytes(1))}));
    Bytes cell = Join({Sub("EDID", Str("Cell")), Sub("DATA", Bytes{1, 0})});
    Bytes kids;
    if (!persistent.empty()) kids = Join({kids, Group(0x00000900, 8, persistent)});
    if (!temporary.empty()) kids = Join({kids, Group(0x00000900, 9, temporary)});
    return Join({tes4, Group(Label("CELL"), 0, Group(0, 2, Group(0, 3, Join({Rec("CELL", 0, 0x00000900, cell), Group(0x00000900, 6, kids)}))))});
}

Bytes PlacedBody() { return Join({Sub("NAME", U32Bytes(0x00000F00)), Sub("DATA", Bytes(24, 0))}); }

void TestOnamAchr() {
    // A temporary ACHR override belongs in ONAM like a REFR (every Bethesda master lists them): set-flags
    // Persistent takes its entry out, clearing it puts the entry back.
    Bytes in = EsmWithCell(Rec("ACHR", 0x400, 0x00012345, PlacedBody()), {});
    Fixture f(in, "Test.esm");
    OpResult r = f.ed->Apply(Op(R"({"op":"set-flags","form":"Skyrim.esm:012345","clear":"0x400"})"));
    CHECK(r.ok);
    CHECK(Tes4SigsOf(f.Out()) == "HEDR MAST DATA ONAM INTV");
    CHECK(Tes4Sub(f.Out(), "ONAM") == Ids({0x00012345}));
    r = f.ed->Apply(Op(R"({"op":"set-flags","form":"Skyrim.esm:012345","set":"0x400"})"));
    CHECK(r.ok);
    CHECK(Tes4SigsOf(f.Out()) == "HEDR MAST DATA INTV");
    // Next to a REFR entry: kept sorted.
    Bytes in2 = EsmWithCell({}, Join({Rec("REFR", 0, 0x00012300, PlacedBody()), Rec("ACHR", 0, 0x00012345, PlacedBody())}), Sub("ONAM", Ids({0x00012300})));
    Fixture g(in2, "Test.esm");
    r = g.ed->Apply(Op(R"({"op":"set-flags","form":"Skyrim.esm:012345","set":"0x400"})"));
    CHECK(r.ok && Tes4Sub(g.Out(), "ONAM") == Ids({0x00012300}));
    r = g.ed->Apply(Op(R"({"op":"set-flags","form":"Skyrim.esm:012345","clear":"0x400"})"));
    CHECK(r.ok && Tes4Sub(g.Out(), "ONAM") == Ids({0x00012300, 0x00012345}));
    // A deleted temporary ACHR override is rebuilt into ONAM too (see TestRebuildOnam).
}

void TestRebuildOnam() {
    // Overrides: temporary REFR, temporary ACHR, persistent REFR (out), deleted temporary REFR (not listed before:
    // not added, the one ONAM rule), LAND (in); an own REFR (out). The old ONAM: unsorted, a persistent one and a
    // form the file doesn't hold.
    Bytes pers = Rec("REFR", 0x400, 0x00012347, PlacedBody());
    Bytes temp = Join({Rec("REFR", 0, 0x00012345, PlacedBody()), Rec("ACHR", 0, 0x00012346, PlacedBody()), Rec("REFR", 0x20, 0x00012348, Bytes{}),
                       Rec("LAND", 0, 0x00012349, Sub("DATA", Bytes(4, 0))), Rec("REFR", 0, 0x01000800, PlacedBody())});
    Bytes in = EsmWithCell(pers, temp, Sub("ONAM", Ids({0x00012347, 0x00099999, 0x00012345})));
    Fixture f(in, "Test.esm");
    OpResult r = f.ed->Apply(Op(R"({"op":"rebuild-onam"})"));
    CHECK(r.ok);
    CHECK(Tes4Sub(f.Out(), "ONAM") == Ids({0x00012345, 0x00012346, 0x00012349}));
    CHECK(Tes4SigsOf(f.Out()) == "HEDR MAST DATA ONAM INTV");
    CHECK(HasWarning(r, "dropped"));
    r = f.ed->Apply(Op(R"({"op":"rebuild-onam"})"));
    CHECK(r.ok && !r.changes.empty() && r.changes[0].what == "unchanged");
    // ESM-flagged without ONAM: it is written after the masters.
    Fixture g(EsmWithCell({}, Rec("REFR", 0, 0x00012345, PlacedBody())), "Test.esm");
    r = g.ed->Apply(Op(R"({"op":"rebuild-onam"})"));
    CHECK(r.ok && Tes4Sub(g.Out(), "ONAM") == Ids({0x00012345}) && Tes4SigsOf(g.Out()) == "HEDR MAST DATA ONAM INTV");
    // Nothing belongs: an ONAM goes (not left empty).
    Fixture h(EsmWithCell(pers, {}, Sub("ONAM", Ids({0x00012347}))), "Test.esm");
    r = h.ed->Apply(Op(R"({"op":"rebuild-onam"})"));
    CHECK(r.ok && Tes4SigsOf(h.Out()) == "HEDR MAST DATA INTV");
    // A plugin that neither keeps ONAM nor is ESM-flagged: refused, nothing written.
    Bytes plain = SamplePlugin();
    Fixture k(plain);
    r = k.ed->Apply(Op(R"({"op":"rebuild-onam"})"));
    CHECK(!r.ok && r.code == "bad_op");
    CHECK(Same(k.Out(), plain));
}

// A plugin at the given HEDR version with masters and one WEAP of its own whose keywords are `kwda`.
Bytes VersionPlugin(float version, std::initializer_list<const char*> masters, uint32_t weapId, std::initializer_list<uint32_t> kwda) {
    Bytes tes4 = Sub("HEDR", Hedr(version, 2, (weapId & 0xFFFFFF) + 1));
    for (const char* m : masters) tes4 = Join({tes4, Sub("MAST", Str(m)), Sub("DATA", Bytes(8, 0))});
    Bytes weap = Join({Sub("EDID", Str("W")), Sub("KSIZ", U32Bytes(static_cast<uint32_t>(kwda.size()))), Sub("KWDA", Ids(kwda))});
    return Join({Rec("TES4", 0, 0, tes4), Group(Label("WEAP"), 0, Rec("WEAP", 0, weapId, weap))});
}

void TestSetHeaderVersion() {
    const float v170 = 1.7f, v171 = 1.71f;
    uint32_t b170, b171;
    std::memcpy(&b170, &v170, 4);
    std::memcpy(&b171, &v171, 4);
    Bytes in = VersionPlugin(1.71f, {"Skyrim.esm"}, 0x01000800, {0x0001E718});
    Fixture f(in);
    // Only 1.71, 1.70 and 0.94 are versions; anything else is refused and nothing is written.
    for (const char* bad : {R"(1.72)", R"(2.0)", R"(1.705)", R"(1.7000001)", R"(1.0)", R"(0)", R"(-1)", R"(99)", R"("1.71")"}) {
        std::string op = std::string(R"({"op":"set-header","version":)") + bad + "}";
        OpResult r = f.ed->Apply(Op(op.c_str()));
        CHECK(!r.ok && r.code == "bad_op");
    }
    CHECK(Same(f.Out(), in));
    // 0.94 is the older format: no conversion by a header edit.
    OpResult r = f.ed->Apply(Op(R"({"op":"set-header","version":0.94})"));
    CHECK(!r.ok && r.code == "le_format");
    // The same version: unchanged, the same bytes.
    r = f.ed->Apply(Op(R"({"op":"set-header","version":1.71})"));
    CHECK(r.ok && !r.changes.empty() && r.changes[0].what == "unchanged");
    CHECK(Same(f.Out(), in));
    // 1.71 -> 1.70 -> 1.71: only the version bytes.
    r = f.ed->Apply(Op(R"({"op":"set-header","version":1.70})"));
    CHECK(r.ok);
    CHECK(U32At(Tes4Sub(f.Out(), "HEDR"), 0) == b170);
    CHECK(f.ed->Apply(Op(R"({"op":"set-header","version":1.71})")).ok);
    CHECK(Same(f.Out(), in));
    // 1.70 can't hold an own object ID below 0x800 ...
    Fixture g(VersionPlugin(1.71f, {"Skyrim.esm"}, 0x01000100, {}));
    r = g.ed->Apply(Op(R"({"op":"set-header","version":1.7})"));
    CHECK(!r.ok && r.code == "low_id_needs_171");
    // ... nor a reference below 0x800 into a master other than Skyrim.esm; Skyrim.esm's low IDs are fine.
    Fixture h(VersionPlugin(1.71f, {"Skyrim.esm", "Update.esm"}, 0x02000800, {0x01000500}));
    r = h.ed->Apply(Op(R"({"op":"set-header","version":1.7})"));
    CHECK(!r.ok && r.code == "low_id_needs_171");
    Fixture k(VersionPlugin(1.71f, {"Skyrim.esm", "Update.esm"}, 0x02000800, {0x00000500, 0x01000900}));
    r = k.ed->Apply(Op(R"({"op":"set-header","version":1.7})"));
    CHECK(r.ok && U32At(Tes4Sub(k.Out(), "HEDR"), 0) == b170);
    // A 0.94 plugin: refused either way.
    Bytes le = VersionPlugin(0.94f, {"Skyrim.esm"}, 0x01000800, {});
    Fixture m(le);
    r = m.ed->Apply(Op(R"({"op":"set-header","version":1.71})"));
    CHECK(!r.ok && r.code == "le_format");
    CHECK(Same(m.Out(), le));
    (void)b171;
}

void TestSetHeaderKeys() {
    Bytes in = SamplePlugin();  // own IDs 000800-000802, next 000803
    Fixture f(in);
    // Keys set-header doesn't have are refused, not ignored; derived values can't be set.
    for (const char* bad : {R"({"op":"set-header","intv":2})", R"({"op":"set-header","incc":3})", R"({"op":"set-header","medium":true})",
                            R"({"op":"set-header","recordCount":5})", R"({"op":"set-header","nextobjectid":"0x900"})",
                            R"({"op":"set-header","author":"x","colour":1})"}) {
        OpResult r = f.ed->Apply(Op(bad));
        CHECK(!r.ok && r.code == "bad_op");
    }
    CHECK(Same(f.Out(), in));
    // A NUL inside the text would end it there.
    OpResult r = f.ed->Apply(Op(R"({"op":"set-header","description":"a\u0000b"})"));
    CHECK(!r.ok && r.code == "bad_value");
    r = f.ed->Apply(Op(R"({"op":"set-header","author":"\u0000"})"));
    CHECK(!r.ok && r.code == "bad_value");
    CHECK(Same(f.Out(), in));
    // nextObjectId: not at or below an object ID in use, unless force; hex text or a number.
    r = f.ed->Apply(Op(R"({"op":"set-header","nextObjectId":"0x000802"})"));
    CHECK(!r.ok && r.code == "id_in_use");
    r = f.ed->Apply(Op(R"({"op":"set-header","nextObjectId":"zz"})"));
    CHECK(!r.ok && r.code == "bad_op");
    CHECK(Same(f.Out(), in));
    r = f.ed->Apply(Op(R"({"op":"set-header","nextObjectId":"0x000900"})"));
    CHECK(r.ok);
    CHECK(U32At(Tes4Sub(f.Out(), "HEDR"), 8) == 0x900);
    CHECK(CountDiffs(f.Out(), in) == 2);  // 03 08 -> 00 09: only those two bytes
    r = f.ed->Apply(Op(R"({"op":"set-header","nextObjectId":4096})"));
    CHECK(r.ok && U32At(Tes4Sub(f.Out(), "HEDR"), 8) == 0x1000);
    r = f.ed->Apply(Op(R"({"op":"set-header","nextObjectId":"000800","force":true})"));
    CHECK(r.ok && !r.warnings.empty() && U32At(Tes4Sub(f.Out(), "HEDR"), 8) == 0x800);
    r = f.ed->Apply(Op(R"({"op":"set-header","nextObjectId":"000800"})"));
    CHECK(r.ok && !r.changes.empty() && r.changes[0].what == "unchanged");
}

void TestAddMasterRefusals() {
    auto temp = TestTemp() / L"skqeedit_d_masters";
    std::filesystem::create_directories(temp);
    WriteStub(temp / L"Skyrim.esm", 1, {});
    WriteStub(temp / L"Plain.esp", 0, {"Skyrim.esm"});
    WriteStub(temp / L"Light.esp", 0x200, {"Skyrim.esm"});
    WriteStub(temp / L"Flagged.esp", 1, {"Skyrim.esm"});
    std::string dir = JsonPath(temp);
    auto add = [&](Fixture& f, const char* name) {
        std::string op = std::string(R"({"op":"add-master","name":")") + name + R"(","data":")" + dir + R"("})";
        return f.ed->Apply(Op(op.c_str()));
    };
    // A plugin of the masters group can't take an .esp without the ESM flag as a master (the ESL flag alone
    // doesn't make one): it would load after its dependent.
    Bytes esm = Rec("TES4", 1, 0, Join({Sub("HEDR", Hedr(1.71f, 0, 0x800)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0))}));
    for (const char* name : {"Test.esm", "Test.esl", "Test.esp"}) {
        Fixture f(esm, name);
        OpResult r = add(f, "Plain.esp");
        CHECK(!r.ok && r.code == "not_a_master");
        r = add(f, "Light.esp");
        CHECK(!r.ok && r.code == "not_a_master");
        CHECK(Same(f.Out(), esm));
        CHECK(add(f, "Flagged.esp").ok);
    }
    Bytes esp = Tes4WithSkyrim();
    Fixture g(esp);
    CHECK(add(g, "Plain.esp").ok);
    // A HEDR 0.94 target: the older format, refused.
    Bytes le = VersionPlugin(0.94f, {"Skyrim.esm"}, 0x01000800, {});
    Fixture h(le);
    OpResult r = add(h, "Flagged.esp");
    CHECK(!r.ok && r.code == "le_format");
    r = h.ed->Apply(Op(R"({"op":"add-master","name":"Other.esm","at":"end"})"));
    CHECK(!r.ok && r.code == "le_format");
    CHECK(Same(h.Out(), le));
}

std::vector<std::string> MastersIn(const Bytes& file) {
    std::string err;
    auto d = Document::FromMemory(file.data(), file.size(), "Test.esp", &err);
    return d ? MastersOfDocument(*d) : std::vector<std::string>{};
}

void TestRemoveMaster() {
    // Skyrim (keyword), Update (unused), Dawnguard (an override of its KYWD 000900), Other.esp (keyword).
    Bytes weap = Join({Sub("EDID", Str("W")), Sub("KSIZ", U32Bytes(2)), Sub("KWDA", Ids({0x0001E718, 0x03000822}))});
    Bytes tes4 = Join({Sub("HEDR", Hedr(1.71f, 4, 0x801)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0)),
                       Sub("MAST", Str("Update.esm")), Sub("DATA", Bytes(8, 0)), Sub("MAST", Str("Dawnguard.esm")), Sub("DATA", Bytes(8, 0)),
                       Sub("MAST", Str("Other.esp")), Sub("DATA", Bytes(8, 0)), Sub("INTV", U32Bytes(1))});
    Bytes kywd = Join({Sub("EDID", Str("K"))});
    Bytes in = Join({Rec("TES4", 0, 0, tes4), Group(Label("KYWD"), 0, Rec("KYWD", 0, 0x02000900, kywd)),
                     Group(Label("WEAP"), 0, Rec("WEAP", 0, 0x04000800, weap))});
    Fixture f(in);
    OpResult r = f.ed->Apply(Op(R"({"op":"remove-master","name":"Nope.esm"})"));
    CHECK(!r.ok && r.code == "not_found");
    // In use: refused, nothing written.
    r = f.ed->Apply(Op(R"({"op":"remove-master","name":"Dawnguard.esm"})"));
    CHECK(!r.ok && r.code == "master_in_use" && r.message.find("1 record") != std::string::npos);
    r = f.ed->Apply(Op(R"({"op":"remove-master","name":"Skyrim.esm","force":true})"));
    CHECK(!r.ok && r.code == "master_in_use");
    CHECK(Same(f.Out(), in));
    // Unused, any case: it goes and the indexes above move down.
    r = f.ed->Apply(Op(R"({"op":"remove-master","name":"update.ESM"})"));
    CHECK(r.ok);
    CHECK((MastersIn(f.Out()) == std::vector<std::string>{"Skyrim.esm", "Dawnguard.esm", "Other.esp"}));
    CHECK(NumOf(f.Out(), 0x01000900, "EDID") >= 0);  // Dawnguard's override, now index 01
    CHECK(BytesOf(f.Out(), 0x03000800, "KWDA") == Ids({0x0001E718, 0x02000822}));
    // redirect: Dawnguard's override becomes Skyrim's (no data folder: not checked, a warning). Dawnguard.esm is a
    // base master (fixed order and identity): refused without force.
    r = f.ed->Apply(Op(R"({"op":"remove-master","name":"Dawnguard.esm","redirect":"Skyrim.esm"})"));
    CHECK(!r.ok && r.code == "base_master");
    r = f.ed->Apply(Op(R"({"op":"remove-master","name":"Dawnguard.esm","redirect":"Skyrim.esm","force":true})"));
    CHECK(r.ok && HasWarning(r, "not checked") && HasWarning(r, "base master"));
    CHECK((MastersIn(f.Out()) == std::vector<std::string>{"Skyrim.esm", "Other.esp"}));
    CHECK(NumOf(f.Out(), 0x00000900, "EDID") >= 0);
    CHECK(BytesOf(f.Out(), 0x02000800, "KWDA") == Ids({0x0001E718, 0x01000822}));

    // An override of the same object ID in both: refused.
    Bytes tes4b = Join({Sub("HEDR", Hedr(1.71f, 4, 0x800)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0)),
                        Sub("MAST", Str("Dawnguard.esm")), Sub("DATA", Bytes(8, 0))});
    Bytes both = Join({Rec("TES4", 0, 0, tes4b), Group(Label("KYWD"), 0, Join({Rec("KYWD", 0, 0x00000900, kywd), Rec("KYWD", 0, 0x01000900, kywd)}))});
    Fixture g(both);
    r = g.ed->Apply(Op(R"({"op":"remove-master","name":"Dawnguard.esm","redirect":"Skyrim.esm","force":true})"));
    CHECK(!r.ok && r.code == "duplicate_form");
    r = g.ed->Apply(Op(R"({"op":"remove-master","name":"Dawnguard.esm","redirect":"Dawnguard.esm"})"));
    CHECK(!r.ok && r.code == "bad_op");
    CHECK(Same(g.Out(), both));

    // With the masters' files: each form must be in the new master, as the same type.
    auto temp = TestTemp() / L"skqeedit_d_redirect";
    std::filesystem::create_directories(temp);
    WriteStub(temp / L"Skyrim.esm", 1, {});
    auto master = [&](const wchar_t* name, const char* type802) {
        Bytes t = Rec("TES4", 1, 0, Join({Sub("HEDR", Hedr(1.71f, 4, 0x803)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0))}));
        Bytes recs = Join({Group(Label("KYWD"), 0, Rec("KYWD", 0, 0x01000801, kywd)), Group(Label(type802), 0, Rec(type802, 0, 0x01000802, kywd))});
        WriteFileBytes(temp / name, Join({t, recs}));
    };
    master(L"A.esm", "WEAP");
    master(L"B.esm", "ARMO");
    std::string dir = JsonPath(temp);
    auto plugin = [&](std::initializer_list<uint32_t> kw, bool overrideWeap) {
        Bytes t = Rec("TES4", 0, 0, Join({Sub("HEDR", Hedr(1.71f, 4, 0x801)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0)),
                                          Sub("MAST", Str("A.esm")), Sub("DATA", Bytes(8, 0)), Sub("MAST", Str("B.esm")), Sub("DATA", Bytes(8, 0))}));
        Bytes w = Join({Sub("EDID", Str("W")), Sub("KSIZ", U32Bytes(static_cast<uint32_t>(kw.size()))), Sub("KWDA", Ids(kw))});
        Bytes recs = Group(Label("WEAP"), 0, Join({overrideWeap ? Rec("WEAP", 0, 0x01000802, kywd) : Bytes{}, Rec("WEAP", 0, 0x03000800, w)}));
        return Join({t, recs});
    };
    std::string op = R"({"op":"remove-master","name":"A.esm","redirect":"B.esm","data":")" + dir + R"("})";
    std::string opForce = R"({"op":"remove-master","name":"A.esm","redirect":"B.esm","force":true,"data":")" + dir + R"("})";
    Fixture ok(plugin({0x01000801}, false));
    r = ok.ed->Apply(Op(op.c_str()));
    CHECK(r.ok);
    CHECK((MastersIn(ok.Out()) == std::vector<std::string>{"Skyrim.esm", "B.esm"}));
    CHECK(BytesOf(ok.Out(), 0x02000800, "KWDA") == Ids({0x01000801}));
    Fixture missing(plugin({0x01000801, 0x01000803}, false));
    r = missing.ed->Apply(Op(op.c_str()));
    CHECK(!r.ok && r.code == "form_missing");
    r = missing.ed->Apply(Op(opForce.c_str()));
    CHECK(r.ok && !r.warnings.empty());
    Fixture wrong(plugin({0x01000801}, true));
    r = wrong.ed->Apply(Op(op.c_str()));
    CHECK(!r.ok && r.code == "wrong_type");
    // A master not listed yet is added first (load order rules, from the data folder).
    Bytes onlyA = Rec("TES4", 0, 0, Join({Sub("HEDR", Hedr(1.71f, 2, 0x801)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0)),
                                          Sub("MAST", Str("A.esm")), Sub("DATA", Bytes(8, 0))}));
    Bytes w1 = Join({Sub("EDID", Str("W")), Sub("KSIZ", U32Bytes(1)), Sub("KWDA", Ids({0x01000801}))});
    Fixture add(Join({onlyA, Group(Label("WEAP"), 0, Rec("WEAP", 0, 0x02000800, w1))}));
    r = add.ed->Apply(Op(op.c_str()));
    CHECK(r.ok);
    CHECK((MastersIn(add.Out()) == std::vector<std::string>{"Skyrim.esm", "B.esm"}));
    CHECK(BytesOf(add.Out(), 0x02000800, "KWDA") == Ids({0x01000801}));

    // The last master can't go while an own object ID is below 0x800 (it would read as an engine form).
    Fixture low(VersionPlugin(1.71f, {"Skyrim.esm"}, 0x01000100, {}));
    r = low.ed->Apply(Op(R"({"op":"remove-master","name":"Skyrim.esm"})"));
    CHECK(!r.ok && r.code == "low_id_needs_master");
    // A 0.94 plugin: refused.
    Fixture le(VersionPlugin(0.94f, {"Skyrim.esm", "Update.esm"}, 0x02000800, {}));
    r = le.ed->Apply(Op(R"({"op":"remove-master","name":"Update.esm"})"));
    CHECK(!r.ok && r.code == "le_format");
}

// ---- cells, worlds, references (area F) ----------------------------------------------------------------------

uint32_t Packed(int x, int y, int shift) {
    return static_cast<uint32_t>((static_cast<uint32_t>(x >> shift) << 16) | (static_cast<uint32_t>(y >> shift) & 0xFFFF));
}

Bytes Xclc(int x, int y) { return Join({U32Bytes(static_cast<uint32_t>(x)), U32Bytes(static_cast<uint32_t>(y)), U32Bytes(0)}); }

Bytes Floats(std::initializer_list<float> v) {
    Bytes b;
    for (float f : v) {
        uint32_t u;
        std::memcpy(&u, &f, 4);
        U32(&b, u);
    }
    return b;
}

// A placed reference's body: NAME, then DATA at a position (rotation zero).
Bytes RefAt(uint32_t base, float x, float y, float z = 0) { return Join({Sub("NAME", U32Bytes(base)), Sub("DATA", Floats({x, y, z, 0, 0, 0}))}); }

// An exterior grid cell inside its block and sub-block, with its children group when given.
Bytes GridCell(uint32_t id, int x, int y, const Bytes& temporary = {}, const Bytes& persistent = {}) {
    Bytes kids;
    if (!persistent.empty()) kids = Join({kids, Group(id, 8, persistent)});
    if (!temporary.empty()) kids = Join({kids, Group(id, 9, temporary)});
    Bytes cell = Rec("CELL", 0, id, Join({Sub("DATA", Bytes{0, 0}), Sub("XCLC", Xclc(x, y))}));
    if (!kids.empty()) cell = Join({cell, Group(id, 6, kids)});
    return Group(Packed(x, y, 5), 4, Group(Packed(x, y, 3), 5, cell));
}

// A world record and its children group (content as given).
Bytes World(uint32_t id, const char* edid, const Bytes& kids, const Bytes& extra = {}) {
    Bytes w = Rec("WRLD", 0, id, Join({Sub("EDID", Str(edid)), extra}));
    return kids.empty() ? w : Join({w, Group(id, 1, kids)});
}

Bytes WorldPlugin(const Bytes& worlds, const Bytes& before = {}) {
    return Join({Tes4WithSkyrim(), before, Group(Label("WRLD"), 0, worlds)});
}

// The children of a world's type 1 group, in order: "C<FormID>" for a record, "G<type>" for a group.
std::string WorldKids(const Bytes& file, uint32_t world) {
    std::string err, s;
    auto d = Document::FromMemory(file.data(), file.size(), "Test.esp", &err);
    if (!d) return "?";
    const auto* found = d->Find(world);
    if (!found || found->empty()) return "?";
    Path p = (*found)[0];
    Path up(p.begin(), p.end() - 1);
    const Node& parent = *d->At(up);
    size_t k = p.back() + 1;
    if (k >= parent.children.size() || !parent.children[k]->isGroup || parent.children[k]->groupType() != 1) return "";
    for (const auto& c : parent.children[k]->children) {
        char buf[16];
        if (c->isGroup) snprintf(buf, sizeof(buf), "G%u", c->groupType());
        else snprintf(buf, sizeof(buf), "C%08X", c->formId());
        s += (s.empty() ? "" : " ") + std::string(buf);
    }
    return s;
}

int CountType(const Bytes& file, const char* type) {
    std::string err;
    auto d = Document::FromMemory(file.data(), file.size(), "Test.esp", &err);
    if (!d) return -1;
    int n = 0;
    std::function<void(const Node&)> walk = [&](const Node& x) {
        for (const auto& c : x.children) {
            if (c->isGroup) walk(*c);
            else if (SigText(c->sig()) == type) ++n;
        }
    };
    walk(d->root());
    return n;
}

uint32_t HedrCount(const Bytes& file) {
    Bytes h = Tes4Sub(file, "HEDR");
    return h.size() >= 8 ? (uint32_t(h[4]) | uint32_t(h[5]) << 8 | uint32_t(h[6]) << 16 | uint32_t(h[7]) << 24) : 0xFFFFFFFF;
}

uint32_t CountForHedrOf(const Bytes& file) {
    std::string err;
    auto d = Document::FromMemory(file.data(), file.size(), "Test.esp", &err);
    return d ? d->CountForHedr() : 0;
}

// A Skyrim.esm stand-in for the data folder: one record of each base type the reference checks look at, a world
// with its persistent cell 000D74 and a grid cell 000910 at (0,0) holding a reference, an interior cell 000920.
void WriteCellMaster(const std::filesystem::path& dir) {
    auto rec = [](const char* type, uint32_t id) { return Group(Label(type), 0, Rec(type, 0, id, Sub("EDID", Str(type)))); };
    Bytes tes4 = Rec("TES4", 1, 0, Sub("HEDR", Hedr(1.71f, 30, 0x1000)));
    Bytes pcell = Join({Rec("CELL", 0x400, 0x00000D74, Join({Sub("DATA", Bytes{2, 0}), Sub("XCLC", Bytes{0, 0, 0, 0, 0, 0, 0, 0, 0, 0x17, 0, 0})})),
                        Group(0x00000D74, 6, Group(0x00000D74, 8, Rec("REFR", 0x400, 0x00000D80, RefAt(0x00000A01, 50, 50))))});
    Bytes grid = GridCell(0x00000910, 0, 0, Rec("REFR", 0, 0x00000911, RefAt(0x00000A01, 100, 100)));
    Bytes grid2 = GridCell(0x00000912, 1, 0);
    Bytes tamriel = World(0x00000D3C, "Tamriel", Join({pcell, grid, grid2}));
    Bytes child = World(0x00000D3D, "ChildWorld", {}, Sub("WNAM", U32Bytes(0x00000D3C)));
    Bytes interior = Group(Label("CELL"), 0, Group(0, 2, Group(2, 3, Join({Rec("CELL", 0, 0x00000920, Join({Sub("EDID", Str("Inside")), Sub("DATA", Bytes{1, 0})})),
                                                                             Group(0x00000920, 6, Group(0x00000920, 9, Rec("REFR", 0, 0x00000921, RefAt(0x00000A01, 1, 1))))}))));
    WriteFileBytes(dir / L"Skyrim.esm",
                   Join({tes4, rec("STAT", 0x00000A01), rec("DOOR", 0x00000A02), rec("PROJ", 0x00000A03), rec("HAZD", 0x00000A04), rec("NPC_", 0x00000A05),
                         rec("ECZN", 0x00000A06), rec("SPEL", 0x00000A07), interior, Group(Label("WRLD"), 0, Join({tamriel, child}))}));
}

// The labels of a world's blocks (block 0: the world's type 1 group's type 4 groups) or of one block's sub-blocks.
std::vector<uint32_t> BlockLabels(const Bytes& file, uint32_t world, std::optional<uint32_t> block = std::nullopt) {
    std::string err;
    std::vector<uint32_t> out;
    auto d = Document::FromMemory(file.data(), file.size(), "Test.esp", &err);
    if (!d) return out;
    const auto* found = d->Find(world);
    if (!found || found->empty()) return out;
    Path p = (*found)[0];
    const Node& parent = *d->At(Path(p.begin(), p.end() - 1));
    size_t k = p.back() + 1;
    if (k >= parent.children.size() || !parent.children[k]->isGroup || parent.children[k]->groupType() != 1) return out;
    for (const auto& c : parent.children[k]->children) {
        if (!c->isGroup || c->groupType() != 4) continue;
        if (!block) {
            out.push_back(c->groupLabel());
        } else if (c->groupLabel() == *block) {
            for (const auto& s : c->children)
                if (s->isGroup && s->groupType() == 5) out.push_back(s->groupLabel());
        }
    }
    return out;
}

std::vector<uint32_t> Sorted(std::vector<uint32_t> v) {
    std::sort(v.begin(), v.end());
    return v;
}

void TestRegroupKeepsHeaderCount() {
    // set-flags Persistent on one of two temporary references: a persistent group joins the temporary one, which
    // stays; HEDR's count takes the new group (and the reverse removes it again).
    Fixture f(Tes4WithSkyrim());
    OpResult r = f.ed->Apply(Op(R"({"op":"add-record","type":"CELL","edid":"Inside"})"));
    CHECK(r.ok);
    std::string cell = r.newForm;
    std::string add = "{\"op\":\"add-record\",\"type\":\"REFR\",\"parent\":\"" + cell + "\"}";
    r = f.ed->Apply(Op(add.c_str()));
    CHECK(r.ok);
    r = f.ed->Apply(Op(add.c_str()));
    CHECK(r.ok);
    std::string second = r.newForm;
    CHECK(HedrCount(f.Out()) == CountForHedrOf(f.Out()));
    r = f.ed->Apply(Op(("{\"op\":\"set-flags\",\"form\":\"" + second + "\",\"set\":\"0x400\"}").c_str()));
    CHECK(r.ok);
    CHECK(HedrCount(f.Out()) == CountForHedrOf(f.Out()));
    r = f.ed->Apply(Op(("{\"op\":\"set-flags\",\"form\":\"" + second + "\",\"clear\":\"0x400\"}").c_str()));
    CHECK(r.ok);
    CHECK(HedrCount(f.Out()) == CountForHedrOf(f.Out()));
}

void TestExteriorBlockOrder() {
    // Blocks and sub-blocks in ascending order of their unsigned label (x in the high word, y in the low word), as every
    // world of the five base masters has them, whatever order the cells come in.
    const uint32_t W = 0x01000800;
    Fixture f(WorldPlugin(World(W, "World", {})));
    const int grids[][2] = {{0, 0}, {31, 31}, {32, 32}, {-1, -1}, {-32, -33}, {120, -90}, {8, 0}};
    for (const auto& g : grids) {
        std::string op = "{\"op\":\"add-record\",\"type\":\"CELL\",\"parent\":\"Test.esp:000800\",\"grid\":[" + std::to_string(g[0]) + "," +
                         std::to_string(g[1]) + "]}";
        OpResult r = f.ed->Apply(Op(op.c_str()));
        CHECK(r.ok);
    }
    Bytes out = f.Out();
    std::vector<uint32_t> blocks = BlockLabels(out, W);
    CHECK(blocks.size() == 5);
    CHECK(blocks == Sorted(blocks));
    CHECK(!blocks.empty() && blocks.front() == Packed(0, 0, 5) && blocks.back() == Packed(-1, -1, 5));
    // Block (0,0) holds (0,0), (3,3) and (1,0) by sub-block label: (0,0) (1,0) (3,3).
    CHECK((BlockLabels(out, W, Packed(0, 0, 5)) == std::vector<uint32_t>{Packed(0, 0, 3), Packed(8, 0, 3), Packed(31, 31, 3)}));
    CHECK(HedrCount(out) == CountForHedrOf(out));

    // copy-as-override of a master's grid cell into a world that has a later block already.
    auto temp = TestTemp() / L"skqeedit_blockorder";
    std::filesystem::create_directories(temp);
    WriteCellMaster(temp);
    Fixture g(WorldPlugin(World(0x00000D3C, "Tamriel", GridCell(0x01000801, 40, 0))));
    std::string op = R"({"op":"copy-as-override","from":")" + JsonPath(temp / L"Skyrim.esm") + R"(","form":"Skyrim.esm:000910"})";
    OpResult r = g.ed->Apply(Op(op.c_str()));
    CHECK(r.ok);
    CHECK((BlockLabels(g.Out(), 0x00000D3C) == std::vector<uint32_t>{Packed(0, 0, 5), Packed(40, 0, 5)}));

    // Regrouping: a persistent reference made temporary goes to the master's grid cell, copied here into its block.
    Bytes pcell = Join({Rec("CELL", 0x400, 0x00000D74, Sub("DATA", Bytes{2, 0})),
                        Group(0x00000D74, 6, Group(0x00000D74, 8, Rec("REFR", 0x400, 0x00000D80, RefAt(0x00000A01, 50, 50))))});
    Fixture h(WorldPlugin(World(0x00000D3C, "Tamriel", Join({pcell, GridCell(0x01000801, 40, 0)}))));
    h.ed->SetDataFolder(temp.wstring());
    // Made temporary in a cell without land: unknown_area, confirmed.
    r = h.ed->Apply(Op(R"({"op":"set-flags","form":"Skyrim.esm:000D80","clear":"0x400","confirm":["unknown_area"]})"));
    CHECK(r.ok);
    CHECK(!GroupsOf(h.Out(), 0x00000D80).empty() && GroupsOf(h.Out(), 0x00000D80)[0] == std::make_pair(9u, 0x00000910u));
    CHECK((BlockLabels(h.Out(), 0x00000D3C) == std::vector<uint32_t>{Packed(0, 0, 5), Packed(40, 0, 5)}));

    // move-ref into a master's grid cell the plugin lacks: the same.
    Fixture m(WorldPlugin(World(0x00000D3C, "Tamriel", GridCell(0x01000801, 40, 0, Rec("REFR", 0, 0x01000802, RefAt(0x00000A01, 40 * 4096 + 10, 10))))));
    m.ed->SetDataFolder(temp.wstring());
    r = m.ed->Apply(Op(R"({"op":"move-ref","form":"Test.esp:000802","position":[100,100,0],"confirm":["unknown_area"]})"));
    CHECK(r.ok);
    CHECK(!GroupsOf(m.Out(), 0x01000802).empty() && GroupsOf(m.Out(), 0x01000802)[0] == std::make_pair(9u, 0x00000910u));
    CHECK((BlockLabels(m.Out(), 0x00000D3C) == std::vector<uint32_t>{Packed(0, 0, 5), Packed(40, 0, 5)}));
    std::filesystem::remove_all(temp);
}

void TestExteriorPersistentRegroup() {
    // An own world: grid cell 000801 at (0,0) with a temporary REFR 000802 at (100,100) and one more at (5000,100), which lies in (1,0).
    const uint32_t W = 0x01000800, C = 0x01000801, R = 0x01000802, R2 = 0x01000803;
    Bytes in = WorldPlugin(World(W, "World", GridCell(C, 0, 0, Join({Rec("REFR", 0, R, RefAt(0x00000F00, 100, 100)), Rec("REFR", 0, R2, RefAt(0x00000F00, 5000, 100))}))));
    Fixture f(in);
    // Temporary -> persistent: into the world's persistent cell, made here (it has none), written before the blocks.
    OpResult r = f.ed->Apply(Op(R"({"op":"set-flags","form":"Test.esp:000802","set":"0x400"})"));
    CHECK(r.ok);
    Bytes out = f.Out();
    auto groups = GroupsOf(out, R);
    CHECK(!groups.empty() && groups[0].first == 8);
    uint32_t pcell = groups.empty() ? 0 : groups[0].second;
    CHECK(pcell != C && pcell >> 24 == 1);
    CHECK((FlagsOf(out, pcell) & 0x400) != 0);
    CHECK(groups.size() > 2 && groups[1].first == 6 && groups[2].first == 1 && groups[2].second == W);
    char want[64];
    snprintf(want, sizeof(want), "C%08X G6 G4", pcell);
    CHECK(WorldKids(out, W) == want);
    CHECK(SigsOf(out, pcell) == "DATA XCLC");
    CHECK(HedrCount(out) == CountForHedrOf(out));
    // A second one reuses it.
    r = f.ed->Apply(Op(R"({"op":"set-flags","form":"Test.esp:000803","set":"0x400"})"));
    CHECK(r.ok);
    out = f.Out();
    CHECK(CountType(out, "CELL") == 2);
    CHECK(!GroupsOf(out, R2).empty() && GroupsOf(out, R2)[0] == std::make_pair(8u, pcell));
    // Persistent -> temporary: the grid cell its position lies in.
    r = f.ed->Apply(Op(R"({"op":"set-flags","form":"Test.esp:000802","clear":"0x400"})"));
    CHECK(r.ok);
    out = f.Out();
    CHECK(!GroupsOf(out, R).empty() && GroupsOf(out, R)[0] == std::make_pair(9u, C));
    // (5000,100) is in (1,0), where no cell exists anywhere: refused.
    Bytes keep = f.Out();
    r = f.ed->Apply(Op(R"({"op":"set-flags","form":"Test.esp:000803","clear":"0x400"})"));
    CHECK(!r.ok && r.code == "no_cell");
    CHECK(Same(f.Out(), keep));
    CHECK(HedrCount(f.Out()) == CountForHedrOf(f.Out()));

    // A master's world: its persistent cell is copied from the master's file (needs the data folder).
    auto temp = TestTemp() / L"skqeedit_f_regroup";
    std::filesystem::create_directories(temp);
    WriteCellMaster(temp);
    // The plugin overrides Tamriel, its grid cell 000910 and that cell's reference 000911.
    Bytes ov = WorldPlugin(World(0x00000D3C, "Tamriel", GridCell(0x00000910, 0, 0, Rec("REFR", 0, 0x00000911, RefAt(0x00000A01, 100, 100)))));
    Fixture g(ov);
    r = g.ed->Apply(Op(R"({"op":"set-flags","form":"Skyrim.esm:000911","set":"0x400"})"));
    CHECK(!r.ok && r.code == "needs_data");
    g.ed->SetDataFolder(temp.wstring());
    r = g.ed->Apply(Op(R"({"op":"set-flags","form":"Skyrim.esm:000911","set":"0x400"})"));
    CHECK(r.ok);
    out = g.Out();
    CHECK(!GroupsOf(out, 0x00000911).empty() && GroupsOf(out, 0x00000911)[0] == std::make_pair(8u, 0x00000D74u));
    CHECK(WorldKids(out, 0x00000D3C) == "C00000D74 G6 G4");
    CHECK(BytesOf(out, 0x00000D74, "XCLC") == (Bytes{0, 0, 0, 0, 0, 0, 0, 0, 0, 0x17, 0, 0}));  // as the master has it
    CHECK((FlagsOf(out, 0x00000D74) & 0x400) != 0);
    // The grid cell override stays.
    CHECK(CountType(out, "CELL") == 2);
    // And back: the master's grid cell holding the position is here already.
    r = g.ed->Apply(Op(R"({"op":"set-flags","form":"Skyrim.esm:000911","clear":"0x400"})"));
    CHECK(r.ok);
    CHECK(!GroupsOf(g.Out(), 0x00000911).empty() && GroupsOf(g.Out(), 0x00000911)[0] == std::make_pair(9u, 0x00000910u));
    // A persistent override whose grid cell the plugin lacks: the master's cell is copied.
    Bytes ov2 = WorldPlugin(World(0x00000D3C, "Tamriel", Join({Rec("CELL", 0x400, 0x00000D74, Sub("DATA", Bytes{2, 0})),
                                                               Group(0x00000D74, 6, Group(0x00000D74, 8, Rec("REFR", 0x400, 0x00000D80, RefAt(0x00000A01, 4200, 50))))})));
    Fixture h(ov2);
    h.ed->SetDataFolder(temp.wstring());
    // Made temporary in a cell without land: unknown_area, confirmed.
    r = h.ed->Apply(Op(R"({"op":"set-flags","form":"Skyrim.esm:000D80","clear":"0x400","confirm":["unknown_area"]})"));
    CHECK(r.ok);
    out = h.Out();
    CHECK(!GroupsOf(out, 0x00000D80).empty() && GroupsOf(out, 0x00000D80)[0] == std::make_pair(9u, 0x00000912u));
    CHECK(WorldKids(out, 0x00000D3C) == "C00000D74 G4");
    CHECK(HedrCount(out) == CountForHedrOf(out));
    std::filesystem::remove_all(temp);
}

void TestPersistentCellPlacement() {
    const uint32_t W = 0x01000800;
    Fixture f(WorldPlugin(World(W, "World", GridCell(0x01000801, 0, 0))));
    // A persistent cell has no grid.
    OpResult r = f.ed->Apply(Op(R"({"op":"add-record","type":"CELL","parent":"Test.esp:000800","persistentCell":true,"grid":[0,0]})"));
    CHECK(!r.ok && r.code == "bad_op");
    // persistentCell writes the flag itself and goes before the blocks.
    r = f.ed->Apply(Op(R"({"op":"add-record","type":"CELL","parent":"Test.esp:000800","persistentCell":true})"));
    CHECK(r.ok);
    Bytes out = f.Out();
    uint32_t p = 0x01000000 | static_cast<uint32_t>(strtoul(r.newForm.substr(r.newForm.find(':') + 1).c_str(), nullptr, 16));
    CHECK((FlagsOf(out, p) & 0x400) != 0);
    char want[64];
    snprintf(want, sizeof(want), "C%08X G4", p);
    CHECK(WorldKids(out, W) == want);
    CHECK(BytesOf(out, p, "XCLC").empty());  // no grid: no XCLC
    // A world with no cells yet: the persistent cell is the children group's first and only record, in no block.
    Fixture fresh(WorldPlugin(World(W, "World", {})));
    r = fresh.ed->Apply(Op(R"({"op":"add-record","type":"CELL","parent":"Test.esp:000800","persistentCell":true})"));
    CHECK(r.ok);
    snprintf(want, sizeof(want), "C%08X", 0x01000000 | static_cast<uint32_t>(strtoul(r.newForm.substr(r.newForm.find(':') + 1).c_str(), nullptr, 16)));
    CHECK(WorldKids(fresh.Out(), W) == want);
    r = fresh.ed->Apply(Op(R"({"op":"add-record","type":"CELL","parent":"Test.esp:000800","grid":[3,4]})"));
    CHECK(r.ok);
    CHECK(WorldKids(fresh.Out(), W) == std::string(want) + " G4");
    // A second cell at one grid: refused.
    r = f.ed->Apply(Op(R"({"op":"add-record","type":"CELL","parent":"Test.esp:000800","grid":[0,0]})"));
    CHECK(!r.ok && r.code == "cell_exists");
    r = f.ed->Apply(Op(R"({"op":"add-record","type":"CELL","parent":"Test.esp:000800","grid":[0,1]})"));
    CHECK(r.ok);

    // A grid or the persistent cell the master's world already has: refused with the data folder, a warning without.
    auto temp = TestTemp() / L"skqeedit_f_cells";
    std::filesystem::create_directories(temp);
    WriteCellMaster(temp);
    Bytes ov = WorldPlugin(World(0x00000D3C, "Tamriel", {}));
    Fixture g(ov);
    r = g.ed->Apply(Op(R"({"op":"add-record","type":"CELL","parent":"Skyrim.esm:000D3C","grid":[0,0]})"));
    CHECK(r.ok && HasWarning(r, "not checked"));
    CHECK(g.ed->Undo());
    g.ed->SetDataFolder(temp.wstring());
    r = g.ed->Apply(Op(R"({"op":"add-record","type":"CELL","parent":"Skyrim.esm:000D3C","grid":[0,0]})"));
    CHECK(!r.ok && r.code == "cell_exists" && r.message.find("000910") != std::string::npos);
    r = g.ed->Apply(Op(R"({"op":"add-record","type":"CELL","parent":"Skyrim.esm:000D3C","persistentCell":true})"));
    CHECK(!r.ok && r.code == "persistent_cell_exists");
    r = g.ed->Apply(Op(R"({"op":"add-record","type":"CELL","parent":"Skyrim.esm:000D3C","grid":[5,5]})"));
    CHECK(r.ok && !HasWarning(r, "not checked"));
    CHECK(Same(Tes4Sub(g.Out(), "MAST"), Str("Skyrim.esm")));

    // A copied persistent cell goes before the blocks too.
    Fixture h(WorldPlugin(World(0x00000D3C, "Tamriel", GridCell(0x00000910, 0, 0))));
    std::string op = R"({"op":"copy-as-override","from":")" + JsonPath(temp / L"Skyrim.esm") + R"(","form":"Skyrim.esm:000D74"})";
    r = h.ed->Apply(Op(op.c_str()));
    CHECK(r.ok);
    CHECK(WorldKids(h.Out(), 0x00000D3C) == "C00000D74 G4");
    std::filesystem::remove_all(temp);
}

void TestCellPlacementFields() {
    // XCLC x / y and the interior bit of DATA say where a cell belongs: set, add-sub and remove-sub keep them.
    const uint32_t W = 0x01000800, C = 0x01000801;
    Bytes in = WorldPlugin(World(W, "World", GridCell(C, 0, 0)));
    Fixture f(in);
    OpResult r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000801","field":"XCLC.x","value":40})"));
    CHECK(!r.ok && r.code == "cell_placement");
    r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000801","field":"XCLC","raw":"280000000000000000000000"})"));
    CHECK(!r.ok && r.code == "cell_placement");
    r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000801","field":"DATA","raw":"0100"})"));
    CHECK(!r.ok && r.code == "cell_placement");
    r = f.ed->Apply(Op(R"({"op":"remove-sub","form":"Test.esp:000801","sig":"XCLC"})"));
    CHECK(!r.ok && r.code == "cell_placement");
    CHECK(Same(f.Out(), in));
    // Other bits and values stay editable.
    r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000801","field":"DATA","raw":"0200"})"));
    CHECK(r.ok);
    r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000801","field":"XCLC","raw":"000000000000000001000000"})"));
    CHECK(r.ok);
    // force: written, with a warning that the cell stays where it is.
    r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000801","field":"XCLC.x","value":40,"force":true})"));
    CHECK(r.ok && !r.warnings.empty());
    // Interior: the bit stays set, no XCLC comes in.
    Fixture g(SamplePlugin());
    r = g.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000801","field":"DATA","raw":"0000"})"));
    CHECK(!r.ok && r.code == "cell_placement");
    r = g.ed->Apply(Op(R"({"op":"add-sub","form":"Test.esp:000801","sig":"XCLC","raw":"000000000000000000000000"})"));
    CHECK(!r.ok && r.code == "cell_placement");
    r = g.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000801","field":"DATA","raw":"0300"})"));
    CHECK(r.ok);
}

void TestPersistentFlagRules() {
    const uint32_t W = 0x01000800, C = 0x01000801, P = 0x01000802;
    Bytes pcell = Join({Rec("CELL", 0x400, P, Sub("DATA", Bytes{0, 0})), GridCell(C, 0, 0, Rec("LAND", 0, 0x01000803, Sub("DATA", U32Bytes(0))))});
    Bytes in = WorldPlugin(World(W, "World", pcell));
    Fixture f(in);
    // LAND and NAVM are never persistent.
    OpResult r = f.ed->Apply(Op(R"({"op":"set-flags","form":"Test.esp:000803","set":"0x400"})"));
    CHECK(!r.ok && r.code == "bad_op");
    r = f.ed->Apply(Op(R"({"op":"add-record","type":"NAVM","parent":"Test.esp:000801","flags":1024})"));
    CHECK(!r.ok && r.code == "bad_op");
    // 0x400 on a CELL marks the world's persistent cell: not a flag to flip.
    r = f.ed->Apply(Op(R"({"op":"set-flags","form":"Test.esp:000802","clear":"0x400"})"));
    CHECK(!r.ok && r.code == "bad_op");
    r = f.ed->Apply(Op(R"({"op":"set-flags","form":"Test.esp:000801","set":"0x400"})"));
    CHECK(!r.ok && r.code == "bad_op");
    Fixture s(SamplePlugin());
    r = s.ed->Apply(Op(R"({"op":"set-flags","form":"Test.esp:000801","set":"0x400"})"));
    CHECK(!r.ok && r.code == "bad_op");
    CHECK(s.ed->Apply(Op(R"({"op":"set-flags","form":"Test.esp:000801","set":"0x80"})")).ok);
    CHECK(Same(f.Out(), in));
    // A reference added to the persistent cell is persistent.
    r = f.ed->Apply(Op(R"({"op":"add-record","type":"REFR","parent":"Test.esp:000802"})"));
    CHECK(r.ok);
    Bytes out = f.Out();
    uint32_t ref = 0x01000000 | static_cast<uint32_t>(strtoul(r.newForm.substr(r.newForm.find(':') + 1).c_str(), nullptr, 16));
    CHECK(!GroupsOf(out, ref).empty() && GroupsOf(out, ref)[0] == std::make_pair(8u, P));
    CHECK((FlagsOf(out, ref) & 0x400) != 0);
    // No LAND there.
    r = f.ed->Apply(Op(R"({"op":"add-record","type":"LAND","parent":"Test.esp:000802"})"));
    CHECK(!r.ok && r.code == "bad_parent");
    // A persistent reference given a grid cell goes to the world's persistent cell.
    r = f.ed->Apply(Op(R"({"op":"add-record","type":"ACHR","parent":"Test.esp:000801","flags":1024})"));
    CHECK(r.ok);
    out = f.Out();
    ref = 0x01000000 | static_cast<uint32_t>(strtoul(r.newForm.substr(r.newForm.find(':') + 1).c_str(), nullptr, 16));
    CHECK(!GroupsOf(out, ref).empty() && GroupsOf(out, ref)[0] == std::make_pair(8u, P));
    CHECK(HedrCount(out) == CountForHedrOf(out));
}

void TestPlacedFormIdTypes() {
    // NAME of a placed reference, WNAM, XEZN: the kinds each holds.
    auto temp = TestTemp() / L"skqeedit_f_types";
    std::filesystem::create_directories(temp);
    WriteCellMaster(temp);
    Bytes cellKids = Group(0x01000801, 6, Group(0x01000801, 9, Join({Rec("REFR", 0, 0x01000802, RefAt(0x00000A01, 0, 0)), Rec("ACHR", 0, 0x01000803, RefAt(0x00000A05, 0, 0)),
                                                                     Rec("PGRE", 0, 0x01000804, RefAt(0x00000A03, 0, 0)), Rec("PHZD", 0, 0x01000805, RefAt(0x00000A04, 0, 0))})));
    Bytes interior = Group(Label("CELL"), 0, Group(1, 2, Group(0, 3, Join({Rec("CELL", 0, 0x01000801, Join({Sub("EDID", Str("C")), Sub("DATA", Bytes{1, 0})})), cellKids}))));
    Bytes worlds = Join({World(0x01000806, "A", {}), World(0x01000807, "B", {}, Sub("WNAM", U32Bytes(0x01000806)))});
    Bytes in = Join({Tes4WithSkyrim(), interior, Group(Label("WRLD"), 0, worlds)});
    Fixture f(in);
    f.ed->SetDataFolder(temp.wstring());
    struct Case {
        const char* form;
        const char* field;
        const char* value;
        bool ok;
    };
    const Case cases[] = {
        {"Test.esp:000802", "NAME", "Skyrim.esm:000A05", false},  // REFR -> NPC_
        {"Test.esp:000802", "NAME", "Skyrim.esm:000A04", false},  // REFR -> HAZD
        {"Test.esp:000802", "NAME", "Skyrim.esm:000A02", true},   // REFR -> DOOR
        {"Test.esp:000802", "NAME", "Skyrim.esm:000A07", true},   // REFR -> SPEL (one in Skyrim.esm)
        {"Test.esp:000803", "NAME", "Skyrim.esm:000A01", false},  // ACHR -> STAT
        {"Test.esp:000804", "NAME", "Skyrim.esm:000A01", false},  // PGRE -> STAT
        {"Test.esp:000804", "NAME", "Skyrim.esm:000A04", true},   // PGRE -> HAZD
        {"Test.esp:000805", "NAME", "Skyrim.esm:000A03", true},   // PHZD -> PROJ
        {"Test.esp:000805", "NAME", "Skyrim.esm:000A05", false},  // PHZD -> NPC_
        {"Test.esp:000807", "WNAM", "Skyrim.esm:000A01", false},  // a STAT as parent world
        {"Test.esp:000807", "WNAM", "Skyrim.esm:000D3C", true},
    };
    for (const Case& c : cases) {
        std::string op = std::string(R"({"op":"set","form":")") + c.form + R"(","field":")" + c.field + R"(","value":")" + c.value + R"("})";
        OpResult r = f.ed->Apply(Op(op.c_str()));
        CHECK(r.ok == c.ok);
        if (!c.ok) CHECK(r.code == "wrong_type");
    }
    // XEZN: an encounter zone.
    OpResult r = f.ed->Apply(Op(R"({"op":"add-sub","form":"Test.esp:000802","sig":"XEZN","value":"Skyrim.esm:000A01"})"));
    CHECK(!r.ok && r.code == "wrong_type");
    r = f.ed->Apply(Op(R"({"op":"add-sub","form":"Test.esp:000801","sig":"XEZN","value":"Skyrim.esm:000A01"})"));
    CHECK(!r.ok && r.code == "wrong_type");
    CHECK(f.ed->Apply(Op(R"({"op":"add-sub","form":"Test.esp:000802","sig":"XEZN","value":"Skyrim.esm:000A06"})")).ok);
    // A new reference's NAME in add-record.
    r = f.ed->Apply(Op(R"({"op":"add-record","type":"ACHR","parent":"Test.esp:000801","subs":[{"sig":"NAME","value":"Skyrim.esm:000A01"}]})"));
    CHECK(!r.ok && r.code == "wrong_type");
    // WNAM: not the world itself, no loop.
    r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000807","field":"WNAM","value":"Test.esp:000807"})"));
    CHECK(!r.ok && r.code == "circular_parent");
    r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000807","field":"WNAM","value":"Test.esp:000806"})"));
    CHECK(r.ok);
    r = f.ed->Apply(Op(R"({"op":"add-sub","form":"Test.esp:000806","sig":"WNAM","value":"Test.esp:000807"})"));
    CHECK(!r.ok && r.code == "circular_parent");
    std::filesystem::remove_all(temp);
}

void TestOnamInEsl() {
    // An .esl is a master by its extension, ESM flag or not: ONAM is kept up for it.
    Bytes tes4 = Rec("TES4", 0, 0, Join({Sub("HEDR", Hedr(1.71f, 9, 0x800)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0)), Sub("INTV", U32Bytes(1))}));
    Bytes cell = Join({Sub("EDID", Str("Cell")), Sub("DATA", Bytes{1, 0})});
    Bytes kids = Group(0x00000900, 6, Group(0x00000900, 8, Rec("REFR", 0x400, 0x00012345, PlacedBody())));
    Bytes in = Join({tes4, Group(Label("CELL"), 0, Group(0, 2, Group(0, 3, Join({Rec("CELL", 0, 0x00000900, cell), kids}))))});
    Fixture f(in, "Test.esl");
    OpResult r = f.ed->Apply(Op(R"({"op":"set-flags","form":"Skyrim.esm:012345","clear":"0x400"})"));
    CHECK(r.ok);
    CHECK(Tes4Sub(f.Out(), "ONAM") == Ids({0x00012345}));
    Fixture g(in, "Test.esp");
    CHECK(g.ed->Apply(Op(R"({"op":"set-flags","form":"Skyrim.esm:012345","clear":"0x400"})")).ok);
    CHECK(Tes4Sub(g.Out(), "ONAM").empty());
}

void TestMoveRef() {
    // Interior: two own cells 000801 (with REFR 000802, persistent REFR 000803, LAND-free) and 000804.
    Bytes kidsA = Group(0x01000801, 6, Join({Group(0x01000801, 8, Rec("REFR", 0x400, 0x01000803, RefAt(0x00000F00, 1, 1))),
                                             Group(0x01000801, 9, Join({Rec("REFR", 0, 0x01000802, RefAt(0x00000F00, 1, 1)),
                                                                        Rec("REFR", 0, 0x01000805, Join({RefAt(0x00000F00, 1, 1), Sub("XTEL", Bytes(32, 0))}))}))}));
    Bytes cellA = Rec("CELL", 0, 0x01000801, Join({Sub("EDID", Str("A")), Sub("DATA", Bytes{1, 0})}));
    Bytes cellB = Rec("CELL", 0, 0x01000804, Join({Sub("EDID", Str("B")), Sub("DATA", Bytes{1, 0})}));
    Bytes interior = Group(Label("CELL"), 0, Join({Group(1, 2, Group(0, 3, Join({cellA, kidsA}))), Group(4, 2, Group(0, 3, cellB))}));
    // An own world 000810: grid cells 000811 (0,0) with REFR 000812 and LAND 000813, 000814 (1,0), 000815 (40,40); persistent cell 000816
    // with persistent REFR 000817.
    const uint32_t W = 0x01000810;
    Bytes pc = Join({Rec("CELL", 0x400, 0x01000816, Sub("DATA", Bytes{0, 0})), Group(0x01000816, 6, Group(0x01000816, 8, Rec("REFR", 0x400, 0x01000817, RefAt(0x00000F00, 10, 10))))});
    Bytes c0 = GridCell(0x01000811, 0, 0, Join({Rec("REFR", 0, 0x01000812, RefAt(0x00000F00, 100, 100)), Rec("LAND", 0, 0x01000813, Sub("DATA", U32Bytes(0)))}));
    Bytes world = World(W, "World", Join({pc, c0, GridCell(0x01000814, 1, 0), GridCell(0x01000815, 40, 40)}));
    Bytes in = Join({Tes4WithSkyrim(), interior, Group(Label("WRLD"), 0, world)});
    Fixture f(in);
    // Refusals.
    OpResult r = f.ed->Apply(Op(R"({"op":"move-ref","form":"Test.esp:000813","cell":"Test.esp:000814"})"));
    CHECK(!r.ok && r.code == "bad_op");  // LAND
    r = f.ed->Apply(Op(R"({"op":"move-ref","form":"Test.esp:000802","cell":"Test.esp:000810"})"));
    CHECK(!r.ok && r.code == "bad_parent");  // a WRLD
    r = f.ed->Apply(Op(R"({"op":"move-ref","form":"Test.esp:000802","cell":"Test.esp:000999"})"));
    CHECK(!r.ok && r.code == "not_found");
    r = f.ed->Apply(Op(R"({"op":"move-ref","form":"Test.esp:000802"})"));
    CHECK(!r.ok && r.code == "bad_op");  // neither cell nor position
    r = f.ed->Apply(Op(R"({"op":"move-ref","form":"Test.esp:000812","position":[5000,5000,0]})"));
    CHECK(!r.ok && r.code == "no_cell");  // (1,1): no cell there
    r = f.ed->Apply(Op(R"({"op":"move-ref","form":"Test.esp:000812","cell":"Test.esp:000814","position":[100,100,0]})"));
    CHECK(!r.ok && r.code == "bad_op");  // the position lies in (0,0)
    r = f.ed->Apply(Op(R"({"op":"move-ref","form":"Test.esp:000802","cell":"Test.esp:000816"})"));
    CHECK(!r.ok && r.code == "bad_op");  // a temporary reference into the persistent cell
    CHECK(Same(f.Out(), in));
    // Same cell: unchanged.
    r = f.ed->Apply(Op(R"({"op":"move-ref","form":"Test.esp:000802","cell":"Test.esp:000801"})"));
    CHECK(r.ok && !r.changes.empty() && r.changes[0].what == "unchanged");
    // Interior to interior: temporary to 9, persistent to 8; the emptied groups go, the cell stays.
    r = f.ed->Apply(Op(R"({"op":"move-ref","form":"Test.esp:000802","cell":"Test.esp:000804"})"));
    CHECK(r.ok);
    CHECK(!GroupsOf(f.Out(), 0x01000802).empty() && GroupsOf(f.Out(), 0x01000802)[0] == std::make_pair(9u, 0x01000804u));
    r = f.ed->Apply(Op(R"({"op":"move-ref","form":"Test.esp:000803","cell":"Test.esp:000804"})"));
    CHECK(r.ok);
    Bytes out = f.Out();
    CHECK(!GroupsOf(out, 0x01000803).empty() && GroupsOf(out, 0x01000803)[0] == std::make_pair(8u, 0x01000804u));
    {
        auto g = GroupsOf(out, 0x01000805);  // still in A's 9; A's 8 is gone
        CHECK(!g.empty() && g[0] == std::make_pair(9u, 0x01000801u));
    }
    // A door with a teleport: moved, with a warning.
    r = f.ed->Apply(Op(R"({"op":"move-ref","form":"Test.esp:000805","cell":"Test.esp:000804"})"));
    CHECK(r.ok && HasWarning(r, "XTEL"));
    out = f.Out();
    CHECK(CountType(out, "CELL") == 6);  // cell A stays, with no children group left
    CHECK(HedrCount(out) == CountForHedrOf(out));
    // Exterior by position: the grid cell holding it, position written.
    r = f.ed->Apply(Op(R"({"op":"move-ref","form":"Test.esp:000812","position":[5000,100,7],"confirm":["unknown_area"]})"));
    CHECK(r.ok);
    out = f.Out();
    CHECK(!GroupsOf(out, 0x01000812).empty() && GroupsOf(out, 0x01000812)[0] == std::make_pair(9u, 0x01000814u));
    CHECK(BytesOf(out, 0x01000812, "DATA") == Floats({5000, 100, 7, 0, 0, 0}));
    // Into another block: groups made; the LAND stays in (0,0).
    r = f.ed->Apply(Op(R"({"op":"move-ref","form":"Test.esp:000812","cell":"Test.esp:000815","position":[163900,163900,0],"confirm":["unknown_area"]})"));
    CHECK(r.ok);
    out = f.Out();
    CHECK(!GroupsOf(out, 0x01000812).empty() && GroupsOf(out, 0x01000812)[0] == std::make_pair(9u, 0x01000815u));
    CHECK(!GroupsOf(out, 0x01000813).empty() && GroupsOf(out, 0x01000813)[0] == std::make_pair(9u, 0x01000811u));
    // A persistent exterior reference: the position changes, it stays in the persistent cell.
    r = f.ed->Apply(Op(R"({"op":"move-ref","form":"Test.esp:000817","position":[90000,90000,0],"confirm":["unknown_area"]})"));
    CHECK(r.ok);
    out = f.Out();
    CHECK(!GroupsOf(out, 0x01000817).empty() && GroupsOf(out, 0x01000817)[0] == std::make_pair(8u, 0x01000816u));
    CHECK(BytesOf(out, 0x01000817, "DATA") == Floats({90000, 90000, 0, 0, 0, 0}));
    // Interior to exterior: a persistent one goes to the persistent cell, a temporary one to its grid cell.
    r = f.ed->Apply(Op(R"({"op":"move-ref","form":"Test.esp:000803","cell":"Test.esp:000811"})"));
    CHECK(r.ok);
    CHECK(!GroupsOf(f.Out(), 0x01000803).empty() && GroupsOf(f.Out(), 0x01000803)[0] == std::make_pair(8u, 0x01000816u));
    r = f.ed->Apply(Op(R"({"op":"move-ref","form":"Test.esp:000802","world":"Test.esp:000810","position":[10,10,0]})"));
    CHECK(r.ok);
    out = f.Out();
    CHECK(!GroupsOf(out, 0x01000802).empty() && GroupsOf(out, 0x01000802)[0] == std::make_pair(9u, 0x01000811u));
    // Exterior to interior.
    r = f.ed->Apply(Op(R"({"op":"move-ref","form":"Test.esp:000812","cell":"Test.esp:000801","position":[0,0,0]})"));
    CHECK(r.ok);
    CHECK(!GroupsOf(f.Out(), 0x01000812).empty() && GroupsOf(f.Out(), 0x01000812)[0] == std::make_pair(9u, 0x01000801u));
    CHECK(HedrCount(f.Out()) == CountForHedrOf(f.Out()));
    // Undo walks back to the input.
    while (f.ed->Undo()) {
    }
    CHECK(Same(f.Out(), in));

    // A master's reference into a master's cell the plugin doesn't hold: the cell is copied first (data folder).
    auto temp = TestTemp() / L"skqeedit_f_move";
    std::filesystem::create_directories(temp);
    WriteCellMaster(temp);
    Bytes ov = WorldPlugin(World(0x00000D3C, "Tamriel", GridCell(0x00000910, 0, 0, Rec("REFR", 0, 0x00000911, RefAt(0x00000A01, 100, 100)))));
    Fixture g(ov);
    r = g.ed->Apply(Op(R"({"op":"move-ref","form":"Skyrim.esm:000911","position":[4200,100,0],"confirm":["unknown_area"]})"));
    CHECK(!r.ok && r.code == "needs_data");
    g.ed->SetDataFolder(temp.wstring());
    r = g.ed->Apply(Op(R"({"op":"move-ref","form":"Skyrim.esm:000911","position":[4200,100,0],"confirm":["unknown_area"]})"));
    CHECK(r.ok);
    out = g.Out();
    CHECK(!GroupsOf(out, 0x00000911).empty() && GroupsOf(out, 0x00000911)[0] == std::make_pair(9u, 0x00000912u));
    r = g.ed->Apply(Op(R"({"op":"move-ref","form":"Skyrim.esm:000911","cell":"Skyrim.esm:000920","position":[0,0,0]})"));
    CHECK(r.ok);
    CHECK(!GroupsOf(g.Out(), 0x00000911).empty() && GroupsOf(g.Out(), 0x00000911)[0] == std::make_pair(9u, 0x00000920u));
    CHECK(HedrCount(g.Out()) == CountForHedrOf(g.Out()));
    std::filesystem::remove_all(temp);
}

uint32_t HedrNext(const Bytes& file) {
    Bytes h = Tes4Sub(file, "HEDR");
    return h.size() >= 12 ? (uint32_t(h[8]) | uint32_t(h[9]) << 8 | uint32_t(h[10]) << 16 | uint32_t(h[11]) << 24) : 0;
}

void TestNextIdHighByte() {
    // The Bethesda masters store the next object ID with high byte FF (HearthFires.esm: FF000EA5): the counter is the
    // low 24 bits, the high byte is kept as found.
    Bytes tes4 = Rec("TES4", 0, 0, Join({Sub("HEDR", Hedr(1.71f, 0, 0xFF000EA5)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0))}));
    Fixture f(tes4);
    OpResult r = f.ed->Apply(Op(R"({"op":"add-record","type":"KYWD","edid":"A"})"));
    CHECK(r.ok && r.newForm == "Test.esp:000EA5");
    CHECK(HedrNext(f.Out()) == 0xFF000EA6);
    r = f.ed->Apply(Op(R"({"op":"add-record","type":"KYWD","edid":"B","objectId":"001000"})"));
    CHECK(r.ok && HedrNext(f.Out()) == 0xFF001001);
    // The end of the range with the high byte set: FFFFFE, FFFFFF, then refused.
    Bytes tes4b = Rec("TES4", 0, 0, Join({Sub("HEDR", Hedr(1.71f, 0, 0xFFFFFFFE)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0))}));
    Fixture g(tes4b);
    r = g.ed->Apply(Op(R"({"op":"add-record","type":"KYWD","edid":"A"})"));
    CHECK(r.ok && r.newForm == "Test.esp:FFFFFE");
    r = g.ed->Apply(Op(R"({"op":"add-record","type":"KYWD","edid":"B"})"));
    CHECK(r.ok && r.newForm == "Test.esp:FFFFFF");
    r = g.ed->Apply(Op(R"({"op":"add-record","type":"KYWD","edid":"C"})"));
    CHECK(!r.ok && r.code == "id_exhausted");
}

// The record ops (duplicate, change-formid; copy-as-new calls the same AllocateId) share add-record's allocator: the counter is the low 24
// bits of HEDR's next object ID, the high byte kept; past FFFFFF refused, never wrapped back to 0x800.
void TestRecordOpsNextIdHighByte() {
    Bytes kw = Rec("KYWD", 0, 0x01000800, Join({Sub("EDID", Str("K")), Sub("CNAM", Bytes{0, 0, 0, 0})}));
    auto plugin = [&](uint32_t next) {
        Bytes tes4 = Rec("TES4", 0, 0, Join({Sub("HEDR", Hedr(1.71f, 1, next)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0))}));
        return Join({tes4, Group(Label("KYWD"), 0, kw)});
    };
    {
        Fixture f(plugin(0xFF000EA5));
        OpResult r = f.ed->Apply(Op(R"({"op":"duplicate","form":"Test.esp:000800","edid":"K2"})"));
        CHECK(r.ok && r.newForm == "Test.esp:000EA5");
        CHECK(HedrNext(f.Out()) == 0xFF000EA6);
        r = f.ed->Apply(Op(R"({"op":"duplicate","form":"Test.esp:000800","edid":"K3"})"));
        CHECK(r.ok && r.newForm == "Test.esp:000EA6");
        CHECK(HedrNext(f.Out()) == 0xFF000EA7);
        r = f.ed->Apply(Op(R"({"op":"change-formid","form":"Test.esp:000800","objectId":"002000"})"));
        CHECK(r.ok && HedrNext(f.Out()) == 0xFF002001);
    }
    {
        // change-formid to FFFFFF: the counter stops there; duplicate is then refused, not wrapped to 0x800.
        Fixture f(plugin(0x00000801));
        OpResult r = f.ed->Apply(Op(R"({"op":"change-formid","form":"Test.esp:000800","objectId":"FFFFFF"})"));
        CHECK(r.ok && HedrNext(f.Out()) == 0x00FFFFFF);
        r = f.ed->Apply(Op(R"({"op":"duplicate","form":"Test.esp:FFFFFF","edid":"K2"})"));
        CHECK(!r.ok && r.code == "id_exhausted");
    }
    {
        // One editor ID rule for every op: duplicate_edid, and force does not accept a duplicate in a copy.
        Fixture f(plugin(0x00000801));
        OpResult r = f.ed->Apply(Op(R"({"op":"duplicate","form":"Test.esp:000800","edid":"k","force":true})"));
        CHECK(!r.ok && r.code == "duplicate_edid");
        r = f.ed->Apply(Op(R"({"op":"add-record","type":"KYWD","edid":"k"})"));
        CHECK(!r.ok && r.code == "duplicate_edid");
    }
}

void TestOnamUnsorted() {
    // ONAM as the Creation Kit leaves it is often not sorted: an entry is found wherever it is, the order kept.
    Bytes temps = Join({Rec("REFR", 0, 0x00012345, PlacedBody()), Rec("REFR", 0, 0x00012350, PlacedBody())});
    Bytes in = EsmWithCell(Rec("REFR", 0x400, 0x00012340, PlacedBody()), temps, Sub("ONAM", Ids({0x00012350, 0x00012345, 0x00012360})));
    Fixture f(in, "Test.esm");
    OpResult r = f.ed->Apply(Op(R"({"op":"delete-record","form":"Skyrim.esm:012345"})"));
    CHECK(r.ok);
    CHECK(Tes4Sub(f.Out(), "ONAM") == Ids({0x00012350, 0x00012360}));
    // Present already: no duplicate.
    r = f.ed->Apply(Op(R"({"op":"set-flags","form":"Skyrim.esm:012350","set":"0x400"})"));
    CHECK(r.ok && Tes4Sub(f.Out(), "ONAM") == Ids({0x00012360}));
    r = f.ed->Apply(Op(R"({"op":"set-flags","form":"Skyrim.esm:012350","clear":"0x400"})"));
    CHECK(r.ok && Tes4Sub(f.Out(), "ONAM") == Ids({0x00012350, 0x00012360}));  // sorted list: sorted in
    // An unsorted list: the new entry goes at the end, the others stay as they were.
    Fixture g(in, "Test.esm");
    r = g.ed->Apply(Op(R"({"op":"set-flags","form":"Skyrim.esm:012340","clear":"0x400"})"));
    CHECK(r.ok && Tes4Sub(g.Out(), "ONAM") == Ids({0x00012350, 0x00012345, 0x00012360, 0x00012340}));
    CHECK(HasWarning(r, "not sorted"));
}

float F32At(const Bytes& b, size_t off) {
    float f;
    std::memcpy(&f, b.data() + off, 4);
    return f;
}
// An LE plugin: HEDR 0.94, records at form 43, masters as given.
Bytes LePlugin(const std::vector<std::string>& masters, const Bytes& groups, const Bytes& extraHeader = {},
               uint32_t next = 0x900) {
    Bytes tes4 = Sub("HEDR", Hedr(0.94f, 1, next));
    for (const auto& m : masters) {
        tes4 = Join({tes4, Sub("MAST", Str(m.c_str())), Sub("DATA", Bytes{0xFA, 0x5F, 0x13, 0, 0, 0, 0, 0})});
    }
    tes4 = Join({tes4, extraHeader});
    return Join({Rec("TES4", 0, 0, tes4, 43), groups});
}

struct Upgraded {
    Bytes out;
    OpResult res;
    std::unique_ptr<Plugin> plugin;
    const Record* Rec(uint32_t id) const { return !plugin ? nullptr : id == 0 ? &plugin->header() : plugin->Find(id); }
    // The nth occurrence of a subrecord of a record, or empty with *found false.
    Bytes SubOf(uint32_t id, const char* sig, int nth = 0, bool* found = nullptr) const {
        if (found) *found = false;
        const Record* r = Rec(id);
        std::vector<Plugin::RawSub> subs;
        if (!r || !plugin->RawSubrecords(*r, &subs)) return {};
        for (auto& s : subs) {
            if (s.sig == sig && nth-- == 0) {
                if (found) *found = true;
                return s.bytes;
            }
        }
        return {};
    }
    bool Has(uint32_t id, const char* sig, int nth = 0) const {
        bool f;
        SubOf(id, sig, nth, &f);
        return f;
    }
    std::vector<std::string> Sigs(uint32_t id) const {
        std::vector<std::string> sigs;
        const Record* r = Rec(id);
        std::vector<Plugin::RawSub> subs;
        if (r && plugin->RawSubrecords(*r, &subs))
            for (auto& s : subs) sigs.push_back(s.sig);
        return sigs;
    }
    uint64_t Count(const char* rule) const {
        for (const auto& c : res.changes)
            if (c.what == "upgrade-le" && c.field == rule) return std::stoull(c.after);
        return 0;
    }
    bool Warned(const char* text) const {
        for (const auto& w : res.warnings)
            if (w.find(text) != std::string::npos) return true;
        return false;
    }
};

Upgraded Upgrade(const Bytes& in, const char* op = R"({"op":"upgrade-le"})", const char* name = "Test.esp") {
    Upgraded u;
    Fixture f(in, name);
    if (!f.doc) return u;
    u.res = f.ed->Apply(Op(op));
    u.out = f.Out();
    std::string err;
    u.plugin = Plugin::FromMemory(u.out.data(), u.out.size(), name, g_catalog, &err);
    return u;
}

void TestUpgradeHeader() {
    Bytes weap = Join({Sub("EDID", Str("A"))});
    Bytes extra = Join({Sub("DATA", Bytes(8, 7)), Sub("SNAM", Bytes{'d', 'e', 's', 'c'})});
    Bytes in = LePlugin({"Skyrim.esm"}, Group(Label("WEAP"), 0, Rec("WEAP", 0, 0x01000A00, weap, 43)), extra, 0x900);
    // The stray DATA sits after the master's own DATA, before SNAM: move SNAM out of the way of the test.
    Upgraded u = Upgrade(in);
    CHECK(u.res.ok);
    CHECK(u.plugin != nullptr);
    if (!u.plugin) return;
    CHECK(u.plugin->info().version > 1.705f && u.plugin->info().version < 1.715f);
    CHECK(u.plugin->header().formVersion == 44);
    CHECK(u.plugin->info().masterSizes.size() == 1 && u.plugin->info().masterSizes[0] == 0);
    Bytes snam = u.SubOf(0, "SNAM");
    CHECK(snam.size() == 5 && snam.back() == 0);
    CHECK(u.Count("header_stray_data_dropped") == 1);
    CHECK(!u.Has(0, "DATA", 1));
    // Next object ID raised past the highest own ID; HEDR's count true.
    CHECK(u.plugin->info().nextObjectId == 0xA01);
    CHECK(u.plugin->info().numRecords == 2);
    CHECK(u.Rec(0x01000A00) && u.Rec(0x01000A00)->formVersion == 44);
    CHECK(u.Warned("no --data"));
    // The next object ID's high byte is kept as found and only the low 24 bits are compared (the add-record rule):
    // FF000900 with an own record at 0xA00 becomes FF000A01.
    Upgraded hi = Upgrade(LePlugin({"Skyrim.esm"}, Group(Label("WEAP"), 0, Rec("WEAP", 0, 0x01000A00, weap, 43)), {}, 0xFF000900));
    CHECK(hi.res.ok && hi.plugin && hi.plugin->info().nextObjectId == 0xFF000A01);
}

void TestUpgradeLayouts() {
    Bytes bodt = {0x80, 0, 0, 0, 0x10, 0x64, 0x73, 0, 1, 0, 0, 0};
    Bytes armo = Join({Sub("EDID", Str("Arm")), Sub("BODT", bodt), Sub("ETYP", Bytes(4, 0)), Sub("DESC", Bytes(4, 0))});
    Bytes crdt = {7, 0, 0x17, 0, 0, 0, 0x80, 0x3F, 1, 0x11, 0x18, 0, 0x34, 0x12, 0, 1};
    Bytes weap = Join({Sub("EDID", Str("W")), Sub("NNAM", Str("")), Sub("CRDT", crdt)});
    Bytes stat = Join({Sub("EDID", Str("S")), Sub("DNAM", Bytes(8, 1))});
    Bytes ammo = Join({Sub("EDID", Str("Am")), Sub("DATA", Bytes(16, 0))});
    Bytes mgef = Join({Sub("EDID", Str("M")), Sub("KSIZ", Bytes(4, 0)), Sub("DATA", Bytes(152, 0))});
    Bytes ench = Join({Sub("EDID", Str("E")), Sub("OBND", Bytes(12, 0)), Sub("FULL", Str("En"))});
    Bytes ltex = Join({Sub("EDID", Str("L")), Sub("HNAM", Bytes{1, 2}), Sub("SNAM", Bytes{3})});
    Bytes book = Join({Sub("EDID", Str("B")), Sub("DATA", Bytes{0, 0xFF, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0})});
    Bytes dial = Join({Sub("EDID", Str("D")), Sub("DATA", Bytes{0, 7, 73, 0}), Sub("SNAM", Bytes{'H', 'E', 'L', 'O'})});
    Bytes dial2 = Join({Sub("EDID", Str("D2")), Sub("DATA", Bytes{0, 2, 14, 0})});
    Bytes in = LePlugin({"Skyrim.esm"},
                        Join({Group(Label("MGEF"), 0, Rec("MGEF", 0, 0x01000805, mgef, 43)),
                              Group(Label("LTEX"), 0, Rec("LTEX", 0, 0x01000807, ltex, 43)),
                              Group(Label("ENCH"), 0, Rec("ENCH", 0, 0x01000806, ench, 43)),
                              Group(Label("ARMO"), 0, Rec("ARMO", 0, 0x01000800, armo, 43)),
                              Group(Label("BOOK"), 0, Rec("BOOK", 0, 0x01000808, book, 43)),
                              Group(Label("STAT"), 0, Rec("STAT", 0, 0x01000802, stat, 43)),
                              Group(Label("WEAP"), 0, Rec("WEAP", 0, 0x01000801, weap, 43)),
                              Group(Label("AMMO"), 0, Rec("AMMO", 0, 0x01000803, ammo, 43)),
                              Group(Label("DIAL"), 0, Join({Rec("DIAL", 0, 0x01000809, dial, 43), Rec("DIAL", 0, 0x0100080A, dial2, 43)}))}));
    Upgraded u = Upgrade(in);
    CHECK(u.res.ok);
    if (!u.plugin) return;
    // BODT -> BOD2, the non-playable bit to the record flag; null ETYP dropped; DESC string ID -> empty text.
    Bytes bod2 = u.SubOf(0x01000800, "BOD2");
    CHECK((bod2 == Bytes{0x80, 0, 0, 0, 1, 0, 0, 0}));
    CHECK(!u.Has(0x01000800, "BODT"));
    CHECK((u.Rec(0x01000800)->flags & 0x4) != 0);
    CHECK(!u.Has(0x01000800, "ETYP"));
    CHECK((u.SubOf(0x01000800, "DESC") == Bytes{0}));
    // CRDT 16 -> 24, the effect at 16; empty NNAM dropped.
    Bytes c = u.SubOf(0x01000801, "CRDT");
    CHECK(c.size() == 24 && c[0] == 7 && c[2] == 0 && c[8] == 1 && c[9] == 0 && U32At(c, 16) == 0x01001234 && U32At(c, 12) == 0);
    CHECK(!u.Has(0x01000801, "NNAM"));
    // Sizes: STAT.DNAM 12, AMMO.DATA 20 with weight 0.1.
    CHECK(u.SubOf(0x01000802, "DNAM").size() == 12);
    Bytes ad = u.SubOf(0x01000803, "DATA");
    CHECK(ad.size() == 20 && F32At(ad, 16) == 0.1f);
    // New SE fields at their place.
    std::vector<std::string> m = u.Sigs(0x01000805);
    CHECK((m == std::vector<std::string>{"EDID", "DATA", "SNDD"}));  // KSIZ 0 without KWDA dropped
    std::vector<std::string> l = u.Sigs(0x01000807);
    CHECK((l == std::vector<std::string>{"EDID", "HNAM", "SNAM", "INAM"}));
    Bytes enit = u.SubOf(0x01000806, "ENIT");
    CHECK(enit.size() == 36 && U32At(enit, 0) == 0xFFFFFFFF && U32At(enit, 8) == 3 && U32At(enit, 16) == 5 && U32At(enit, 20) == 6);
    CHECK((u.Sigs(0x01000806) == std::vector<std::string>{"EDID", "OBND", "FULL", "ENIT"}));
    // Values by form version: BOOK type 255 -> 0; DIAL subtype 73 -> 79, 14 kept.
    CHECK(u.SubOf(0x01000808, "DATA")[1] == 0);
    CHECK(u.SubOf(0x01000809, "DATA")[2] == 79);
    CHECK(u.SubOf(0x0100080A, "DATA")[2] == 14);
}

void TestUpgradeWorldAndWater() {
    Bytes mnam(16, 0);
    Bytes wrld = Join({Sub("EDID", Str("World")), Sub("MNAM", mnam)});
    Bytes watr = Join({Sub("EDID", Str("Water")), Sub("DATA", Bytes(2, 0)), Sub("DNAM", Bytes(228, 0))});
    Bytes wthr = Join({Sub("EDID", Str("Weather")), Sub("IMSP", Bytes(16, 0)), Sub("DALC", Bytes(32, 0))});
    Bytes in = LePlugin({"Skyrim.esm"}, Join({Group(Label("WTHR"), 0, Rec("WTHR", 0, 0x01000802, wthr, 43)),
                                              Group(Label("WRLD"), 0, Rec("WRLD", 0, 0x01000800, wrld, 43)),
                                              Group(Label("WATR"), 0, Rec("WATR", 0, 0x01000801, watr, 43))}));
    Upgraded u = Upgrade(in);
    CHECK(u.res.ok);
    if (!u.plugin) return;
    Bytes m = u.SubOf(0x01000800, "MNAM");
    CHECK(m.size() == 28 && F32At(m, 16) == 50000.0f && F32At(m, 20) == 80000.0f && F32At(m, 24) == 50.0f);
    Bytes d = u.SubOf(0x01000801, "DNAM");
    CHECK(d.size() == 232 && F32At(d, 228) == 1.0f);
    CHECK((u.SubOf(0x01000801, "NAM5") == Bytes{0}));
    CHECK((u.Sigs(0x01000802) == std::vector<std::string>{"EDID", "IMSP", "HNAM", "DALC"}));
    CHECK(u.SubOf(0x01000802, "HNAM") == Bytes(16, 0));
}

void TestUpgradeValues() {
    // REFR: negative Z rotation + 2 pi (float32), X and Y kept; a flat portal box gets depth 1; unused bytes zeroed.
    Bytes data = Join({Bytes(12, 0), F32Bytes(-0.5f), F32Bytes(-1.0f), F32Bytes(-0.7708f)});
    Bytes xprm = Join({F32Bytes(32.0f), F32Bytes(0.0f), F32Bytes(37.0f), Bytes(12, 0), F32Bytes(0.15f), U32Bytes(3)});
    Bytes xprmBox = Join({F32Bytes(32.0f), F32Bytes(0.0f), F32Bytes(37.0f), Bytes(12, 0), F32Bytes(0.15f), U32Bytes(1)});
    Bytes xloc = {1, 0xAA, 0xBB, 0xCC, 0, 0, 0, 0, 1, 0xDD, 0xEE, 0xFF, 0, 0, 0, 0, 0, 0, 0, 0};
    Bytes refr = Join({Sub("NAME", U32Bytes(0x00000007)), Sub("XLOC", xloc), Sub("XPRM", xprm), Sub("DATA", data)});
    Bytes refr2 = Join({Sub("NAME", U32Bytes(0x00000007)), Sub("XPRM", xprmBox), Sub("DATA", Bytes(24, 0))});
    // LAND: opacity truncated to 1/255 steps, zero steps dropped, a VTXT left empty dropped (its ATXT stays).
    Bytes vtxt = Join({Bytes{0x11, 0, 0x7F, 0}, F32Bytes(0.278866f), Bytes{0x22, 0, 0, 0}, F32Bytes(0.001f)});
    Bytes vtxtZero = Join({Bytes{0x05, 0, 0, 0}, F32Bytes(0.002f)});
    Bytes atxt0 = {1, 2, 3, 0, 0, 0xEB, 0, 0};
    Bytes atxt1 = {1, 2, 3, 0, 0, 0, 1, 0};
    Bytes land = Join({Sub("DATA", U32Bytes(0)), Sub("ATXT", atxt0), Sub("VTXT", vtxt), Sub("ATXT", atxt1), Sub("VTXT", vtxtZero)});
    Bytes cell = Join({Sub("EDID", Str("C")), Sub("DATA", Bytes{1, 0}), Sub("XCLC", Bytes{1, 0, 0, 0, 2, 0, 0, 0, 0x0F, 0xB2, 0x33, 0x12}),
                       Sub("XCLR", Join({U32Bytes(0x10), U32Bytes(0x20), U32Bytes(0x30)}))});
    Bytes clfm = Join({Sub("EDID", Str("aa01#000000"))});
    uint32_t cellId = 0x01000800;
    Bytes kids = Group(cellId, 6, Group(cellId, 9, Join({Rec("REFR", 0, 0x01000801, refr, 43), Rec("REFR", 0, 0x01000803, refr2, 43),
                                                          Rec("LAND", 0, 0x01000802, land, 43)})));
    Bytes cellGroup = Group(Label("CELL"), 0, Group(0, 2, Group(0, 3, Join({Rec("CELL", 0, cellId, cell, 43), kids}))));
    Bytes in = LePlugin({"Skyrim.esm"}, Join({cellGroup, Group(Label("CLFM"), 0, Rec("CLFM", 0, 0x01000804, clfm, 43))}));
    Upgraded u = Upgrade(in);
    CHECK(u.res.ok);
    if (!u.plugin) return;
    Bytes d = u.SubOf(0x01000801, "DATA");
    CHECK(F32At(d, 12) == -0.5f && F32At(d, 16) == -1.0f && F32At(d, 20) == -0.7708f + 6.2831855f);
    CHECK(F32At(u.SubOf(0x01000801, "XPRM"), 4) == 1.0f);
    CHECK(F32At(u.SubOf(0x01000803, "XPRM"), 4) == 0.0f);
    Bytes xl = u.SubOf(0x01000801, "XLOC");
    CHECK(xl[0] == 1 && xl[1] == 0 && xl[3] == 0 && xl[8] == 1 && xl[9] == 0 && xl[11] == 0);
    Bytes v = u.SubOf(0x01000802, "VTXT");
    CHECK(v.size() == 8 && v[0] == 0x11 && v[2] == 0 && F32At(v, 4) == static_cast<float>(71) / 255.0f);
    CHECK(!u.Has(0x01000802, "VTXT", 1));
    CHECK(u.Has(0x01000802, "ATXT", 1));
    CHECK(u.SubOf(0x01000802, "ATXT")[5] == 0);  // leftover byte written as zero
    Bytes xclc = u.SubOf(cellId, "XCLC");
    CHECK(xclc[8] == 0x0F && xclc[9] == 0 && xclc[10] == 0 && xclc[11] == 0);
    Bytes xclr = u.SubOf(cellId, "XCLR");
    CHECK(U32At(xclr, 0) == 0x30 && U32At(xclr, 8) == 0x10);
    CHECK((u.SubOf(0x01000804, "EDID") == Str("aa01000000")));
    // keep_order keeps the list as it was.
    Upgraded k = Upgrade(in, R"({"op":"upgrade-le","keep_order":true})");
    CHECK(k.res.ok && k.plugin && U32At(k.SubOf(cellId, "XCLR"), 0) == 0x10);
}

void TestUpgradeFormIds() {
    // One master: index 01 is the plugin, 02 and up are past the list and become 01.
    Bytes cont = Join({Sub("EDID", Str("Box")), Sub("COCT", U32Bytes(1)), Sub("CNTO", Join({U32Bytes(0x02000555), U32Bytes(1)}))});
    Bytes misc = Join({Sub("EDID", Str("Thing"))});
    Bytes in = LePlugin({"Skyrim.esm"}, Join({Group(Label("CONT"), 0, Rec("CONT", 0, 0x01000800, cont, 43)),
                                              Group(Label("MISC"), 0, Rec("MISC", 0, 0x03000555, misc, 43))}));
    Upgraded u = Upgrade(in);
    CHECK(u.res.ok);
    if (!u.plugin) return;
    CHECK(U32At(u.SubOf(0x01000800, "CNTO"), 0) == 0x01000555);
    CHECK(u.Rec(0x01000555) != nullptr);
    CHECK(u.Rec(0x03000555) == nullptr);
}

void TestUpgradeUnusedBytes() {
    Bytes ctda = {0x00, 0xAA, 0xBB, 0xCC, 0, 0, 0x80, 0x3F, 0x75, 0x02, 0xDD, 0xEE, 1, 0, 0, 0, 0x50, 0x12, 0xB7, 0x47,
                  0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xFF, 0xFF, 0xFF};
    Bytes dnam(52, 0x0F);
    Bytes npc = Join({Sub("EDID", Str("N")), Sub("PRKR", Bytes{1, 2, 3, 0, 1, 0x2A, 0x3C, 0x15}), Sub("DNAM", dnam), Sub("SPCT", U32Bytes(0)),
                      Sub("CTDA", ctda)});
    Bytes in = LePlugin({"Skyrim.esm"}, Group(Label("NPC_"), 0, Rec("NPC_", 0, 0x01000800, npc, 43)));
    Upgraded u = Upgrade(in);
    CHECK(u.res.ok);
    if (!u.plugin) return;
    Bytes c = u.SubOf(0x01000800, "CTDA");
    CHECK(c[1] == 0 && c[2] == 0 && c[3] == 0 && c[10] == 0 && c[11] == 0 && c[8] == 0x75 && c[9] == 0x02);
    CHECK(U32At(c, 16) == 0);  // GetVMQuestVariable's parameter 2: leftover memory, written as zero
    Bytes p = u.SubOf(0x01000800, "PRKR");
    CHECK(p[4] == 1 && p[5] == 0 && p[6] == 0 && p[7] == 0);
    Bytes d = u.SubOf(0x01000800, "DNAM");
    CHECK(d[41] == 0x0F && d[42] == 0 && d[43] == 0 && d[48] == 0x0F && d[49] == 0 && d[51] == 0);
    CHECK(!u.Has(0x01000800, "SPCT"));
}

// VMAD with one script and one Object property, names written with a trailing NUL.
Bytes VmadWithNuls() {
    Bytes out;
    U16(&out, 5);
    U16(&out, 2);
    U16(&out, 1);
    U16(&out, 9);
    Text(&out, "MyScript", 8);
    out.push_back(0);
    out.push_back(0);  // flags
    U16(&out, 1);      // properties
    U16(&out, 5);
    Text(&out, "Prop", 4);
    out.push_back(0);
    out.push_back(1);  // Object
    out.push_back(1);  // Edited
    U16(&out, 0);
    U16(&out, 0xFFFF);
    U32(&out, 0x00012EB7);
    return out;
}

void TestUpgradeVmad() {
    Bytes acti = Join({Sub("EDID", Str("Act")), Sub("VMAD", VmadWithNuls())});
    Bytes in = LePlugin({"Skyrim.esm"}, Group(Label("ACTI"), 0, Rec("ACTI", 0, 0x01000800, acti, 43)));
    Upgraded u = Upgrade(in);
    CHECK(u.res.ok);
    if (!u.plugin) return;
    Bytes v = u.SubOf(0x01000800, "VMAD");
    CHECK(v.size() + 2 == VmadWithNuls().size());
    CHECK(v.size() > 20 && v[6] == 8 && v[7] == 0 && std::memcmp(v.data() + 8, "MyScript", 8) == 0 && v[16] == 0);
    size_t prop = 8 + 8 + 1 + 2;
    CHECK(v[prop] == 4 && std::memcmp(v.data() + prop + 2, "Prop", 4) == 0 && v[prop + 6] == 1);
    CHECK(U32At(v, v.size() - 4) == 0x00012EB7);
    CHECK(u.Count("vmad_name_nul_dropped") == 1);
}

void TestUpgradeDrops() {
    // A deleted own record, a reference whose own base doesn't exist, a list entry pointing at nothing.
    Bytes weap = Join({Sub("EDID", Str("Gone"))});
    Bytes npc = Join({Sub("EDID", Str("N")), Sub("SNAM", Join({U32Bytes(0x01000999), U32Bytes(0)})),
                      Sub("SNAM", Join({U32Bytes(0x01000800), U32Bytes(0)}))});
    Bytes fact = Join({Sub("EDID", Str("F"))});
    Bytes refr = Join({Sub("NAME", U32Bytes(0x01000AAA)), Sub("DATA", Bytes(24, 0))});
    Bytes cell = Join({Sub("EDID", Str("C")), Sub("DATA", Bytes{1, 0})});
    uint32_t cellId = 0x01000900;
    Bytes portal = Join({Sub("NAME", U32Bytes(0x00000020)), Sub("XPTL", Bytes(36, 0)), Sub("DATA", Bytes(24, 0))});
    Bytes kids = Group(cellId, 6, Group(cellId, 9, Join({Rec("REFR", 0, 0x01000901, refr, 43), Rec("REFR", 0, 0x01000902, portal, 43)})));
    Bytes cellGroup = Group(Label("CELL"), 0, Group(0, 2, Group(0, 3, Join({Rec("CELL", 0, cellId, cell, 43), kids}))));
    Bytes in = LePlugin({"Skyrim.esm"}, Join({Group(Label("FACT"), 0, Rec("FACT", 0, 0x01000800, fact, 43)),
                                              Group(Label("WEAP"), 0, Join({Rec("WEAP", kFlagDeleted, 0x01000801, weap, 43),
                                                                            Rec("WEAP", kFlagDeleted, 0x00000802, weap, 43)})),
                                              Group(Label("NPC_"), 0, Rec("NPC_", 0, 0x01000803, npc, 43)), cellGroup}));
    // Default: everything kept, the drops listed.
    Upgraded k = Upgrade(in);
    CHECK(k.res.ok);
    if (!k.plugin) return;
    CHECK(k.Rec(0x01000801) != nullptr && k.Rec(0x01000901) != nullptr && k.Has(0x01000803, "SNAM", 1));
    CHECK(k.Has(0x01000902, "XPTL") && k.Warned("refr_xptl (1)"));
    CHECK(k.Warned("deleted_own_record (1)") && k.Warned("reference_base_missing (1)") && k.Warned("list_entry_missing_form (1)"));
    // ck_drops: as the Creation Kit; a deleted override stays.
    Upgraded d = Upgrade(in, R"({"op":"upgrade-le","ck_drops":true})");
    CHECK(d.res.ok);
    if (!d.plugin) return;
    CHECK(d.Rec(0x01000801) == nullptr && d.Rec(0x00000802) != nullptr && d.Rec(0x01000901) == nullptr);
    CHECK(d.Has(0x01000803, "SNAM") && !d.Has(0x01000803, "SNAM", 1) && U32At(d.SubOf(0x01000803, "SNAM"), 0) == 0x01000800);
    CHECK(d.plugin->info().numRecords == k.plugin->info().numRecords - 2);
    CHECK(d.Rec(0x01000902) != nullptr && !d.Has(0x01000902, "XPTL"));
}

// Writes a tiny plugin file for the master tests.
void WriteFile(const std::filesystem::path& p, const Bytes& b) {
    std::ofstream f(p, std::ios::binary);
    f.write(reinterpret_cast<const char*>(b.data()), static_cast<std::streamsize>(b.size()));
}

void TestUpgradeWithMasters() {
    namespace fs = std::filesystem;
    fs::path dir = TestTemp() / ("skqeedit_upgrade_test_" + std::to_string(CurrentProcessId()));
    fs::create_directories(dir);
    auto masterFile = [](const std::vector<std::string>& masters, const Bytes& groups) {
        Bytes tes4 = Sub("HEDR", Hedr(1.71f, 1, 0x800));
        for (const auto& m : masters) tes4 = Join({tes4, Sub("MAST", Str(m.c_str())), Sub("DATA", Bytes(8, 0))});
        return Join({Rec("TES4", 1, 0, tes4), groups});
    };
    // Skyrim.esm: a quest and a preset NPC (ACBS flag 0x4). Update.esm, HearthFires.esm (masters Skyrim, Update).
    Bytes acbs(24, 0);
    acbs[0] = 0x34;
    Bytes skyrim = masterFile({}, Join({Group(Label("NPC_"), 0, Rec("NPC_", 0, 0x00000900, Join({Sub("EDID", Str("Preset")), Sub("ACBS", acbs)}))),
                                        Group(Label("QUST"), 0, Rec("QUST", 0, 0x00000901, Sub("EDID", Str("Q"))))}));
    WriteFile(dir / "Skyrim.esm", skyrim);
    WriteFile(dir / "Update.esm", masterFile({"Skyrim.esm"}, {}));
    WriteFile(dir / "HearthFires.esm", masterFile({"Skyrim.esm", "Update.esm"}, {}));
    // The plugin: masters skyrim.esm (lower case) and HearthFires.esm; overrides of the NPC and the quest, a new quest,
    // and a reference to a HearthFires form.
    Bytes acbsMine(24, 0);
    acbsMine[0] = 0x30;
    Bytes dnam = {0, 0, 50, 17, 0, 0, 0, 0, 0, 0, 0, 0};
    Bytes npc = Join({Sub("EDID", Str("Preset")), Sub("ACBS", acbsMine)});
    Bytes qOver = Join({Sub("EDID", Str("Q")), Sub("DNAM", dnam)});
    Bytes qNew = Join({Sub("EDID", Str("Q2")), Sub("DNAM", dnam)});
    Bytes flst = Join({Sub("EDID", Str("L")), Sub("LNAM", U32Bytes(0x01000123)), Sub("LNAM", U32Bytes(0x02000800))});
    Bytes in = LePlugin({"skyrim.esm", "HearthFires.esm"},
                        Join({Group(Label("NPC_"), 0, Rec("NPC_", 0, 0x00000900, npc, 43)),
                              Group(Label("QUST"), 0, Join({Rec("QUST", 0, 0x00000901, qOver, 43), Rec("QUST", 0, 0x02000800, qNew, 43)})),
                              Group(Label("FLST"), 0, Rec("FLST", 0, 0x02000801, flst, 43))}));
    std::string op = R"({"op":"upgrade-le","data":")";
    for (char ch : dir.string()) op += ch == '\\' ? std::string("\\\\") : std::string(1, ch);
    op += R"("})";
    Upgraded u = Upgrade(in, op.c_str());
    CHECK(u.res.ok);
    if (u.plugin) {
        std::vector<std::string> m = u.plugin->mastersUtf8();
        CHECK((m == std::vector<std::string>{"Skyrim.esm", "Update.esm", "HearthFires.esm"}));
        // Indexes shifted for the inserted master: own 02 -> 03, HearthFires 01 -> 02.
        CHECK(u.Rec(0x03000800) != nullptr && u.Rec(0x03000801) != nullptr);
        CHECK(U32At(u.SubOf(0x03000801, "LNAM", 0), 0) == 0x02000123);
        CHECK(U32At(u.SubOf(0x03000801, "LNAM", 1), 0) == 0x03000800);
        // QUST version byte: override of a master's quest 0x41, new quest 0xFF.
        CHECK(u.SubOf(0x00000901, "DNAM")[3] == 0x41);
        CHECK(u.SubOf(0x03000800, "DNAM")[3] == 0xFF);
        // The chargen preset flag from the master.
        CHECK(u.SubOf(0x00000900, "ACBS")[0] == 0x34);
    }
    // Without the masters: the master rules are skipped and listed.
    Upgraded w = Upgrade(in);
    CHECK(w.res.ok && w.plugin && w.plugin->mastersUtf8().size() == 2);
    CHECK(w.Warned("masters_not_loaded"));
    std::error_code ec;
    fs::remove_all(dir, ec);
}

// upgrade-le runs only on an LE plugin: HEDR 0.94 with records below form 44. Anything else is refused untouched.
void TestUpgradeOnlyLe() {
    Bytes refr = Join({Sub("NAME", U32Bytes(0x00000007)), Sub("DATA", Join({Bytes(20, 0), F32Bytes(-0.5f)}))});
    Bytes cell = Join({Sub("EDID", Str("C")), Sub("DATA", Bytes{1, 0})});
    auto build = [&](float version, uint16_t fv) {
        uint32_t cellId = 0x01000800;
        Bytes kids = Group(cellId, 6, Group(cellId, 9, Rec("REFR", 0, 0x01000801, refr, fv)));
        Bytes groups = Group(Label("CELL"), 0, Group(0, 2, Group(0, 3, Join({Rec("CELL", 0, cellId, cell, 44), kids}))));
        Bytes tes4 = Join({Sub("HEDR", Hedr(version, 4, 0x29FB)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0))});
        return Join({Rec("TES4", 0, 0, tes4, version < 1.0f ? 43 : 44), groups});
    };
    // An SE plugin (1.71) with a form-43 reference: refused, nothing changed.
    Bytes se = build(1.71f, 43);
    Fixture f(se);
    OpResult r = f.ed->Apply(Op(R"({"op":"upgrade-le"})"));
    CHECK(!r.ok && r.code == "not_le");
    CHECK(Same(f.Out(), se));
    // HEDR 0.94 but every record already at form 44: nothing to convert, refused.
    Bytes done = build(0.94f, 44);
    Fixture g(done);
    r = g.ed->Apply(Op(R"({"op":"upgrade-le"})"));
    CHECK(!r.ok && r.code == "not_le");
    CHECK(Same(g.Out(), done));
    // The LE plugin itself: converted.
    Upgraded u = Upgrade(build(0.94f, 43));
    CHECK(u.res.ok);
}

// Form 44 is written only on records whose layout was converted (or needs none): a body that can't be read, a
// record below form 40 and a BODT that is not 12 bytes keep their form version and are listed as not done.
void TestUpgradeKeepsUnconverted() {
    Bytes overrun = Join({Sub("EDID", Str("Bad")), Bytes{'D', 'A', 'T', 'A', 50, 0, 1, 2}});
    Bytes old = Join({Sub("EDID", Str("Old")), Sub("DATA", Bytes(8, 0))});
    Bytes armo = Join({Sub("EDID", Str("Arm")), Sub("BODT", Bytes(8, 0))});
    Bytes good = Join({Sub("EDID", Str("Good"))});
    Bytes in = LePlugin({"Skyrim.esm"}, Join({Group(Label("KYWD"), 0, Join({Rec("KYWD", 0, 0x01000800, overrun, 43), Rec("KYWD", 0, 0x01000804, good, 43)})),
                                              Group(Label("MISC"), 0, Rec("MISC", 0, 0x01000801, old, 20)),
                                              Group(Label("ARMO"), 0, Rec("ARMO", 0, 0x01000802, armo, 43))}));
    Upgraded u = Upgrade(in);
    CHECK(u.res.ok);
    if (!u.plugin) return;
    CHECK(u.Rec(0x01000804) && u.Rec(0x01000804)->formVersion == 44);
    CHECK(u.Rec(0x01000800) && u.Rec(0x01000800)->formVersion == 43);
    CHECK(u.Rec(0x01000801) && u.Rec(0x01000801)->formVersion == 20);
    CHECK(u.Rec(0x01000802) && u.Rec(0x01000802)->formVersion == 43 && u.Has(0x01000802, "BODT"));
    CHECK(u.Count("form_version_44") == 1);
    CHECK(u.Warned("form_version_kept"));
}

// The QUST version byte of an override is not guessed when its master isn't loaded: left as it is, with a warning.
void TestUpgradeQustNoMaster() {
    Bytes dnam = {0, 0, 50, 17, 0, 0, 0, 0, 0, 0, 0, 0};
    Bytes qOver = Join({Sub("EDID", Str("Q")), Sub("DNAM", dnam)});
    Bytes qNew = Join({Sub("EDID", Str("Q2")), Sub("DNAM", dnam)});
    Bytes in = LePlugin({"Skyrim.esm"}, Group(Label("QUST"), 0, Join({Rec("QUST", 0, 0x00000901, qOver, 43), Rec("QUST", 0, 0x01000800, qNew, 43)})));
    Upgraded u = Upgrade(in);
    CHECK(u.res.ok);
    if (!u.plugin) return;
    CHECK(u.SubOf(0x00000901, "DNAM")[3] == 17);
    CHECK(u.Count("qust_version_override_65") == 0);
    CHECK(u.Warned("qust_override_not_checked_against_masters"));
    CHECK(u.SubOf(0x01000800, "DNAM")[3] == 0xFF);  // a new quest needs no master
}

// FormIDs whose index is past the master list: also in records already at form 44 and in ONAM; refused when two
// records would get one FormID.
void TestUpgradeIndexFixEverywhere() {
    Bytes cont = Join({Sub("EDID", Str("Box")), Sub("COCT", U32Bytes(1)), Sub("CNTO", Join({U32Bytes(0x02000555), U32Bytes(1)}))});
    Bytes misc = Join({Sub("EDID", Str("Thing"))});
    Bytes onam = Join({U32Bytes(0x00000123), U32Bytes(0x02000900)});
    Bytes in = LePlugin({"Skyrim.esm"}, Join({Group(Label("CONT"), 0, Rec("CONT", 0, 0x01000800, cont, 44)),
                                              Group(Label("MISC"), 0, Join({Rec("MISC", 0, 0x01000555, misc, 43), Rec("MISC", 0, 0x01000900, misc, 43)}))}),
                        Sub("ONAM", onam));
    Upgraded u = Upgrade(in);
    CHECK(u.res.ok);
    if (!u.plugin) return;
    CHECK(U32At(u.SubOf(0x01000800, "CNTO"), 0) == 0x01000555);
    Bytes o = u.SubOf(0, "ONAM");
    CHECK(o.size() == 8 && U32At(o, 0) == 0x00000123 && U32At(o, 4) == 0x01000900);
    // A stored 03000800 next to an own 01000800: both would be 01000800.
    Bytes clash = LePlugin({"Skyrim.esm"}, Group(Label("MISC"), 0, Join({Rec("MISC", 0, 0x01000800, misc, 43), Rec("MISC", 0, 0x03000800, misc, 43)})));
    Fixture f(clash);
    OpResult r = f.ed->Apply(Op(R"({"op":"upgrade-le"})"));
    CHECK(!r.ok && r.code == "duplicate_form");
    CHECK(Same(f.Out(), clash));
}

// --- check: scan and advise --------------------------------------------------

size_t CountCode(const CheckReport& r, const char* code) {
    return static_cast<size_t>(std::count_if(r.findings.begin(), r.findings.end(), [&](const Finding& f) { return f.code == code; }));
}
const Finding* FirstOf(const CheckReport& r, const char* code) {
    for (const auto& f : r.findings)
        if (f.code == code) return &f;
    return nullptr;
}

// The HEDR count made true (HEDR is the first field of TES4: count at byte 34).
Bytes TrueCount(Bytes file) {
    std::string err;
    auto d = Document::FromMemory(file.data(), file.size(), "x.esp", &err);
    if (d) {
        uint32_t n = d->CountForHedr();
        for (int i = 0; i < 4; ++i) file[34 + i] = static_cast<uint8_t>(n >> (8 * i));
    }
    return file;
}

CheckReport CheckOf(const Bytes& b, const char* name = "Test.esp", const std::wstring& data = L"") {
    CheckOptions o;
    o.data = data;
    return CheckBytes(b.data(), b.size(), name, g_data, o);
}

void TestCheckFile() {
    // Not a plugin: zero-filled, a web page, an archive, too short.
    Bytes zeros(4096, 0);
    CheckReport r = CheckOf(zeros);
    CHECK(r.findings.size() == 1 && r.findings[0].code == "NOT_A_PLUGIN" && r.findings[0].severity == "error");
    CHECK(r.findings.size() == 1 && r.findings[0].what.find("zero-filled") != std::string::npos);
    Bytes html(Str("<!DOCTYPE html><html><body>Not found</body></html>"));
    r = CheckOf(html);
    CHECK(CountCode(r, "NOT_A_PLUGIN") == 1 && r.findings[0].what.find("HTML") != std::string::npos);
    Bytes zip{'P', 'K', 3, 4, 20, 0, 0, 0, 8, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};
    r = CheckOf(zip);
    CHECK(CountCode(r, "NOT_A_PLUGIN") == 1 && r.findings[0].what.find("zip") != std::string::npos);
    CHECK(!r.opened);

    // A group size that runs past the file.
    Bytes damaged = SamplePlugin();
    size_t grup = 0;
    for (size_t i = 24; i + 4 < damaged.size(); ++i)
        if (std::memcmp(damaged.data() + i, "GRUP", 4) == 0) {
            grup = i;
            break;
        }
    damaged[grup + 4] = 0xFF;
    damaged[grup + 5] = 0xFF;
    damaged[grup + 6] = 0xFF;
    r = CheckOf(damaged);
    CHECK(CountCode(r, "DAMAGED_STRUCTURE") == 1 && r.findings[0].what.find("impossible size") != std::string::npos);

    // The sample plugin with its count made true has nothing to report; the master checks are skipped without a folder.
    r = CheckOf(TrueCount(SamplePlugin()));
// (the sample's REFR DATA holds 4 spare bytes: SUBRECORD_UNDECODABLE says so, nothing else)
    CHECK(r.opened && r.findings.size() == 1 && r.findings[0].code == "SUBRECORD_UNDECODABLE");
    CHECK(r.skipped.size() == 1);
    // Its stated count (10) is not what it holds.
    r = CheckOf(SamplePlugin());
    CHECK(CountCode(r, "HEDR_COUNT") == 1 && FirstOf(r, "HEDR_COUNT")->fix == "refresh-header" &&
          FirstOf(r, "HEDR_COUNT")->severity == "note");
}

void TestCheckRecords() {
    // A record whose field runs past its end; a compressed body that will not inflate; partial forms (own and
    // override); persistent group without the flag, and the flag in a temporary group; the fields the CK crashes on.
    Bytes overrun = Join({Sub("EDID", Str("Bad")), Bytes{'D', 'A', 'T', 'A', 50, 0, 1, 2}});
    Bytes badZip{0x10, 0, 0, 0, 0xDE, 0xAD, 0xBE, 0xEF, 0, 1, 2};
    Bytes pkdd = Join({Sub("EDID", Str("Pack1")), Sub("PKDD", Bytes(4, 0))});
    Bytes pke2 = Join({Sub("EDID", Str("Pack2")), Sub("PKE2", Bytes(4, 0))});
    Bytes pke2fd = Join({Sub("EDID", Str("Pack3")), Sub("PKE2", Bytes(4, 0)), Sub("PKFD", Bytes(4, 0))});
    Bytes kywd = Join({Sub("EDID", Str("K"))});
    Bytes cell = Join({Sub("EDID", Str("C")), Sub("DATA", Bytes{1, 0}), Sub("XAPR", Bytes(8, 0))});
    Bytes refr = Join({Sub("NAME", Bytes{0x00, 0x08, 0x00, 0x01}), Sub("DATA", Bytes(24, 0))});
    uint32_t cellId = 0x01000805;
    Bytes kids = Group(cellId, 6, Join({Group(cellId, 8, Join({Rec("REFR", 0, 0x01000806, refr), Rec("REFR", 0x400, 0x01000807, refr)})),
                                        Group(cellId, 9, Join({Rec("REFR", 0x400, 0x01000808, refr), Rec("REFR", 0, 0x01000809, refr)}))}));
    Bytes interior = Group(Label("CELL"), 0, Group(1, 2, Group(0, 3, Join({Rec("CELL", 0, cellId, cell), kids}))));
    Bytes tes4 = Join({Sub("HEDR", Hedr(1.71f, 0, 0x900)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0)), Sub("INTV", Bytes{1, 0, 0, 0})});
    Bytes file = Join({Rec("TES4", 0, 0, tes4),
                       Group(Label("KYWD"), 0, Join({Rec("KYWD", 0x4000, 0x00000900, kywd), Rec("KYWD", 0x4000, 0x01000800, kywd),
                                                     Rec("KYWD", 0, 0x01000801, overrun), Rec("KYWD", 0x40000, 0x01000802, badZip)})),
                       Group(Label("PACK"), 0, Join({Rec("PACK", 0, 0x01000810, pkdd), Rec("PACK", 0, 0x01000811, pke2), Rec("PACK", 0, 0x01000812, pke2fd)})),
                       interior});
    CheckReport r = CheckOf(TrueCount(file));
    CHECK(r.opened);
    CHECK(CountCode(r, "DAMAGED_RECORD") == 1 && FirstOf(r, "DAMAGED_RECORD")->form == "Test.esp:000801");
    CHECK(CountCode(r, "COMPRESSED_WONT_INFLATE") == 1 && FirstOf(r, "COMPRESSED_WONT_INFLATE")->form == "Test.esp:000802");
    // 0x4000 is Partial Form on CELL, WRLD and DIAL only (TestCheckPartialFormTypes); on a KYWD it has no name.
    CHECK(CountCode(r, "PARTIAL_FORM") == 0 && CountCode(r, "UNNAMED_RECORD_FLAG") == 2);
    if (const Finding* f = FirstOf(r, "UNNAMED_RECORD_FLAG")) CHECK(f->form == "Skyrim.esm:000900" && f->severity == "note");
    CHECK(CountCode(r, "PERSISTENT_GROUP_NOT_FLAGGED") == 1 && FirstOf(r, "PERSISTENT_GROUP_NOT_FLAGGED")->form == "Test.esp:000806");
    CHECK(CountCode(r, "FLAGGED_IN_TEMPORARY_GROUP") == 1 && FirstOf(r, "FLAGGED_IN_TEMPORARY_GROUP")->form == "Test.esp:000808");
    CHECK(CountCode(r, "CK_CRASH_FIELD") == 3);  // CELL XAPR, PACK PKDD, PACK PKE2 with PKFD; PKE2 alone is fine
    bool cellXapr = false, pkdd1 = false, pke2Alone = false;
    for (const auto& f : r.findings) {
        if (f.code != "CK_CRASH_FIELD") continue;
        if (f.type == "CELL" && f.field == "XAPR") cellXapr = true;
        if (f.form == "Test.esp:000810" && f.field == "PKDD") pkdd1 = true;
        if (f.form == "Test.esp:000811") pke2Alone = true;
        CHECK(f.severity == "error");
    }
    CHECK(cellXapr && pkdd1 && !pke2Alone);
    // Errors come first.
    CHECK(!r.findings.empty() && r.findings.front().severity == "error" && r.findings.back().severity != "error");
    // JSON and log carry every finding.
    std::string json = CheckJson(r);
    Value parsed;
    std::string err;
    CHECK(ParseJson(json, &parsed, &err) && parsed.Find("findings") && parsed.Find("findings")->Items().size() == r.findings.size());
    CHECK(CheckLog(r).find("CK_CRASH_FIELD") != std::string::npos);
}

void TestCheckHeader() {
    // HEDR 1.70, an own record below 0x800, a reference to a low ID of Update.esm (index 01; index 00 low IDs are
    // the engine's own and fine), the next object ID behind the highest own ID.
    Bytes weap = Join({Sub("EDID", Str("W")), Sub("KSIZ", Bytes{2, 0, 0, 0}), Sub("KWDA", Bytes{0x14, 0, 0, 0x00, 0x23, 0x01, 0x00, 0x01})});
    Bytes tes4 = Join({Sub("HEDR", Hedr(1.70f, 0, 0x700)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0)),
                       Sub("MAST", Str("Update.esm")), Sub("DATA", Bytes(8, 0)), Sub("INTV", Bytes{1, 0, 0, 0})});
    Bytes file = TrueCount(Join({Rec("TES4", 0, 0, tes4), Group(Label("WEAP"), 0, Join({Rec("WEAP", 0, 0x02000700, weap), Rec("WEAP", 0, 0x02000900, weap)}))}));
    CheckReport r = CheckOf(file);
    CHECK(CountCode(r, "HEDR_170") == 1);
    CHECK(CountCode(r, "LOW_ID_WITHOUT_171") == 1 && FirstOf(r, "LOW_ID_WITHOUT_171")->form == "Test.esp:000700");
    CHECK(CountCode(r, "LOW_ID_REF_WITHOUT_171") == 2);  // one per record, each naming its first
    if (const Finding* f = FirstOf(r, "LOW_ID_REF_WITHOUT_171")) CHECK(f->what.find("Update.esm:000123") != std::string::npos && f->field == "KWDA");
    CHECK(CountCode(r, "NEXT_OBJECT_ID") == 1);
    CHECK(CountCode(r, "MASTER_UNUSED") == 0);

    // The fixes: with no codes, the errors only (version 1.71); with their codes named, also the next object ID.
    // Afterwards nothing is left.
    std::vector<Value> ops = FixOps(r, {}, L"");
    CHECK(ops.size() == 1 && ops[0].Find("op")->AsString() == "set-header");
    ops = FixOps(r, {"LOW_ID_WITHOUT_171", "LOW_ID_REF_WITHOUT_171", "HEDR_170", "NEXT_OBJECT_ID"}, L"");
    CHECK(ops.size() == 2);
    Fixture f(file);
    for (const auto& op : ops) CHECK(f.ed->Apply(op).ok);
    Bytes fixed = f.Out();
    CheckReport after = CheckOf(fixed);
    CHECK(after.findings.empty());
    // Only the codes asked for.
    ops = FixOps(r, {"NEXT_OBJECT_ID"}, L"");
    CHECK(ops.size() == 1 && ops[0].Find("op") && ops[0].Find("op")->AsString() == "refresh-header");

    // An unknown version is an error, 0.94 a note.
    Bytes tes4b = Join({Sub("HEDR", Hedr(0.94f, 0, 0x800)), Sub("INTV", Bytes{1, 0, 0, 0})});
    r = CheckOf(TrueCount(Rec("TES4", 0, 0, tes4b)));
    CHECK(CountCode(r, "HEDR_094") == 1 && r.findings.size() == 1);
    Bytes tes4c = Join({Sub("HEDR", Hedr(1.2f, 0, 0x800)), Sub("INTV", Bytes{1, 0, 0, 0})});
    r = CheckOf(TrueCount(Rec("TES4", 0, 0, tes4c)));
    CHECK(CountCode(r, "HEDR_VERSION_UNKNOWN") == 1);
    if (const Finding* f = FirstOf(r, "HEDR_VERSION_UNKNOWN")) CHECK(f->severity == "error");
    // 1.72: newer than any the Creation Kit writes.
    Bytes tes4d = Join({Sub("HEDR", Hedr(1.72f, 0, 0x800)), Sub("INTV", Bytes{1, 0, 0, 0})});
    r = CheckOf(TrueCount(Rec("TES4", 0, 0, tes4d)));
    CHECK(CountCode(r, "HEDR_VERSION_UNKNOWN") == 1 && r.findings.size() == 1);
    if (const Finding* f = FirstOf(r, "HEDR_VERSION_UNKNOWN")) CHECK(f->severity == "error" && f->what.find("1.72") != std::string::npos);
    // The three known versions have no version finding.
    for (float v : {0.94f, 1.70f, 1.71f}) {
        Bytes t = Join({Sub("HEDR", Hedr(v, 0, 0x800)), Sub("INTV", Bytes{1, 0, 0, 0})});
        r = CheckOf(TrueCount(Rec("TES4", 0, 0, t)));
        CHECK(CountCode(r, "HEDR_VERSION_UNKNOWN") == 0);
    }
}

void TestCheckOnam() {
    // A master-group plugin overriding Skyrim.esm's temporary references and a persistent REFR: ONAM must list the
    // temporary ones (actors included), never the persistent one.
    Bytes refr = Join({Sub("NAME", Bytes{0x00, 0x08, 0x00, 0x00}), Sub("DATA", Bytes(24, 0))});
    Bytes achr = Join({Sub("NAME", Bytes{0x07, 0x00, 0x00, 0x00}), Sub("DATA", Bytes(24, 0))});
    Bytes cell = Join({Sub("EDID", Str("C")), Sub("DATA", Bytes{1, 0})});
    uint32_t cellId = 0x00001000;
    Bytes kids = Group(cellId, 6, Join({Group(cellId, 8, Rec("REFR", 0x400, 0x00002003, refr)),
                                        Group(cellId, 9, Join({Rec("REFR", 0, 0x00002001, refr), Rec("ACHR", 0, 0x00002002, achr), Rec("REFR", 0x20, 0x00002004, refr)}))}));
    Bytes interior = Group(Label("CELL"), 0, Group(1, 2, Group(0, 3, Join({Rec("CELL", 0, cellId, cell), kids}))));
    auto build = [&](const Bytes& onam, uint32_t flags = 1) {
        Bytes tes4 = Join({Sub("HEDR", Hedr(1.71f, 0, 0x800)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0))});
        if (!onam.empty()) tes4 = Join({tes4, Sub("ONAM", onam)});
        tes4 = Join({tes4, Sub("INTV", Bytes{1, 0, 0, 0})});
        return TrueCount(Join({Rec("TES4", flags, 0, tes4), interior}));
    };
    // ONAM lists the REFR and a form that is nothing here; the ACHR is missing.
    // (The deleted REFR 002004 need not be listed: a deleted override is accepted in ONAM, never required.)
    Bytes file = build(Bytes{0x01, 0x20, 0, 0, 0x99, 0x99, 0, 0});
    CheckReport r = CheckOf(file, "Test.esm");
    CHECK(CountCode(r, "ONAM_MISSING") == 1 && FirstOf(r, "ONAM_MISSING")->form == "Skyrim.esm:002002" && FirstOf(r, "ONAM_MISSING")->type == "ACHR");
    CHECK(CountCode(r, "ONAM_EXTRA") == 1 && FirstOf(r, "ONAM_EXTRA")->form == "Skyrim.esm:009999");
    // No record behind it and no masters read: it may remove a master's temporary reference, a warning that says so.
    if (const Finding* e = FirstOf(r, "ONAM_EXTRA"))
        CHECK(e->severity == "warning" && e->what.find("were not read") != std::string::npos && e->game.find("removes it") != std::string::npos);
    if (const Finding* m = FirstOf(r, "ONAM_MISSING")) CHECK(m->game.find("ignores this override") != std::string::npos);
    // A plain .esp: no missing entries (all of its records are made at start).
    CHECK(CountCode(CheckOf(build(Bytes{0x01, 0x20, 0, 0}, 0), "Test.esp"), "ONAM_MISSING") == 0);
    CHECK(CountCode(CheckOf(build({}, 0), "Test.esp"), "ONAM_MISSING") == 0);
    // refresh-header rebuilds it; the check is then clean, and a second refresh changes nothing.
    Fixture f(file, "Test.esm");
    OpResult res = f.ed->Apply(Op(R"({"op":"refresh-header"})"));
    CHECK(res.ok && res.changes.size() == 1 && res.changes[0].field == "ONAM");
    Bytes fixed = f.Out();
    CHECK(CheckOf(fixed, "Test.esm").findings.empty());
    Fixture g(fixed, "Test.esm");
    res = g.ed->Apply(Op(R"({"op":"refresh-header"})"));
    CHECK(res.ok && res.changes.size() == 1 && res.changes[0].what == "unchanged");
    // No ONAM at all: both temporary overrides are missing.
    r = CheckOf(build({}), "Test.esm");
    CHECK(CountCode(r, "ONAM_MISSING") == 2 && CountCode(r, "ONAM_EXTRA") == 0);
}

// ONAM entries with no record behind them, judged with and without the masters' files. The game takes a master's
// temporary reference, LAND or NAVM, when its cell loads, only from the file the last ONAM entry names: an entry for
// a temporary one with no copy here removes it (warning); a persistent one, another record type, a form no master
// holds or a copy in a plugin that is no master (made at start) is untouched (note).
void TestCheckOnamGap() {
    auto temp = TestTemp() / L"skqeedit_check_onam";
    std::filesystem::create_directories(temp);
    auto cellWith = [](uint32_t cellId, const Bytes& pers, const Bytes& tmp) {
        Bytes cell = Join({Sub("EDID", Str("C")), Sub("DATA", Bytes{1, 0})});
        Bytes kids;
        if (!pers.empty()) kids = Join({kids, Group(cellId, 8, pers)});
        if (!tmp.empty()) kids = Join({kids, Group(cellId, 9, tmp)});
        return Group(Label("CELL"), 0, Group(cellId & 0xF, 2, Group(0, 3, Join({Rec("CELL", 0, cellId, cell), Group(cellId, 6, kids)}))));
    };
    // Skyrim.esm: a temporary REFR 002001 and ACHR 002002, a persistent REFR 002003, a KYWD 000902.
    WriteStub(temp / L"Skyrim.esm", 1, {},
              Join({Group(Label("KYWD"), 0, Rec("KYWD", 0, 0x00000902, Sub("EDID", Str("K")))),
                    cellWith(0x00001000, Rec("REFR", 0x400, 0x00002003, PlacedBody()),
                             Join({Rec("REFR", 0, 0x00002001, PlacedBody()), Rec("ACHR", 0, 0x00002002, PlacedBody())}))}));
    // Plain.esp (no master): a temporary REFR of its own, 01002010.
    WriteStub(temp / L"Plain.esp", 0, {"Skyrim.esm"}, cellWith(0x01001001, {}, Rec("REFR", 0, 0x01002010, PlacedBody())));
    auto build = [&](uint32_t flags, const Bytes& onam, const Bytes& pers) {
        Bytes tes4 = Join({Sub("HEDR", Hedr(1.71f, 0, 0x801)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0)),
                           Sub("MAST", Str("Plain.esp")), Sub("DATA", Bytes(8, 0)), Sub("ONAM", onam), Sub("INTV", Bytes{1, 0, 0, 0})});
        return TrueCount(Join({Rec("TES4", flags, 0, tes4), pers.empty() ? Bytes{} : cellWith(0x00001000, pers, {})}));
    };
    auto sevOf = [](const CheckReport& r, const std::string& form) -> std::string {
        for (const auto& f : r.findings)
            if (f.code == "ONAM_EXTRA" && f.form == form) return f.severity;
        return "";
    };
    // Test.esm keeps a persistent override of 002003; ONAM lists it, the temporary 002001 and 002002 (no record here),
    // the KYWD, 009999 (no master holds it), Plain.esp's 002010 and its own 000801.
    Bytes file = build(1, Ids({0x00002001, 0x00002002, 0x00002003, 0x00000902, 0x00009999, 0x01002010, 0x02000801}),
                       Rec("REFR", 0x400, 0x00002003, PlacedBody()));
    CheckReport r = CheckOf(file, "Test.esm", temp.wstring());
    CHECK(CountCode(r, "ONAM_EXTRA") == 7 && CountCode(r, "ONAM_MISSING") == 0);
    CHECK(sevOf(r, "Skyrim.esm:002001") == "warning" && sevOf(r, "Skyrim.esm:002002") == "warning");
    CHECK(sevOf(r, "Skyrim.esm:002003") == "note" && sevOf(r, "Skyrim.esm:000902") == "note" && sevOf(r, "Skyrim.esm:009999") == "note" &&
          sevOf(r, "Plain.esp:002010") == "note" && sevOf(r, "Test.esm:000801") == "note");
    for (const auto& f : r.findings) {
        if (f.code != "ONAM_EXTRA") continue;
        if (f.form == "Skyrim.esm:002002") CHECK(f.type == "ACHR" && f.what.find("temporary ACHR of Skyrim.esm") != std::string::npos && f.game.find("removes it") != std::string::npos);
        if (f.form == "Skyrim.esm:002003") CHECK(f.type == "REFR" && f.what.find("persistent REFR override") != std::string::npos);
        if (f.form == "Skyrim.esm:000902") CHECK(f.type == "KYWD" && f.game.find("not a placed reference") != std::string::npos);
        if (f.form == "Skyrim.esm:009999") CHECK(f.game.find("no master holds") != std::string::npos);
        if (f.form == "Plain.esp:002010") CHECK(f.game.find("Plain.esp is not a master") != std::string::npos);
        if (f.severity == "note") CHECK(f.game.rfind("no effect", 0) == 0);
    }
    // Without the masters' files: every entry with no record behind it is a warning that says the masters were not read.
    r = CheckOf(file, "Test.esm");
    CHECK(CountCode(r, "ONAM_EXTRA") == 7);
    for (const char* form : {"Skyrim.esm:002001", "Skyrim.esm:002002", "Skyrim.esm:000902", "Skyrim.esm:009999", "Plain.esp:002010"})
        CHECK(sevOf(r, form) == "warning");
    CHECK(sevOf(r, "Skyrim.esm:002003") == "note" && sevOf(r, "Test.esm:000801") == "note");
    // refresh-header drops every entry with no override behind it; the check is then clean.
    std::vector<Value> ops = FixOps(r, {"ONAM_EXTRA"}, L"");
    CHECK(ops.size() == 1 && ops[0].Find("op")->AsString() == "refresh-header");
    Fixture f(file, "Test.esm");
    for (const auto& op : ops) CHECK(f.ed->Apply(op).ok);
    CHECK(CountCode(CheckOf(f.Out(), "Test.esm", temp.wstring()), "ONAM_EXTRA") == 0);

    // A plugin that is no master but keeps an ONAM: its entries fill the same map, so an entry with no record behind it
    // removes the master's temporary reference too (fix: rebuild-onam); nothing else is reported for it.
    Bytes plain = build(0, Ids({0x00002001, 0x00002003, 0x00009999}), {});
    r = CheckOf(plain, "Test.esp", temp.wstring());
    CHECK(CountCode(r, "ONAM_EXTRA") == 3 && CountCode(r, "ONAM_MISSING") == 0);
    CHECK(sevOf(r, "Skyrim.esm:002001") == "warning" && sevOf(r, "Skyrim.esm:002003") == "note" && sevOf(r, "Skyrim.esm:009999") == "note");
    ops = FixOps(r, {"ONAM_EXTRA"}, temp.wstring());
    CHECK(ops.size() == 1 && ops[0].Find("op")->AsString() == "rebuild-onam");
    Fixture g(plain, "Test.esp");
    for (const auto& op : ops) CHECK(g.ed->Apply(op).ok);
    CHECK(Tes4Sub(g.Out(), "ONAM").empty());
    CHECK(CountCode(CheckOf(g.Out(), "Test.esp", temp.wstring()), "ONAM_EXTRA") == 0);
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
}

// One ONAM rule for rebuild-onam, refresh-header, SyncOnam and the check: required entries (non-deleted temporary
// placed references, ACHR included, LAND, NAVM) are added; a deleted override or a dialogue override (DIAL, INFO)
// already listed stays and is never added (what Dawnguard.esm holds); delete-record takes the entry out and nothing
// puts it back.
void TestOnamOneRule() {
    Bytes temps = Join({Rec("REFR", 0, 0x00012345, PlacedBody()), Rec("REFR", 0x20, 0x00012348, Bytes{}), Rec("REFR", 0x20, 0x00012350, Bytes{}),
                        Rec("REFR", 0, 0x00012360, PlacedBody())});
    Bytes dial = Group(Label("DIAL"), 0, Join({Rec("DIAL", 0, 0x00013000, Sub("EDID", Str("D"))), Rec("DIAL", 0, 0x00013001, Sub("EDID", Str("E")))}));
    Bytes base = EsmWithCell({}, temps, Sub("ONAM", Ids({0x00012345, 0x00012348, 0x00013000})));
    Bytes in = Join({base, dial});
    // The check: 012360 missing; the listed deleted one and the listed DIAL are fine; nothing else is asked for.
    CheckReport r = CheckOf(in, "Test.esm");
    CHECK(CountCode(r, "ONAM_MISSING") == 1 && FirstOf(r, "ONAM_MISSING")->form == "Skyrim.esm:012360");
    CHECK(CountCode(r, "ONAM_EXTRA") == 0);
    const Bytes want = Ids({0x00012345, 0x00012348, 0x00012360, 0x00013000});
    Fixture a(in, "Test.esm");
    CHECK(a.ed->Apply(Op(R"({"op":"rebuild-onam"})")).ok && Tes4Sub(a.Out(), "ONAM") == want);
    Fixture b(in, "Test.esm");
    CHECK(b.ed->Apply(Op(R"({"op":"refresh-header","count":false,"next":false})")).ok && Tes4Sub(b.Out(), "ONAM") == want);
    CHECK(CountCode(CheckOf(a.Out(), "Test.esm"), "ONAM_MISSING") == 0 && CountCode(CheckOf(a.Out(), "Test.esm"), "ONAM_EXTRA") == 0);
    // delete-record of a listed override: its entry goes, and neither rebuild-onam nor refresh-header puts it back.
    Fixture c(in, "Test.esm");
    CHECK(c.ed->Apply(Op(R"({"op":"delete-record","form":"Skyrim.esm:012345"})")).ok);
    CHECK(Tes4Sub(c.Out(), "ONAM") == Ids({0x00012348, 0x00013000}));
    CHECK(c.ed->Apply(Op(R"({"op":"rebuild-onam"})")).ok && Tes4Sub(c.Out(), "ONAM") == Ids({0x00012348, 0x00012360, 0x00013000}));
    Fixture d(c.Out(), "Test.esm");
    OpResult res = d.ed->Apply(Op(R"({"op":"refresh-header","count":false,"next":false})"));
    CHECK(res.ok && Tes4Sub(d.Out(), "ONAM") == Ids({0x00012348, 0x00012360, 0x00013000}));
}

// A reference below 0x800 into a master other than Skyrim.esm is read as Skyrim.esm's below 1.71, at index 00 too
// (masters [Update.esm]): the check judges it by the master's name, as set-header does.
void TestCheckLowRefByName() {
    Bytes in = VersionPlugin(1.70f, {"Update.esm"}, 0x01000800, {0x00000123});
    CheckReport r = CheckOf(in, "Test.esp");
    CHECK(CountCode(r, "LOW_ID_REF_WITHOUT_171") == 1);
    Fixture f(VersionPlugin(1.71f, {"Update.esm"}, 0x01000800, {0x00000123}));
    OpResult res = f.ed->Apply(Op(R"({"op":"set-header","version":1.70})"));
    CHECK(!res.ok && res.code == "low_id_needs_171");
}

void TestCheckMasters() {
    auto temp = TestTemp() / L"skqeedit_check";
    std::filesystem::create_directories(temp);
    // The keywords the WEAP below points at, each in its master's file (references into masters are checked).
    auto kywdAt = [](uint32_t id) { return Group(Label("KYWD"), 0, Rec("KYWD", 0, id, Sub("EDID", Str("K")))); };
    WriteStub(temp / L"Skyrim.esm", 1, {}, kywdAt(0x00000902));
    WriteStub(temp / L"Update.esm", 1, {"Skyrim.esm"}, kywdAt(0x01000901));
    WriteStub(temp / L"Mod.esp", 0, {"Skyrim.esm"}, kywdAt(0x01000903));
    WriteStub(temp / L"Flagged.esp", 1, {"Skyrim.esm"});
    // Update.esm before Skyrim.esm (it depends on it), Mod.esp before Flagged.esp (an ESM-flagged .esp), Extra.esm
    // missing, Flagged.esp unused.
    auto tes4For = [](std::initializer_list<const char*> names) {
        Bytes t = Sub("HEDR", Hedr(1.71f, 0, 0x801));
        for (const char* m : names) t = Join({t, Sub("MAST", Str(m)), Sub("DATA", Bytes(8, 0))});
        return Join({t, Sub("INTV", Bytes{1, 0, 0, 0})});
    };
    // KWDA points at Update (00), Skyrim (01), Mod (02).
    Bytes weap = Join({Sub("EDID", Str("W")), Sub("KSIZ", Bytes{3, 0, 0, 0}),
                       Sub("KWDA", Bytes{0x01, 0x09, 0x00, 0x00, 0x02, 0x09, 0x00, 0x01, 0x03, 0x09, 0x00, 0x02})});
    Bytes file = TrueCount(Join({Rec("TES4", 0, 0, tes4For({"Update.esm", "Skyrim.esm", "Mod.esp", "Flagged.esp", "Extra.esm"})),
                                 Group(Label("WEAP"), 0, Rec("WEAP", 0, 0x05000800, weap))}));
    CheckReport r = CheckOf(file, "Test.esp", temp.wstring());
    CHECK(CountCode(r, "MASTER_MISSING") == 1 && FirstOf(r, "MASTER_MISSING")->field == "Extra.esm");
    CHECK(CountCode(r, "MASTER_UNUSED") == 2);  // Flagged.esp and Extra.esm
    CHECK(CountCode(r, "MASTER_ORDER") == 1);
    CHECK(CountCode(r, "MASTER_GROUP_ORDER") == 1);  // Extra.esm is missing: its place is not judged
    bool dep = false, group = false;
    for (const auto& f : r.findings) {
        if (f.code != "MASTER_ORDER" && f.code != "MASTER_GROUP_ORDER") continue;
        if (f.field == "Skyrim.esm" && f.what.find("Update.esm") != std::string::npos) dep = true;
        if (f.field == "Flagged.esp" && f.what.find("Mod.esp") != std::string::npos) group = true;
    }
    CHECK(dep && group);

    // Without the missing one: the fixes sort and clean, and the result checks clean.
    Bytes file2 = TrueCount(Join({Rec("TES4", 0, 0, tes4For({"Update.esm", "Skyrim.esm", "Mod.esp", "Flagged.esp"})),
                                  Group(Label("WEAP"), 0, Rec("WEAP", 0, 0x04000800, weap))}));
    r = CheckOf(file2, "Test.esp", temp.wstring());
    CHECK(CountCode(r, "MASTER_ORDER") == 1 && CountCode(r, "MASTER_GROUP_ORDER") == 1 && CountCode(r, "MASTER_UNUSED") == 1 && CountCode(r, "MASTER_MISSING") == 0);
    // Warnings and notes: fixed only when their codes are named.
    CHECK(FixOps(r, {}, temp.wstring()).empty());
    std::vector<Value> ops = FixOps(r, {"MASTER_UNUSED", "MASTER_ORDER", "MASTER_GROUP_ORDER"}, temp.wstring());
    CHECK(ops.size() == 2 && ops[0].Find("op")->AsString() == "clean-masters" && ops[1].Find("op")->AsString() == "sort-masters");
    Fixture f(file2);
    for (const auto& op : ops) CHECK(f.ed->Apply(op).ok);
    std::vector<std::string> want{"Skyrim.esm", "Update.esm", "Mod.esp"};
    CHECK(f.ed->masters() == want);
    CheckReport after = CheckOf(f.Out(), "Test.esp", temp.wstring());
    CHECK(after.findings.empty());

    // A master listed twice.
    Bytes file3 = TrueCount(Join({Rec("TES4", 0, 0, tes4For({"Skyrim.esm", "Skyrim.esm"})), Group(Label("WEAP"), 0, Rec("WEAP", 0, 0x02000800, weap))}));
    r = CheckOf(file3, "Test.esp", temp.wstring());
    CHECK(CountCode(r, "MASTER_DUPLICATE") == 1);
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
}

bool HasOp(const std::vector<Value>& ops, const char* name) {
    for (const auto& op : ops)
        if (op.Find("op") && op.Find("op")->AsString() == name) return true;
    return false;
}

// An LE plugin (HEDR 0.94) with an own object ID below 0x800: stamping 1.71 would label unconverted records as SE,
// so no fix sets the header; asked for by code, it is refused with the reason.
void TestCheckLeNoHeaderStamp() {
    Bytes hdpt = Join({Sub("EDID", Str("H"))});
    Bytes tes4 = Join({Sub("HEDR", Hedr(0.94f, 0, 0x402)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0)), Sub("INTV", Bytes{1, 0, 0, 0})});
    Bytes file = TrueCount(Join({Rec("TES4", 0, 0, tes4), Group(Label("HDPT"), 0, Rec("HDPT", 0, 0x01000401, hdpt, 43))}));
    CheckReport r = CheckOf(file);
    CHECK(CountCode(r, "HEDR_094") == 1);
    CHECK(CountCode(r, "LOW_ID_WITHOUT_171") == 1);
    if (const Finding* f = FirstOf(r, "LOW_ID_WITHOUT_171")) CHECK(f->fix.empty() && f->game.find("0.94") != std::string::npos);
    std::vector<std::string> notFixed;
    std::vector<Value> ops = FixOps(r, {}, L"", &notFixed);
    CHECK(!HasOp(ops, "set-header"));
    ops = FixOps(r, {"LOW_ID_WITHOUT_171"}, L"", &notFixed);
    CHECK(ops.empty() && !notFixed.empty());
    if (!notFixed.empty()) CHECK(notFixed[0].find("LOW_ID_WITHOUT_171") != std::string::npos);
}

// Plain --fix (no codes) fixes errors only; notes and warnings only when their codes are named. Skyrim.esm is never
// removed as an unused master.
void TestCheckFixDefault() {
    Bytes weap = Join({Sub("EDID", Str("W"))});
    Bytes tes4 = Join({Sub("HEDR", Hedr(1.70f, 7, 0x700)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0)),
                       Sub("MAST", Str("Update.esm")), Sub("DATA", Bytes(8, 0)), Sub("INTV", Bytes{1, 0, 0, 0})});
    Bytes file = Join({Rec("TES4", 0, 0, tes4), Group(Label("WEAP"), 0, Rec("WEAP", 0, 0x02000900, weap))});
    CheckReport r = CheckOf(file);
    // Notes only: HEDR_170, HEDR_COUNT, NEXT_OBJECT_ID, MASTER_UNUSED (both masters).
    bool notesOnly = !r.findings.empty();
    for (const auto& f : r.findings) notesOnly = notesOnly && f.severity == "note";
    CHECK(notesOnly && CountCode(r, "MASTER_UNUSED") == 2 && CountCode(r, "HEDR_170") == 1);
    CHECK(FixOps(r, {}, L"").empty());
    // Named: the masters go, but Skyrim.esm stays (and is listed as not fixed).
    std::vector<std::string> notFixed;
    std::vector<Value> ops = FixOps(r, {"MASTER_UNUSED"}, L"", &notFixed);
    CHECK(ops.size() == 1 && HasOp(ops, "clean-masters"));
    // No data folder: the masters' copies cannot be read, so the fix says FormIDs only (winners:false); with one it names it.
    CHECK(ops[0].Find("winners") && !ops[0].Find("winners")->AsBool() && !ops[0].Find("data"));
    {
        std::vector<Value> withData = FixOps(r, {"MASTER_UNUSED"}, L"C:\somewhere");
        CHECK(withData.size() == 1 && !withData[0].Find("winners") && withData[0].Find("data") && withData[0].Find("data")->AsString() == "C:\somewhere");
    }
    CHECK(notFixed.size() == 1 && notFixed[0].find("Skyrim.esm") != std::string::npos);
    Fixture f(file);
    for (const auto& op : ops) CHECK(f.ed->Apply(op).ok);
    std::vector<std::string> want{"Skyrim.esm"};
    CHECK(f.ed->masters() == want);
}

// MASTER_ORDER and MASTER_GROUP_ORDER: warnings (no crash is established), one finding per misplaced master, and a
// missing master is not judged by its name.
void TestCheckMasterOrderSeverity() {
    auto temp = TestTemp() / L"skqeedit_check_order";
    std::filesystem::create_directories(temp);
    WriteStub(temp / L"Skyrim.esm", 1, {});
    WriteStub(temp / L"Update.esm", 1, {"Skyrim.esm"});
    WriteStub(temp / L"Dawnguard.esm", 1, {"Skyrim.esm", "Update.esm"});
    WriteStub(temp / L"Mod.esp", 0, {"Skyrim.esm"});
    Bytes weap = Join({Sub("EDID", Str("W")), Sub("KSIZ", Bytes{1, 0, 0, 0}), Sub("KWDA", Bytes{0x01, 0x09, 0x00, 0x00})});
    // Skyrim.esm is listed after both masters that depend on it; Missing.esm (no file) after Mod.esp.
    Bytes tes4 = Sub("HEDR", Hedr(1.71f, 0, 0x801));
    for (const char* m : {"Update.esm", "Dawnguard.esm", "Skyrim.esm", "Mod.esp", "Missing.esm"}) tes4 = Join({tes4, Sub("MAST", Str(m)), Sub("DATA", Bytes(8, 0))});
    tes4 = Join({tes4, Sub("INTV", Bytes{1, 0, 0, 0})});
    Bytes file = TrueCount(Join({Rec("TES4", 0, 0, tes4), Group(Label("WEAP"), 0, Rec("WEAP", 0, 0x05000800, weap))}));
    CheckReport r = CheckOf(file, "Test.esp", temp.wstring());
    CHECK(CountCode(r, "MASTER_ORDER") == 1);
    CHECK(CountCode(r, "MASTER_GROUP_ORDER") == 0);
    if (const Finding* f = FirstOf(r, "MASTER_ORDER")) {
        CHECK(f->severity == "warning" && f->field == "Skyrim.esm");
        CHECK(f->game.find("crash") == std::string::npos || f->game.find("not established") != std::string::npos);
    }
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
}

// --- check: the gaps of the area G runs ---------------------------------------

Bytes PluginWith(uint32_t tes4Flags, uint32_t next, const Bytes& groups, std::initializer_list<const char*> masters = {"Skyrim.esm"}) {
    Bytes tes4 = Sub("HEDR", Hedr(1.71f, 0, next));
    for (const char* m : masters) tes4 = Join({tes4, Sub("MAST", Str(m)), Sub("DATA", Bytes(8, 0))});
    tes4 = Join({tes4, Sub("INTV", Bytes{1, 0, 0, 0})});
    return TrueCount(Join({Rec("TES4", tes4Flags, 0, tes4), groups}));
}

// A light plugin's next object ID past 0xFFF: the next new form would not fit (a note: every Creation Club light
// plugin has one). Not for a full plugin.
void TestCheckNextIdLight() {
    Bytes weap = Group(Label("WEAP"), 0, Rec("WEAP", 0, 0x01000800, Sub("EDID", Str("W"))));
    CheckReport r = CheckOf(PluginWith(0x200, 0x1000, weap));
    CHECK(CountCode(r, "NEXT_OBJECT_ID_LIGHT") == 1);
    if (const Finding* f = FirstOf(r, "NEXT_OBJECT_ID_LIGHT")) CHECK(f->severity == "note" && f->what.find("001000") != std::string::npos);
    // The high byte is not part of the counter.
    r = CheckOf(PluginWith(0x200, 0xFF001000, weap));
    CHECK(CountCode(r, "NEXT_OBJECT_ID_LIGHT") == 1);
    // Light by its name.
    r = CheckOf(PluginWith(0, 0x1000, weap), "Test.esl");
    CHECK(CountCode(r, "NEXT_OBJECT_ID_LIGHT") == 1);
    // The last light ID is still free: fine. A full plugin: fine.
    r = CheckOf(PluginWith(0x200, 0xFFF, weap));
    CHECK(CountCode(r, "NEXT_OBJECT_ID_LIGHT") == 0);
    r = CheckOf(PluginWith(0, 0x1000, weap));
    CHECK(CountCode(r, "NEXT_OBJECT_ID_LIGHT") == 0);
}

// A top group whose label is not the type of the records in it (an error, one per group).
void TestCheckTopGroupLabel() {
    Bytes weaps = Join({Rec("WEAP", 0, 0x01000800, Sub("EDID", Str("W1"))), Rec("WEAP", 0, 0x01000801, Sub("EDID", Str("W2")))});
    CheckReport r = CheckOf(PluginWith(0, 0x802, Group(Label("ARMO"), 0, weaps)));
    CHECK(CountCode(r, "TOP_GROUP_LABEL") == 1);
    if (const Finding* f = FirstOf(r, "TOP_GROUP_LABEL")) {
        CHECK(f->severity == "error" && f->field == "ARMO" && f->what.find("WEAP") != std::string::npos);
    }
    r = CheckOf(PluginWith(0, 0x802, Group(Label("WEAP"), 0, weaps)));
    CHECK(CountCode(r, "TOP_GROUP_LABEL") == 0);
    // CELL, WRLD and DIAL top groups hold their records' children in sub-groups: only direct records count.
    r = CheckOf(TrueCount(SamplePlugin()));
    CHECK(r.findings.size() == 1 && r.findings[0].code == "SUBRECORD_UNDECODABLE");
}

// Record flag 0x4000 is Partial Form on CELL, WRLD and DIAL only; on other types (a REFR here) it has no name.
void TestCheckPartialFormTypes() {
    Bytes cell = Join({Sub("EDID", Str("C")), Sub("DATA", Bytes{1, 0})});
    Bytes refr = Join({Sub("NAME", Bytes{0x00, 0x08, 0x00, 0x01}), Sub("DATA", Bytes(24, 0))});
    uint32_t cellId = 0x00000D00;
    Bytes kids = Group(cellId, 6, Group(cellId, 9, Rec("REFR", 0x4000, 0x00000D01, refr)));
    Bytes interior = Group(Label("CELL"), 0, Group(0, 2, Group(0, 3, Join({Rec("CELL", 0x4000, cellId, cell), kids}))));
    Bytes groups = Join({Group(Label("WEAP"), 0, Rec("WEAP", 0, 0x01000800, Sub("EDID", Str("W")))),
                         Group(Label("WRLD"), 0, Rec("WRLD", 0x4000, 0x0000003C, Sub("EDID", Str("Tamriel")))),
                         Group(Label("DIAL"), 0, Rec("DIAL", 0x4000, 0x00000E00, Sub("EDID", Str("D")))), interior});
    CheckReport r = CheckOf(PluginWith(0, 0x801, groups));
    CHECK(CountCode(r, "PARTIAL_FORM") == 3);
    bool refrPartial = false;
    for (const auto& f : r.findings)
        if (f.code == "PARTIAL_FORM" && f.type == "REFR") refrPartial = true;
    CHECK(!refrPartial);
    CHECK(CountCode(r, "UNNAMED_RECORD_FLAG") == 1);
    if (const Finding* f = FirstOf(r, "UNNAMED_RECORD_FLAG")) CHECK(f->type == "REFR" && f->severity == "note" && f->form == "Skyrim.esm:000D01");
}

Bytes Eitm(const char* edid, uint32_t ench) { return Join({Sub("EDID", Str(edid)), Sub("EITM", Ids({ench}))}); }

Bytes Lvlo(uint32_t ref) {
    Bytes b;
    U16(&b, 1);
    U16(&b, 0);
    U32(&b, ref);
    U16(&b, 1);
    U16(&b, 0);
    return Sub("LVLO", b);
}

Bytes ListBody(const char* edid, std::initializer_list<uint32_t> refs) {
    Bytes b = Join({Sub("EDID", Str(edid)), Sub("LLCT", Bytes{static_cast<uint8_t>(refs.size())})});
    for (uint32_t ref : refs) b = Join({b, Lvlo(ref)});
    return b;
}

// References in this plugin: to nothing (INVALID_REF), to a record of a type the field doesn't hold (WRONG_TYPE, by
// the table set and add-item use). A master's form without its file is not judged.
void TestCheckReferences() {
    Bytes groups = Join({Group(Label("ENCH"), 0, Rec("ENCH", 0, 0x01000800, Sub("EDID", Str("E")))),
                         Group(Label("WEAP"), 0, Join({Rec("WEAP", 0, 0x01000801, Eitm("Fine", 0x01000800)),
                                                       Rec("WEAP", 0, 0x01000802, Eitm("Nothing", 0x0100DEAD)),
                                                       Rec("WEAP", 0, 0x01000803, Eitm("Weapon", 0x01000801)),
                                                       Rec("WEAP", 0, 0x01000804, Eitm("Master", 0x00012345)),
                                                       Rec("WEAP", 0, 0x01000807, Eitm("Engine", 0x00000028))})),
                         Group(Label("LVLI"), 0, Rec("LVLI", 0, 0x01000805, ListBody("Items", {0x01000801, 0x01000806}))),
                         Group(Label("LVLN"), 0, Rec("LVLN", 0, 0x01000806, ListBody("Actors", {})))});
    CheckReport r = CheckOf(PluginWith(0, 0x808, groups));
    CHECK(CountCode(r, "INVALID_REF") == 1);
    if (const Finding* f = FirstOf(r, "INVALID_REF")) {
        CHECK(f->severity == "warning" && f->form == "Test.esp:000802" && f->field == "EITM" && f->what.find("Test.esp:00DEAD") != std::string::npos);
    }
    CHECK(CountCode(r, "WRONG_TYPE") == 2);
    bool weap = false, lvln = false;
    for (const auto& f : r.findings) {
        if (f.code != "WRONG_TYPE") continue;
        CHECK(f.severity == "warning");
        if (f.form == "Test.esp:000803" && f.what.find("WEAP") != std::string::npos && f.what.find("ENCH") != std::string::npos) weap = true;
        if (f.form == "Test.esp:000805" && f.field == "LVLO" && f.what.find("LVLN") != std::string::npos) lvln = true;
    }
    CHECK(weap && lvln);
}

// References into masters, read from their files: a missing form, a wrong type, a form a later master injects under
// the first one's index (found: fine).
void TestCheckReferencesInMasters() {
    auto temp = TestTemp() / L"skqeedit_check_refs";
    std::filesystem::create_directories(temp);
    WriteStub(temp / L"Skyrim.esm", 1, {},
              Join({Group(Label("KYWD"), 0, Rec("KYWD", 0, 0x00000901, Sub("EDID", Str("K")))),
                    Group(Label("WEAP"), 0, Rec("WEAP", 0, 0x00000903, Sub("EDID", Str("W"))))}));
    WriteStub(temp / L"Update.esm", 1, {"Skyrim.esm"}, Group(Label("KYWD"), 0, Rec("KYWD", 0, 0x00000904, Sub("EDID", Str("Injected")))));
    // 000028: one of Skyrim.esm's object IDs below 0x800, the engine's own forms, not looked for.
    Bytes weap = Join({Sub("EDID", Str("Mine")), Sub("KSIZ", Bytes{5, 0, 0, 0}),
                       Sub("KWDA", Ids({0x00000901, 0x00000902, 0x00000903, 0x00000904, 0x00000028}))});
    Bytes file = PluginWith(0, 0x801, Group(Label("WEAP"), 0, Rec("WEAP", 0, 0x02000800, weap)), {"Skyrim.esm", "Update.esm"});
    CheckReport r = CheckOf(file, "Test.esp", temp.wstring());
    CHECK(CountCode(r, "INVALID_REF") == 1);
    if (const Finding* f = FirstOf(r, "INVALID_REF")) CHECK(f->what.find("Skyrim.esm:000902") != std::string::npos && f->field == "KWDA");
    CHECK(CountCode(r, "WRONG_TYPE") == 1);
    if (const Finding* f = FirstOf(r, "WRONG_TYPE")) CHECK(f->what.find("Skyrim.esm:000903") != std::string::npos && f->what.find("KYWD") != std::string::npos);
    // Without the masters' files nothing is judged, and the report says so.
    r = CheckOf(file);
    CHECK(CountCode(r, "INVALID_REF") == 0 && CountCode(r, "WRONG_TYPE") == 0);
    bool said = false;
    for (const auto& k : r.skipped) said = said || k.find("references") != std::string::npos;
    CHECK(said);
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
}

// Leveled lists that contain themselves, directly or through other lists: one error per cycle, naming the chain
// from the first list of the cycle reached. A diamond and a list named twice are no cycle; a list that only
// leads into a cycle is not part of its chain.
void TestCheckLeveledCycles() {
    Bytes lvli = Join({Rec("LVLI", 0, 0x01000800, ListBody("SelfI", {0x01000800})),
                       Rec("LVLI", 0, 0x01000806, ListBody("DiaA", {0x01000807, 0x01000808})),
                       Rec("LVLI", 0, 0x01000807, ListBody("DiaB", {0x01000809})), Rec("LVLI", 0, 0x01000808, ListBody("DiaC", {0x01000809})),
                       Rec("LVLI", 0, 0x01000809, ListBody("DiaD", {})), Rec("LVLI", 0, 0x0100080A, ListBody("DupA", {0x0100080B, 0x0100080B})),
                       Rec("LVLI", 0, 0x0100080B, ListBody("DupB", {})), Rec("LVLI", 0, 0x0100080C, ListBody("Outside", {0x0100080D})),
                       Rec("LVLI", 0, 0x0100080D, ListBody("InM", {0x0100080E})), Rec("LVLI", 0, 0x0100080E, ListBody("InN", {0x0100080D})),
                       Rec("LVLI", 0, 0x0100080F, ListBody("P", {0x01000810})), Rec("LVLI", 0, 0x01000810, ListBody("Q", {0x0100080F})),
                       Rec("LVLI", 0, 0x01000811, ListBody("R", {0x01000812})), Rec("LVLI", 0, 0x01000812, ListBody("S", {0x01000811}))});
    Bytes lvln = Join({Rec("LVLN", 0, 0x01000801, ListBody("TwoA", {0x01000802})), Rec("LVLN", 0, 0x01000802, ListBody("TwoB", {0x01000801}))});
    Bytes lvsp = Join({Rec("LVSP", 0, 0x01000803, ListBody("ThreeA", {0x01000804})), Rec("LVSP", 0, 0x01000804, ListBody("ThreeB", {0x01000805})),
                       Rec("LVSP", 0, 0x01000805, ListBody("ThreeC", {0x01000803}))});
    Bytes file = PluginWith(0, 0x813, Join({Group(Label("LVLI"), 0, lvli), Group(Label("LVLN"), 0, lvln), Group(Label("LVSP"), 0, lvsp)}));
    CheckReport r = CheckOf(file);
    CHECK(CountCode(r, "LEVELED_CYCLE") == 6);  // self, two, three, outside (M, N), P-Q, R-S
    bool self = false, three = false, outside = false;
    for (const auto& f : r.findings) {
        if (f.code != "LEVELED_CYCLE") continue;
        CHECK(f.severity == "error");
        if (f.form == "Test.esp:000800" && f.what.find("SelfI [LVLI:Test.esp:000800] -> SelfI [LVLI:Test.esp:000800]") != std::string::npos) self = true;
        if (f.what.find("ThreeA [LVSP:Test.esp:000803] -> ThreeB [LVSP:Test.esp:000804] -> ThreeC [LVSP:Test.esp:000805] -> ThreeA") != std::string::npos) three = true;
        if (f.what.find("InM [LVLI:Test.esp:00080D] -> InN [LVLI:Test.esp:00080E] -> InM") != std::string::npos && f.what.find("Outside") == std::string::npos)
            outside = true;
        CHECK(f.what.find("Dia") == std::string::npos && f.what.find("Dup") == std::string::npos);
    }
    CHECK(self && three && outside);
    // 50 lists in one ring: one finding with the whole chain.
    Bytes ring;
    std::vector<std::string> names;
    for (uint32_t i = 0; i < 50; ++i) names.push_back("Ring" + std::to_string(i));
    for (uint32_t i = 0; i < 50; ++i) ring = Join({ring, Rec("LVLI", 0, 0x01000800 + i, ListBody(names[i].c_str(), {0x01000800 + (i + 1) % 50}))});
    r = CheckOf(PluginWith(0, 0x832, Group(Label("LVLI"), 0, ring)));
    CHECK(CountCode(r, "LEVELED_CYCLE") == 1);
    if (const Finding* f = FirstOf(r, "LEVELED_CYCLE")) CHECK(f->what.find("Ring49 [LVLI:Test.esp:000831] -> Ring0 [LVLI:Test.esp:000800]") != std::string::npos);
}

// A cycle closed by this plugin's override of a master's list, found with the masters' files; without them the
// report says the lists through masters were not followed.
void TestCheckLeveledCyclesThroughMasters() {
    auto temp = TestTemp() / L"skqeedit_check_cycles";
    std::filesystem::create_directories(temp);
    WriteStub(temp / L"Lists.esm", 1, {},
              Group(Label("LVLI"), 0, Join({Rec("LVLI", 0, 0x00000801, ListBody("ListA", {0x00000802})), Rec("LVLI", 0, 0x00000802, ListBody("ListB", {}))})));
    Bytes file = PluginWith(0, 0x800, Group(Label("LVLI"), 0, Rec("LVLI", 0, 0x00000802, ListBody("ListB", {0x00000801}))), {"Lists.esm"});
    CheckReport r = CheckOf(file, "Test.esp", temp.wstring());
    CHECK(CountCode(r, "LEVELED_CYCLE") == 1);
    if (const Finding* f = FirstOf(r, "LEVELED_CYCLE")) {
        CHECK(f->what.find("ListB [LVLI:Lists.esm:000802] -> ListA [LVLI:Lists.esm:000801] -> ListB") != std::string::npos);
    }
    // The master alone has no cycle.
    r = CheckFile((temp / L"Lists.esm").wstring(), g_data, CheckOptions{});
    CHECK(CountCode(r, "LEVELED_CYCLE") == 0);
    // No masters' files: not followed, and said.
    r = CheckOf(file);
    CHECK(CountCode(r, "LEVELED_CYCLE") == 0);
    bool said = false;
    for (const auto& k : r.skipped) said = said || k.find("leveled") != std::string::npos;
    CHECK(said);
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
}

// --fix CODE,..: codes the check doesn't have are refused, by name.
void TestCheckFixCodes() {
    std::vector<std::string> unknown = UnknownCheckCodes({"HEDR_COUNT", "NOT_A_CODE", "MASTER_UNUSED", "hedr_count"});
    CHECK(unknown.size() == 2 && unknown[0] == "NOT_A_CODE" && unknown[1] == "hedr_count");
    CHECK(UnknownCheckCodes({}).empty());
    // Every code the tests above produce is a known one.
    for (const char* c : {"NOT_A_PLUGIN", "DAMAGED_STRUCTURE", "DAMAGED_RECORD", "COMPRESSED_WONT_INFLATE", "PARTIAL_FORM", "UNNAMED_RECORD_FLAG",
                          "PERSISTENT_GROUP_NOT_FLAGGED", "FLAGGED_IN_TEMPORARY_GROUP", "LOW_ID_WITHOUT_171", "LOW_ID_REF_WITHOUT_171", "CK_CRASH_FIELD",
                          "HEDR_MISSING", "HEDR_170", "HEDR_094", "HEDR_VERSION_UNKNOWN", "HEDR_COUNT", "NEXT_OBJECT_ID", "NEXT_OBJECT_ID_LIGHT",
                          "MASTER_DUPLICATE", "MASTER_UNUSED", "MASTER_MISSING", "MASTER_ORDER", "MASTER_GROUP_ORDER", "ONAM_MISSING", "ONAM_EXTRA",
                          "TOP_GROUP_LABEL", "INVALID_REF", "WRONG_TYPE", "LEVELED_CYCLE"})
        CHECK(UnknownCheckCodes({c}).empty());
}

// Editor IDs: one printable-ASCII rule (bad_value) and one GMST code (gmst_edid) for add-record, set, copy-as-new
// and duplicate.
void TestEditorIdOneRule() {
    Bytes in = SamplePlugin();
    Fixture f(in);
    const std::string accented = std::string("Caf") + "\xC3\xA9";
    OpResult r = f.ed->Apply(Op((R"({"op":"add-record","type":"WEAP","edid":")" + accented + "\"}").c_str()));
    CHECK(!r.ok && r.code == "bad_value");
    r = f.ed->Apply(Op(R"({"op":"add-record","type":"WEAP","edid":"Tab\there"})"));
    CHECK(!r.ok && r.code == "bad_value");
    r = f.ed->Apply(Op((R"({"op":"set","form":"Test.esp:000800","field":"EDID","value":")" + accented + "\"}").c_str()));
    CHECK(!r.ok && r.code == "bad_value");
    r = f.ed->Apply(Op((R"({"op":"set","form":"Test.esp:000800","field":"EDID","value":")" + accented + R"(","force":true})").c_str()));
    CHECK(!r.ok && r.code == "bad_value");
    r = f.ed->Apply(Op((R"({"op":"duplicate","form":"Test.esp:000800","edid":")" + accented + "\"}").c_str()));
    CHECK(!r.ok && r.code == "bad_value");
    CHECK(Same(f.Out(), in));
    r = f.ed->Apply(Op(R"({"op":"add-record","type":"WEAP","edid":"Plain_Name-1 ok"})"));
    CHECK(r.ok);

    // Game settings: an own GMST keeps an editor ID and its first letter (the value type); an override keeps its
    // editor ID; a new one needs one. All gmst_edid.
    Bytes gmst = Join({Sub("EDID", Str("fTestSetting")), Sub("DATA", Bytes{0, 0, 0x80, 0x3F})});
    Bytes tes4 = Join({Sub("HEDR", Hedr(1.71f, 2, 0x801)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0))});
    Fixture g(Join({Rec("TES4", 0, 0, tes4), Group(Label("GMST"), 0, Rec("GMST", 0, 0x01000800, gmst))}));
    r = g.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"EDID","value":""})"));
    CHECK(!r.ok && r.code == "gmst_edid");
    r = g.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"EDID","value":"iTestSetting"})"));
    CHECK(!r.ok && r.code == "gmst_edid");
    r = g.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"EDID","value":"fRenamed"})"));
    CHECK(r.ok);
    r = g.ed->Apply(Op(R"({"op":"add-record","type":"GMST"})"));
    CHECK(!r.ok && r.code == "gmst_edid");
    r = g.ed->Apply(Op(R"({"op":"duplicate","form":"Test.esp:000800","edid":"iOther"})"));
    CHECK(!r.ok && r.code == "gmst_edid");
}

// ---- localized text ------------------------------------------------------------

// A strings file built here, independently of the editor's writer: the directory
// and the texts in the order given.
Bytes Table(int c, std::initializer_list<std::pair<uint32_t, std::string>> entries) {
    Bytes dir, blob;
    for (const auto& [id, text] : entries) {
        U32(&dir, id);
        U32(&dir, static_cast<uint32_t>(blob.size()));
        if (c) U32(&blob, static_cast<uint32_t>(text.size() + 1));
        blob.insert(blob.end(), text.begin(), text.end());
        blob.push_back(0);
    }
    Bytes out;
    U32(&out, static_cast<uint32_t>(entries.size()));
    U32(&out, static_cast<uint32_t>(blob.size()));
    out.insert(out.end(), dir.begin(), dir.end());
    out.insert(out.end(), blob.begin(), blob.end());
    return out;
}

Bytes Id(uint32_t id) {
    Bytes b;
    U32(&b, id);
    return b;
}

// L.esp: BOOK 801 "B" (FULL 2, DESC 3), MISC 800 "Ring" (FULL 1), MISC 802 "C" (no FULL).
Bytes LocPlugin(uint32_t flags = 0x80, const Bytes& ringFull = Id(1)) {
    Bytes book = Join({Sub("EDID", Str("B")), Sub("FULL", Id(2)), Sub("DESC", Id(3))});
    Bytes ring = Join({Sub("EDID", Str("Ring")), Sub("FULL", ringFull), Sub("DATA", Bytes{1, 0, 0, 0, 0, 0, 0, 0x3F})});
    Bytes c = Join({Sub("EDID", Str("C")), Sub("DATA", Bytes{1, 0, 0, 0, 0, 0, 0, 0x3F})});
    Bytes tes4 = Join({Sub("HEDR", Hedr(1.71f, 5, 0x803)), Sub("CNAM", Str("me")), Sub("INTV", Bytes{1, 0, 0, 0})});
    return Join({Rec("TES4", flags, 0, tes4), Group(Label("BOOK"), 0, Rec("BOOK", 0, 0x00000801, book)),
                 Group(Label("MISC"), 0, Join({Rec("MISC", 0, 0x00000800, ring), Rec("MISC", 0, 0x00000802, c)}))});
}

struct LocDir {
    std::filesystem::path root, in, out;
    explicit LocDir(const wchar_t* name) {
        root = TestTemp() / name;
        std::error_code ec;
        std::filesystem::remove_all(root, ec);
        in = root / L"in";
        out = root / L"out";
        std::filesystem::create_directories(in / L"Strings");
        std::filesystem::create_directories(out);
    }
    ~LocDir() {
        std::error_code ec;
        std::filesystem::remove_all(root, ec);
    }
    void Tables(const char* base, const char* lang, const Bytes& s, const Bytes& dl, const Bytes& il, bool writeIl = true) {
        std::string b = std::string(base) + "_" + lang;
        WriteBytes(in / L"Strings" / std::filesystem::u8path(b + ".STRINGS"), s);
        WriteBytes(in / L"Strings" / std::filesystem::u8path(b + ".DLSTRINGS"), dl);
        if (writeIl) WriteBytes(in / L"Strings" / std::filesystem::u8path(b + ".ILSTRINGS"), il);
    }
    Bytes OutTable(const char* file) { return ReadBytes(out / L"Strings" / std::filesystem::u8path(file)); }
    bool OutHas(const char* file) { return std::filesystem::exists(out / L"Strings" / std::filesystem::u8path(file)); }
};

uint32_t SubId(const Bytes& plugin, uint32_t form, const char* sig) {
    std::string err;
    auto doc = Document::FromMemory(plugin.data(), plugin.size(), "L.esp", &err);
    if (!doc) return 0xDEADBEEF;
    const auto* paths = doc->Find(form);
    if (!paths || paths->empty()) return 0xDEADBEEF;
    const Node* n = doc->At((*paths)[0]);
    Bytes scratch;
    const uint8_t* body;
    size_t size;
    if (!Document::PlainBody(*n, &scratch, &body, &size)) return 0xDEADBEEF;
    ParsedBody pb = ParseBody(body, size);
    for (const SubView& s : pb.subs)
        if (std::memcmp(s.sig.data(), sig, 4) == 0) return s.size == 4 ? (s.data[0] | s.data[1] << 8 | s.data[2] << 16 | static_cast<uint32_t>(s.data[3]) << 24) : 0xDEADBEEF;
    return 0xFFFFFFFE;  // none
}

Bytes SubBytes(const Bytes& plugin, uint32_t form, const char* sig) {
    std::string err;
    auto doc = Document::FromMemory(plugin.data(), plugin.size(), "L.esp", &err);
    if (!doc) return {};
    const auto* paths = doc->Find(form);
    if (!paths || paths->empty()) return {};
    Bytes scratch;
    const uint8_t* body;
    size_t size;
    if (!Document::PlainBody(*doc->At((*paths)[0]), &scratch, &body, &size)) return {};
    ParsedBody pb = ParseBody(body, size);
    for (const SubView& s : pb.subs)
        if (std::memcmp(s.sig.data(), sig, 4) == 0) return Bytes(s.data, s.data + s.size);
    return {};
}

void TestStringFiles() {
    // The writer: directory sorted by ID, one text per entry, lengths with the NUL.
    std::map<uint32_t, std::string> m{{5, "x5"}, {1, "Alpha"}};
    Bytes w = WriteStringFile(0, m);
    // count 2, data 9; (1,0) (5,6); "Alpha\0x5\0"
    Bytes want{2, 0, 0, 0, 9, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 5, 0, 0, 0, 6, 0, 0, 0, 'A', 'l', 'p', 'h', 'a', 0, 'x', '5', 0};
    CHECK(w == want);
    CHECK(WriteStringFile(1, {{3, "dl3"}}) == (Bytes{1, 0, 0, 0, 8, 0, 0, 0, 3, 0, 0, 0, 0, 0, 0, 0, 4, 0, 0, 0, 'd', 'l', '3', 0}));
    CHECK(WriteStringFile(2, {}) == (Bytes{0, 0, 0, 0, 0, 0, 0, 0}));
    // Read back, raw bytes kept (cp1252 E9, UTF-8 C3 A9).
    StringFile f;
    Bytes t = Table(0, {{1, "caf\xE9"}, {2, "caf\xC3\xA9"}});
    CHECK(ParseStringFile(0, t.data(), t.size(), &f));
    CHECK(f.raw.size() == 2 && f.raw[1] == "caf\xE9" && f.raw[2] == "caf\xC3\xA9" && f.damage.empty());
    CHECK(WriteStringFile(0, f.raw) == t);
    // Duplicate IDs: the same text is harmless; different text is a conflict nobody reads.
    StringFile d;
    Bytes dup = Table(0, {{1, "Dup first"}, {1, "Dup second"}, {2, "Same"}, {2, "Same"}});
    CHECK(ParseStringFile(0, dup.data(), dup.size(), &d));
    CHECK(d.duplicates == 2 && d.conflicts.size() == 1 && d.conflicts.count(1));
    StringTables st;
    CHECK(st.Parse(0, dup.data(), dup.size()));
    CHECK(st.Find(1, "strings") == nullptr);
    CHECK(st.Find(2, "strings") && *st.Find(2, "strings") == "Same");
    // An ID only in the DLSTRINGS is no text of a FULL's own table (FindOwn: what the editor's checks and copies
    // use); reading finds it there (Find: integration-8, as before integration-7, so a mod's text in another table
    // still shows).
    StringTables own;
    Bytes dl = Table(1, {{1, "Only in DL"}});
    CHECK(own.Parse(1, dl.data(), dl.size()));
    CHECK(own.FindOwn(1, "strings") == nullptr);
    CHECK(own.Find(1, "strings") && *own.Find(1, "strings") == "Only in DL");
    CHECK(own.Find(1, "dlstrings") && *own.Find(1, "dlstrings") == "Only in DL");
    // Damage is named: an offset past the data, sizes past the file.
    StringFile bad;
    Bytes past;
    U32(&past, 1);
    U32(&past, 2);
    U32(&past, 1);
    U32(&past, 50);
    past.push_back('x');
    past.push_back(0);
    CHECK(ParseStringFile(0, past.data(), past.size(), &bad));
    CHECK(bad.raw.empty() && bad.damage.find("past the data") != std::string::npos);
    StringFile cut;
    CHECK(!ParseStringFile(0, past.data(), past.size() - 1, &cut));
    CHECK(cut.damage.find("past the end") != std::string::npos);
    // A STRINGS entry without its NUL reads to the end of the data (tolerated).
    Bytes nonul;
    U32(&nonul, 1);
    U32(&nonul, 2);
    U32(&nonul, 7);
    U32(&nonul, 0);
    nonul.push_back('h');
    nonul.push_back('i');
    StringFile nn;
    CHECK(ParseStringFile(0, nonul.data(), nonul.size(), &nn) && nn.raw[7] == "hi" && nn.damage.empty());
}

void TestLocalizedEdit() {
    LocDir d(L"skqeedit_tests_loc_edit");
    Bytes in = LocPlugin();
    WriteBytes(d.in / L"L.esp", in);
    Bytes strings = Table(0, {{1, "Ring"}, {2, "Book"}});
    Bytes dl = Table(1, {{3, "Desc"}});
    Bytes il = Table(2, {});
    d.Tables("L", "english", strings, dl, il);
    {
        FileFixture f(d.in / L"L.esp");
        // In place: the record keeps its ID, the entry changes.
        OpResult r = f.ed->Apply(Op(R"({"op":"set","form":"L.esp:000800","field":"FULL","value":"New Ring"})"));
        CHECK(r.ok);
        CHECK(r.changes.size() == 1 && r.changes[0].before == "\"Ring\"" && r.changes[0].after == "\"New Ring\"");
        // The same text again changes nothing.
        r = f.ed->Apply(Op(R"({"op":"set","form":"L.esp:000800","field":"FULL","value":"New Ring"})"));
        CHECK(r.ok && r.changes.size() == 1 && r.changes[0].what == "unchanged");
        // A field with no subrecord: a new ID above the highest in all three tables (3).
        r = f.ed->Apply(Op(R"({"op":"add-sub","form":"L.esp:000802","sig":"FULL","value":"Bee"})"));
        CHECK(r.ok);
        // A description: DLSTRINGS, with CR LF kept.
        r = f.ed->Apply(Op(R"({"op":"set","form":"L.esp:000801","field":"DESC","value":"Line one\r\nLine two"})"));
        CHECK(r.ok);
        // Empty text under the flag is not settled: refused, ID 0 is the way.
        r = f.ed->Apply(Op(R"({"op":"set","form":"L.esp:000801","field":"FULL","value":""})"));
        CHECK(!r.ok && r.code == "empty_text");
        r = f.ed->Apply(Op(R"({"op":"add-sub","form":"L.esp:000801","sig":"FULL","value":"","after":"DESC"})"));
        CHECK(!r.ok && r.code == "empty_text");
        // A language the game doesn't have.
        r = f.ed->Apply(Op(R"({"op":"set","form":"L.esp:000800","field":"FULL","value":"x","language":"klingon"})"));
        CHECK(!r.ok && r.code == "bad_language");
        CHECK(f.ed->TableOutputs((d.out / L"L.esp").wstring()).size() == 3);
        SaveOptions so;
        std::string why;
        CHECK(f.ed->Save((d.out / L"L.esp").wstring(), so, &why));
        // Plugin: only MISC 802 gained FULL = 4.
        Bytes out = ReadBytes(d.out / L"L.esp");
        CHECK(SubId(out, 0x800, "FULL") == 1);
        CHECK(SubId(out, 0x802, "FULL") == 4);
        CHECK(SubId(out, 0x801, "DESC") == 3);
        // Every table byte for byte.
        CHECK(d.OutTable("L_english.STRINGS") == Table(0, {{1, "New Ring"}, {2, "Book"}, {4, "Bee"}}));
        CHECK(d.OutTable("L_english.DLSTRINGS") == Table(1, {{3, "Line one\r\nLine two"}}));
        CHECK(d.OutTable("L_english.ILSTRINGS") == il);
        // The output's tables exist now: a second save is refused without overwrite.
        CHECK(!f.ed->Save((d.out / L"L.esp").wstring(), so, &why));
        // Nothing was written into the input's tables.
        CHECK(ReadBytes(d.in / L"Strings" / L"L_english.STRINGS") == strings);
    }
    {
        // Undo restores the tables with the record; redo brings them back.
        FileFixture f(d.in / L"L.esp");
        CHECK(f.ed->Apply(Op(R"({"op":"set","form":"L.esp:000800","field":"FULL","value":"Undone"})")).ok);
        CHECK(f.ed->Dirty());
        CHECK(f.ed->Undo());
        CHECK(!f.ed->Dirty());
        CHECK(f.ed->TableOutputs((d.out / L"U.esp").wstring()).empty());
        CHECK(f.ed->Redo());
        CHECK(f.ed->Dirty());
        SaveOptions so;
        std::string why;
        // Saved under another name: the tables follow the output's name, holding every entry.
        CHECK(f.ed->Save((d.out / L"Renamed.esp").wstring(), so, &why));
        CHECK(d.OutTable("Renamed_english.STRINGS") == Table(0, {{1, "Undone"}, {2, "Book"}}));
        CHECK(d.OutTable("Renamed_english.DLSTRINGS") == dl);
        CHECK(!f.ed->Dirty());
    }
    {
        // Raw IDs: one in the field's own table, else refused (S3).
        FileFixture f(d.in / L"L.esp");
        CHECK(f.ed->Apply(Op(R"({"op":"set","form":"L.esp:000800","field":"FULL","value":2})")).ok);
        OpResult r = f.ed->Apply(Op(R"({"op":"set","form":"L.esp:000800","field":"FULL","value":999})"));
        CHECK(!r.ok && r.code == "string_dangling" && r.message.find("in no english table") != std::string::npos);
        r = f.ed->Apply(Op(R"({"op":"set","form":"L.esp:000800","field":"FULL","value":"[LSTRING:0x00000003]"})"));
        CHECK(!r.ok && r.code == "string_dangling" && r.message.find("only in the DLSTRINGS") != std::string::npos);
        r = f.ed->Apply(Op(R"({"op":"set","form":"L.esp:000801","field":"DESC","value":1})"));
        CHECK(!r.ok && r.code == "string_dangling");
        r = f.ed->Apply(Op(R"({"op":"add-sub","form":"L.esp:000802","sig":"FULL","value":3})"));
        CHECK(!r.ok && r.code == "string_dangling");
        r = f.ed->Apply(Op(R"({"op":"set","form":"L.esp:000800","field":"FULL","value":999,"force":true})"));
        CHECK(r.ok && !r.warnings.empty());
        CHECK(f.ed->Apply(Op(R"({"op":"set","form":"L.esp:000800","field":"FULL","value":0})")).ok);
        // A whole-subrecord raw of another size is refused under the flag.
        r = f.ed->Apply(Op(R"({"op":"set","form":"L.esp:000800","field":"FULL","raw":"52696E6700"})"));
        CHECK(!r.ok && r.code == "localized_damage");
        // No table was changed by any of this.
        CHECK(f.ed->TableOutputs((d.out / L"R.esp").wstring()).empty());
        // The ID index follows the ops: MISC now holds 2 like BOOK, so its text edit takes a new ID (4)...
        CHECK(f.ed->Apply(Op(R"({"op":"set","form":"L.esp:000800","field":"FULL","value":2})")).ok);
        r = f.ed->Apply(Op(R"({"op":"set","form":"L.esp:000800","field":"FULL","value":"Mine"})"));
        CHECK(r.ok && HasText(r.warnings, "shared"));
        // ...and BOOK, alone on 2 again, is edited in place; a new field after that takes 5.
        r = f.ed->Apply(Op(R"({"op":"set","form":"L.esp:000801","field":"FULL","value":"Book 2"})"));
        CHECK(r.ok && r.changes.size() == 1);
        CHECK(f.ed->Apply(Op(R"({"op":"add-sub","form":"L.esp:000802","sig":"FULL","value":"Five"})")).ok);
        SaveOptions so;
        std::string why;
        CHECK(f.ed->Save((d.out / L"Ix.esp").wstring(), so, &why));
        Bytes out = ReadBytes(d.out / L"Ix.esp");
        CHECK(SubId(out, 0x800, "FULL") == 4 && SubId(out, 0x801, "FULL") == 2 && SubId(out, 0x802, "FULL") == 5);
        CHECK(d.OutTable("Ix_english.STRINGS") == Table(0, {{1, "Ring"}, {2, "Book 2"}, {4, "Mine"}, {5, "Five"}}));
    }
    {
        // A shared ID: the edited field gets a new ID, the other keeps the old text.
        LocDir s(L"skqeedit_tests_loc_shared");
        WriteBytes(s.in / L"L.esp", LocPlugin(0x80, Id(2)));
        s.Tables("L", "english", strings, dl, il);
        FileFixture f(s.in / L"L.esp");
        OpResult r = f.ed->Apply(Op(R"({"op":"set","form":"L.esp:000800","field":"FULL","value":"Only Ring"})"));
        CHECK(r.ok && HasText(r.warnings, "shared"));
        // string_id keep: in place for every holder; new: a new ID though nobody shares it.
        r = f.ed->Apply(Op(R"({"op":"set","form":"L.esp:000801","field":"DESC","value":"D2","string_id":"new"})"));
        CHECK(r.ok);
        SaveOptions so;
        std::string why;
        CHECK(f.ed->Save((s.out / L"L.esp").wstring(), so, &why));
        Bytes out = ReadBytes(s.out / L"L.esp");
        CHECK(SubId(out, 0x800, "FULL") == 4);
        CHECK(SubId(out, 0x801, "FULL") == 2);
        CHECK(SubId(out, 0x801, "DESC") == 5);
        // The old DESC entry 3 stays (orphan entries are kept).
        CHECK(s.OutTable("L_english.STRINGS") == Table(0, {{1, "Ring"}, {2, "Book"}, {4, "Only Ring"}}));
        CHECK(s.OutTable("L_english.DLSTRINGS") == Table(1, {{3, "Desc"}, {5, "D2"}}));
    }
    {
        // Other languages are never written; the edit warns that they go stale.
        LocDir s(L"skqeedit_tests_loc_lang");
        WriteBytes(s.in / L"L.esp", LocPlugin());
        s.Tables("L", "english", strings, dl, il);
        Bytes fr = Table(0, {{1, "Anneau"}, {2, "Livre"}});
        WriteBytes(s.in / L"Strings" / L"L_french.STRINGS", fr);
        FileFixture f(s.in / L"L.esp");
        OpResult r = f.ed->Apply(Op(R"({"op":"set","form":"L.esp:000800","field":"FULL","value":"Ring 2"})"));
        CHECK(r.ok && HasText(r.warnings, "french"));
        // French by name: its own tables, read and written.
        r = f.ed->Apply(Op(R"({"op":"set","form":"L.esp:000801","field":"FULL","value":"Le Livre","language":"French"})"));
        CHECK(r.ok);
        SaveOptions so;
        std::string why;
        CHECK(f.ed->Save((s.out / L"L.esp").wstring(), so, &why));
        CHECK(s.OutTable("L_english.STRINGS") == Table(0, {{1, "Ring 2"}, {2, "Book"}}));
        CHECK(s.OutTable("L_french.STRINGS") == Table(0, {{1, "Anneau"}, {2, "Le Livre"}}));
        // French had no DLSTRINGS / ILSTRINGS: written empty beside it.
        CHECK(s.OutTable("L_french.DLSTRINGS") == Table(1, {}));
        CHECK(ReadBytes(s.in / L"Strings" / L"L_french.STRINGS") == fr);
    }
    {
        // A requested language with no tables, while the plugin has IDs: refused, naming what exists.
        FileFixture f(d.in / L"L.esp");
        OpResult r = f.ed->Apply(Op(R"({"op":"set","form":"L.esp:000800","field":"FULL","value":"x","language":"german"})"));
        CHECK(!r.ok && r.code == "strings_missing" && r.message.find("english") != std::string::npos);
    }
    {
        // No tables at all and IDs in the plugin: new tables would lose every other text.
        LocDir s(L"skqeedit_tests_loc_none");
        WriteBytes(s.in / L"L.esp", LocPlugin());
        FileFixture f(s.in / L"L.esp");
        OpResult r = f.ed->Apply(Op(R"({"op":"set","form":"L.esp:000800","field":"FULL","value":"x"})"));
        CHECK(!r.ok && r.code == "strings_missing");
        r = f.ed->Apply(Op(R"({"op":"set","form":"L.esp:000800","field":"FULL","value":2})"));
        CHECK(!r.ok && r.code == "string_dangling" && r.message.find("not checkable") != std::string::npos);
    }
    {
        // A plugin with no string ID and no tables: its first text makes the tables.
        LocDir s(L"skqeedit_tests_loc_fresh");
        Bytes c = Join({Sub("EDID", Str("C")), Sub("DATA", Bytes{1, 0, 0, 0, 0, 0, 0, 0x3F})});
        Bytes plugin = Join({Rec("TES4", 0x80, 0, Sub("HEDR", Hedr(1.71f, 2, 0x801))), Group(Label("MISC"), 0, Rec("MISC", 0, 0x00000800, c))});
        WriteBytes(s.in / L"N.esp", plugin);
        FileFixture f(s.in / L"N.esp");
        CHECK(f.ed->Apply(Op(R"({"op":"add-sub","form":"N.esp:000800","sig":"FULL","value":"First"})")).ok);
        CHECK(f.ed->Apply(Op(R"({"op":"set","form":"N.esp:000800","field":"FULL","value":"First!"})")).ok);
        SaveOptions so;
        std::string why;
        CHECK(f.ed->Save((s.out / L"N.esp").wstring(), so, &why));
        CHECK(s.OutTable("N_english.STRINGS") == Table(0, {{1, "First!"}}));
        CHECK(s.OutTable("N_english.DLSTRINGS") == Table(1, {}));
        CHECK(s.OutTable("N_english.ILSTRINGS") == Table(2, {}));
    }
    {
        // Numbering: 0xFFFFFFFF in a table doesn't count; past 0xFFFFFFFE there is no ID.
        LocDir s(L"skqeedit_tests_loc_wrap");
        WriteBytes(s.in / L"L.esp", LocPlugin());
        s.Tables("L", "english", Table(0, {{1, "Ring"}, {2, "Book"}, {0xFFFFFFFF, "z"}}), dl, il);
        FileFixture f(s.in / L"L.esp");
        CHECK(f.ed->Apply(Op(R"({"op":"add-sub","form":"L.esp:000802","sig":"FULL","value":"Bee"})")).ok);
        SaveOptions so;
        std::string why;
        CHECK(f.ed->Save((s.out / L"L.esp").wstring(), so, &why));
        CHECK(SubId(ReadBytes(s.out / L"L.esp"), 0x802, "FULL") == 4);
        CHECK(s.OutTable("L_english.STRINGS") == Table(0, {{1, "Ring"}, {2, "Book"}, {4, "Bee"}, {0xFFFFFFFF, "z"}}));
        LocDir t(L"skqeedit_tests_loc_full");
        WriteBytes(t.in / L"L.esp", LocPlugin());
        t.Tables("L", "english", Table(0, {{1, "Ring"}, {2, "Book"}, {0xFFFFFFFE, "y"}}), dl, il);
        FileFixture g(t.in / L"L.esp");
        OpResult r = g.ed->Apply(Op(R"({"op":"add-sub","form":"L.esp:000802","sig":"FULL","value":"Bee"})"));
        CHECK(!r.ok && r.code == "ids_exhausted");
    }
    {
        // A damaged table is never rewritten; a raw ID can still be checked against what reads.
        LocDir s(L"skqeedit_tests_loc_damaged");
        WriteBytes(s.in / L"L.esp", LocPlugin());
        Bytes past = Table(0, {{1, "Ring"}, {2, "Book"}});
        past[20] = 0x50;  // entry 2's offset past the data
        s.Tables("L", "english", past, dl, il);
        FileFixture f(s.in / L"L.esp");
        OpResult r = f.ed->Apply(Op(R"({"op":"set","form":"L.esp:000800","field":"FULL","value":"x"})"));
        CHECK(!r.ok && r.code == "strings_damaged" && r.message.find("L_english.STRINGS") != std::string::npos);
        CHECK(f.ed->Apply(Op(R"({"op":"set","form":"L.esp:000801","field":"FULL","value":1})")).ok);
    }
    {
        // Two entries of one ID with different text (S6): not read, not rewritten.
        LocDir s(L"skqeedit_tests_loc_dup");
        WriteBytes(s.in / L"L.esp", LocPlugin());
        s.Tables("L", "english", Table(0, {{1, "Dup first"}, {1, "Dup second"}, {2, "Book"}}), dl, il);
        FileFixture f(s.in / L"L.esp");
        OpResult r = f.ed->Apply(Op(R"({"op":"set","form":"L.esp:000801","field":"FULL","value":"x"})"));
        CHECK(!r.ok && r.code == "strings_damaged" && r.message.find("twice") != std::string::npos);
        r = f.ed->Apply(Op(R"({"op":"set","form":"L.esp:000801","field":"FULL","value":1})"));
        CHECK(!r.ok && r.code == "string_dangling" && r.message.find("twice") != std::string::npos);
        // Copying it into a plain plugin is refused too.
        Bytes t = Join({Sub("HEDR", Hedr(1.71f, 0, 0x800)), Sub("MAST", Str("L.esp")), Sub("DATA", Bytes(8, 0))});
        Fixture p(Rec("TES4", 0, 0, t), "P.esp");
        std::string op = R"({"op":"copy-as-override","from":")" + JsonPath(s.in / L"L.esp") + R"(","form":"L.esp:000800"})";
        r = p.ed->Apply(Op(op.c_str()));
        CHECK(!r.ok && r.code == "strings_damaged");
        // The selfcheck names it.
        SelfCheck sc = RunSelfCheck((s.in / L"L.esp").wstring(), g_catalog);
        CHECK(sc.localized && sc.tableProblem.find("twice") != std::string::npos);
        CHECK(sc.lstringDangling == 1);  // ID 1 reads nothing
    }
    {
        // Save refuses a folder where another plugin of the same base name would read the tables.
        FileFixture f(d.in / L"L.esp");
        CHECK(f.ed->Apply(Op(R"({"op":"set","form":"L.esp:000800","field":"FULL","value":"Sib"})")).ok);
        auto sib = d.root / L"sib";
        std::filesystem::create_directories(sib);
        WriteBytes(sib / L"L.esm", in);
        SaveOptions so;
        std::string why;
        CHECK(!f.ed->Save((sib / L"L.esp").wstring(), so, &why));
        CHECK(why.find("same name") != std::string::npos);
        CHECK(!std::filesystem::exists(sib / L"L.esp"));
    }
}

void TestLocalizedDamage() {
    // A Creation Kit save of a localized plugin: text inline under the flag (S4, S5).
    LocDir d(L"skqeedit_tests_loc_ck");
    d.Tables("L", "english", Table(0, {{1, "Ring"}, {2, "Book"}}), Table(1, {{3, "Desc"}}), Table(2, {}));
    Bytes inlineText = LocPlugin(0x80, Str("Ring"));      // 5 bytes
    Bytes six = LocPlugin(0x80, Bytes{1, 0, 0, 0, 0, 0});  // 6 bytes
    Bytes heel = LocPlugin(0x80, Bytes{'H', 'e', 'e', 'l'});  // 4 bytes of text
    struct Case {
        const wchar_t* name;
        const Bytes* bytes;
    } cases[] = {{L"Inline.esp", &inlineText}, {L"Six.esp", &six}, {L"Heel.esp", &heel}};
    for (const auto& c : cases) {
        std::wstring base(c.name);
        base = base.substr(0, base.find(L'.'));
        WriteBytes(d.in / c.name, *c.bytes);
        for (const wchar_t* ext : {L".STRINGS", L".DLSTRINGS", L".ILSTRINGS"}) {
            std::filesystem::copy_file(d.in / L"Strings" / (std::wstring(L"L_english") + ext), d.in / L"Strings" / (base + L"_english" + ext),
                                       std::filesystem::copy_options::overwrite_existing);
        }
        SelfCheck sc = RunSelfCheck((d.in / c.name).wstring(), g_catalog);
        CHECK(sc.localized);
        CHECK(sc.lstringWrongSize + sc.lstringLooksText == 1);
        CHECK(!sc.firstLstring.empty());
        FileFixture f(d.in / c.name);
        std::string form;
        for (wchar_t ch : base) form.push_back(static_cast<char>(ch));
        form += ".esp:000800";
        OpResult r = f.ed->Apply(Op((R"({"op":"set","form":")" + form + R"(","field":"FULL","value":1})").c_str()));
        CHECK(!r.ok && r.code == "localized_damage");
        r = f.ed->Apply(Op((R"({"op":"set","form":")" + form + R"(","field":"DATA.value","value":5})").c_str()));
        CHECK(!r.ok && r.code == "localized_damage");
        // force lets an edit that touches no text through; text never.
        r = f.ed->Apply(Op((R"({"op":"set","form":")" + form + R"(","field":"DATA.value","value":5,"force":true})").c_str()));
        CHECK(r.ok && !r.warnings.empty());
        r = f.ed->Apply(Op((R"({"op":"set","form":")" + form + R"(","field":"FULL","value":"x","force":true})").c_str()));
        CHECK(!r.ok && r.code == "localized_damage");
        r = f.ed->Apply(Op(R"({"op":"delocalize"})"));
        CHECK(!r.ok && r.code == "localized_damage");
    }
    // The sound plugin: nothing reported.
    WriteBytes(d.in / L"L.esp", LocPlugin());
    SelfCheck sc = RunSelfCheck((d.in / L"L.esp").wstring(), g_catalog);
    CHECK(sc.localized && sc.lstrings == 3 && sc.lstringWrongSize == 0 && sc.lstringDangling == 0 && sc.tableProblem.empty());
}

void TestCopyIntoLocalized() {
    LocDir d(L"skqeedit_tests_loc_copy");
    // Source S.esp (localized): MISC 800 FULL 1 "Ring", BOOK 801 FULL 2 "Book", DESC 0.
    Bytes book = Join({Sub("EDID", Str("SB")), Sub("FULL", Id(2)), Sub("DESC", Id(0))});
    Bytes ring = Join({Sub("EDID", Str("SR")), Sub("FULL", Id(1))});
    Bytes src = Join({Rec("TES4", 0x80, 0, Sub("HEDR", Hedr(1.71f, 4, 0x802))), Group(Label("BOOK"), 0, Rec("BOOK", 0, 0x00000801, book)),
                      Group(Label("MISC"), 0, Rec("MISC", 0, 0x00000800, ring))});
    WriteBytes(d.in / L"S.esp", src);
    d.Tables("S", "english", Table(0, {{1, "Ring"}, {2, "Book"}}), Table(1, {}), Table(2, {}));
    // Target T.esp (localized, master S.esp) with its own table: 1 "Other".
    Bytes own = Join({Sub("EDID", Str("TO")), Sub("FULL", Id(1))});
    Bytes tes4 = Join({Sub("HEDR", Hedr(1.71f, 2, 0x801)), Sub("MAST", Str("S.esp")), Sub("DATA", Bytes(8, 0))});
    Bytes target = Join({Rec("TES4", 0x80, 0, tes4), Group(Label("MISC"), 0, Rec("MISC", 0, 0x01000800, own))});
    WriteBytes(d.in / L"T.esp", target);
    d.Tables("T", "english", Table(0, {{1, "Other"}}), Table(1, {}), Table(2, {}));
    std::string from = JsonPath(d.in / L"S.esp");
    {
        FileFixture f(d.in / L"T.esp");
        OpResult r = f.ed->Apply(Op((R"({"op":"copy-as-override","from":")" + from + R"(","form":"S.esp:000800"})").c_str()));
        CHECK(r.ok);
        r = f.ed->Apply(Op((R"({"op":"copy-as-override","from":")" + from + R"(","form":"S.esp:000801"})").c_str()));
        CHECK(r.ok);
        SaveOptions so;
        std::string why;
        CHECK(f.ed->Save((d.out / L"T.esp").wstring(), so, &why));
        Bytes out = ReadBytes(d.out / L"T.esp");
        // New IDs in the target's tables carry the source's text (S1); ID 0 stays 0.
        CHECK(SubId(out, 0x00000800, "FULL") == 2);
        CHECK(SubId(out, 0x00000801, "FULL") == 3);
        CHECK(SubId(out, 0x00000801, "DESC") == 0);
        CHECK(SubId(out, 0x01000800, "FULL") == 1);
        CHECK(d.OutTable("T_english.STRINGS") == Table(0, {{1, "Other"}, {2, "Ring"}, {3, "Book"}}));
        CHECK(d.OutTable("T_english.DLSTRINGS") == Table(1, {}));
    }
    {
        // A plain source: its inline text, cp1252 read as such, into the table as UTF-8.
        Bytes pring = Join({Sub("EDID", Str("PR")), Sub("FULL", Str("Caf\xE9"))});
        Bytes p = Join({Rec("TES4", 0, 0, Sub("HEDR", Hedr(1.71f, 2, 0x801))), Group(Label("MISC"), 0, Rec("MISC", 0, 0x00000800, pring))});
        WriteBytes(d.in / L"P.esp", p);
        Bytes t2 = Join({Rec("TES4", 0x80, 0, Join({Sub("HEDR", Hedr(1.71f, 1, 0x800)), Sub("MAST", Str("P.esp")), Sub("DATA", Bytes(8, 0))}))});
        WriteBytes(d.in / L"T2.esp", t2);
        FileFixture f(d.in / L"T2.esp");
        OpResult r = f.ed->Apply(Op((R"({"op":"copy-as-override","from":")" + JsonPath(d.in / L"P.esp") + R"(","form":"P.esp:000800"})").c_str()));
        CHECK(r.ok);
        SaveOptions so;
        std::string why;
        CHECK(f.ed->Save((d.out / L"T2.esp").wstring(), so, &why));
        CHECK(SubId(ReadBytes(d.out / L"T2.esp"), 0x00000800, "FULL") == 1);
        CHECK(d.OutTable("T2_english.STRINGS") == Table(0, {{1, "Caf\xC3\xA9"}}));
    }
    {
        // A source ID with no text in its own table: refused; force writes ID 0 with a warning.
        Bytes bad = Join({Sub("EDID", Str("SX")), Sub("FULL", Id(9))});
        Bytes s2 = Join({Rec("TES4", 0x80, 0, Sub("HEDR", Hedr(1.71f, 2, 0x801))), Group(Label("MISC"), 0, Rec("MISC", 0, 0x00000800, bad))});
        WriteBytes(d.in / L"S2.esp", s2);
        d.Tables("S2", "english", Table(0, {{1, "Ring"}}), Table(1, {{9, "Only in DL"}}), Table(2, {}));
        Bytes t3 = Join({Rec("TES4", 0x80, 0, Join({Sub("HEDR", Hedr(1.71f, 1, 0x800)), Sub("MAST", Str("S2.esp")), Sub("DATA", Bytes(8, 0))}))});
        WriteBytes(d.in / L"T3.esp", t3);
        std::string op = R"({"op":"copy-as-override","from":")" + JsonPath(d.in / L"S2.esp") + R"(","form":"S2.esp:000800"})";
        FileFixture f(d.in / L"T3.esp");
        OpResult r = f.ed->Apply(Op(op.c_str()));
        CHECK(!r.ok && r.code == "string_missing" && r.message.find("DLSTRINGS table, which this field does not read") != std::string::npos);
        // S2 in the L -> P path too: the text only in the DLSTRINGS is not the FULL's.
        Bytes pt = Join({Sub("HEDR", Hedr(1.71f, 0, 0x800)), Sub("MAST", Str("S2.esp")), Sub("DATA", Bytes(8, 0))});
        Fixture pf(Rec("TES4", 0, 0, pt), "P2.esp");
        r = pf.ed->Apply(Op(op.c_str()));
        CHECK(!r.ok && r.code == "string_missing");
        std::string forced = op.substr(0, op.size() - 1) + R"(,"force":true})";
        r = f.ed->Apply(Op(forced.c_str()));
        CHECK(r.ok && !r.warnings.empty());
    }
}

// localize "ids": each text takes the number a dump-strings strings.json gives it; fields with the same text share it.
void TestLocalizeIds() {
    LocDir d(L"skqeedit_tests_localize_ids");
    Bytes book = Join({Sub("EDID", Str("B")), Sub("FULL", Str("Same")), Sub("CNAM", Str("Read me"))});
    Bytes ring = Join({Sub("EDID", Str("Ring")), Sub("FULL", Str("Same")), Sub("DATA", Bytes{1, 0, 0, 0, 0, 0, 0, 0x3F})});
    Bytes tes4 = Join({Sub("HEDR", Hedr(1.71f, 2, 0x802)), Sub("CNAM", Str("me"))});
    Bytes plain = Join({Rec("TES4", 0, 0, tes4), Group(Label("BOOK"), 0, Rec("BOOK", 0, 0x00000801, book)),
                        Group(Label("MISC"), 0, Rec("MISC", 0, 0x00000800, ring))});
    WriteBytes(d.in / L"P.esp", plain);
    auto idsFile = [&](const char* name, const std::string& json) {
        std::filesystem::path p = d.root / name;
        std::ofstream(p, std::ios::binary) << json;
        return p.generic_string();
    };
    const std::string good = idsFile("good.json", R"({"5":{"text":"Same","forms":[]},"9":{"text":"Read me","forms":[]}})");
    {
        FileFixture f(d.in / L"P.esp");
        OpResult r = f.ed->Apply(Op((R"({"op":"localize","ids":")" + good + R"("})").c_str()));
        CHECK(r.ok);
        SaveOptions so;
        std::string why;
        CHECK(f.ed->Save((d.out / L"P.esp").wstring(), so, &why));
        Bytes out = ReadBytes(d.out / L"P.esp");
        CHECK(SubId(out, 0x801, "FULL") == 5 && SubId(out, 0x800, "FULL") == 5 && SubId(out, 0x801, "CNAM") == 9);
        CHECK(d.OutTable("P_english.STRINGS") == Table(0, {{5, "Same"}}));
        CHECK(d.OutTable("P_english.DLSTRINGS") == Table(1, {{9, "Read me"}}));
    }
    {
        // a text the file does not have
        FileFixture f(d.in / L"P.esp");
        const std::string missing = idsFile("missing.json", R"({"5":{"text":"Same"}})");
        OpResult r = f.ed->Apply(Op((R"({"op":"localize","ids":")" + missing + R"("})").c_str()));
        CHECK(!r.ok && r.code == "not_in_ids" && r.message.find("Read me") != std::string::npos);
        CHECK(!f.ed->localized());
        // not a strings.json; a text under two numbers; a number that is not one
        for (const char* bad : {R"([1,2])", R"({"1":{"text":"Same"},"2":{"text":"Same"}})", R"({"x":{"text":"Same"}})", R"({"0":{"text":"Same"}})"}) {
            const std::string pth = idsFile("bad.json", bad);
            r = f.ed->Apply(Op((R"({"op":"localize","ids":")" + pth + R"("})").c_str()));
            CHECK(!r.ok && r.code == "bad_op");
        }
        r = f.ed->Apply(Op(R"({"op":"localize","ids":"C:/no/such/file.json"})"));
        CHECK(!r.ok && r.code == "not_found");
    }
}

void TestLocalizeDelocalize() {
    LocDir d(L"skqeedit_tests_localize");
    // A plain plugin: BOOK (FULL, empty DESC as one 00 byte), MISC with cp1252 text, GMST s and i, a MISC with no FULL.
    Bytes book = Join({Sub("EDID", Str("B")), Sub("FULL", Str("Book")), Sub("DESC", Str("")), Sub("CNAM", Str("Read me"))});
    Bytes ring = Join({Sub("EDID", Str("Ring")), Sub("FULL", Str("Ring")), Sub("DATA", Bytes{1, 0, 0, 0, 0, 0, 0, 0x3F})});
    Bytes sName = Join({Sub("EDID", Str("sName")), Sub("DATA", Str("Hi"))});
    Bytes iVal = Join({Sub("EDID", Str("iVal")), Sub("DATA", Bytes{7, 0, 0, 0})});
    Bytes tes4 = Join({Sub("HEDR", Hedr(1.71f, 6, 0x805)), Sub("CNAM", Str("me")), Sub("SNAM", Str("about")), Sub("INTV", Bytes{1, 0, 0, 0})});
    Bytes plain = Join({Rec("TES4", 0x200, 0, tes4),
                        Group(Label("GMST"), 0, Join({Rec("GMST", 0, 0x00000803, sName), Rec("GMST", 0, 0x00000804, iVal)})),
                        Group(Label("BOOK"), 0, Rec("BOOK", 0, 0x00000801, book)),
                        Group(Label("MISC"), 0, Rec("MISC", 0, 0x00000800, ring))});
    WriteBytes(d.in / L"P.esp", plain);
    Bytes localized;
    {
        FileFixture f(d.in / L"P.esp");
        OpResult r = f.ed->Apply(Op(R"({"op":"localize"})"));
        CHECK(r.ok);
        CHECK(f.ed->localized());
        r = f.ed->Apply(Op(R"({"op":"localize"})"));
        CHECK(!r.ok && r.code == "already_localized");
        SaveOptions so;
        std::string why;
        CHECK(f.ed->Save((d.out / L"P.esp").wstring(), so, &why));
        localized = ReadBytes(d.out / L"P.esp");
        // File order, one ID per field, each in its catalog table; empty text is ID 0.
        CHECK(SubId(localized, 0x803, "DATA") == 1);  // GMST sName -> STRINGS
        CHECK(SubBytes(localized, 0x804, "DATA") == (Bytes{7, 0, 0, 0}));  // iVal: no text
        CHECK(SubId(localized, 0x801, "FULL") == 2);
        CHECK(SubId(localized, 0x801, "DESC") == 0);
        CHECK(SubId(localized, 0x801, "CNAM") == 3);
        CHECK(SubId(localized, 0x800, "FULL") == 4);
        CHECK(SubBytes(localized, 0x800, "EDID") == Str("Ring"));
        CHECK(d.OutTable("P_english.STRINGS") == Table(0, {{1, "Hi"}, {2, "Book"}, {4, "Ring"}}));
        CHECK(d.OutTable("P_english.DLSTRINGS") == Table(1, {{3, "Read me"}}));
        CHECK(d.OutTable("P_english.ILSTRINGS") == Table(2, {}));
        // Only the flag changed in the header: 0x200 kept, INTV kept, author and description kept.
        Bytes want = plain;
        std::string err;
        auto a = Document::FromMemory(localized.data(), localized.size(), "P.esp", &err);
        auto b = Document::FromMemory(plain.data(), plain.size(), "P.esp", &err);
        CHECK(a && b && a->tes4()->flags() == 0x280);
        Bytes ah, bh;
        if (a && b) {
            const Node& ta = *a->tes4();
            const Node& tb = *b->tes4();
            Bytes sa, sb;
            const uint8_t *pa, *pb;
            size_t na, nb;
            CHECK(Document::PlainBody(ta, &sa, &pa, &na) && Document::PlainBody(tb, &sb, &pb, &nb) && na == nb && std::memcmp(pa, pb, na) == 0);
        }
    }
    {
        // Delocalize the result: every byte as it was, the flag cleared (empty DESC was one 00 byte and is again).
        LocDir r2(L"skqeedit_tests_delocalize");
        WriteBytes(r2.in / L"P.esp", localized);
        for (const char* ext : {"STRINGS", "DLSTRINGS", "ILSTRINGS"}) {
            std::string n = std::string("P_english.") + ext;
            WriteBytes(r2.in / L"Strings" / std::filesystem::u8path(n), d.OutTable(n.c_str()));
        }
        FileFixture f(r2.in / L"P.esp");
        OpResult r = f.ed->Apply(Op(R"({"op":"delocalize"})"));
        CHECK(r.ok);
        CHECK(!f.ed->localized());
        CHECK(f.ed->TableOutputs((r2.out / L"P.esp").wstring()).empty());
        SaveOptions so;
        std::string why;
        CHECK(f.ed->Save((r2.out / L"P.esp").wstring(), so, &why));
        CHECK(ReadBytes(r2.out / L"P.esp") == plain);
        CHECK(!r2.OutHas("P_english.STRINGS"));
    }
    {
        // All or nothing: one ID with no text refuses and changes nothing; force writes it empty.
        LocDir r3(L"skqeedit_tests_delocalize_missing");
        WriteBytes(r3.in / L"L.esp", LocPlugin());
        r3.Tables("L", "english", Table(0, {{1, "Ring"}}), Table(1, {{3, "Desc"}}), Table(2, {}));
        FileFixture f(r3.in / L"L.esp");
        OpResult r = f.ed->Apply(Op(R"({"op":"delocalize"})"));
        CHECK(!r.ok && r.code == "string_missing" && r.message.find("BOOK.FULL ID 2") != std::string::npos);
        CHECK(f.ed->localized() && !f.ed->Dirty());
        r = f.ed->Apply(Op(R"({"op":"delocalize","force":true})"));
        CHECK(r.ok && !r.warnings.empty());
        SaveOptions so;
        std::string why;
        CHECK(f.ed->Save((r3.out / L"L.esp").wstring(), so, &why));
        Bytes out = ReadBytes(r3.out / L"L.esp");
        CHECK(SubBytes(out, 0x800, "FULL") == Str("Ring"));
        CHECK(SubBytes(out, 0x801, "FULL") == Str(""));
        CHECK(SubBytes(out, 0x801, "DESC") == Str("Desc"));
        // No tables at all: refused.
        LocDir r4(L"skqeedit_tests_delocalize_none");
        WriteBytes(r4.in / L"L.esp", LocPlugin());
        FileFixture g(r4.in / L"L.esp");
        r = g.ed->Apply(Op(R"({"op":"delocalize"})"));
        CHECK(!r.ok && r.code == "strings_missing");
        r = g.ed->Apply(Op(R"({"op":"localize"})"));
        CHECK(!r.ok && r.code == "already_localized");
    }
    {
        // Localize refuses: loose tables already there, a CK <ID=> tag, a byte no code page has.
        LocDir r5(L"skqeedit_tests_localize_refuse");
        WriteBytes(r5.in / L"P.esp", plain);
        WriteBytes(r5.in / L"Strings" / L"P_english.STRINGS", Table(0, {{1, "old"}}));
        FileFixture f(r5.in / L"P.esp");
        OpResult r = f.ed->Apply(Op(R"({"op":"localize"})"));
        CHECK(!r.ok && r.code == "strings_exist");
        Bytes tag = Join({Rec("TES4", 0, 0, Sub("HEDR", Hedr(1.71f, 2, 0x801))),
                          Group(Label("MISC"), 0, Rec("MISC", 0, 0x00000800, Join({Sub("EDID", Str("T")), Sub("FULL", Str("<ID=00000018>Heels"))})))});
        WriteBytes(r5.in / L"Tag.esp", tag);
        FileFixture g(r5.in / L"Tag.esp");
        r = g.ed->Apply(Op(R"({"op":"localize"})"));
        CHECK(!r.ok && r.code == "bad_text");
        Bytes undefinedByte = Join({Rec("TES4", 0, 0, Sub("HEDR", Hedr(1.71f, 2, 0x801))),
                                    Group(Label("MISC"), 0, Rec("MISC", 0, 0x00000800, Join({Sub("EDID", Str("U")), Sub("FULL", Str("a\x81z"))})))});
        WriteBytes(r5.in / L"Und.esp", undefinedByte);
        FileFixture h(r5.in / L"Und.esp");
        r = h.ed->Apply(Op(R"({"op":"localize"})"));
        CHECK(!r.ok && r.code == "bad_text");
        CHECK(!h.ed->Dirty());
    }
}


// ---- copies into a localized plugin: one way for copy-as-override, copy-as-new and duplicate ----------------

void TestCopiesIntoLocalizedOneWay() {
    LocDir d(L"skqeedit_tests_loc_copies");
    // P.esp (plain): MISC 800 "PlainRing", BOOK 801 "PlainBook" / "PlainDesc".
    Bytes pring = Join({Sub("EDID", Str("PR")), Sub("FULL", Str("PlainRing"))});
    Bytes pbook = Join({Sub("EDID", Str("PB")), Sub("FULL", Str("PlainBook")), Sub("DESC", Str("PlainDesc"))});
    WriteBytes(d.in / L"P.esp", Join({Rec("TES4", 0, 0, Sub("HEDR", Hedr(1.71f, 2, 0x802))), Group(Label("BOOK"), 0, Rec("BOOK", 0, 0x00000801, pbook)),
                                      Group(Label("MISC"), 0, Rec("MISC", 0, 0x00000800, pring))}));
    // SL.esp (localized): MISC 800 FULL 1 "SLRing".
    WriteBytes(d.in / L"SL.esp", Join({Rec("TES4", 0x80, 0, Sub("HEDR", Hedr(1.71f, 1, 0x801))),
                                       Group(Label("MISC"), 0, Rec("MISC", 0, 0x00000800, Join({Sub("EDID", Str("SLR")), Sub("FULL", Id(1))})))}));
    d.Tables("SL", "english", Table(0, {{1, "SLRing"}}), Table(1, {}), Table(2, {}));
    // T.esp (localized, master P.esp): MISC 800 FULL 1 "Other", BOOK 801 FULL 6 "OwnBook" DESC 5 "Long".
    Bytes tes4 = Join({Sub("HEDR", Hedr(1.71f, 2, 0x802)), Sub("MAST", Str("P.esp")), Sub("DATA", Bytes(8, 0))});
    Bytes tring = Join({Sub("EDID", Str("TR")), Sub("FULL", Id(1))});
    Bytes tbook = Join({Sub("EDID", Str("TB")), Sub("FULL", Id(6)), Sub("DESC", Id(5))});
    WriteBytes(d.in / L"T.esp", Join({Rec("TES4", 0x80, 0, tes4), Group(Label("BOOK"), 0, Rec("BOOK", 0, 0x01000801, tbook)),
                                      Group(Label("MISC"), 0, Rec("MISC", 0, 0x01000800, tring))}));
    d.Tables("T", "english", Table(0, {{1, "Other"}, {6, "OwnBook"}}), Table(1, {{5, "Long"}}), Table(2, {}));
    std::string fromP = JsonPath(d.in / L"P.esp"), fromSL = JsonPath(d.in / L"SL.esp");
    auto stringIdChange = [](const OpResult& r, const std::string& form) {
        size_t n = 0;
        for (const Change& c : r.changes) n += c.what == "string-id" && c.form == form;
        return n;
    };
    {
        FileFixture f(d.in / L"T.esp");
        // Each copy: every text field a new ID (highest in the three tables and the records + 1) holding the text.
        OpResult r = f.ed->Apply(Op((R"({"op":"copy-as-override","from":")" + fromP + R"(","form":"P.esp:000800"})").c_str()));
        CHECK(r.ok);
        r = f.ed->Apply(Op((R"({"op":"copy-as-new","from":")" + fromP + R"(","form":"P.esp:000801","edid":"NewBook"})").c_str()));
        CHECK(r.ok && r.newForm == "T.esp:000802");
        CHECK(stringIdChange(r, "T.esp:000802") == 2);  // listed under the new form, not the source's
        r = f.ed->Apply(Op(R"({"op":"duplicate","form":"T.esp:000801","edid":"DupBook"})"));
        CHECK(r.ok && r.newForm == "T.esp:000803");
        CHECK(stringIdChange(r, "T.esp:000803") == 2);
        for (const std::string& w : r.warnings) CHECK(w.find("same string IDs") == std::string::npos);
        r = f.ed->Apply(Op((R"({"op":"copy-as-new","from":")" + fromSL + R"(","form":"SL.esp:000800","edid":"NewSL"})").c_str()));
        CHECK(r.ok && r.newForm == "T.esp:000804");
        // The duplicate's own entry: editing it leaves the original's text alone.
        r = f.ed->Apply(Op(R"({"op":"set","form":"T.esp:000803","field":"FULL","value":"Changed"})"));
        CHECK(r.ok);
        SaveOptions so;
        std::string why;
        CHECK(f.ed->Save((d.out / L"T.esp").wstring(), so, &why));
        Bytes out = ReadBytes(d.out / L"T.esp");
        CHECK(SubId(out, 0x00000800, "FULL") == 7);
        CHECK(SubId(out, 0x01000802, "FULL") == 8);
        CHECK(SubId(out, 0x01000802, "DESC") == 9);
        CHECK(SubId(out, 0x01000803, "FULL") == 10);
        CHECK(SubId(out, 0x01000803, "DESC") == 11);
        CHECK(SubId(out, 0x01000804, "FULL") == 12);
        CHECK(SubId(out, 0x01000801, "FULL") == 6 && SubId(out, 0x01000801, "DESC") == 5);
        CHECK(d.OutTable("T_english.STRINGS") ==
              Table(0, {{1, "Other"}, {6, "OwnBook"}, {7, "PlainRing"}, {8, "PlainBook"}, {10, "Changed"}, {12, "SLRing"}}));
        CHECK(d.OutTable("T_english.DLSTRINGS") == Table(1, {{5, "Long"}, {9, "PlainDesc"}, {11, "Long"}}));
        CHECK(d.OutTable("T_english.ILSTRINGS") == Table(2, {}));
    }
    {
        // Undo of a duplicate takes its entries back with it.
        FileFixture f(d.in / L"T.esp");
        OpResult r = f.ed->Apply(Op(R"({"op":"duplicate","form":"T.esp:000800","edid":"Dup2"})"));
        CHECK(r.ok);
        CHECK(f.ed->Undo());
        r = f.ed->Apply(Op(R"({"op":"duplicate","form":"T.esp:000801","edid":"Dup3"})"));
        CHECK(r.ok && r.newForm == "T.esp:000802");
        SaveOptions so;
        so.overwrite = true;
        std::string why;
        const bool saved741 = f.ed->Save((d.out / L"T.esp").wstring(), so, &why);
        if (!saved741) printf("  save failed: %s\n", why.c_str());
        CHECK(saved741);
        Bytes out = ReadBytes(d.out / L"T.esp");
        CHECK(SubId(out, 0x01000802, "FULL") == 7 && SubId(out, 0x01000802, "DESC") == 8);
        CHECK(d.OutTable("T_english.STRINGS") == Table(0, {{1, "Other"}, {6, "OwnBook"}, {7, "OwnBook"}}));
    }
    {
        // A localized plugin with no tables (read from memory): a copy with no text needs none, one with text is
        // refused as the other copies are (strings_missing).
        Bytes stat = Join({Sub("EDID", Str("S")), Sub("OBND", Bytes(12, 0))});
        Bytes weap = Join({Sub("EDID", Str("W")), Sub("FULL", Id(5))});
        Bytes mem = Join({Rec("TES4", 0x80, 0, Sub("HEDR", Hedr(1.71f, 2, 0x802))), Group(Label("STAT"), 0, Rec("STAT", 0, 0x00000800, stat)),
                          Group(Label("WEAP"), 0, Rec("WEAP", 0, 0x00000801, weap))});
        Fixture f(mem, "M.esp");
        OpResult r = f.ed->Apply(Op(R"({"op":"duplicate","form":"M.esp:000800","edid":"S2"})"));
        CHECK(r.ok);
        r = f.ed->Apply(Op(R"({"op":"duplicate","form":"M.esp:000801","edid":"W2"})"));
        CHECK(!r.ok && r.code == "strings_missing");
        r = f.ed->Apply(Op((R"({"op":"copy-as-new","from":")" + fromP + R"(","form":"P.esp:000801","edid":"B2"})").c_str()));
        CHECK(!r.ok && r.code == "strings_missing");
        r = f.ed->Apply(Op((R"({"op":"copy-as-override","from":")" + fromP + R"(","form":"P.esp:000800"})").c_str()));
        CHECK(!r.ok && r.code == "strings_missing");
    }
    {
        // A damaged localized plugin (text inline under the flag): no copy into it, force or not.
        WriteBytes(d.in / L"L.esp", LocPlugin(0x80, Str("Ring")));
        d.Tables("L", "english", Table(0, {{1, "Ring"}, {2, "Book"}}), Table(1, {{3, "Desc"}}), Table(2, {}));
        FileFixture f(d.in / L"L.esp");
        OpResult r = f.ed->Apply(Op(R"({"op":"duplicate","form":"L.esp:000802","edid":"C2","force":true})"));
        CHECK(!r.ok && r.code == "localized_damage");
        r = f.ed->Apply(Op((R"({"op":"copy-as-new","from":")" + fromP + R"(","form":"P.esp:000800","edid":"X","force":true})").c_str()));
        CHECK(!r.ok && r.code == "localized_damage");
    }
}

// A save that writes a FormID map and string tables: the map first, then the tables, then the plugin; a failed map
// leaves neither tables nor plugin behind.
void TestMapAndTablesStaged() {
    LocDir d(L"skqeedit_tests_loc_staged");
    WriteBytes(d.in / L"L.esp", LocPlugin());
    d.Tables("L", "english", Table(0, {{1, "Ring"}, {2, "Book"}}), Table(1, {{3, "Desc"}}), Table(2, {}));
    {
        std::ofstream ops(d.in / L"ops.json", std::ios::binary);
        ops << R"([{"op":"change-formid","form":"L.esp:000802","objectId":"000900"},)"
            << R"({"op":"set","form":"L.esp:000800","field":"FULL","value":"New ring"}])";
        std::ofstream blocker(d.root / L"blocker", std::ios::binary);
        blocker << "a file, so no folder can be made under it";
    }
    auto q = [](const std::filesystem::path& p) { return L"\"" + p.wstring() + L"\""; };
    std::wstring base = L"apply " + q(d.in / L"L.esp") + L" --ops " + q(d.in / L"ops.json") + L" --out " + q(d.out / L"L.esp");
    int code = RunTool(base + L" --map-doc " + q(d.root / L"blocker" / L"map"));
    CHECK(code == 1);
    CHECK(!std::filesystem::exists(d.out / L"L.esp"));
    CHECK(!d.OutHas("L_english.STRINGS") && !d.OutHas("L_english.DLSTRINGS") && !d.OutHas("L_english.ILSTRINGS"));
    size_t leftovers = 0;
    std::error_code ec;
    for (const auto& e : std::filesystem::recursive_directory_iterator(d.out, ec))
        if (e.path().filename().wstring().find(L".skqe-w.tmp") != std::wstring::npos) ++leftovers;
    CHECK(leftovers == 0);
    // ... nor a Strings folder the save made for the tables (one that was there before stays).
    CHECK(!std::filesystem::exists(d.out / L"Strings"));
    std::filesystem::create_directories(d.root / L"out2" / L"Strings");
    code = RunTool(L"apply " + q(d.in / L"L.esp") + L" --ops " + q(d.in / L"ops.json") + L" --out " + q(d.root / L"out2" / L"L.esp") +
                   L" --map-doc " + q(d.root / L"blocker" / L"map2"));
    CHECK(code == 1);
    CHECK(std::filesystem::is_directory(d.root / L"out2" / L"Strings") && std::filesystem::is_empty(d.root / L"out2" / L"Strings"));
    code = RunTool(base + L" --map-doc " + q(d.root / L"map"));
    CHECK(code == 0);
    CHECK(std::filesystem::exists(d.out / L"L.esp") && std::filesystem::exists(d.root / L"map.json"));
    CHECK(d.OutTable("L_english.STRINGS") == Table(0, {{1, "New ring"}, {2, "Book"}}));
    CHECK(d.OutTable("L_english.DLSTRINGS") == Table(1, {{3, "Desc"}}));
    CHECK(d.OutTable("L_english.ILSTRINGS") == Table(2, {}));
}

// --- integration-4 fixes ----------------------------------------------------

// clean-masters and Skyrim.esm's object IDs below 0x800: Skyrim.esm:000007 (the Player NPC_, a record of the file)
// and 000014 (the player's reference, which the engine makes) stored at Skyrim.esm's index are uses of it. With HEDR
// below 1.71 every object ID below 0x800 reads as Skyrim.esm's, whatever index it is stored under: a use of
// Skyrim.esm too (the master of the stored index stays as well).
void TestCleanMastersLowIds() {
    auto plugin = [](float version, std::initializer_list<const char*> masters, uint32_t stored) {
        Bytes tes4 = Sub("HEDR", Hedr(version, 1, 0x801));
        for (const char* m : masters) tes4 = Join({tes4, Sub("MAST", Str(m)), Sub("DATA", Bytes(8, 0))});
        tes4 = Join({tes4, Sub("INTV", Bytes{1, 0, 0, 0})});
        Bytes flst = Join({Sub("EDID", Str("L")), Sub("LNAM", U32Bytes(stored))});
        uint32_t self = static_cast<uint32_t>(masters.size()) << 24;
        return Join({Rec("TES4", 0, 0, tes4), Group(Label("FLST"), 0, Rec("FLST", 0, self | 0x800, flst))});
    };
    using V = std::vector<std::string>;
    for (uint32_t low : {0x14u, 0x07u}) {
        Fixture f(plugin(1.71f, {"Skyrim.esm", "Update.esm", "HNT.esm"}, low));
        OpResult r = f.ed->Apply(Op(R"({"op":"clean-masters"})"));
        CHECK(r.ok && f.ed->masters() == V{"Skyrim.esm"});
        CHECK(NumOf(f.Out(), 0x01000800, "LNAM") == low);
    }
    // HEDR 1.70: 01000014 (HNT.esm's index) reads as Skyrim.esm:000014. Both stay.
    {
        Fixture f(plugin(1.70f, {"Skyrim.esm", "HNT.esm"}, 0x01000014));
        OpResult r = f.ed->Apply(Op(R"({"op":"clean-masters"})"));
        CHECK(r.ok && f.ed->masters() == (V{"Skyrim.esm", "HNT.esm"}));
    }
    // HEDR 1.70, an own low ID (02000007): reads as Skyrim.esm:000007; HNT.esm, unused, goes.
    {
        Fixture f(plugin(1.70f, {"Skyrim.esm", "HNT.esm"}, 0x02000007));
        OpResult r = f.ed->Apply(Op(R"({"op":"clean-masters"})"));
        CHECK(r.ok && f.ed->masters() == V{"Skyrim.esm"});
        CHECK(NumOf(f.Out(), 0x01000800, "LNAM") == 0x01000007);
    }
    // HEDR 1.71: the same own low ID is the plugin's own form. HNT.esm goes; Skyrim.esm, the last master, stays:
    // with no masters 00000007 would read as the engine's form 000007 (integration-7: this test used to expect no
    // masters left).
    {
        Fixture f(plugin(1.71f, {"Skyrim.esm", "HNT.esm"}, 0x02000007));
        OpResult r = f.ed->Apply(Op(R"({"op":"clean-masters"})"));
        CHECK(r.ok && f.ed->masters() == V{"Skyrim.esm"} && HasWarning(r, "below 0x800"));
        CHECK(NumOf(f.Out(), 0x01000800, "LNAM") == 0x01000007);
    }
    // An index past the master list (stored 14000000) is the plugin's own (the game's reading), no use of a master.
    {
        Fixture f(plugin(1.71f, {"Skyrim.esm", "HNT.esm"}, 0x14000000));
        OpResult r = f.ed->Apply(Op(R"({"op":"clean-masters"})"));
        CHECK(r.ok && f.ed->masters().empty());
    }
}

// A damaged TES4 header refuses every op (bad_header) before anything is done: one HEDR of 12 bytes and first; each
// MAST a non-empty NUL-terminated name, followed by an 8-byte DATA, no name twice and not the plugin's own; DATA only
// after a MAST; at most one CNAM and one SNAM, each NUL-terminated. A sound header with OFST / DELE after HEDR and
// non-zero MAST DATA (as Bethesda's and old plugins have) is not damage.
void TestBadHeader() {
    const Bytes hedr = Sub("HEDR", Hedr(1.71f, 2, 0x801));
    const Bytes skyrim = Join({Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0))});
    const Bytes update = Join({Sub("MAST", Str("Update.esm")), Sub("DATA", Bytes(8, 0))});
    const Bytes intv = Sub("INTV", Bytes{1, 0, 0, 0});
    auto plugin = [](const Bytes& tes4) {
        Bytes kywd = Join({Sub("EDID", Str("K"))});
        return Join({Rec("TES4", 0, 0, tes4), Group(Label("KYWD"), 0, Rec("KYWD", 0, 0x02000800, kywd))});
    };
    struct Case {
        const char* what;
        Bytes tes4;
    };
    const Bytes noNul = Sub("MAST", Bytes{'U', 'p', 'd', 'a', 't', 'e', '.', 'e', 's', 'm'});
    const Case damaged[] = {
        {"HEDR absent", Join({skyrim, update, intv})},
        {"two HEDR", Join({hedr, hedr, skyrim, update, intv})},
        {"HEDR 8 bytes", Join({Sub("HEDR", Bytes(8, 0)), skyrim, update, intv})},
        {"HEDR 16 bytes", Join({Sub("HEDR", Join({Hedr(1.71f, 2, 0x801), Bytes(4, 0)})), skyrim, update, intv})},
        {"HEDR not first", Join({Sub("CNAM", Str("me")), hedr, skyrim, update, intv})},
        {"MAST before HEDR", Join({skyrim, hedr, update, intv})},
        {"MAST empty", Join({hedr, skyrim, Sub("MAST", Str("")), Sub("DATA", Bytes(8, 0)), intv})},
        {"MAST without NUL", Join({hedr, skyrim, noNul, Sub("DATA", Bytes(8, 0)), intv})},
        {"MAST twice", Join({hedr, skyrim, update, update, intv})},
        {"MAST twice, other case", Join({hedr, skyrim, update, Sub("MAST", Str("UPDATE.ESM")), Sub("DATA", Bytes(8, 0)), intv})},
        {"MAST names the plugin", Join({hedr, skyrim, Sub("MAST", Str("Test.esp")), Sub("DATA", Bytes(8, 0)), intv})},
        {"no DATA after any MAST", Join({hedr, Sub("MAST", Str("Skyrim.esm")), Sub("MAST", Str("Update.esm")), intv})},
        {"last MAST without DATA", Join({hedr, skyrim, Sub("MAST", Str("Update.esm")), intv})},
        {"DATA 4 bytes", Join({hedr, skyrim, Sub("MAST", Str("Update.esm")), Sub("DATA", Bytes(4, 0)), intv})},
        {"DATA without MAST", Join({hedr, Sub("DATA", Bytes(8, 0)), skyrim, update, intv})},
        {"two CNAM", Join({hedr, Sub("CNAM", Str("a")), Sub("CNAM", Str("b")), skyrim, update, intv})},
        {"CNAM without NUL", Join({hedr, Sub("CNAM", Bytes{'a', 'b'}), skyrim, update, intv})},
        {"two SNAM", Join({hedr, Sub("SNAM", Str("a")), Sub("SNAM", Str("b")), skyrim, update, intv})},
        {"SNAM without NUL", Join({hedr, Sub("SNAM", Bytes{'a'}), skyrim, update, intv})},
    };
    const char* ops[] = {R"({"op":"set-header","author":"x"})", R"({"op":"add-master","name":"Dawnguard.esm"})",
                         R"({"op":"clean-masters"})", R"({"op":"sort-masters"})", R"({"op":"refresh-header"})",
                         R"({"op":"set","form":"Test.esp:000800","field":"EDID","value":"K2","force":true})",
                         R"({"op":"remove-master","name":"Update.esm","force":true})"};
    for (const Case& c : damaged) {
        Bytes in = plugin(c.tes4);
        Fixture f(in);
        if (!f.ed) {
            printf("FAILED TestBadHeader: %s did not open\n", c.what);
            ++g_failed;
            continue;
        }
        for (const char* op : ops) {
            OpResult r = f.ed->Apply(Op(op));
            if (r.ok || r.code != "bad_header") printf("  bad header \"%s\", %s: %s %s\n", c.what, op, r.ok ? "ok" : r.code.c_str(), r.message.c_str());
            CHECK(!r.ok && r.code == "bad_header");
        }
        CHECK(Same(f.Out(), in));
    }
    // Sound headers: OFST and DELE after HEDR, non-zero MAST DATA, one CNAM and one SNAM, ONAM / INTV / INCC.
    const Bytes sound[] = {
        Join({hedr, Sub("OFST", Bytes(12, 1)), Sub("DELE", Bytes(8, 2)), Sub("CNAM", Str("me")), Sub("SNAM", Str("d")),
              Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes{1, 2, 3, 4, 5, 6, 7, 8}), update, intv, Sub("INCC", Bytes{1, 0, 0, 0})}),
        Join({hedr, intv}),
    };
    for (const Bytes& t : sound) {
        Fixture f(plugin(t));
        OpResult r = f.ed->Apply(Op(R"({"op":"set-header","author":"x"})"));
        CHECK(r.ok);
    }
}

// Masters in a circle: no load order puts every master before its dependents. add-master, sort-masters and
// remove-master's redirect refuse a master list that would close one, through the masters' own masters (from the
// data folder), the plugin itself included (master_order).
void TestMasterCircles() {
    auto temp = TestTemp() / L"skqeedit_circles";
    std::filesystem::create_directories(temp);
    WriteStub(temp / L"Skyrim.esm", 1, {});
    WriteStub(temp / L"A.esp", 0, {"Skyrim.esm", "T.esp"});  // A depends on the target
    WriteStub(temp / L"B.esp", 0, {"Skyrim.esm", "A.esp"});  // ... and B on A
    WriteStub(temp / L"C.esp", 0, {"Skyrim.esm"});
    WriteStub(temp / L"D.esp", 0, {"Skyrim.esm", "E.esp"});  // D and E: a circle of their own
    WriteStub(temp / L"E.esp", 0, {"Skyrim.esm", "D.esp"});
    std::string dir = JsonPath(temp);
    auto withData = [&](const std::string& json) { return json.substr(0, json.size() - 1) + R"(,"data":")" + dir + R"("})"; };
    auto masters = [](std::initializer_list<const char*> ms) {
        Bytes t = Sub("HEDR", Hedr(1.71f, 2, 0x801));
        for (const char* m : ms) t = Join({t, Sub("MAST", Str(m)), Sub("DATA", Bytes(8, 0))});
        return Rec("TES4", 0, 0, t);
    };
    {
        Bytes in = masters({"Skyrim.esm"});
        Fixture f(in, "T.esp");
        for (const char* name : {"A.esp", "B.esp", "D.esp"}) {
            OpResult r = f.ed->Apply(Op(withData(std::string(R"({"op":"add-master","name":")") + name + R"("})").c_str()));
            CHECK(!r.ok && r.code == "master_order" && r.message.find("circle") != std::string::npos);
        }
        CHECK(Same(f.Out(), in));
        CHECK(f.ed->Apply(Op(withData(R"({"op":"add-master","name":"C.esp"})").c_str())).ok);
    }
    {
        // T already lists A (a circle through the target): sort-masters refuses rather than call the list sorted.
        Bytes in = masters({"Skyrim.esm", "C.esp", "A.esp"});
        Fixture f(in, "T.esp");
        OpResult r = f.ed->Apply(Op(withData(R"({"op":"sort-masters"})").c_str()));
        CHECK(!r.ok && r.code == "master_order" && r.message.find("T.esp") != std::string::npos);
        CHECK(Same(f.Out(), in));
        // The same list in a plugin of another name has no circle.
        Fixture g(in, "U.esp");
        CHECK(g.ed->Apply(Op(withData(R"({"op":"sort-masters"})").c_str())).ok);
    }
    {
        // remove-master C.esp redirected to B.esp (B -> A -> T): refused, force or not.
        Bytes kywd = Join({Sub("EDID", Str("K"))});
        Bytes in = Join({masters({"Skyrim.esm", "C.esp"}), Group(Label("KYWD"), 0, Rec("KYWD", 0, 0x01000801, kywd))});
        Fixture f(in, "T.esp");
        OpResult r = f.ed->Apply(Op(withData(R"({"op":"remove-master","name":"C.esp","redirect":"B.esp"})").c_str()));
        CHECK(!r.ok && r.code == "master_order");
        r = f.ed->Apply(Op(withData(R"({"op":"remove-master","name":"C.esp","redirect":"B.esp","force":true})").c_str()));
        CHECK(!r.ok && r.code == "master_order");
        CHECK(Same(f.Out(), in));
    }
}

// set-header nextObjectId below 0x800 where object IDs below 0x800 are not the plugin's own: HEDR 1.70 (they read as
// Skyrim.esm's) or no masters (the engine's). Refused as an objectId there is (low_id_needs_171 / low_id_needs_master);
// the low 24 bits count. 1.71 with a master takes it.
void TestNextObjectIdFloor() {
    auto plugin = [](float version, bool master) {
        Bytes t = Sub("HEDR", Hedr(version, 0, 0x900));
        if (master) t = Join({t, Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0))});
        return Rec("TES4", 0, 0, t);
    };
    for (const char* next : {"0x000100", "0x0007FF", "0xFF000100", "0"}) {
        std::string op = std::string(R"({"op":"set-header","nextObjectId":")") + next + R"("})";
        Bytes a = plugin(1.70f, true);
        Fixture f(a);
        OpResult r = f.ed->Apply(Op(op.c_str()));
        CHECK(!r.ok && r.code == "low_id_needs_171");
        CHECK(Same(f.Out(), a));
        Bytes b = plugin(1.71f, false);
        Fixture g(b);
        r = g.ed->Apply(Op(op.c_str()));
        CHECK(!r.ok && r.code == "low_id_needs_master");
        CHECK(Same(g.Out(), b));
    }
    // In the same op: version 1.70 then a low next is refused too; 0x800 is taken.
    Fixture h(plugin(1.71f, true));
    OpResult r = h.ed->Apply(Op(R"({"op":"set-header","version":1.7,"nextObjectId":"0x000100"})"));
    CHECK(!r.ok && r.code == "low_id_needs_171");
    CHECK(h.ed->Apply(Op(R"({"op":"set-header","nextObjectId":"0x000100"})")).ok);
    Fixture k(plugin(1.70f, true));
    CHECK(k.ed->Apply(Op(R"({"op":"set-header","nextObjectId":"0x000800"})")).ok);
}

// apply-map on the map's own plugin when that plugin already holds the map's records at their new IDs (a compacted
// copy, maybe edited since, so no CRC32 matches): with the map's types and editor IDs all there, it is recognised as
// renumbered already and left as it is; without types to confirm it, or with only some records moved, or another
// record on a new ID, refused (map_mismatch). Never renumbered a second time as if it were the original.
void TestApplyMapOnCompactedTarget() {
    auto temp = TestTemp() / L"skqeedit_applymap_compacted";
    std::filesystem::create_directories(temp);
    WriteText(temp / L"typed.csv", "# plugin: Test.esp\nold_id,new_id,type,editor_id,how\n000900,000800,WEAP,W,test\n000901,000801,KYWD,K,test\n000950,000950,KYWD,Keep,unchanged\n");
    WriteText(temp / L"untyped.csv", "# plugin: Test.esp\nold_id,new_id\n000900,000800\n000901,000801\n000950,000950\n");
    auto target = [](uint32_t weapAt, uint32_t kywdAt, const char* weapType = "WEAP") {
        Bytes weap = Join({Sub("EDID", Str("W")), Sub("KSIZ", Bytes{1, 0, 0, 0}), Sub("KWDA", U32Bytes(0x01000000 | kywdAt))});
        Bytes tes4 = Join({Sub("HEDR", Hedr(1.71f, 4, 0x951)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0)), Sub("INTV", Bytes{1, 0, 0, 0})});
        Bytes kw = Join({Rec("KYWD", 0, 0x01000000 | kywdAt, Sub("EDID", Str("K"))), Rec("KYWD", 0, 0x01000950, Sub("EDID", Str("Keep")))});
        Bytes w = std::string(weapType) == "WEAP" ? Group(Label("WEAP"), 0, Rec("WEAP", 0, 0x01000000 | weapAt, weap))
                                                  : Group(Label("ARMO"), 0, Rec("ARMO", 0, 0x01000000 | weapAt, Sub("EDID", Str("W"))));
        return Join({Rec("TES4", 0, 0, tes4), Group(Label("KYWD"), 0, kw), w});
    };
    {
        // Compacted, the map typed: recognised, unchanged.
        Bytes in = target(0x800, 0x801);
        Fixture f(in);
        OpResult r = f.ed->Apply(Op(MapOp(temp / L"typed.csv").c_str()));
        CHECK(r.ok && !r.changes.empty() && r.changes[0].what == "unchanged" && r.changes[0].after.find("already renumbered") != std::string::npos);
        CHECK(Same(f.Out(), in));
        // The same, map without types: can't be confirmed, refused.
        r = f.ed->Apply(Op(MapOp(temp / L"untyped.csv").c_str()));
        CHECK(!r.ok && r.code == "map_mismatch");
        CHECK(Same(f.Out(), in));
    }
    {
        // Partly renumbered: refused.
        Bytes in = target(0x800, 0x901);
        Fixture f(in);
        OpResult r = f.ed->Apply(Op(MapOp(temp / L"typed.csv").c_str()));
        CHECK(!r.ok && r.code == "map_mismatch");
        CHECK(Same(f.Out(), in));
    }
    {
        // Another record (an ARMO) on the WEAP's new ID, the KYWD moved: refused.
        Bytes in = target(0x800, 0x801, "ARMO");
        Fixture f(in);
        OpResult r = f.ed->Apply(Op(MapOp(temp / L"typed.csv").c_str()));
        CHECK(!r.ok && r.code == "map_mismatch");
        CHECK(Same(f.Out(), in));
    }
    {
        // The original: renumbered as before.
        Fixture f(target(0x900, 0x901));
        OpResult r = f.ed->Apply(Op(MapOp(temp / L"typed.csv").c_str()));
        CHECK(r.ok && r.mapApplied && r.mapApplied->asTarget);
        CHECK(NumOf(f.Out(), 0x01000800, "KWDA") == 0x01000801);
    }
}

// check reports what every op refuses: a damaged localized plugin (text inline under the flag, the editor's
// localized_damage) and a damaged header (bad_header), one error finding each with what was found.
void TestCheckDamageFindings() {
    LocDir d(L"skqeedit_check_loc_damage");
    d.Tables("L", "english", Table(0, {{1, "Ring"}, {2, "Book"}}), Table(1, {{3, "Desc"}}), Table(2, {}));
    for (const wchar_t* ext : {L".STRINGS", L".DLSTRINGS", L".ILSTRINGS"}) {
        std::filesystem::copy_file(d.in / L"Strings" / (std::wstring(L"L_english") + ext), d.in / L"Strings" / (std::wstring(L"Heel_english") + ext),
                                   std::filesystem::copy_options::overwrite_existing);
        std::filesystem::copy_file(d.in / L"Strings" / (std::wstring(L"L_english") + ext), d.in / L"Strings" / (std::wstring(L"Six_english") + ext),
                                   std::filesystem::copy_options::overwrite_existing);
    }
    WriteBytes(d.in / L"Heel.esp", LocPlugin(0x80, Bytes{'H', 'e', 'e', 'l'}));
    WriteBytes(d.in / L"Six.esp", LocPlugin(0x80, Bytes{1, 0, 0, 0, 0, 0}));
    WriteBytes(d.in / L"L.esp", LocPlugin());
    CheckOptions o;
    for (const wchar_t* name : {L"Heel.esp", L"Six.esp"}) {
        CheckReport r = CheckFile((d.in / name).wstring(), g_data, o);
        CHECK(CountCode(r, "LOCALIZED_DAMAGE") == 1);
        if (const Finding* f = FirstOf(r, "LOCALIZED_DAMAGE")) {
            CHECK(f->severity == "error" && f->what.find("MISC.FULL") != std::string::npos && f->fix.empty());
        }
    }
    CHECK(CountCode(CheckFile((d.in / L"L.esp").wstring(), g_data, o), "LOCALIZED_DAMAGE") == 0);
    // Header damage: one finding listing it; a sound header none.
    Bytes dup = Join({Rec("TES4", 0, 0, Join({Sub("HEDR", Hedr(1.71f, 0, 0x800)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0)),
                                              Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0))}))});
    CheckReport r = CheckOf(dup);
    CHECK(CountCode(r, "HEADER_DAMAGED") == 1);
    if (const Finding* f = FirstOf(r, "HEADER_DAMAGED")) CHECK(f->severity == "error" && f->what.find("listed twice") != std::string::npos);
    CHECK(CountCode(CheckOf(PluginWith(0, 0x800, {})), "HEADER_DAMAGED") == 0);
    CHECK(UnknownCheckCodes({"LOCALIZED_DAMAGE", "HEADER_DAMAGED"}).empty());
}

#include "test_vmad_ctda.inc"
#include "test_clean.inc"
#include "test_items6.inc"
#include "test_integration7.inc"
#include "test_catalog_formids.inc"
#include "test_catalog_engine.inc"
#include "test_review313.inc"
#include "test_catalog_engine_data.inc"
#include "test_integration8.inc"

// skqe db sync, then rebuilding plugins from the synced database: after a master ahead of B.esm leaves the load order
// (a fresh build would renumber B.esm; sync keeps its number) and a new plugin comes in, the plugins whose master
// numbers differ between the synced and a fresh database rebuild byte for byte.
#include "test_db_sync.inc"

void TestSyncThenRebuild(const std::wstring& patterns) {
    synctest::RunSequence(patterns, {"rebuild"}, "rebuild", [&](synctest::Fixture& fx, const std::filesystem::path& synced) {
        auto numberOf = [](const std::filesystem::path& db, const char* name) {
            sqlite3* d = nullptr;
            int no = -1;
            sqlite3_stmt* st = nullptr;
            if (sqlite3_open_v2(db.string().c_str(), &d, SQLITE_OPEN_READONLY, nullptr) == SQLITE_OK &&
                sqlite3_prepare_v2(d, "SELECT plugin_no FROM plugins WHERE name = ?", -1, &st, nullptr) == SQLITE_OK) {
                sqlite3_bind_text(st, 1, name, -1, SQLITE_STATIC);
                if (sqlite3_step(st) == SQLITE_ROW) no = sqlite3_column_int(st, 0);
            }
            sqlite3_finalize(st);
            sqlite3_close(d);
            return no;
        };
        // The step's fresh build is fx.dir / fresh.db: B.esm has another number there.
        CHECK(numberOf(synced, "B.esm") != numberOf(fx.dir / "fresh.db", "B.esm"));
        skqe::edit::Rebuilder rb;
        std::string err;
        CHECK(rb.Open(synced.wstring(), fx.patterns, &err));
        for (const char* name : {"C.esp", "N.esp", "B.esm", "A.esp", "L.esp"}) {
            auto rows = rb.ListPlugins(0, 0, name, &err);
            CHECK(rows.size() == 1);
            if (rows.size() != 1) continue;
            skqe::edit::Bytes out;
            CHECK(rb.Build(rows[0], &out, &err));
            std::ifstream f(fx.data / name, std::ios::binary);
            std::vector<uint8_t> original((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
            if (out != original) printf("sync then rebuild: %s differs (%zu vs %zu bytes) %s\n", name, out.size(), original.size(), err.c_str());
            CHECK(out == original);
        }
        // C.esp holds a form twice, with child rows (keywords) in both copies: the rebuilt bytes above equal the original.
        // Without the index forms_key (db drop) the rebuilder refuses, naming the way back.
        const std::filesystem::path noIdx = fx.dir / "no_forms_key.db";
        std::error_code ec;
        std::filesystem::copy_file(synced, noIdx, std::filesystem::copy_options::overwrite_existing, ec);
        sqlite3* d = nullptr;
        CHECK(sqlite3_open(noIdx.string().c_str(), &d) == SQLITE_OK);
        CHECK(sqlite3_exec(d, "DROP INDEX forms_key", nullptr, nullptr, nullptr) == SQLITE_OK);
        sqlite3_close(d);
        skqe::edit::Rebuilder rb2;
        std::string err2;
        CHECK(!rb2.Open(noIdx.wstring(), fx.patterns, &err2));
        CHECK(err2.find("no index forms_key") != std::string::npos && err2.find("skqe db add idx_forms_key") != std::string::npos);

        // The command line: never over the plugin it rebuilds, and another existing file only with --overwrite.
        auto folderText = [](const std::filesystem::path& dir) {
            std::map<std::string, std::string> files;
            for (const auto& e : std::filesystem::directory_iterator(dir)) {
                if (e.is_directory()) continue;
                const Bytes b = ReadBytes(e.path().wstring());
                files[e.path().filename().string()] = std::string(b.begin(), b.end());
            }
            return files;
        };
        const std::wstring common = L" --db \"" + synced.wstring() + L"\" --patterns \"" + fx.patterns + L"\" --keep-all --out-dir ";
        auto quoted = [](const std::filesystem::path& p) { return L"\"" + p.wstring() + L"\""; };
        const auto original = folderText(fx.data);
        auto skippedOf = [](const std::string& out) {
            const size_t at = out.find("skipped (output exists): ");
            return at == std::string::npos ? -1 : atoi(out.c_str() + at + 25);
        };
        std::string said = RunSkqeedit(L"rebuild" + common + quoted(fx.data));
        CHECK(skippedOf(said) > 0 && said.find("build failed: 0") != std::string::npos);
        CHECK(folderText(fx.data) == original);
        const auto linked = fx.dir / "data_link";
        if (MakeDirLink(linked, fx.data)) {
            said = RunSkqeedit(L"rebuild" + common + quoted(linked));
            CHECK(skippedOf(said) > 0);
            CHECK(folderText(fx.data) == original);
        } else {
            SKIP_TEST("no folder link could be made: the rebuild junction case is not run");
        }
        const auto out1 = fx.dir / "rebuilt";
        said = RunSkqeedit(L"rebuild" + common + quoted(out1));
        CHECK(skippedOf(said) == 0 && std::filesystem::exists(out1 / "C.esp"));
        const auto first = folderText(out1);
        said = RunSkqeedit(L"rebuild" + common + quoted(out1));  // again: kept, said, not "build failed"
        CHECK(skippedOf(said) > 0 && said.find("build failed: 0") != std::string::npos && folderText(out1) == first);
        said = RunSkqeedit(L"rebuild" + common + quoted(out1) + L" --overwrite");
        CHECK(skippedOf(said) == 0 && folderText(out1) == first);
        // Without --keep-all an output that matched its original is removed (on Linux too, where the path is joined with
        // a backslash); the next plain run then finds nothing in the way, and skips only what stayed.
        const std::wstring plain = L" --db \"" + synced.wstring() + L"\" --patterns \"" + fx.patterns + L"\" --out-dir ";
        const auto out2 = fx.dir / "rebuilt_plain";
        said = RunSkqeedit(L"rebuild" + plain + quoted(out2));
        const size_t stayed = folderText(out2).size();
        CHECK(skippedOf(said) == 0 && stayed < first.size());
        said = RunSkqeedit(L"rebuild" + plain + quoted(out2));
        CHECK(skippedOf(said) == static_cast<int>(stayed) && folderText(out2).size() == stayed);
    });
    g_passed += synctest::passed;
    g_failed += synctest::failed;
}
#include "test_integration8b.inc"
#include "test_review317.inc"
#include "test_validation.inc"
#include "test_flag_names.inc"
#include "test_wrong_type.inc"
#include "test_field_model.inc"
#include "test_edit_menu.inc"
#include "test_edit_menu2.inc"
#include "test_edit_menu3.inc"
#include "test_position_rules.inc"
#include "test_position_rules2.inc"
#include "test_persistence.inc"
#include "test_persistence2.inc"
#include "test_position_rules3.inc"
#include "test_duplicate_names.inc"
#include "test_eslify1.inc"
#include "test_cycles.inc"
#include "test_eslify2.inc"
#include "test_eslify3.inc"
#include "test_eslify4.inc"
#include "test_eslify7.inc"
#include "test_nav_geometry.inc"
#include "test_nav_finalize.inc"
#include "test_nav_ops.inc"
#include "test_nav_prims.inc"
#include "test_nav_integrity.inc"
#include "test_nav_scan.inc"
#include "test_nav_nvpp.inc"
#include "test_nav_doormarker.inc"
#include "test_nif.inc"
#include "test_strings_cli.inc"
#include "test_eslify5.inc"
#include "test_eslify6.inc"
#include "test_eslify8.inc"
#include "test_eslify9.inc"
#include "test_eslify10.inc"
#include "test_pathsep.inc"
#include "test_guards.inc"
#include "test_profile.inc"
#include "test_ckregen.inc"
#include "test_ckregen_regen.inc"
#include "test_counts.inc"
#include "test_crash_rules.inc"
#include "test_eczn_version.inc"

// --- regenerate-locations -------------------------------------------------------------------------------------------

std::string Hx(uint32_t v) {
    char b[16];
    snprintf(b, sizeof(b), "%08X", v);
    return b;
}
uint32_t LocU32(const Bytes& b, size_t p) { return uint32_t(b[p]) | uint32_t(b[p + 1]) << 8 | uint32_t(b[p + 2]) << 16 | uint32_t(b[p + 3]) << 24; }

constexpr uint32_t kNoGridT = 0x7FFF7FFF;  // grid 32767 / 32767

Bytes LocWords(std::initializer_list<uint32_t> w) {
    Bytes b;
    for (uint32_t v : w) U32(&b, v);
    return b;
}

// The entries of every subrecord `sig` of a record, as "a/b/c" in hex per entry (cells: "world/grid").
std::vector<std::string> LocEntries(const Bytes& file, uint32_t id, const char* sig) {
    std::vector<std::string> out;
    const std::string s = sig;
    const bool ec = s == "LCEC" || s == "ACEC" || s == "RCEC";
    const size_t sz = s == "LCSR" || s == "ACSR" ? 16 : (s == "RCPR" || s == "RCUN" || s == "RCSR" || s == "LCID" || s == "ACID" || s == "RCID") ? 4 : 12;
    for (const auto& sub : SubsOf(file, id)) {
        if (sub.first != s) continue;
        const Bytes& b = sub.second;
        if (ec) {
            for (size_t p = 4; p + 4 <= b.size(); p += 4) out.push_back(Hx(LocU32(b, 0)) + "/" + Hx(LocU32(b, p)));
            continue;
        }
        for (size_t p = 0; p + sz <= b.size(); p += sz) {
            std::string e;
            for (size_t f = 0; f < sz; f += 4) e += (f ? "/" : "") + Hx(LocU32(b, p + f));
            out.push_back(e);
        }
    }
    return out;
}
using SS = std::set<std::string>;
SS LocSet(const Bytes& file, uint32_t id, const char* sig) {
    auto v = LocEntries(file, id, sig);
    return SS(v.begin(), v.end());
}

Bytes LocRefRec(const char* type, uint32_t id, uint32_t flags, uint32_t base, uint32_t xlcn, std::initializer_list<uint32_t> xlrt, float x = 0, float y = 0,
                uint32_t xesp = 0, uint8_t xespFlags = 0) {
    if (flags & 0x20) return Rec(type, flags, id, Bytes{});
    Bytes data;
    for (float f : {x, y, 0.0f, 0.0f, 0.0f, 0.0f}) {
        uint32_t u;
        std::memcpy(&u, &f, 4);
        U32(&data, u);
    }
    Bytes body = Sub("NAME", U32Bytes(base));
    for (uint32_t t : xlrt) body = Join({body, Sub("XLRT", U32Bytes(t))});
    if (xlcn) body = Join({body, Sub("XLCN", U32Bytes(xlcn))});
    if (xesp) body = Join({body, Sub("XESP", Join({U32Bytes(xesp), Bytes{xespFlags, 0xAB, 0xCD, 0xEF}}))});
    return Rec(type, flags, id, Join({body, Sub("DATA", data)}));
}
Bytes LocCellRec(uint32_t id, uint32_t xlcn, bool interior, int gx = 0, int gy = 0) {
    Bytes body = Join({Sub("EDID", Str("C")), Sub("DATA", Bytes{static_cast<uint8_t>(interior ? 1 : 2), 0})});
    if (!interior) {
        Bytes xclc;
        U32(&xclc, static_cast<uint32_t>(gx));
        U32(&xclc, static_cast<uint32_t>(gy));
        U32(&xclc, 0);
        body = Join({body, Sub("XCLC", xclc)});
    }
    if (xlcn) body = Join({body, Sub("XLCN", U32Bytes(xlcn))});
    return Rec("CELL", 0, id, body);
}
Bytes LocKids(uint32_t cell, const Bytes& pers, const Bytes& temp) {
    Bytes kids = Join({pers.empty() ? Bytes{} : Group(cell, 8, pers), temp.empty() ? Bytes{} : Group(cell, 9, temp)});
    return kids.empty() ? Bytes{} : Group(cell, 6, kids);
}
// An interior cell with its blocks around it.
Bytes LocInterior(uint32_t cell, const Bytes& cellRec, const Bytes& pers, const Bytes& temp) {
    return Group(0, 2, Group(0, 3, Join({cellRec, LocKids(cell, pers, temp)})));
}
Bytes LocLctn(uint32_t id, const Bytes& lists, const char* edid = "L") {
    return Rec("LCTN", 0, id, Join({Sub("EDID", Str(edid)), lists, Sub("FULL", Str("Loc"))}));
}
Bytes LocTes4(int masters) {
    Bytes b = Sub("HEDR", Hedr(1.71f, 10, 0x900));
    b = Join({b, Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0))});
    if (masters > 1) b = Join({b, Sub("MAST", Str("Update.esm")), Sub("DATA", Bytes(8, 0))});
    if (masters > 2) b = Join({b, Sub("MAST", Str("Dawnguard.esm")), Sub("DATA", Bytes(8, 0))});
    return Rec("TES4", 0, 0, b);
}
void LocWriteTo(const std::filesystem::path& p, const Bytes& b) {
    std::ofstream o(p, std::ios::binary);
    o.write(reinterpret_cast<const char*>(b.data()), static_cast<std::streamsize>(b.size()));
}

// Skyrim.esm and Update.esm stubs: a location with every kind of list, its cell and references, two NPCs (one
// unique), a world with a persistent cell and a cell at (0,0) that has the location; Update adds to the location.
void LocWriteMasters(const std::filesystem::path& temp) {
    const uint32_t NG = kNoGridT;
    Bytes acbsU(24, 0), acbsN(24, 0);
    acbsU[0] = 0x20;
    Bytes npcs = Group(Label("NPC_"), 0, Join({Rec("NPC_", 0, 0xC00, Join({Sub("EDID", Str("Unique")), Sub("ACBS", acbsU)})),
                                              Rec("NPC_", 0, 0xC01, Join({Sub("EDID", Str("Plain")), Sub("ACBS", acbsN)}))}));
    Bytes lists = Join({Sub("LCPR", LocWords({0xB00, 0xA00, NG, 0xB02, 0xA00, NG, 0xB03, 0xA00, NG})),
                        Sub("LCUN", LocWords({0xC00, 0xB00, 0x900})),
                        Sub("LCSR", LocWords({0xE00, 0xB00, 0xA00, NG, 0xE00, 0xB01, 0xA00, NG, 0xE00, 0xB03, 0xA00, NG})),
                        Sub("LCEC", LocWords({0xD00, 0}))});
    Bytes lctn = Group(Label("LCTN"), 0, Join({LocLctn(0x900, lists, "ML"),
                                                LocLctn(0x901, Join({Sub("LCPR", LocWords({0xB00, 0xA00, NG})), Sub("LCSR", LocWords({0xE00, 0xB01, 0xA00, NG}))}), "ML2")}));
    Bytes refs = Join({LocRefRec("ACHR", 0xB00, 0, 0xC00, 0x900, {0xE00}), LocRefRec("REFR", 0xB01, 0, 0x555, 0, {0xE00}),
                       LocRefRec("REFR", 0xB02, 0, 0x555, 0x900, {}, 0, 0, 0xB00, 1), LocRefRec("ACHR", 0xB03, 0, 0xC01, 0x900, {0xE00})});
    Bytes cells = Group(Label("CELL"), 0, LocInterior(0xA00, LocCellRec(0xA00, 0x900, true), Bytes{}, refs));
    Bytes world = Group(Label("WRLD"), 0, Join({Rec("WRLD", 0, 0xD00, Sub("EDID", Str("W"))),
                                                 Group(0xD00, 1, Join({LocCellRec(0xD02, 0, true), Group(0xD02, 6, Group(0xD02, 8, Join({Rec("REFR", 0, 0xD10, Sub("NAME", U32Bytes(0x555))),
                                                                                                                                  LocRefRec("REFR", 0xD11, 0x400, 0x555, 0, {0xE00}, 100, 100),
                                                                                                                                  LocRefRec("REFR", 0xD12, 0x400, 0x555, 0, {0xE00}, 5000, 100)}))),
                                                                       Group(0, 4, Group(0, 5, Join({LocCellRec(0xD01, 0x900, false, 0, 0)})))}))}));
    LocWriteTo(temp / L"Skyrim.esm", Join({Rec("TES4", 1, 0, Sub("HEDR", Hedr(1.71f, 10, 0x1000))), npcs, lctn, cells, world}));
    Bytes upd = Group(Label("LCTN"), 0, Join({Rec("LCTN", 0, 0x900, Join({Sub("EDID", Str("ML")), Sub("RCPR", LocWords({0xB03})),
                                                                           Sub("ACSR", LocWords({0xE01, 0xB02, 0xA00, NG})),
                                                                           Sub("ACEP", LocWords({0xB02, 0xB00, 1}))})),
                                              Rec("LCTN", 0, 0x901, Join({Sub("EDID", Str("ML2")), Sub("ACPR", LocWords({0xB00, 0xA00, 0x00010001}))}))}));
    Bytes dg = Group(Label("LCTN"), 0, Rec("LCTN", 0, 0x901, Join({Sub("EDID", Str("ML2")), Sub("ACPR", LocWords({0xB00, 0xA00, 0x00020002}))})));
    LocWriteTo(temp / L"Dawnguard.esm", Join({Rec("TES4", 1, 0, Join({Sub("HEDR", Hedr(1.71f, 1, 0x900)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0))})), dg}));
    LocWriteTo(temp / L"Update.esm", Join({Rec("TES4", 1, 0, Join({Sub("HEDR", Hedr(1.71f, 2, 0x900)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0))})), upd}));
}

// A plugin overriding the master's location 900 and its cell A00, with the given references (temp, persistent).
// masters: 1 (Skyrim) or 2 (and Update). Its own forms start at index `masters`.
Bytes LocOverridePlugin(int masters, const Bytes& temp, const Bytes& pers, const Bytes& extra = Bytes{}) {
    Bytes lctn = Group(Label("LCTN"), 0, Join({LocLctn(0x900, Sub("LCSR", LocWords({0xE00, 0xB01, 0xA00, kNoGridT}))), extra}));
    Bytes cell = Group(Label("CELL"), 0, LocInterior(0xA00, LocCellRec(0xA00, 0x900, true), pers, temp));
    return Join({LocTes4(masters), lctn, cell});
}

struct LocRun {
    Bytes out;
    OpResult r;
};
LocRun LocApply(const Bytes& in, const std::filesystem::path& temp, const char* op = R"({"op":"regenerate-locations"})") {
    Fixture f(in);
    f.ed->SetDataFolder(temp.wstring());
    LocRun run;
    run.r = f.ed->Apply(Op(op));
    run.out = f.Out();
    return run;
}

void TestRegenerateLocations() {
    auto temp = TestTemp() / L"skqeedit_tests_regenloc";
    std::filesystem::create_directories(temp);
    LocWriteMasters(temp);
    const uint32_t NG = kNoGridT;
    const std::string ng = Hx(NG);

    // --- a location the plugin defines -------------------------------------------------------------------------
    {
        const uint32_t NL = 0x01000800, C1 = 0x01000810, C2 = 0x01000811;
        Bytes stale = Join({Sub("LCPR", LocWords({0x01000899, 0, 0})), Sub("LCSR", LocWords({1, 2, 3, 4})), Sub("ACPR", LocWords({1, 2, 3}))});
        Bytes other = LocLctn(0x01000801, Sub("LCPR", LocWords({0x01000899, 0, 0})), "Other");
        Bytes pers1 = LocRefRec("ACHR", 0x01000820, 0x400, 0xC00, NL, {0xE00});
        Bytes temp1 = Join({LocRefRec("REFR", 0x01000821, 0, 0x555, 0, {0xE00}), LocRefRec("ACHR", 0x01000822, 0, 0xC01, NL, {}),
                            LocRefRec("ACHR", 0x01000823, 0x20, 0xC00, NL, {})});
        Bytes temp2 = Join({LocRefRec("REFR", 0x01000824, 0, 0x555, NL, {0xE00}), LocRefRec("ACHR", 0x01000825, 0, 0xC00, NL, {})});
        Bytes cells = Group(Label("CELL"), 0, Join({LocInterior(C1, LocCellRec(C1, NL, true), pers1, temp1), LocInterior(C2, LocCellRec(C2, 0, true), Bytes{}, temp2)}));
        Bytes in = Join({LocTes4(1), Group(Label("LCTN"), 0, Join({LocLctn(NL, stale), other})), cells});
        // The masters are needed (a unique NPC is in Skyrim.esm): without the data folder it is refused, nothing changes.
        {
            Fixture f(in);
            OpResult r = f.ed->Apply(Op(R"({"op":"regenerate-locations"})"));
            CHECK(!r.ok && r.code == "needs_data");
            CHECK(Same(f.Out(), in));
        }
        LocRun run = LocApply(in, temp);
        CHECK(run.r.ok);
        const std::string c1 = Hx(C1), c2 = Hx(C2);
        CHECK(LocEntries(run.out, NL, "LCPR") == (std::vector<std::string>{Hx(0x01000820) + "/" + c1 + "/" + ng, Hx(0x01000822) + "/" + c1 + "/" + ng,
                                                                           Hx(0x01000824) + "/" + c2 + "/" + ng, Hx(0x01000825) + "/" + c2 + "/" + ng}));
        // Unique actors only; the location is that of the cell the actor stands in (none: 0).
        CHECK(LocSet(run.out, NL, "LCUN") == (SS{Hx(0xC00) + "/" + Hx(0x01000820) + "/" + Hx(NL), Hx(0xC00) + "/" + Hx(0x01000825) + "/" + Hx(0)}));
        // The reference type list: the cell's location counts, not the reference's own.
        CHECK(LocSet(run.out, NL, "LCSR") == (SS{Hx(0xE00) + "/" + Hx(0x01000820) + "/" + c1 + "/" + ng, Hx(0xE00) + "/" + Hx(0x01000821) + "/" + c1 + "/" + ng}));
        CHECK(LocEntries(run.out, NL, "LCEC").empty() && LocEntries(run.out, NL, "ACPR").empty());
        CHECK(SigsOf(run.out, NL) == "EDID LCPR LCUN LCSR FULL");
        CHECK(BytesOf(run.out, 0x01000820, "XLRL") == U32Bytes(NL) && BytesOf(run.out, 0x01000821, "XLRL") == U32Bytes(NL));
        CHECK(BytesOf(run.out, 0x01000824, "XLRL").empty() && BytesOf(run.out, 0x01000822, "XLRL").empty());
        CHECK(SigsOf(run.out, 0x01000821) == "NAME XLRT XLRL DATA");
        // The other location was regenerated too (all locations); its stale list went.
        CHECK(SigsOf(run.out, 0x01000801) == "EDID FULL");
        // Run again: nothing to do, the bytes stay.
        LocRun again = LocApply(run.out, temp);
        CHECK(again.r.ok && Same(again.out, run.out) && again.r.counts["lists_written"] == 0 && again.r.counts["xlrl_set"] == 0);
        // regenerate with what "location-lists" gives the same file as regenerate-locations; "all" includes it.
        LocRun viaWhat = LocApply(in, temp, R"({"op":"regenerate","what":"location-lists"})");
        CHECK(viaWhat.r.ok && Same(viaWhat.out, run.out));
        LocRun viaAll = LocApply(in, temp, R"({"op":"regenerate","what":"all"})");
        CHECK(viaAll.r.ok && Same(viaAll.out, run.out));
        LocRun viaList = LocApply(in, temp, R"({"op":"regenerate","what":["info-chain","location-lists"]})");
        CHECK(viaList.r.ok && Same(viaList.out, run.out));
        // One location: the other is left as it was.
        LocRun one = LocApply(in, temp, R"({"op":"regenerate-locations","form":"Test.esp:000800"})");
        CHECK(one.r.ok && SigsOf(one.out, 0x01000801) == SigsOf(in, 0x01000801) && SigsOf(one.out, NL) == "EDID LCPR LCUN LCSR FULL");
        LocRun bad = LocApply(in, temp, R"({"op":"regenerate-locations","form":"Test.esp:000810"})");
        CHECK(!bad.r.ok && bad.r.code == "bad_form" && Same(bad.out, in));
        LocRun bad2 = LocApply(in, temp, R"({"op":"regenerate-locations","what":"x"})");
        CHECK(!bad2.r.ok && bad2.r.code == "bad_op");
        // The cell loses its location: the references' XLRL goes with it, and the lists.
        {
            Fixture f(run.out);
            f.ed->SetDataFolder(temp.wstring());
            CHECK(f.ed->Apply(Op(R"({"op":"remove-sub","form":"Test.esp:000810","sig":"XLCN"})")).ok);
            CHECK(f.ed->Apply(Op(R"({"op":"regenerate-locations"})")).ok);
            Bytes o = f.Out();
            CHECK(BytesOf(o, 0x01000820, "XLRL").empty() && BytesOf(o, 0x01000821, "XLRL").empty());
            CHECK(LocEntries(o, NL, "LCSR").empty() && LocSet(o, NL, "LCPR").size() == 4);
        }
        // A reference that loses its location leaves the list; a deleted one too.
        {
            Fixture f(run.out);
            f.ed->SetDataFolder(temp.wstring());
            CHECK(f.ed->Apply(Op(R"({"op":"remove-sub","form":"Test.esp:000822","sig":"XLCN"})")).ok);
            CHECK(f.ed->Apply(Op(R"({"op":"delete-record","form":"Test.esp:000824"})")).ok);
            OpResult r = f.ed->Apply(Op(R"({"op":"regenerate-locations"})"));
            CHECK(r.ok);
            Bytes o = f.Out();
            CHECK(LocSet(o, NL, "LCPR") == (SS{Hx(0x01000820) + "/" + c1 + "/" + ng, Hx(0x01000825) + "/" + c2 + "/" + ng}));
        }
    }

    // --- worlds: the grid of the cell at the position, only when the world has that cell -------------------------
    {
        const uint32_t W = 0x01000900, PC = 0x01000901, G0 = 0x01000902, G1 = 0x01000903, NL2 = 0x01000904;
        const uint32_t NL3 = 0x01000A00;
        Bytes pers = Join({LocRefRec("REFR", 0x01000910, 0x400, 0x555, NL2, {}, 100, 100), LocRefRec("REFR", 0x01000911, 0x400, 0x555, NL2, {}, 12300, 0),
                           LocRefRec("REFR", 0x01000913, 0x400, 0x555, 0, {0xE00}, 100, 100), LocRefRec("REFR", 0x01000915, 0x400, 0x555, 0, {0xE00}, 4106, 0),
                           LocRefRec("ACHR", 0x01000916, 0x400, 0xC00, NL2, {}, 100, 100)});
        Bytes tmp = LocRefRec("REFR", 0x01000914, 0, 0x555, NL2, {}, 4106, 0);
        Bytes world = Group(Label("WRLD"), 0, Join({Rec("WRLD", 0, W, Sub("EDID", Str("OwnW"))),
                                                     Group(W, 1, Join({LocCellRec(PC, 0, true), LocKids(PC, pers, Bytes{}),
                                                                       Group(0, 4, Group(0, 5, Join({LocCellRec(G0, NL2, false, 0, 0), LocCellRec(G1, 0, false, 1, 0), LocKids(G1, Bytes{}, tmp)})))}))}));
        // An override of the master's world: persistent references in its persistent cell; the master has cell (0,0).
        Bytes persM = Join({LocRefRec("REFR", 0x01000A10, 0x400, 0x555, NL3, {}, 50, 50), LocRefRec("REFR", 0x01000A11, 0x400, 0x555, NL3, {}, 20480, 0),
                            LocRefRec("REFR", 0x01000A12, 0x400, 0x555, 0, {0xE00}, 50, 50)});
        Bytes worldM = Group(Label("WRLD"), 0, Join({Rec("WRLD", 0, 0xD00, Sub("EDID", Str("W"))), Group(0xD00, 1, Join({LocCellRec(0xD02, 0, true), LocKids(0xD02, persM, Bytes{})}))}));
        Bytes lctn = Group(Label("LCTN"), 0, Join({LocLctn(NL2, Bytes{}), LocLctn(NL3, Bytes{}), LocLctn(0x900, Bytes{})}));
        Bytes in = Join({LocTes4(1), lctn, world, worldM});
        LocRun run = LocApply(in, temp);
        CHECK(run.r.ok);
        const std::string w = Hx(W);
        CHECK(LocSet(run.out, NL2, "LCPR") == (SS{Hx(0x01000910) + "/" + w + "/" + Hx(0), Hx(0x01000911) + "/" + w + "/" + ng, Hx(0x01000914) + "/" + w + "/" + Hx(0x00010000),
                                                  Hx(0x01000916) + "/" + w + "/" + Hx(0)}));
        CHECK(LocSet(run.out, NL2, "LCEC") == (SS{w + "/" + Hx(0)}));
        CHECK(LocSet(run.out, NL2, "LCUN") == (SS{Hx(0xC00) + "/" + Hx(0x01000916) + "/" + Hx(NL2)}));
        // A persistent reference stands in the cell at its position: that cell's location counts.
        CHECK(LocSet(run.out, NL2, "LCSR") == (SS{Hx(0xE00) + "/" + Hx(0x01000913) + "/" + w + "/" + Hx(0)}));
        CHECK(BytesOf(run.out, 0x01000913, "XLRL") == U32Bytes(NL2) && BytesOf(run.out, 0x01000915, "XLRL").empty());
        // The master's world has the cell (0,0), not (5,0).
        CHECK(LocSet(run.out, NL3, "LCPR") == (SS{Hx(0x01000A10) + "/" + Hx(0xD00) + "/" + Hx(0), Hx(0x01000A11) + "/" + Hx(0xD00) + "/" + ng}));
        // The master's cell (0,0) holds location 900: the reference with XLRT is in 900's list through it (an override: ACSR).
        CHECK(LocSet(run.out, 0x900, "ACSR") == (SS{Hx(0xE00) + "/" + Hx(0x01000A12) + "/" + Hx(0xD00) + "/" + Hx(0)}));
        CHECK(LocEntries(run.out, 0x900, "ACPR").empty() && LocEntries(run.out, 0x900, "RCEC").empty());
        // The plugin's override of that cell without the location takes it out of 900's cell list.
        Bytes worldC = Group(Label("WRLD"), 0, Join({Rec("WRLD", 0, 0xD00, Sub("EDID", Str("W"))),
                                                      Group(0xD00, 1, Join({LocCellRec(0xD02, 0, true), LocKids(0xD02, persM, Bytes{}),
                                                                            Group(0, 4, Group(0, 5, LocCellRec(0xD01, 0, false, 0, 0)))}))}));
        LocRun c2 = LocApply(Join({LocTes4(1), Group(Label("LCTN"), 0, LocLctn(0x900, Bytes{})), worldC}), temp);
        CHECK(c2.r.ok);
        CHECK(LocSet(c2.out, 0x900, "RCEC") == (SS{Hx(0xD00) + "/" + Hx(0)}));
    }

    // --- an override of the master's location ------------------------------------------------------------------
    {
        const uint32_t X = 0x01000810, Y = 0x01000811, Z = 0x01000812;
        auto run = [&](const Bytes& tempRefs, const Bytes& persRefs, const Bytes& extra = Bytes{}) { return LocApply(LocOverridePlugin(1, tempRefs, persRefs, extra), temp); };
        auto none = [&](const Bytes& out) {
            for (const char* s : {"LCPR", "ACPR", "RCPR", "LCUN", "ACUN", "RCUN", "LCSR", "ACSR", "RCSR", "ACEC", "RCEC", "LCEC", "ACEP", "LCEP"})
                if (!LocEntries(out, 0x900, s).empty()) return false;
            return true;
        };
        const std::string a = Hx(0xA00), l = Hx(0x900);
        // c2: the location and what it already says, unchanged: no lists (the reference gets its XLRL).
        {
            LocRun r2 = run(LocRefRec("REFR", 0xB01, 0, 0x555, 0, {0xE00}), Bytes{});
            CHECK(r2.r.ok && none(r2.out) && SigsOf(r2.out, 0x900) == "EDID FULL");
            CHECK(BytesOf(r2.out, 0xB01, "XLRL") == U32Bytes(0x900));
        }
        // c3: new references with XLRT in the located cell: ACSR.
        {
            LocRun r = run(LocRefRec("REFR", Y, 0, 0x555, 0, {0xE01}), LocRefRec("REFR", X, 0x400, 0x555, 0, {0xE02}));
            CHECK(r.r.ok && LocSet(r.out, 0x900, "ACSR") == (SS{Hx(0xE02) + "/" + Hx(X) + "/" + a + "/" + ng, Hx(0xE01) + "/" + Hx(Y) + "/" + a + "/" + ng}));
            CHECK(LocEntries(r.out, 0x900, "ACPR").empty() && LocEntries(r.out, 0x900, "RCSR").empty());
            CHECK(BytesOf(r.out, X, "XLRL") == U32Bytes(0x900) && BytesOf(r.out, Y, "XLRL") == U32Bytes(0x900));
        }
        // c4: new references with their own XLCN: ACPR, and ACUN for the unique actors, whose location is the cell's.
        {
            Bytes t = Join({LocRefRec("ACHR", X, 0, 0xC00, 0x900, {}), LocRefRec("REFR", Y, 0, 0x555, 0x900, {})});
            LocRun r = run(t, LocRefRec("ACHR", Z, 0x400, 0xC00, 0x900, {}));
            CHECK(r.r.ok && LocSet(r.out, 0x900, "ACPR") == (SS{Hx(X) + "/" + a + "/" + ng, Hx(Y) + "/" + a + "/" + ng, Hx(Z) + "/" + a + "/" + ng}));
            CHECK(LocSet(r.out, 0x900, "ACUN") == (SS{Hx(0xC00) + "/" + Hx(X) + "/" + l, Hx(0xC00) + "/" + Hx(Z) + "/" + l}));
            CHECK(LocEntries(r.out, 0x900, "ACSR").empty() && LocEntries(r.out, 0x900, "RCPR").empty());
            CHECK(SigsOf(r.out, 0x900) == "EDID ACPR ACUN FULL");
        }
        // c5: a vanilla reference that is in the list only through its cell is deleted: not tracked, no lists.
        CHECK(none(run(LocRefRec("REFR", 0xB01, 0x20, 0, 0, {}), Bytes{}).out));
        // c7 / c8: a unique actor deleted: RCPR, RCUN (the base NPC), RCSR; a second, plain one adds only to RCPR / RCSR.
        {
            LocRun r = run(LocRefRec("ACHR", 0xB00, 0x20, 0, 0, {}), Bytes{});
            CHECK(r.r.ok && LocSet(r.out, 0x900, "RCPR") == (SS{Hx(0xB00)}) && LocSet(r.out, 0x900, "RCUN") == (SS{Hx(0xC00)}) && LocSet(r.out, 0x900, "RCSR") == (SS{Hx(0xB00)}));
            CHECK(LocEntries(r.out, 0x900, "ACSR").empty() && LocEntries(r.out, 0x900, "ACPR").empty());
            LocRun r8 = run(Join({LocRefRec("ACHR", 0xB00, 0x20, 0, 0, {}), LocRefRec("ACHR", 0xB03, 0x20, 0, 0, {})}), Bytes{});
            CHECK(LocSet(r8.out, 0x900, "RCPR") == (SS{Hx(0xB00), Hx(0xB03)}) && LocSet(r8.out, 0x900, "RCUN") == (SS{Hx(0xC00)}) &&
                  LocSet(r8.out, 0x900, "RCSR") == (SS{Hx(0xB00), Hx(0xB03)}));
        }
        // c9: the XLRT taken off a vanilla reference: not tracked, no lists; it stays in the master's list, so it keeps XLRL.
        {
            LocRun r = run(LocRefRec("REFR", 0xB01, 0, 0x555, 0, {}), Bytes{});
            CHECK(r.r.ok && none(r.out) && BytesOf(r.out, 0xB01, "XLRL") == U32Bytes(0x900));  // still in the list through the master
        }
        // c10: the XLRT changed: the new pair is added, the old one stays.
        {
            LocRun r = run(LocRefRec("REFR", 0xB01, 0, 0x555, 0, {0xE01}), Bytes{});
            CHECK(r.r.ok && LocSet(r.out, 0x900, "ACSR") == (SS{Hx(0xE01) + "/" + Hx(0xB01) + "/" + a + "/" + ng}) && LocEntries(r.out, 0x900, "RCSR").empty());
        }
        // c11: the actor's own XLCN removed (its cell still has the location, it still has XLRT): RCPR, RCUN, no RCSR.
        {
            LocRun r = run(LocRefRec("ACHR", 0xB00, 0, 0xC00, 0, {0xE00}), Bytes{});
            CHECK(r.r.ok && LocSet(r.out, 0x900, "RCPR") == (SS{Hx(0xB00)}) && LocSet(r.out, 0x900, "RCUN") == (SS{Hx(0xC00)}));
            CHECK(LocEntries(r.out, 0x900, "RCSR").empty() && LocEntries(r.out, 0x900, "ACSR").empty() && LocEntries(r.out, 0x900, "LCPR").empty());
        }
        // c12: its XLCN changed to a location of this plugin: the same, and the new location lists it.
        {
            const uint32_t NL = 0x01000820;
            LocRun r = run(LocRefRec("ACHR", 0xB00, 0, 0xC00, NL, {0xE00}), Bytes{}, LocLctn(NL, Bytes{}, "New"));
            CHECK(r.r.ok && LocSet(r.out, 0x900, "RCPR") == (SS{Hx(0xB00)}) && LocSet(r.out, 0x900, "RCUN") == (SS{Hx(0xC00)}) && LocEntries(r.out, 0x900, "RCSR").empty());
            CHECK(LocSet(r.out, NL, "LCPR") == (SS{Hx(0xB00) + "/" + a + "/" + ng}) && LocSet(r.out, NL, "LCUN") == (SS{Hx(0xC00) + "/" + Hx(0xB00) + "/" + l}));
            // The reference is in the cell of location 900 and has XLRT: it is in 900's reference type list, not the new one's.
            CHECK(LocEntries(r.out, NL, "LCSR").empty());
            CHECK(BytesOf(r.out, 0xB00, "XLRL") == U32Bytes(0x900));
        }
        // Without the masters' files an override is refused and nothing changes.
        {
            Bytes in = LocOverridePlugin(1, LocRefRec("REFR", 0xB01, 0, 0x555, 0, {0xE00}), Bytes{});
            Fixture f(in);
            OpResult r = f.ed->Apply(Op(R"({"op":"regenerate-locations"})"));
            CHECK(!r.ok && r.code == "needs_data" && Same(f.Out(), in));
        }
        // A master after the defining one: its ACxx / RCxx are part of what the masters leave (RCPR B03, ACSR, ACEP), so
        // this plugin writes them against the defining master's own lists, as the Creation Kit does.
        {
            Bytes in = LocOverridePlugin(2, LocRefRec("REFR", 0xB01, 0, 0x555, 0, {0xE00}), Bytes{});
            LocRun r = LocApply(in, temp);
            CHECK(r.r.ok && LocSet(r.out, 0x900, "ACSR") == (SS{Hx(0xE01) + "/" + Hx(0xB02) + "/" + a + "/" + ng}));
            // B02 has an enable parent (its XESP): it comes into the reference type list through Update.esm, so its ACEP entry too.
            CHECK(LocSet(r.out, 0x900, "ACEP") == (SS{Hx(0xB02) + "/" + Hx(0xB00) + "/" + Hx(1)}) && LocSet(r.out, 0x900, "RCPR") == (SS{Hx(0xB03)}));
            CHECK(LocEntries(r.out, 0x900, "ACPR").empty() && LocEntries(r.out, 0x900, "RCSR").empty());
            LocRun again = LocApply(r.out, temp);
            CHECK(again.r.ok && Same(again.out, r.out));
        }
    }

    // --- review findings -------------------------------------------------------------------------------------------
    {
        const std::string a = Hx(0xA00);
        const uint32_t NL = 0x01000800, C1 = 0x01000810, C2 = 0x01000830;
        // H1: an overridden master reference (own XLCN is the location) moved to another cell: ACPR for the new place, and no
        // RCPR for it (the removal would drop the new entry too).
        {
            Bytes lctn = Group(Label("LCTN"), 0, LocLctn(0x900, Bytes{}));
            Bytes cell = Group(Label("CELL"), 0, LocInterior(C2, LocCellRec(C2, 0, true), Bytes{}, LocRefRec("REFR", 0xB02, 0, 0x555, 0x900, {})));
            LocRun r = LocApply(Join({LocTes4(1), lctn, cell}), temp);
            CHECK(r.r.ok && LocSet(r.out, 0x900, "ACPR") == (SS{Hx(0xB02) + "/" + Hx(C2) + "/" + ng}));
            CHECK(LocEntries(r.out, 0x900, "RCPR").empty());
        }
        // H2: a location no master holds (a FormID the plugin takes): left as it is, with a warning, and its references keep XLRL.
        {
            const uint32_t X = 0x00000999;
            Bytes stale = Sub("LCPR", LocWords({0xB00, 0xA00, NG}));
            Bytes ref = Rec("REFR", 0, 0x01000850, Join({Sub("NAME", U32Bytes(0x555)), Sub("XLRT", U32Bytes(0xE00)), Sub("XLRL", U32Bytes(X)), Sub("DATA", Bytes(24, 0))}));
            Bytes cell = Group(Label("CELL"), 0, LocInterior(0xA00, LocCellRec(0xA00, X, true), Bytes{}, ref));
            Bytes in = Join({LocTes4(1), Group(Label("LCTN"), 0, LocLctn(X, stale)), cell});
            LocRun r = LocApply(in, temp);
            CHECK(r.r.ok && HasText(r.r.warnings, "defined in no master's file"));
            CHECK(SigsOf(r.out, X) == "EDID LCPR FULL" && BytesOf(r.out, X, "LCPR") == BytesOf(in, X, "LCPR"));
            CHECK(BytesOf(r.out, 0x01000850, "XLRL") == U32Bytes(X));
        }
        // M2: no location in the plugin: nothing to do, and the masters are not needed.
        {
            const uint32_t NL3 = 0x01000A00;
            Bytes persM = LocRefRec("REFR", 0x01000A10, 0x400, 0x555, NL3, {0xE00}, 50, 50);
            Bytes worldM = Group(Label("WRLD"), 0, Join({Rec("WRLD", 0, 0xD00, Sub("EDID", Str("W"))), Group(0xD00, 1, Join({LocCellRec(0xD02, 0, true), LocKids(0xD02, persM, Bytes{})}))}));
            Bytes in = Join({LocTes4(1), worldM});
            Fixture f(in);
            OpResult r = f.ed->Apply(Op(R"({"op":"regenerate-locations"})"));
            CHECK(r.ok && r.counts["locations"] == 0 && Same(f.Out(), in));
            // A location of the plugin whose references have neither XLCN nor XLRT: the masters are not asked either.
            Bytes persN = LocRefRec("REFR", 0x01000A10, 0x400, 0x555, 0, {}, 50, 50);
            Bytes worldN = Group(Label("WRLD"), 0, Join({Rec("WRLD", 0, 0xD00, Sub("EDID", Str("W"))), Group(0xD00, 1, Join({LocCellRec(0xD02, 0, true), LocKids(0xD02, persN, Bytes{})}))}));
            Bytes in2 = Join({LocTes4(1), Group(Label("LCTN"), 0, LocLctn(NL, Bytes{})), worldN});
            Fixture g(in2);
            OpResult r2 = g.ed->Apply(Op(R"({"op":"regenerate-locations"})"));
            CHECK(r2.ok && Same(g.Out(), in2));
        }
        // M3: two later masters give one reference an entry each: the last one is the one that counts.
        {
            Bytes in = Join({LocTes4(3), Group(Label("LCTN"), 0, LocLctn(0x901, Bytes{}, "ML2"))});
            LocRun r = LocApply(in, temp);
            CHECK(r.r.ok && LocSet(r.out, 0x901, "ACPR") == (SS{Hx(0xB00) + "/" + a + "/" + Hx(0x00020002)}) && LocEntries(r.out, 0x901, "RCPR").empty());
        }
        // L1: a reference in the reference type lists of two locations takes the one of its cell.
        {
            LocRun r = LocApply(LocOverridePlugin(1, LocRefRec("REFR", 0xB01, 0, 0x555, 0, {0xE00}), Bytes{}, LocLctn(0x901, Bytes{}, "ML2")), temp);
            CHECK(r.r.ok && BytesOf(r.out, 0xB01, "XLRL") == U32Bytes(0x900) && !HasText(r.r.warnings, "reference type lists of"));
        }
        // L2: the references of a deleted cell are not listed.
        {
            Bytes cells = Group(Label("CELL"), 0, Join({LocInterior(C1, LocCellRec(C1, NL, true), Bytes{}, LocRefRec("REFR", 0x01000820, 0, 0x555, NL, {0xE00})),
                                                        LocInterior(C2, Rec("CELL", 0x20, C2, Bytes{}), Bytes{}, LocRefRec("REFR", 0x01000821, 0, 0x555, NL, {0xE00}))}));
            LocRun r = LocApply(Join({LocTes4(1), Group(Label("LCTN"), 0, LocLctn(NL, Bytes{})), cells}), temp);
            CHECK(r.r.ok && LocSet(r.out, NL, "LCPR") == (SS{Hx(0x01000820) + "/" + Hx(C1) + "/" + ng}));
            CHECK(LocEntries(r.out, NL, "LCSR").size() == 1 && BytesOf(r.out, 0x01000821, "XLRL").empty());
        }
        // L3: a grid the two int16 of an entry cannot hold is not listed.
        {
            const uint32_t W = 0x01000900;
            Bytes world = Group(Label("WRLD"), 0, Join({Rec("WRLD", 0, W, Sub("EDID", Str("OwnW"))),
                                                         Group(W, 1, Join({LocCellRec(0x01000901, 0, true), Group(0, 4, Group(0, 5, Join({LocCellRec(0x01000902, NL, false, 40000, 0), LocCellRec(0x01000903, NL, false, 3, -2)})))}))}));
            LocRun r = LocApply(Join({LocTes4(1), Group(Label("LCTN"), 0, LocLctn(NL, Bytes{})), world}), temp);
            CHECK(r.r.ok && LocSet(r.out, NL, "LCEC") == (SS{Hx(W) + "/" + Hx(0x0003FFFE)}));
        }
        // L4: a list whose size is not a whole number of entries is rewritten, even when its whole entries are the right ones.
        {
            Bytes right = LocWords({0x01000820, C1, NG});
            Bytes lists = Sub("LCPR", Join({right, Bytes{1, 2}}));
            Bytes cells = Group(Label("CELL"), 0, LocInterior(C1, LocCellRec(C1, NL, true), Bytes{}, LocRefRec("REFR", 0x01000820, 0, 0x555, NL, {})));
            LocRun r = LocApply(Join({LocTes4(1), Group(Label("LCTN"), 0, LocLctn(NL, lists)), cells}), temp);
            CHECK(r.r.ok && BytesOf(r.out, NL, "LCPR") == right);
        }
        // L5: a master cell that will not inflate is an error, not "no cell there".
        {
            auto bad = TestTemp() / L"regen_loc_bad";
            std::filesystem::create_directories(bad);
            WriteBytes(bad / L"Skyrim.esm", PluginWith({}, Group(Label("WRLD"), 0, Join({WorldRec(0xD00), Group(0xD00, 1, ExtCellRec(0, 0, BadRec("CELL", 0xD01)))})), 1));
            Bytes persM = LocRefRec("REFR", 0x01000A10, 0x400, 0x555, NL, {}, 50, 50);
            Bytes worldM = Group(Label("WRLD"), 0, Join({Rec("WRLD", 0, 0xD00, Sub("EDID", Str("W"))), Group(0xD00, 1, Join({LocCellRec(0xD02, 0, true), LocKids(0xD02, persM, Bytes{})}))}));
            Bytes in = Join({LocTes4(1), Group(Label("LCTN"), 0, LocLctn(NL, Bytes{})), worldM});
            Fixture f(in);
            f.ed->SetDataFolder(bad.wstring());
            OpResult r = f.ed->Apply(Op(R"({"op":"regenerate-locations"})"));
            CHECK(!r.ok && r.code == "opaque_record" && Same(f.Out(), in));
            std::filesystem::remove_all(bad);
        }
            }

    // --- the Creation Kit's rules for LCID / LCEP / several XLRT / a master cell given a location ------------------------
    {
        const uint32_t NL = 0x01000800, C1 = 0x01000810, P = 0x01000830;
        const std::string c1 = Hx(C1);
        auto sorted = [](std::vector<std::string> v) {
            std::sort(v.begin(), v.end());
            return v;
        };
        // A new location: every list entry of an Initially Disabled reference without XESP is an LCID entry; every list
        // entry of a reference with XESP is an LCEP entry {ref, parent, flag byte} (unused bytes zero); a reference with
        // several XLRT keeps the last one.
        {
            Bytes refs = Join({LocRefRec("REFR", 0x01000820, 0x800, 0x555, NL, {}),                                   // LCPR, LCID
                               LocRefRec("REFR", 0x01000821, 0x800, 0x555, NL, {0xE00}),                               // LCPR, LCSR: LCID twice
                               LocRefRec("REFR", 0x01000822, 0, 0x555, NL, {0xE00}, 0, 0, P, 1),                       // LCPR, LCSR: LCEP twice
                               LocRefRec("REFR", 0x01000823, 0x800, 0x555, NL, {}, 0, 0, P, 0),                        // disabled with XESP: LCEP only
                               LocRefRec("ACHR", 0x01000824, 0x800, 0xC00, NL, {0xE01}),                               // unique: LCPR, LCUN, LCSR: LCID x3
                               LocRefRec("REFR", 0x01000825, 0, 0x555, 0, {0xE00, 0xE01}),                             // two XLRT: the last
                               LocRefRec("REFR", 0x01000826, 0x800, 0x555, 0, {})});                                   // in no list: nowhere
            Bytes cells = Group(Label("CELL"), 0, LocInterior(C1, LocCellRec(C1, NL, true), Bytes{}, refs));
            Bytes stale = Sub("LCEP", LocWords({0x01000899, P, 0xFFFFFF00}));
            Bytes in = Join({LocTes4(1), Group(Label("LCTN"), 0, LocLctn(NL, stale)), cells});
            LocRun r = LocApply(in, temp);
            CHECK(r.r.ok);
            const std::string id = Hx(0x01000820), id1 = Hx(0x01000821), id4 = Hx(0x01000824);
            CHECK(sorted(LocEntries(r.out, NL, "LCID")) == sorted({id, id1, id1, id4, id4, id4}));
            const std::string p = Hx(P);
            CHECK(sorted(LocEntries(r.out, NL, "LCEP")) ==
                  sorted({Hx(0x01000822) + "/" + p + "/" + Hx(1), Hx(0x01000822) + "/" + p + "/" + Hx(1), Hx(0x01000823) + "/" + p + "/" + Hx(0)}));
            CHECK(LocSet(r.out, NL, "LCSR") == (SS{Hx(0xE00) + "/" + id1 + "/" + c1 + "/" + ng, Hx(0xE00) + "/" + Hx(0x01000822) + "/" + c1 + "/" + ng,
                                                    Hx(0xE01) + "/" + id4 + "/" + c1 + "/" + ng, Hx(0xE01) + "/" + Hx(0x01000825) + "/" + c1 + "/" + ng}));
            CHECK(LocEntries(r.out, NL, "LCPR").size() == 5 && LocEntries(r.out, NL, "LCUN").size() == 1);
            // The reference with two XLRT is written back with the last one, and has XLRL.
            int n = 0;
            for (const auto& sub : SubsOf(r.out, 0x01000825)) n += sub.first == "XLRT";
            CHECK(n == 1 && BytesOf(r.out, 0x01000825, "XLRT") == U32Bytes(0xE01) && BytesOf(r.out, 0x01000825, "XLRL") == U32Bytes(NL));
            CHECK(r.r.counts["xlrt_cut"] == 1);
            LocRun again = LocApply(r.out, temp);
            CHECK(again.r.ok && Same(again.out, r.out));
        }
        // An override: what the plugin adds is an ACID / ACEP entry per added list entry; RCID never.
        {
            const uint32_t X = 0x01000810, Y = 0x01000811, Z = 0x01000812;
            Bytes t = Join({LocRefRec("REFR", X, 0x800, 0x555, 0x900, {}), LocRefRec("REFR", Y, 0, 0x555, 0, {0xE01, 0xE02}, 0, 0, 0xB00, 0),
                            LocRefRec("REFR", Z, 0x800, 0x555, 0x900, {}, 0, 0, 0xB00, 1)});
            LocRun r = LocApply(LocOverridePlugin(1, t, Bytes{}), temp);
            const std::string a = Hx(0xA00);
            CHECK(r.r.ok && LocSet(r.out, 0x900, "ACPR") == (SS{Hx(X) + "/" + a + "/" + ng, Hx(Z) + "/" + a + "/" + ng}));
            CHECK(LocSet(r.out, 0x900, "ACSR") == (SS{Hx(0xE02) + "/" + Hx(Y) + "/" + a + "/" + ng}));
            CHECK(LocSet(r.out, 0x900, "ACID") == (SS{Hx(X)}) && LocEntries(r.out, 0x900, "RCID").empty());
            CHECK(sorted(LocEntries(r.out, 0x900, "ACEP")) == sorted({Hx(Y) + "/" + Hx(0xB00) + "/" + Hx(0), Hx(Z) + "/" + Hx(0xB00) + "/" + Hx(1)}));
            CHECK(r.r.counts["xlrt_cut"] == 1);
            LocRun again = LocApply(r.out, temp);
            CHECK(again.r.ok && Same(again.out, r.out));
        }
        // A parent location gets nothing from its child: the child's references are in the child's lists only.
        {
            Bytes lctns = Group(Label("LCTN"), 0, Join({LocLctn(0x01000800, Bytes{}, "Parent"), Rec("LCTN", 0, 0x01000801, Join({Sub("EDID", Str("Child")), Sub("PNAM", U32Bytes(0x01000800))}))}));
            Bytes cells = Group(Label("CELL"), 0, LocInterior(C1, LocCellRec(C1, 0x01000801, true), Bytes{}, Join({LocRefRec("REFR", 0x01000820, 0, 0x555, 0x01000801, {}),
                                                                                                                 LocRefRec("REFR", 0x01000821, 0, 0x555, 0, {0xE00})})));
            LocRun r = LocApply(Join({LocTes4(1), lctns, cells}), temp);
            CHECK(r.r.ok && LocEntries(r.out, 0x01000800, "LCPR").empty() && LocEntries(r.out, 0x01000800, "LCSR").empty());
            CHECK(LocEntries(r.out, 0x01000801, "LCPR").size() == 1 && LocEntries(r.out, 0x01000801, "LCSR").size() == 1);
        }
        // A master's interior cell given a location of the plugin: the cell's master references with XLRT are in LCSR
        // (B00, B01, B03; B02 has an XLCN, not an XLRT), whether or not the plugin overrides them; none of them is written.
        {
            Bytes lctn = Group(Label("LCTN"), 0, LocLctn(NL, Bytes{}));
            Bytes cell = Group(Label("CELL"), 0, LocInterior(0xA00, LocCellRec(0xA00, NL, true), Bytes{}, Bytes{}));
            const std::string a = Hx(0xA00);
            LocRun r = LocApply(Join({LocTes4(1), lctn, cell}), temp);
            CHECK(r.r.ok && LocSet(r.out, NL, "LCSR") == (SS{Hx(0xE00) + "/" + Hx(0xB00) + "/" + a + "/" + ng, Hx(0xE00) + "/" + Hx(0xB01) + "/" + a + "/" + ng,
                                                              Hx(0xE00) + "/" + Hx(0xB03) + "/" + a + "/" + ng}));
            CHECK(LocEntries(r.out, NL, "LCPR").empty() && SubsOf(r.out, 0xB00).empty() && SubsOf(r.out, 0xB01).empty());
            LocRun again = LocApply(r.out, temp);
            CHECK(again.r.ok && Same(again.out, r.out));
            // One of them overridden unchanged: the same lists (and its XLRL).
            Bytes cell2 = Group(Label("CELL"), 0, LocInterior(0xA00, LocCellRec(0xA00, NL, true), Bytes{}, LocRefRec("ACHR", 0xB00, 0, 0xC00, 0x900, {0xE00})));
            LocRun o = LocApply(Join({LocTes4(1), lctn, cell2}), temp);
            CHECK(o.r.ok && LocSet(o.out, NL, "LCSR") == LocSet(r.out, NL, "LCSR") && BytesOf(o.out, 0xB00, "XLRL") == U32Bytes(NL));
            // The cell keeps the location it had: nothing is added for it.
            Bytes same = Group(Label("CELL"), 0, LocInterior(0xA00, LocCellRec(0xA00, 0x900, true), Bytes{}, Bytes{}));
            LocRun k = LocApply(Join({LocTes4(1), Group(Label("LCTN"), 0, LocLctn(0x900, Bytes{})), same}), temp);
            CHECK(k.r.ok && LocEntries(k.out, 0x900, "ACSR").empty());
        }
        // A master's exterior cell given a location: its temporary references, the world's persistent references that lie in
        // the cell (D11; D12 is in the next cell) and the cell in LCEC.
        {
            Bytes lctn = Group(Label("LCTN"), 0, LocLctn(NL, Bytes{}));
            Bytes world = Group(Label("WRLD"), 0, Join({Rec("WRLD", 0, 0xD00, Sub("EDID", Str("W"))), Group(0xD00, 1, Group(0, 4, Group(0, 5, LocCellRec(0xD01, NL, false, 0, 0))))}));
            LocRun r = LocApply(Join({LocTes4(1), lctn, world}), temp);
            const std::string w = Hx(0xD00);
            CHECK(r.r.ok && LocSet(r.out, NL, "LCSR") == (SS{Hx(0xE00) + "/" + Hx(0xD11) + "/" + w + "/" + Hx(0)}));
            CHECK(LocSet(r.out, NL, "LCEC") == (SS{w + "/" + Hx(0)}));
            LocRun again = LocApply(r.out, temp);
            CHECK(again.r.ok && Same(again.out, r.out));
        }
        // A form run cuts several XLRT only on references whose cell has that location (they feed its LCSR), not on one that
        // merely has it as XLCN; a run over every location cuts both.
        {
            Bytes lctn = Group(Label("LCTN"), 0, LocLctn(NL, Bytes{}));
            Bytes cells = Group(Label("CELL"), 0, Join({LocInterior(C1, LocCellRec(C1, NL, true), Bytes{}, LocRefRec("REFR", 0x01000825, 0, 0x555, 0, {0xE00, 0xE01})),
                                                         LocInterior(0x01000811, LocCellRec(0x01000811, 0, true), Bytes{}, LocRefRec("REFR", 0x01000826, 0, 0x555, NL, {0xE00, 0xE01}))}));
            Bytes in = Join({LocTes4(1), lctn, cells});
            auto xlrts = [](const Bytes& out, uint32_t id) {
                int n = 0;
                for (const auto& sub : SubsOf(out, id)) n += sub.first == "XLRT";
                return n;
            };
            LocRun one = LocApply(in, temp, R"({"op":"regenerate-locations","form":"Test.esp:000800"})");
            CHECK(one.r.ok && xlrts(one.out, 0x01000825) == 1 && xlrts(one.out, 0x01000826) == 2 && one.r.counts["xlrt_cut"] == 1);
            LocRun all = LocApply(in, temp);
            CHECK(all.r.ok && xlrts(all.out, 0x01000825) == 1 && xlrts(all.out, 0x01000826) == 1 && all.r.counts["xlrt_cut"] == 2);
        }
    }
    // A master reference a later master moved to another cell is not listed from the earlier master's copy of the old cell;
    // one a later master moved into the cell is.
    {
        auto dir = TestTemp() / L"skqeedit_tests_regenloc2";
        std::filesystem::create_directories(dir);
        auto stub = [](int idx) {
            Bytes h = Sub("HEDR", Hedr(1.71f, 1, 0x900));
            if (idx) h = Join({h, Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0))});
            return h;
        };
        Bytes sky = Group(Label("CELL"), 0, Join({LocInterior(0xA00, LocCellRec(0xA00, 0, true), Bytes{}, Join({LocRefRec("REFR", 0xB00, 0, 0x555, 0, {0xE00}), LocRefRec("REFR", 0xB03, 0, 0x555, 0, {0xE00})})),
                                                    LocInterior(0xA20, LocCellRec(0xA20, 0, true), Bytes{}, LocRefRec("REFR", 0xB04, 0, 0x555, 0, {0xE00}))}));
        LocWriteTo(dir / L"Skyrim.esm", Join({Rec("TES4", 1, 0, stub(0)), sky}));
        LocWriteTo(dir / L"Update.esm", Join({Rec("TES4", 1, 0, stub(1))}));
        // Dawnguard: B04 into A00, B03 out to its own new cell.
        Bytes dg = Group(Label("CELL"), 0, Join({LocInterior(0xA00, LocCellRec(0xA00, 0, true), Bytes{}, LocRefRec("REFR", 0xB04, 0, 0x555, 0, {0xE00})),
                                                  LocInterior(0x01000A10, LocCellRec(0x01000A10, 0, true), Bytes{}, LocRefRec("REFR", 0xB03, 0, 0x555, 0, {0xE00}))}));
        LocWriteTo(dir / L"Dawnguard.esm", Join({Rec("TES4", 1, 0, stub(1)), dg}));
        Bytes lctn = Group(Label("LCTN"), 0, LocLctn(0x03000800, Bytes{}));
        Bytes cell = Group(Label("CELL"), 0, LocInterior(0xA00, LocCellRec(0xA00, 0x03000800, true), Bytes{}, Bytes{}));
        LocRun r = LocApply(Join({LocTes4(3), lctn, cell}), dir);
        const std::string a = Hx(0xA00);
        CHECK(r.r.ok && LocSet(r.out, 0x03000800, "LCSR") == (SS{Hx(0xE00) + "/" + Hx(0xB00) + "/" + a + "/" + ng, Hx(0xE00) + "/" + Hx(0xB04) + "/" + a + "/" + ng}));
        std::filesystem::remove_all(dir);
    }
    std::filesystem::remove_all(temp);
}
#include "test_decisions.inc"
#include "test_journal.inc"
#include "test_journal3.inc"
#include "test_journal2.inc"
#include "test_rename.inc"
#include "test_count_width.inc"
#include "test_check_assets.inc"
#include "test_esmify.inc"

}  // namespace

int TestsMain(int argc, wchar_t** argv) {
    skqe::platform::InitTextLocale();
    setvbuf(stdout, nullptr, _IONBF, 0);  // a crash in a test must not lose the lines before it
    std::wstring folder = (argc > 1 ? std::wstring(argv[1]) : std::wstring(L".")) + skqe::platform::kSep;
    g_testDataDir = folder;
    if (!MakeTestTemp()) {
        printf("cannot make a temporary folder for the tests\n");
        return 2;
    }
    // The tests never see the user's own %LOCALAPPDATA% (the game's plugins.txt that eslify falls back to, skqe's settings
    // and history): an empty folder of the temp folder stands in for it, for this process and every tool it starts.
    {
        g_realLocalAppData = skqe::platform::LocalAppDataDir();
        const auto local = TestTemp() / L"localappdata";
        std::error_code lec;
        std::filesystem::create_directories(local, lec);
        PutEnvW(L"LOCALAPPDATA", local.wstring().c_str());
        PutEnvW(L"XDG_DATA_HOME", local.wstring().c_str());  // (Linux: where the per-user data lives)
        // ... nor a journal the user's shell names: no test writes into a real journal
        PutEnvW(L"SKQE_W_JOURNAL", nullptr);
        PutEnvW(L"SKQE_W_JOURNAL_RECORDS", nullptr);
    }
    std::string text, err;
    {
        std::ifstream f(skqe::platform::FsPath(folder + L"patterns.json"), std::ios::binary);
        text.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    }
    if (!g_catalog.Load(text, &err)) {
        printf("patterns.json: %s\n", err.c_str());
        return 2;
    }
    if (!LoadEditData(folder, &g_catalog, &g_data, &err)) {
        printf("%s\n", err.c_str());
        return 2;
    }
    if (GetEnvW(L"SKQE_ONLY_ESLIFY4")) {
        // Run just the eslify run tests (a quick loop while working on them).
        RunEslify4Tests();
        RemoveTestTemp();
        printf("%d passed, %d failed, %d skipped\n", g_passed, g_failed, g_skipped);
        return g_failed ? 1 : 0;
    }
    if (GetEnvW(L"SKQE_ONLY_ESMIFY")) {
        esmify_tests::RunEsmifyTests();
        RemoveTestTemp();
        printf("%d passed, %d failed, %d skipped\n", g_passed, g_failed, g_skipped);
        return g_failed ? 1 : 0;
    }
    if (GetEnvW(L"SKQE_ONLY_JOURNAL")) {
        // Run just the journal tests (a quick loop while working on them).
        RunJournalTests();
        RunRenameTests();
        RemoveTestTemp();
        printf("%d passed, %d failed, %d skipped\n", g_passed, g_failed, g_skipped);
        return g_failed ? 1 : 0;
    }
    if (GetEnvW(L"SKQE_ONLY_NIF")) {
        // Run just the NIF library tests (a quick loop while working on them).
        nif_tests::RunNifTests();
        RemoveTestTemp();
        printf("%d passed, %d failed, %d skipped\n", g_passed, g_failed, g_skipped);
        return g_failed ? 1 : 0;
    }
    if (GetEnvW(L"SKQE_ONLY_ESLIFY5")) {
        // Run just the files-outside-the-plugins tests (a quick loop while working on them).
        TestEslifyFiles();
        RemoveTestTemp();
        printf("%d passed, %d failed, %d skipped\n", g_passed, g_failed, g_skipped);
        return g_failed ? 1 : 0;
    }
    if (GetEnvW(L"SKQE_ONLY_ESLIFY6")) {
        TestEslifyRunOutside();
        RemoveTestTemp();
        printf("%d passed, %d failed, %d skipped\n", g_passed, g_failed, g_skipped);
        return g_failed ? 1 : 0;
    }
    if (GetEnvW(L"SKQE_ONLY_GUARDS")) {
        TestGuards();
        RemoveTestTemp();
        printf("%d passed, %d failed, %d skipped\n", g_passed, g_failed, g_skipped);
        return g_failed ? 1 : 0;
    }
    if (GetEnvW(L"SKQE_ONLY_ESLIFY8")) {
        TestEslifyFixes();
        TestEslifySeq();
        TestPathSeparators();
        TestGuards();
        TestEslifyScanPatch();
        RemoveTestTemp();
        printf("%d passed, %d failed, %d skipped\n", g_passed, g_failed, g_skipped);
        return g_failed ? 1 : 0;
    }
    if (GetEnvW(L"SKQE_ONLY_NAVNVPP")) {
        navnvpp_tests::RunNavNvppTests();
        RemoveTestTemp();
        printf("%d passed, %d failed, %d skipped\n", g_passed, g_failed, g_skipped);
        return g_failed ? 1 : 0;
    }
    if (GetEnvW(L"SKQE_ONLY_NAVINT")) {
        // Run just the navmesh integrity tests (a quick loop while working on them).
        navint_tests::RunNavIntegrityTests();
        navscan_tests::RunNavScanTests();
        RemoveTestTemp();
        printf("%d passed, %d failed, %d skipped\n", g_passed, g_failed, g_skipped);
        return g_failed ? 1 : 0;
    }
    if (GetEnvW(L"SKQE_ONLY_PROFILE")) {
        // Run just the mod profile tests (a quick loop while working on them).
        profile_tests::RunProfileTests();
        RemoveTestTemp();
        printf("%d passed, %d failed, %d skipped\n", g_passed, g_failed, g_skipped);
        return g_failed ? 1 : 0;
    }
    if (GetEnvW(L"SKQE_ONLY_CKREGEN")) {
        // Run just the regenerated-data tests (seq, regenerate): a quick loop while working on them.
        RunCkRegenTests();
        RemoveTestTemp();
        printf("%d passed, %d failed, %d skipped\n", g_passed, g_failed, g_skipped);
        return g_failed ? 1 : 0;
    }
    if (GetEnvW(L"SKQE_ONLY_DECISIONS")) {
        // Run just the patch decision tests (a quick loop while working on them).
        decisions_tests::RunDecisionTests();
        RemoveTestTemp();
        printf("%d passed, %d failed, %d skipped\n", g_passed, g_failed, g_skipped);
        return g_failed ? 1 : 0;
    }
    if (GetEnvW(L"SKQE_ONLY_DOORMARK")) {
        // Run just the door marker tests (a quick loop while working on them).
        navmark_tests::RunDoorMarkerTests();
        RemoveTestTemp();
        printf("%d passed, %d failed, %d skipped\n", g_passed, g_failed, g_skipped);
        return g_failed ? 1 : 0;
    }
    if (GetEnvW(L"SKQE_ONLY_CHECK_ASSETS")) {
        RunCheckAssetsTests();
        RemoveTestTemp();
        printf("%d passed, %d failed, %d skipped\n", g_passed, g_failed, g_skipped);
        return g_failed ? 1 : 0;
    }
    if (GetEnvW(L"SKQE_ONLY_CW")) {
        // Just the count-width tests (a quick loop while working on them).
        RunCountWidthTests();
        RemoveTestTemp();
        printf("%d passed, %d failed, %d skipped\n", g_passed, g_failed, g_skipped);
        return g_failed ? 1 : 0;
    }
    if (GetEnvW(L"SKQE_ONLY_CRASH")) {
        // Just the crash-rule tests (a quick loop while working on them).
        RunCrashRuleTests();
        RunEcznTests();
        RemoveTestTemp();
        printf("%d passed, %d failed, %d skipped\n", g_passed, g_failed, g_skipped);
        return g_failed ? 1 : 0;
    }
    if (GetEnvW(L"SKQE_ONLY_COUNTS")) {
        // Run just the count and condition tests (a quick loop while working on them).
        RunVmadCtdaTests();
        RunCountTests();
        navgeom_tests::RunNavGeometryTests();
        RemoveTestTemp();
        printf("%d passed, %d failed, %d skipped\n", g_passed, g_failed, g_skipped);
        return g_failed ? 1 : 0;
    }
    if (GetEnvW(L"SKQE_ONLY_MENU")) {
        // Just the edit menu tests (a quick loop while working on them).
        RunEditMenuTests();
        RunEditMenu2Tests();
        RunEditMenu3Tests();
        RemoveTestTemp();
        printf("%d passed, %d failed, %d skipped\n", g_passed, g_failed, g_skipped);
        return g_failed ? 1 : 0;
    }
    if (GetEnvW(L"SKQE_ONLY_INTEG")) {
        // Just the integration 7, 8 and 8b tests and the localized copy test (a quick loop while working on them).
        RunIntegration7Tests();
        RunIntegration8Tests();
        RunIntegration8bTests();
        TestCopiesIntoLocalizedOneWay();
        RemoveTestTemp();
        printf("%d passed, %d failed, %d skipped\n", g_passed, g_failed, g_skipped);
        return g_failed ? 1 : 0;
    }
    if (GetEnvW(L"SKQE_ONLY_NAVPRIMS")) {
        navprims_tests::RunNavPrimsTests();
        RemoveTestTemp();
        printf("%d passed, %d failed, %d skipped\n", g_passed, g_failed, g_skipped);
        return g_failed ? 1 : 0;
    }
    if (GetEnvW(L"SKQE_ONLY_NAVFINALIZE")) {
        // Run just the finalize-navmesh tests (a quick loop while working on them).
        navfin_tests::RunNavFinalizeTests();
        navops_tests::RunNavOpsTests();
        navprims_tests::RunNavPrimsTests();
        RemoveTestTemp();
        printf("%d passed, %d failed, %d skipped\n", g_passed, g_failed, g_skipped);
        return g_failed ? 1 : 0;
    }
    TestRoundTrip();
    TestSyncThenRebuild(folder + L"patterns.json");
    TestDamaged();
    TestBodyParser();
    TestSetValue();
    TestSetIsMinimal();
    TestSetSeveralValues();
    TestNoOpAndRefusals();
    TestAddRemoveSub();
    TestAddRecord();
    TestHedrRules();
    TestAddMaster();
    TestMasterOrder();
    TestCleanMasters();
    TestApplyMap();
    TestApplyMapRules();
    TestApplyMapCli();
    TestEslFixes2();
    TestEslFixes2Cli();
    TestRenumber();
    TestDependentsCli();
    TestCompactLight();
    TestEslifyRange();
    TestEslifyEslFlag();
    TestEslifyDependentsCli();
    TestEslifyNextObjectId();
    TestEslifyDanglingAndInjected();
    TestEslifyLows();
    TestEslifyRound3();
    TestEslifyFallbackDependents();
    TestEslifyForceScope();
    if (GetEnvW(L"SKQE_ONLY_ESLIFY3")) {
        // Run just the review-round tests (a quick loop while fixing them).
        TestEslifyMapRows();
        TestEslifyReviewPlan();
        TestEslifyReview();
        printf("%d passed, %d failed, %d skipped\n", g_passed, g_failed, g_skipped);
        return g_failed ? 1 : 0;
    }
    TestEslifyMapText();
    TestEslifyStamp();
    TestEslifyStops();
    TestEslifyPlanAndVerify();
    TestEslifyMapRows();
    TestEslifyReviewPlan();
    TestEslifyReview();
    esmify_tests::RunEsmifyTests();
    RunEslify4Tests();
    TestEslifyCheckHeaders();
    TestEslifyFiles();
    TestEslifyRunOutside();
    TestEslifyFixes();
    TestEslifySeq();
    TestPathSeparators();
    TestGuards();
    TestEslifyScanPatch();
    TestCellBlocks();
    TestSortMasters();
    TestCopyAsOverride();
    TestCopyConvertsText();
    TestDelete();
    TestDuplicate();
    TestCopyAsNew();
    TestChangeFormId();
    TestRemoveOverride();
    TestRemoveOverrideOwnChildren();
    TestNewBlockOrder();
    TestComposedMap();
    TestMapBeforePlugin();
    TestNeverOverAForeignFile();
    TestCompressedEdit();
    TestLocalized();
    TestStringFiles();
    TestStringsCli();
    TestLocalizedEdit();
    TestLocalizedDamage();
    TestCopyIntoLocalized();
    TestLocalizeDelocalize();
    TestLocalizeIds();
    TestCopiesIntoLocalizedOneWay();
    TestMapAndTablesStaged();
    TestDependency();
    TestEncodeRoundTrip();
    TestRebuildEncode();
    TestSaveGuards();
    TestBoolIsNoNumber();
    TestPerkCount();
    TestMgefCounterEffects();
    TestCountOverflow();
    TestStoryNodeCount();
    TestEffectTakesItsConditions();
    TestItemsOfSeveralSubrecords();
    TestGroupItemsRemoved();
    TestAddSubEmptyVmad();
    TestAddSubOccurrence();
    TestSetCountRefused();
    TestAddSubAtEndOfRun();
    TestIdleCount();
    TestAddItemRefusals();
    TestBlockOrder();
    TestPersistentRegroup();
    TestExteriorCells();
    TestAddRecordRefusals();
    TestEmptyEditorId();
    TestObjectIdExhaustion();
    TestDeletedCellIsPlain();
    TestDiffShowsVcBytes();
    TestAddSubWithoutValue();
    TestBoundValueSameLayout();
    TestSetFormIdChecks();
    TestEnumNames();
    TestColourComponent();
    TestOnamAchr();
    TestRebuildOnam();
    TestSetHeaderVersion();
    TestSetHeaderKeys();
    TestAddMasterRefusals();
    TestRemoveMaster();
    TestExteriorPersistentRegroup();
    TestExteriorBlockOrder();
    TestRegroupKeepsHeaderCount();
    TestPersistentCellPlacement();
    TestCellPlacementFields();
    TestPersistentFlagRules();
    TestPlacedFormIdTypes();
    TestOnamInEsl();
    TestMoveRef();
    TestNextIdHighByte();
    TestRecordOpsNextIdHighByte();
    TestOnamUnsorted();
    TestUpgradeHeader();
    TestUpgradeLayouts();
    TestUpgradeWorldAndWater();
    TestUpgradeValues();
    TestUpgradeFormIds();
    TestUpgradeUnusedBytes();
    TestUpgradeVmad();
    TestUpgradeDrops();
    TestUpgradeOnlyLe();
    TestUpgradeKeepsUnconverted();
    TestUpgradeQustNoMaster();
    TestUpgradeIndexFixEverywhere();
    TestUpgradeWithMasters();
    TestCheckFile();
    TestCheckRecords();
    TestCheckHeader();
    TestCheckOnam();
    TestCheckOnamGap();
    TestOnamOneRule();
    TestCheckLowRefByName();
    TestCheckLeNoHeaderStamp();
    TestCheckFixDefault();
    TestCheckMasterOrderSeverity();
    TestCheckMasters();
    TestCheckNextIdLight();
    TestCheckTopGroupLabel();
    TestCheckPartialFormTypes();
    TestCheckReferences();
    TestCheckReferencesInMasters();
    TestCheckLeveledCycles();
    TestCheckLeveledCyclesThroughMasters();
    TestCheckFixCodes();
    TestEditorIdOneRule();
    RunVmadCtdaTests();
    TestCleanMastersLowIds();
    TestBadHeader();
    TestMasterCircles();
    TestNextObjectIdFloor();
    TestApplyMapOnCompactedTarget();
    TestCheckDamageFindings();
    RunCleanTests();
    RunItems6Tests();
    RunIntegration7Tests();
    RunCatalogFormidTests();
    RunCatalogEngineTests();
    RunReview313Tests();
    RunCatalogEngineDataTests();
    RunIntegration8Tests();
    RunIntegration8bTests();
    RunReview317Tests();
    RunValidationTests();
    RunFlagNamesTests();
    RunWrongTypeTests();
    RunFieldModelTests();
    RunEditMenuTests();
    RunEditMenu2Tests();
    RunEditMenu3Tests();
    RunPositionRuleTests();
    RunPositionRule2Tests();
    RunPersistenceTests();
    RunPersistence330Tests();
    RunPositionRule3Tests();
    RunDuplicateNameTests();
    RunCycleTests();
    TestRegenerateLocations();
    navgeom_tests::RunNavGeometryTests();
    navfin_tests::RunNavFinalizeTests();
    navops_tests::RunNavOpsTests();
    navprims_tests::RunNavPrimsTests();
    navint_tests::RunNavIntegrityTests();
    navscan_tests::RunNavScanTests();
    navnvpp_tests::RunNavNvppTests();
    navmark_tests::RunDoorMarkerTests();
    profile_tests::RunProfileTests();
    decisions_tests::RunDecisionTests();
    nif_tests::RunNifTests();
    RunCkRegenTests();
    RunCountTests();
    RunCrashRuleTests();
    RunEcznTests();
    RunJournalTests();
    RunRenameTests();
    RunCountWidthTests();
    RunCheckAssetsTests();
    RemoveTestTemp();
    printf("%d passed, %d failed, %d skipped\n", g_passed, g_failed, g_skipped);
    return g_failed ? 1 : 0;
}

#ifdef _WIN32
int wmain(int argc, wchar_t** argv) { return TestsMain(argc, argv); }
#else
// Linux: the arguments are UTF-8; the tests take them wide, as on Windows.
int main(int argc, char** argv) {
    std::vector<std::wstring> args = skqe::platform::Arguments(argc, argv);
    std::vector<wchar_t*> wargv;
    for (auto& a : args) wargv.push_back(a.data());
    wargv.push_back(nullptr);
    return TestsMain(argc, wargv.data());
}
#endif
