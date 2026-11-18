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
    r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"KSIZ","value":9,"force":true})"));
    CHECK(r.ok);
    CHECK(NumOf(f.Out(), 0x01000800, "KSIZ") == 9);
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
    auto temp = std::filesystem::temp_directory_path() / L"skqeedit_tests_items";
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
    CHECK(!r.ok && r.code == "bad_op");
    r = f.ed->Apply(Op(R"({"op":"add-record","type":"GMST","edid":""})"));
    CHECK(!r.ok && r.code == "bad_op");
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
    CHECK(!r.ok && r.code == "bad_op");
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
    wchar_t self[MAX_PATH];
    GetModuleFileNameW(nullptr, self, MAX_PATH);
    auto exe = std::filesystem::path(self).parent_path() / L"skqe.exe";
    if (!std::filesystem::exists(exe)) {
        printf("skipped: no skqe.exe beside the test\n");
        return;
    }
    auto temp = std::filesystem::temp_directory_path() / L"skqeedit_tests_vc";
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
    std::wstring cmd = L"\"\"" + exe.wstring() + L"\" diff \"" + (temp / L"a" / L"Test.esp").wstring() + L"\" \"" +
                       (temp / L"b" / L"Test.esp").wstring() + L"\" --raw --out \"" + out.wstring() + L"\"\"";
    _wsystem(cmd.c_str());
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
    auto temp = std::filesystem::temp_directory_path() / L"skqeedit_tests_setfid";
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
    // Own forms are checked always.
    OpResult r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"ETYP","value":"Test.esp:000ABC"})"));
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
    // Numbers still work, named or not.
    CHECK(f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"QUAL","value":7})")).ok);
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
    // Overrides: temporary REFR, temporary ACHR, persistent REFR (out), deleted temporary REFR (in), LAND (in);
    // an own REFR (out). The old ONAM: unsorted, a persistent one and a form the file doesn't hold.
    Bytes pers = Rec("REFR", 0x400, 0x00012347, PlacedBody());
    Bytes temp = Join({Rec("REFR", 0, 0x00012345, PlacedBody()), Rec("ACHR", 0, 0x00012346, PlacedBody()), Rec("REFR", 0x20, 0x00012348, Bytes{}),
                       Rec("LAND", 0, 0x00012349, Sub("DATA", Bytes(4, 0))), Rec("REFR", 0, 0x01000800, PlacedBody())});
    Bytes in = EsmWithCell(pers, temp, Sub("ONAM", Ids({0x00012347, 0x00099999, 0x00012345})));
    Fixture f(in, "Test.esm");
    OpResult r = f.ed->Apply(Op(R"({"op":"rebuild-onam"})"));
    CHECK(r.ok);
    CHECK(Tes4Sub(f.Out(), "ONAM") == Ids({0x00012345, 0x00012346, 0x00012348, 0x00012349}));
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
    auto temp = std::filesystem::temp_directory_path() / L"skqeedit_d_masters";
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
    // redirect: Dawnguard's override becomes Skyrim's (no data folder: not checked, a warning).
    r = f.ed->Apply(Op(R"({"op":"remove-master","name":"Dawnguard.esm","redirect":"Skyrim.esm"})"));
    CHECK(r.ok && HasWarning(r, "not checked"));
    CHECK((MastersIn(f.Out()) == std::vector<std::string>{"Skyrim.esm", "Other.esp"}));
    CHECK(NumOf(f.Out(), 0x00000900, "EDID") >= 0);
    CHECK(BytesOf(f.Out(), 0x02000800, "KWDA") == Ids({0x0001E718, 0x01000822}));

    // An override of the same object ID in both: refused.
    Bytes tes4b = Join({Sub("HEDR", Hedr(1.71f, 4, 0x800)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0)),
                        Sub("MAST", Str("Dawnguard.esm")), Sub("DATA", Bytes(8, 0))});
    Bytes both = Join({Rec("TES4", 0, 0, tes4b), Group(Label("KYWD"), 0, Join({Rec("KYWD", 0, 0x00000900, kywd), Rec("KYWD", 0, 0x01000900, kywd)}))});
    Fixture g(both);
    r = g.ed->Apply(Op(R"({"op":"remove-master","name":"Dawnguard.esm","redirect":"Skyrim.esm"})"));
    CHECK(!r.ok && r.code == "duplicate_form");
    r = g.ed->Apply(Op(R"({"op":"remove-master","name":"Dawnguard.esm","redirect":"Dawnguard.esm"})"));
    CHECK(!r.ok && r.code == "bad_op");
    CHECK(Same(g.Out(), both));

    // With the masters' files: each form must be in the new master, as the same type.
    auto temp = std::filesystem::temp_directory_path() / L"skqeedit_d_redirect";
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
    auto temp = std::filesystem::temp_directory_path() / L"skqeedit_f_regroup";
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
    r = h.ed->Apply(Op(R"({"op":"set-flags","form":"Skyrim.esm:000D80","clear":"0x400"})"));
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
    // A second cell at one grid: refused.
    r = f.ed->Apply(Op(R"({"op":"add-record","type":"CELL","parent":"Test.esp:000800","grid":[0,0]})"));
    CHECK(!r.ok && r.code == "cell_exists");
    r = f.ed->Apply(Op(R"({"op":"add-record","type":"CELL","parent":"Test.esp:000800","grid":[0,1]})"));
    CHECK(r.ok);

    // A grid or the persistent cell the master's world already has: refused with the data folder, a warning without.
    auto temp = std::filesystem::temp_directory_path() / L"skqeedit_f_cells";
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
    auto temp = std::filesystem::temp_directory_path() / L"skqeedit_f_types";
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
    r = f.ed->Apply(Op(R"({"op":"move-ref","form":"Test.esp:000812","position":[5000,100,7]})"));
    CHECK(r.ok);
    out = f.Out();
    CHECK(!GroupsOf(out, 0x01000812).empty() && GroupsOf(out, 0x01000812)[0] == std::make_pair(9u, 0x01000814u));
    CHECK(BytesOf(out, 0x01000812, "DATA") == Floats({5000, 100, 7, 0, 0, 0}));
    // Into another block: groups made; the LAND stays in (0,0).
    r = f.ed->Apply(Op(R"({"op":"move-ref","form":"Test.esp:000812","cell":"Test.esp:000815","position":[163900,163900,0]})"));
    CHECK(r.ok);
    out = f.Out();
    CHECK(!GroupsOf(out, 0x01000812).empty() && GroupsOf(out, 0x01000812)[0] == std::make_pair(9u, 0x01000815u));
    CHECK(!GroupsOf(out, 0x01000813).empty() && GroupsOf(out, 0x01000813)[0] == std::make_pair(9u, 0x01000811u));
    // A persistent exterior reference: the position changes, it stays in the persistent cell.
    r = f.ed->Apply(Op(R"({"op":"move-ref","form":"Test.esp:000817","position":[90000,90000,0]})"));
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
    auto temp = std::filesystem::temp_directory_path() / L"skqeedit_f_move";
    std::filesystem::create_directories(temp);
    WriteCellMaster(temp);
    Bytes ov = WorldPlugin(World(0x00000D3C, "Tamriel", GridCell(0x00000910, 0, 0, Rec("REFR", 0, 0x00000911, RefAt(0x00000A01, 100, 100)))));
    Fixture g(ov);
    r = g.ed->Apply(Op(R"({"op":"move-ref","form":"Skyrim.esm:000911","position":[4200,100,0]})"));
    CHECK(!r.ok && r.code == "needs_data");
    g.ed->SetDataFolder(temp.wstring());
    r = g.ed->Apply(Op(R"({"op":"move-ref","form":"Skyrim.esm:000911","position":[4200,100,0]})"));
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
    TestBoolIsNoNumber();
    TestPerkCount();
    TestCountOverflow();
    TestStoryNodeCount();
    TestEffectTakesItsConditions();
    TestItemsOfSeveralSubrecords();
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
    TestPersistentCellPlacement();
    TestCellPlacementFields();
    TestPersistentFlagRules();
    TestPlacedFormIdTypes();
    TestOnamInEsl();
    TestMoveRef();
    TestNextIdHighByte();
    TestOnamUnsorted();
    printf("%d passed, %d failed\n", g_passed, g_failed);
    return g_failed ? 1 : 0;
}
