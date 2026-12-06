// Journal tests, part 2 (the review's findings): included by test_edit.cpp after test_journal.inc, inside its namespace.

namespace jn {

// A plugin with n KYWD records of its own, 000900 up.
Bytes KywdPlugin(int n, uint32_t base = 0x900) {
    Bytes recs;
    for (int i = 0; i < n; ++i) {
        const std::string edid = "Kw" + std::to_string(i);
        recs = Join({recs, Rec("KYWD", 0, 0x01000000 + base + i, Join({Sub("EDID", Str(edid.c_str())), Sub("CNAM", Bytes{1, 2, 3, 4})}))});
    }
    return Join({Rec("TES4", 0, 0, Join({Sub("HEDR", Hedr(1.71f, static_cast<uint32_t>(n + 1), base + n)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0))})),
                 Group(Label("KYWD"), 0, recs)});
}

std::vector<std::filesystem::path> JournalFiles(const std::filesystem::path& dir) {
    std::vector<std::filesystem::path> files;
    std::error_code ec;
    if (std::filesystem::exists(dir / L"journal", ec))
        for (const auto& de : std::filesystem::directory_iterator(dir / L"journal", ec))
            if (de.path().extension() == L".jsonl") files.push_back(de.path());
    std::sort(files.begin(), files.end());
    return files;
}

}  // namespace jn

// H1: a rollback plan is refused when the file is not as the ops left it, or the ops are not the latest of that file; force overrides.
void TestJournalPlanChecksTheFile() {
    using namespace jn;
    Bytes in = SamplePlugin();
    {
        auto dir = Folder("h1a");
        Saved s = Apply(in, {R"({"op":"set","form":"Test.esp:000800","field":"FULL","value":"One"})"}, dir);
        CHECK(s.ok);
        Log l = Query(dir, {L"--rollback-plan", L"--out", (dir / L"plan.json").wstring()});
        CHECK(l.rc == 0);
        // the plan on the file as it was left: refused nowhere, and it puts the input back
        WriteBytes(dir / L"Test.esp", s.out);
        Value r = RunJson(L"apply " + Q(dir / L"Test.esp") + L" --ops " + Q(dir / L"plan.json") + L" --out " + Q(dir / L"back.esp") + L" --no-journal");
        CHECK(OkOf(r) && ReadBytes(dir / L"back.esp") == in);
        // the plan on a file changed since: refused
        Fixture f(s.out);
        CHECK(f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"EDID","value":"ChangedLater"})")).ok);
        WriteBytes(dir / L"later.esp", f.Out());
        r = RunJson(L"apply " + Q(dir / L"later.esp") + L" --ops " + Q(dir / L"plan.json") + L" --out " + Q(dir / L"back2.esp") + L" --no-journal");
        CHECK(!OkOf(r) && !std::filesystem::exists(dir / L"back2.esp"));
        // force on the op passes it, with a warning
        const Bytes planBytes = ReadBytes(dir / L"plan.json");
        Value plan = Json(std::string(planBytes.begin(), planBytes.end()));
        for (Value& op : plan.Items()) op.Set("force", Value::Bool(true));
        std::string text;
        WriteJson(plan, &text);
        WriteText(dir / L"plan_force.json", text);
        r = RunJson(L"apply " + Q(dir / L"later.esp") + L" --ops " + Q(dir / L"plan_force.json") + L" --out " + Q(dir / L"back3.esp") + L" --no-journal");
        CHECK(OkOf(r) && std::filesystem::exists(dir / L"back3.esp") && r.Find("results") && !r.Find("results")->Items().empty() &&
              r.Find("results")->Items()[0].Find("warnings"));
        // the same plan on the wrong file entirely
        WriteBytes(dir / L"other.esp", KywdPlugin(2));
        r = RunJson(L"apply " + Q(dir / L"other.esp") + L" --ops " + Q(dir / L"plan.json") + L" --out " + Q(dir / L"back4.esp") + L" --no-journal");
        CHECK(!OkOf(r));
    }
    {
        // the file on disk changed after the journal: no plan, unless forced
        auto dir = Folder("h1b");
        Saved s = Apply(in, {R"({"op":"set","form":"Test.esp:000800","field":"FULL","value":"One"})"}, dir);
        Bytes changed = s.out;
        changed.push_back(0);
        WriteBytes(dir / L"out.esp", changed);
        Log l = Query(dir, {L"--rollback-plan"});
        CHECK(l.rc == 2 && l.err.find("SHA-256") != std::string::npos);
        CHECK(Query(dir, {L"--rollback-plan", L"--force"}).rc == 0);
    }
    {
        // not the latest ops of the file: a later save wrote the same output; or a gap in the selection
        auto dir = Folder("h1c");
        Saved a = Apply(in, {R"({"op":"set","form":"Test.esp:000800","field":"FULL","value":"First"})"}, dir);
        Saved b;
        {
            JournalConfig().folder = JournalOf(dir);
            Fixture f(a.out);
            f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"FULL","value":"Second"})"));
            SaveOptions so;
            so.overwrite = true;
            std::string err;
            CHECK(f.ed->Save((dir / L"out.esp").wstring(), so, &err));
            JournalSaveInfo ji;
            ji.how = "apply";
            ji.input = (dir / L"in.esp").wstring();
            ji.output = (dir / L"out.esp").wstring();
            CHECK(JournalSaved(*f.ed, ji).empty());
        }
        auto g = Groups(dir);
        CHECK(g.size() == 2);
        if (g.size() == 2) {
            Log l = Query(dir, {L"--rollback-plan", L"--op-id", W(StrAt(*g[0].Find("op"), "op_id"))});
            CHECK(l.rc == 2 && l.err.find("latest") != std::string::npos);
            CHECK(Query(dir, {L"--rollback-plan", L"--op-id", W(StrAt(*g[1].Find("op"), "op_id"))}).rc == 0);
            CHECK(Query(dir, {L"--rollback-plan", L"--op-id", W(StrAt(*g[0].Find("op"), "op_id")), L"--force"}).rc == 0);
        }
    }
}

// H2: a reorder inside a group has an entry and a plan that puts the order back.
void TestJournalReorder() {
    using namespace jn;
    Bytes in = KywdPlugin(4);
    auto dir = Folder("h2");
    Saved s = Apply(in, {R"({"op":"move-record","form":"Test.esp:000902","to":"first"})"}, dir);
    CHECK(s.ok && s.res[0].ok && s.out != in);
    auto g = Groups(dir);
    CHECK(g.size() == 1);
    if (g.size() == 1) {
        CHECK(g[0].Find("op")->Find("entries")->AsInt() > 0);
        const Value* order = nullptr;
        for (const Value& e : g[0].Find("entries")->Items())
            if (StrAt(e, "kind") == "order") order = &e;
        CHECK(order != nullptr);
    }
    bool ok = false;
    CHECK(RolledBack(dir, {}, s.out, &ok) == in && ok);
}

// H3: a group cut short is listed as torn and never planned; the next group is not swallowed.
void TestJournalTornGroup() {
    using namespace jn;
    Bytes in = SamplePlugin();
    auto dir = Folder("h3");
    Saved a = Apply(in, {R"({"op":"set","form":"Test.esp:000800","field":"FULL","value":"One"})"}, dir);
    Saved b = Apply(in, {R"({"op":"set","form":"Test.esp:000800","field":"FULL","value":"Two"})", R"({"op":"add-record","type":"KYWD","edid":"Torn"})"}, dir);
    CHECK(a.ok && b.ok);
    auto files = JournalFiles(dir);
    CHECK(files.size() == 1);
    if (files.size() != 1) return;
    Bytes data = ReadBytes(files[0]);
    // cut inside the last group: 60% of it
    const std::string text(data.begin(), data.end());
    const size_t lastHeader = text.rfind("{\"line\":\"op\"");
    CHECK(lastHeader != std::string::npos);
    const size_t cut = lastHeader + (text.size() - lastHeader) * 6 / 10;
    {
        std::ofstream o(files[0], std::ios::binary | std::ios::trunc);
        o.write(text.data(), static_cast<std::streamsize>(cut));
    }
    Saved c = Apply(in, {R"({"op":"set","form":"Test.esp:000800","field":"FULL","value":"Three"})"}, dir);
    CHECK(c.ok);
    auto g = Groups(dir);
    CHECK(g.size() == 4);  // one, the two cut ones (the first of them whole), three
    size_t torn = 0;
    for (const Value& x : g) {
        const Value* t = x.Find("op")->Find("torn");
        torn += t && t->kind() == Value::Kind::Bool && t->AsBool();
    }
    CHECK(torn >= 1);
    Log l = Query(dir, {});
    CHECK(l.err.find("torn") != std::string::npos);
    bool anyTorn = false;
    for (const Value& x : g) {
        const Value* t = x.Find("op")->Find("torn");
        if (t && t->AsBool()) {
            anyTorn = true;
            Log p = Query(dir, {L"--rollback-plan", L"--op-id", W(StrAt(*x.Find("op"), "op_id"))});
            CHECK(p.rc == 2 && p.err.find("torn") != std::string::npos);
        }
    }
    CHECK(anyTorn);
    // the last group is whole and found
    CHECK(StrAt(*g.back().Find("op")->Find("op"), "value") == "Three");
    // every group ends with its commit line
    size_t whole = 0;
    {
        const Bytes d2 = ReadBytes(files[0]);
        const std::string t2(d2.begin(), d2.end());
        for (size_t p = t2.find("\"line\":\"end\""); p != std::string::npos; p = t2.find("\"line\":\"end\"", p + 1)) ++whole;
        CHECK(!t2.empty() && t2.back() == '\n');
    }
    CHECK(whole >= 2);
}

// H4: check --fix fixes something and journals it.
void TestJournalCheckFix() {
    using namespace jn;
    auto dir = Folder("h4");
    Fixture f(SamplePlugin());
    CHECK(f.ed->Apply(Op(R"({"op":"add-master","name":"Update.esm","at":"end"})")).ok);
    WriteBytes(dir / L"Test.esp", f.Out());
    const std::wstring j = L"--journal " + Q(dir / L"journal");
    const std::string out = RunSkqeedit(L"check " + Q(dir / L"Test.esp") + L" --fix MASTER_UNUSED --out " + Q(dir / L"fixed.esp") + L" " + j);
    CHECK(out.find("fix: saved") != std::string::npos);
    auto g = Groups(dir);
    CHECK(g.size() == 1);
    if (g.size() == 1) {
        CHECK(StrAt(*g[0].Find("op"), "how") == "check --fix" && StrAt(*g[0].Find("op"), "op_name") == "clean-masters");
        CHECK(Entry(g[0], "masters", nullptr) != nullptr);
    }
}

// H5: an op that changes many records is journaled record by record, with a snapshot to restore.
void TestJournalRecordLevel() {
    using namespace jn;
    Bytes in = KywdPlugin(12);
    auto dir = Folder("h5");
    const size_t keep = JournalConfig().recordLevelAbove;
    JournalConfig().recordLevelAbove = 5;
    Saved s = Apply(in, {R"({"op":"set","type":"KYWD","field":"CNAM","value":"raw:09080706"})"}, dir);
    JournalConfig().recordLevelAbove = keep;
    CHECK(s.ok && s.res[0].ok && s.out != in);
    auto g = Groups(dir);
    CHECK(g.size() == 1);
    if (g.size() != 1) return;
    const Value& h = *g[0].Find("op");
    CHECK(StrAt(h, "mode") == "records" && !StrAt(h, "snapshot").empty() && !StrAt(h, "snapshot_sha256").empty());
    size_t records = 0, values = 0, hexes = 0;
    for (const Value& e : g[0].Find("entries")->Items()) {
        records += StrAt(e, "kind") == "record";
        values += StrAt(e, "kind") == "value" || StrAt(e, "kind") == "sub";
        hexes += e.Find("before_hex") != nullptr || e.Find("after_hex") != nullptr;
    }
    CHECK(records == 12 && values == 0 && hexes == 0);
    // which subrecords changed, and asked
    for (const Value& e : g[0].Find("entries")->Items()) {
        const Value* subs = e.Find("subs");
        CHECK(subs && subs->kind() == Value::Kind::List && subs->Items().size() == 1 && subs->Items()[0].AsString() == "CNAM");
        CHECK(StrAt(e, "cause") == "asked");
        break;
    }
    // the snapshot is a file, and the plan restores it
    const std::filesystem::path blob = std::filesystem::path(JournalOf(dir)) / std::filesystem::u8path(StrAt(h, "snapshot"));
    CHECK(std::filesystem::exists(blob));
    bool ok = false;
    CHECK(RolledBack(dir, {}, s.out, &ok) == in && ok);
    // a plan on another file is refused (the snapshot restore is checked against the after SHA too)
    WriteBytes(dir / L"Test.esp", s.out);
    Log l = Query(dir, {L"--rollback-plan", L"--out", (dir / L"plan.json").wstring()});
    CHECK(l.rc == 0);
    Fixture f(s.out);
    f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000900","field":"EDID","value":"Changed"})"));
    WriteBytes(dir / L"later.esp", f.Out());
    Value r = RunJson(L"apply " + Q(dir / L"later.esp") + L" --ops " + Q(dir / L"plan.json") + L" --out " + Q(dir / L"back.esp") + L" --no-journal");
    CHECK(!OkOf(r));
    // a small op in the same journal stays field by field
    Saved t = Apply(in, {R"({"op":"set","form":"Test.esp:000900","field":"CNAM","value":"raw:01010101"})"}, dir);
    CHECK(t.ok);
    auto g2 = Groups(dir, {L"--last", L"1"});
    CHECK(g2.size() == 1 && StrAt(*g2[0].Find("op"), "mode") != "records" && Entry(g2[0], "value", nullptr) != nullptr);
}

// M1: an undo after a save, then a save, is journaled.
void TestJournalUndoThenSave() {
    using namespace jn;
    auto dir = Folder("m1");
    JournalConfig().folder = JournalOf(dir);
    Bytes in = SamplePlugin();
    Fixture f(in);
    CHECK(f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"FULL","value":"Menu"})")).ok);
    SaveOptions so;
    so.overwrite = true;
    std::string err;
    JournalSaveInfo ji;
    ji.how = "edit menu";
    ji.input = (dir / L"in.esp").wstring();
    ji.output = (dir / L"out.esp").wstring();
    CHECK(f.ed->Save(ji.output, so, &err) && JournalSaved(*f.ed, ji).empty());
    const Bytes saved1 = ReadBytes(dir / L"out.esp");
    CHECK(f.ed->Undo());
    CHECK(f.ed->Save(ji.output, so, &err) && JournalSaved(*f.ed, ji).empty());
    CHECK(ReadBytes(dir / L"out.esp") == in);
    auto g = Groups(dir);
    CHECK(g.size() == 2);
    if (g.size() == 2) {
        CHECK(StrAt(*g[1].Find("op"), "op_name") == "undo");
        CHECK(StrAt(*g[1].Find("op")->Find("op"), "undone") == StrAt(*g[0].Find("op"), "op_id"));
        CHECK(StrAt(*g[1].Find("op"), "output_sha256") == JournalSha256(in.data(), in.size()));
    }
    // an undo of an op that was never journaled leaves nothing
    Fixture h(in);
    CHECK(h.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"FULL","value":"Never"})")).ok);
    CHECK(h.ed->Undo());
    CHECK(h.ed->JournalPending().empty());
    // a redo of the journaled one then a save: the undo is cancelled or the redo is journaled
    CHECK(f.ed->Redo());
    CHECK(f.ed->Save(ji.output, so, &err) && JournalSaved(*f.ed, ji).empty());
    CHECK(ReadBytes(dir / L"out.esp") == saved1);
    CHECK(Count(dir, {}) == 3);
}

// M2 and the reviewer's missing kinds: renumber, compact-light, change-formid round trip byte for byte.
void TestJournalRenumberRoundTrips() {
    using namespace jn;
    Bytes in = SamplePlugin();
    const Bytes kywd = KywdPlugin(3, 0x2000);  // own IDs from 002000: compact-light has work to do
    const char* cases[][2] = {{"renumber", R"({"op":"renumber","start":"000900"})"},
                              {"compactlight", R"({"op":"compact-light"})"},
                              {"changeformid", R"({"op":"change-formid","form":"Test.esp:000800","objectId":"000A00"})"},
                              {"changecell", R"({"op":"change-formid","form":"Test.esp:000801","objectId":"000A01"})"}};
    for (const auto& c : cases) {
        auto dir = Folder(c[0]);
        const Bytes& input = std::string(c[0]) == "compactlight" ? kywd : in;
        Saved s = Apply(input, {c[1]}, dir);
        if (!s.ok || !s.res[0].ok) {
            printf("  journal test %s: %s: %s\n", c[0], s.res.empty() ? "" : s.res[0].code.c_str(), s.res.empty() ? "" : s.res[0].message.c_str());
            CHECK(false);
            continue;
        }
        CHECK(s.out != input);
        if (s.out == input) printf("  journal test %s: the op changed nothing\n", c[0]);
        bool ok = false;
        Bytes back = RolledBack(dir, {}, s.out, &ok);
        CHECK(ok && back == input);
        if (ok && back != input) printf("  journal test %s: the plan did not give the input back\n", c[0]);
        if (std::string(c[0]) == "changecell") {
            // a cell renumbered: the group labels move with it (a header entry each), and its untouched reference is not "asked"
            CHECK(Count(dir, {L"--type", L"REFR", L"--cause", L"asked"}) == 0);
            auto g = Groups(dir);
            bool header = false;
            if (g.size() == 1)
                for (const Value& e : g[0].Find("entries")->Items()) header = header || (StrAt(e, "kind") == "group" && StrAt(e, "change") == "header");
            CHECK(header);
        }
    }
}

// M2: a group header changed on its own (the stamp) has an entry, and the plan puts the bytes back.
void TestJournalGroupHeader() {
    using namespace jn;
    Bytes in = SamplePlugin();
    auto dir = Folder("m2");
    const std::string header = "4752555000000000" "4B595744" "00000000" "DDCCBBAA" "01010101";
    Saved s = Apply(in, {(std::string(R"({"op":"restore","actions":[{"do":"set-group-header","parent":[],"key":"g:0:4457594B","hex":")") + header + "\"}]}").c_str()}, dir);
    CHECK(s.ok && s.res[0].ok && s.out != in && s.out.size() == in.size());
    auto g = Groups(dir);
    CHECK(g.size() == 1);
    if (g.size() == 1) {
        const Value* e = EntryOf(g[0], "group", "header");
        CHECK(e && StrAt(*e, "key") == "g:0:4457594B" && StrAt(*e, "before_hex").size() == 48 && StrAt(*e, "after_hex").find("DDCCBBAA") != std::string::npos);
        CHECK(StrAt(*g[0].Find("op")->Find("op"), "op") == "restore");
    }
    bool ok = false;
    CHECK(RolledBack(dir, {}, s.out, &ok) == in && ok);
}

// H1 (3) and M3: each action checks what it replaces: a record changed since, a form that is not the one the journal names.
void TestJournalActionChecks() {
    using namespace jn;
    Bytes in = SamplePlugin();
    auto dir = Folder("h1d");
    Saved s = Apply(in, {R"({"op":"set","form":"Test.esp:000800","field":"FULL","value":"One"})"}, dir);
    CHECK(s.ok);
    Log l = Query(dir, {L"--rollback-plan"});
    CHECK(l.rc == 0);
    Value plan = Json(l.out);
    CHECK(plan.kind() == Value::Kind::List && plan.Items().size() == 1);
    if (plan.Items().size() != 1) return;
    // the file-level check taken away: the record check still stands
    Fixture f(s.out);
    CHECK(f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"EDID","value":"ChangedLater"})")).ok);
    Value noFile = plan.Items()[0];
    {
        Value m = Value::Map();
        for (const auto& [k, v] : noFile.Members())
            if (k != "expect_sha256" && k != "result_sha256") m.Set(k, v);
        noFile = m;
    }
    OpResult r = f.ed->Apply(noFile);
    CHECK(!r.ok && r.code == "restore_mismatch");
    // a record whose bytes are another form's
    Fixture g(s.out);
    Value wrongForm = noFile;
    {
        const Value* acts = wrongForm.Find("actions");
        Value a2 = Value::List();
        for (const Value& a : acts->Items()) {
            Value x = a;
            x.Set("before_id", Value::Str("01000999"));
            x.Set("expect_sha256", Value::Str(""));
            a2.Items().push_back(x);
        }
        wrongForm.Set("actions", a2);
    }
    r = g.ed->Apply(wrongForm);
    CHECK(!r.ok && r.code == "restore_mismatch");
    // and the plan itself works on the file it was made for
    Fixture h(s.out);
    CHECK(h.ed->Apply(plan.Items()[0]).ok && h.Out() == in);
}

// M3: restore refuses a record of another type, and a plan can restore a state that had a wrong count.
void TestJournalRestoreChecks() {
    using namespace jn;
    Bytes in = SamplePlugin();
    Fixture probe(in);
    Bytes npc = Rec("NPC_", 0, 0x01000800, Sub("EDID", Str("Wrong")));
    const std::string npcHex = Hex(npc);
    Fixture f(in);
    OpResult r = f.ed->Apply(Op((std::string(R"({"op":"restore","actions":[{"do":"replace-record","id":"01000800","hex":")") + npcHex + "\"}]}").c_str()));
    CHECK(!r.ok);
    // a record into a top group of another type
    Bytes stat = Rec("STAT", 0, 0x01000999, Sub("EDID", Str("S")));
    r = f.ed->Apply(Op((std::string(R"({"op":"restore","actions":[{"do":"insert-node","parent":["0:50414557"],"at":0,"hex":")") + Hex(stat) + "\"}]}").c_str()));
    CHECK(!r.ok);
    // an op that repaired a count: its plan is not blocked by the count guard
    auto dir = Folder("m3count");
    Bytes wrong = in;
    // HEDR's record count: make it wrong in the input (the 4 bytes after the version float)
    for (size_t i = 24; i + 12 < wrong.size(); ++i)
        if (wrong[i] == 'H' && wrong[i + 1] == 'E' && wrong[i + 2] == 'D' && wrong[i + 3] == 'R') {
            wrong[i + 6 + 4] = 99;
            break;
        }
    Saved s = Apply(wrong, {R"({"op":"refresh-header"})"}, dir);
    CHECK(s.ok && s.out != wrong);
    bool ok = false;
    CHECK(RolledBack(dir, {}, s.out, &ok) == wrong && ok);
}

// A restore with two actions in one parent: the first replaces a child (a new group node), the second removes another child of
// the same group. (The loops read the group's old tree after the first action: caught under AddressSanitizer.)
void TestJournalRestoreTwoInOneParent() {
    using namespace jn;
    auto zone = [](uint32_t id, const char* name) { return Rec("ECZN", 0, id, Sub("EDID", Str(name))); };
    Bytes in = Join({Tes4WithSkyrim(), Group(Label("ECZN"), 0, Join({zone(0x01000800, "A"), zone(0x01000801, "B")}))});
    Fixture f(in);
    const std::string op = std::string(R"({"op":"restore","actions":[{"do":"replace-record","id":"01000800","hex":")") + Hex(zone(0x01000800, "A2")) +
                           R"("},{"do":"remove-node","parent":["0:4E5A4345"],"key":"r:01000801"}]})";
    OpResult r = f.ed->Apply(Op(op.c_str()));
    if (!r.ok) printf("  restore, two actions in one group: %s %s\n", r.code.c_str(), r.message.c_str());
    CHECK(r.ok);
    CHECK(eczn_tests::VersionOf(f.Out(), 0x01000801) == 0xFFFF);  // removed
    CHECK(eczn_tests::VersionOf(f.Out(), 0x01000800) != 0xFFFF);  // replaced, still there
    CHECK(BytesOf(f.Out(), 0x01000800, "EDID") == Str("A2"));
    // the same with the removal first, then the replacement
    Fixture g(in);
    const std::string op2 = std::string(R"({"op":"restore","actions":[{"do":"remove-node","parent":["0:4E5A4345"],"key":"r:01000801"},{"do":"replace-record","id":"01000800","hex":")") + Hex(zone(0x01000800, "A3")) + R"("}]})";
    CHECK(g.ed->Apply(Op(op2.c_str())).ok);
    CHECK(BytesOf(g.Out(), 0x01000800, "EDID") == Str("A3") && eczn_tests::VersionOf(g.Out(), 0x01000801) == 0xFFFF);
}

// A rollback plan restores a state that held a crash-rule finding (the input's own): the save lets it through.
void TestJournalRestoreCrashFinding() {
    using namespace jn;
    Bytes cell = Join({Sub("EDID", Str("TestCell")), Sub("DATA", Bytes{1, 0})});
    Bytes refr = Join({Sub("NAME", Bytes{0x00, 0x08, 0x00, 0x01}), Sub("XCZC", U32Bytes(1)), Sub("DATA", Bytes(24, 0))});
    const uint32_t cellId = 0x01000801;
    Bytes kids = Group(cellId, 6, Group(cellId, 9, Rec("REFR", 0, 0x01000802, refr)));
    Bytes interior = Group(Label("CELL"), 0, Group(1, 2, Group(0, 3, Join({Rec("CELL", 0, cellId, cell), kids}))));
    Bytes tes4 = Join({Sub("HEDR", Hedr(1.71f, 10, 0x803)), Sub("CNAM", Str("me")), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0))});
    Bytes in = Join({Rec("TES4", 0, 0, tes4), interior});
    auto dir = Folder("crashrestore");
    Saved s = Apply(in, {R"({"op":"remove-sub","form":"Test.esp:000802","sig":"XCZC"})"}, dir);
    CHECK(s.ok && s.out != in);
    bool ok = false;
    CHECK(RolledBack(dir, {}, s.out, &ok) == in && ok);
}

// An ECZN raised from form version 38 to 44 by a max level written: the journal has the header change, tagged as the op's ripple, with
// the bytes of the record before and after.
void TestJournalEcznRaise() {
    using namespace jn;
    Bytes in = eczn_tests::EcznPlugin(38, 0);
    auto dir = Folder("eczn_raise");
    Saved s = Apply(in, {R"({"op":"set","form":"Test.esp:000800","field":"DATA[2].max_level","value":9})"}, dir);
    CHECK(s.ok);
    CHECK(eczn_tests::VersionOf(s.out, 0x01000800) == 44);
    auto g = Groups(dir, {L"--form", L"Test.esp:000800"});
    CHECK(g.size() == 1);
    bool header = false, rippled = false, bytes = false, reason = false;
    if (g.size() == 1)
        for (const Value& e : g[0].Find("entries")->Items()) {
            const std::string field = StrAt(e, "field");
            if (field.find("form_version") != std::string::npos || field.find("Record Header") != std::string::npos) {
                header = true;
                rippled = rippled || StrAt(e, "cause") == "ripple";
                if (StrAt(e, "why").find("the game ignores max level below 39") != std::string::npos) reason = true;
            }
            if (e.Find("before_hex") || e.Find("after_hex") || e.Find("before") || e.Find("after")) bytes = true;
        }
    if (!header) {
        for (const Value& e : g[0].Find("entries")->Items()) {
            std::string t;
            WriteJson(e, &t);
            printf("  entry: %s\n", t.substr(0, 240).c_str());
        }
    }
    CHECK(header);
    CHECK(rippled);
    CHECK(bytes);
    CHECK(reason);  // the op's reason reaches the journal (not "side effect of set")
}

// M4: records in a group that came or went have entries of their own, found by form, type and field.
void TestJournalRecordsInGroups() {
    using namespace jn;
    Bytes in = SamplePlugin();
    auto dir = Folder("m4");
    Saved s = Apply(in, {R"({"op":"delete-record","form":"Test.esp:000801","withChildren":true})"}, dir);
    CHECK(s.ok);
    CHECK(Count(dir, {L"--form", L"Test.esp:000802"}) == 1);
    CHECK(Count(dir, {L"--type", L"REFR"}) == 1);
    CHECK(Count(dir, {L"--field", L"NAME"}) == 1);  // a field of the reference that went with its cell
    auto g = Groups(dir, {L"--form", L"Test.esp:000802"});
    if (g.size() == 1)
        for (const Value& e : g[0].Find("entries")->Items())
            if (StrAt(e, "form") == "Test.esp:000802") CHECK(StrAt(e, "cause") == "ripple");  // it went with its cell: the op did not name it
}

// M6: a bare name that names files in more than one folder is refused; a relative path is resolved.
void TestJournalPluginByPath() {
    using namespace jn;
    Bytes in = SamplePlugin();
    auto dir = Folder("m6");
    std::filesystem::create_directories(dir / L"one");
    std::filesystem::create_directories(dir / L"two");
    JournalConfig().enabled = true;
    for (const wchar_t* sub : {L"one", L"two"}) {
        Fixture f(in);
        f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"FULL","value":"X"})"));
        SaveOptions so;
        so.overwrite = true;
        std::string err;
        JournalConfig().folder = JournalOf(dir);
        JournalSaveInfo ji;
        ji.how = "apply";
        ji.input = (dir / sub / L"Test.esp").wstring();
        ji.output = (dir / sub / L"Test.esp.out").wstring();
        WriteBytes(ji.output, in);
        CHECK(JournalSaved(*f.ed, ji).empty());
    }
    Log l = Query(dir, {L"--plugin", L"Test.esp.out"});
    CHECK(l.rc == 2 && l.err.find("more than one") != std::string::npos && l.err.find("one") != std::string::npos);
    CHECK(Count(dir, {L"--plugin", (dir / L"one" / L"Test.esp.out").wstring()}) == 1);
    std::error_code cec;
    const std::filesystem::path cwd = std::filesystem::current_path(cec);
    std::filesystem::current_path(dir / L"two", cec);
    CHECK(Count(dir, {L"--plugin", L".\\Test.esp.out"}) == 1);
    std::filesystem::current_path(cwd, cec);
}

// Lows: the time parse (fractions, trailing text), --journal in a game folder, a value that looks like a journal option.
void TestJournalLows() {
    using namespace jn;
    Bytes in = SamplePlugin();
    auto dir = Folder("lows");
    {
        Fixture f(in);
        f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"FULL","value":"X"})"));
        JournalConfig().folder = JournalOf(dir);
        JournalSaveInfo ji;
        ji.how = "apply";
        ji.input = (dir / L"in.esp").wstring();
        ji.output = (dir / L"out.esp").wstring();
        ji.outputSha = "00";
        auto groups = BuildJournalGroups(*f.ed, ji);
        groups[0].header.Set("time", Value::Str("2026-01-15T12:00:00.500Z"));
        CHECK(WriteJournalGroups(groups).empty());
    }
    CHECK(Count(dir, {L"--since", L"2026-01-15T12:00:00.5Z"}) == 1);
    CHECK(Count(dir, {L"--since", L"2026-01-15T12:00:00.6Z"}) == 0);
    CHECK(Count(dir, {L"--until", L"2026-01-15T12:00:00.5Z"}) == 0);
    CHECK(Count(dir, {L"--until", L"2026-01-15T12:00:00.51Z"}) == 1);
    CHECK(Query(dir, {L"--since", L"2026-01-15 12:00xyz"}).rc == 2);
    CHECK(Query(dir, {L"--since", L"2026-01-15T12"}).rc == 2);
    // --journal inside a game Data folder: refused, nothing made
    WriteBytes(dir / L"Test.esp", in);
    WriteText(dir / L"ops.json", R"([{"op":"set","form":"Test.esp:000800","field":"FULL","value":"Zed"}])");
    const auto gameJournal = dir / L"Skyrim Special Edition" / L"Data" / L"j";
    const std::string out = RunSkqeedit(L"apply " + Q(dir / L"Test.esp") + L" --ops " + Q(dir / L"ops.json") + L" --out " + Q(dir / L"o1.esp") + L" --journal " + Q(gameJournal));
    std::error_code ec;
    CHECK(!std::filesystem::exists(gameJournal, ec) && !std::filesystem::exists(dir / L"o1.esp"));
    // a journal option that is the value of another flag is that flag's value
    auto d2 = Folder("lows2");
    Value r = RunJson(L"new-plugin " + Q(d2 / L"n.esp") + L" --author --no-journal --journal " + Q(d2 / L"journal"));
    CHECK(OkOf(r));
    auto g = Groups(d2);
    CHECK(g.size() == 1);
    // the folder in use is given before any group's threads start (see the concurrency test)
}

// A localized plugin: the string table entries are in the journal, marked as not restorable, and the plan says so.
void TestJournalStrings() {
    using namespace jn;
    Bytes in = SamplePlugin();
    auto dir = Folder("strings");
    WriteBytes(dir / L"Test.esp", in);
    Value r = RunJson(L"localize " + Q(dir / L"Test.esp") + L" --out " + Q(dir / L"loc.esp") + L" --journal " + Q(dir / L"journal"));
    CHECK(OkOf(r));
    auto g = Groups(dir);
    CHECK(g.size() == 1);
    if (g.size() != 1) return;
    CHECK(Entry(g[0], "string", nullptr) != nullptr);
    Log l = Query(dir, {});
    CHECK(l.out.find("not restorable") != std::string::npos);
    Log p = Query(dir, {L"--rollback-plan"});
    CHECK(p.rc == 0 && p.out.find("not restored") != std::string::npos);
}

void RunJournalTests() {
    // No test writes into a user's journal: the environment names no folder.
    PutEnvW(L"SKQE_W_JOURNAL", nullptr);
    TestJournalRipple();
    TestJournalCountSync();
    TestJournalAddDelete();
    TestJournalBatch();
    TestJournalNothingWritten();
    TestJournalFilters();
    TestJournalRollbackRoundTrip();
    TestJournalConcurrentAppends();
    TestJournalEntryPoints();
    TestJournalPlanChecksTheFile();
    TestJournalReorder();
    TestJournalTornGroup();
    TestJournalCheckFix();
    TestJournalRecordLevel();
    TestJournalUndoThenSave();
    TestJournalRenumberRoundTrips();
    TestJournalGroupHeader();
    TestJournalActionChecks();
    TestJournalRestoreChecks();
    TestJournalRestoreTwoInOneParent();
    TestJournalRestoreCrashFinding();
    TestJournalEcznRaise();
    TestJournalRecordsInGroups();
    TestJournalPluginByPath();
    TestJournalLows();
    TestJournalStrings();
    TestJournalRefusals();
    if (!GetEnvW(L"SKQE_ONLY_JOURNAL")) TestJournalLeftByOtherTests();
}
