// Tests of the operation journal and `skqe-w log` (edit/journal.h): included by test_edit.cpp inside its namespace.

namespace jn {

std::string Hex(const Bytes& b) {
    static const char kHex[] = "0123456789ABCDEF";
    std::string s;
    for (uint8_t c : b) {
        s.push_back(kHex[c >> 4]);
        s.push_back(kHex[c & 15]);
    }
    return s;
}

std::wstring W(const std::string& s) { return std::wstring(s.begin(), s.end()); }

std::filesystem::path Folder(const char* name) {
    std::filesystem::path p = TestTemp() / (std::wstring(L"journal_") + std::wstring(name, name + strlen(name)));
    std::error_code ec;
    std::filesystem::remove_all(p, ec);
    std::filesystem::create_directories(p, ec);
    return p;
}

std::wstring JournalOf(const std::filesystem::path& dir) { return (dir / L"journal").wstring(); }

struct Saved {
    Bytes out;
    std::vector<OpResult> res;
    std::string warn;
    bool ok = false;
};

// Applies the ops in one editor, saves to <dir>\out.esp (the input is written to <dir>\in.esp) and journals it, as the CLI does.
Saved Apply(const Bytes& in, std::initializer_list<const char*> ops, const std::filesystem::path& dir, const char* how = "apply", const char* name = "Test.esp") {
    Saved s;
    JournalConfig().folder = JournalOf(dir);
    JournalConfig().enabled = true;
    JournalConfig().version = "test";
    JournalConfig().commit = "test";
    Fixture f(in, name);
    if (!f.ed) return s;
    for (const char* o : ops) {
        s.res.push_back(f.ed->Apply(Op(o)));
        if (!s.res.back().ok) return s;
    }
    WriteBytes(dir / L"in.esp", in);
    SaveOptions so;
    so.overwrite = true;
    std::string err;
    if (!f.ed->Save((dir / L"out.esp").wstring(), so, &err)) {
        printf("  journal test: save failed: %s\n", err.c_str());
        return s;
    }
    JournalSaveInfo ji;
    ji.how = how;
    ji.input = (dir / L"in.esp").wstring();
    ji.output = (dir / L"out.esp").wstring();
    s.warn = JournalSaved(*f.ed, ji);
    s.out = ReadBytes(dir / L"out.esp");
    s.ok = true;
    return s;
}

struct Log {
    int rc = 0;
    std::string out, err;
};

Log Query(const std::filesystem::path& dir, std::vector<std::wstring> args) {
    Log l;
    args.insert(args.begin(), {L"--journal", JournalOf(dir)});
    l.rc = JournalLogCommand(args, &l.out, &l.err);
    return l;
}

Value Json(const std::string& text) {
    Value v;
    std::string err;
    if (!ParseJson(text, &v, &err)) {
        printf("  journal test: not JSON: %s (%s)\n", text.substr(0, 200).c_str(), err.c_str());
        return Value::List();
    }
    return v;
}

// The groups of a `log --json` as {op, entries}.
std::vector<Value> Groups(const std::filesystem::path& dir, std::vector<std::wstring> args = {}) {
    args.push_back(L"--json");
    Log l = Query(dir, args);
    std::vector<Value> out;
    if (l.rc == 0) {
        Value v = Json(l.out);
        if (v.kind() == Value::Kind::List) out = v.Items();
    }
    return out;
}

size_t Count(const std::filesystem::path& dir, std::vector<std::wstring> args) { return Groups(dir, std::move(args)).size(); }

const Value* Entry(const Value& group, const char* kind, const char* field) {
    for (const Value& e : group.Find("entries")->Items())
        if (StrAt(e, "kind") == kind && (!field || StrAt(e, "field") == field)) return &e;
    return nullptr;
}

const Value* EntryOf(const Value& group, const char* kind, const char* change) {
    for (const Value& e : group.Find("entries")->Items())
        if (StrAt(e, "kind") == kind && StrAt(e, "change") == change) return &e;
    return nullptr;
}

std::vector<std::string> Lines(const std::filesystem::path& dir) {
    std::vector<std::string> out;
    std::error_code ec;
    std::vector<std::filesystem::path> files;
    if (std::filesystem::exists(dir / L"journal", ec))
        for (const auto& de : std::filesystem::directory_iterator(dir / L"journal", ec))
            if (de.path().extension() == L".jsonl") files.push_back(de.path());
    std::sort(files.begin(), files.end());
    for (const auto& f : files) {
        std::ifstream in(f, std::ios::binary);
        std::string line;
        while (std::getline(in, line))
            if (!line.empty()) out.push_back(line);
    }
    return out;
}

// Every line is one JSON object with an op_id; each group is a header and then exactly the entries it says, never mixed with another's.
bool GroupsWhole(const std::vector<std::string>& lines, size_t* groups) {
    *groups = 0;
    std::set<std::string> seen;
    for (size_t i = 0; i < lines.size();) {
        Value h;
        std::string err;
        if (!ParseJson(lines[i], &h, &err) || StrAt(h, "line") != "op") return false;
        const std::string id = StrAt(h, "op_id");
        if (id.empty() || !seen.insert(id).second) return false;
        const Value* n = h.Find("entries");
        if (!n) return false;
        ++i;
        for (int64_t k = 0; k < n->AsInt(); ++k, ++i) {
            Value e;
            if (i >= lines.size() || !ParseJson(lines[i], &e, &err) || StrAt(e, "line") != "entry" || StrAt(e, "op_id") != id) return false;
        }
        // the commit line
        Value end;
        if (i >= lines.size() || !ParseJson(lines[i], &end, &err) || StrAt(end, "line") != "end" || StrAt(end, "op_id") != id || !end.Find("entries") ||
            end.Find("entries")->AsInt() != n->AsInt())
            return false;
        ++i;
        ++*groups;
    }
    return true;
}

// The journal's rollback plan of the selected ops, applied to `out`: the bytes it gives back.
Bytes RolledBack(const std::filesystem::path& dir, std::vector<std::wstring> args, const Bytes& out, bool* ok) {
    args.push_back(L"--rollback-plan");
    Log l = Query(dir, args);
    *ok = false;
    if (l.rc != 0) return {};
    Value plan = Json(l.out);
    if (plan.kind() != Value::Kind::List) return {};
    Fixture f(out);
    for (const Value& op : plan.Items()) {
        OpResult r = f.ed->Apply(op);
        if (!r.ok) {
            printf("  journal test: the plan's op was refused: %s: %s\n", r.code.c_str(), r.message.c_str());
            return {};
        }
    }
    *ok = true;
    return f.Out();
}

Bytes CompressedRec(const char* type, uint32_t id, const Bytes& body) {
    Bytes z;
    ZlibDeflate(body.data(), body.size(), &z);
    Bytes stored;
    U32(&stored, static_cast<uint32_t>(body.size()));
    stored.insert(stored.end(), z.begin(), z.end());
    return Rec(type, 0x40000, id, stored);
}

}  // namespace jn

// A set with a ripple: CTDA run on away from Reference clears the reference; both are in one group, one asked, one ripple.
void TestJournalRipple() {
    using namespace jn;
    auto dir = Folder("ripple");
    Bytes in = ConditionPlugin("INFO", Join({Sub("ENAM", Bytes(4, 0)), Sub("CTDA", Ctda(0, kOne, 72, 0x01000803, 0, 2, 0x00000014))}));
    Saved s = Apply(in, {R"({"op":"set","form":"Test.esp:000804","field":"CTDA[0].run_on","value":0})"}, dir);
    CHECK(s.ok && s.res[0].ok && s.warn.empty());
    auto g = Groups(dir);
    CHECK(g.size() == 1);
    if (g.size() != 1) return;
    const Value& h = *g[0].Find("op");
    const std::string id = StrAt(h, "op_id");
    if (getenv("JN_DEBUG")) printf("%s", Query(dir, {L"--raw"}).out.c_str());
    CHECK(!id.empty() && StrAt(h, "op_name") == "set" && StrAt(h, "how") == "apply");
    CHECK(!StrAt(h, "time").empty() && StrAt(h, "time").back() == 'Z' && StrAt(h, "skqe_w") == "test");
    CHECK(StrAt(h, "input_sha256") == JournalSha256(in.data(), in.size()) && StrAt(h, "output_sha256") == JournalSha256(s.out.data(), s.out.size()));
    CHECK(StrAt(*h.Find("op"), "field") == "CTDA[0].run_on");  // the op exactly as given
    const Value* asked = Entry(g[0], "value", "CTDA.run_on");
    const Value* ripple = Entry(g[0], "value", "CTDA.reference");
    CHECK(asked && StrAt(*asked, "cause") == "asked" && asked->Find("before")->AsInt() == 2 && asked->Find("after")->AsInt() == 0);
    CHECK(ripple && StrAt(*ripple, "cause") == "ripple" && StrAt(*ripple, "why").find("cleared") != std::string::npos);
    CHECK(ripple && StrAt(*ripple, "form") == "Test.esp:000804" && StrAt(*ripple, "type") == "INFO");
    // every line of the group carries the op id, in one file
    std::vector<std::string> lines = Lines(dir);
    size_t n = 0;
    CHECK(GroupsWhole(lines, &n) && n == 1);
    for (const Value& e : g[0].Find("entries")->Items()) CHECK(StrAt(e, "op_id") == id);
    // the raw bytes of the subrecord, before and after
    const Value* sub = Entry(g[0], "sub", "CTDA");
    CHECK(sub && StrAt(*sub, "before_hex") == Hex(Ctda(0, kOne, 72, 0x01000803, 0, 2, 0x00000014)) && StrAt(*sub, "after_hex") == Hex(Ctda(0, kOne, 72, 0x01000803, 0, 0, 0)));
    CHECK(g[0].Find("op")->Find("asked")->AsInt() >= 1 && g[0].Find("op")->Find("ripple")->AsInt() >= 1);
    // by cause
    CHECK(Count(dir, {L"--cause", L"ripple"}) == 1 && Count(dir, {L"--cause", L"asked"}) == 1);
    // the plan puts the record back
    bool ok = false;
    CHECK(RolledBack(dir, {}, s.out, &ok) == in && ok);
}

// A count kept in sync is logged, as a ripple; so are the header's counts.
void TestJournalCountSync() {
    using namespace jn;
    auto dir = Folder("counts");
    Bytes in = SamplePlugin();
    Saved s = Apply(in, {R"({"op":"add-sub","form":"Test.esp:000800","sig":"KWDA","after":"KWDA","raw":"01090001"})"}, dir);
    CHECK(s.ok);
    auto g = Groups(dir);
    CHECK(g.size() == 1);
    if (g.size() != 1) return;
    const Value* ksiz = Entry(g[0], "value", "KSIZ");
    CHECK(ksiz && StrAt(*ksiz, "cause") == "ripple" && StrAt(*ksiz, "why").find("count") != std::string::npos);
    CHECK(ksiz && ksiz->Find("before")->AsInt() == 1 && ksiz->Find("after")->AsInt() == 2);
    const Value* kwda = Entry(g[0], "sub", "KWDA[1]");  // the record now holds two KWDA
    CHECK(kwda && StrAt(*kwda, "cause") == "asked");
    // the same for the flag form's sibling: a list item
    auto dir2 = Folder("counts2");
    Saved t = Apply(in, {R"({"op":"add-item","form":"Test.esp:000800","sig":"KWDA","item":"Test.esp:000900"})"}, dir2);
    if (t.ok && t.res[0].ok) {
        auto g2 = Groups(dir2);
        CHECK(g2.size() == 1 && g2[0].Find("op") && Entry(g2[0], "value", "KSIZ") && StrAt(*Entry(g2[0], "value", "KSIZ"), "cause") == "ripple");
    }
    // the header's record count follows an added record
    auto dir3 = Folder("counts3");
    Saved a = Apply(in, {R"({"op":"add-record","type":"KYWD","edid":"NewKw"})"}, dir3);
    CHECK(a.ok);
    auto g3 = Groups(dir3);
    CHECK(g3.size() == 1);
    if (g3.size() != 1) return;
    const Value* num = Entry(g3[0], "value", "HEDR.num_records");
    CHECK(num && StrAt(*num, "cause") == "ripple" && StrAt(*num, "form") == "TES4");
}

// Records added and removed: the removed one with its whole bytes, the added one with a marker; both ways round.
void TestJournalAddDelete() {
    using namespace jn;
    Bytes in = SamplePlugin();
    {
        auto dir = Folder("adddel1");
        Saved s = Apply(in, {R"({"op":"add-record","type":"WEAP","edid":"NewSword","subs":[{"sig":"FULL","value":"x"}]})"}, dir);
        CHECK(s.ok && s.res[0].ok);
        auto g = Groups(dir);
        CHECK(g.size() == 1);
        if (g.size() == 1) {
            // the WEAP group already exists: the record is added into it
            const Value* added = EntryOf(g[0], "record", "added");
            CHECK(added && StrAt(*added, "edid") == "NewSword" && StrAt(*added, "type") == "WEAP" && StrAt(*added, "cause") == "asked");
            CHECK(added && added->Find("size") && added->Find("size")->AsInt() > 24);
            CHECK(added && !StrAt(*added, "form").empty() && StrAt(*added, "form") == s.res[0].newForm);
        }
        bool ok = false;
        CHECK(RolledBack(dir, {}, s.out, &ok) == in && ok);
    }
    {
        auto dir = Folder("adddel2");
        Saved s = Apply(in, {R"({"op":"delete-record","form":"Test.esp:000802"})"}, dir);
        CHECK(s.ok);
        auto g = Groups(dir);
        CHECK(g.size() == 1);
        if (g.size() == 1) {
            // the reference was the only one of its cell's temporary group: the groups go with it, as one removed node
            const Value* gone = EntryOf(g[0], "group", "removed");
            if (!gone) gone = EntryOf(g[0], "record", "removed");
            CHECK(gone && StrAt(*gone, "cause") == "asked");
            CHECK(gone && StrAt(*gone, "before_hex").size() > 48);
            bool names = false;
            if (gone && gone->Find("forms"))
                for (const Value& f : gone->Find("forms")->Items()) names = names || (f.IsString() && f.AsString() == "Test.esp:000802");
            CHECK(names);
            // and the reference has an entry of its own, found by form and type
            bool own = false;
            for (const Value& e : g[0].Find("entries")->Items())
                own = own || (StrAt(e, "kind") == "record" && StrAt(e, "change") == "removed" && StrAt(e, "form") == "Test.esp:000802" && StrAt(e, "type") == "REFR" && e.Find("within"));
            CHECK(own);
        }
        bool ok = false;
        CHECK(RolledBack(dir, {}, s.out, &ok) == in && ok);
    }
    {
        // a record with its child groups, and the interior cell block groups that go empty
        auto dir = Folder("adddel3");
        Saved s = Apply(in, {R"({"op":"delete-record","form":"Test.esp:000801","withChildren":true})"}, dir);
        CHECK(s.ok && s.res[0].ok);
        auto g = Groups(dir);
        CHECK(g.size() == 1);
        bool ok = false;
        CHECK(RolledBack(dir, {}, s.out, &ok) == in && ok);
    }
}

// An apply file of several ops: one batch id, each op its own group in order with its own op_id.
void TestJournalBatch() {
    using namespace jn;
    auto dir = Folder("batch");
    Bytes in = SamplePlugin();
    Saved s = Apply(in,
                    {R"({"op":"set","form":"Test.esp:000800","field":"FULL","value":"One"})", R"({"op":"set","form":"Test.esp:000800","field":"FULL","value":"Two"})",
                     R"({"op":"add-record","type":"KYWD","edid":"B3"})"},
                    dir);
    CHECK(s.ok);
    auto g = Groups(dir);
    CHECK(g.size() == 3);
    if (g.size() != 3) return;
    std::set<std::string> ids;
    for (size_t i = 0; i < 3; ++i) {
        const Value& h = *g[i].Find("op");
        ids.insert(StrAt(h, "op_id"));
        CHECK(StrAt(h, "batch") == StrAt(*g[0].Find("op"), "batch") && !StrAt(h, "batch").empty());
        CHECK(h.Find("seq")->AsInt() == static_cast<int64_t>(i + 1));
    }
    CHECK(ids.size() == 3);
    CHECK(StrAt(*g[0].Find("op")->Find("op"), "value") == "One" && StrAt(*g[1].Find("op")->Find("op"), "value") == "Two" && StrAt(*g[2].Find("op")->Find("op"), "op") == "add-record");
    // the second op's before is the first's after
    const Value* full2 = Entry(g[1], "value", "FULL");
    CHECK(full2 && StrAt(*full2, "before") == "One" && StrAt(*full2, "after") == "Two");
    size_t n = 0;
    CHECK(GroupsWhole(Lines(dir), &n) && n == 3);
    CHECK(Count(dir, {L"--batch", W(StrAt(*g[0].Find("op"), "batch"))}) == 3);
    // the whole batch rolled back, last first
    bool ok = false;
    CHECK(RolledBack(dir, {L"--batch", W(StrAt(*g[0].Find("op"), "batch"))}, s.out, &ok) == in && ok);
    // one op of it
    CHECK(Count(dir, {L"--op-id", W(StrAt(*g[1].Find("op"), "op_id"))}) == 1);
}

// A dry run that goes through writes nothing, a refused op and a refused save only their own groups (CLI); a journal that cannot be written is a warning.
void TestJournalNothingWritten() {
    using namespace jn;
    auto dir = Folder("nothing");
    Bytes in = SamplePlugin();
    WriteBytes(dir / L"Test.esp", in);
    const std::wstring j = L"--journal " + Q(dir / L"journal");
    const std::wstring base = L"apply " + Q(dir / L"Test.esp") + L" ";
    WriteText(dir / L"ops.json", R"([{"op":"set","form":"Test.esp:000800","field":"FULL","value":"Zed"}])");
    WriteText(dir / L"bad.json", R"([{"op":"set","form":"Test.esp:00FFFF","field":"FULL","value":"Zed"}])");
    // a dry run
    Value r = RunJson(base + L"--ops " + Q(dir / L"ops.json") + L" --dry-run " + j);
    CHECK(OkOf(r));
    CHECK(Lines(dir).empty());
    // a refused op, and a refused save, are journaled (their own groups, no entries); nothing is written
    r = RunJson(base + L"--ops " + Q(dir / L"bad.json") + L" --out " + Q(dir / L"x.esp") + L" " + j);
    CHECK(!OkOf(r));
    CHECK(!std::filesystem::exists(dir / L"x.esp"));
    WriteBytes(dir / L"taken.esp", in);
    r = RunJson(base + L"--ops " + Q(dir / L"ops.json") + L" --out " + Q(dir / L"taken.esp") + L" " + j);
    CHECK(!OkOf(r) && !StrAt(r, "save_error").empty());
    CHECK(ReadBytes(dir / L"taken.esp") == in);
    {
        auto refusals = Groups(dir);
        CHECK(refusals.size() == 2 && StrAt(*refusals[0].Find("op"), "status") == "refused" && StrAt(*refusals[1].Find("op"), "status") == "save_refused");
    }
    std::filesystem::remove_all(dir / L"journal");
    // --no-journal
    r = RunJson(base + L"--ops " + Q(dir / L"ops.json") + L" --out " + Q(dir / L"nj.esp") + L" --no-journal " + j);
    CHECK(OkOf(r) && Lines(dir).empty() && std::filesystem::exists(dir / L"nj.esp"));
    // a real run writes one group, and says its op id
    r = RunJson(base + L"--ops " + Q(dir / L"ops.json") + L" --out " + Q(dir / L"ok.esp") + L" " + j);
    CHECK(OkOf(r));
    size_t n = 0;
    CHECK(GroupsWhole(Lines(dir), &n) && n == 1);
    const Value* ids = r.Find("journal_ops");
    CHECK(ids && ids->Items().size() == 1 && ids->Items()[0].IsString() && Lines(dir)[0].find(ids->Items()[0].AsString()) != std::string::npos);
    // in-process: ops refused write nothing either
    auto dir2 = Folder("nothing2");
    Saved s = Apply(in, {R"({"op":"set","form":"Test.esp:00FFFF","field":"FULL","value":"Zed"})"}, dir2);
    CHECK(!s.ok && Lines(dir2).empty());

    // a journal that cannot be written: the plugin is saved, the result says so
    auto dir3 = Folder("nothing3");
    WriteBytes(dir3 / L"Test.esp", in);
    WriteText(dir3 / L"afile", "this is a file, not a folder");
    r = RunJson(L"apply " + Q(dir3 / L"Test.esp") + L" --ops " + Q(dir / L"ops.json") + L" --out " + Q(dir3 / L"out.esp") + L" --journal " + Q(dir3 / L"afile"));
    CHECK(OkOf(r) && std::filesystem::exists(dir3 / L"out.esp"));
    CHECK(!StrAt(r, "journal_warning").empty());
    const Value* results = r.Find("results");
    CHECK(results && !results->Items().empty() && results->Items().back().Find("warnings") && !results->Items().back().Find("warnings")->Items().empty());
    // in-process the same
    JournalConfig().folder = (dir3 / L"afile").wstring();
    Fixture f(in);
    f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"FULL","value":"Y"})"));
    JournalSaveInfo ji;
    ji.how = "apply";
    ji.output = (dir3 / L"out.esp").wstring();
    CHECK(!JournalSaved(*f.ed, ji).empty());
    JournalConfig().folder.clear();
}

// Every filter alone and combined, a time range, the outputs.
void TestJournalFilters() {
    using namespace jn;
    auto dir = Folder("filters");
    Bytes in = SamplePlugin();
    Bytes cond = ConditionPlugin("INFO", Join({Sub("ENAM", Bytes(4, 0)), Sub("CTDA", Ctda(0, kOne, 72, 0x01000803, 0, 2, 0x00000014))}));
    // One journal: built by saving with the journal folder fixed (Apply sets it per call, so set it by hand here).
    auto applyShared = [&](const Bytes& b, std::initializer_list<const char*> ops, const char* how, const char* name) {
        Fixture f(b, name);
        for (const char* o : ops) {
            OpResult r = f.ed->Apply(Op(o));
            CHECK(r.ok);
        }
        JournalSaveInfo ji;
        ji.how = how;
        ji.input = (dir / L"in.esp").wstring();
        ji.output = (dir / (std::wstring(name, name + strlen(name)) + L".out")).wstring();
        ji.outputSha = "00";
        JournalConfig().folder = JournalOf(dir);
        JournalConfig().enabled = true;
        const std::string w = JournalSaved(*f.ed, ji);
        CHECK(w.empty());
    };
    applyShared(in, {R"({"op":"set","form":"Test.esp:000800","field":"FULL","value":"Renamed"})"}, "apply", "Test.esp");
    applyShared(cond, {R"({"op":"set","form":"Other.esp:000804","field":"CTDA[0].run_on","value":0})"}, "flag", "Other.esp");
    applyShared(in, {R"({"op":"add-record","type":"KYWD","edid":"FilterKw"})", R"({"op":"delete-record","form":"Test.esp:000802"})"}, "apply", "Test.esp");
    CHECK(Count(dir, {}) == 4);
    // each filter alone
    CHECK(Count(dir, {L"--op", L"set"}) == 2);
    CHECK(Count(dir, {L"--op", L"delete-record"}) == 1);
    CHECK(Count(dir, {L"--plugin", L"Other.esp"}) == 1);
    CHECK(Count(dir, {L"--plugin", L"test.esp"}) == 3);
    CHECK(Count(dir, {L"--plugin", (dir / L"Other.esp.out").wstring()}) == 1);
    CHECK(Count(dir, {L"--form", L"Test.esp:000800"}) == 1);
    CHECK(Count(dir, {L"--form", L"Test.esp:000802"}) == 1);
    CHECK(Count(dir, {L"--form", L"Other.esp:000804"}) == 1);
    CHECK(Count(dir, {L"--edid", L"TestSword"}) == 1);
    CHECK(Count(dir, {L"--edid", L"nobody"}) == 0);
    CHECK(Count(dir, {L"--type", L"INFO"}) == 1);
    CHECK(Count(dir, {L"--type", L"REFR"}) == 1);
    CHECK(Count(dir, {L"--field", L"FULL"}) == 1);
    CHECK(Count(dir, {L"--field", L"CTDA"}) == 1);
    CHECK(Count(dir, {L"--field", L"CTDA[0].reference"}) == 1);
    CHECK(Count(dir, {L"--field", L"DATA.value"}) == 0);
    CHECK(Count(dir, {L"--cause", L"ripple"}) == 3);  // the run on's reference, the header counts of the add and the delete
    CHECK(Count(dir, {L"--cause", L"asked"}) == 4);
    auto all = Groups(dir);
    CHECK(all.size() == 4);
    if (all.size() != 4) return;
    const std::string id2 = StrAt(*all[1].Find("op"), "op_id");
    CHECK(Count(dir, {L"--op-id", W(id2)}) == 1);
    CHECK(Count(dir, {L"--op-id", W(id2), L"--op-id", W(StrAt(*all[0].Find("op"), "op_id"))}) == 2);  // OR within one filter
    CHECK(Count(dir, {L"--batch", W(StrAt(*all[0].Find("op"), "batch"))}) == 4);  // one process, one batch
    CHECK(Count(dir, {L"--last", L"2"}) == 2 && Count(dir, {L"--last", L"1"}) == 1 && Count(dir, {L"--last", L"10"}) == 4);
    CHECK(StrAt(*Groups(dir, {L"--last", L"1"})[0].Find("op"), "op_name") == "delete-record");
    // OR within a repeated filter, AND across filters
    CHECK(Count(dir, {L"--op", L"set", L"--op", L"delete-record"}) == 3);
    CHECK(Count(dir, {L"--op", L"set", L"--cause", L"ripple"}) == 1);
    CHECK(Count(dir, {L"--op", L"set", L"--plugin", L"Test.esp"}) == 1);
    CHECK(Count(dir, {L"--type", L"INFO", L"--field", L"CTDA", L"--cause", L"ripple", L"--op", L"set", L"--plugin", L"Other.esp", L"--form", L"Other.esp:000804"}) == 1);
    CHECK(Count(dir, {L"--type", L"INFO", L"--op", L"delete-record"}) == 0);
    CHECK(Count(dir, {L"--form", L"Test.esp:000800", L"--form", L"Test.esp:000802"}) == 2);
    CHECK(Count(dir, {L"--form", L"Test.esp:000800", L"--cause", L"ripple"}) == 0);  // the entry filters hold for one entry together
    CHECK(Count(dir, {L"--field", L"CTDA[0].run_on", L"--cause", L"asked", L"--last", L"1"}) == 1);
    // with entry filters only the entries that pass are shown
    {
        auto g = Groups(dir, {L"--cause", L"ripple", L"--op", L"set", L"--plugin", L"Other.esp"});
        CHECK(g.size() == 1);
        if (g.size() == 1) {
            bool allRipple = !g[0].Find("entries")->Items().empty();
            for (const Value& e : g[0].Find("entries")->Items()) allRipple = allRipple && StrAt(e, "cause") == "ripple";
            CHECK(allRipple && g[0].Find("entries")->Items().size() < static_cast<size_t>(g[0].Find("op")->Find("entries")->AsInt()));
        }
    }
    // nothing found: exit 1
    CHECK(Query(dir, {L"--op", L"nope"}).rc == 1 && Query(dir, {L"--op", L"set"}).rc == 0);
    // a bad option or value: exit 2
    CHECK(Query(dir, {L"--bogus"}).rc == 2 && Query(dir, {L"--last", L"x"}).rc == 2 && Query(dir, {L"--since", L"yesterday-ish"}).rc == 2 &&
          Query(dir, {L"--cause", L"maybe"}).rc == 2 && Query(dir, {L"--json", L"--csv"}).rc == 2);

    // a time range: two groups of January, written into the journal with their own time
    for (const char* when : {"2026-01-15T12:00:00.000Z", "2026-01-20T08:30:00.000Z"}) {
        Fixture f(in);
        f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"FULL","value":"Old"})"));
        JournalSaveInfo ji;
        ji.how = "apply";
        ji.input = (dir / L"in.esp").wstring();
        ji.output = (dir / L"old.out").wstring();
        ji.outputSha = "00";
        auto groups = BuildJournalGroups(*f.ed, ji);
        CHECK(groups.size() == 1);
        groups[0].header.Set("time", Value::Str(when));
        CHECK(WriteJournalGroups(groups).empty());
    }
    CHECK(Count(dir, {}) == 6);
    CHECK(Count(dir, {L"--since", L"2026-01-01", L"--until", L"2026-02-01"}) == 2);
    CHECK(Count(dir, {L"--until", L"2026-01-15"}) == 1);  // a date alone for --until takes the whole day
    CHECK(Count(dir, {L"--until", L"2026-01-14"}) == 0);
    CHECK(Count(dir, {L"--since", L"2026-01-16"}) == 4 + 1);
    CHECK(Count(dir, {L"--since", L"2026-01-15T12:00:00Z", L"--until", L"2026-01-15T12:00:00.001Z"}) == 1);
    CHECK(Count(dir, {L"--since", L"2026-01-15T12:00:00.001Z", L"--until", L"2026-01-20T08:30:00Z"}) == 0);
    CHECK(Count(dir, {L"--since", L"2026-01-01 00:00", L"--until", L"2026-02-01 00:00"}) == 2);  // local time
    CHECK(Count(dir, {L"--since", L"2026-01-01", L"--until", L"2026-02-01", L"--op", L"set", L"--last", L"1"}) == 1);
    CHECK(Count(dir, {L"--since", L"2027-01-01"}) == 0);
    {
        // times are shown in local time in the text; JSON and CSV keep UTC
        Log l = Query(dir, {L"--since", L"2026-01-01", L"--until", L"2026-01-16"});
        CHECK(l.rc == 0 && l.out.find("(local)") != std::string::npos && l.out.find("Old") != std::string::npos);
        auto g = Groups(dir, {L"--until", L"2026-01-16"});
        CHECK(g.size() == 1 && StrAt(*g[0].Find("op"), "time") == "2026-01-15T12:00:00.000Z");
    }

    // the outputs
    Log text = Query(dir, {L"--op", L"set", L"--plugin", L"Other.esp"});
    CHECK(text.rc == 0 && text.out.find("[asked") != std::string::npos && text.out.find("[ripple") != std::string::npos && text.out.find("CTDA.run_on: 2 -> 0") != std::string::npos);
    CHECK(text.out.find("cleared") != std::string::npos);
    Log csv = Query(dir, {L"--csv"});
    CHECK(csv.rc == 0 && csv.out.rfind("op_id,time,op,", 0) == 0 && std::count(csv.out.begin(), csv.out.end(), '\n') == 7);
    Log ecsv = Query(dir, {L"--csv", L"--entries", L"--op", L"set", L"--plugin", L"Other.esp", L"--cause", L"ripple"});
    CHECK(ecsv.rc == 0 && ecsv.out.find("CTDA.reference") != std::string::npos && ecsv.out.find(",ripple,") != std::string::npos);
    Log ejson = Query(dir, {L"--json", L"--entries", L"--op", L"set", L"--plugin", L"Other.esp"});
    Value ev = Json(ejson.out);
    CHECK(ev.kind() == Value::Kind::List && !ev.Items().empty() && !StrAt(ev.Items()[0], "op_id").empty() && !StrAt(ev.Items()[0], "kind").empty());
    Log etext = Query(dir, {L"--entries", L"--op", L"set", L"--plugin", L"Other.esp"});
    CHECK(etext.rc == 0 && etext.out.find("run_on") != std::string::npos);
    // a plan needs one file: the selected ops wrote several
    Log plan = Query(dir, {L"--rollback-plan"});
    CHECK(plan.rc == 2 && plan.err.find("different files") != std::string::npos);
}

// The rollback plan puts the input's bytes back, for several kinds of op, a compressed record included.
void TestJournalRollbackRoundTrip() {
    using namespace jn;
    Bytes in = SamplePlugin();
    struct Case {
        const char* name;
        std::vector<const char*> ops;
    };
    const std::vector<Case> cases = {
        {"set", {R"({"op":"set","form":"Test.esp:000800","field":"FULL","value":"A new name"})", R"({"op":"set","form":"Test.esp:000800","field":"EDID","value":"Renamed"})"}},
        {"sub", {R"({"op":"add-sub","form":"Test.esp:000800","sig":"KWDA","after":"KWDA","raw":"01090001"})", R"({"op":"remove-sub","form":"Test.esp:000800","sig":"FULL"})"}},
        {"flags", {R"({"op":"set-flags","form":"Test.esp:000800","set":"0x400","clear":"0x0"})", R"({"op":"set-form-version","form":"Test.esp:000800","version":43})"}},
        {"records", {R"({"op":"add-record","type":"KYWD","edid":"RbKw"})", R"({"op":"delete-record","form":"Test.esp:000802"})", R"({"op":"delete-record","form":"Test.esp:000801","withChildren":true})"}},
        {"master", {R"({"op":"add-master","name":"Update.esm","at":"end"})", R"({"op":"set-header","author":"Somebody"})"}},
        {"override", {R"({"op":"remove-override","form":"Skyrim.esm:000900"})"}},
    };
    for (const Case& c : cases) {
        auto dir = Folder(c.name);
        Saved s;
        {
            JournalConfig().folder = JournalOf(dir);
            Fixture f(in);
            bool all = true;
            for (const char* o : c.ops) {
                OpResult r = f.ed->Apply(Op(o));
                if (!r.ok) printf("  journal test %s: %s refused: %s: %s\n", c.name, o, r.code.c_str(), r.message.c_str());
                all = all && r.ok;
            }
            CHECK(all);
            WriteBytes(dir / L"in.esp", in);
            SaveOptions so;
            so.overwrite = true;
            std::string err;
            CHECK(f.ed->Save((dir / L"out.esp").wstring(), so, &err));
            JournalSaveInfo ji;
            ji.how = "apply";
            ji.input = (dir / L"in.esp").wstring();
            ji.output = (dir / L"out.esp").wstring();
            CHECK(JournalSaved(*f.ed, ji).empty());
            s.out = ReadBytes(dir / L"out.esp");
        }
        CHECK(s.out != in);
        bool ok = false;
        Bytes back = RolledBack(dir, {}, s.out, &ok);
        CHECK(ok && back == in);
        if (back != in && ok) printf("  journal test %s: the plan did not give the input back (%zu bytes, input %zu)\n", c.name, back.size(), in.size());
    }
    // a compressed record: its stored bytes come back exactly
    {
        Bytes body = Join({Sub("EDID", Str("Compressed")), Sub("FULL", Str("A long enough name to be worth deflating: aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa")),
                           Sub("KSIZ", Bytes{1, 0, 0, 0}), Sub("KWDA", Bytes{0x18, 0xE7, 0x01, 0x00})});
        Bytes plugin = Join({Rec("TES4", 0, 0, Join({Sub("HEDR", Hedr(1.71f, 2, 0x801)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0))})),
                             Group(Label("WEAP"), 0, CompressedRec("WEAP", 0x01000800, body))});
        auto dir = Folder("compressed");
        Saved s = Apply(plugin, {R"({"op":"set","form":"Test.esp:000800","field":"FULL","value":"short"})"}, dir);
        CHECK(s.ok && s.res[0].ok && s.out != plugin);
        bool ok = false;
        CHECK(RolledBack(dir, {}, s.out, &ok) == plugin && ok);
    }
    // a plan for a whole run of ops: every op of two saves, last first (one file)
    {
        auto dir = Folder("twosaves");
        Saved a = Apply(in, {R"({"op":"set","form":"Test.esp:000800","field":"FULL","value":"First"})"}, dir);
        // the second save edits the first's output
        Saved b;
        {
            JournalConfig().folder = JournalOf(dir);
            Fixture f(a.out);
            f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"FULL","value":"Second"})"));
            f.ed->Apply(Op(R"({"op":"add-record","type":"KYWD","edid":"Later"})"));
            SaveOptions so;
            so.overwrite = true;
            std::string err;
            CHECK(f.ed->Save((dir / L"out.esp").wstring(), so, &err));
            JournalSaveInfo ji;
            ji.how = "apply";
            ji.input = (dir / L"in.esp").wstring();
            ji.output = (dir / L"out.esp").wstring();
            CHECK(JournalSaved(*f.ed, ji).empty());
            b.out = ReadBytes(dir / L"out.esp");
        }
        auto g = Groups(dir);
        CHECK(g.size() == 3);
        bool ok = false;
        CHECK(RolledBack(dir, {}, b.out, &ok) == in && ok);
        // only the last two
        std::vector<std::wstring> last2 = {L"--last", L"2"};
        CHECK(RolledBack(dir, last2, b.out, &ok) == a.out && ok);
    }
    // the plan is text the user can read; --out writes it, never over a file without --overwrite
    {
        auto dir = Folder("planfile");
        Saved s = Apply(in, {R"({"op":"set","form":"Test.esp:000800","field":"FULL","value":"X"})"}, dir);
        Log l = Query(dir, {L"--rollback-plan", L"--out", (dir / L"plan.json").wstring()});
        CHECK(l.rc == 0 && std::filesystem::exists(dir / L"plan.json") && l.out.empty());
        const Bytes planBytes = ReadBytes(dir / L"plan.json");
        Value plan = Json(std::string(planBytes.begin(), planBytes.end()));
        CHECK(plan.kind() == Value::Kind::List && plan.Items().size() == 1 && StrAt(plan.Items()[0], "op") == "restore" && StrAt(plan.Items()[0], "note").find("rolls back") == 0);
        CHECK(Query(dir, {L"--rollback-plan", L"--out", (dir / L"plan.json").wstring()}).rc == 2);
        CHECK(Query(dir, {L"--rollback-plan", L"--out", (dir / L"plan.json").wstring(), L"--overwrite"}).rc == 0);
        (void)s;
    }
}

// Two processes (and two threads) appending at once: no group is cut by another's lines.
void TestJournalConcurrentAppends() {
    using namespace jn;
    auto dir = Folder("concurrent");
    Bytes in = SamplePlugin();
    WriteBytes(dir / L"Test.esp", in);
    WriteText(dir / L"ops.json", R"([{"op":"set","form":"Test.esp:000800","field":"FULL","value":"Zed"},{"op":"add-sub","form":"Test.esp:000800","sig":"KWDA","raw":"01090001"},{"op":"add-record","type":"KYWD","edid":"Conc"}])");
    const std::wstring exe = skqe::platform::ExePath();
    const auto skqeW = std::filesystem::path(exe).parent_path() / kSkqeWExe;
    if (!std::filesystem::exists(skqeW)) {
        printf("FAILED: skqe-w.exe not found next to the tests\n");
        ++g_failed;
        return;
    }
    const int kRuns = 12;
#ifdef _WIN32
    std::vector<PROCESS_INFORMATION> procs;
    for (const wchar_t* tag : {L"A", L"B"}) {
        std::wstring bat = L"@echo off\r\nfor /L %%i in (1,1," + std::to_wstring(kRuns) + L") do \"" + skqeW.wstring() + L"\" apply " + Q(dir / L"Test.esp") + L" --ops " +
                           Q(dir / L"ops.json") + L" --out \"" + (dir / (std::wstring(L"out_") + tag + L"_%%i.esp")).wstring() + L"\" --journal " + Q(dir / L"journal") +
                           L" >nul 2>" SKQE_NULL_DEVICE_W L"\r\n";
        std::ofstream b(dir / (std::wstring(L"run_") + tag + L".bat"), std::ios::binary);
        std::string narrow(bat.begin(), bat.end());
        b.write(narrow.data(), static_cast<std::streamsize>(narrow.size()));
        b.close();
        std::wstring cmd = L"cmd.exe /c \"" + (dir / (std::wstring(L"run_") + tag + L".bat")).wstring() + L"\"";
        STARTUPINFOW si{};
        si.cb = sizeof(si);
        PROCESS_INFORMATION pi{};
        if (CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) procs.push_back(pi);
    }
#else
    // Linux: two shell loops, each running skqe-w kRuns times
    std::vector<std::unique_ptr<skqe::platform::Process>> procs;
    for (const wchar_t* tag : {L"A", L"B"}) {
        const std::wstring sh = L"for i in $(seq 1 " + std::to_wstring(kRuns) + L"); do '" + skqeW.wstring() + L"' apply '" + (dir / L"Test.esp").wstring() + L"' --ops '" +
                                (dir / L"ops.json").wstring() + L"' --out '" + (dir / (std::wstring(L"out_") + tag + L"_")).wstring() + L"'\"$i\"'.esp' --journal '" + (dir / L"journal").wstring() +
                                L"' >/dev/null 2>/dev/null; done";
        auto p = std::make_unique<skqe::platform::Process>();
        std::string err;
        if (p->Start({L"/bin/sh", L"-c", sh}, (dir / (std::wstring(L"run_") + tag + L".log")).wstring(), false, &err)) procs.push_back(std::move(p));
    }
#endif
    CHECK(procs.size() == 2);
    JournalConfig().folder = JournalOf(dir);  // before any thread reads it
    // two threads in this process write big groups meanwhile
    std::vector<std::thread> threads;
    std::atomic<int> threadProblems{0};
    for (int t = 0; t < 2; ++t) {
        threads.emplace_back([&, t] {
            for (int k = 0; k < 6; ++k) {
                JournalGroup g;
                g.opId = "thread-" + std::to_string(t) + "-" + std::to_string(k);
                // a group past the append chunk (16 MB) in one of them: the lock is what keeps it whole
                if (k == 0) {
                    Value big = Value::Map();
                    big.Set("kind", Value::Str("value"));
                    big.Set("before", Value::Str(std::string(18u << 20, 'z')));
                    JournalGroupAdd(&g, big);
                }
                Value h = Value::Map();
                h.Set("line", Value::Str("op"));
                h.Set("op_id", Value::Str(g.opId));
                h.Set("time", Value::Str("2026-02-03T04:05:06.007Z"));
                h.Set("entries", Value::Int(300 + (k == 0 ? 1 : 0)));
                g.header = h;
                for (int i = 0; i < 300; ++i) {
                    Value e = Value::Map();
                    e.Set("kind", Value::Str("value"));
                    e.Set("field", Value::Str("X" + std::to_string(i)));
                    e.Set("before", Value::Str(std::string(200, 'a' + t)));
                    JournalGroupAdd(&g, e);
                }
                if (!WriteJournalGroups({g}).empty()) ++threadProblems;
            }
        });
    }
    for (auto& t : threads) t.join();
#ifdef _WIN32
    for (auto& p : procs) {
        WaitForSingleObject(p.hProcess, 120000);
        CloseHandle(p.hProcess);
        CloseHandle(p.hThread);
    }
#else
    for (auto& p : procs) p->Wait();
#endif
    JournalConfig().folder.clear();
    CHECK(threadProblems == 0);
    size_t n = 0;
    std::vector<std::string> lines = Lines(dir);
    CHECK(GroupsWhole(lines, &n));
    // 2 processes x 12 runs x 3 ops, and 12 thread groups
    CHECK(n == 2 * kRuns * 3 + 12);
    if (n != 2 * kRuns * 3 + 12) printf("  journal test: %zu groups, expected %d\n", n, 2 * kRuns * 3 + 12);
}

// Every way of saving: the flag form, apply, a navmesh-free upgrade-le, check --fix; and the others through the journal they left.
void TestJournalEntryPoints() {
    using namespace jn;
    auto dir = Folder("entrypoints");
    Bytes in = SamplePlugin();
    WriteBytes(dir / L"Test.esp", in);
    const std::wstring j = L"--journal " + Q(dir / L"journal");
    // the flag form
    Value r = RunJson(L"set " + Q(dir / L"Test.esp") + L" --form Test.esp:000800 --field FULL --value Flag --out " + Q(dir / L"flag.esp") + L" " + j);
    CHECK(OkOf(r));
    // new-plugin
    r = RunJson(L"new-plugin " + Q(dir / L"new.esp") + L" --author Me " + j);
    CHECK(OkOf(r));
    // upgrade-le on an LE plugin
    {
        Bytes weap = Join({Sub("EDID", Str("Le")), Sub("KSIZ", Bytes{1, 0, 0, 0}), Sub("KWDA", Bytes{0x18, 0xE7, 0x01, 0x00})});
        Bytes le = LePlugin({"Skyrim.esm"}, Group(Label("WEAP"), 0, Rec("WEAP", 0, 0x01000800, weap, 43)));
        WriteBytes(dir / L"le.esp", le);
        r = RunJson(L"upgrade-le " + Q(dir / L"le.esp") + L" --out " + Q(dir / L"le2.esp") + L" " + j);
        CHECK(OkOf(r));
    }
    // regenerate (a flag-form op that rewrites records)
    r = RunJson(L"regenerate " + Q(dir / L"Test.esp") + L" --out " + Q(dir / L"regen.esp") + L" " + j);
    (void)r;
    // check --fix
    {
        Bytes bad = in;
        WriteBytes(dir / L"fix.esp", bad);
        RunSkqeedit(L"check " + Q(dir / L"fix.esp") + L" --fix --out " + Q(dir / L"fixed.esp") + L" " + j);
    }
    // the edit menu's save
    {
        JournalConfig().folder = JournalOf(dir);
        Fixture f(in);
        f.ed->Apply(Op(R"({"op":"set","form":"Test.esp:000800","field":"FULL","value":"Menu"})"));
        SaveOptions so;
        so.overwrite = true;
        std::string err;
        CHECK(f.ed->Save((dir / L"menu.esp").wstring(), so, &err));
        JournalSaveInfo ji;
        ji.how = "edit menu";
        ji.input = (dir / L"Test.esp").wstring();
        ji.output = (dir / L"menu.esp").wstring();
        CHECK(JournalSaved(*f.ed, ji).empty());
        JournalConfig().folder.clear();
    }
    auto g = Groups(dir);
    std::set<std::string> how, ops;
    for (const Value& x : g) {
        how.insert(StrAt(*x.Find("op"), "how"));
        ops.insert(StrAt(*x.Find("op"), "op_name"));
    }
    CHECK(how.count("flag") && how.count("new-plugin") && how.count("edit menu"));
    CHECK(ops.count("set") && ops.count("upgrade-le") && ops.count("set-header"));
    // the environment names the folder when --journal does not
    {
        auto envDir = Folder("entrypoints_env");
        PutEnvW(L"SKQE_W_JOURNAL", (envDir / L"viaenv").wstring().c_str());
        r = RunJson(L"set " + Q(dir / L"Test.esp") + L" --form Test.esp:000800 --field FULL --value Env --out " + Q(envDir / L"o.esp"));
        PutEnvW(L"SKQE_W_JOURNAL", nullptr);
        CHECK(OkOf(r));
        std::error_code ec;
        CHECK(std::filesystem::exists(envDir / L"viaenv", ec));
        Log l;
        std::vector<std::wstring> args = {L"--json"};
        PutEnvW(L"SKQE_W_JOURNAL", (envDir / L"viaenv").wstring().c_str());
        l.rc = JournalLogCommand(args, &l.out, &l.err);
        PutEnvW(L"SKQE_W_JOURNAL", nullptr);
        CHECK(l.rc == 0 && Json(l.out).Items().size() == 1);
    }
    // `skqe-w log` itself
    {
        Log l;
        std::string out = RunSkqeedit(L"log " + j + L" --op set --json");
        Value v = Json(out);
        CHECK(v.kind() == Value::Kind::List && v.Items().size() >= 1);
    }
}

// The other tests run skqe-w.exe and the edit menu with the default journal folder (under the tests' own %LOCALAPPDATA%): the
// saves of eslify run / patch, the navmesh patch ops, regenerate and the menu are in it, with the way each was run. Only in a full run.
void TestJournalLeftByOtherTests() {
    using namespace jn;
    JournalConfig().folder.clear();
    PutEnvW(L"SKQE_W_JOURNAL", nullptr);
    std::string out, err;
    if (JournalLogCommand({L"--csv"}, &out, &err) != 0) {
        printf("  (no journal left by the other tests: a partial run)\n");
        return;
    }
    std::map<std::string, int> how, ops;
    std::istringstream in(out);
    std::string line;
    std::getline(in, line);
    while (std::getline(in, line)) {
        std::vector<std::string> f;
        std::string cur;
        for (char c : line) {
            if (c == ',') f.push_back(cur), cur.clear();
            else cur.push_back(c);
        }
        f.push_back(cur);
        if (f.size() > 5) ++ops[f[2]], ++how[f[4]];
    }
    std::string said;
    for (const auto& [k, n] : how) said += " " + k + "=" + std::to_string(n);
    printf("  journal left by the other tests:%s\n", said.c_str());
    said.clear();
    for (const auto& [k, n] : ops) said += " " + k + "=" + std::to_string(n);
    printf("  ops:%s\n", said.c_str());
    if (how.empty()) return;
    CHECK(how.count("flag") && how.count("eslify run"));
    CHECK(how.count("eslify patch"));
    CHECK(ops.count("apply-map"));
}

