// skqeedit strings decompile / compile (src/edit/strings_json.h), included from test_edit.cpp.

std::string StringsReadText(const std::filesystem::path& p) {
    std::ifstream f(p, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
}

Bytes StringsReadBytes(const std::filesystem::path& p) {
    std::string s = StringsReadText(p);
    return Bytes(s.begin(), s.end());
}

// The files of compiling `json` (name -> bytes), or the error.
bool StringsCompileTo(const std::string& json, const std::string& name, std::map<std::string, Bytes>* out, std::string* err) {
    std::vector<std::pair<std::string, std::vector<uint8_t>>> files;
    if (!CompileStrings(json, name, &files, err)) return false;
    out->clear();
    for (auto& f : files) (*out)[f.first] = f.second;
    return true;
}

void TestStringsCli() {
    namespace fs = std::filesystem;
    const fs::path root = TestTemp() / L"strings_cli";
    const fs::path mod = root / L"mod";
    fs::create_directories(mod / L"Strings");
    WriteFileBytes(mod / L"Test.esp", Bytes{});

    // Tables written by WriteStringFile: UTF-8, escapes, and bytes that are not UTF-8 (cp1252 E9, a lone 0xFF).
    const std::map<uint32_t, std::string> s0{{5, "Alpha"}, {2, "caf\xC3\xA9 \"q\" \\ tab\t"}, {70000, "caf\xE9"}, {9, ""}, {4000000000u, "line\r\nbreak"}};
    const std::map<uint32_t, std::string> s1{{1, "Long\ntext"}, {3, "\xFF\xFE"}};
    const std::map<uint32_t, std::string> s2{{8, "Quest"}};
    const Bytes b0 = WriteStringFile(0, s0), b1 = WriteStringFile(1, s1), b2 = WriteStringFile(2, s2);
    WriteFileBytes(mod / L"Strings" / L"Test_english.STRINGS", b0);
    WriteFileBytes(mod / L"Strings" / L"Test_english.DLSTRINGS", b1);
    WriteFileBytes(mod / L"Strings" / L"Test_english.ILSTRINGS", b2);

    // Plugin -> JSON.
    StringsDecompiled d;
    std::string err;
    CHECK(DecompileStrings((mod / L"Test.esp").wstring(), "", &d, &err));
    Value doc;
    CHECK(ParseJson(d.json, &doc, &err));
    CHECK(doc.Find("plugin") && doc.Find("plugin")->AsString() == "Test.esp");
    CHECK(doc.Find("language") && doc.Find("language")->AsString() == "english");
    const Value* tables = doc.Find("tables");
    CHECK(tables && tables->Members().size() == 3);
    const Value* t0 = tables ? tables->Find("strings") : nullptr;
    CHECK(t0 && t0->Members().size() == 5);
    // Numeric order of the keys, and the text forms.
    if (t0 && t0->Members().size() == 5) {
        CHECK(t0->Members()[0].first == "2" && t0->Members()[1].first == "5" && t0->Members()[2].first == "9" &&
              t0->Members()[3].first == "70000" && t0->Members()[4].first == "4000000000");
        CHECK(t0->Find("2")->IsString() && t0->Find("2")->AsString() == s0.at(2));
        CHECK(!t0->Find("70000")->IsString() && t0->Find("70000")->Find("hex") && t0->Find("70000")->Find("hex")->AsString() == "636166e9");
        CHECK(t0->Find("9")->IsString() && t0->Find("9")->AsString().empty());
    }
    const Value* t1 = tables ? tables->Find("dlstrings") : nullptr;
    CHECK(t1 && t1->Find("3") && t1->Find("3")->Find("hex") && t1->Find("3")->Find("hex")->AsString() == "fffe");
    CHECK(doc.Find("sources") && doc.Find("sources")->Find("ilstrings") &&
          doc.Find("sources")->Find("ilstrings")->AsString().find("Test_english.ILSTRINGS") != std::string::npos);
    CHECK(doc.Find("notes") && doc.Find("notes")->Members().empty());

    // JSON -> files: byte-identical to the originals.
    std::map<std::string, Bytes> out;
    CHECK(StringsCompileTo(d.json, "", &out, &err));
    CHECK(out.size() == 3);
    CHECK(out["Test_english.STRINGS"] == b0 && out["Test_english.DLSTRINGS"] == b1 && out["Test_english.ILSTRINGS"] == b2);

    // Through the file writer, into a folder; existing files kept unless --overwrite.
    const fs::path jsonPath = root / L"t.json";
    {
        std::vector<std::pair<std::string, std::vector<uint8_t>>> files;
        CHECK(CompileStrings(d.json, "", &files, &err));
        const fs::path outDir = root / L"out";
        std::vector<std::wstring> written;
        CHECK(WriteStringsFiles(outDir.wstring(), files, false, &written, &err));
        CHECK(written.size() == 3);
        CHECK(StringsReadBytes(outDir / L"Strings" / L"Test_english.STRINGS") == b0);
        CHECK(StringsReadBytes(outDir / L"Strings" / L"Test_english.DLSTRINGS") == b1);
        CHECK(!WriteStringsFiles(outDir.wstring(), files, false, nullptr, &err) && err.find("exist") != std::string::npos);
        CHECK(WriteStringsFiles(outDir.wstring(), files, true, nullptr, &err));
        // A table file, one table: the language comes from its name.
        StringsDecompiled one;
        CHECK(DecompileStrings((outDir / L"Strings" / L"Test_english.DLSTRINGS").wstring(), "", &one, &err));
        Value od;
        CHECK(ParseJson(one.json, &od, &err));
        CHECK(od.Find("plugin") && od.Find("plugin")->IsNull() && od.Find("language")->AsString() == "english");
        CHECK(od.Find("tables")->Members().size() == 1 && od.Find("tables")->Find("dlstrings"));
        // No plugin in the document: --name names the files.
        std::string e2;
        CHECK(!StringsCompileTo(one.json, "", &out, &e2) && e2.find("--name") != std::string::npos);
        CHECK(StringsCompileTo(one.json, "Other", &out, &e2) && out.size() == 1 && out["Other_english.DLSTRINGS"] == b1);
    }
    // The file writer refuses a game Data folder, and the decompile's file never lands over its input.
    {
        std::vector<std::pair<std::string, std::vector<uint8_t>>> files;
        CHECK(CompileStrings(d.json, "", &files, &err));
        const fs::path game = root / L"Skyrim Special Edition" / L"Data";
        CHECK(!WriteStringsFiles(game.wstring(), files, true, nullptr, &err) && err.find("refused") != std::string::npos);
        CHECK(!fs::exists(game / L"Strings" / L"Test_english.STRINGS"));
        CHECK(!WriteWholeFile((game / L"x.json").wstring(), d.json, true, L"", &err) && err.find("refused") != std::string::npos);
        CHECK(WriteWholeFile(jsonPath.wstring(), d.json, false, L"", &err));
        CHECK(!WriteWholeFile(jsonPath.wstring(), d.json, false, L"", &err));
        CHECK(WriteWholeFile(jsonPath.wstring(), d.json, true, L"", &err));
        CHECK(StringsReadText(jsonPath) == d.json);
    }

    // Bad shapes: each refused with its reason, nothing produced.
    auto refuse = [&](const std::string& json, const char* needle) {
        std::string e;
        std::map<std::string, Bytes> o;
        const bool ok = StringsCompileTo(json, "", &o, &e);
        if (ok || e.find(needle) == std::string::npos) printf("  refusal check: wanted \"%s\", got \"%s\"\n", needle, e.c_str());
        CHECK(!ok && e.find(needle) != std::string::npos);
    };
    refuse(R"({"plugin":"A.esp","tables":{"strings":{"abc":"x"}}})", "not a decimal number");
    refuse(R"({"plugin":"A.esp","tables":{"strings":{"-1":"x"}}})", "not a decimal number");
    refuse(R"({"plugin":"A.esp","tables":{"strings":{"1.5":"x"}}})", "not a decimal number");
    refuse(R"({"plugin":"A.esp","tables":{"strings":{"":"x"}}})", "not a decimal number");
    refuse(R"({"plugin":"A.esp","tables":{"dlstrings":{"0":"x"}}})", "ID 0");
    refuse(R"({"plugin":"A.esp","tables":{"strings":{"4294967296":"x"}}})", "32 bits");
    refuse(R"({"plugin":"A.esp","tables":{"strings":{"1":"a\u0000b"}}})", "NUL");
    refuse(R"({"plugin":"A.esp","tables":{"strings":{"1":{"hex":"6100"}}}})", "NUL");
    refuse(R"({"plugin":"A.esp","tables":{"strings":{"1":{"hex":"6"}}}})", "odd number");
    refuse(R"({"plugin":"A.esp","tables":{"strings":{"1":{"hex":"zz"}}}})", "hex digit");
    refuse(R"({"plugin":"A.esp","tables":{"strings":{"1":5}}})", "string or");
    refuse(R"({"plugin":"A.esp","tables":{"strings":{"1":"a","01":"b"}}})", "twice");
    refuse(R"({"plugin":"A.esp","tables":{"other":{}}})", "unknown table");
    refuse(R"({"plugin":"A.esp","tables":{"strings":[]}})", "must be an object");
    refuse(R"({"plugin":"A.esp","tables":{}})", "holds no table");
    refuse(R"({"plugin":"A.esp"})", "tables");
    refuse(R"({"tables":{"strings":{"1":"a"}}})", "--name");
    refuse(R"({"plugin":"A\\B.esp","tables":{"strings":{"1":"a"}}})", "file name");
    refuse(R"([1])", "JSON object");
    refuse(R"({"plugin":)", "not JSON");
    // The language is kept and a BOM is allowed; the plugin's extension is dropped.
    {
        std::string e;
        std::map<std::string, Bytes> o;
        CHECK(StringsCompileTo("\xEF\xBB\xBF{\"plugin\":\"Foo.esm\",\"language\":\"french\",\"tables\":{\"ilstrings\":{}}}", "", &o, &e));
        CHECK(o.size() == 1 && o["Foo_french.ILSTRINGS"] == (Bytes{0, 0, 0, 0, 0, 0, 0, 0}));
    }

    // Damage, repeated IDs and conflicts go to the notes; a table that can't be read is not a table.
    {
        const fs::path m2 = root / L"mod2";
        fs::create_directories(m2 / L"Strings");
        // Two entries of ID 1: same text (duplicate) and ID 2 twice with different text (conflict).
        Bytes dup = Table(0, {{1, "same"}, {1, "same"}, {2, "a"}, {2, "b"}});
        WriteFileBytes(m2 / L"Strings" / L"Dup_english.STRINGS", dup);
        WriteFileBytes(m2 / L"Strings" / L"Dup_english.DLSTRINGS", Bytes{1, 2, 3});
        WriteFileBytes(m2 / L"Dup.esp", Bytes{});
        StringsDecompiled dd;
        CHECK(DecompileStrings((m2 / L"Dup.esp").wstring(), "", &dd, &err));
        Value v;
        CHECK(ParseJson(dd.json, &v, &err));
        const Value* n = v.Find("notes");
        const Value* ns = n ? n->Find("strings") : nullptr;
        CHECK(ns && ns->Find("duplicates") && ns->Find("duplicates")->AsInt() == 2);
        CHECK(ns && ns->Find("conflicts") && ns->Find("conflicts")->Items().size() == 1 && ns->Find("conflicts")->Items()[0].AsInt() == 2);
        CHECK(n && n->Find("dlstrings") && n->Find("dlstrings")->Find("damage"));
        CHECK(v.Find("tables")->Find("strings") && !v.Find("tables")->Find("dlstrings"));
        CHECK(v.Find("tables")->Find("strings")->Find("2")->AsString() == "a");  // the first entry
    }

    // Other languages, missing tables, and inputs that are neither.
    {
        StringsDecompiled x;
        CHECK(!DecompileStrings((mod / L"Test.esp").wstring(), "german", &x, &err) && err.find("no string tables") != std::string::npos);
        WriteFileBytes(mod / L"Strings" / L"Test_german.STRINGS", Table(0, {{1, "Hallo"}}));
        CHECK(DecompileStrings((mod / L"Test.esp").wstring(), "German", &x, &err));
        Value v;
        CHECK(ParseJson(x.json, &v, &err));
        CHECK(v.Find("language")->AsString() == "german" && v.Find("tables")->Members().size() == 1);
        CHECK(!DecompileStrings((root / L"t.json").wstring(), "", &x, &err) && err.find("must be a plugin") != std::string::npos);
        CHECK(!DecompileStrings((mod / L"Strings" / L"Nope_english.STRINGS").wstring(), "", &x, &err));
    }
}
