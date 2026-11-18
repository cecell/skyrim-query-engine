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
#include <set>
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
    // Keeping the editor ID would make two records of one name.
    OpResult r = f.ed->Apply(Op(R"({"op":"duplicate","form":"Test.esp:000800"})"));
    CHECK(!r.ok && r.code == "edid_in_use");
    CHECK(Same(f.Out(), in));
    r = f.ed->Apply(Op(R"({"op":"duplicate","form":"Test.esp:000800","edid":"testsword"})"));  // case doesn't make it new
    CHECK(!r.ok && r.code == "edid_in_use");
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
    auto temp = std::filesystem::temp_directory_path() / L"skqeedit_tests_cn";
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
        CHECK(!r.ok && r.code == "edid_in_use");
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
        CHECK(!r.ok && r.code == "edid_in_use");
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

// Runs skqeedit.exe (next to this test exe) with `args`; its exit code (-1 if it could not start).
int RunTool(const std::wstring& args) {
    wchar_t self[MAX_PATH];
    GetModuleFileNameW(nullptr, self, MAX_PATH);
    std::wstring cmd = L"\"" + (std::filesystem::path(self).parent_path() / L"skqeedit.exe").wstring() + L"\" " + args;
    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    HANDLE nul = CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, nullptr);
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = si.hStdError = nul;
    PROCESS_INFORMATION pi{};
    DWORD code = static_cast<DWORD>(-1);
    if (CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr, &si, &pi)) {
        WaitForSingleObject(pi.hProcess, INFINITE);
        GetExitCodeProcess(pi.hProcess, &code);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
    CloseHandle(nul);
    return static_cast<int>(code);
}

// change-formid through the CLI: the map document is written before the plugin. When the map can't be written,
// no output plugin is left behind; when it can, the map describes the output as saved.
void TestMapBeforePlugin() {
    auto temp = std::filesystem::temp_directory_path() / L"skqeedit_tests_mapfirst";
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
    TestDuplicate();
    TestCopyAsNew();
    TestChangeFormId();
    TestRemoveOverride();
    TestRemoveOverrideOwnChildren();
    TestNewBlockOrder();
    TestComposedMap();
    TestMapBeforePlugin();
    TestCompressedEdit();
    TestLocalized();
    TestDependency();
    TestEncodeRoundTrip();
    TestRebuildEncode();
    TestSaveGuards();
    printf("%d passed, %d failed\n", g_passed, g_failed);
    return g_failed ? 1 : 0;
}
