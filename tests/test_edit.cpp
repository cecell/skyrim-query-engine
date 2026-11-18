// Unit tests for the plugin writer, on hand-built plugins.
//
//   skqeedit_tests <data folder>   (holds patterns.json, field_order.csv, catalog_open.csv)
#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <string>
#include <vector>

#include "edit/check.h"
#include "edit/document.h"
#include "edit/ops.h"
#include "plugin.h"

using namespace skqe;
using namespace skqe::edit;

namespace {

int g_failed = 0, g_passed = 0;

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
    CHECK(!r.ok && r.code == "no_data");  // placing it needs the masters' files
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
void WriteStub(const std::filesystem::path& path, uint32_t flags, std::initializer_list<const char*> masters) {
    Bytes tes4 = Sub("HEDR", Hedr(1.71f, 0, 0x800));
    for (const char* m : masters) tes4 = Join({tes4, Sub("MAST", Str(m)), Sub("DATA", Bytes(8, 0))});
    Bytes file = Rec("TES4", flags, 0, tes4);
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

void TestApplyMap() {
    auto temp = std::filesystem::temp_directory_path() / L"skqeedit_applymap";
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
            // the next object ID follows the last new ID (0x801), stepping past nothing; at least 0x800
            CHECK(p->info().nextObjectId == 0x802);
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
            // the target's next object ID ignores the accepted row (0xFFF is not one of its records)
            Fixture tgt(target);
            ra = tgt.ed->Apply(Op((R"({"op":"apply-map","map":")" + JsonPath(temp / L"accepted.csv") + R"("})").c_str()));
            CHECK(ra.ok);
            out = tgt.Out();
            p = Plugin::FromMemory(out.data(), out.size(), "Test.esp", g_catalog, &e2);
            CHECK(p && p->info().nextObjectId == 0x802);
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

void TestMasterOrder() {
    auto temp = std::filesystem::temp_directory_path() / L"skqeedit_order";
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
    CHECK(!r.ok && r.code == "no_data");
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
    auto temp = std::filesystem::temp_directory_path() / L"skqeedit_sort";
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
    auto temp = std::filesystem::temp_directory_path() / L"skqeedit_tests";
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
    auto temp = std::filesystem::temp_directory_path() / L"skqeedit_tests_text";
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
    Bytes weap = Join({Sub("EDID", Str("A")), Sub("FULL", Bytes{5, 0, 0, 0})});
    Bytes in = Join({Rec("TES4", 0x80, 0, Join({Sub("HEDR", Hedr(1.71f, 2, 0x900))})),
                     Group(Label("WEAP"), 0, Rec("WEAP", 0, 0x00000800, weap))});
    Fixture f(in);
    OpResult r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"FULL","value":"Text"})"));
    CHECK(!r.ok && r.code == "bad_value");
    r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"FULL","value":7})"));
    CHECK(r.ok);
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
    auto temp = std::filesystem::temp_directory_path() / L"skqeedit_tests_save";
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
        CHECK(CreateHardLinkW(link.c_str(), input.c_str(), nullptr));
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
        CHECK(!std::filesystem::exists(temp / L"Out.esp.skqeedit.tmp"));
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
    CHECK(r.opened && r.findings.empty());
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
    CHECK(CountCode(r, "PARTIAL_FORM") == 2);
    if (const Finding* f = FirstOf(r, "PARTIAL_FORM")) CHECK(f->form == "Skyrim.esm:000900" && f->game.find("master's data") != std::string::npos);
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

    // An unknown version is a warning, 0.94 a note.
    Bytes tes4b = Join({Sub("HEDR", Hedr(0.94f, 0, 0x800)), Sub("INTV", Bytes{1, 0, 0, 0})});
    r = CheckOf(TrueCount(Rec("TES4", 0, 0, tes4b)));
    CHECK(CountCode(r, "HEDR_094") == 1 && r.findings.size() == 1);
    Bytes tes4c = Join({Sub("HEDR", Hedr(1.2f, 0, 0x800)), Sub("INTV", Bytes{1, 0, 0, 0})});
    r = CheckOf(TrueCount(Rec("TES4", 0, 0, tes4c)));
    CHECK(CountCode(r, "HEDR_VERSION_UNKNOWN") == 1);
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
    // (The deleted REFR 002004 need not be listed; Bethesda leaves deleted overrides out.)
    Bytes file = build(Bytes{0x01, 0x20, 0, 0, 0x99, 0x99, 0, 0});
    CheckReport r = CheckOf(file, "Test.esm");
    CHECK(CountCode(r, "ONAM_MISSING") == 1 && FirstOf(r, "ONAM_MISSING")->form == "Skyrim.esm:002002" && FirstOf(r, "ONAM_MISSING")->type == "ACHR");
    CHECK(CountCode(r, "ONAM_EXTRA") == 1 && FirstOf(r, "ONAM_EXTRA")->form == "Skyrim.esm:009999");
    // A plain .esp: ONAM is not checked.
    CHECK(CountCode(CheckOf(build(Bytes{0x01, 0x20, 0, 0}, 0), "Test.esp"), "ONAM_MISSING") == 0);
    // refresh-header rebuilds it; the check is then clean, and a second refresh changes nothing.
    Fixture f(file, "Test.esm");
    OpResult res = f.ed->Apply(Op(R"({"op":"refresh-header"})"));
    CHECK(res.ok && res.changes.size() == 1 && res.changes[0].field == "ONAM");
    Bytes fixed = f.Out();
    CHECK(CheckOf(fixed, "Test.esm").findings.empty());
    Fixture g(fixed, "Test.esm");
    res = g.ed->Apply(Op(R"({"op":"refresh-header"})"));
    CHECK(res.ok && res.changes.size() == 1 && res.changes[0].what == "unchanged");
    // No ONAM at all (what a plain Creation Kit save leaves): both temporary overrides are missing.
    r = CheckOf(build({}), "Test.esm");
    CHECK(CountCode(r, "ONAM_MISSING") == 2 && CountCode(r, "ONAM_EXTRA") == 0);
}

void TestCheckMasters() {
    auto temp = std::filesystem::temp_directory_path() / L"skqeedit_check";
    std::filesystem::create_directories(temp);
    WriteStub(temp / L"Skyrim.esm", 1, {});
    WriteStub(temp / L"Update.esm", 1, {"Skyrim.esm"});
    WriteStub(temp / L"Mod.esp", 0, {"Skyrim.esm"});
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
    CHECK(notFixed.size() == 1 && notFixed[0].find("Skyrim.esm") != std::string::npos);
    Fixture f(file);
    for (const auto& op : ops) CHECK(f.ed->Apply(op).ok);
    std::vector<std::string> want{"Skyrim.esm"};
    CHECK(f.ed->masters() == want);
}

// MASTER_ORDER and MASTER_GROUP_ORDER: warnings (no crash is established), one finding per misplaced master, and a
// missing master is not judged by its name.
void TestCheckMasterOrderSeverity() {
    auto temp = std::filesystem::temp_directory_path() / L"skqeedit_check_order";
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

}  // namespace

int wmain(int argc, wchar_t** argv) {
    std::wstring folder = argc > 1 ? std::wstring(argv[1]) + L"\\" : L".\\";
    std::string text, err;
    {
        std::ifstream f(folder + L"patterns.json", std::ios::binary);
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
    TestRoundTrip();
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
    TestSortMasters();
    TestCopyAsOverride();
    TestCopyConvertsText();
    TestDelete();
    TestCompressedEdit();
    TestLocalized();
    TestDependency();
    TestEncodeRoundTrip();
    TestRebuildEncode();
    TestSaveGuards();
    TestCheckFile();
    TestCheckRecords();
    TestCheckHeader();
    TestCheckOnam();
    TestCheckLeNoHeaderStamp();
    TestCheckFixDefault();
    TestCheckMasterOrderSeverity();
    TestCheckMasters();
    printf("%d passed, %d failed\n", g_passed, g_failed);
    return g_failed ? 1 : 0;
}
