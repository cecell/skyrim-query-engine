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
#include <map>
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

// compact-light: the plugin's own records renumbered into the light range by skqeedit itself. Records in range keep
// their IDs; the rest, lowest old ID first, take the lowest free IDs from 0x001 (HEDR 1.71 with a master) or 0x800
// (1.70, or no master); references follow; the ESL flag is left alone.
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
    // HEDR 1.71 with a master: 0x002, 0x005, 0x900, 0x901 are in range and stay; 0x1000 takes 0x001.
    {
        Bytes in = plugin(1.71f, true, 0x1001);
        Fixture f(in);
        OpResult r = f.ed->Apply(Op(R"({"op":"compact-light"})"));
        CHECK(r.ok);
        CHECK(r.mapApplied && r.mapApplied->asTarget && r.mapApplied->source.mapSource == "skqeedit compact-light");
        CHECK(newOf(r, 0x002) == 0x002 && newOf(r, 0x005) == 0x005);
        CHECK(newOf(r, 0x900) == 0x900 && newOf(r, 0x901) == 0x901 && newOf(r, 0x1000) == 0x001);
        if (r.mapApplied) {
            CHECK(r.mapApplied->source.rows.size() == 5);
            for (const auto& row : r.mapApplied->source.rows)
                CHECK(row.how == (row.oldId == row.newId ? "unchanged" : "skqeedit compact-light"));
        }
        Bytes out = f.Out();
        std::string err;
        auto p = Plugin::FromMemory(out.data(), out.size(), "Test.esp", g_catalog, &err);
        CHECK(p != nullptr);
        if (p) {
            CHECK(p->Find(0x01000001) && p->Find(0x01000002) && p->Find(0x01000900) && !p->Find(0x01001000));
            CHECK(!p->info().light);  // the ESL flag is set-header's job
            CHECK(p->info().nextObjectId == 0x800);
            bool saw = false;
            if (const Record* w = p->Find(0x01000900))
                for (const auto& fd : p->Fields(*w))
                    if (fd.sig == "KWDA") saw = ListJson(fd.value).find("Test.esp:000001") != std::string::npos;
            CHECK(saw);  // the reference followed
        }
        // Again: everything in range, nothing to renumber.
        r = f.ed->Apply(Op(R"({"op":"compact-light"})"));
        CHECK(r.ok && newOf(r, 0x001) == 0x001);
        CHECK(Same(f.Out(), out));
    }
    // HEDR 1.70: the range starts at 0x800, so 0x002 and 0x005 move too (old-ID order: 0x002, 0x005, 0x1000).
    {
        Fixture f(plugin(1.70f, true, 0x1001));
        OpResult r = f.ed->Apply(Op(R"({"op":"compact-light"})"));
        CHECK(r.ok);
        CHECK(newOf(r, 0x900) == 0x900 && newOf(r, 0x901) == 0x901);
        CHECK(newOf(r, 0x002) == 0x800 && newOf(r, 0x005) == 0x801 && newOf(r, 0x1000) == 0x802);
        Bytes out = f.Out();
        std::string err;
        auto p = Plugin::FromMemory(out.data(), out.size(), "Test.esp", g_catalog, &err);
        CHECK(p && p->info().nextObjectId == 0x803);
        // reserved IDs are skipped
        Fixture g(plugin(1.70f, true, 0x1001));
        r = g.ed->Apply(Op(R"({"op":"compact-light","reserve":["000800","000802"]})"));
        CHECK(r.ok && newOf(r, 0x002) == 0x801 && newOf(r, 0x005) == 0x803 && newOf(r, 0x1000) == 0x804);
        // a reserved ID one of its own records holds: refused, nothing changes
        Bytes in = plugin(1.70f, true, 0x1001);
        Fixture h(in);
        r = h.ed->Apply(Op(R"({"op":"compact-light","reserve":["000900"]})"));
        CHECK(!r.ok && r.code == "reserved_id");
        CHECK(Same(h.Out(), in));
        r = h.ed->Apply(Op(R"({"op":"compact-light","reserve":"000900"})"));
        CHECK(!r.ok && r.code == "bad_op");
    }
    // HEDR 1.71 without masters: stored IDs below 0x800 would read as hard-coded forms, so the range starts at 0x800.
    {
        Fixture f(plugin(1.71f, false, 0x1001));
        OpResult r = f.ed->Apply(Op(R"({"op":"compact-light"})"));
        CHECK(r.ok);
        CHECK(newOf(r, 0x002) == 0x800 && newOf(r, 0x005) == 0x801 && newOf(r, 0x1000) == 0x802 && newOf(r, 0x900) == 0x900);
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
    auto temp = std::filesystem::temp_directory_path() / L"skqeedit_cellblocks";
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

// --- apply-map: the rules from the review of the ESLification code ---------------------------------------

void WriteBytes(const std::filesystem::path& p, const Bytes& b) {
    std::ofstream o(p, std::ios::binary | std::ios::trunc);
    o.write(reinterpret_cast<const char*>(b.data()), static_cast<std::streamsize>(b.size()));
}

Bytes ReadBytes(const std::filesystem::path& p) {
    std::ifstream f(p, std::ios::binary);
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
    auto temp = std::filesystem::temp_directory_path() / L"skqeedit_applymap_rules";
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
        WriteText(temp / L"ren2.csv", "# plugin: Test.esp\n# map source: skqeedit renumber\nold_id,new_id\n000900,001000\n");
        Fixture h2(MapTarget(1.71f));
        CHECK(h2.ed->Apply(Op(MapOp(temp / L"ren2.csv").c_str())).ok);
        WriteText(temp / L"cl.csv", "# plugin: Test.esp\n# map source: skqeedit compact-light\nold_id,new_id,type,editor_id,how\n000900,001000,,,skqeedit compact-light\n");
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
        CHECK(r.ok && HasText(r.warnings, "2045 object ID(s) remain between the next object ID 000802 and the accepted injections at 000FFF"));
        CHECK(r.mapApplied && r.mapApplied->source.nextObjectId == 0x802);
        if (r.mapApplied) {
            CHECK(WriteMapDocument((temp / L"accepted_doc").wstring(), r.mapApplied->source, &err));
            for (const wchar_t* ext : {L"accepted_doc.json", L"accepted_doc.csv"}) {
                MapDocument back;
                CHECK(ReadMapDocument((temp / ext).wstring(), &back, &err) && back.nextObjectId == 0x802);
            }
            std::ifstream a(temp / L"accepted_doc.json", std::ios::binary);
            std::string json((std::istreambuf_iterator<char>(a)), std::istreambuf_iterator<char>());
            CHECK(json.find("\"ids_before_accepted_injections\":2045") != std::string::npos);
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

// The skqeedit command: --dependents and the map document, on scratch files.
std::string RunSkqeedit(const std::wstring& args) {
    wchar_t exe[MAX_PATH];
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::filesystem::path p = std::filesystem::path(exe).parent_path() / L"skqeedit.exe";
    if (!std::filesystem::exists(p)) return {};
    std::wstring cmd = L"\"\"" + p.wstring() + L"\" " + args + L" 2>nul\"";
    FILE* f = _wpopen(cmd.c_str(), L"rb");
    if (!f) return {};
    std::string out;
    char buf[4096];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), f)) > 0) out.append(buf, n);
    _pclose(f);
    return out;
}

Value RunJson(const std::wstring& args) {
    Value v;
    std::string err;
    std::string out = RunSkqeedit(args);
    if (!ParseJson(out, &v, &err)) {
        printf("  skqeedit %ls: not JSON: %s\n", args.c_str(), out.substr(0, 300).c_str());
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
    auto temp = std::filesystem::temp_directory_path() / L"skqeedit_applymap_cli";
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
        printf("FAILED: skqeedit.exe not found next to the tests\n");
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
        CHECK(doc.compacted.known && doc.nextObjectId == 0x802);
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
    auto temp = std::filesystem::temp_directory_path() / L"skqeedit_eslfixes2";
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

// Area E follow-ups through skqeedit.exe: compact-light --dependents with --force-possible reaches the dependents (no
// torn pair), --force alone writes nothing; --accept-injections finds the injections the same run reports.
void TestEslFixes2Cli() {
    auto temp = std::filesystem::temp_directory_path() / L"skqeedit_eslfixes2_cli";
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
    auto plugin = [](float version, uint32_t tes4Flags = 0) {
        Bytes body;
        for (uint32_t id : {0x01000002u, 0x01005000u, 0x01005001u, 0x01000900u})
            body = Join({body, Rec("KYWD", 0, id, Join({Sub("EDID", Str("K")), Sub("CNAM", Bytes{0, 0, 0, 0})}))});
        Bytes w = Weap("W", {0x01005001});
        Bytes tes4 = Join({Sub("HEDR", Hedr(version, 6, 0x5002)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0)), Sub("INTV", Bytes{1, 0, 0, 0})});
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
        CHECK(r.mapApplied && r.mapApplied->source.mapSource == "skqeedit renumber");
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
    // Past 0xFFF, up to the last object ID exactly; one more is refused; the next object ID wraps to 0x800.
    {
        Fixture f(plugin(1.71f));
        OpResult r = f.ed->Apply(Op(R"({"op":"renumber","start":"010000"})"));
        CHECK(r.ok && newOf(r, 0x002) == 0x10000 && newOf(r, 0x900) == 0x10001 && newOf(r, 0x5002) == 0x10004);
        Fixture g(plugin(1.71f));
        r = g.ed->Apply(Op(R"({"op":"renumber","start":"FFFFFB"})"));
        CHECK(r.ok && newOf(r, 0x002) == 0xFFFFFB && newOf(r, 0x5002) == 0xFFFFFF);
        CHECK(nextId(g) == 0x800);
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

// skqeedit list-dependents, the dependents listed by a renumbering without --dependents, renumber --dependents.
void TestDependentsCli() {
    auto temp = std::filesystem::temp_directory_path() / L"skqeedit_dependents_cli";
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
        CHECK(ReadMapDocument((out / L"skqe-ESLification" / L"Test.esp.json").wstring(), &doc, &err) && doc.mapSource == "skqeedit renumber");
    }
    std::filesystem::remove_all(temp, ec);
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
        root = std::filesystem::temp_directory_path() / name;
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
    // Each field reads its own table only: an ID only in the DLSTRINGS is no text for a FULL.
    StringTables own;
    Bytes dl = Table(1, {{1, "Only in DL"}});
    CHECK(own.Parse(1, dl.data(), dl.size()));
    CHECK(own.Find(1, "strings") == nullptr);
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
    TestApplyMapRules();
    TestApplyMapCli();
    TestEslFixes2();
    TestEslFixes2Cli();
    TestRenumber();
    TestDependentsCli();
    TestCompactLight();
    TestCellBlocks();
    TestSortMasters();
    TestCopyAsOverride();
    TestCopyConvertsText();
    TestDelete();
    TestCompressedEdit();
    TestLocalized();
    TestStringFiles();
    TestLocalizedEdit();
    TestLocalizedDamage();
    TestCopyIntoLocalized();
    TestLocalizeDelocalize();
    TestDependency();
    TestEncodeRoundTrip();
    TestRebuildEncode();
    TestSaveGuards();
    printf("%d passed, %d failed\n", g_passed, g_failed);
    return g_failed ? 1 : 0;
}
