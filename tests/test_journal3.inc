// Tests of the journal's refusals (edit/journal.h, "Refusals"): a refused op, a refused save, a refusal in a dry run, the log's
// --status and --code filters, the rollback plan and journals from before the status field. Included by test_edit.cpp.

namespace jn {

const char* const kBadColour = R"({"op":"set","form":"Skyrim.esm:000900","field":"CNAM[1]","value":256})";

// A plugin to apply to, with the ops files, in a fresh folder.
struct Cli {
    std::filesystem::path dir;
    Bytes in;
    std::wstring base, j;
    explicit Cli(const char* name) {
        dir = Folder(name);
        in = SamplePlugin();
        WriteBytes(dir / L"Test.esp", in);
        base = L"apply " + Q(dir / L"Test.esp") + L" ";
        j = L"--journal " + Q(dir / L"journal");
    }
    void Ops(const char* file, const std::string& json) { WriteText(dir / file, json); }
    Value Run(const char* ops, const std::wstring& rest) { return RunJson(base + L"--ops " + Q(dir / ops) + L" " + rest + L" " + j); }
};

const Value& HeaderOf(const Value& group) { return *group.Find("op"); }

}  // namespace jn

// A refused set is one group with the code and the message, the op as given and the input's SHA-256: no entries, no output.
void TestJournalRefusedOp() {
    using namespace jn;
    Cli c("refused_op");
    c.Ops("bad.json", std::string("[") + kBadColour + "]");
    Value r = c.Run("bad.json", L"--out " + Q(c.dir / L"x.esp"));
    CHECK(!OkOf(r) && !std::filesystem::exists(c.dir / L"x.esp"));
    auto g = Groups(c.dir);
    CHECK(g.size() == 1);
    if (g.size() != 1) return;
    const Value& h = HeaderOf(g[0]);
    CHECK(StrAt(h, "status") == "refused" && StrAt(h, "code") == "bad_value" && !StrAt(h, "message").empty());
    CHECK(StrAt(h, "op_name") == "set" && StrAt(*h.Find("op"), "field") == "CNAM[1]" && h.Find("op")->Find("value")->AsInt() == 256);  // the op as given
    CHECK(StrAt(h, "input_sha256") == JournalSha256(c.in.data(), c.in.size()) && StrAt(h, "plugin") == "Test.esp");
    CHECK(StrAt(h, "how") == "apply" && !StrAt(h, "batch").empty() && !StrAt(h, "time").empty() && StrAt(h, "skqeedit").size() > 0);
    CHECK(h.Find("seq")->AsInt() == 1 && h.Find("batch_size")->AsInt() == 1);
    CHECK(h.Find("not_saved") && h.Find("not_saved")->Items().empty());
    CHECK(!h.Find("dry_run") && !h.Find("output") && !h.Find("output_sha256"));
    CHECK(h.Find("entries")->AsInt() == 0 && g[0].Find("entries")->Items().empty());
    size_t n = 0;
    CHECK(GroupsWhole(Lines(c.dir), &n) && n == 1);  // with its commit line
    // the flag form is journaled the same way, as "flag"
    Value r2 = RunJson(L"set " + Q(c.dir / L"Test.esp") + L" --form Skyrim.esm:000900 --field CNAM[1] --value 256 --out " + Q(c.dir / L"y.esp") + L" " + c.j);
    CHECK(!OkOf(r2));
    auto g2 = Groups(c.dir);
    CHECK(g2.size() == 2 && StrAt(HeaderOf(g2.back()), "how") == "flag" && StrAt(HeaderOf(g2.back()), "code") == "bad_value");
    // the log: text, JSON status, CSV columns
    Log t = Query(c.dir, {});
    CHECK(t.rc == 0 && t.out.find("[REFUSED bad_value]") != std::string::npos && t.out.find("refused (bad_value): ") != std::string::npos);
    Log csv = Query(c.dir, {L"--csv"});
    CHECK(csv.rc == 0 && csv.out.find(",torn,status,code,dry_run,message\n") != std::string::npos && csv.out.find(",refused,bad_value,,") != std::string::npos);
}

// An op refused inside a batch: one group for the refused op, the batch marked refused, the ops before it listed as not saved.
void TestJournalRefusedInBatch() {
    using namespace jn;
    Cli c("refused_batch");
    c.Ops("ops.json", std::string("[") + R"({"op":"set","form":"Test.esp:000800","field":"FULL","value":"One"},)" +
                          R"({"op":"set","form":"Test.esp:000800","field":"FULL","value":"Two"},)" + kBadColour + "," + R"({"op":"add-record","type":"KYWD","edid":"Never"})" + "]");
    Value r = c.Run("ops.json", L"--out " + Q(c.dir / L"x.esp"));
    CHECK(!OkOf(r) && !std::filesystem::exists(c.dir / L"x.esp"));
    auto g = Groups(c.dir);
    CHECK(g.size() == 1);  // the first two were not saved: no group of theirs
    if (g.size() != 1) return;
    const Value& h = HeaderOf(g[0]);
    CHECK(StrAt(h, "status") == "refused" && StrAt(h, "code") == "bad_value" && h.Find("seq")->AsInt() == 3 && h.Find("batch_size")->AsInt() == 4);
    const Value* ns = h.Find("not_saved");
    CHECK(ns && ns->Items().size() == 2);
    if (ns && ns->Items().size() == 2) {
        CHECK(StrAt(ns->Items()[0], "value") == "One" && StrAt(ns->Items()[1], "value") == "Two");  // as given, in order
    }
    CHECK(g[0].Find("entries")->Items().empty());
    CHECK(Query(c.dir, {}).out.find("not saved: 2 other op(s)") != std::string::npos);
}

// A save that is refused: the output exists and there is no --overwrite.
void TestJournalRefusedSave() {
    using namespace jn;
    Cli c("refused_save");
    c.Ops("ops.json", R"([{"op":"set","form":"Test.esp:000800","field":"FULL","value":"Zed"},{"op":"set","form":"Test.esp:000800","field":"FULL","value":"Zee"}])");
    WriteBytes(c.dir / L"taken.esp", c.in);
    Value r = c.Run("ops.json", L"--out " + Q(c.dir / L"taken.esp"));
    CHECK(!OkOf(r) && !StrAt(r, "save_error").empty() && ReadBytes(c.dir / L"taken.esp") == c.in);
    auto g = Groups(c.dir);
    CHECK(g.size() == 1);
    if (g.size() != 1) return;
    const Value& h = HeaderOf(g[0]);
    CHECK(StrAt(h, "status") == "save_refused" && StrAt(h, "code") == "save_refused" && StrAt(h, "message") == StrAt(r, "save_error"));
    CHECK(StrAt(h, "op_name") == "save" && StrAt(*h.Find("op"), "output").find("taken.esp") != std::string::npos);
    CHECK(h.Find("not_saved") && h.Find("not_saved")->Items().size() == 2 && h.Find("batch_size")->AsInt() == 2);
    CHECK(!h.Find("dry_run") && !h.Find("output") && g[0].Find("entries")->Items().empty());
    CHECK(Query(c.dir, {}).out.find("[SAVE REFUSED save_refused]") != std::string::npos);
    size_t n = 0;
    CHECK(GroupsWhole(Lines(c.dir), &n) && n == 1);
}

// A refusal in a dry run is journaled, marked dry_run; a dry run that goes through writes nothing.
void TestJournalRefusedDryRun() {
    using namespace jn;
    Cli c("refused_dry");
    c.Ops("ok.json", R"([{"op":"set","form":"Test.esp:000800","field":"FULL","value":"Zed"}])");
    c.Ops("bad.json", std::string("[") + kBadColour + "]");
    CHECK(OkOf(c.Run("ok.json", L"--dry-run")) && Lines(c.dir).empty());
    CHECK(!OkOf(c.Run("bad.json", L"--dry-run")));
    auto g = Groups(c.dir);
    CHECK(g.size() == 1);
    if (g.size() != 1) return;
    const Value& h = HeaderOf(g[0]);
    CHECK(StrAt(h, "status") == "refused" && StrAt(h, "code") == "bad_value" && h.Find("dry_run") && h.Find("dry_run")->kind() == Value::Kind::Bool && h.Find("dry_run")->AsBool());
    CHECK(Query(c.dir, {}).out.find("(dry run)") != std::string::npos);
    CHECK(Query(c.dir, {L"--csv"}).out.find(",refused,bad_value,dry_run,") != std::string::npos);
}

// --no-journal writes nothing, refusals included; a journal that cannot be written is a warning.
void TestJournalRefusedNoJournal() {
    using namespace jn;
    Cli c("refused_nojournal");
    c.Ops("bad.json", std::string("[") + kBadColour + "]");
    c.Ops("ok.json", R"([{"op":"set","form":"Test.esp:000800","field":"FULL","value":"Zed"}])");
    WriteBytes(c.dir / L"taken.esp", c.in);
    CHECK(!OkOf(c.Run("bad.json", L"--out " + Q(c.dir / L"x.esp") + L" --no-journal")));
    CHECK(!OkOf(c.Run("bad.json", L"--dry-run --no-journal")));
    CHECK(!OkOf(c.Run("ok.json", L"--out " + Q(c.dir / L"taken.esp") + L" --no-journal")));
    CHECK(Lines(c.dir).empty());
    // a journal that cannot be written: the refusal stands, with a warning, and no failure of its own
    WriteText(c.dir / L"afile", "this is a file, not a folder");
    Value r = RunJson(c.base + L"--ops " + Q(c.dir / L"bad.json") + L" --out " + Q(c.dir / L"x.esp") + L" --journal " + Q(c.dir / L"afile"));
    CHECK(!OkOf(r) && StrAt(r, "code").empty());
    const Value* results = r.Find("results");
    CHECK(results && !results->Items().empty() && StrAt(results->Items().back(), "code") == "bad_value");
    CHECK(results && results->Items().back().Find("warnings") && !results->Items().back().Find("warnings")->Items().empty());
    // in-process
    JournalConfig().folder = (c.dir / L"afile").wstring();
    JournalConfig().enabled = true;
    JournalRefusal jr;
    jr.code = "bad_value";
    jr.op = Op(kBadColour);
    jr.how = "apply";
    jr.input = (c.dir / L"Test.esp").wstring();
    CHECK(!JournalRefused(jr).empty());
    JournalConfig().enabled = false;
    CHECK(JournalRefused(jr).empty());
    JournalConfig().enabled = true;
    JournalConfig().folder.clear();
}

// A journal with saved groups, a refused op and a refused save.
static void MakeMixedJournal(jn::Cli* c, Bytes* out) {
    using namespace jn;
    c->Ops("ok.json", R"([{"op":"set","form":"Test.esp:000800","field":"FULL","value":"Zed"}])");
    c->Ops("bad.json", std::string("[") + kBadColour + "]");
    c->Ops("badform.json", R"([{"op":"set","form":"Test.esp:00FFFF","field":"FULL","value":"Zed"}])");
    CHECK(OkOf(c->Run("ok.json", L"--out " + Q(c->dir / L"ok.esp"))));
    *out = ReadBytes(c->dir / L"ok.esp");
    CHECK(!OkOf(c->Run("bad.json", L"--out " + Q(c->dir / L"x.esp"))));
    CHECK(!OkOf(c->Run("badform.json", L"--out " + Q(c->dir / L"x.esp"))));
    CHECK(!OkOf(c->Run("ok.json", L"--out " + Q(c->dir / L"ok.esp"))));  // the output exists: a refused save
}

// log --status and --code, alone and combined.
void TestJournalRefusedFilters() {
    using namespace jn;
    Cli c("refused_filters");
    Bytes out;
    MakeMixedJournal(&c, &out);
    CHECK(Count(c.dir, {}) == 4);
    CHECK(Count(c.dir, {L"--status", L"saved"}) == 1);
    CHECK(Count(c.dir, {L"--status", L"refused"}) == 3);  // refused ops and refused saves
    CHECK(Count(c.dir, {L"--status", L"save_refused"}) == 1);
    CHECK(Count(c.dir, {L"--code", L"bad_value"}) == 1);
    CHECK(Count(c.dir, {L"--code", L"save_refused"}) == 1);
    CHECK(Count(c.dir, {L"--code", L"not_found"}) == 1);
    CHECK(Count(c.dir, {L"--status", L"refused", L"--code", L"bad_value"}) == 1);
    CHECK(Count(c.dir, {L"--status", L"refused", L"--op", L"set"}) == 2);
    CHECK(Count(c.dir, {L"--status", L"saved", L"--code", L"bad_value"}) == 0);
    CHECK(Query(c.dir, {L"--status", L"saved", L"--code", L"bad_value"}).rc == 1);
    CHECK(Count(c.dir, {L"--status", L"refused", L"--last", L"1"}) == 1);
    CHECK(Query(c.dir, {L"--status", L"nonsense"}).rc == 2);
    // every group in JSON has a status
    for (const Value& g : Groups(c.dir)) CHECK(!StrAt(HeaderOf(g), "status").empty());
    // the CSV status column
    Log csv = Query(c.dir, {L"--csv", L"--status", L"saved"});
    CHECK(csv.out.find(",saved,,,") != std::string::npos && csv.out.find(",refused,") == std::string::npos);
}

// The rollback plan leaves refused groups out; with only refused ones selected there is no plan.
void TestJournalRefusedRollbackPlan() {
    using namespace jn;
    Cli c("refused_plan");
    Bytes out;
    MakeMixedJournal(&c, &out);
    bool ok = false;
    CHECK(RolledBack(c.dir, {}, out, &ok) == c.in && ok);  // the saved op is rolled back although refused groups came after it
    Log l = Query(c.dir, {L"--rollback-plan"});
    CHECK(l.rc == 0 && l.err.find("3 refused group(s) left out of the plan") != std::string::npos);
    Log only = Query(c.dir, {L"--status", L"refused", L"--rollback-plan"});
    CHECK(only.rc == 1 && only.out.empty() && only.err.find("only refused groups were selected") != std::string::npos);
    Log byCode = Query(c.dir, {L"--code", L"bad_value", L"--rollback-plan"});
    CHECK(byCode.rc == 1 && byCode.out.empty());
}

// A journal written before the status field existed reads as saved.
void TestJournalOldJournalWithoutStatus() {
    using namespace jn;
    auto dir = Folder("refused_old");
    Bytes in = SamplePlugin();
    Saved s = Apply(in, {R"({"op":"set","form":"Test.esp:000800","field":"FULL","value":"Old"})"}, dir);
    CHECK(s.ok);
    // strip the field from the file, as the earlier writer left it
    std::vector<std::filesystem::path> files;
    for (const auto& de : std::filesystem::directory_iterator(dir / L"journal"))
        if (de.path().extension() == L".jsonl") files.push_back(de.path());
    CHECK(files.size() == 1);
    if (files.size() != 1) return;
    std::string text;
    {
        std::ifstream f(files[0], std::ios::binary);
        text.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    }
    const size_t at = text.find("\"status\":\"saved\",");
    CHECK(at != std::string::npos);
    if (at == std::string::npos) return;
    text.erase(at, std::strlen("\"status\":\"saved\","));
    {
        std::ofstream f(files[0], std::ios::binary | std::ios::trunc);
        f.write(text.data(), static_cast<std::streamsize>(text.size()));
    }
    CHECK(text.find("\"status\"") == std::string::npos);
    auto g = Groups(dir);
    CHECK(g.size() == 1 && StrAt(HeaderOf(g[0]), "status") == "saved");
    CHECK(Count(dir, {L"--status", L"saved"}) == 1);
    CHECK(Query(dir, {L"--status", L"refused"}).rc == 1);
    CHECK(Query(dir, {L"--csv"}).out.find(",saved,,,") != std::string::npos);
    CHECK(Query(dir, {}).out.find("REFUSED") == std::string::npos);
    bool ok = false;
    CHECK(RolledBack(dir, {}, s.out, &ok) == in && ok);
}

void TestJournalRefusals() {
    TestJournalRefusedOp();
    TestJournalRefusedInBatch();
    TestJournalRefusedSave();
    TestJournalRefusedDryRun();
    TestJournalRefusedNoJournal();
    TestJournalRefusedFilters();
    TestJournalRefusedRollbackPlan();
    TestJournalOldJournalWithoutStatus();
}
