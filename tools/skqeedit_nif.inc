// skqeedit nif ...: the NIF library's facts about a mesh (included by skqeedit.cpp).

// skqeedit nif inspect <mesh> [--what header,bounds,...] [--data <folder>] [--load-order <plugins.txt>] [--game-winner]
// The library's JSON for the sections asked, on stdout; the file it was read from ("source: ...") on stderr. Exit 0
// ok, 1 the mesh was refused (not found, ambiguous, unreadable, damaged, unsupported version) or NIF support is not
// built, 2 usage.
int CmdNifInspect(const std::vector<std::wstring>& args) {
    std::wstring mesh;
    skqe::nif::ReadOptions ro;
    std::string what = "header,bounds,textures";
    for (size_t i = 0; i < args.size(); ++i) {
        const bool more = i + 1 < args.size();
        if (args[i] == L"--what" || args[i] == L"--data" || args[i] == L"--load-order") {
            if (!more) {
                fprintf(stderr, "%ls needs a value\n", args[i].c_str());
                return 2;
            }
            if (args[i] == L"--what") what = Narrow(args[++i]);
            else if (args[i] == L"--data") ro.dataDir = args[++i];
            else ro.loadOrder = args[++i];
        } else if (args[i] == L"--game-winner") {
            ro.gameWinner = true;
        } else if (args[i].rfind(L"--", 0) == 0) {
            fprintf(stderr, "unknown option %ls\n", args[i].c_str());
            return 2;
        } else if (mesh.empty()) {
            mesh = args[i];
        } else {
            fprintf(stderr, "nif inspect takes one mesh (got %ls and %ls)\n", mesh.c_str(), args[i].c_str());
            return 2;
        }
    }
    uint32_t flags = 0;
    std::string err;
    if (mesh.empty() || !skqe::nif::ParseWhat(what, &flags, &err)) {
        if (!err.empty()) fprintf(stderr, "--what: %s\n", err.c_str());
        fprintf(stderr, "usage: skqeedit nif inspect <mesh path or archive.bsa:path> [--what header,bounds,textures,strings,skin,extra,collision|all] "
                        "[--data <Data folder>] [--load-order <plugins.txt>] [--game-winner]\n");
        return 2;
    }
    if (!skqe::nif::Built()) {
        fprintf(stderr, "NIF support not built\n");
        return 1;
    }
    std::vector<uint8_t> bytes;
    std::string where;
    std::vector<std::string> candidates;
    skqe::nif::ReadStatus rs = skqe::nif::ReadMesh(ro, mesh, &bytes, &where, &err, &candidates);
    if (rs != skqe::nif::ReadStatus::Ok) {
        fprintf(stderr, "%s\n", err.c_str());
        for (const auto& c : candidates) fprintf(stderr, "  %s\n", c.c_str());
        return 1;
    }
    std::string json;
    skqe::nif::Error e = skqe::nif::Inspect(bytes, flags, &json);
    if (!e.ok()) {
        fprintf(stderr, "%s: %s\n", where.c_str(), e.Describe().c_str());
        return 1;
    }
    fprintf(stderr, "source: %s\n", where.c_str());
    fwrite(json.data(), 1, json.size(), stdout);
    fputc('\n', stdout);
    return 0;
}

int CmdNif(const std::vector<std::wstring>& args) {
    if (!args.empty() && args[0] == L"inspect") return CmdNifInspect(std::vector<std::wstring>(args.begin() + 1, args.end()));
    if (!args.empty() && args[0] == L"version") {
        puts(skqe::nif::VersionLine().c_str());
        return skqe::nif::Built() ? 0 : 1;
    }
    fprintf(stderr, "usage: skqeedit nif inspect <mesh> [--what ...] [--data <Data folder>] [--load-order <plugins.txt>] [--game-winner] | skqeedit nif version\n");
    return 2;
}
