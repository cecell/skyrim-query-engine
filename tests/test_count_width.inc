// Tests that a counted list never grows past what its count field can say (R-SHARED-002, counts.h CountOverflows):
// included by test_edit.cpp inside its namespace, after the journal tests (it uses their helpers).

namespace cw_tests {

const char* const kForm = "Test.esp:000800";

Bytes Entry(uint32_t id) { return Sub("LVLO", Join({Bytes{1, 0, 0, 0}, U32Bytes(id), Bytes{1, 0, 0, 0}})); }

// A leveled list of `n` entries whose LLCT says `llct`.
Bytes LeveledBody(size_t n, uint8_t llct) {
    Bytes b = Join({Sub("EDID", Str("List")), Sub("LVLD", Bytes{0}), Sub("LVLF", Bytes{1}), Sub("LLCT", Bytes{llct})});
    for (uint32_t i = 0; i < n; ++i) {
        const Bytes e = Entry(0x00012000 + i);
        b.insert(b.end(), e.begin(), e.end());
    }
    return b;
}

const char* const kAddLvlo = R"({"op":"add-sub","form":"Test.esp:000800","sig":"LVLO","raw":"010000000030010001000000"})";
const char* const kAddLvloForce = R"({"op":"add-sub","form":"Test.esp:000800","sig":"LVLO","raw":"010000000030010001000000","force":true})";

size_t LvloCount(const Bytes& file) {
    size_t n = 0;
    for (const auto& s : SubsOf(file, 0x01000800)) n += s.first == "LVLO";
    return n;
}

bool Has(const std::string& text, std::initializer_list<const char*> parts) {
    bool ok = true;
    for (const char* p : parts) ok = ok && text.find(p) != std::string::npos;
    if (!ok) printf("  message lacks a part: %s\n", text.c_str());
    return ok;
}

size_t Findings(const Bytes& file, const char* rule = "R-SHARED-002") { return validation_tests::Rule(validation_tests::Validate(file, {rule}), rule); }

// The refusal names the record, the list, the count field, its width and the length the list would have.
bool Refused(Fixture& f, const Bytes& in, const char* op, std::initializer_list<const char*> parts) {
    OpResult r = f.ed->Apply(Op(op));
    const bool ok = !r.ok && r.code == "count_overflow" && Has(r.message, parts) && Same(f.Out(), in);
    if (!ok) printf("  expected count_overflow: ok=%d code=%s message=%s\n", r.ok ? 1 : 0, r.code.c_str(), r.message.c_str());
    return ok;
}

// What happens today (0.98): an add at 255 entries under the 1-byte LLCT is refused, and its message names the form.
void TestLeveledListAt255() {
    Bytes in = OneRecord("LVLI", LeveledBody(255, 255));
    CHECK(Findings(in) == 0);
    {
        Fixture f(in);
        CHECK(Refused(f, in, kAddLvlo, {"Test.esp:000800", "LVLI", "LVLO", "LLCT", "1 byte", "256", "255"}));
    }
    {  // force does not write it either: the stored count cannot say 256
        Fixture f(in);
        CHECK(Refused(f, in, kAddLvloForce, {"Test.esp:000800", "LVLO", "LLCT", "1 byte", "256"}));
    }
    {  // a list of another type that counts by the same field
        Fixture f(OneRecord("LVLN", LeveledBody(255, 255)));
        Bytes lvln = f.Out();
        CHECK(Refused(f, lvln, kAddLvlo, {"LVLN", "LLCT"}));
    }
    {  // one less is fine, and the count follows; a removal at 255 is fine
        Fixture f(OneRecord("LVLI", LeveledBody(254, 254)));
        CHECK(f.ed->Apply(Op(kAddLvlo)).ok);
        CHECK(LvloCount(f.Out()) == 255 && NumOf(f.Out(), 0x01000800, "LLCT") == 255);
    }
    {
        Fixture f(in);
        OpResult r = f.ed->Apply(Op(R"({"op":"remove-sub","form":"Test.esp:000800","sig":"LVLO","occurrence":0})"));
        CHECK(r.ok);
        CHECK(LvloCount(f.Out()) == 254 && NumOf(f.Out(), 0x01000800, "LLCT") == 254);
    }
}

// An input with a list longer than its count can say: check reports it, an untouched save and an edit elsewhere carry it,
// an op that makes it longer is refused (forced or not), one that shortens it is fine.
void TestInputOverLong() {
    Bytes in = OneRecord("LVLI", LeveledBody(256, 0));  // LLCT wrapped to 0
    CHECK(Findings(in) == 1);
    {
        Fixture f(in);
        CHECK(SavesFine(f, "cw_untouched.esp"));
    }
    {  // an edit elsewhere in the record: carried
        Fixture f(in);
        OpResult r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"LVLD","value":7})"));
        if (!r.ok) printf("  set LVLD: %s %s\n", r.code.c_str(), r.message.c_str());
        CHECK(r.ok);
        CHECK(SavesFine(f, "cw_carried.esp"));
        CHECK(Findings(f.Out()) == 1);
    }
    {  // longer: refused, forced too
        Fixture f(in);
        CHECK(Refused(f, in, kAddLvlo, {"Test.esp:000800", "LVLO", "LLCT", "1 byte", "257"}));
        Fixture g(in);
        CHECK(Refused(g, in, kAddLvloForce, {"LVLO", "LLCT", "257"}));
    }
    {  // one entry fewer fits: the count is written and the finding is gone
        Fixture f(in);
        OpResult r = f.ed->Apply(Op(R"({"op":"remove-sub","form":"Test.esp:000800","sig":"LVLO","occurrence":0})"));
        CHECK(r.ok);
        CHECK(LvloCount(f.Out()) == 255 && NumOf(f.Out(), 0x01000800, "LLCT") == 255);
        CHECK(Findings(f.Out()) == 0);
        CHECK(SavesFine(f, "cw_fixed.esp"));
    }
    {  // 257 entries, one removed: still over, not worse: carried and the save takes it
        Bytes big = OneRecord("LVLI", LeveledBody(257, 1));
        CHECK(Findings(big) == 1);
        Fixture f(big);
        OpResult r = f.ed->Apply(Op(R"({"op":"remove-sub","form":"Test.esp:000800","sig":"LVLO","occurrence":0})"));
        if (!r.ok) printf("  remove at 257: %s %s\n", r.code.c_str(), r.message.c_str());
        CHECK(r.ok && LvloCount(f.Out()) == 256);
        CHECK(Findings(f.Out()) == 1);
        CHECK(SavesFine(f, "cw_shorter.esp"));
        // another one added back is refused again: while a list is over the limit it may only shrink
        CHECK(Refused(f, f.Out(), kAddLvlo, {"LVLO", "257"}));
    }
}

// A 2-byte count: MGEF's counter_effect_count (a signed 16-bit number: 32,767 at most, 65,535 for no reading of it).
Bytes MgefBody(size_t escs, uint16_t count) {
    Bytes b = Join({Sub("EDID", Str("Effect")), Sub("DATA", MgefData(count))});
    for (size_t i = 0; i < escs; ++i) {
        const Bytes e = Sub("ESCE", U32Bytes(0x00012000 + static_cast<uint32_t>(i)));
        b.insert(b.end(), e.begin(), e.end());
    }
    return Join({b, Sub("SNDD", Bytes{}), Sub("DNAM", Str(""))});
}

void TestTwoByteCount() {
    const char* addEsce = R"({"op":"add-sub","form":"Test.esp:000800","sig":"ESCE","raw":"47230100"})";
    {  // 65,535 entries under the full 16 bits: refused, forced too
        Bytes in = OneRecord("MGEF", MgefBody(65535, 0xFFFF));
        Fixture f(in);
        CHECK(Refused(f, in, addEsce, {"Test.esp:000800", "MGEF", "ESCE", "counter_effect_count", "2 bytes", "65536", "Creation Kit asserts"}));
        Fixture g(in);
        CHECK(Refused(g, in, R"({"op":"add-sub","form":"Test.esp:000800","sig":"ESCE","raw":"47230100","force":true})", {"ESCE", "counter_effect_count"}));
    }
    {  // the count is signed: 32,767 is the most it says
        Bytes in = OneRecord("MGEF", MgefBody(32767, 0x7FFF));
        Fixture f(in);
        CHECK(Refused(f, in, addEsce, {"ESCE", "counter_effect_count", "32768", "32767"}));
        Bytes below = OneRecord("MGEF", MgefBody(32766, 32766));
        Fixture g(below);
        OpResult r = g.ed->Apply(Op(addEsce));
        CHECK(r.ok && MgefCount(g.Out()) == 32767);
    }
    {  // an input list longer than the count says: reported, not refused for an edit elsewhere
        Bytes in = OneRecord("MGEF", MgefBody(32768, 0x7FFF));
        CHECK(Findings(in) == 1);
        Fixture f(in);
        CHECK(SavesFine(f, "cw_mgef_input.esp"));
    }
}

// set with raw that makes a list longer than its count can say (IDLA under the 1-byte IDLC); add-item; add-record.
void TestOtherPaths() {
    Bytes ids;
    for (uint32_t i = 0; i < 255; ++i) U32(&ids, 0x00012000 + i);
    Bytes idlm = Join({Sub("EDID", Str("Marker")), Sub("IDLF", Bytes{0}), Sub("IDLC", Bytes{255}), Sub("IDLT", Bytes(4, 0)), Sub("IDLA", ids)});
    Bytes in = OneRecord("IDLM", idlm);
    {
        Fixture f(in);
        CHECK(Refused(f, in, R"({"op":"add-item","form":"Test.esp:000800","sig":"IDLA","item":"Skyrim.esm:013000"})", {"Test.esp:000800", "IDLA", "IDLC", "1 byte", "256"}));
        Fixture g(in);
        CHECK(Refused(g, in, R"({"op":"add-item","form":"Test.esp:000800","sig":"IDLA","item":"Skyrim.esm:013000","force":true})", {"IDLA", "IDLC"}));
    }
    {  // a raw set of the whole list: 256 entries
        Bytes longer = ids;
        U32(&longer, 0x00013000);
        const std::string raw = HexText(longer);
        const std::string op = std::string(R"({"op":"set","form":"Test.esp:000800","field":"IDLA","raw":")") + raw + "\"}";
        Fixture f(in);
        CHECK(Refused(f, in, op.c_str(), {"Test.esp:000800", "IDLA", "IDLC", "256"}));
        Fixture g(in);
        const std::string forced = std::string(R"({"op":"set","form":"Test.esp:000800","field":"IDLA","raw":")") + raw + R"(","force":true})";
        CHECK(Refused(g, in, forced.c_str(), {"IDLA", "IDLC", "256"}));
        // 255 entries again: a raw set that keeps the length is fine
        const std::string same = std::string(R"({"op":"set","form":"Test.esp:000800","field":"IDLA","raw":")") + HexText(ids) + "\"}";
        Fixture h(in);
        CHECK(h.ed->Apply(Op(same.c_str())).ok);
    }
    {  // add-record with 256 entries
        Bytes base = OneRecord("KYWD", Sub("EDID", Str("K")));
        std::string subs;
        for (int i = 0; i < 256; ++i) subs += std::string(subs.empty() ? "" : ",") + R"({"sig":"LVLO","raw":"010000000030010001000000"})";
        const std::string op = R"({"op":"add-record","type":"LVLI","edid":"Big","subs":[)" + subs + "]}";
        Fixture f(base);
        OpResult r = f.ed->Apply(Op(op.c_str()));
        if (r.ok || r.code != "count_overflow") printf("  add-record 256: ok=%d %s %s\n", r.ok ? 1 : 0, r.code.c_str(), r.message.c_str());
        CHECK(!r.ok && r.code == "count_overflow" && Same(f.Out(), base));
        std::string subs255 = subs.substr(0, subs.rfind(",{"));
        const std::string op255 = R"({"op":"add-record","type":"LVLI","edid":"Big","subs":[)" + subs255 + "]}";
        Fixture g(base);
        CHECK(g.ed->Apply(Op(op255.c_str())).ok);
    }
}

// A copy of a record cannot be longer than its source: a duplicate of an over-long input record carries the finding
// (with the warning every carried finding gives), and one of a full list is fine.
void TestCopies() {
    {
        Fixture f(OneRecord("LVLI", LeveledBody(255, 255)));
        OpResult r = f.ed->Apply(Op(R"({"op":"duplicate","form":"Test.esp:000800"})"));
        CHECK(r.ok);
    }
    {
        Bytes in = OneRecord("LVLI", LeveledBody(256, 0));
        Fixture f(in);
        OpResult r = f.ed->Apply(Op(R"({"op":"duplicate","form":"Test.esp:000800"})"));
        if (!r.ok) printf("  duplicate of an over-long list: %s %s\n", r.code.c_str(), r.message.c_str());
        CHECK(r.ok && HasWarning(r, "R-SHARED-002"));
    }
}

// A refused op is journaled like any other refusal: status refused, the code and the message.
void TestRefusalJournaled() {
    using namespace jn;
    auto dir = Folder("count_width");
    Bytes in = OneRecord("LVLI", LeveledBody(255, 255));
    WriteBytes(dir / L"Test.esp", in);
    WriteText(dir / L"ops.json", std::string("[") + kAddLvloForce + "]");
    const std::wstring j = L"--journal " + Q(dir / L"journal");
    Value r = RunJson(L"apply " + Q(dir / L"Test.esp") + L" --ops " + Q(dir / L"ops.json") + L" --out " + Q(dir / L"x.esp") + L" " + j);
    CHECK(!OkOf(r));
    CHECK(!std::filesystem::exists(dir / L"x.esp"));
    auto groups = Groups(dir);
    CHECK(groups.size() == 1);
    if (!groups.empty()) {
        const Value* op = groups[0].Find("op");
        CHECK(op && StrAt(*op, "status") == "refused" && StrAt(*op, "code") == "count_overflow" && StrAt(*op, "message").find("LLCT") != std::string::npos);
    }
}

// KWDA / KSIZ (array_index_ck.csv: KSIZ == size(KWDA) / 4): the ops keep them in step; a forced or raw set that breaks it is
// never saved; check reports an input that does (a KSIZ of 0 over a non-empty KWDA overflows the heap in the Creation Kit).
void TestKeywordCount() {
    const Bytes kw = Join({U32Bytes(0x00012345), U32Bytes(0x00012346)});
    auto misc = [&](uint32_t ksiz, const Bytes& list) { return OneRecord("MISC", Join({Sub("EDID", Str("M")), Sub("KSIZ", U32Bytes(ksiz)), Sub("KWDA", list), Sub("DATA", Bytes(8, 0))})); };
    CHECK(CountFindings(CheckOf(misc(2, kw))).empty());
    Bytes zero = misc(0, kw);
    CHECK(CountFindings(CheckOf(zero)).size() == 1);
    {  // raw set of KSIZ without force: refused; with force: in memory only, the save refuses it
        Bytes in = misc(2, kw);
        Fixture f(in);
        OpResult r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"KSIZ","raw":"00000000"})"));
        CHECK(!r.ok && r.code == "linked_subrecord" && Same(f.Out(), in));
        r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"KSIZ","raw":"00000000","force":true})"));
        CHECK(r.ok);
        CHECK(SaveRefused(f, "cw_ksiz.esp", "KSIZ"));
    }
    {  // a raw set of KWDA to another length: the count follows
        Fixture f(misc(2, kw));
        OpResult r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"KWDA","raw":"45230100"})"));
        CHECK(r.ok && NumOf(f.Out(), 0x01000800, "KSIZ") == 1);
    }
    {  // half an entry in the list is reported
        Bytes odd = misc(2, Join({kw, Bytes{1, 2}}));
        std::string err;
        auto d = Document::FromMemory(odd.data(), odd.size(), "Test.esp", &err);
        CHECK(d != nullptr);
        CHECK(!MismatchesOfFile(odd, "MISC").empty());
    }
}

// A list over its count's limit may only shrink: what it may be is what it is now, not what the record came in with.
void TestOnlyShrinks() {
    const char* removeOne = R"({"op":"remove-sub","form":"Test.esp:000800","sig":"LVLO","occurrence":0})";
    Bytes in = OneRecord("LVLI", LeveledBody(300, 0));
    {  // 300 -> 256 -> add: refused, forced too
        Fixture f(in);
        for (int i = 0; i < 44; ++i) CHECK(f.ed->Apply(Op(removeOne)).ok);
        CHECK(LvloCount(f.Out()) == 256);
        Bytes at256 = f.Out();
        CHECK(Refused(f, at256, kAddLvlo, {"Test.esp:000800", "LVLO", "257"}));
        CHECK(Refused(f, at256, kAddLvloForce, {"LVLO", "257"}));
        // one more removal takes it to the limit: the finding is gone, the normal rule applies
        CHECK(f.ed->Apply(Op(removeOne)).ok && LvloCount(f.Out()) == 255);
        CHECK(Findings(f.Out()) == 0);
        CHECK(Refused(f, f.Out(), kAddLvlo, {"LVLO", "256"}));
    }
    {  // shrink under the limit, then add up to it: fine; one past: refused
        Fixture f(in);
        for (int i = 0; i < 46; ++i) CHECK(f.ed->Apply(Op(removeOne)).ok);
        CHECK(LvloCount(f.Out()) == 254);
        CHECK(f.ed->Apply(Op(kAddLvlo)).ok);
        CHECK(LvloCount(f.Out()) == 255 && NumOf(f.Out(), 0x01000800, "LLCT") == 255);
        CHECK(Refused(f, f.Out(), kAddLvlo, {"LVLO", "256"}));
    }
    {  // a copy of an over-long record cannot grow either (duplicate; after the original was shrunk, the copy is as long as the original is now)
        Fixture f(in);
        for (int i = 0; i < 44; ++i) CHECK(f.ed->Apply(Op(removeOne)).ok);
        OpResult d = f.ed->Apply(Op(R"({"op":"duplicate","form":"Test.esp:000800"})"));
        CHECK(d.ok);
        const std::string add = "{\"op\":\"add-sub\",\"form\":\"" + d.newForm + "\",\"sig\":\"LVLO\",\"raw\":\"010000000030010001000000\"}";
        OpResult a = f.ed->Apply(Op(add.c_str()));
        if (a.ok || a.code != "count_overflow") printf("  add to the copy: ok=%d %s %s\n", a.ok ? 1 : 0, a.code.c_str(), a.message.c_str());
        CHECK(!a.ok && a.code == "count_overflow");
        // and the original, at 256, takes none either
        OpResult b = f.ed->Apply(Op(kAddLvlo));
        CHECK(!b.ok && b.code == "count_overflow");
    }
    {  // a duplicate of 300 that is shortened by 5 cannot grow back
        Fixture f(in);
        OpResult d = f.ed->Apply(Op(R"({"op":"duplicate","form":"Test.esp:000800"})"));
        CHECK(d.ok);
        const std::string rem = "{\"op\":\"remove-sub\",\"form\":\"" + d.newForm + "\",\"sig\":\"LVLO\",\"occurrence\":0}";
        const std::string add = "{\"op\":\"add-sub\",\"form\":\"" + d.newForm + "\",\"sig\":\"LVLO\",\"raw\":\"010000000030010001000000\"}";
        for (int i = 0; i < 5; ++i) CHECK(f.ed->Apply(Op(rem.c_str())).ok);
        OpResult a = f.ed->Apply(Op(add.c_str()));
        CHECK(!a.ok && a.code == "count_overflow");
    }
}

size_t WarningsAbout(const OpResult& r, const char* text) {
    size_t n = 0;
    for (const auto& w : r.warnings) n += w.find(text) != std::string::npos;
    return n;
}

// Every op that leaves a list over its count's limit warns, once per record: the form, the list, its length, the limit and what the
// game and the Creation Kit do. At the limit it does not.
void TestWarnsWhileOver() {
    Bytes in = OneRecord("LVLI", LeveledBody(300, 0));
    {  // an op on another field of the record
        Fixture f(in);
        OpResult r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"LVLD","value":7})"));
        CHECK(r.ok && WarningsAbout(r, "R-SHARED-002") == 1);
        bool named = false;
        for (const auto& w : r.warnings)
            if (w.find("R-SHARED-002") != std::string::npos)
                named = Has(w, {"Test.esp:000800", "LVLI", "LVLO", "300", "255", "entries are lost", "keeps only the last"});
        CHECK(named);
    }
    {  // a shrink that is still over, down to 256 (warns each time), then to 255 (does not)
        Fixture f(OneRecord("LVLI", LeveledBody(258, 1)));
        const char* removeOne = R"({"op":"remove-sub","form":"Test.esp:000800","sig":"LVLO","occurrence":0})";
        OpResult r = f.ed->Apply(Op(removeOne));
        CHECK(r.ok && WarningsAbout(r, "R-SHARED-002") == 1 && LvloCount(f.Out()) == 257);
        r = f.ed->Apply(Op(removeOne));
        CHECK(r.ok && WarningsAbout(r, "R-SHARED-002") == 1 && LvloCount(f.Out()) == 256);
        r = f.ed->Apply(Op(removeOne));
        CHECK(r.ok && WarningsAbout(r, "R-SHARED-002") == 0 && LvloCount(f.Out()) == 255);
    }
    {  // a record at the limit warns of nothing
        Fixture f(OneRecord("LVLI", LeveledBody(255, 255)));
        OpResult r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"LVLD","value":7})"));
        CHECK(r.ok && WarningsAbout(r, "R-SHARED-002") == 0);
    }
    {  // a copy of it warns (once)
        Fixture f(in);
        OpResult r = f.ed->Apply(Op(R"({"op":"duplicate","form":"Test.esp:000800"})"));
        CHECK(r.ok && WarningsAbout(r, "R-SHARED-002") == 1);
    }
}

// A plugin opened or saved with an over-long list says so, for the records no op changed.
void TestWarnsOnOpen() {
    const Bytes lvl = Rec("LVLI", 0, 0x01000800, LeveledBody(300, 0));
    const Bytes small = Rec("LVLI", 0, 0x01000801, LeveledBody(3, 3));
    Bytes in = Join({Tes4WithSkyrim(), Group(Label("LVLI"), 0, Join({lvl, small}))});
    Fixture f(in);
    std::vector<std::string> w = f.ed->WideListWarnings();
    CHECK(w.size() == 1 && Has(w[0], {"Test.esp:000800", "LVLI", "LVLO", "300", "255", "entries are lost"}));
    // an op on the other record: the over-long one is still said
    OpResult r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000801","field":"LVLD","value":7})"));
    CHECK(r.ok && WarningsAbout(r, "R-SHARED-002") == 0);
    w = f.ed->WideListWarnings();
    CHECK(w.size() == 1);
    // an op on the over-long record itself said it in the op: not said again
    r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"LVLD","value":7})"));
    CHECK(r.ok && WarningsAbout(r, "R-SHARED-002") == 1);
    CHECK(f.ed->WideListWarnings().empty());
    // a small IDLM with 256 IDLA entries (1,030 bytes): said too
    Bytes ids;
    for (uint32_t i = 0; i < 256; ++i) U32(&ids, 0x00012000 + i);
    Fixture h(OneRecord("IDLM", Join({Sub("IDLF", Bytes{0}), Sub("IDLC", Bytes{0}), Sub("IDLT", Bytes(4, 0)), Sub("IDLA", ids)})));
    std::vector<std::string> hw = h.ed->WideListWarnings();
    CHECK(hw.size() == 1 && Has(hw[0], {"IDLM", "IDLA", "256", "IDLC"}));
    // no over-long list: nothing
    Fixture g(OneRecord("LVLI", LeveledBody(255, 255)));
    CHECK(g.ed->WideListWarnings().empty());
}

// The holder of a count missing does not turn the limit off: DSTD with no DEST, XLRM with no XRMR.
void TestHolderMissing() {
    const Bytes dstd(20, 0);
    auto acti = [&](size_t stages, bool dest) {
        Bytes b = Sub("EDID", Str("A"));
        if (dest) b = Join({b, Sub("DEST", Bytes{0, 0, 0, 0, static_cast<uint8_t>(stages), 0, 0, 0})});
        for (size_t i = 0; i < stages; ++i) b = Join({b, Sub("DSTD", dstd)});
        return OneRecord("ACTI", b);
    };
    const char* addDstd = R"({"op":"add-sub","form":"Test.esp:000800","sig":"DSTD","raw":"0000000000000000000000000000000000000000"})";
    {  // 255 DSTD and no DEST: the 256th is refused, forced or not
        Bytes in = acti(255, false);
        Fixture f(in);
        CHECK(Refused(f, in, addDstd, {"Test.esp:000800", "DSTD", "256"}));
        Fixture g(in);
        CHECK(Refused(g, in, R"({"op":"add-sub","form":"Test.esp:000800","sig":"DSTD","raw":"0000000000000000000000000000000000000000","force":true})", {"DSTD"}));
    }
    {  // add-record with 256 DSTD and no DEST
        std::string subs;
        for (int i = 0; i < 256; ++i) subs += std::string(subs.empty() ? "" : ",") + R"({"sig":"DSTD","raw":"0000000000000000000000000000000000000000"})";
        Bytes base = OneRecord("KYWD", Sub("EDID", Str("K")));
        Fixture f(base);
        OpResult r = f.ed->Apply(Op((R"({"op":"add-record","type":"ACTI","edid":"Big","subs":[)" + subs + "]}").c_str()));
        if (r.ok || r.code != "count_overflow") printf("  add-record 256 DSTD: ok=%d %s %s\n", r.ok ? 1 : 0, r.code.c_str(), r.message.c_str());
        CHECK(!r.ok && r.code == "count_overflow" && Same(f.Out(), base));
    }
    {  // a forced removal of DEST from a full list, then an unforced add
        Bytes in = acti(255, true);
        Fixture f(in);
        OpResult r = f.ed->Apply(Op(R"({"op":"remove-sub","form":"Test.esp:000800","sig":"DEST","force":true})"));
        if (!r.ok) printf("  forced remove of DEST: %s %s\n", r.code.c_str(), r.message.c_str());
        CHECK(r.ok);
        CHECK(Refused(f, f.Out(), addDstd, {"DSTD", "256"}));
    }
    {  // XLRM with no XRMR
        Bytes body = Sub("NAME", U32Bytes(0x20));
        for (uint32_t i = 0; i < 16383; ++i) {
            const Bytes e = Sub("XLRM", U32Bytes(0x00012000 + i));
            body.insert(body.end(), e.begin(), e.end());
        }
        body = Join({body, Sub("DATA", Bytes(24, 0))});
        Bytes in = crash_tests::PlacedPlugin(body);
        Fixture f(in);
        CHECK(Refused(f, in, R"({"op":"add-sub","form":"Test.esp:000802","sig":"XLRM","raw":"47230100"})", {"XLRM", "16384"}));
    }
}

// A forced change or removal of the count of an over-long list is no count that was left alone: the save refuses it.
void TestForcedCountOfOverLong() {
    {
        Bytes in = OneRecord("LVLI", LeveledBody(300, 0));
        {
            Fixture f(in);
            OpResult r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"LLCT","value":9,"force":true})"));
            CHECK(r.ok);
            CHECK(SaveRefused(f, "cw_llct_set.esp", "LLCT"));
        }
        {
            Fixture f(in);
            OpResult r = f.ed->Apply(Op(R"({"op":"remove-sub","form":"Test.esp:000800","sig":"LLCT","force":true})"));
            CHECK(r.ok);
            CHECK(SaveRefused(f, "cw_llct_rm.esp", "LLCT"));
        }
    }
    {
        Bytes b = Join({Sub("EDID", Str("A")), Sub("DEST", Bytes{0, 0, 0, 0, 2, 0, 0, 0})});
        for (int i = 0; i < 258; ++i) b = Join({b, Sub("DSTD", Bytes(20, 0))});
        Bytes in = OneRecord("ACTI", b);
        {
            Fixture f(in);
            OpResult r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"DEST.count","value":77,"force":true})"));
            CHECK(r.ok);
            CHECK(SaveRefused(f, "cw_dest_set.esp", "DEST"));
        }
        {
            Fixture f(in);
            OpResult r = f.ed->Apply(Op(R"({"op":"remove-sub","form":"Test.esp:000800","sig":"DEST","force":true})"));
            CHECK(r.ok);
            CHECK(SaveRefused(f, "cw_dest_rm.esp", "DEST"));
        }
        {  // the count left alone: the save takes it
            Fixture f(in);
            CHECK(f.ed->Apply(Op(R"({"op":"remove-sub","form":"Test.esp:000800","sig":"DSTD","occurrence":0})")).ok);
            CHECK(SavesFine(f, "cw_dest_ok.esp"));
        }
    }
}

// An input with two LLCT: the refusal names the second count and the way to remove it; once it is gone the list can be edited.
void TestTwoCountsWayOut() {
    Bytes body = Join({Sub("EDID", Str("List")), Sub("LVLD", Bytes{0}), Sub("LVLF", Bytes{1}), Sub("LLCT", Bytes{10})});
    for (uint32_t i = 0; i < 10; ++i) body = Join({body, Entry(0x00012000 + i)});
    body = Join({body, Sub("LLCT", Bytes{10})});
    for (uint32_t i = 0; i < 10; ++i) body = Join({body, Entry(0x00013000 + i)});
    Bytes in = OneRecord("LVLI", body);
    Fixture f(in);
    OpResult r = f.ed->Apply(Op(kAddLvlo));
    CHECK(!r.ok && Has(r.message, {"LLCT", "second", "remove-sub", "occurrence 1", "force"}) && Same(f.Out(), in));
    r = f.ed->Apply(Op(R"({"op":"remove-sub","form":"Test.esp:000800","sig":"LVLO","occurrence":0})"));
    CHECK(!r.ok && Has(r.message, {"second", "occurrence 1"}));
    // the way out: a forced removal of the second count, then the list is edited as any other
    r = f.ed->Apply(Op(R"({"op":"remove-sub","form":"Test.esp:000800","sig":"LLCT","occurrence":1,"force":true})"));
    CHECK(r.ok);
    r = f.ed->Apply(Op(kAddLvlo));
    if (!r.ok) printf("  add after the second count is gone: %s %s\n", r.code.c_str(), r.message.c_str());
    CHECK(r.ok && LvloCount(f.Out()) == 21 && NumOf(f.Out(), 0x01000800, "LLCT") == 21);
    CHECK(SavesFine(f, "cw_two_counts.esp"));
}

// The scan at save looks only at the record types the rule names (the keys of R-SHARED-002 in the rule file).
void TestScanTypes() {
    const ValidationRule* r = validation_tests::ShippedRules().Find("R-SHARED-002");
    CHECK(r != nullptr);
    if (r)
        for (const std::string& k : r->keys) CHECK(CountRuleTypeNamed(k.substr(0, 4)));
    CHECK(!CountRuleTypeNamed("KYWD") && !CountRuleTypeNamed("LAND") && !CountRuleTypeNamed("NAVM"));
    // a record of another type is not scanned (it holds LVLO as no game record does); a named one is
    Fixture f(OneRecord("KYWD", LeveledBody(300, 0)));
    CHECK(f.ed->WideListWarnings().empty());
    Fixture g(OneRecord("LVLN", LeveledBody(300, 0)));
    CHECK(g.ed->WideListWarnings().size() == 1);
}

// Records an op changed without warning (a FormID change) are still said at the plugin level; those an op warned about are not said again.
void TestWarnsAfterIdOps() {
    Bytes in = OneRecord("LVLI", LeveledBody(300, 0));
    Fixture f(in);
    OpResult r = f.ed->Apply(Op(R"({"op":"change-formid","form":"Test.esp:000800","objectId":"000900"})"));
    CHECK(r.ok);
    std::vector<std::string> w = f.ed->WideListWarnings();
    CHECK(w.size() == 1 && Has(w[0], {"Test.esp:000900", "LVLO", "300"}));
    // an op that warns about it takes it off the plugin-level list
    r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000900","field":"LVLD","value":7})"));
    CHECK(r.ok && WarningsAbout(r, "R-SHARED-002") == 1);
    CHECK(f.ed->WideListWarnings().empty());
}

// A small record with two LLCT (the second-count finding needs no long list) is said at the plugin level too; add-record with
// two LLCT says count_overflow.
void TestSmallSecondCount() {
    Bytes body = Join({Sub("EDID", Str("List")), Sub("LVLD", Bytes{0}), Sub("LVLF", Bytes{1}), Sub("LLCT", Bytes{2}), Entry(0x00012000), Entry(0x00012001),
                       Sub("LLCT", Bytes{1}), Entry(0x00013000)});
    Fixture f(OneRecord("LVLI", body));
    std::vector<std::string> w = f.ed->WideListWarnings();
    CHECK(w.size() == 1 && Has(w[0], {"Test.esp:000800", "LVLI", "LLCT"}));
    Bytes base = OneRecord("KYWD", Sub("EDID", Str("K")));
    Fixture g(base);
    OpResult r = g.ed->Apply(Op(R"({"op":"add-record","type":"LVLI","edid":"Two","subs":[{"sig":"LLCT","raw":"01"},{"sig":"LVLO","raw":"010000000030010001000000"},{"sig":"LLCT","raw":"01"},{"sig":"LVLO","raw":"010000000031010001000000"}]})"));
    if (r.ok || r.code != "count_overflow") printf("  add-record with two LLCT: ok=%d %s %s\n", r.ok ? 1 : 0, r.code.c_str(), r.message.c_str());
    CHECK(!r.ok && r.code == "count_overflow" && Has(r.message, {"LLCT"}) && Same(g.Out(), base));
}

// The save refusal words each kind of finding for what it is.
void TestSaveWording() {
    const std::string group = "Test.esp:000800 REFR: XWCN is not followed by XWCU (R-REFR-003)";
    const std::string wide = "Test.esp:000800 LVLI: LVLI LVLO holds 300 entries and LLCT (1 byte) can say at most 255 (R-SHARED-002)";
    const std::string second = "Test.esp:000800 LVLI: LVLI holds 2 LLCT: the list has one count (LLCT, 1 byte) (R-SHARED-002)";
    const std::string t = Editor::CrashRefusalText({group, wide, second});
    CHECK(Has(t, {"finish the group", group.c_str(), "longer than its count can say", wide.c_str(), "second count", "remove-sub", second.c_str()}));
    // the second count is not listed as a long list, nor a long list as a group
    const std::string only = Editor::CrashRefusalText({second});
    CHECK(only.find("longer than its count can say") == std::string::npos && only.find("finish the group") == std::string::npos);
    CHECK(Editor::CrashRefusalText({}).empty());
}

// apply: one warning per record and list for the whole run, and the plugin-level ones apart from the ops'.
void TestApplyWarningsOnce() {
    using namespace jn;
    auto dir = Folder("count_width_once");
    const Bytes a = Rec("LVLI", 0, 0x01000800, LeveledBody(300, 0));
    const Bytes c = Rec("LVLI", 0, 0x01000801, LeveledBody(300, 0));
    WriteBytes(dir / L"Test.esp", Join({Tes4WithSkyrim(), Group(Label("LVLI"), 0, Join({a, c}))}));
    const std::string rm = R"({"op":"remove-sub","form":"Test.esp:000800","sig":"LVLO","occurrence":0})";
    WriteText(dir / L"ops.json", std::string("[") + R"({"op":"set","form":"Test.esp:000800","field":"LVLD","value":7},)" + rm + "," + rm + "]");
    Value r = RunJson(L"apply " + Q(dir / L"Test.esp") + L" --ops " + Q(dir / L"ops.json") + L" --out " + Q(dir / L"out.esp") + L" --no-journal");
    CHECK(OkOf(r));
    const Value* results = r.Find("results");
    size_t inOps = 0, inOpsOther = 0;
    if (results)
        for (const Value& one : results->Items())
            if (const Value* ws = one.Find("warnings"))
                for (const Value& w : ws->Items()) {
                    inOps += w.IsString() && w.AsString().find("Test.esp:000800") != std::string::npos && w.AsString().find("R-SHARED-002") != std::string::npos;
                    inOpsOther += w.IsString() && w.AsString().find("Test.esp:000801") != std::string::npos;
                }
    CHECK(inOps == 1);       // three ops left record 800 over the limit: said once
    CHECK(inOpsOther == 0);  // 801 was not touched: not in any op's warnings
    const Value* pw = r.Find("plugin_warnings");
    CHECK(pw && pw->Items().size() == 1 && pw->Items()[0].IsString() && pw->Items()[0].AsString().find("Test.esp:000801") != std::string::npos);
}

// Each list's finding says what that list loses, not the leveled list's words.
void TestListWording() {
    Bytes body = Join({Sub("EDID", Str("A")), Sub("DEST", Bytes{0, 0, 0, 0, 0, 0, 0, 0})});
    for (int i = 0; i < 256; ++i) body = Join({body, Sub("DSTD", Bytes(20, 0))});
    size_t seen = 0;
    for (const Finding& f : validation_tests::Validate(OneRecord("ACTI", body), {"R-SHARED-002"}).findings) {
        if (f.code != "R-SHARED-002") continue;
        ++seen;
        CHECK(f.what.find("DEST.count") != std::string::npos && f.what.find("destruction stages") != std::string::npos);
        CHECK(f.what.find("257th") == std::string::npos && f.what.find("IDLA") == std::string::npos && f.what.find("LLCT") == std::string::npos);
    }
    CHECK(seen == 1);
}

// ---- review 3 ------------------------------------------------------------------------------------------------------------

// A true count over the limit (ESCE) can be shortened after the record took another FormID, or as a copy: the count is left alone.
void TestLongEsceAfterIdOps() {
    const std::string remove = R"({"op":"remove-sub","form":"Test.esp:000800","sig":"ESCE","occurrence":0})";
    const Bytes in = OneRecord("MGEF", MgefBody(40000, 40000));
    {
        Fixture f(in);
        CHECK(f.ed->Apply(Op(R"({"op":"change-formid","form":"Test.esp:000800","objectId":"000900"})")).ok);
        CHECK(f.ed->Apply(Op(R"({"op":"remove-sub","form":"Test.esp:000900","sig":"ESCE","occurrence":0})")).ok);
        CHECK(f.ed->CountProblems().empty());
        CHECK(SavesFine(f, "cw_esce_cf.esp"));
    }
    {
        Fixture f(in);
        CHECK(f.ed->Apply(Op(R"({"op":"renumber","start":"000900"})")).ok);
        CHECK(f.ed->Apply(Op(R"({"op":"remove-sub","form":"Test.esp:000900","sig":"ESCE","occurrence":0})")).ok);
        CHECK(SavesFine(f, "cw_esce_rn.esp"));
    }
    {
        Fixture f(in);
        OpResult d = f.ed->Apply(Op(R"({"op":"duplicate","form":"Test.esp:000800"})"));
        CHECK(d.ok);
        const std::string rm = "{\"op\":\"remove-sub\",\"form\":\"" + d.newForm + "\",\"sig\":\"ESCE\",\"occurrence\":0}";
        CHECK(f.ed->Apply(Op(rm.c_str())).ok);
        CHECK(SavesFine(f, "cw_esce_dup.esp"));
    }
    {
        const auto temp = TestTemp() / L"skqeedit_cw_esce";
        std::filesystem::create_directories(temp);
        {
            std::ofstream o(temp / L"Src.esp", std::ios::binary);
            o.write(reinterpret_cast<const char*>(in.data()), static_cast<std::streamsize>(in.size()));
        }
        std::string from;
        for (char c : (temp / L"Src.esp").u8string()) from += c == 92 ? '/' : c;
        Fixture f(OneRecord("KYWD", Sub("EDID", Str("K"))), "Target.esp");
        OpResult r = f.ed->Apply(Op(("{\"op\":\"copy-as-new\",\"from\":\"" + from + "\",\"form\":\"Src.esp:000800\"}").c_str()));
        CHECK(r.ok);
        const std::string rm = "{\"op\":\"remove-sub\",\"form\":\"" + r.newForm + "\",\"sig\":\"ESCE\",\"occurrence\":0}";
        OpResult a = f.ed->Apply(Op(rm.c_str()));
        CHECK(a.ok);
        CHECK(SavesFine(f, "cw_esce_cn.esp"));
        std::error_code ec;
        std::filesystem::remove_all(temp, ec);
    }
}

// A forced count passes the save only when the record held it before: not when another record's count was the same (a FormID swap), nor
// after copy-as-override --replace.
void TestForcedCountBaseline() {
    {  // 300 entries at 000800 (LLCT 44) and 9 at 000801 (LLCT 9): swap the FormIDs, then force 9 on the long one
        const Bytes a = Rec("LVLI", 0, 0x01000800, LeveledBody(300, 44));
        const Bytes c = Rec("LVLI", 0, 0x01000801, LeveledBody(9, 9));
        Fixture f(Join({Tes4WithSkyrim(), Group(Label("LVLI"), 0, Join({a, c}))}));
        CHECK(f.ed->Apply(Op(R"({"op":"change-formid","form":"Test.esp:000801","objectId":"000902"})")).ok);
        CHECK(f.ed->Apply(Op(R"({"op":"change-formid","form":"Test.esp:000800","objectId":"000801"})")).ok);
        OpResult r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000801","field":"LLCT","value":9,"force":true})"));
        CHECK(r.ok);
        CHECK(SaveRefused(f, "cw_swap.esp", "LLCT"));
    }
    {  // copy-as-override --replace of a master's 300 over a 290-entry override (LLCT 34), then a forced 34
        const auto temp = TestTemp() / L"skqeedit_cw_replace";
        std::filesystem::create_directories(temp);
        auto put = [&](const wchar_t* name, const Bytes& b) {
            std::ofstream o(temp / name, std::ios::binary);
            o.write(reinterpret_cast<const char*>(b.data()), static_cast<std::streamsize>(b.size()));
        };
        put(L"Skyrim.esm", Join({Rec("TES4", 1, 0, Join({Sub("HEDR", Hedr(0.94f, 7, 0x3000))})), Group(Label("LVLI"), 0, Rec("LVLI", 0, 0x00002002, LeveledBody(300, 44)))}));
        WriteStub(temp / L"Update.esm", 1, {"Skyrim.esm"});
        std::string from;
        for (char c : (temp / L"Skyrim.esm").u8string()) from += c == 92 ? '/' : c;
        Bytes tes4 = Join({Sub("HEDR", Hedr(1.71f, 1, 0x800)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0))});
        Fixture f(Join({Rec("TES4", 0, 0, tes4), Group(Label("LVLI"), 0, Rec("LVLI", 0, 0x00002002, LeveledBody(290, 34)))}));
        OpResult r = f.ed->Apply(Op(("{\"op\":\"copy-as-override\",\"from\":\"" + from + "\",\"form\":\"Skyrim.esm:002002\",\"replace\":true}").c_str()));
        if (!r.ok) printf("  replace: %s %s\n", r.code.c_str(), r.message.c_str());
        CHECK(r.ok);
        r = f.ed->Apply(Op(R"({"op":"set","form":"Skyrim.esm:002002","field":"LLCT","value":34,"force":true})"));
        CHECK(r.ok);
        CHECK(SaveRefused(f, "cw_replace.esp", "LLCT"));
        std::error_code ec;
        std::filesystem::remove_all(temp, ec);
    }
}

// An unforced add that force cannot write says count_overflow (not count_mismatch offering force); one wording for the refusal.
void TestOverflowWording() {
    Bytes b = Sub("EDID", Str("A"));
    for (int i = 0; i < 258; ++i) b = Join({b, Sub("DSTD", Bytes(20, 0))});
    Bytes in = OneRecord("ACTI", b);
    const char* add = R"({"op":"add-sub","form":"Test.esp:000800","sig":"DSTD","raw":"0000000000000000000000000000000000000000"})";
    Fixture f(in);
    OpResult r = f.ed->Apply(Op(add));
    CHECK(!r.ok && r.code == "count_overflow");
    // the same words wherever the refusal comes from: the form, the list, what the count says, and that no force writes it
    std::vector<std::string> texts;
    texts.push_back(r.message);
    Bytes lvl = OneRecord("LVLI", LeveledBody(255, 255));
    Fixture g(lvl);
    texts.push_back(g.ed->Apply(Op(kAddLvlo)).message);            // the early check
    texts.push_back(g.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"LVLD","value":7,"force":true})")).message);  // (ok: no text)
    Bytes idl;
    for (uint32_t i = 0; i < 255; ++i) U32(&idl, 0x00012000 + i);
    Fixture h(OneRecord("IDLM", Join({Sub("EDID", Str("X")), Sub("IDLF", Bytes{0}), Sub("IDLC", Bytes{255}), Sub("IDLT", Bytes(4, 0)), Sub("IDLA", idl)})));
    texts.push_back(h.ed->Apply(Op(R"({"op":"add-item","form":"Test.esp:000800","sig":"IDLA","item":"Skyrim.esm:013000"})")).message);  // the check after the op
    for (const std::string& t : texts) {
        if (t.empty()) continue;
        CHECK(Has(t, {"Test.esp:000800", "R-SHARED-002", "no force writes a list its count cannot hold (shorten the list)"}));
        CHECK(t.find("would leave a list longer") == std::string::npos && t.find("force writes it anyway") == std::string::npos);
    }
}

// Undo takes back what an op noted about a record: the warning given, the counts inherited or forced.
void TestUndoTakesNotes() {
    Fixture f(OneRecord("LVLI", LeveledBody(300, 0)));
    OpResult r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"LVLD","value":7})"));
    CHECK(r.ok && WarningsAbout(r, "R-SHARED-002") == 1);
    CHECK(f.ed->WideListWarnings().empty());
    CHECK(f.ed->Undo());
    CHECK(f.ed->WideListWarnings().size() == 1);
    CHECK(f.ed->Redo());
    CHECK(f.ed->WideListWarnings().empty());
}

// apply keeps the last warning of a record, and none when the record ends at or under the limit.
void TestApplyLastWarning() {
    using namespace jn;
    auto run = [&](const char* name, int removals) {
        auto dir = Folder(name);
        WriteBytes(dir / L"Test.esp", OneRecord("LVLI", LeveledBody(300, 0)));
        std::string ops = "[";
        for (int i = 0; i < removals; ++i) ops += std::string(i ? "," : "") + R"({"op":"remove-sub","form":"Test.esp:000800","sig":"LVLO","occurrence":0})";
        WriteText(dir / L"ops.json", ops + "]");
        Value r = RunJson(L"apply " + Q(dir / L"Test.esp") + L" --ops " + Q(dir / L"ops.json") + L" --out " + Q(dir / L"out.esp") + L" --no-journal");
        std::vector<std::string> said;
        if (const Value* results = r.Find("results"))
            for (const Value& one : results->Items())
                if (const Value* ws = one.Find("warnings"))
                    for (const Value& w : ws->Items())
                        if (w.IsString() && w.AsString().find("R-SHARED-002") != std::string::npos) said.push_back(w.AsString());
        CHECK(OkOf(r));
        return said;
    };
    auto to256 = run("cw_last256", 44);  // 300 -> 256: still over: the last warning, which says 256
    CHECK(to256.size() == 1 && Has(to256[0], {"holds 256 entries"}));
    auto to255 = run("cw_last255", 45);  // 300 -> 255: clean: none
    CHECK(to255.empty());
}

// ---- review 4 ------------------------------------------------------------------------------------------------------------

bool ForceCount(Fixture& f, const char* form, const char* field, int v) {
    const std::string op = std::string("{\"op\":\"set\",\"form\":\"") + form + "\",\"field\":\"" + field + "\",\"value\":" + std::to_string(v) + ",\"force\":true}";
    return f.ed->Apply(Op(op.c_str())).ok;
}

Bytes TwoRecords(const char* type, const Bytes& a, uint32_t ida, const Bytes& c, uint32_t idc) {
    return Join({Tes4WithSkyrim(), Group(Label(type), 0, Join({Rec(type, 0, ida, a), Rec(type, 0, idc, c)}))});
}

// A count forced away and forced back to what the input held is the input's count: the save takes it.
void TestForcedAwayAndBack() {
    {  // an over-long list whose count was wrong in the input
        const Bytes in = OneRecord("LVLI", LeveledBody(300, 44));
        Fixture f(in);
        CHECK(ForceCount(f, "Test.esp:000800", "LLCT", 9));
        CHECK(SaveRefused(f, "cw_fb_away.esp", "LLCT"));
        CHECK(ForceCount(f, "Test.esp:000800", "LLCT", 44));
        CHECK(f.ed->CountProblems().empty());
        CHECK(SavesFine(f, "cw_fb_back.esp"));
        // a duplicate of it carries the input's count, which is not forced
        OpResult d = f.ed->Apply(Op(R"({"op":"duplicate","form":"Test.esp:000800"})"));
        CHECK(d.ok);
        CHECK(f.ed->CountProblems().empty());
        CHECK(SavesFine(f, "cw_fb_dup.esp"));
    }
    {  // a forced removal of the count, then it put back
        Fixture f(OneRecord("LVLI", LeveledBody(300, 44)));
        CHECK(f.ed->Apply(Op(R"({"op":"remove-sub","form":"Test.esp:000800","sig":"LLCT","force":true})")).ok);
        CHECK(f.ed->Apply(Op(R"({"op":"add-sub","form":"Test.esp:000800","sig":"LLCT","raw":"2C","force":true})")).ok);
        CHECK(SavesFine(f, "cw_fb_rm.esp"));
    }
    {  // nothing over-long: 3 entries, LLCT 5 in the input
        Fixture f(OneRecord("LVLI", LeveledBody(3, 5)));
        CHECK(ForceCount(f, "Test.esp:000800", "LLCT", 9));
        CHECK(ForceCount(f, "Test.esp:000800", "LLCT", 5));
        CHECK(SavesFine(f, "cw_fb_small.esp"));
    }
    {  // DEST.count over 258 DSTD, and an ESCE count over 40,000
        Bytes b = Join({Sub("EDID", Str("A")), Sub("DEST", Bytes{0, 0, 0, 0, 2, 0, 0, 0})});
        for (int i = 0; i < 258; ++i) b = Join({b, Sub("DSTD", Bytes(20, 0))});
        Fixture f(OneRecord("ACTI", b));
        CHECK(ForceCount(f, "Test.esp:000800", "DEST.count", 77));
        CHECK(ForceCount(f, "Test.esp:000800", "DEST.count", 2));
        CHECK(SavesFine(f, "cw_fb_dest.esp"));
        Fixture g(OneRecord("MGEF", MgefBody(40000, 123)));
        CHECK(ForceCount(g, "Test.esp:000800", "DATA.counter_effect_count", 5));
        CHECK(ForceCount(g, "Test.esp:000800", "DATA.counter_effect_count", 123));
        CHECK(SavesFine(g, "cw_fb_esce.esp"));
    }
    {  // no force left on the record: A forced to 9 and deleted; B (LLCT 9 in the input) takes its FormID
        Fixture f(TwoRecords("LVLI", LeveledBody(300, 44), 0x01000800, LeveledBody(300, 9), 0x01000801));
        CHECK(ForceCount(f, "Test.esp:000800", "LLCT", 9));
        CHECK(f.ed->Apply(Op(R"({"op":"delete-record","form":"Test.esp:000800"})")).ok);
        CHECK(f.ed->Apply(Op(R"({"op":"change-formid","form":"Test.esp:000801","objectId":"000800"})")).ok);
        CHECK(SavesFine(f, "cw_fb_taken.esp"));
    }
}

// What an op noted of a record goes with the record, not with the FormID it left.
void TestNotesFollowTheRecord() {
    {  // a chain of FormID changes, then B forced to A's count
        Fixture f(TwoRecords("LVLI", LeveledBody(300, 44), 0x01000801, LeveledBody(300, 7), 0x01000802));
        CHECK(f.ed->Apply(Op(R"({"op":"change-formid","form":"Test.esp:000801","objectId":"000800"})")).ok);
        CHECK(f.ed->Apply(Op(R"({"op":"change-formid","form":"Test.esp:000800","objectId":"000900"})")).ok);
        CHECK(f.ed->Apply(Op(R"({"op":"change-formid","form":"Test.esp:000802","objectId":"000800"})")).ok);
        CHECK(ForceCount(f, "Test.esp:000800", "LLCT", 44));
        CHECK(SaveRefused(f, "cw_chain.esp", "LLCT"));
    }
    {  // ESCE: A true count over the limit, shortened; B (45,000, count 5) takes A's FormID and is forced to A's count
        Fixture f(TwoRecords("MGEF", MgefBody(40000, 40000), 0x01000800, MgefBody(45000, 5), 0x01000801));
        CHECK(f.ed->Apply(Op(R"({"op":"remove-sub","form":"Test.esp:000800","sig":"ESCE","occurrence":0})")).ok);
        CHECK(f.ed->Apply(Op(R"({"op":"change-formid","form":"Test.esp:000800","objectId":"000900"})")).ok);
        CHECK(f.ed->Apply(Op(R"({"op":"change-formid","form":"Test.esp:000801","objectId":"000800"})")).ok);
        {
            const std::string raw = std::string("{\"op\":\"set\",\"form\":\"Test.esp:000800\",\"field\":\"DATA\",\"raw\":\"") + HexText(MgefData(40000)) + "\",\"force\":true}";
            CHECK(f.ed->Apply(Op(raw.c_str())).ok);
        }
        CHECK(SaveRefused(f, "cw_chain_esce.esp", "counter_effect_count"));
    }
    {  // a deleted duplicate: its FormID goes to B, which is forced to A's count
        Fixture f(TwoRecords("LVLI", LeveledBody(300, 44), 0x01000800, LeveledBody(300, 7), 0x01000801));
        OpResult d = f.ed->Apply(Op(R"({"op":"duplicate","form":"Test.esp:000800"})"));
        CHECK(d.ok);
        const std::string del = "{\"op\":\"delete-record\",\"form\":\"" + d.newForm + "\"}";
        CHECK(f.ed->Apply(Op(del.c_str())).ok);
        const std::string take = "{\"op\":\"change-formid\",\"form\":\"Test.esp:000801\",\"objectId\":\"" + d.newForm.substr(d.newForm.size() - 6) + "\"}";
        CHECK(f.ed->Apply(Op(take.c_str())).ok);
        CHECK(ForceCount(f, d.newForm.c_str(), "LLCT", 44));
        CHECK(SaveRefused(f, "cw_deleted_dup.esp", "LLCT"));
    }
    {  // a copy that adds a master: the plugin's own records are remapped, and what force wrote in one stays forced
        const auto temp = TestTemp() / L"skqeedit_cw_notes";
        std::filesystem::create_directories(temp / L"data");
        auto edid = [](const char* s) { return Join({Sub("EDID", Str(s))}); };
        WriteBytes(temp / L"data" / L"Skyrim.esm", PluginWith({}, {{"KYWD", 0x800, edid("S")}}, 0x801));
        WriteBytes(temp / L"data" / L"Base.esm", PluginWith({}, {{"MISC", 0x800, edid("M")}, {"KYWD", 0x801, edid("K")}}, 0x802));
        const std::string from = JsonPath(temp / L"data" / L"Base.esm");
        Bytes b = Join({Sub("EDID", Str("A")), Sub("DEST", Bytes{0, 0, 0, 0, 2, 0, 0, 0})});
        for (int i = 0; i < 258; ++i) b = Join({b, Sub("DSTD", Bytes(20, 0))});
        Fixture f(OneRecord("ACTI", b));
        f.ed->SetDataFolder((temp / L"data").wstring());
        CHECK(ForceCount(f, "Test.esp:000800", "DEST.count", 77));
        OpResult r = f.ed->Apply(Op((R"({"op":"copy-as-override","from":")" + from + R"(","form":"Base.esm:000800"})").c_str()));
        if (!r.ok) printf("  copy that adds a master: %s %s\n", r.code.c_str(), r.message.c_str());
        CHECK(r.ok);
        CHECK(SaveRefused(f, "cw_copy_master.esp", "DEST"));
        std::error_code ec;
        std::filesystem::remove_all(temp, ec);
    }
}

// The notes an op made are taken back by undo: B takes 000800 after A's change-formid was undone.
void TestInheritedUndone() {
    Fixture f(TwoRecords("LVLI", LeveledBody(300, 44), 0x01000801, LeveledBody(300, 7), 0x01000802));
    CHECK(f.ed->Apply(Op(R"({"op":"change-formid","form":"Test.esp:000801","objectId":"000800"})")).ok);
    CHECK(f.ed->Undo());
    CHECK(f.ed->Apply(Op(R"({"op":"change-formid","form":"Test.esp:000802","objectId":"000800"})")).ok);
    CHECK(ForceCount(f, "Test.esp:000800", "LLCT", 44));
    CHECK(SaveRefused(f, "cw_undo_inherit.esp", "LLCT"));
}

// A plugin whose name holds " holds " is no trouble to the once-per-record filter; a warning is for the record it was given for.
void TestWarningKeys() {
    using namespace jn;
    auto dir = Folder("cw_keys");
    const std::wstring name = L"My holds list.esp";
    const Bytes a = Rec("LVLI", 0, 0x01000800, LeveledBody(300, 0));
    const Bytes c = Rec("LVLI", 0, 0x01000801, LeveledBody(300, 0));
    WriteBytes(dir / name, Join({Tes4WithSkyrim(), Group(Label("LVLI"), 0, Join({a, c}))}));
    const char* ops = R"([{"op":"remove-sub","form":"My holds list.esp:000800","sig":"LVLO","occurrence":0},{"op":"remove-sub","form":"My holds list.esp:000801","sig":"LVLO","occurrence":0}])";
    WriteText(dir / L"ops.json", ops);
    Value r = RunJson(L"apply " + Q(dir / name) + L" --ops " + Q(dir / L"ops.json") + L" --out " + Q(dir / L"out.esp") + L" --no-journal");
    CHECK(OkOf(r));
    size_t a800 = 0, a801 = 0;
    if (const Value* results = r.Find("results"))
        for (const Value& one : results->Items())
            if (const Value* ws = one.Find("warnings"))
                for (const Value& w : ws->Items())
                    if (w.IsString() && w.AsString().find("R-SHARED-002") != std::string::npos) {
                        a800 += w.AsString().find(":000800") != std::string::npos;
                        a801 += w.AsString().find(":000801") != std::string::npos;
                    }
    CHECK(a800 == 1 && a801 == 1);
    // the record that changed FormID: the warning kept is the one of the record that holds the FormID in the end
    auto dir2 = Folder("cw_keys2");
    WriteBytes(dir2 / L"Test.esp", Join({Tes4WithSkyrim(), Group(Label("LVLI"), 0, Join({Rec("LVLI", 0, 0x01000800, LeveledBody(300, 0)), Rec("LVLI", 0, 0x01000801, LeveledBody(280, 25))}))}));
    WriteText(dir2 / L"ops.json", R"([{"op":"remove-sub","form":"Test.esp:000800","sig":"LVLO","occurrence":0},{"op":"change-formid","form":"Test.esp:000800","objectId":"000900"},{"op":"change-formid","form":"Test.esp:000801","objectId":"000800"}])");
    Value r2 = RunJson(L"apply " + Q(dir2 / L"Test.esp") + L" --ops " + Q(dir2 / L"ops.json") + L" --out " + Q(dir2 / L"out.esp") + L" --no-journal");
    CHECK(OkOf(r2));
    std::string all;
    if (const Value* results = r2.Find("results"))
        for (const Value& one : results->Items())
            if (const Value* ws = one.Find("warnings"))
                for (const Value& w : ws->Items()) all += w.IsString() ? w.AsString() + "|" : "";
    if (const Value* pw = r2.Find("plugin_warnings"))
        for (const Value& w : pw->Items()) all += w.IsString() ? w.AsString() + "|" : "";
    CHECK(all.find("Test.esp:000800 LVLI: LVLI LVLO holds 280 entries") != std::string::npos);  // B, where it is now
    CHECK(all.find("Test.esp:000800 LVLI: LVLI LVLO holds 299 entries") == std::string::npos);  // not A's old text
    CHECK(all.find("Test.esp:000900 LVLI: LVLI LVLO holds 299 entries") != std::string::npos);  // A, under the FormID it has
}

// ---- the LVLO grow rule --------------------------------------------------------------------------------------------------

Bytes LvloAt(int level, uint32_t id) {
    return Sub("LVLO", Join({Bytes{static_cast<uint8_t>(level), static_cast<uint8_t>(level >> 8), 0, 0}, U32Bytes(id), Bytes{1, 0, 0, 0}}));
}

// A leveled list with these levels in this order and this LLCT.
Bytes ListOf(uint8_t llct, const std::vector<int>& levels) {
    Bytes b = Join({Sub("EDID", Str("List")), Sub("LVLD", Bytes{0}), Sub("LVLF", Bytes{1}), Sub("LLCT", Bytes{llct})});
    uint32_t id = 0x00012000;
    for (int level : levels) {
        const Bytes e = LvloAt(level, id++);
        b.insert(b.end(), e.begin(), e.end());
    }
    return b;
}

// The findings of R-SHARED-002 of a plugin with one list of this type, as texts.
std::vector<std::string> GrowthFindings(const char* type, const Bytes& body) {
    std::vector<std::string> out;
    for (const Finding& f : validation_tests::Validate(OneRecord(type, body), {"R-SHARED-002"}).findings)
        if (f.code == "R-SHARED-002") out.push_back(f.what);
    return out;
}

const char* const kAddLevel60 = R"({"op":"add-sub","form":"Test.esp:000800","sig":"LVLO","raw":"3C0000000030010001000000"})";
const char* const kAddLevel60Force = R"({"op":"add-sub","form":"Test.esp:000800","sig":"LVLO","raw":"3C0000000030010001000000","force":true})";

// The Creation Kit's own run: LLCT 200, one entry of level 100, then 199 of level 1: 399 slots, byte 143, the last 143 kept.
void TestGrowthCkRun() {
    std::vector<int> levels = {100};
    for (int i = 0; i < 199; ++i) levels.push_back(1);
    const Bytes body = ListOf(200, levels);
    for (const char* type : {"LVLI", "LVLN", "LVSP"}) {
        const std::vector<std::string> f = GrowthFindings(type, body);
        CHECK(f.size() == 1);
        if (!f.empty()) CHECK(Has(f[0], {"200 entries under LLCT 200", "399 slots", "199 of them grow it", "saves LLCT 143", "last 143 entries"}));
    }
    // an add is refused, forced or not; a removal that still leaves it over is fine (and warns), and then no add either
    const Bytes in = OneRecord("LVLI", body);
    Fixture f(in);
    CHECK(Refused(f, in, kAddLvlo, {"Test.esp:000800", "LVLO", "slots", "R-SHARED-002"}));
    Fixture g(in);
    CHECK(Refused(g, in, kAddLvloForce, {"LVLO", "slots"}));
    Fixture h(in);
    OpResult r = h.ed->Apply(Op(R"({"op":"remove-sub","form":"Test.esp:000800","sig":"LVLO","occurrence":5})"));
    CHECK(r.ok && WarningsAbout(r, "R-SHARED-002") == 1);
    CHECK(Refused(h, h.Out(), kAddLvlo, {"LVLO", "slots"}));
}

// A sorted list of 255 is fine; an unsorted list within the limit is fine (a note only).
void TestGrowthWithinTheLimit() {
    std::vector<int> sorted;
    for (int i = 0; i < 255; ++i) sorted.push_back(1 + i / 5);
    const Bytes ok = OneRecord("LVLI", ListOf(255, sorted));
    CHECK(Findings(ok) == 0);
    {
        Fixture f(ok);
        CHECK(Refused(f, ok, kAddLvlo, {"LVLO", "256"}));  // sorted: the entries themselves are 256
    }
    // the Creation Kit's first case: LLCT 10, 6 of the entries grow it: 16 slots, saved sorted with nothing lost
    const Bytes unsorted = OneRecord("LVLI", ListOf(10, {20, 5, 5, 30, 1, 2, 3, 40, 10, 50}));
    CHECK(Findings(unsorted) == 0);
    CHECK(validation_tests::Rule(validation_tests::Validate(unsorted, {"C-LVLI-006"}), "C-LVLI-006") == 1);
    CHECK(validation_tests::Rule(validation_tests::Validate(ok, {"C-LVLI-006"}), "C-LVLI-006") == 0);
    Fixture f(unsorted);
    CHECK(f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"LVLD","value":7})")).ok);
    CHECK(SavesFine(f, "cw_unsorted_ok.esp"));
    // equal levels do not grow it: 12 entries of repeated levels
    CHECK(GrowthFindings("LVLI", ListOf(12, {1, 1, 1, 5, 5, 5, 5, 10, 10, 20, 20, 20})).empty());
}

// Ops: a list that makes 255 slots takes no entry that makes 256, whatever its level; shortening it frees room.
void TestGrowthOps() {
    std::vector<int> levels = {50};
    for (int i = 0; i < 55; ++i) levels.push_back(1);
    for (int i = 0; i < 144; ++i) levels.push_back(50 + i);
    CHECK(levels.size() == 200);
    for (const char* type : {"LVLI", "LVLN", "LVSP"}) {
        const Bytes in = OneRecord(type, ListOf(200, levels));
        CHECK(GrowthFindings(type, ListOf(200, levels)).empty());  // 200 + 55 = 255
        Fixture f(in);
        CHECK(Refused(f, in, kAddLevel60, {"Test.esp:000800", type, "257 slots"}));
        Fixture g(in);
        CHECK(Refused(g, in, kAddLevel60Force, {type, "257 slots"}));
    }
    // a removal of an entry that grew the array frees a slot for another
    Fixture f(OneRecord("LVLI", ListOf(200, levels)));
    CHECK(f.ed->Apply(Op(R"({"op":"remove-sub","form":"Test.esp:000800","sig":"LVLO","occurrence":5})")).ok);
    CHECK(f.ed->Apply(Op(kAddLevel60)).ok);
    CHECK(SavesFine(f, "cw_grow_ok.esp"));
}

// ---- review 1 of lvlo-grow ---------------------------------------------------------------------------------------------

std::vector<int> SynthesisLevels() {  // Skyrim.esm:10DF64 as Synthesis.esp holds it (171 entries)
    std::vector<int> levels = {24, 32, 40};
    for (int lv : {1, 8, 16, 24, 32, 40})
        for (int i = 0; i < 28; ++i) levels.push_back(lv);
    return levels;
}

std::vector<int> LevelsOf(const Bytes& file) {
    std::vector<int> out;
    for (const auto& s : SubsOf(file, 0x01000800))
        if (s.first == "LVLO" && s.second.size() >= 2) out.push_back(s.second[0] | s.second[1] << 8);
    return out;
}

// A sorted list one below the limit takes its 255th entry wherever its level puts it (the entry is judged where it is placed).
void TestSortedAddAt254() {
    std::vector<int> sorted;
    for (int i = 0; i < 254; ++i) sorted.push_back(1 + i / 5);
    const Bytes in = OneRecord("LVLI", ListOf(254, sorted));
    CHECK(Findings(in) == 0);
    for (const char* hex : {"320000000030010001000000", "010000000030010001000000", "330000000030010001000000", "E8030000" "0030010001000000"}) {
        const std::string op = std::string("{\"op\":\"add-sub\",\"form\":\"Test.esp:000800\",\"sig\":\"LVLO\",\"raw\":\"") + hex + "\"}";
        Fixture f(in);
        OpResult r = f.ed->Apply(Op(op.c_str()));
        if (!r.ok) printf("  add at 254 (%s): %s %s\n", hex, r.code.c_str(), r.message.c_str());
        CHECK(r.ok);
        CHECK(LvloCount(f.Out()) == 255 && NumOf(f.Out(), 0x01000800, "LLCT") == 255);
        CHECK(validation_tests::Rule(validation_tests::Validate(f.Out(), {"C-LVLI-006"}), "C-LVLI-006") == 0);
        CHECK(Findings(f.Out()) == 0);
        CHECK(SavesFine(f, "cw_sorted254.esp"));
    }
    {  // named values: a zero entry goes in first, its values after; the level puts it in place
        Fixture f(in);
        OpResult r = f.ed->Apply(Op(R"({"op":"add-sub","form":"Test.esp:000800","sig":"LVLO","value":{"level":30,"reference":"Skyrim.esm:013000","count":1}})"));
        if (!r.ok) printf("  named add at 254: %s %s\n", r.code.c_str(), r.message.c_str());
        CHECK(r.ok && LvloCount(f.Out()) == 255);
        CHECK(validation_tests::Rule(validation_tests::Validate(f.Out(), {"C-LVLI-006"}), "C-LVLI-006") == 0);
    }
    {  // and the 256th is refused
        Fixture f(in);
        CHECK(f.ed->Apply(Op(kAddLvlo)).ok);
        CHECK(Refused(f, f.Out(), kAddLvlo, {"LVLO", "256"}));
    }
}

// copy-as-override that adds a master, landing on the FormID the plugin's own record just left: the copy's own notes stand.
void TestCopyOntoVacatedId() {
    const auto temp = TestTemp() / L"skqeedit_cw_vacated";
    std::filesystem::create_directories(temp / L"data");
    auto edid = [](const char* s) { return Join({Sub("EDID", Str(s))}); };
    WriteBytes(temp / L"data" / L"Skyrim.esm", PluginWith({}, {{"KYWD", 0x800, edid("S")}}, 0x801));
    WriteBytes(temp / L"data" / L"Base.esm", PluginWith({}, {{"LVLI", 0x800, LeveledBody(3, 5)}}, 0x801));
    const std::string from = JsonPath(temp / L"data" / L"Base.esm");
    Fixture f(OneRecord("LVLI", LeveledBody(3, 3)));
    f.ed->SetDataFolder((temp / L"data").wstring());
    OpResult r = f.ed->Apply(Op((R"({"op":"copy-as-override","from":")" + from + R"(","form":"Base.esm:000800"})").c_str()));
    if (!r.ok) printf("  copy onto a vacated FormID: %s %s\n", r.code.c_str(), r.message.c_str());
    CHECK(r.ok);
    CHECK(f.ed->CountProblems().empty());
    CHECK(SavesFine(f, "cw_vacated.esp"));
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
}

// A save in the middle of a session makes the saved plugin the one a forced count is judged against.
void TestForcedCountAfterSave() {
    Fixture f(TwoRecords("LVLI", LeveledBody(300, 44), 0x01000801, LeveledBody(300, 7), 0x01000802));
    CHECK(f.ed->Apply(Op(R"({"op":"change-formid","form":"Test.esp:000801","objectId":"000900"})")).ok);
    CHECK(f.ed->Apply(Op(R"({"op":"change-formid","form":"Test.esp:000802","objectId":"000801"})")).ok);
    CHECK(SavesFine(f, "cw_mid_save.esp"));
    CHECK(ForceCount(f, "Test.esp:000900", "LLCT", 7));
    CHECK(SaveRefused(f, "cw_after_save.esp", "LLCT"));
    // the count put back to what the saved plugin held is fine
    CHECK(ForceCount(f, "Test.esp:000900", "LLCT", 44));
    CHECK(SavesFine(f, "cw_after_save2.esp"));
}

// The wrap as the loader does it, entry by entry: Synthesis's 10DF64 is saved as LLCT 83 with the last 83 entries (the Creation Kit
// resaved a list of this shape); the Creation Kit's own example as 143.
void TestWrapSimulation() {
    const Bytes body = ListOf(171, SynthesisLevels());
    for (const char* type : {"LVLI", "LVLN", "LVSP"}) {
        const std::vector<std::string> f = GrowthFindings(type, body);
        CHECK(f.size() == 1);
        if (!f.empty()) CHECK(Has(f[0], {"171 entries under LLCT 171", "311 slots", "saves LLCT 83", "last 83 entries"}));
    }
    std::vector<int> ck = {100};
    for (int i = 0; i < 199; ++i) ck.push_back(1);
    const std::vector<std::string> g = GrowthFindings("LVLI", ListOf(200, ck));
    CHECK(g.size() == 1 && Has(g[0], {"399 slots", "saves LLCT 143", "last 143 entries"}));
    // a sorted list over the limit: LLCT wrapped to 44, 300 entries: the last 44
    const std::vector<std::string> h = GrowthFindings("LVLI", LeveledBody(300, 44));
    CHECK(h.size() == 1 && Has(h[0], {"300 entries"}));
    // LLCT 252: four entries grow the array to 256 (the byte wraps), then two in order: every entry after the wrap grows too, so the
    // Creation Kit saves LLCT 2 (slots % 256 would say 0)
    const std::vector<std::string> k = GrowthFindings("LVLI", ListOf(252, {10, 1, 1, 1, 1, 20, 30}));
    CHECK(k.size() == 1 && Has(k[0], {"256 slots", "saves LLCT 2 "}));
}

// The levels are unsigned 16-bit numbers, as the Creation Kit compares them.
void TestUnsignedLevels() {
    std::vector<int> big = {65535};
    for (int i = 0; i < 254; ++i) big.push_back(1);
    const std::vector<std::string> f = GrowthFindings("LVLI", ListOf(255, big));
    CHECK(f.size() == 1 && Has(f[0], {"509 slots"}));
    // 1, then 40000: in order, no note
    const Bytes ordered = OneRecord("LVLI", ListOf(2, {1, 40000}));
    CHECK(validation_tests::Rule(validation_tests::Validate(ordered, {"C-LVLI-006"}), "C-LVLI-006") == 0);
    // a sorted list with a level of 40000: an entry of level 20000 goes before it
    Fixture g(ordered);
    OpResult r = g.ed->Apply(Op(R"({"op":"add-sub","form":"Test.esp:000800","sig":"LVLO","raw":"204E00000030010001000000"})"));
    CHECK(r.ok);
    CHECK(LevelsOf(g.Out()) == (std::vector<int>{1, 20000, 40000}));
}

// A slot with FormID 0 is empty to the loader: a later entry at or above its level takes it instead of a slot of its own.
void TestFormIdZeroSlots() {
    Bytes body = Join({Sub("EDID", Str("List")), Sub("LVLD", Bytes{0}), Sub("LVLF", Bytes{1}), Sub("LLCT", Bytes{254}), LvloAt(32767, 0x00012000), LvloAt(1, 0), LvloAt(1, 0x00012002)});
    CHECK(GrowthFindings("LVLI", body).empty());  // 255 slots: the third entry overwrites the empty one
    Bytes body2 = Join({Sub("EDID", Str("List")), Sub("LVLD", Bytes{0}), Sub("LVLF", Bytes{1}), Sub("LLCT", Bytes{254}), LvloAt(32767, 0x00012000), LvloAt(1, 0x00012001), LvloAt(1, 0x00012002)});
    CHECK(GrowthFindings("LVLI", body2).size() == 1);  // with real entries the same shape needs 256
}

// Nits: grammar of the finding, forcing LLCT back, a note for an unplaced add, check and --fix agree, a short LVLO.
void TestGrowthNits() {
    {  // one entry grows it: singular
        const std::vector<std::string> f = GrowthFindings("LVLI", ListOf(255, {5, 1}));
        CHECK(f.size() == 1 && Has(f[0], {"1 of them grows it", "1 entry is below the highest level before it"}));
        CHECK(f[0].find("1 entries") == std::string::npos && f[0].find("the others") == std::string::npos);
    }
    {  // the note says how many are out of order
        const Bytes in = OneRecord("LVLI", ListOf(13, {5, 1, 1, 1, 1, 1, 1, 9, 2, 2, 2, 2, 20}));
        bool said = false;
        for (const Finding& f : validation_tests::Validate(in, {"C-LVLI-006"}).findings)
            if (f.code == "C-LVLI-006") said = f.what.find("LVLO is") == std::string::npos && (f.what + f.value).find("of the 13 entries are below the highest level before them") != std::string::npos;
        CHECK(said);
    }
    {  // Synthesis's list: LLCT forced to 9 and back to 171
        Fixture f(OneRecord("LVLI", ListOf(171, SynthesisLevels())));
        CHECK(ForceCount(f, "Test.esp:000800", "LLCT", 9));
        OpResult r = f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"LLCT","value":171,"force":true})"));
        CHECK(!r.ok && r.code == "count_overflow" && Has(r.message, {"Test.esp:000800", "311 slots", "R-SHARED-002"}));
    }
    {  // an add into an unsorted list is not placed: said
        Fixture f(OneRecord("LVLI", ListOf(2, {20, 5})));
        OpResult r = f.ed->Apply(Op(kAddLvlo));
        CHECK(r.ok && HasWarning(r, "not sorted by level") && HasWarning(r, "after / before"));
        Fixture g(OneRecord("LVLI", ListOf(2, {5, 20})));
        OpResult s = g.ed->Apply(Op(kAddLvlo));
        CHECK(s.ok && !HasWarning(s, "not sorted by level"));
    }
    {  // check offers set-count only where --fix writes it
        std::vector<int> levels = {50};
        for (int i = 0; i < 254; ++i) levels.push_back(1);
        bool seen = false;
        for (const Finding& f : CountFindings(CheckOf(OneRecord("LVLI", ListOf(254, levels)))))
            if (f.field == "LLCT") {
                seen = true;
                CHECK(f.fix.empty() && f.noFix.find("slots") != std::string::npos);
            }
        CHECK(seen);
    }
    {  // an LVLO under 2 bytes: the same level (0) for the note and for the count
        Bytes body = Join({Sub("EDID", Str("List")), Sub("LVLD", Bytes{0}), Sub("LVLF", Bytes{1}), Sub("LLCT", Bytes{3}), LvloAt(5, 0x00012000), Sub("LVLO", Bytes{1}), LvloAt(8, 0x00012002)});
        CHECK(validation_tests::Rule(validation_tests::Validate(OneRecord("LVLI", body), {"C-LVLI-006"}), "C-LVLI-006") == 1);
    }
}

// ---- review 2 of lvlo-grow ---------------------------------------------------------------------------------------------

// An undo or redo across a mid-session save leaves the counts judged against the plugin the session opened with.
void TestUndoAcrossSave() {
    auto start = [] { return TwoRecords("LVLI", LeveledBody(300, 44), 0x01000801, LeveledBody(300, 7), 0x01000802); };
    {  // A -> 900, B -> 801, save, undo twice, forced 7 on 801
        Fixture f(start());
        CHECK(f.ed->Apply(Op(R"({"op":"change-formid","form":"Test.esp:000801","objectId":"000900"})")).ok);
        CHECK(f.ed->Apply(Op(R"({"op":"change-formid","form":"Test.esp:000802","objectId":"000801"})")).ok);
        CHECK(SavesFine(f, "cw_us1.esp"));
        CHECK(f.ed->Undo() && f.ed->Undo());
        CHECK(ForceCount(f, "Test.esp:000801", "LLCT", 7));
        CHECK(SaveRefused(f, "cw_us1b.esp", "LLCT"));
    }
    {  // the same with one undo, forced 7 on 900
        Fixture f(start());
        CHECK(f.ed->Apply(Op(R"({"op":"change-formid","form":"Test.esp:000801","objectId":"000900"})")).ok);
        CHECK(f.ed->Apply(Op(R"({"op":"change-formid","form":"Test.esp:000802","objectId":"000801"})")).ok);
        CHECK(SavesFine(f, "cw_us2.esp"));
        CHECK(f.ed->Undo());
        CHECK(ForceCount(f, "Test.esp:000900", "LLCT", 7));
        CHECK(SaveRefused(f, "cw_us2b.esp", "LLCT"));
    }
    {  // redo after the save
        Fixture f(start());
        CHECK(f.ed->Apply(Op(R"({"op":"change-formid","form":"Test.esp:000801","objectId":"000900"})")).ok);
        CHECK(f.ed->Apply(Op(R"({"op":"change-formid","form":"Test.esp:000802","objectId":"000801"})")).ok);
        CHECK(f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000801","field":"LVLD","value":7})")).ok);
        CHECK(f.ed->Undo());
        CHECK(SavesFine(f, "cw_us3.esp"));
        CHECK(f.ed->Redo());
        CHECK(ForceCount(f, "Test.esp:000900", "LLCT", 7));
        CHECK(SaveRefused(f, "cw_us3b.esp", "LLCT"));
    }
}

// An unforced session that saves and undoes is not blamed for what the input held: the record's own wrong count, a wrong HEDR count.
void TestUndoAcrossSaveNoBlame() {
    {  // 3 LVLO under LLCT 5 in the input
        Fixture f(OneRecord("LVLI", LeveledBody(3, 5)));
        CHECK(f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"LVLD","value":7})")).ok);
        CHECK(f.ed->Apply(Op(kAddLvlo)).ok);
        CHECK(SavesFine(f, "cw_nb1.esp"));
        CHECK(f.ed->Undo());
        CHECK(f.ed->CountProblems().empty());
        CHECK(SavesFine(f, "cw_nb1b.esp"));
    }
    {
        Fixture f(OneRecord("LVLI", LeveledBody(3, 5)));
        CHECK(f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"LVLD","value":7})")).ok);
        CHECK(f.ed->Apply(Op(R"({"op":"change-formid","form":"Test.esp:000800","objectId":"000900"})")).ok);
        CHECK(SavesFine(f, "cw_nb2.esp"));
        CHECK(f.ed->Undo());
        CHECK(SavesFine(f, "cw_nb2b.esp"));
    }
    {  // the plugin's HEDR count was wrong in the input
        Fixture f(OneRecord("KYWD", Sub("EDID", Str("K"))));
        CHECK(f.ed->Apply(Op(R"({"op":"duplicate","form":"Test.esp:000800"})")).ok);
        CHECK(SavesFine(f, "cw_nb3.esp"));
        CHECK(f.ed->Undo());
        CHECK(f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"EDID","value":"Kx"})")).ok);
        CHECK(f.ed->Apply(Op(R"({"op":"duplicate","form":"Test.esp:000800"})")).ok);
        CHECK(SavesFine(f, "cw_nb3b.esp"));
        CHECK(f.ed->Undo());
        CHECK(SavesFine(f, "cw_nb3c.esp"));
    }
}

// An unsorted list of 256 entries can lose an entry: a removal never makes the list longer than it was.
void TestRemovalFromUnsorted256() {
    std::vector<int> levels;
    for (int i = 0; i < 256; ++i) levels.push_back(i % 2 ? 1 : 50 + i % 7);  // out of order in many places
    const Bytes in = OneRecord("LVLI", ListOf(0, levels));
    CHECK(Findings(in) == 1);
    Fixture f(in);
    OpResult r = f.ed->Apply(Op(R"({"op":"remove-sub","form":"Test.esp:000800","sig":"LVLO","occurrence":0})"));
    if (!r.ok) printf("  removal from an unsorted 256: %s %s\n", r.code.c_str(), r.message.c_str());
    CHECK(r.ok && LvloCount(f.Out()) == 255);
    CHECK(SavesFine(f, "cw_rm256.esp"));
    // and no add, however: the list may only shrink
    CHECK(Refused(f, f.Out(), kAddLvlo, {"LVLO", "slots"}));
    // a sorted 256 and 257 behave as before
    Fixture g(OneRecord("LVLI", LeveledBody(257, 0)));
    CHECK(g.ed->Apply(Op(R"({"op":"remove-sub","form":"Test.esp:000800","sig":"LVLO","occurrence":0})")).ok);
    CHECK(g.ed->Apply(Op(R"({"op":"remove-sub","form":"Test.esp:000800","sig":"LVLO","occurrence":0})")).ok);
}

// Nits: exactly 256 slots, the unplaced-add warning, "last K" means entries that have a form.
void TestWrapTextNits() {
    const std::vector<std::string> f = GrowthFindings("LVLI", ListOf(254, {32767, 1, 1}));
    CHECK(f.size() == 1);
    if (!f.empty()) {
        CHECK(Has(f[0], {"256 slots", "saves LLCT 0"}));
        CHECK(f[0].find("last 0 entries") == std::string::npos && f[0].find("no entries") != std::string::npos);
    }
    const std::vector<std::string> g = GrowthFindings("LVLI", ListOf(200, {100, 1, 1, 1}));
    CHECK(g.empty());
    std::vector<int> ck = {100};
    for (int i = 0; i < 199; ++i) ck.push_back(1);
    const std::vector<std::string> h = GrowthFindings("LVLI", ListOf(200, ck));
    CHECK(h.size() == 1 && Has(h[0], {"that have a form"}));
    {  // the unplaced add: below the highest level grows the array; at the highest does not
        Fixture a(OneRecord("LVLI", ListOf(2, {20, 5})));
        OpResult low = a.ed->Apply(Op(kAddLvlo));
        CHECK(low.ok && HasWarning(low, "grows the loader's array by one"));
        Fixture b(OneRecord("LVLI", ListOf(2, {20, 5})));
        OpResult high = b.ed->Apply(Op(kAddLevel60));
        CHECK(high.ok && HasWarning(high, "not sorted by level") && !HasWarning(high, "grows the loader's array by one") && HasWarning(high, "does not grow"));
    }
}

void TestRuleShipped() {
    const RuleSet& rules = validation_tests::ShippedRules();
    const ValidationRule* r = rules.Find("R-SHARED-002");
    CHECK(r && r->status == "code" && r->severity == "error");
}

// ---- review 1 ------------------------------------------------------------------------------------------------------------

// A second LLCT / IDLC does not turn the limit off: the list is judged as a whole, and a second count is refused even forced.
void TestSecondCount() {
    // LLCT
    Bytes in = OneRecord("LVLI", LeveledBody(255, 255));
    {
        Fixture f(in);
        CHECK(Refused(f, in, R"({"op":"add-sub","form":"Test.esp:000800","sig":"LLCT","raw":"00","force":true,"after":"LVLO","occurrence":100})", {"Test.esp:000800", "LLCT"}));
        Fixture g(in);
        CHECK(Refused(g, in, R"({"op":"add-sub","form":"Test.esp:000800","sig":"LLCT","raw":"00","after":"LVLO","occurrence":100})", {"LLCT"}));
    }
    {  // an input with two (100 + 155 entries): reported, and the whole list is judged: the 256th is refused unforced
        Bytes body = Join({Sub("EDID", Str("List")), Sub("LVLD", Bytes{0}), Sub("LVLF", Bytes{1}), Sub("LLCT", Bytes{100})});
        for (uint32_t i = 0; i < 100; ++i) body = Join({body, Entry(0x00012000 + i)});
        body = Join({body, Sub("LLCT", Bytes{155})});
        for (uint32_t i = 0; i < 155; ++i) body = Join({body, Entry(0x00013000 + i)});
        Bytes two = OneRecord("LVLI", body);
        CHECK(Findings(two) == 1);
        Fixture f(two);
        CHECK(Refused(f, two, kAddLvlo, {"Test.esp:000800", "LVLO", "256"}));
        Fixture g(two);
        CHECK(Refused(g, two, kAddLvloForce, {"LVLO", "256"}));
        // and a third count is refused
        Fixture h(two);
        CHECK(Refused(h, two, R"({"op":"add-sub","form":"Test.esp:000800","sig":"LLCT","raw":"00","force":true})", {"LLCT"}));
    }
    // IDLC: IDLM and PACK
    Bytes ids;
    for (uint32_t i = 0; i < 255; ++i) U32(&ids, 0x00012000 + i);
    const Bytes idles = Join({Sub("EDID", Str("X")), Sub("IDLF", Bytes{0}), Sub("IDLC", Bytes{255}), Sub("IDLT", Bytes(4, 0)), Sub("IDLA", ids)});
    for (const char* type : {"IDLM", "PACK"}) {
        Bytes rec = OneRecord(type, idles);
        Fixture f(rec);
        CHECK(Refused(f, rec, R"({"op":"add-sub","form":"Test.esp:000800","sig":"IDLC","raw":"00","force":true})", {"IDLC"}));
        Fixture g(rec);
        CHECK(Refused(g, rec, R"({"op":"add-item","form":"Test.esp:000800","sig":"IDLA","item":"Skyrim.esm:013000"})", {type, "IDLA", "IDLC", "256"}));
        Fixture h(rec);
        CHECK(Refused(h, rec, R"({"op":"add-item","form":"Test.esp:000800","sig":"IDLA","item":"Skyrim.esm:013000","force":true})", {"IDLA", "IDLC"}));
    }
    {  // an input with two IDLC / two IDLA (100 + 155): the whole list is 255, one more is refused
        Bytes a, b;
        for (uint32_t i = 0; i < 100; ++i) U32(&a, 0x00012000 + i);
        for (uint32_t i = 0; i < 155; ++i) U32(&b, 0x00013000 + i);
        Bytes two = OneRecord("IDLM", Join({Sub("EDID", Str("X")), Sub("IDLF", Bytes{0}), Sub("IDLC", Bytes{100}), Sub("IDLT", Bytes(4, 0)), Sub("IDLA", a),
                                            Sub("IDLC", Bytes{155}), Sub("IDLA", b)}));
        CHECK(Findings(two) == 1);
        Fixture f(two);
        CHECK(Refused(f, two, R"({"op":"add-item","form":"Test.esp:000800","sig":"IDLA","item":"Skyrim.esm:013000","occurrence":0})", {"IDLA", "256"}));
    }
}

// LVSP; per-run counts of 4 bytes still follow their runs; copies.
void TestMoreKinds() {
    Bytes lvsp = OneRecord("LVSP", LeveledBody(255, 255));
    Fixture f(lvsp);
    CHECK(Refused(f, lvsp, kAddLvlo, {"LVSP", "LLCT", "256"}));
    Fixture g(lvsp);
    CHECK(Refused(g, lvsp, kAddLvloForce, {"LVSP", "LLCT"}));
    {  // a quest's per-alias COCT (4 bytes): each follows its own run, no limit applies
        auto alias = [](const char* name, uint32_t item) {
            return Join({Sub("ALST", U32Bytes(0)), Sub("ALID", Str(name)), Sub("COCT", U32Bytes(1)), Sub("CNTO", Join({U32Bytes(item), U32Bytes(1)})), Sub("ALED", Bytes{})});
        };
        Fixture q(OneRecord("QUST", Join({Sub("EDID", Str("Q")), alias("A", 0x00012345), alias("B", 0x00012346)})));
        OpResult r = q.ed->Apply(Op(R"({"op":"add-sub","form":"Test.esp:000800","sig":"CNTO","raw":"4723010002000000","after":"CNTO","occurrence":1})"));
        CHECK(r.ok && NumOf(q.Out(), 0x01000800, "COCT", 0) == 1 && NumOf(q.Out(), 0x01000800, "COCT", 1) == 2);
    }
}

void TestCopiedLists() {
    const auto temp = TestTemp() / L"skqeedit_cw_copy";
    std::filesystem::create_directories(temp);
    auto put = [&](const wchar_t* name, const Bytes& b) {
        std::ofstream o(temp / name, std::ios::binary);
        o.write(reinterpret_cast<const char*>(b.data()), static_cast<std::streamsize>(b.size()));
    };
    auto pathOf = [&](const wchar_t* name) {
        std::string t;
        for (char c : (temp / name).u8string()) t += c == '\\' ? '/' : c;
        return t;
    };
    // copy-as-new from a plugin that is no master: the copy carries the finding, and cannot grow
    {
        put(L"Src.esp", OneRecord("LVLI", LeveledBody(300, 0)));
        Fixture f(OneRecord("KYWD", Sub("EDID", Str("K"))), "Target.esp");
        OpResult r = f.ed->Apply(Op(("{\"op\":\"copy-as-new\",\"from\":\"" + pathOf(L"Src.esp") + "\",\"form\":\"Src.esp:000800\"}").c_str()));
        if (!r.ok) printf("  copy-as-new: %s %s\n", r.code.c_str(), r.message.c_str());
        CHECK(r.ok && HasWarning(r, "R-SHARED-002"));
        const std::string add = "{\"op\":\"add-sub\",\"form\":\"" + r.newForm + "\",\"sig\":\"LVLO\",\"raw\":\"010000000030010001000000\"}";
        OpResult a = f.ed->Apply(Op(add.c_str()));
        CHECK(!a.ok && a.code == "count_overflow");
        const std::string addf = "{\"op\":\"add-sub\",\"form\":\"" + r.newForm + "\",\"sig\":\"LVLO\",\"raw\":\"010000000030010001000000\",\"force\":true}";
        a = f.ed->Apply(Op(addf.c_str()));
        CHECK(!a.ok && a.code == "count_overflow");
    }
    // copy-as-override of a master's over-long list: carried, and the override cannot grow past what the master holds
    {
        Bytes src = Join({Rec("TES4", 1, 0, Join({Sub("HEDR", Hedr(0.94f, 7, 0x3000))})), Group(Label("LVLI"), 0, Rec("LVLI", 0, 0x00002002, LeveledBody(256, 0)))});
        put(L"Skyrim.esm", src);
        WriteStub(temp / L"Update.esm", 1, {"Skyrim.esm"});
        Bytes targetTes4 = Join({Sub("HEDR", Hedr(1.71f, 0, 0x800)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0))});
        Fixture f(Rec("TES4", 0, 0, targetTes4));
        OpResult r = f.ed->Apply(Op(("{\"op\":\"copy-as-override\",\"from\":\"" + pathOf(L"Skyrim.esm") + "\",\"form\":\"Skyrim.esm:002002\"}").c_str()));
        if (!r.ok) printf("  copy-as-override: %s %s\n", r.code.c_str(), r.message.c_str());
        CHECK(r.ok);
        OpResult a = f.ed->Apply(Op(R"({"op":"add-sub","form":"Skyrim.esm:002002","sig":"LVLO","raw":"010000000030010001000000"})"));
        if (a.ok || a.code != "count_overflow") printf("  add to the override: ok=%d %s %s\n", a.ok ? 1 : 0, a.code.c_str(), a.message.c_str());
        CHECK(!a.ok && a.code == "count_overflow");
    }
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
}

// DEST.count (DSTD) and XRMR (XLRM): the narrow counts of class C.
void TestDerivedWidths() {
    const Bytes dstd(20, 0);
    auto acti = [&](size_t stages, uint8_t count) {
        Bytes b = Join({Sub("EDID", Str("A")), Sub("DEST", Bytes{0, 0, 0, 0, count, 0, 0, 0})});
        for (size_t i = 0; i < stages; ++i) b = Join({b, Sub("DSTD", dstd)});
        return OneRecord("ACTI", b);
    };
    const char* addDstd = R"({"op":"add-sub","form":"Test.esp:000800","sig":"DSTD","raw":"0000000000000000000000000000000000000000"})";
    const char* addDstdForce = R"({"op":"add-sub","form":"Test.esp:000800","sig":"DSTD","raw":"0000000000000000000000000000000000000000","force":true})";
    {  // 255 stages: one more is count_overflow, not count_mismatch, forced or not
        Bytes in = acti(255, 255);
        Fixture f(in);
        CHECK(Refused(f, in, addDstd, {"Test.esp:000800", "DSTD", "DEST.count", "256"}));
        Fixture g(in);
        CHECK(Refused(g, in, addDstdForce, {"DSTD", "DEST.count"}));
    }
    {  // an input with 258 (count 2): reported, shortened one at a time, never longer
        Bytes in = acti(258, 2);
        CHECK(Findings(in) == 1);
        Fixture f(in);
        OpResult r = f.ed->Apply(Op(R"({"op":"remove-sub","form":"Test.esp:000800","sig":"DSTD","occurrence":0})"));
        if (!r.ok) printf("  remove DSTD: %s %s\n", r.code.c_str(), r.message.c_str());
        CHECK(r.ok);
        CHECK(SavesFine(f, "cw_dstd.esp"));
    }
    // XLRM under XRMR's 14 bits (a reference)
    auto refr = [&](size_t rooms, uint16_t count) {
        Bytes b = Join({Sub("NAME", U32Bytes(0x20)), Sub("XRMR", Bytes{static_cast<uint8_t>(count), static_cast<uint8_t>(count >> 8)})});
        for (size_t i = 0; i < rooms; ++i) {
            const Bytes e = Sub("XLRM", U32Bytes(0x00012000 + static_cast<uint32_t>(i)));
            b.insert(b.end(), e.begin(), e.end());
        }
        return Join({b, Sub("DATA", Bytes(24, 0))});
    };
    const char* addXlrm = R"({"op":"add-sub","form":"Test.esp:000802","sig":"XLRM","raw":"47230100"})";
    const char* addXlrmForce = R"({"op":"add-sub","form":"Test.esp:000802","sig":"XLRM","raw":"47230100","force":true})";
    {
        Bytes in = crash_tests::PlacedPlugin(refr(16383, 0x3FFF));
        Fixture f(in);
        CHECK(Refused(f, in, addXlrm, {"Test.esp:000802", "XLRM", "XRMR", "16384"}));
        Fixture g(in);
        CHECK(Refused(g, in, addXlrmForce, {"XLRM", "XRMR"}));
    }
    {
        Bytes in = crash_tests::PlacedPlugin(refr(16385, 2));
        CHECK(Findings(in) == 1);
        Fixture f(in);
        OpResult r = f.ed->Apply(Op(R"({"op":"remove-sub","form":"Test.esp:000802","sig":"XLRM","occurrence":0})"));
        if (!r.ok) printf("  remove XLRM: %s %s\n", r.code.c_str(), r.message.c_str());
        CHECK(r.ok);
        CHECK(SavesFine(f, "cw_xlrm.esp"));
    }
}

// Removing one ESCE of a list of 32,768 to 65,535 whose count was true: the save takes it (the count cannot say the new length either).
void TestLongEsceRemoval() {
    Bytes in = OneRecord("MGEF", MgefBody(40000, 40000));
    Fixture f(in);
    OpResult r = f.ed->Apply(Op(R"({"op":"remove-sub","form":"Test.esp:000800","sig":"ESCE","occurrence":0})"));
    CHECK(r.ok);
    CHECK(f.ed->CountProblems().empty());
    CHECK(SavesFine(f, "cw_esce_long.esp"));
}

// One cause, one finding of the rule; the count's own finding says what the count holds and how to fix it.
void TestFindingWording() {
    Bytes in = OneRecord("LVLI", LeveledBody(256, 0));
    CheckReport r = CheckOf(in);
    size_t rule = 0, c004 = 0;
    for (const Finding& f : r.findings) {
        rule += f.code == "R-SHARED-002";
        c004 += f.code == "C-LVLI-004";
    }
    CHECK(c004 == 0);
    for (const Finding& f : CountFindings(r)) CHECK(f.game.find("C-LVLI-004") == std::string::npos);
    CHECK(Findings(in) == 1);
    // MGEF's message does not use the 1-byte wording
    Bytes mgef = OneRecord("MGEF", MgefBody(32768, 0x7FFF));
    for (const Finding& f : validation_tests::Validate(mgef, {"R-SHARED-002"}).findings) {
        if (!(f.what.find("say 0") == std::string::npos && (f.what + f.game).find("Creation Kit") != std::string::npos)) printf("  mgef finding: what=%s game=%s\n", f.what.c_str(), f.game.c_str());
        CHECK(f.what.find("say 0") == std::string::npos && (f.what + f.game).find("Creation Kit") != std::string::npos);
    }
    // a KWDA that is not whole entries: a fix text that fits, a game text that is not "no game read"
    Bytes kw = OneRecord("MISC", Join({Sub("EDID", Str("M")), Sub("KSIZ", U32Bytes(1)), Sub("KWDA", Bytes{1, 2, 3, 4, 5, 6}), Sub("DATA", Bytes(8, 0))}));
    bool saw = false;
    for (const Finding& f : CountFindings(CheckOf(kw)))
        if (f.field == "KWDA") {
            saw = true;
            CHECK(f.game.find("no game read") == std::string::npos && f.noFix.find("by hand") == std::string::npos && f.noFix.find("raw") != std::string::npos);
        }
    CHECK(saw);
    // IDLC: the game's read is named
    Bytes idl = OneRecord("IDLM", Join({Sub("EDID", Str("X")), Sub("IDLF", Bytes{0}), Sub("IDLC", Bytes{3}), Sub("IDLT", Bytes(4, 0)), Sub("IDLA", U32Bytes(0x00012345))}));
    bool sawIdlc = false;
    for (const Finding& f : CountFindings(CheckOf(idl)))
        if (f.field == "IDLC") {
            sawIdlc = true;
            CHECK(f.game.find("no game read") == std::string::npos && f.game.find("IDLC x 4") != std::string::npos);
        }
    CHECK(sawIdlc);
}

}  // namespace cw_tests

void RunCountWidthTests() {
    cw_tests::TestLeveledListAt255();
    cw_tests::TestInputOverLong();
    cw_tests::TestTwoByteCount();
    cw_tests::TestOtherPaths();
    cw_tests::TestCopies();
    cw_tests::TestRefusalJournaled();
    cw_tests::TestKeywordCount();
    cw_tests::TestSecondCount();
    cw_tests::TestMoreKinds();
    cw_tests::TestCopiedLists();
    cw_tests::TestDerivedWidths();
    cw_tests::TestLongEsceRemoval();
    cw_tests::TestFindingWording();
    cw_tests::TestOnlyShrinks();
    cw_tests::TestWarnsWhileOver();
    cw_tests::TestWarnsOnOpen();
    cw_tests::TestHolderMissing();
    cw_tests::TestForcedCountOfOverLong();
    cw_tests::TestTwoCountsWayOut();
    cw_tests::TestScanTypes();
    cw_tests::TestWarnsAfterIdOps();
    cw_tests::TestSmallSecondCount();
    cw_tests::TestSaveWording();
    cw_tests::TestApplyWarningsOnce();
    cw_tests::TestListWording();
    cw_tests::TestLongEsceAfterIdOps();
    cw_tests::TestForcedCountBaseline();
    cw_tests::TestOverflowWording();
    cw_tests::TestUndoTakesNotes();
    cw_tests::TestApplyLastWarning();
    cw_tests::TestForcedAwayAndBack();
    cw_tests::TestNotesFollowTheRecord();
    cw_tests::TestInheritedUndone();
    cw_tests::TestWarningKeys();
    cw_tests::TestGrowthCkRun();
    cw_tests::TestGrowthWithinTheLimit();
    cw_tests::TestGrowthOps();
    cw_tests::TestSortedAddAt254();
    cw_tests::TestCopyOntoVacatedId();
    cw_tests::TestForcedCountAfterSave();
    cw_tests::TestWrapSimulation();
    cw_tests::TestUnsignedLevels();
    cw_tests::TestFormIdZeroSlots();
    cw_tests::TestGrowthNits();
    cw_tests::TestUndoAcrossSave();
    cw_tests::TestUndoAcrossSaveNoBlame();
    cw_tests::TestRemovalFromUnsorted256();
    cw_tests::TestWrapTextNits();
    cw_tests::TestRuleShipped();
}
