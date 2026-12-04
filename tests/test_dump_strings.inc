// skqe dump-strings (src/dump_strings.h): a localized plugin with its string tables and a plugin with the text written
// in, dumped together; numbering from 1, both outputs, similar texts on known pairs and against a brute force,
// every combination of the suppression flags. Included by tests/test_skqe.cpp after the Bytes builders.
#include "dump_strings.h"

namespace dumpstringstest {

namespace fs = std::filesystem;

inline Bytes LocHeader() {  // a localized plugin: TES4 flag 0x80
    Bytes hedr;
    hedr.f32(1.71f).u32(1).u32(0x801);
    return Rec("TES4", 0, Sub("HEDR", hedr), 0x80);
}

inline void Put(const fs::path& p, const std::vector<uint8_t>& b) {
    tfs::create_directories(p.parent_path());
    std::ofstream f(p, std::ios::binary);
    f.write(reinterpret_cast<const char*>(b.data()), static_cast<std::streamsize>(b.size()));
}

inline std::string Slurp(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    std::stringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

inline Value Parse(const fs::path& p) {
    Value v;
    std::string err;
    CHECK(ParseJson(Slurp(p), &v, &err));
    return v;
}

inline std::string Str(const Value* v) { return v && v->IsString() ? v->AsString() : std::string("<none>"); }

inline void Run(const std::wstring& patterns) {
    std::ifstream pf(skqe::platform::ResolveCase(patterns), std::ios::binary);
    std::stringstream ss;
    ss << pf.rdbuf();
    PatternCatalog cat;
    std::string err;
    CHECK(cat.Load(ss.str(), &err));

    // The list of fields: the catalog's, the same as data/localized_fields.csv.
    {
        const auto fields = LocalizedFields(cat);
        std::set<std::string> have;
        for (const auto& f : fields) have.insert(f.first);
        CHECK(have.count("WEAP.FULL") && have.count("INFO.NAM1") && have.count("PERK.EPFD") && have.count("GMST.DATA"));
        CHECK(cat.LstringClass("INFO", "NAM1") == "ilstrings" && cat.LstringClass("WEAP", "DESC") == "dlstrings");
        std::ifstream csv(fs::path(patterns).parent_path() / "localized_fields.csv");
        CHECK(static_cast<bool>(csv));
        std::set<std::string> listed;
        std::string line;
        std::getline(csv, line);
        while (std::getline(csv, line)) {
            const size_t c1 = line.find(','), c2 = line.find(',', c1 + 1);
            const std::string path = line.substr(0, c1), table = line.substr(c1 + 1, c2 - c1 - 1);
            listed.insert(path);
            CHECK(have.count(path) == 1);
            const size_t dot = path.find('.');
            CHECK(cat.LstringClass(path.substr(0, dot), path.substr(dot + 1)) == table);
        }
        CHECK(listed == have);
    }

    const fs::path dir = tfs::temp_directory_path() / ("skqe_tests_dumpstrings_" + std::to_string(skqe::platform::ProcessId()));
    std::error_code ec;
    tfs::remove_all(dir, ec);
    // Loc.esm: localized. Its tables: STRINGS 1, 5 / DLSTRINGS 2 / ILSTRINGS 3, 4.
    {
        Bytes weap = Rec("WEAP", 0x800, Sub("EDID", Zstring("LocSword")).add(Sub("FULL", Bytes().u32(1))).add(Sub("DESC", Bytes().u32(2))));
        Bytes weap2 = Rec("WEAP", 0x802, Sub("EDID", Zstring("LocSword2")).add(Sub("FULL", Bytes().u32(1))));  // same text
        Bytes weap3 = Rec("WEAP", 0x803, Sub("EDID", Zstring("NoText")).add(Sub("FULL", Bytes().u32(0))));    // ID 0: no string
        Bytes weap4 = Rec("WEAP", 0x804, Sub("EDID", Zstring("Lost")).add(Sub("FULL", Bytes().u32(99))));     // no table holds 99
        Bytes info = Rec("INFO", 0x801,
                         Sub("NAM1", Bytes().u32(3)).add(Sub("NAM1", Bytes().u32(4))).add(Sub("RNAM", Bytes().u32(0))));
        Bytes all = LocHeader();
        all.add(Group("WEAP", 0, weap.add(weap2).add(weap3).add(weap4))).add(Group("INFO", 0, info));
        Put(dir / "Loc.esm", all.b);
        Put(dir / "Strings" / "Loc_english.STRINGS", WriteStringFile(0, {{1, "Iron Sword"}, {5, "Unused text"}}));
        Put(dir / "Strings" / "Loc_english.DLSTRINGS", WriteStringFile(1, {{2, "A sword."}}));
        Put(dir / "Strings" / "Loc_english.ILSTRINGS", WriteStringFile(2, {{3, "Hello there, friend"}, {4, "Hello there, friends"}}));
    }
    // Inline.esp: not localized, the text is in the records.
    {
        Bytes w1 = Rec("WEAP", 0x800, Sub("EDID", Zstring("InSword")).add(Sub("FULL", Zstring("Iron Sword"))));
        Bytes w2 = Rec("WEAP", 0x801, Sub("EDID", Zstring("InSteel")).add(Sub("FULL", Zstring("Steel Sword"))));
        // A perk entry whose EPF2 is a script string (EPFT 6) is not text; one whose EPFT is 4 is.
        Bytes perk = Rec("PERK", 0x802,
                         Sub("EDID", Zstring("InPerk")).add(Sub("FULL", Zstring("My Perk")))
                             .add(Sub("EPFT", Bytes().u8(6))).add(Sub("EPF2", Zstring("scriptparam")))
                             .add(Sub("EPFT", Bytes().u8(4))).add(Sub("EPF2", Zstring("Button"))));
        Bytes all = Header({});
        all.add(Group("WEAP", 0, w1.add(w2))).add(Group("PERK", 0, perk));
        Put(dir / "Inline.esp", all.b);
    }
    const std::wstring loc = (dir / "Loc.esm").wstring(), inl = (dir / "Inline.esp").wstring();

    // Both plugins, everything on.
    {
        DumpStringsOptions o;
        o.plugins = {loc, inl};
        o.outDir = (dir / "out").wstring();
        o.name = "both";
        DumpStringsResult r = DumpStrings(o, cat);
        CHECK(r.error.empty());
        CHECK(r.written.size() == 2);
        CHECK(r.unresolved == 1);
        CHECK(r.distinct == 7);
        Value s = Parse(dir / "out" / "both.strings.json");
        // First seen: Loc's WEAP 800 FULL, DESC, then 802 (same text), then INFO's NAM1s; then Inline's.
        std::vector<std::string> want = {"Iron Sword", "A sword.", "Hello there, friend", "Hello there, friends", "Steel Sword", "My Perk", "Button"};
        CHECK(s.Members().size() == want.size());
        CHECK(s.Find("0") == nullptr);
        for (size_t i = 0; i < want.size(); ++i) {
            const Value* e = s.Find(std::to_string(i + 1));
            CHECK(e != nullptr);
            CHECK(e && Str(e->Find("text")) == want[i]);
        }
        const Value* e1 = s.Find("1");
        CHECK(e1 && e1->Find("forms") && e1->Find("forms")->Items().size() == 3);  // Loc 800, Loc 802, Inline 800
        if (e1 && e1->Find("forms") && e1->Find("forms")->Items().size() == 3) {
            const auto& f = e1->Find("forms")->Items();
            CHECK(Str(f[0].Find("form")) == "Loc.esm:000800" && Str(f[0].Find("field")) == "WEAP.FULL" && Str(f[0].Find("plugin")) == "Loc.esm");
            CHECK(Str(f[1].Find("form")) == "Loc.esm:000802");
            CHECK(Str(f[2].Find("form")) == "Inline.esp:000800" && Str(f[2].Find("plugin")) == "Inline.esp");
        }
        // 19 and 20 characters, one edit: 0.95 exactly, so similar.
        const Value* e3 = s.Find("3");
        CHECK(e3 && e3->Find("similar") && e3->Find("similar")->Items().size() == 1 && e3->Find("similar")->Items()[0].AsInt() == 4);
        const Value* e4 = s.Find("4");
        CHECK(e4 && e4->Find("similar") && e4->Find("similar")->Items().size() == 1 && e4->Find("similar")->Items()[0].AsInt() == 3);
        CHECK(s.Find("1")->Find("similar")->Items().empty());
        // The INFO's repeated NAM1 are numbered from 0.
        const Value* e3f = e3 ? e3->Find("forms") : nullptr;
        CHECK(e3f && e3f->Items().size() == 1 && Str(e3f->Items()[0].Find("field")) == "INFO.NAM1[0]");
        const Value* e4f = e4 ? e4->Find("forms") : nullptr;
        CHECK(e4f && e4f->Items().size() == 1 && Str(e4f->Items()[0].Find("field")) == "INFO.NAM1[1]");
        const Value* e7 = s.Find("7");  // the EPF2 that is text: the second one
        CHECK(e7 && e7->Find("forms") && Str(e7->Find("forms")->Items()[0].Find("field")) == "PERK.EPF2[1]");

        Value f = Parse(dir / "out" / "both.strings_by_form.json");
        const Value* w = f.Find("Loc.esm:000800");
        CHECK(w && Str(w->Find("type")) == "WEAP" && Str(w->Find("edid")) == "LocSword");
        CHECK(w && w->Find("fields") && Str(w->Find("fields")->Find("WEAP.FULL")) == "Iron Sword" &&
              Str(w->Find("fields")->Find("WEAP.DESC")) == "A sword.");
        const Value* info = f.Find("Loc.esm:000801");
        CHECK(info && Str(info->Find("type")) == "INFO" && info->Find("fields") && info->Find("fields")->Members().size() == 2);  // RNAM 0 left out
        CHECK(info && Str(info->Find("fields")->Find("INFO.NAM1[1]")) == "Hello there, friends");
        CHECK(f.Find("Loc.esm:000803") == nullptr);  // ID 0
        CHECK(f.Find("Loc.esm:000804") == nullptr);  // the table lacks 99
        const Value* perk = f.Find("Inline.esp:000802");
        CHECK(perk && perk->Find("fields") && perk->Find("fields")->Members().size() == 2 &&
              Str(perk->Find("fields")->Find("PERK.EPF2[1]")) == "Button" && perk->Find("fields")->Find("PERK.EPF2[0]") == nullptr);
        CHECK(f.Find("Inline.esp:000801") != nullptr);
    }
    // A stricter threshold takes the pair apart; a looser one keeps it; the default name is the first plugin's.
    {
        DumpStringsOptions o;
        o.plugins = {loc};
        o.outDir = (dir / "out2").wstring();
        o.similarity = 0.96;
        CHECK(DumpStrings(o, cat).error.empty());
        Value s = Parse(dir / "out2" / "Loc.strings.json");
        CHECK(s.Find("3") && s.Find("3")->Find("similar") && s.Find("3")->Find("similar")->Items().empty());
        CHECK(tfs::exists(dir / "out2" / "Loc.strings_by_form.json"));
        o.similarity = 0.9;
        CHECK(DumpStrings(o, cat).error.empty());
        Value s2 = Parse(dir / "out2" / "Loc.strings.json");
        CHECK(s2.Find("3")->Find("similar")->Items().size() == 1);
    }
    // Default folder: next to the first plugin.
    {
        DumpStringsOptions o;
        o.plugins = {inl};
        CHECK(DumpStrings(o, cat).error.empty());
        CHECK(tfs::exists(dir / "Inline.strings.json") && tfs::exists(dir / "Inline.strings_by_form.json"));
    }
    // Every combination of the four flags.
    for (int mask = 0; mask < 16; ++mask) {
        DumpStringsOptions o;
        o.plugins = {loc};
        o.byForm = !(mask & 1);
        o.byString = !(mask & 2);
        o.forms = !(mask & 4);
        o.similar = !(mask & 8);
        const fs::path out = dir / ("combo" + std::to_string(mask));
        o.outDir = out.wstring();
        std::string flags;
        if (mask & 1) flags += "--no-by-form ";
        if (mask & 2) flags += "--no-by-string ";
        if (mask & 4) flags += "--no-forms ";
        if (mask & 8) flags += "--no-similar ";
        std::string refusal, note;
        const bool ok = CheckDumpStringsFlags(o, flags, &refusal, &note);
        const bool nothing = (mask & 1) && (mask & 2);
        CHECK(ok == !nothing);
        if (nothing) {
            CHECK(refusal.find("--no-by-form") != std::string::npos && refusal.find("--no-by-string") != std::string::npos);
            CHECK(refusal.find("nothing to write") != std::string::npos);
            CHECK(!tfs::exists(out));  // nothing was asked of DumpStrings, nothing written
            continue;
        }
        CHECK(note.empty() == !(o.byString && !o.forms && !o.similar));
        if (!note.empty()) CHECK(note.find("only the numbered texts") != std::string::npos && note.find("--no-by-string") != std::string::npos);
        CHECK(DumpStrings(o, cat).error.empty());
        CHECK(tfs::exists(out / "Loc.strings_by_form.json") == o.byForm);
        CHECK(tfs::exists(out / "Loc.strings.json") == o.byString);
        if (o.byString) {
            Value s = Parse(out / "Loc.strings.json");
            CHECK(s.Members().size() == 4);
            for (const auto& m : s.Members()) {
                CHECK(m.second.Find("text") != nullptr);
                CHECK((m.second.Find("forms") != nullptr) == o.forms);
                CHECK((m.second.Find("similar") != nullptr) == o.similar);
            }
        }
    }
    // Bad threshold, no plugin, missing plugin.
    {
        DumpStringsOptions o;
        o.plugins = {loc};
        o.similarity = 1.5;
        CHECK(!DumpStrings(o, cat).error.empty());
        o.similarity = 0;
        CHECK(!DumpStrings(o, cat).error.empty());
        DumpStringsOptions none;
        CHECK(!DumpStrings(none, cat).error.empty());
        DumpStringsOptions miss;
        miss.plugins = {(dir / "Nope.esp").wstring()};
        CHECK(!DumpStrings(miss, cat).error.empty());
    }
    tfs::remove_all(dir, ec);

    // The ratio and the search.
    CHECK(TextSimilarity("abc", "abc") == 1.0);
    CHECK(TextSimilarity("", "") == 1.0);
    CHECK(std::abs(TextSimilarity("Hello there, friend", "Hello there, friends") - 0.95) < 1e-12);
    CHECK(TextSimilarity("kitten", "sitting") < 0.6);
    CHECK(TextSimilarity("Abc", "abc") < 1.0);  // capitals count
    CHECK(std::abs(TextSimilarity(u8"café", "cafe") - 0.75) < 1e-12);  // one character, not two bytes
    {
        std::vector<std::string> t = {"The quick brown fox jumps over the lazy dog.", "The quick brown fox jumps over the lazy dog!",
                                      "The quick brown fox jumps over the lazy cat!!", "Completely unrelated sentence of similar size.", "short"};
        auto s = SimilarTexts(t, 0.95, 4);
        CHECK(s.size() == 5);
        CHECK(s[0] == std::vector<uint32_t>({1}) && s[1] == std::vector<uint32_t>({0}));  // 1 of 44 apart
        CHECK(s[2].empty() && s[3].empty() && s[4].empty());  // the cat text is 4 edits of 45 from the dog! one: 0.911
        int64_t pairs = 0;
        auto s2 = SimilarTexts(t, 0.9, 1, &pairs);
        CHECK(pairs == 2 && s2[2] == std::vector<uint32_t>({1}) && s2[1] == std::vector<uint32_t>({0, 2}));
        CHECK(SimilarTexts(t, 1.0, 2)[0].empty());  // distinct texts are never a ratio of 1
    }
    // The blocked, filtered search against the plain ratio on made-up texts (many near-duplicates).
    {
        std::mt19937 rng(7);
        std::vector<std::string> base;
        auto word = [&](int n) {
            std::string w;
            for (int i = 0; i < n; ++i) w += static_cast<char>('a' + rng() % 6);
            return w;
        };
        for (int i = 0; i < 40; ++i) base.push_back(word(20 + static_cast<int>(rng() % 60)));
        std::set<std::string> uniq;
        std::vector<std::string> t;
        for (const auto& b : base) {
            for (int k = 0; k < 8; ++k) {
                std::string m = b;
                const int edits = static_cast<int>(rng() % 5);
                for (int e = 0; e < edits; ++e) {
                    const size_t pos = rng() % (m.size() + 1);
                    switch (rng() % 3) {
                        case 0: m.insert(pos, 1, static_cast<char>('a' + rng() % 6)); break;
                        case 1: if (pos < m.size()) m.erase(pos, 1); break;
                        default: if (pos < m.size()) m[pos] = static_cast<char>('a' + rng() % 6); break;
                    }
                }
                if (uniq.insert(m).second) t.push_back(m);
            }
        }
        for (double th : {0.95, 0.9, 0.8}) {
            auto got = SimilarTexts(t, th, 8);
            bool same = true;
            size_t pairs = 0;
            for (size_t i = 0; i < t.size(); ++i) {
                std::vector<uint32_t> want;
                for (size_t j = 0; j < t.size(); ++j)
                    if (i != j && TextSimilarity(t[i], t[j]) >= th - 1e-12) want.push_back(static_cast<uint32_t>(j));
                if (want != got[i]) same = false;
                pairs += want.size();
            }
            CHECK(same);
            CHECK(pairs > 0);
        }
    }
}

}  // namespace dumpstringstest
