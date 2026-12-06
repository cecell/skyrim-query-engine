// skqe-w profile: what a plugin does, from its records, and its bash tags (src/edit/profile.h). Included in skqeedit.cpp.

void PrintProfileText(const skqe::profile::Profile& p, bool tagsKnown) {
    using skqe::profile::KindName;
    printf("%s\n", Narrow(p.path).c_str());
    if (!p.skipReason.empty()) {
        printf("  skipped: %s\n", p.skipReason.c_str());
        if (!p.tags.empty()) {
            printf("  bash tags (%s):", p.tagSource.c_str());
            for (const auto& t : p.tags) printf(" %s", t.tag.c_str());
            printf("\n");
        }
        if (!p.note.empty()) printf("  note: %s\n", p.note.c_str());
        return;
    }
    if (!p.error.empty()) {
        printf("  cannot be read: %s\n", p.error.c_str());
        return;
    }
    printf("  category: %s (%s)\n", p.category.c_str(), p.categoryRule.c_str());
    uint32_t k[3] = {0, 0, 0};
    for (const auto& m : p.masters) ++k[static_cast<int>(m.kind)];
    printf("  masters: %zu (bethesda %u, creation club %u, mod %u; missing %u, ambiguous %u)\n", p.masters.size(), k[0], k[1], k[2],
           p.mastersMissing, p.mastersAmbiguous);
    for (const auto& m : p.masters) {
        printf("    %-8s %s%s  overridden %llu%s%s\n", KindName(m.kind), m.name.c_str(), m.found ? "" : " (not found)",
               static_cast<unsigned long long>(m.overridden), m.note.empty() ? "" : "  ", m.note.c_str());
    }
    const double n = p.records ? 100.0 * p.added / p.records : 0, o = p.records ? 100.0 * p.overrides / p.records : 0;
    printf("  records: %u   new %u (%.1f%%)   override %u (%.1f%%)%s\n", p.records, p.added, n, p.overrides, o,
           p.added + p.injected == 0 && p.records ? "   [only overrides]" : "");
    if (p.injected) printf("  injected (overrides a master's index for a record that master lacks): %u\n", p.injected);
    printf("  deleted %u   identical by field comparison %u   ", p.deleted, p.unchanged);
    if (p.itmKnown) printf("ITM %u", p.itm);
    else printf("ITM not computed");
    printf("   unresolved overrides %u   bad owner index %u\n", p.unresolved, p.badOwnerIndex);
    if (p.newRefs) {
        printf("  references: %u new in %u cells (%u interior) and %u worlds:", p.newRefs, p.newRefCells, p.newRefInteriorCells, p.newRefWorlds);
        for (const auto& e : p.newRefTypes) printf(" %s %u", e.first.c_str(), e.second);
        printf("\n");
        for (size_t i = 0; i < p.cells.size() && i < 5; ++i) {
            uint32_t t = 0;
            for (auto& e : p.cells[i].refs) t += e.second;
            printf("    %s %s%s%s: %u\n", p.cells[i].cell.c_str(), p.cells[i].edid.c_str(), p.cells[i].world.empty() ? "" : " in ",
                   p.cells[i].world.c_str(), t);
        }
    } else {
        printf("  references: no new references\n");
    }
    printf("  top type: %s %.1f%%%s%s%s\n", p.topType.c_str(), 100.0 * p.topTypeShare, p.dominant50 ? "  over 50" : "",
           p.dominant75 ? ", 75" : "", p.dominant90 ? ", 90" : "");
    printf("  types:");
    for (size_t i = 0; i < p.types.size() && i < 12; ++i) printf(" %s %u(new %u)", p.types[i].type.c_str(), p.types[i].total, p.types[i].added);
    printf("%s\n", p.types.size() > 12 ? " ..." : "");
    for (const auto& t : p.types) {
        if (t.sigs.empty()) continue;
        printf("  overrides of %s: %u resolved, %u changed%s%s\n", t.type.c_str(), t.resolved, t.changed,
               t.focused75 ? "  focused>=75" : "", t.focused90 ? " focused>=90" : "");
        for (size_t i = 0; i < t.sigs.size() && i < 4; ++i)
            printf("      %5.1f%%  %u  %s\n", 100.0 * t.sigs[i].share, t.sigs[i].count, t.sigs[i].signature.c_str());
    }
    printf("  patch-like: %s (overrides records of %u non-Bethesda masters)\n", p.patchLike ? "yes" : "no", p.ownerMods);
    if (!p.tags.empty()) {
        printf("  bash tags:");
        for (const auto& t : p.tags)
            printf(" %s(%u, %.1f%% of records, %.1f%% of overrides)", t.tag.c_str(), t.records, p.records ? 100.0 * t.records / p.records : 0.0,
                   p.overrides ? 100.0 * t.records / p.overrides : 0.0);
        printf("\n");
        for (const auto& t : p.tags)
            for (size_t i = 0; i < t.evidence.size() && i < 2; ++i)
                printf("      %s: %s %s: %s -> %s\n", t.tag.c_str(), t.evidence[i].record.c_str(), t.evidence[i].ev.field.c_str(),
                       t.evidence[i].ev.oldValue.c_str(), t.evidence[i].ev.newValue.c_str());
    }
    if (tagsKnown)
        printf("  overrides with a change no tag covers: %u (%.1f%% of overrides), only such changes: %u (%.1f%%); new records (never tagged): %u\n", p.withUncovered,
               p.overrides ? 100.0 * p.withUncovered / p.overrides : 0.0, p.allUncovered, p.overrides ? 100.0 * p.allUncovered / p.overrides : 0.0, p.added);
    for (size_t i = 0; i < p.uncovered.size() && i < 5; ++i)
        printf("      uncovered %s %s: %u records, e.g. %s: %s -> %s\n", p.uncovered[i].type.c_str(), p.uncovered[i].field.c_str(), p.uncovered[i].records,
               p.uncovered[i].example.c_str(), p.uncovered[i].oldValue.c_str(), p.uncovered[i].newValue.c_str());
    for (const auto& u : p.unresolvedSamples) printf("  unresolved override: %s\n", u.c_str());
    printf("  unread localized strings: %u\n", p.unknownText);
}

// profile <plugin|folder>... [--list file] [--data <folder>]... [--load-order plugins.txt] [--json | --csv] [--out <folder>]
//         [--bash-tags-csv <file>] [--shard i/n] [--threads N] [--no-itm] [--no-tags] [--tags <bash_tags.csv>] [--itm-masters <folder>] [--evidence N] [--ccc <Skyrim.ccc>]
int CmdProfile(const std::vector<std::wstring>& args) {
    std::vector<std::wstring> files, dirs;
    std::wstring out, tagsCsv, loadOrder, tagsFile, itmMasters, ccc, shardText;
    bool json = false, csv = false, noItm = false, noTags = false, orderedLists = false, compat = false;
    std::map<std::string, size_t> skippedBy;
    skqe::profile::DescriptionTagStats descStats;
    int shard = 0, shards = 1;
    unsigned threads = 0;
    skqe::profile::Options opt;
    for (size_t i = 0; i < args.size(); ++i) {
        const std::wstring& a = args[i];
        const bool more = i + 1 < args.size();
        if (a == L"--out" && more) out = args[++i];
        else if (a == L"--data" && more) dirs.push_back(args[++i]);
        else if (a == L"--load-order" && more) loadOrder = args[++i];
        else if (a == L"--bash-tags-csv" && more) tagsCsv = args[++i];
        else if (a == L"--tags" && more) tagsFile = args[++i];
        else if (a == L"--itm-masters" && more) itmMasters = args[++i];
        else if (a == L"--ccc" && more) ccc = args[++i];
        else if (a == L"--evidence" && more) opt.evidencePerTag = static_cast<size_t>(skqe::platform::WToI(args[++i].c_str()));
        else if (a == L"--threads" && more) threads = static_cast<unsigned>(skqe::platform::WToI(args[++i].c_str()));
        else if (a == L"--list" && more) {
            std::string lerr;
            if (!skqe::profile::ReadPluginList(args[++i], &files, &lerr)) {
                fprintf(stderr, "profile: %s\n", lerr.c_str());
                return 2;
            }
        } else if (a == L"--shard" && more) {
            const std::wstring v = args[++i];
            const size_t s = v.find(L'/');
            if (s == std::wstring::npos) return 2;
            shard = skqe::platform::WToI(v.substr(0, s).c_str()), shards = skqe::platform::WToI(v.substr(s + 1).c_str());
            shardText = std::to_wstring(shard);
        } else if (a == L"--json") json = true;
        else if (a == L"--csv") csv = true;
        else if (a == L"--no-itm") noItm = true;
        else if (a == L"--tags-compat" && more) compat = args[++i] == L"analyzer";
        else if (a == L"--tag-lists" && more) orderedLists = args[++i] == L"ordered";
        else if (a == L"--base-copy" && more) opt.baseDefining = args[++i] == L"defining";
        else if (a == L"--no-tags") noTags = true;
        else if (a == L"--include-bethesda") opt.includeBethesda = true;
        else if (a == L"--pending-mb" && more) opt.maxPendingBytes = static_cast<uint64_t>(std::max(1, skqe::platform::WToI(args[++i].c_str()))) << 20;
        else if (a.rfind(L"--", 0) == 0) {
            fprintf(stderr, "profile: unknown option %ls\n", PW(a));
            return 2;
        } else Collect(a, &files);
    }
    if (shards < 1 || shard < 0 || shard >= shards) {
        fprintf(stderr, "profile: --shard i/n with 0 <= i < n\n");
        return 2;
    }
    // The load order names the plugins when none are given: the game's order, from --data.
    if (!loadOrder.empty()) {
        if (dirs.empty()) {
            fprintf(stderr, "profile: --load-order needs --data (the folder the plugins are in)\n");
            return 2;
        }
        std::string err;
        skqe::BuildOptions bo;
        bo.data = dirs[0];
        bo.loadOrderFile = loadOrder;
        const std::vector<std::string> ordered = skqe::LoadOrder(bo, nullptr, &err);
        if (!err.empty()) {
            fprintf(stderr, "profile: %s\n", err.c_str());
            return 2;
        }
        opt.loadOrder = ordered;
        if (files.empty())
            for (const auto& n : ordered) files.push_back((fs::path(dirs[0]) / Widen(n)).wstring());
    }
    if (files.empty()) {
        fprintf(stderr, "usage: skqe-w profile <plugin|folder>... [--list file] [--data <folder>]... [--load-order plugins.txt] [--json|--csv] [--out <folder>]\n"
                        "                        [--bash-tags-csv <file>] [--shard i/n] [--tag-lists ordered|unordered] [--tags-compat analyzer] [--base-copy winning|defining] [--no-itm] [--no-tags] [--tags <csv>] [--itm-masters <folder>] [--evidence N] [--ccc <file>]\n");
        return 2;
    }
    if (!GuardedOutput("profile --out", out) || !GuardedOutput("profile --bash-tags-csv", tagsCsv)) return 2;
    FILE* tagsOut = nullptr;
    if (!tagsCsv.empty()) {
        if (!(tagsOut = skqe::platform::OpenFile(std::filesystem::path(tagsCsv), "wb"))) {
            fprintf(stderr, "profile: cannot write %ls\n", PW(tagsCsv));
            return 2;
        }
        const std::string h = skqe::profile::BashTagsCsvHeader();
        fwrite(h.data(), 1, h.size(), tagsOut);
    }
    skqe::PatternCatalog cat;
    if (!LoadCatalogOnly(&cat)) return 2;
    skqe::bashtags::Table table;
    if (!noTags) {
        std::string err;
        if (!(tagsFile.empty() ? (compat ? table.LoadAnalyzerData(&err) : table.LoadData(&err)) : table.LoadFile(tagsFile, &err))) {
            fprintf(stderr, "profile: %s\n", err.c_str());
            return 2;
        }
        table.SetUnorderedLists(!orderedLists);
        opt.tags = &table;
    }
    opt.dataDirs = dirs;
    opt.itm = !noItm;
    opt.itmMastersFolder = itmMasters;
    if (ccc.empty() && !dirs.empty()) {
        const fs::path guess = fs::path(dirs[0]).parent_path() / L"Skyrim.ccc";
        std::error_code ec;
        if (fs::exists(guess, ec)) ccc = guess.wstring();
    }
    opt.cccPath = ccc;
    std::unique_ptr<skqe::profile::TableWriter> writer;
    if (!out.empty()) {
        writer = std::make_unique<skqe::profile::TableWriter>(out, shards > 1 ? std::to_string(shard) : std::string());
        if (!writer->ok()) {
            fprintf(stderr, "profile: %s\n", writer->error().c_str());
            return 2;
        }
    }
    size_t done = 0, failed = 0, mine = 0;
    const auto t0 = std::chrono::steady_clock::now();
    if (csv) puts("plugin,category,records,new,override,only_overrides,new_refs,top_type,top_type_share,owner_mods,patch_like,tags");
    std::vector<std::wstring> mineFiles;
    for (size_t i = 0; i < files.size(); ++i)
        if (static_cast<int>(i % static_cast<size_t>(shards)) == shard) mineFiles.push_back(files[i]);
    const size_t allCount = files.size();
    const std::vector<std::string> ambiguousMasters = skqe::profile::RunProfiles(cat, opt, mineFiles, threads, [&](size_t i, skqe::profile::Profile& p, bool ok, const std::string& err) {
        ++mine;
        if (ok) descStats.Add(p);
        if (ok && !p.skipReason.empty()) ++skippedBy[p.skipReason];
        else ok ? ++done : ++failed;
        if (!ok) fprintf(stderr, "%ls: %s\n", PW(mineFiles[i]), PW(err));
        if (!p.note.empty() && ok) fprintf(stderr, "%s: %s\n", p.name.c_str(), p.note.c_str());
        if (writer) writer->Add(p, opt);
        if (tagsOut) {
            const std::string row = skqe::profile::BashTagsCsvRow(p);
            fwrite(row.data(), 1, row.size(), tagsOut);
        }
        if (json) {
            std::string s;
            skqe::WriteJson(skqe::profile::ToJson(p), &s);
            puts(s.c_str());
        } else if (csv) {
            std::string tags;
            for (const auto& t : p.tags) tags += (tags.empty() ? "" : ";") + t.tag;
            printf("%s,%s,%u,%u,%u,%d,%u,%s,%.3f,%u,%d,%s\n", CsvField(p.name).c_str(), CsvField(p.category).c_str(), p.records, p.added,
                   p.overrides, p.added + p.injected == 0 && p.records > 0, p.newRefs, p.topType.c_str(), p.topTypeShare, p.ownerMods, p.patchLike,
                   CsvField(tags).c_str());
        } else if (!writer || allCount <= 3) {
            PrintProfileText(p, opt.tags != nullptr);
        }
        if (writer && mine % 100 == 0)
            fprintf(stderr, "%zu plugins done (%.0f s)\n", mine, std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
    });
    if (tagsOut) fclose(tagsOut);
    for (const auto& a : ambiguousMasters) fprintf(stderr, "ambiguous master: %s\n", a.c_str());
    size_t skipped = 0;
    std::string skippedText;
    for (const auto& r : skippedBy) {
        skipped += r.second;
        skippedText += (skippedText.empty() ? " (" : ", ") + r.first + " " + std::to_string(r.second);
    }
    if (!skippedText.empty()) skippedText += ")";
    if (writer) printf("profile: %zu plugin(s) read, %zu not, %zu skipped%s, tables in %ls\n", done, failed, skipped, PW(skippedText), PW(out));
    else if (skipped) fprintf(stderr, "profile: %zu plugin(s) read, %zu not, %zu skipped%s\n", done, failed, skipped, skippedText.c_str());
    for (const auto& l : descStats.Lines()) {
        if (writer) printf("profile: %s\n", l.c_str());
        else fprintf(stderr, "profile: %s\n", l.c_str());
    }
    return failed && !done ? 1 : 0;
}
