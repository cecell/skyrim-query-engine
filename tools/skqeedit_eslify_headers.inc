// skqe-w eslify check-headers (included by skqeedit_eslify.inc, before CmdEslify). Read only.

namespace eslify {

std::string CsvCell(const std::string& s) {
    if (s.find_first_of(",\"\r\n") == std::string::npos) return s;
    std::string r = "\"";
    for (char c : s) {
        if (c == '"') r += '"';
        r += c;
    }
    return r + "\"";
}

std::string Hedr2(float v) {
    char b[16];
    snprintf(b, sizeof b, "%.2f", v);
    return b;
}

std::string StatusText(const HeaderValue& v) {
    switch (v.status) {
        case HeaderValue::Broken: return "BROKEN";
        case HeaderValue::AsSkyrim: return "reads as Skyrim.esm's " + v.skyrimType + (v.skyrimEdid.empty() ? std::string() : " " + v.skyrimEdid);
        default: return "points at nothing either way";
    }
}

}  // namespace eslify

// skqe-w eslify check-headers --data <Data> [--load-order plugins.txt] [--all-plugins] [--csv <file>]
int CmdEslifyCheckHeaders(const std::vector<std::wstring>& args) {
    using namespace eslify;
    std::wstring data, loadOrder, csvPath;
    bool allPlugins = false;
    for (size_t i = 0; i < args.size(); ++i) {
        const std::wstring& a = args[i];
        if (a == L"--data" && HasValue(args, i)) data = args[++i];
        else if (a == L"--load-order" && HasValue(args, i)) loadOrder = args[++i];
        else if (a == L"--csv" && HasValue(args, i)) csvPath = args[++i];
        else if (a == L"--all-plugins") allPlugins = true;
        else {
            fprintf(stderr, "eslify check-headers: unknown option %ls\n", PW(a));
            return 2;
        }
    }
    if (data.empty()) {
        fprintf(stderr, "usage: skqe-w eslify check-headers --data <Data> [--load-order plugins.txt] [--all-plugins] [--csv <file>]\n");
        return 2;
    }
    if (!GuardedReport("eslify check-headers --csv", csvPath)) return 2;
    skqe::PatternCatalog cat;
    {
        std::string text, err;
        if (!ReadFileText(ExeFolder() + L"patterns.json", &text) || !cat.Load(text, &err)) {
            fprintf(stderr, "patterns.json: %s\n", err.empty() ? "cannot read it next to skqe-w.exe" : err.c_str());
            return 2;
        }
    }
    // Active plugins only, when a load order is given (and not --all-plugins); else every plugin of Data.
    std::unordered_set<std::string> active;
    const bool filter = !loadOrder.empty() && !allPlugins;
    if (filter) {
        skqe::BuildOptions bo;
        bo.data = data;
        bo.loadOrderFile = loadOrder;
        std::string err;
        std::vector<std::string> order = skqe::LoadOrder(bo, nullptr, &err);
        if (!err.empty() && order.empty()) {
            fprintf(stderr, "eslify check-headers: %s\n", err.c_str());
            return 2;
        }
        for (const auto& n : order) active.insert(Lower(n));
    }
    HeaderReport rep;
    std::string err;
    const auto t0 = std::chrono::steady_clock::now();
    if (!CheckHeaders(data, filter ? &active : nullptr, cat, &rep, &err)) {
        fprintf(stderr, "eslify check-headers: %s\n", err.c_str());
        return 2;
    }
    const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();

    std::string csv = "plugin,record_form_id,record_type,field_path,value,named_plugin,named_header,status\r\n";
    printf("check-headers  %s\n", Narrow(data).c_str());
    printf("  %zu plugins read, %zu of them with a header older than 1.71 (%s), %.1f s\n\n", rep.read, rep.older,
           filter ? "active plugins only" : "every plugin of the folder", secs);
    int pluginsBroken = 0, totalBroken = 0;
    for (const HeaderPlugin& p : rep.plugins) {
        int broken = 0;
        std::set<uint32_t> distinct;
        // named plugin (lower-case) -> values
        std::map<std::string, std::vector<const HeaderValue*>> byNamed;
        for (const HeaderValue& v : p.values) {
            broken += v.status == HeaderValue::Broken;
            distinct.insert(v.value);
            byNamed[Lower(v.named)].push_back(&v);
            csv += CsvCell(p.name) + "," + HexN(v.recordForm, 8) + "," + CsvCell(v.recordType) + "," + CsvCell(v.fieldPath) + "," + HexN(v.value, 8) + "," +
                   CsvCell(v.named) + "," + (v.namedPresent ? Hedr2(v.namedHedr) : std::string()) + "," + CsvCell(StatusText(v)) + "\r\n";
        }
        pluginsBroken += broken ? 1 : 0;
        totalBroken += broken;
        printf("%s %s  (header %s): %zu value(s), %zu distinct ID(s), %d BROKEN\n", broken ? "BROKEN" : "      ", p.name.c_str(), Hedr2(p.hedr).c_str(),
               p.values.size(), distinct.size(), broken);
        for (const auto& [low, vals] : byNamed) {
            int b = 0;
            for (const HeaderValue* v : vals) b += v->status == HeaderValue::Broken;
            const HeaderValue& first = *vals.front();
            printf("    -> %s%s: %zu value(s), %d BROKEN\n", first.named.c_str(),
                   first.namedPresent ? (" (" + Hedr2(first.namedHedr) + ")").c_str() : " (not in Data)", vals.size(), b);
            for (size_t k = 0; k < vals.size() && k < 3; ++k) {
                const HeaderValue& v = *vals[k];
                printf("         %s %s %s = %s  [%s]\n", v.recordType.c_str(), HexN(v.recordForm, 8).c_str(), v.fieldPath.c_str(), HexN(v.value, 8).c_str(),
                       StatusText(v).c_str());
            }
        }
    }
    for (const auto& pr : rep.problems) printf("  cannot read %s\n", pr.c_str());
    printf("\n%zu plugin(s) hold such values; %d with BROKEN references (%d value(s))\n", rep.plugins.size(), pluginsBroken, totalBroken);
    if (!csvPath.empty()) {
        std::ofstream f{skqe::platform::FsPath(csvPath), std::ios::binary | std::ios::trunc};
        f.write(csv.data(), static_cast<std::streamsize>(csv.size()));
        if (!f) {
            fprintf(stderr, "eslify check-headers: cannot write %ls\n", PW(csvPath));
            return 2;
        }
        printf("CSV: %ls\n", PW(csvPath));
    }
    return 0;
}
