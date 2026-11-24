// ESLification phase 5: `skqeedit eslify check-headers`: plugins with HEDR below 1.709 whose FormID values below 0x800 sit
// under an index that is not Skyrim.esm's (the game reads them as Skyrim.esm forms), the BROKEN ones, --csv, the active
// filter.

struct HdrRec {
    uint32_t id;
    const char* edid;
    std::vector<uint32_t> keywords;
};

// A plugin of WEAP records with these masters (names) and header version.
Bytes EslifyHdrPlugin(float version, const std::vector<const char*>& masters, const std::vector<HdrRec>& recs) {
    Bytes tes4 = Sub("HEDR", Hedr(version, static_cast<uint32_t>(recs.size()), 0x900));
    for (const char* m : masters) tes4 = Join({tes4, Sub("MAST", Str(m)), Sub("DATA", Bytes(8, 0))});
    Bytes body;
    for (const auto& r : recs) {
        Bytes b = Join({Sub("EDID", Str(r.edid))});
        if (!r.keywords.empty()) {
            Bytes kw;
            for (uint32_t k : r.keywords) U32(&kw, k);
            b = Join({b, Sub("KSIZ", Bytes{static_cast<uint8_t>(r.keywords.size()), 0, 0, 0}), Sub("KWDA", kw)});
        }
        Bytes rec = Rec("WEAP", 0, r.id, b);
        body.insert(body.end(), rec.begin(), rec.end());
    }
    return Join({Rec("TES4", 0, 0, tes4), Group(Label("WEAP"), 0, body)});
}

std::vector<std::string> CsvLinesOf(const std::filesystem::path& p) {
    Bytes b = ReadBytes(p);
    std::string t(b.begin(), b.end());
    std::vector<std::string> out;
    size_t q = 0;
    while (q < t.size()) {
        size_t e = t.find('\n', q);
        std::string l = t.substr(q, e == std::string::npos ? std::string::npos : e - q);
        while (!l.empty() && l.back() == '\r') l.pop_back();
        if (!l.empty()) out.push_back(l);
        q = e == std::string::npos ? t.size() : e + 1;
    }
    return out;
}

void TestEslifyCheckHeaders() {
    auto temp = TestTemp() / L"skqeedit_eslify7";
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
    auto data = temp / L"Data";
    std::filesystem::create_directories(data);
    // Skyrim.esm: 1.71, no master; records 0x123 and 0x124.
    WriteBytes(data / L"Skyrim.esm", EslifyHdrPlugin(1.71f, {}, {{0x00000123, "SkyWeap123", {}}, {0x00000124, "SkyWeap124", {}}}));
    // New.esm: 1.71, own 0x123 and 0x805. Old.esm: 1.70, own 0x123.
    WriteBytes(data / L"New.esm", EslifyHdrPlugin(1.71f, {"Skyrim.esm"}, {{0x01000123, "NewWeap123", {}}, {0x01000805, "NewWeap805", {}}}));
    WriteBytes(data / L"Old.esm", EslifyHdrPlugin(1.70f, {"Skyrim.esm"}, {{0x01000123, "OldWeap123", {}}}));
    // Low.esp (1.70; indexes 0 Skyrim.esm, 1 New.esm, 2 Old.esm, 3 itself): one record naming
    //   0x01000805 (not low), 0x01000123 (New.esm has it: BROKEN), 0x02000123 (Old.esm is 1.70: reads as Skyrim.esm's),
    //   0x00000123 (Skyrim.esm's own index: excluded), 0x01000300 (nothing anywhere), and a record of its own below 0x800.
    WriteBytes(data / L"Low.esp", EslifyHdrPlugin(1.70f, {"Skyrim.esm", "New.esm", "Old.esm"},
                                                  {{0x03000900, "LowOwn", {0x01000805, 0x01000123, 0x02000123, 0x00000123, 0x01000300}},
                                                   {0x03000005, "LowSelf", {}}}));
    // The same values in a 1.71 plugin: not listed.
    WriteBytes(data / L"Fine.esp", EslifyHdrPlugin(1.71f, {"Skyrim.esm", "New.esm", "Old.esm"}, {{0x03000900, "FineOwn", {0x01000123, 0x02000123}}}));
    // 1.70, not in plugins.txt as active.
    WriteBytes(data / L"Inactive.esp", EslifyHdrPlugin(1.70f, {"Skyrim.esm", "New.esm"}, {{0x02000900, "InOwn", {0x01000123}}}));
    // No master: it cannot name another plugin (its 0x14 is the player): not listed.
    WriteBytes(data / L"Lonely.esp", EslifyHdrPlugin(1.70f, {}, {{0x00000007, "Lonely7", {}}}));
    WriteText(temp / L"plugins.txt", "*New.esm\r\n*Old.esm\r\n*Low.esp\r\n*Fine.esp\r\nInactive.esp\r\n*Lonely.esp\r\n");

    int rc = -1;
    std::string out = RunSkqeeditRc(L"eslify check-headers --data " + Q(data) + L" --load-order " + Q(temp / L"plugins.txt"), &rc);
    CHECK(rc == 0);
    CHECK(out.find("BROKEN Low.esp") != std::string::npos);
    CHECK(out.find("Low.esp  (header 1.70): 4 value(s), 4 distinct ID(s), 1 BROKEN") != std::string::npos);
    CHECK(out.find("Lonely.esp") == std::string::npos);
    CHECK(out.find("Fine.esp") == std::string::npos);
    CHECK(out.find("Inactive.esp") == std::string::npos);
    // Old.esm (1.70) holds a record of its own below 0x800 (listed); New.esm is 1.71 (not).
    CHECK(out.find("Old.esm  (header 1.70): 1 value(s)") != std::string::npos && out.find("New.esm  (header") == std::string::npos);
    CHECK(out.find("2 plugin(s) hold such values; 1 with BROKEN references (1 value(s))") != std::string::npos);

    // All plugins: the inactive one comes in, with its BROKEN value.
    out = RunSkqeeditRc(L"eslify check-headers --data " + Q(data) + L" --load-order " + Q(temp / L"plugins.txt") + L" --all-plugins", &rc);
    CHECK(rc == 0 && out.find("BROKEN Inactive.esp") != std::string::npos &&
          out.find("3 plugin(s) hold such values; 2 with BROKEN references (2 value(s))") != std::string::npos);
    // No load order: every plugin counts.
    out = RunSkqeeditRc(L"eslify check-headers --data " + Q(data), &rc);
    CHECK(rc == 0 && out.find("BROKEN Inactive.esp") != std::string::npos && out.find("BROKEN Low.esp") != std::string::npos);

    // --csv: one row per value.
    auto csv = temp / L"headers.csv";
    out = RunSkqeeditRc(L"eslify check-headers --data " + Q(data) + L" --load-order " + Q(temp / L"plugins.txt") + L" --csv " + Q(csv), &rc);
    CHECK(rc == 0 && std::filesystem::exists(csv));
    std::vector<std::string> rows = CsvLinesOf(csv);
    CHECK(rows.size() == 1 + 4 + 1);  // the header, Low.esp's four values, Old.esm's one
    CHECK(!rows.empty() && rows[0] == "plugin,record_form_id,record_type,field_path,value,named_plugin,named_header,status");
    auto rowWith = [&](const char* plugin, const char* value) -> std::string {
        for (const auto& r : rows)
            if (r.rfind(std::string(plugin) + ",", 0) == 0 && r.find(std::string(",") + value + ",") != std::string::npos) return r;
        return {};
    };
    std::string broken = rowWith("Low.esp", "01000123");
    CHECK(broken.find("03000900,WEAP,KWDA,01000123,New.esm,1.71,BROKEN") != std::string::npos);
    std::string asSky = rowWith("Low.esp", "02000123");
    CHECK(asSky.find(",Old.esm,1.70,reads as Skyrim.esm's WEAP SkyWeap123") != std::string::npos);
    std::string nothing = rowWith("Low.esp", "01000300");
    CHECK(nothing.find(",New.esm,1.71,points at nothing either way") != std::string::npos);
    std::string own = rowWith("Low.esp", "03000005");
    CHECK(own.find("03000005,WEAP,(record FormID),03000005,Low.esp,1.70,points at nothing either way") != std::string::npos);
    CHECK(rowWith("Low.esp", "01000805").empty() && rowWith("Low.esp", "00000123").empty());

    // Usage errors.
    out = RunSkqeeditRc(L"eslify check-headers", &rc);
    CHECK(rc == 2);
    out = RunSkqeeditRc(L"eslify check-headers --data " + Q(data) + L" --bogus", &rc);
    CHECK(rc == 2);
    std::filesystem::remove_all(temp, ec);
}
