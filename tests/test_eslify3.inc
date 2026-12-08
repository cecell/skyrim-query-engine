// ESLification phase 2, review round: verify (duplicates, the whole record header, subrecord order, old IDs in
// undecoded data, all of TES4, group placement, every plugin of the plan, Strings), plan (unreadable dependents,
// plan-check, the catalog, the name case, the out-plan guard, HEDR 1.70 dependents), the map text (malformed rows,
// repeated header lines).

Bytes EslifyDependentOnam(uint32_t tes4Flags, const std::vector<uint32_t>& onam, const Bytes& records) {
    Bytes on;
    for (uint32_t v : onam) U32(&on, v);
    Bytes tes4 = Join({Sub("HEDR", Hedr(1.71f, 1, 0x801)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0)), Sub("MAST", Str("Test.esp")),
                       Sub("DATA", Bytes(8, 0)), Sub("ONAM", on), Sub("INTV", Bytes{1, 0, 0, 0})});
    return Join({Rec("TES4", tes4Flags, 0, tes4), records});
}

// Act.esp: a WEAP naming two keywords of Test.esp (with subrecords the catalog has no layout for), a second WEAP, and an
// interior cell of its own with one reference. The arguments make the tampered copies.
struct ActOptions {
    uint32_t kw1 = 0x01002000, kw2 = 0x01002001, flags = 0;
    uint16_t formVersion = 44;
    bool dupFirst = false, swapExtra = false;
    uint32_t zzb = 0x01009999;
    uint32_t childGroupType = 9;
    bool emptyGroup = false;  // an empty top-level group at the end, the header's record count raised to match
};
Bytes ActPlugin(const ActOptions& o) {
    Bytes zz;
    U32(&zz, o.zzb);
    Bytes extra = o.swapExtra ? Join({Sub("ZZA2", Str("b")), Sub("ZZA1", Str("a")), Sub("ZZB1", zz)}) : Join({Sub("ZZA1", Str("a")), Sub("ZZA2", Str("b")), Sub("ZZB1", zz)});
    Bytes w1 = Rec("WEAP", o.flags, 0x02000800, Weap("W", {o.kw1, o.kw2}, extra), o.formVersion);
    Bytes w2 = Rec("WEAP", 0, 0x02000801, Weap("Other", {}));
    Bytes weap = o.dupFirst ? EslifyWeapGroup({w1, w1, w2}) : EslifyWeapGroup({w1, w2});
    Bytes refr = Rec("REFR", 0, 0x02000901, Sub("DATA", Bytes(24, 0)));
    Bytes cell = Group(Label("CELL"), 0,
                       Group(4, 2, Group(0, 3, Join({Rec("CELL", 0, 0x02000900, Sub("EDID", Str("Cell"))), Group(0x02000900, o.childGroupType, refr)}))));
    if (o.emptyGroup) return EslifyDependent(1.71f, Join({weap, cell, Group(Label("GLOB"), 0, Bytes{})}), 2);
    return EslifyDependent(1.71f, Join({weap, cell}));
}

void CopyFolder(const std::filesystem::path& from, const std::filesystem::path& to) {
    std::error_code ec;
    std::filesystem::remove_all(to, ec);
    std::filesystem::create_directories(to);
    for (const auto& e : std::filesystem::directory_iterator(from)) std::filesystem::copy(e.path(), to / e.path().filename(), std::filesystem::copy_options::recursive);
}

void TestEslifyReview() {
    auto temp = TestTemp() / L"skqeedit_eslify3";
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
    auto data = temp / L"Data";
    std::filesystem::create_directories(data);
    WriteBytes(data / L"Test.esp", EslifyPlugin(1.71f, true, {0x2000, 0x2001, 0x2002, 0x2003, 0x2004}));
    WriteBytes(data / L"Act.esp", ActPlugin({}));
    WriteBytes(data / L"Free.esp", EslifyDependent(1.71f, EslifyWeapGroup({Rec("WEAP", 0, 0x02000800, Weap("W", {}))})));
    WriteBytes(data / L"Other.esp", EslifyPlugin(1.71f, true, {0x2000}));  // names Skyrim.esm only: not a dependent
    WriteBytes(data / L"Esm.esp", EslifyDependentOnam(0x1, {0x01002002}, Group(Label("KYWD"), 0, Rec("KYWD", 0, 0x01002002, Join({Sub("EDID", Str("K")), Sub("CNAM", Bytes{0, 0, 0, 0})})))));
    WriteText(temp / L"lo.txt", "*Test.esp\n*Act.esp\n*Free.esp\n*Esm.esp\n*Other.esp\n");
    const std::wstring plan = Q(temp / L"plan");
    int rc = 0;
    std::string out = RunSkqeeditRc(L"eslify plan --data " + Q(data) + L" --plugin Test.esp --load-order " + Q(temp / L"lo.txt") + L" --out-plan " + plan, &rc);
    CHECK(rc == 0);
    Value p = ReadJsonFile(temp / L"plan" / L"plan.json");
    // Nothing is compared as a set unless the plan says so, and no old-looking bytes are accepted unless it lists them.
    CHECK(p.Find("order_free_lists") && p.Find("order_free_lists")->Items().empty() && p.Find("known_lookalikes") && p.Find("known_lookalikes")->Items().empty());
    const Value* act = DependentOf(p, "Act.esp");
    CHECK(act && StrAt(*act, "status") == "update" && IntAt(*act, "records_to_visit") == 1);
    const Value* esm = DependentOf(p, "Esm.esp");
    CHECK(esm && StrAt(*esm, "status") == "update");
    CHECK(DependentOf(p, "Free.esp") && StrAt(*DependentOf(p, "Free.esp"), "status") == "no_change");
    // The compacted set, as compact-light --dependents makes it.
    auto c1 = temp / L"c1";
    Value r = RunJson(L"compact-light " + Q(data / L"Test.esp") + L" --dependents --esl --load-order " + Q(temp / L"lo.txt") + L" --data " + Q(data) + L" --out " +
                      Q(c1 / L"Test.esp") + L" --no-map-doc");
    CHECK(OkOf(r));
    out = RunSkqeeditRc(L"eslify verify " + plan + L" --compacted " + Q(c1), &rc);
    if (rc != 0) printf("%s\n", out.c_str());
    CHECK(rc == 0 && out.find("RESULT: PASSED") != std::string::npos);
    // The fixture builder reproduces what compact-light wrote: tampered copies differ in one thing only.
    ActOptions good;
    good.kw1 = 0x01000800;
    good.kw2 = 0x01000801;
    CHECK(ReadBytes(c1 / L"Act.esp") == ActPlugin(good));

    auto tamper = [&](const char* name, const std::function<void(const std::filesystem::path&)>& f, const char* expect) {
        auto c = temp / (std::wstring(L"t_") + std::wstring(name, name + strlen(name)));
        CopyFolder(c1, c);
        f(c);
        std::string o = RunSkqeeditRc(L"eslify verify " + plan + L" --compacted " + Q(c), &rc);
        if (rc != 2 || o.find(expect) == std::string::npos) printf("  tamper %s: exit %d, expected \"%s\", output:\n%s\n", name, rc, expect, o.c_str());
        CHECK(rc == 2 && o.find(expect) != std::string::npos);
    };
    auto act2 = [&](const std::filesystem::path& c, ActOptions o) {
        o.kw1 = 0x01000800;
        o.kw2 = 0x01000801;
        WriteBytes(c / L"Act.esp", ActPlugin(o));
    };
    // H1: a record twice (an unlisted one and a listed one): the second copy must not overwrite the first.
    tamper("dup_listed", [&](const auto& c) { ActOptions o; o.dupFirst = true; act2(c, o); }, "2 times");
    tamper("dup_unlisted", [&](const auto& c) {
        Bytes b = ReadBytes(c / L"Act.esp");
        // The second WEAP (Other) written twice in its group: rebuild the plugin with it doubled.
        Bytes refr = Rec("REFR", 0, 0x02000901, Sub("DATA", Bytes(24, 0)));
        Bytes zz;
        U32(&zz, 0x01009999);
        Bytes extra = Join({Sub("ZZA1", Str("a")), Sub("ZZA2", Str("b")), Sub("ZZB1", zz)});
        Bytes w1 = Rec("WEAP", 0, 0x02000800, Weap("W", {0x01000800, 0x01000801}, extra));
        Bytes w2 = Rec("WEAP", 0, 0x02000801, Weap("Other", {}));
        Bytes cell = Group(Label("CELL"), 0, Group(4, 2, Group(0, 3, Join({Rec("CELL", 0, 0x02000900, Sub("EDID", Str("Cell"))), Group(0x02000900, 9, refr)}))));
        WriteBytes(c / L"Act.esp", EslifyDependent(1.71f, Join({EslifyWeapGroup({w1, w2, w2}), cell})));
    }, "2 times");
    // H2: the whole record header of a listed record: Deleted, Initially Disabled, form version.
    tamper("deleted", [&](const auto& c) { ActOptions o; o.flags = 0x20; act2(c, o); }, "record header changed");
    tamper("disabled", [&](const auto& c) { ActOptions o; o.flags = 0x800; act2(c, o); }, "record header changed");
    tamper("formver", [&](const auto& c) { ActOptions o; o.formVersion = 43; act2(c, o); }, "record header changed");
    // H3: the subrecords of a listed record in another order.
    tamper("reorder", [&](const auto& c) { ActOptions o; o.swapExtra = true; act2(c, o); }, "does not decode to the planned values");
    // M1: an old FormID in a subrecord the decoder cannot read is never accepted.
    tamper("undecoded_old_id", [&](const auto& c) { ActOptions o; o.zzb = 0x01002003; act2(c, o); }, "cannot read");
    // N3: an empty group with the header's count raised (no record is lost, the count is consistent): still a failure.
    tamper("empty_group", [&](const auto& c) { ActOptions o; o.emptyGroup = true; act2(c, o); }, "empty group");
    // Files that are not plugins or Strings are not verify's to account for: said, not failed.
    {
        auto c = temp / L"t_other_files";
        CopyFolder(c1, c);
        std::filesystem::create_directories(c / L"Scripts");
        WriteText(c / L"Scripts" / L"a.pex", "x");
        WriteText(c / L"Free.esp.bak", "x");
        WriteText(c / L"Archive.bsa", "x");
        out = RunSkqeeditRc(L"eslify verify " + plan + L" --compacted " + Q(c), &rc);
        CHECK(rc == 0 && out.find("3 file(s)") != std::string::npos && out.find(std::string("Scripts") + static_cast<char>(skqe::platform::kSep) + "a.pex") != std::string::npos && out.find("Archive.bsa") != std::string::npos &&
              out.find("Free.esp.bak") != std::string::npos);
    }
    // M3: the temporary children of a cell turned persistent.
    tamper("grouptype", [&](const auto& c) { ActOptions o; o.childGroupType = 8; act2(c, o); }, "sits in groups");
    // M2: all of TES4: INTV, ONAM.
    tamper("intv", [&](const auto& c) { CHECK(PatchFile(c / L"Act.esp", Bytes{'I', 'N', 'T', 'V', 4, 0, 1, 0, 0, 0}, Bytes{'I', 'N', 'T', 'V', 4, 0, 2, 0, 0, 0})); }, "INTV");
    tamper("onam", [&](const auto& c) { CHECK(PatchFile(c / L"Esm.esp", Bytes{0x02, 0x08, 0x00, 0x01}, Bytes{0x02, 0x20, 0x00, 0x01})); }, "ONAM");
    // M4: every plugin of the plan, and nothing else.
    tamper("nochange", [&](const auto& c) { CHECK(PatchFile(c / L"Free.esp", Str("W"), Str("V"))); }, "byte-identical");
    tamper("extra", [&](const auto& c) { std::filesystem::copy_file(data / L"Free.esp", c / L"Unrelated.esp"); }, "does not name");
    tamper("strings", [&](const auto& c) {
        std::filesystem::create_directories(data / L"Strings");
        WriteText(data / L"Strings" / L"Loc_english.STRINGS", "aaaa");
        std::filesystem::create_directories(c / L"Strings");
        WriteText(c / L"Strings" / L"Loc_english.STRINGS", "aaab");
    }, "Strings\\Loc_english.STRINGS");
    // Names are looked up ignoring case, as on Windows (on Linux a lookup by the plan's spelling found nothing and the check was skipped):
    // a folder spelled "strings" holding a table that differs from Data's, and a plugin file spelled "free.esp" that changed.
    tamper("strings_lowercase_folder", [&](const auto& c) {
        std::filesystem::create_directories(c / L"strings");
        WriteText(c / L"strings" / L"Loc_english.STRINGS", "aaab");
    }, "Strings\\Loc_english.STRINGS");
    tamper("nochange_lowercase_file", [&](const auto& c) {
        std::filesystem::rename(c / L"Free.esp", c / L"free.esp");
        CHECK(PatchFile(c / L"free.esp", Str("W"), Str("V")));
    }, "byte-identical");
    // The same table, byte for byte: fine. (Data's Strings folder changes the listing's digest: not part of the plugin listing.)
    {
        auto c = temp / L"t_strings_same";
        CopyFolder(c1, c);
        std::filesystem::create_directories(c / L"Strings");
        WriteText(c / L"Strings" / L"Loc_english.STRINGS", "aaaa");
        out = RunSkqeeditRc(L"eslify verify " + plan + L" --compacted " + Q(c), &rc);
        CHECK(rc == 0 && out.find("Strings\\Loc_english.STRINGS: identical") != std::string::npos);
    }
    std::filesystem::remove_all(data / L"Strings", ec);

    // N1: a plugin touched without its bytes changing (a redeploy) does not refuse the plan; a plugin removed, or an
    // unstamped one that now names the target, does.
    {
        const auto later = std::filesystem::file_time_type::clock::now() + std::chrono::hours(2);
        std::filesystem::last_write_time(data / L"Free.esp", later);
        out = RunSkqeeditRc(L"eslify plan-check " + plan, &rc);
        CHECK(rc == 0 && out.find("still describes Data") != std::string::npos && out.find("Free.esp: its size or modified time changed") != std::string::npos);
        out = RunSkqeeditRc(L"eslify verify " + plan + L" --compacted " + Q(c1), &rc);
        CHECK(rc == 0 && out.find("RESULT: PASSED") != std::string::npos);
        // The unstamped Other.esp touched: fine; rewritten to name the target: refused; restored (new time): fine; removed: refused.
        const Bytes otherKeep = ReadBytes(data / L"Other.esp");
        std::filesystem::last_write_time(data / L"Other.esp", later);
        out = RunSkqeeditRc(L"eslify plan-check " + plan, &rc);
        CHECK(rc == 0 && out.find("Other.esp: its size or modified time changed") != std::string::npos);
        WriteBytes(data / L"Other.esp", EslifyDependent(1.71f, EslifyWeapGroup({Rec("WEAP", 0, 0x02000800, Weap("W", {0x01002000}))})));
        out = RunSkqeeditRc(L"eslify plan-check " + plan, &rc);
        CHECK(rc == 2 && out.find("Other.esp (changed, and now names Test.esp as a master)") != std::string::npos);
        WriteBytes(data / L"Other.esp", otherKeep);
        out = RunSkqeeditRc(L"eslify plan-check " + plan, &rc);
        CHECK(rc == 0);
        std::filesystem::remove(data / L"Other.esp");
        out = RunSkqeeditRc(L"eslify plan-check " + plan, &rc);
        CHECK(rc == 2 && out.find("Other.esp (removed)") != std::string::npos);
        WriteBytes(data / L"Other.esp", otherKeep);
    }
    // N2: plan.json is stamped: a hand edit is refused; a relaxation the plan carries is said by verify even when the stamp
    // was renewed on purpose.
    {
        const Bytes keep = ReadBytes(temp / L"plan" / L"plan.json");
        const Bytes keepSide = ReadBytes(temp / L"plan" / L"plan.sha256");
        std::string text(keep.begin(), keep.end());
        const size_t at = text.find("\"order_free_lists\": []");
        CHECK(at != std::string::npos);
        std::string edited = text;
        edited.replace(at, 22, "\"order_free_lists\": [\"ZZA1\"]");
        WriteText(temp / L"plan" / L"plan.json", edited);
        out = RunSkqeeditRc(L"eslify plan-check " + plan, &rc);
        CHECK(rc == 2 && out.find("plan.json changed since the plan was made") != std::string::npos);
        out = RunSkqeeditRc(L"eslify verify " + plan + L" --compacted " + Q(c1), &rc);
        CHECK(rc == 2 && out.find("plan.json changed") != std::string::npos);
        std::string sha;
        CHECK(FileSha256((temp / L"plan" / L"plan.json").wstring(), &sha));
        WriteText(temp / L"plan" / L"plan.sha256", sha + "\n");
        out = RunSkqeeditRc(L"eslify verify " + plan + L" --compacted " + Q(c1), &rc);
        CHECK(rc == 0 && out.find("WARN  plan.json's order_free_lists names ZZA1") != std::string::npos);
        // And without the sidecar the plan is not trusted.
        std::filesystem::remove(temp / L"plan" / L"plan.sha256");
        out = RunSkqeeditRc(L"eslify plan-check " + plan, &rc);
        CHECK(rc == 2 && out.find("plan.sha256") != std::string::npos);
        WriteBytes(temp / L"plan" / L"plan.json", keep);
        WriteBytes(temp / L"plan" / L"plan.sha256", keepSide);
        out = RunSkqeeditRc(L"eslify plan-check " + plan, &rc);
        CHECK(rc == 0);
    }
    // M5: the plan describes Data: a plugin added since (one that names the target) refuses a later run, so do a changed
    // map file of the plan and a changed plugins.txt; plan-check says so.
    out = RunSkqeeditRc(L"eslify plan-check " + plan, &rc);
    CHECK(rc == 0 && out.find("still describes Data") != std::string::npos);
    {
        WriteBytes(data / L"Zz New.esp", EslifyDependent(1.71f, EslifyWeapGroup({Rec("WEAP", 0, 0x02000800, Weap("W", {0x01002000}))})));
        out = RunSkqeeditRc(L"eslify plan-check " + plan, &rc);
        CHECK(rc == 2 && out.find("Zz New.esp (added)") != std::string::npos);
        out = RunSkqeeditRc(L"eslify verify " + plan + L" --compacted " + Q(c1), &rc);
        CHECK(rc == 2 && out.find("Zz New.esp (added)") != std::string::npos && out.find("RESULT: FAILED") != std::string::npos);
        std::filesystem::remove(data / L"Zz New.esp");
        out = RunSkqeeditRc(L"eslify plan-check " + plan, &rc);
        // The listing carries the plugin's time: a file removed again is the listing as it was.
        CHECK(rc == 0);
    }
    {
        Bytes keep = ReadBytes(temp / L"plan" / L"Test.esp.json");
        Bytes edited = keep;
        const std::string needle = "\"000800\"";
        auto it = std::search(edited.begin(), edited.end(), needle.begin(), needle.end());
        CHECK(it != edited.end());
        if (it != edited.end()) *(it + 5) = '1';
        WriteBytes(temp / L"plan" / L"Test.esp.json", edited);
        out = RunSkqeeditRc(L"eslify plan-check " + plan, &rc);
        CHECK(rc == 2 && out.find("Test.esp.json changed since the plan was made") != std::string::npos);
        out = RunSkqeeditRc(L"eslify verify " + plan + L" --compacted " + Q(c1), &rc);
        CHECK(rc == 2);
        WriteBytes(temp / L"plan" / L"Test.esp.json", keep);
        const Bytes loBytes = ReadBytes(temp / L"lo.txt");
        const std::string text(loBytes.begin(), loBytes.end());
        WriteText(temp / L"lo.txt", text + "*Other.esp\n");
        out = RunSkqeeditRc(L"eslify plan-check " + plan, &rc);
        CHECK(rc == 2 && out.find("plugins.txt") != std::string::npos);
        WriteText(temp / L"lo.txt", text);
        out = RunSkqeeditRc(L"eslify plan-check " + plan, &rc);
        CHECK(rc == 0);
    }
    {
        // patterns.json and the exe: the library check, with another patterns file.
        Value pv = ReadJsonFile(temp / L"plan" / L"plan.json");
        const std::wstring exe = skqe::platform::ExePath();
        std::filesystem::path folder = std::filesystem::path(exe).parent_path();
        std::vector<std::string> problems;
        CHECK(PlanCheck(pv, (temp / L"plan").wstring(), (folder / kSkqeWExe).wstring(), (folder / L"patterns.json").wstring(), &problems));
        WriteText(temp / L"patterns_other.json", "{}");
        problems.clear();
        CHECK(!PlanCheck(pv, (temp / L"plan").wstring(), (folder / kSkqeWExe).wstring(), (temp / L"patterns_other.json").wstring(), &problems) && problems.size() == 1 &&
              problems[0].find("patterns.json changed") != std::string::npos);
        problems.clear();
        CHECK(!PlanCheck(pv, (temp / L"plan").wstring(), (temp / L"patterns_other.json").wstring(), (folder / L"patterns.json").wstring(), &problems) && problems.size() == 1 &&
              problems[0].find("skqe-w itself") != std::string::npos);
    }
    std::filesystem::remove_all(temp, ec);
}

void TestEslifyReviewPlan() {
    auto temp = TestTemp() / L"skqeedit_eslify3_plan";
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
    auto data = temp / L"Data";
    std::filesystem::create_directories(data);
    WriteBytes(data / L"Test.esp", EslifyPlugin(1.71f, true, {0x2000, 0x2001, 0x2002, 0x2003, 0x2004}));
    WriteText(temp / L"lo.txt", "*Test.esp\n");
    int rc = 0;
    std::string out;
    auto plan = [&](const char* sub, const wchar_t* more = L"") {
        out = RunSkqeeditRc(L"eslify plan --data " + Q(data) + L" --plugin Test.esp --load-order " + Q(temp / L"lo.txt") + L" --out-plan " + Q(temp / std::wstring(sub, sub + strlen(sub))) + L" " + more, &rc);
        return ReadJsonFile(temp / std::wstring(sub, sub + strlen(sub)) / L"plan.json");
    };
    // H4: a dependent the records of which don't read, but its TES4 names the target: STOP, named.
    {
        Bytes good = EslifyDependent(1.71f, EslifyWeapGroup({Rec("WEAP", 0, 0x02000800, Weap("W", {0x01002000}))}));
        Bytes cut(good.begin(), good.end() - 7);
        WriteBytes(data / L"Trunc.esp", cut);
        Value p = plan("p_trunc");
        CHECK(rc == 2 && !p.Find("eligible")->AsBool());
        std::string codes;
        for (const Value& s : p.Find("stop_reasons")->Items()) codes += StrAt(s, "code") + ":" + StrAt(s, "plugin") + ";";
        CHECK(codes.find("dependent_unreadable:Trunc.esp;") != std::string::npos && out.find("Trunc.esp") != std::string::npos && out.find("NOT ELIGIBLE") != std::string::npos);
        // A file that is no plugin at all stops the plan: it is not known whether it depends on the target.
        WriteBytes(data / L"Trunc.esp", Bytes{1, 2, 3});
        p = plan("p_junk");
        CHECK(rc == 2 && StrAt(*p.Find("stop_reasons")->Items().data(), "code") == "dependent_unreadable");
        std::filesystem::remove(data / L"Trunc.esp");
    }
    // L1: a dependent with HEDR 1.70 reads IDs below 0x800 as Skyrim.esm's: its override of Skyrim.esm:000400 is not an
    // injection, and its real reference is updated.
    {
        Bytes recs = Join({EslifyWeapGroup({Rec("WEAP", 0, 0x02000800, Weap("W", {0x01002000, 0x01000400}))}),
                           Group(Label("KYWD"), 0, Rec("KYWD", 0, 0x01000400, Join({Sub("EDID", Str("SkyrimKw")), Sub("CNAM", Bytes{0, 0, 0, 0})})))});
        WriteBytes(data / L"Old.esp", EslifyDependent(1.70f, recs));
        Value p = plan("p_old");
        const Value* d = DependentOf(p, "Old.esp");
        CHECK(rc == 0 && d && StrAt(*d, "status") == "update" && IntAt(*d, "injected_count") == 0 && IntAt(*d, "missing_refs") == 0 && IntAt(*d, "expected_changes") == 1);
        std::filesystem::remove(data / L"Old.esp");
    }
    // L2: the plugin's name as Data spells it.
    {
        out = RunSkqeeditRc(L"eslify plan --data " + Q(data) + L" --plugin test.ESP --load-order " + Q(temp / L"lo.txt") + L" --out-plan " + Q(temp / L"p_case"), &rc);
        Value p = ReadJsonFile(temp / L"p_case" / L"plan.json");
        CHECK(rc == 0 && StrAt(p, "plugin") == "Test.esp" && StrAt(*p.Find("target"), "plugin") == "Test.esp");
        CHECK(std::filesystem::exists(temp / L"p_case" / L"Test.esp_FormIDMap.txt") && std::filesystem::exists(temp / L"p_case" / L"Test.esp.json"));
        EslMap m;
        std::string err;
        CHECK(ReadEslMap((temp / L"p_case" / L"Test.esp_FormIDMap.txt").wstring(), &m, &err) && m.Plugin() == "Test.esp");
    }
    // L3: --out-plan through a junction into a game Data folder (a folder with SkyrimSE.exe beside it) is refused, also on
    // the path that stops.
    {
        auto game = temp / L"fakegame";
        std::filesystem::create_directories(game / L"Data");
        WriteText(game / L"SkyrimSE.exe", "x");
        MakeDirLink(temp / L"jx", game / L"Data");
        if (std::filesystem::exists(temp / L"jx")) {
            out = RunSkqeeditRc(L"eslify plan --data " + Q(data) + L" --plugin Nope.esp --out-plan " + Q(temp / L"jx"), &rc);
            CHECK(rc == 2 && !std::filesystem::exists(game / L"Data" / L"plan.json"));
            out = RunSkqeeditRc(L"eslify plan --data " + Q(data) + L" --plugin Test.esp --out-plan " + Q(temp / L"jx"), &rc);
            CHECK(rc == 2 && FilesIn(game / L"Data") == 0);
        } else {
            printf("  (no junction could be made: L3 not run)\n");
        }
    }
    // The catalog: read only. Its map is compared with the numbering; a patch whose missing references are all new IDs
    // of the catalog map says so.
    {
        std::filesystem::create_directories(data / L"ESLification");
        WriteText(data / L"ESLification" / L"Test.esp_FormIDMap.txt",
                  "\xEF\xBB\xBF# ESLification FormID Map v1\r\n!PLUGIN=Test.esp\r\n!MASTERBYTE=01\r\n!STAGING=Test.esp|D:\\Mods\\Test\\\r\n"
                  "01002000|01000800\r\n01002001|01000801\r\n01002002|01000802\r\n01002003|01000803\r\n01002004|01000804\r\n");
        WriteBytes(data / L"Made.esp", EslifyDependent(1.71f, EslifyWeapGroup({Rec("WEAP", 0, 0x02000800, Weap("W", {0x01000800, 0x01000801}))})));
        Bytes before = ReadBytes(data / L"ESLification" / L"Test.esp_FormIDMap.txt");
        Value p = plan("p_cat");
        const Value* cm = p.Find("catalog_map");
        CHECK(cm && StrAt(*cm, "file") == "Test.esp_FormIDMap.txt" && cm->Find("identical")->AsBool() && IntAt(*cm, "rows") == 5);
        const Value* d = DependentOf(p, "Made.esp");
        CHECK(d && IntAt(*d, "missing_refs") == 2 && IntAt(*d, "missing_refs_catalog_new") == 2 &&
              StrAt(*d, "cause") == "made for the compacted Test.esp, but Data holds the original: deploy the compacted copy, or reinstall a patch built for the original");
        CHECK(out.find("made for the compacted Test.esp, but Data holds the original") != std::string::npos && out.find("identical to the numbering") != std::string::npos);
        CHECK(ReadBytes(data / L"ESLification" / L"Test.esp_FormIDMap.txt") == before);
        // A catalog map that differs says so.
        WriteText(data / L"ESLification" / L"Test.esp_FormIDMap.txt", "!PLUGIN=Test.esp\n01002000|01000900\n");
        p = plan("p_cat2");
        CHECK(p.Find("catalog_map") && !p.Find("catalog_map")->Find("identical")->AsBool() && out.find("DIFFERS from") != std::string::npos);
        // Without a catalog map the plain wording stays (a reference to a new ID is just missing).
        std::filesystem::remove_all(data / L"ESLification", ec);
        p = plan("p_cat3");
        d = DependentOf(p, "Made.esp");
        CHECK(d && IntAt(*d, "missing_refs") == 2 && !d->Find("cause") && !p.Find("catalog_map"));
    }
    std::filesystem::remove_all(temp, ec);
}

void TestEslifyMapRows() {
    auto temp = TestTemp() / L"skqeedit_eslify3_maps";
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
    std::filesystem::create_directories(temp);
    auto data = temp / L"Data";
    std::filesystem::create_directories(data);
    WriteBytes(data / L"Test.esp", EslifyPlugin(1.71f, true, {0x2000, 0x2001}));
    const char* head = "!PLUGIN=Test.esp\r\n";
    struct Case {
        const char* name;
        const char* rows;
        const char* line;
    };
    // A malformed row is an error naming its line, never skipped.
    for (const Case& c : {Case{"bad_hex", "01002000|0100080G\r\n", ":3:"}, Case{"bad_sep", "01002000;01000800\r\n", ":3:"}, Case{"bad_0x", "0x01002000|0x01000800\r\n", ":3:"},
                          Case{"one_field", "01002000\r\n", ":3:"}, Case{"six_fields", "01002000|01000800|R|KYWD|E|x\r\n", ":3:"},
                          Case{"too_long", "001002000|01000800\r\n", ":3:"}}) {
        std::string text = std::string(head) + "01002001|01000801\r\n" + c.rows;
        std::filesystem::path f = temp / (std::wstring(c.name, c.name + strlen(c.name)) + L".txt");
        WriteText(f, text);
        EslMap m;
        std::string err;
        CHECK(!ReadEslMap(f.wstring(), &m, &err) && err.find(c.line) != std::string::npos && err.find("not a map row") != std::string::npos);
        Value v = RunJson(L"apply-map " + Q(data / L"Test.esp") + L" --map " + Q(f) + L" --dry-run");
        CHECK(!OkOf(v));
        if (OkOf(v)) printf("  %s: apply-map accepted it\n", c.name);
    }
    // A header-looking line without '=' is an error too; a comment and a blank line are not.
    WriteText(temp / L"h.txt", "# a comment\r\n\r\n!PLUGIN=Test.esp\r\n!NOEQUALS\r\n01002000|01000800\r\n");
    EslMap m;
    std::string err;
    CHECK(!ReadEslMap((temp / L"h.txt").wstring(), &m, &err) && err.find(":4:") != std::string::npos);
    WriteText(temp / L"ok.txt", "# a comment\r\n\r\n!PLUGIN=Test.esp\r\n01002000|01000800|R|KYWD|Name\r\n  01002001 | 01000801 \r\n");
    CHECK(ReadEslMap((temp / L"ok.txt").wstring(), &m, &err) && m.rows.size() == 2);
    // L4: repeated header lines are kept, in order; a version map is refused for its own reason.
    WriteText(temp / L"s.txt", "!PLUGIN=Test.esp\r\n!STAGING=A|D:\\a\\\r\n!STAGING=B|D:\\b\\\r\n!CELLMASTER=\r\n01002000|01000800\r\n");
    CHECK(ReadEslMap((temp / L"s.txt").wstring(), &m, &err) && m.repeated.size() == 2 && m.repeated[0].first == "STAGING" && m.repeated[1].second == "B|D:\\b\\" &&
          m.lines.size() == 4 && m.lines[1].second == "A|D:\\a\\");
    MapDocument w;
    w.plugin = "Test.esp";
    w.rows.push_back({0x2000, 0x800, true, "KYWD", "A", "x"});
    std::vector<std::pair<std::string, std::string>> extra = {{"STAGING", "A|D:\\a\\"}, {"STAGING", "B|D:\\b\\"}};
    std::string text = EslMapText(w, 1, &extra);
    CHECK(text.find("!CELLMASTER=\r\n!STAGING=A|D:\\a\\\r\n!STAGING=B|D:\\b\\\r\n01002000|01000800\r\n") != std::string::npos);
    WriteText(temp / L"v.txt", "!KIND=VERSION\r\n!PLUGIN=Test.esp\r\n01002000|01000800\r\n");
    MapDocument d;
    CHECK(!ReadMapDocument((temp / L"v.txt").wstring(), &d, &err) && err.find("version map") != std::string::npos && err.find("changes plugins' masters") == std::string::npos);
    WriteText(temp / L"mg.txt", "!KIND=MERGE\r\n!PLUGIN=Test.esp\r\n01002000|01000800\r\n");
    CHECK(!ReadMapDocument((temp / L"mg.txt").wstring(), &d, &err) && err.find("changes plugins' masters") != std::string::npos);
    std::filesystem::remove_all(temp, ec);
}
