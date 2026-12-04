// Tests that a counted list never grows past what its count field can say (R-SHARED-002, counts.h CountOverflows):
// included by test_edit.cpp inside its namespace, after the journal tests (it uses their helpers).

namespace cw_tests {

const char* const kForm = "Test.esp:000800";

Bytes Entry(uint32_t id) { return Sub("LVLO", Join({Bytes{1, 0, 0, 0}, U32Bytes(id), Bytes{1, 0, 0, 0}})); }

// A leveled list of `n` entries whose LLCT says `llct`.
Bytes LeveledBody(size_t n, uint8_t llct) {
    Bytes b = Join({Sub("EDID", Str("List")), Sub("LVLD", Bytes{0}), Sub("LVLF", Bytes{1}), Sub("LLCT", Bytes{llct})});
    for (uint32_t i = 0; i < n; ++i) b = Join({b, Entry(0x00012000 + i)});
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
        // back to what the input held is not worse; past it is refused
        CHECK(f.ed->Apply(Op(kAddLvlo)).ok);
        CHECK(Refused(f, f.Out(), kAddLvlo, {"LVLO", "258"}));
    }
}

// A 2-byte count: MGEF's counter_effect_count (a signed 16-bit number: 32,767 at most, 65,535 for no reading of it).
Bytes MgefBody(size_t escs, uint16_t count) {
    Bytes b = Join({Sub("EDID", Str("Effect")), Sub("DATA", MgefData(count))});
    for (size_t i = 0; i < escs; ++i) b = Join({b, Sub("ESCE", U32Bytes(0x00012000 + static_cast<uint32_t>(i)))});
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

void TestRuleShipped() {
    const RuleSet& rules = validation_tests::ShippedRules();
    const ValidationRule* r = rules.Find("R-SHARED-002");
    CHECK(r && r->status == "code" && r->severity == "error");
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
    cw_tests::TestRuleShipped();
}
