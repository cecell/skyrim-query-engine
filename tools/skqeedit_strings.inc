// skqeedit strings ...: localized string tables to an editable JSON file and back (included by skqeedit.cpp).
// The work is in src/edit/strings_json.h.

// skqeedit strings decompile <input> --out <file.json> [--language english] [--overwrite]
int CmdStringsDecompile(const std::vector<std::wstring>& args) {
    std::wstring input, out;
    std::string language;
    bool overwrite = false;
    for (size_t i = 0; i < args.size(); ++i) {
        if (args[i] == L"--out" && i + 1 < args.size()) out = args[++i];
        else if (args[i] == L"--language" && i + 1 < args.size()) language = Narrow(args[++i]);
        else if (args[i] == L"--overwrite") overwrite = true;
        else if (args[i].rfind(L"--", 0) == 0) {
            fprintf(stderr, "strings decompile: unknown option %ls\n", args[i].c_str());
            return 2;
        } else if (input.empty()) input = args[i];
        else {
            fprintf(stderr, "strings decompile takes one input\n");
            return 2;
        }
    }
    if (input.empty() || out.empty()) {
        fprintf(stderr, "usage: skqeedit strings decompile <plugin or .STRINGS/.DLSTRINGS/.ILSTRINGS file> --out <file.json> [--language english] [--overwrite]\n");
        return 2;
    }
    if (!GuardedOutput("strings decompile --out", out)) return 2;
    skqe::edit::StringsDecompiled d;
    std::string err;
    if (!skqe::edit::DecompileStrings(input, language, &d, &err)) {
        fprintf(stderr, "strings decompile %ls: %s\n", input.c_str(), err.c_str());
        return 1;
    }
    if (!skqe::edit::WriteWholeFile(out, d.json, overwrite, input, &err)) {
        fprintf(stderr, "strings decompile: %s\n", err.c_str());
        return 2;
    }
    printf("written to %ls\n", out.c_str());
    return 0;
}

// skqeedit strings compile <file.json> --out-dir <folder> [--name <base>] [--overwrite]
int CmdStringsCompile(const std::vector<std::wstring>& args) {
    std::wstring input, outDir;
    std::string name;
    bool overwrite = false;
    for (size_t i = 0; i < args.size(); ++i) {
        if (args[i] == L"--out-dir" && i + 1 < args.size()) outDir = args[++i];
        else if (args[i] == L"--name" && i + 1 < args.size()) name = Narrow(args[++i]);
        else if (args[i] == L"--overwrite") overwrite = true;
        else if (args[i].rfind(L"--", 0) == 0) {
            fprintf(stderr, "strings compile: unknown option %ls\n", args[i].c_str());
            return 2;
        } else if (input.empty()) input = args[i];
        else {
            fprintf(stderr, "strings compile takes one file\n");
            return 2;
        }
    }
    if (input.empty() || outDir.empty()) {
        fprintf(stderr, "usage: skqeedit strings compile <file.json> --out-dir <folder> [--name <base>] [--overwrite]\n");
        return 2;
    }
    std::string text;
    {
        std::ifstream f{skqe::edit::LongPathOf(fs::path(input)), std::ios::binary};
        if (!f) {
            fprintf(stderr, "strings compile: cannot read %ls\n", input.c_str());
            return 2;
        }
        text.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    }
    std::vector<std::pair<std::string, std::vector<uint8_t>>> files;
    std::string err;
    if (!skqe::edit::CompileStrings(text, name, &files, &err)) {
        fprintf(stderr, "strings compile %ls: %s\n", input.c_str(), err.c_str());
        return 2;
    }
    std::vector<std::wstring> written;
    if (!skqe::edit::WriteStringsFiles(outDir, files, overwrite, &written, &err)) {
        fprintf(stderr, "strings compile: %s\n", err.c_str());
        return 2;
    }
    for (const std::wstring& w : written) printf("written %ls\n", w.c_str());
    return 0;
}

int CmdStrings(const std::vector<std::wstring>& args) {
    if (!args.empty() && args[0] == L"decompile") return CmdStringsDecompile(std::vector<std::wstring>(args.begin() + 1, args.end()));
    if (!args.empty() && args[0] == L"compile") return CmdStringsCompile(std::vector<std::wstring>(args.begin() + 1, args.end()));
    fprintf(stderr, "usage: skqeedit strings decompile <input> --out <file.json> [--language english] [--overwrite]\n"
                    "       skqeedit strings compile <file.json> --out-dir <folder> [--name <base>] [--overwrite]\n");
    return 2;
}
