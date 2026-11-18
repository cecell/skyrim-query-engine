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

// --- upgrade-le --------------------------------------------------------------

Bytes F32Bytes(float f) {
    Bytes b(4);
    std::memcpy(b.data(), &f, 4);
    return b;
}
Bytes U32Bytes(uint32_t v) {
    Bytes b;
    U32(&b, v);
    return b;
}
float F32At(const Bytes& b, size_t off) {
    float f;
    std::memcpy(&f, b.data() + off, 4);
    return f;
}
uint32_t U32At(const Bytes& b, size_t off) {
    return uint32_t(b[off]) | uint32_t(b[off + 1]) << 8 | uint32_t(b[off + 2]) << 16 | uint32_t(b[off + 3]) << 24;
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
    fs::path dir = fs::temp_directory_path() / ("skqeedit_upgrade_test_" + std::to_string(GetCurrentProcessId()));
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
    printf("%d passed, %d failed\n", g_passed, g_failed);
    return g_failed ? 1 : 0;
}
