// --- ck-regen: SEQ, regenerated data -------------------------------------------------------

// A plugin with `masters` masters and the given top-level groups.
Bytes PluginWith(const std::vector<std::string>& masters, const Bytes& groups, uint32_t tes4Flags = 0, float version = 1.71f) {
    Bytes tes4 = Sub("HEDR", Hedr(version, 0, 0x800));
    for (const auto& m : masters) tes4 = Join({tes4, Sub("MAST", Str(m.c_str())), Sub("DATA", Bytes(8, 0))});
    return Join({Rec("TES4", tes4Flags, 0, tes4), groups});
}

Bytes QustRec(uint32_t id, uint16_t dnamFlags, uint32_t recFlags = 0, bool withDnam = true) {
    Bytes body = Sub("EDID", Str("Q"));
    if (withDnam) body = Join({body, Sub("DNAM", Bytes{static_cast<uint8_t>(dnamFlags), static_cast<uint8_t>(dnamFlags >> 8), 0, 0, 0, 0, 0, 0, 0, 0, 0, 0})});
    return Rec("QUST", recFlags, id, body);
}

std::vector<std::string> BaseMasters() { return {"Skyrim.esm", "Update.esm", "Dawnguard.esm", "HearthFires.esm", "Dragonborn.esm"}; }

std::vector<uint32_t> SeqOf(const Bytes& plugin, const char* name = "Test.esp") {
    std::string err;
    auto doc = Document::FromMemory(plugin.data(), plugin.size(), name, &err);
    std::vector<uint32_t> out;
    if (!doc || !SeqEntriesOf(*doc, &out, &err)) out = {0xDEADBEEF};
    return out;
}

void TestSeqEntries() {
    // Own new quests with bit 0x1 of DNAM, in file order (not FormID order), value = (master count << 24) | object ID.
    {
        Bytes q = Join({QustRec(0x05000830, 1), QustRec(0x05000810, 1), QustRec(0x05000820, 0x100), QustRec(0x05000840, 0x111)});
        Bytes p = PluginWith(BaseMasters(), Group(Label("QUST"), 0, q));
        std::vector<uint32_t> want{0x05000830, 0x05000810, 0x05000840};
        CHECK(SeqOf(p) == want);
    }
    // Every flag combination: only bit 0x1 counts.
    {
        const uint16_t flags[] = {0x100, 0x4, 0x8, 0x10, 0x1000, 0x200, 0x2, 0x111, 0x401, 0x3, 0x0, 0x1};
        const bool listed[] = {false, false, false, false, false, false, false, true, true, true, false, true};
        for (size_t i = 0; i < 12; ++i) {
            Bytes p = PluginWith(BaseMasters(), Group(Label("QUST"), 0, QustRec(0x05000800, flags[i])));
            CHECK((SeqOf(p).size() == 1) == listed[i]);
        }
    }
    // An empty plugin, and a quest with no DNAM: no entries, a 0-byte file.
    {
        CHECK(SeqOf(PluginWith(BaseMasters(), {})).empty());
        CHECK(SeqOf(PluginWith(BaseMasters(), Group(Label("QUST"), 0, QustRec(0x05000800, 0, 0, false)))).empty());
        CHECK(SeqBytes({}).empty());
    }
    // Overrides of a master's quest are never listed, whether SGE is kept, cleared or set; a deleted own quest is not.
    {
        Bytes q = Join({QustRec(0x00000800, 1), QustRec(0x00000801, 0), QustRec(0x05000800, 1, kFlagDeleted), QustRec(0x05000801, 1)});
        Bytes p = PluginWith(BaseMasters(), Group(Label("QUST"), 0, q));
        std::vector<uint32_t> want{0x05000801};
        CHECK(SeqOf(p) == want);
    }
    // The master count is the index: 1 master -> 0x01, 4 -> 0x04; the ESM / ESL header flags change nothing.
    {
        Bytes q = QustRec(0x01000800, 1);
        std::vector<uint32_t> want{0x01000800};
        CHECK(SeqOf(PluginWith({"Skyrim.esm"}, Group(Label("QUST"), 0, q))) == want);
        CHECK(SeqOf(PluginWith({"Skyrim.esm"}, Group(Label("QUST"), 0, q), 1), "Test.esm") == want);
        CHECK(SeqOf(PluginWith({"Skyrim.esm"}, Group(Label("QUST"), 0, q), 0x200), "Test.esl") == want);
        Bytes q4 = QustRec(0x04000800, 1);
        std::vector<uint32_t> want4{0x04000800};
        CHECK(SeqOf(PluginWith({"Skyrim.esm", "Update.esm", "Dawnguard.esm", "HearthFires.esm"}, Group(Label("QUST"), 0, q4))) == want4);
    }
    // A non-base master: the plugin's own quest is listed at its own index (the master count), an override of the
    // master's quest (index below it) is not listed.
    {
        auto m = BaseMasters();
        m.push_back("A.esp");
        Bytes q = Join({QustRec(0x05000800, 1), QustRec(0x06000800, 1), QustRec(0x05000900, 1)});
        std::vector<uint32_t> want{0x06000800};
        Bytes p = PluginWith(m, Group(Label("QUST"), 0, Join({QustRec(0x05000900, 1), QustRec(0x06000800, 1)})));
        CHECK(SeqOf(p) == want);
        (void)q;
    }
    // Bytes: u32 little-endian, back to back.
    {
        Bytes b = SeqBytes({0x05000830, 0x01020304});
        Bytes want{0x30, 0x08, 0x00, 0x05, 0x04, 0x03, 0x02, 0x01};
        CHECK(Same(b, want));
    }
}

void TestSeqWrite() {
    auto temp = TestTemp() / L"seq_write";
    std::error_code ec;
    std::filesystem::remove_all(temp, ec);
    std::filesystem::create_directories(temp);
    std::string err;
    auto read = [](const std::filesystem::path& p) {
        std::ifstream f(p, std::ios::binary);
        return Bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    };
    const std::vector<uint32_t> e{0x05000830, 0x05000810};
    auto out = temp / L"sub" / L"X.seq";
    CHECK(WriteSeqFile(out.wstring(), e, false, &err));  // makes the folder
    CHECK(Same(read(out), SeqBytes(e)));
    CHECK(!WriteSeqFile(out.wstring(), {}, false, &err));  // exists
    CHECK(Same(read(out), SeqBytes(e)));
    CHECK(WriteSeqFile(out.wstring(), {}, true, &err));  // empty list: a 0-byte file, still written
    CHECK(std::filesystem::exists(out) && std::filesystem::file_size(out) == 0);
    // Never into a game Data folder; nothing is left behind.
    auto data = temp / L"Skyrim Special Edition" / L"Data" / L"seq";
    CHECK(!WriteSeqFile((data / L"X.seq").wstring(), e, true, &err));
    CHECK(!err.empty());
    CHECK(!std::filesystem::exists(data / L"X.seq"));
    for (const auto& ent : std::filesystem::directory_iterator(temp / L"sub")) CHECK(ent.path().extension() == L".seq");
    // The plugin itself is never the output, even with overwrite; it stays as it was.
    auto plug = temp / L"Ambriel.esp";
    WriteBytes(plug, PluginWith(BaseMasters(), {}));
    const Bytes before = read(plug);
    CHECK(!WriteSeqFile(plug.wstring(), e, true, &err, {plug.wstring()}));
    CHECK(err.find("input") != std::string::npos || !err.empty());
    CHECK(Same(read(plug), before));
    // Another path with the plugin as input is fine.
    CHECK(WriteSeqFile((temp / L"seq" / L"Ambriel.seq").wstring(), e, true, &err, {plug.wstring()}));
    // The name: the plugin's name without its extension.
    CHECK(SeqFileNameOf(L"Ambriel.esp") == L"Ambriel.seq");
    CHECK(SeqFileNameOf(L"Ambriel.esm") == L"Ambriel.seq");
    CHECK(SeqFileNameOf(L"Ambriel.esl") == L"Ambriel.seq");
    CHECK(SeqFileNameOf(L"My.Mod v1.esp") == L"My.Mod v1.seq");
    std::filesystem::remove_all(temp, ec);
}
