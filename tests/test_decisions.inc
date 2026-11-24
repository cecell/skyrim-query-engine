// Patch decisions (src/patch_decisions.h): what a patch's author decided per field, on hand-built plugins. SKQE_ONLY_DECISIONS=1 runs only these.
//
// The world: Skyrim.esm (vanilla), Update.esm, ModA.esm, ModB.esm, and Patch.esp over all four. Each record id is one case.

namespace decisions_tests {

using namespace skqe::decisions;
using profile_tests::F32;
using profile_tests::Top;

constexpr uint32_t K1 = 0x900, K2 = 0x901, K3 = 0x902, K4 = 0x903;

Bytes Ids(std::initializer_list<uint32_t> ids) {
    Bytes b;
    for (uint32_t i : ids) U32(&b, i);
    return b;
}

// A MISC record: EDID, FULL (null: none), DATA (value, weight 1), KWDA (null: none).
Bytes Misc(uint32_t id, const char* full, int32_t value, const std::vector<uint32_t>* kw = nullptr) {
    char edid[16];
    snprintf(edid, sizeof(edid), "E%X", id & 0xFFFFFF);
    Bytes data;
    U32(&data, static_cast<uint32_t>(value));
    data = Join({data, F32(1.0f)});
    Bytes body = Sub("EDID", Str(edid));
    if (full) body = Join({body, Sub("FULL", Str(full))});
    body = Join({body, Sub("DATA", data)});
    if (kw) {
        Bytes k;
        for (uint32_t i : *kw) U32(&k, i);
        body = Join({body, Sub("KWDA", k)});
    }
    return Rec("MISC", 0, id, body);
}
Bytes Kw(uint32_t id, std::vector<uint32_t> kw) { return Misc(id, "N", 1, &kw); }

Bytes NpcFlags(uint32_t id, uint32_t flags) {
    char edid[16];
    snprintf(edid, sizeof(edid), "N%X", id & 0xFFFFFF);
    return Rec("NPC_", 0, id, Join({Sub("EDID", Str(edid)), Sub("ACBS", profile_tests::AcbsOf(flags, 1))}));
}

Bytes Fsts(uint32_t id, std::initializer_list<uint32_t> counts) {
    char edid[16];
    snprintf(edid, sizeof(edid), "F%X", id & 0xFFFFFF);
    return Rec("FSTS", 0, id, Join({Sub("EDID", Str(edid)), Sub("XCNT", Ids(counts))}));
}

Bytes RefrAt(uint32_t id, float x, float y, float z, float rx, uint32_t flags = 0) {
    Bytes data = Join({F32(x), F32(y), F32(z), F32(rx), F32(0), F32(0)});
    Bytes name;
    U32(&name, 0x800);
    if (flags & 0x20) return Rec("REFR", flags, id, Bytes{});
    return Rec("REFR", flags, id, Join({Sub("NAME", name), Sub("DATA", data)}));
}

Bytes Tes4Full(uint32_t flags, const char* author, const char* desc, std::initializer_list<const char*> masters) {
    Bytes b = Sub("HEDR", Hedr(1.71f, 0, 0x900));
    if (author) b = Join({b, Sub("CNAM", Str(author))});
    if (desc) b = Join({b, Sub("SNAM", Str(desc))});
    for (const char* m : masters) b = Join({b, Sub("MAST", Str(m)), Sub("DATA", Bytes(8, 0))});
    return Rec("TES4", flags, 0, b);
}

Bytes RefsCell(uint32_t cell, const Bytes& refs) { return Group(Label("CELL"), 0, profile_tests::IntCell(cell, "RRoom", refs)); }

Bytes SkyrimBytes() {
    std::vector<uint32_t> k1{K1}, k12{K1, K2};
    Bytes misc = Join({Misc(0x800, "N", 1), Misc(0x801, "N", 1), Misc(0x802, "N", 1), Misc(0x803, "N", 1), Misc(0x804, nullptr, 1), Misc(0x805, "x", 1),
                       Misc(0x806, "N", 1), Kw(0x807, k1), Kw(0x808, k1), Kw(0x809, k12), Kw(0x80A, k1), Kw(0x80B, k1), Kw(0x80C, k1), Misc(0x80D, "N", 1),
                       Misc(0x80E, "N", 1), Misc(0x80F, "n", 1), Misc(0x811, "n", 1)});
    Bytes refs = Join({RefrAt(0xD10, 0, 0, 0, 0), RefrAt(0xD11, 0, 0, 0, 0), RefrAt(0xD12, 0, 0, 0, 0), RefrAt(0xD13, 0, 0, 0, 0), RefrAt(0xD14, 0, 0, 0, 0),
                       RefrAt(0xD15, 0, 0, 0, 0), RefrAt(0xD16, 0, 0, 0, 0)});
    return Join({Tes4Full(1, nullptr, nullptr, {}), Top("MISC", misc), Top("NPC_", Join({NpcFlags(0xA00, 0), NpcFlags(0xA01, 0)})),
                 Top("FSTS", Join({Fsts(0xB00, {0, 0, 0, 0, 0}), Fsts(0xB01, {0, 0, 0, 0, 0})})),
                 Top("LVLI", profile_tests::LvliRec(0xC00, "Loot", {profile_tests::Lvlo(1, 0x800, 1)})), RefsCell(0xD00, refs)});
}
Bytes UpdateBytes() { return Join({Tes4Full(1, nullptr, nullptr, {"Skyrim.esm"}), Top("MISC", Misc(0x806, "N", 2))}); }
Bytes ModABytes() {
    std::vector<uint32_t> k12{K1, K2}, k123{K1, K2, K3};
    Bytes misc = Join({Misc(0x800, "N", 2), Misc(0x801, "N", 2), Misc(0x802, "N", 2), Misc(0x803, "N", 2), Misc(0x806, "N", 3), Kw(0x807, k12), Kw(0x808, k12),
                       Kw(0x809, k123), Kw(0x80A, k12), Kw(0x80B, k12), Kw(0x80C, k12), Misc(0x80D, "N", 1), Misc(0x80E, "N", 2), Misc(0x80F, "a", 1),
                       Misc(0x811, "n", 2), Misc(0x01000800, "N", 4), Misc(0x01000801, "N", 4)});
    return Join({Tes4Full(1, nullptr, nullptr, {"Skyrim.esm"}), Top("MISC", misc), Top("NPC_", NpcFlags(0xA00, 1)),
                 Top("FSTS", Fsts(0xB00, {1, 0, 0, 0, 0})),
                 Top("LVLI", profile_tests::LvliRec(0xC00, "Loot", {profile_tests::Lvlo(1, 0x800, 1), profile_tests::Lvlo(1, 0x801, 1)}))});
}
Bytes ModBBytes() {
    std::vector<uint32_t> k13{K1, K3};
    Bytes misc = Join({Misc(0x800, "N", 3), Misc(0x801, "N", 3), Kw(0x807, k13), Kw(0x808, k13), Kw(0x80B, k13), Kw(0x80C, k13), Misc(0x80E, "N", 3),
                       Misc(0x80F, "n", 3), Misc(0x811, "n", 3), Misc(0x01000800, "N", 5), Misc(0x01000801, "N", 5), Misc(0x02000800, "N", 6)});
    return Join({Tes4Full(1, nullptr, nullptr, {"Skyrim.esm", "ModA.esm"}), Top("MISC", misc), Top("NPC_", NpcFlags(0xA00, 2)),
                 Top("FSTS", Fsts(0xB00, {0, 2, 0, 0, 0})),
                 Top("LVLI", profile_tests::LvliRec(0xC00, "Loot", {profile_tests::Lvlo(1, 0x800, 1), profile_tests::Lvlo(1, 0x802, 1)}))});
}

// Patch.esp over Skyrim, Update, ModA, ModB (so ModA's records are 02xxxxxx here and ModB's 03xxxxxx).
Bytes PatchBytes(const char* author = nullptr, const char* desc = nullptr) {
    std::vector<uint32_t> k123{K1, K2, K3}, k23{K2, K3}, k13{K1, K3}, k124{K1, K2, K4}, k1234{K1, K2, K3, K4};
    Bytes misc = Join({Misc(0x800, "N", 3), Misc(0x801, "N", 2), Misc(0x802, "N", 1), Misc(0x803, "N", 9), Misc(0x804, "Added", 1), Misc(0x805, nullptr, 1),
                       Misc(0x806, "N", 1), Kw(0x807, k123), Kw(0x808, k23), Kw(0x809, k13), Kw(0x80A, k124), Kw(0x80B, k1234), Kw(0x80C, k13),
                       Misc(0x80D, "N", 1), Misc(0x80E, "N", 2), Misc(0x80F, "a", 3), Misc(0x811, "own", 2), Misc(0x02000800, "N", 4),
                       Misc(0x02000801, "N", 5), Misc(0x03000800, "N", 7)});
    Bytes refs = Join({RefrAt(0xD10, 0, 0, 0, 0), RefrAt(0xD11, 100, 0, 0, 0), RefrAt(0xD12, 0, 0, 0, 0.5f), RefrAt(0xD13, 0, 0, 0, 0, 0x800),
                       RefrAt(0xD14, 0, 0, 0, 0, 0x20), RefrAt(0xD15, 0, 0, -30000, 0), RefrAt(0xD16, 0.001f, 0, 0, 0)});
    return Join({Tes4Full(0, author, desc, {"Skyrim.esm", "Update.esm", "ModA.esm", "ModB.esm"}), Top("MISC", misc),
                 Top("NPC_", Join({NpcFlags(0xA00, 3), NpcFlags(0xA01, 7)})),
                 Top("FSTS", Join({Fsts(0xB00, {1, 2, 0, 0, 0}), Fsts(0xB01, {1, 2, 7, 0, 0})})),
                 Top("LVLI", profile_tests::LvliRec(0xC00, "Loot", {profile_tests::Lvlo(1, 0x800, 1), profile_tests::Lvlo(1, 0x801, 1), profile_tests::Lvlo(1, 0x802, 1)})),
                 RefsCell(0xD00, refs)});
}

const RecordRow* RowOf(const PluginResult& r, const char* key) {
    for (const auto& x : r.rows)
        if (x.formKey == key) return &x;
    return nullptr;
}
const FieldRow* FieldOf(const RecordRow* r, const char* field) {
    if (!r) return nullptr;
    for (const auto& f : r->fields)
        if (f.field == field) return &f;
    return nullptr;
}
bool Is(const PluginResult& r, const char* key, const char* field, const char* cls) {
    const FieldRow* f = FieldOf(RowOf(r, key), field);
    if (!f || f->cls != cls) {
        printf("  %s %s: expected %s, got %s\n", key, field, cls, f ? f->cls.c_str() : "(no row)");
        return false;
    }
    return true;
}
std::string ClassOf(const PluginResult& r, const char* key) {
    const RecordRow* x = RowOf(r, key);
    return x ? x->recordClass : "(no row)";
}

Options ScanOptions(const std::filesystem::path& data) {
    Options o;
    o.dataDirs = {data.wstring()};
    return o;
}

void TestDecisionFields() {
    auto dir = TestTemp() / L"decisions_data";
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir);
    WriteBytes(dir / L"Skyrim.esm", SkyrimBytes());
    WriteBytes(dir / L"Update.esm", UpdateBytes());
    WriteBytes(dir / L"ModA.esm", ModABytes());
    WriteBytes(dir / L"ModB.esm", ModBBytes());
    WriteBytes(dir / L"Patch.esp", PatchBytes());
    Scanner sc(g_catalog, ScanOptions(dir));
    PluginResult r;
    std::string err;
    CHECK(sc.Run((dir / L"Patch.esp").wstring(), &r, &err));
    CHECK(r.status == "ok" && r.modMasters == 2 && r.masters.size() == 4 && r.masters[0].bethesda && !r.masters[2].bethesda && !r.descTags);
    CHECK(r.patchLike && r.ownerMods == 2);
    CHECK(sc.TakeAmbiguous().empty());

    // Scalars.
    CHECK(Is(r, "skyrim.esm:000800", "DATA.value", "kept_winner"));
    {
        const FieldRow* f = FieldOf(RowOf(r, "skyrim.esm:000800"), "DATA.value");
        CHECK(f && f->conflict && f->nDistinct == 3 && f->source == "ModB.esm" && f->rWinner && f->rLastChange && f->rMerge && !f->rBase);
        CHECK(f && f->patch == "3" && f->winner == "3" && f->vanilla && *f->vanilla == "1" && f->defining && *f->defining == "1");
        CHECK(f && f->valueLen == 1 && f->valueHash != 0 && f->mastersJson.find("\"ModB.esm\":\"=winner\"") != std::string::npos);
    }
    CHECK(Is(r, "skyrim.esm:000801", "DATA.value", "took_master"));
    {
        const FieldRow* f = FieldOf(RowOf(r, "skyrim.esm:000801"), "DATA.value");
        CHECK(f && f->source == "ModA.esm" && !f->rWinner && !f->rLastChange && !f->rMerge && !f->rBase);
    }
    CHECK(Is(r, "skyrim.esm:000802", "DATA.value", "reverted_vanilla"));
    {
        const FieldRow* f = FieldOf(RowOf(r, "skyrim.esm:000802"), "DATA.value");
        CHECK(f && f->source == "Skyrim.esm" && f->rBase && !f->rWinner && !f->rLastChange);
    }
    CHECK(Is(r, "skyrim.esm:000803", "DATA.value", "new_value"));
    {
        const FieldRow* f = FieldOf(RowOf(r, "skyrim.esm:000803"), "DATA.value");
        CHECK(f && !f->rWinner && !f->rLastChange && !f->rMerge && !f->rBase && f->source.empty());
    }
    CHECK(Is(r, "skyrim.esm:000804", "FULL", "added"));
    CHECK(Is(r, "skyrim.esm:000805", "FULL", "removed"));
    CHECK(Is(r, "skyrim.esm:000806", "DATA.value", "took_bethesda"));
    {
        const FieldRow* f = FieldOf(RowOf(r, "skyrim.esm:000806"), "DATA.value");
        CHECK(f && f->source == "Skyrim.esm" && f->vanilla && *f->vanilla == "2" && f->defining && *f->defining == "1");
        const RecordRow* x = RowOf(r, "skyrim.esm:000806");
        CHECK(x && x->nCopies == 3 && x->winner == "ModA.esm" && x->defining == "Skyrim.esm" && x->copiesJson == R"(["Skyrim.esm","Update.esm","ModA.esm"])");
    }
    // Mod-owned records: kept_defining, and a negative (the winner kept).
    CHECK(Is(r, "moda.esm:000800", "DATA.value", "kept_defining"));
    {
        const RecordRow* x = RowOf(r, "moda.esm:000800");
        const FieldRow* f = FieldOf(x, "DATA.value");
        CHECK(x && x->nCopies == 2 && x->winner == "ModB.esm" && x->defining == "ModA.esm" && f && f->source == "ModA.esm" && !f->vanilla.has_value() && f->defining &&
              f->rBase && !f->rWinner);
    }
    CHECK(Is(r, "moda.esm:000801", "DATA.value", "kept_winner"));

    // Lists.
    CHECK(Is(r, "skyrim.esm:000807", "KWDA", "merged_union"));
    {
        const FieldRow* f = FieldOf(RowOf(r, "skyrim.esm:000807"), "KWDA");
        CHECK(f && f->rMerge && !f->rLastChange && !f->rWinner && f->source == "ModA.esm+ModB.esm");
        CHECK(f && f->detailJson.find("\"ModA.esm\":1") != std::string::npos && f->detailJson.find("\"base\":1") != std::string::npos);
    }
    CHECK(Is(r, "skyrim.esm:000808", "KWDA", "merged_partial"));
    CHECK(Is(r, "skyrim.esm:000809", "KWDA", "removed_entries"));
    CHECK(Is(r, "skyrim.esm:00080a", "KWDA", "new_entries"));
    CHECK(Is(r, "skyrim.esm:00080b", "KWDA", "merged_plus_new"));
    CHECK(Is(r, "skyrim.esm:00080c", "KWDA", "kept_winner"));
    {
        const FieldRow* f = FieldOf(RowOf(r, "skyrim.esm:00080c"), "KWDA");
        CHECK(f && f->rWinner && !f->rMerge && f->conflict);
    }
    CHECK(Is(r, "skyrim.esm:000c00", "LVLO", "merged_union"));
    CHECK(FieldOf(RowOf(r, "skyrim.esm:000c00"), "LVLO") && FieldOf(RowOf(r, "skyrim.esm:000c00"), "LVLO")->rMerge);
    CHECK(Is(r, "skyrim.esm:000c00", "LLCT", "new_value"));

    // Elements and flags.
    CHECK(Is(r, "skyrim.esm:000b00", "XCNT", "elementwise_merge"));
    {
        const FieldRow* f = FieldOf(RowOf(r, "skyrim.esm:000b00"), "XCNT");
        CHECK(f && f->detailJson == R"({"ModA.esm":1,"ModB.esm":1,"base":3})" && f->source == "ModA.esm+ModB.esm" && !f->rMerge && !f->rLastChange);
    }
    CHECK(Is(r, "skyrim.esm:000b01", "XCNT", "new_value"));
    CHECK(Is(r, "skyrim.esm:000a00", "ACBS.flags", "flag_merge"));
    {
        const FieldRow* f = FieldOf(RowOf(r, "skyrim.esm:000a00"), "ACBS.flags");
        CHECK(f && f->rMerge && !f->rLastChange && f->detailJson == R"({"ModA.esm":1,"ModB.esm":1})");
    }
    CHECK(Is(r, "skyrim.esm:000a01", "ACBS.flags", "new_value"));
    CHECK(FieldOf(RowOf(r, "skyrim.esm:000a01"), "ACBS.flags") && !FieldOf(RowOf(r, "skyrim.esm:000a01"), "ACBS.flags")->rMerge);

    // Record classes.
    CHECK(ClassOf(r, "skyrim.esm:00080d") == "identical_winner" && RowOf(r, "skyrim.esm:00080d")->fields.empty());
    CHECK(ClassOf(r, "skyrim.esm:00080e") == "forward_master");
    CHECK(ClassOf(r, "skyrim.esm:00080f") == "mixed");
    CHECK(ClassOf(r, "skyrim.esm:000803") == "own_edit");
    CHECK(ClassOf(r, "skyrim.esm:000811") == "partial");
    CHECK(Is(r, "skyrim.esm:00080f", "FULL", "took_master") && Is(r, "skyrim.esm:00080f", "DATA.value", "kept_winner"));
    CHECK(RowOf(r, "skyrim.esm:00080e")->sourcesJson.find("ModA.esm") != std::string::npos);
    CHECK(RowOf(r, "skyrim.esm:000803")->sourcesJson == R"x({"(own)":1})x");
    CHECK(RowOf(r, "skyrim.esm:000801")->nFields == 1 && RowOf(r, "skyrim.esm:000800")->nConflict == 1 && RowOf(r, "skyrim.esm:000800")->nSame >= 2);

    // Placed references.
    CHECK(ClassOf(r, "skyrim.esm:000d10") == "identical_winner");
    CHECK(ClassOf(r, "skyrim.esm:000d11") == "moved" && RowOf(r, "skyrim.esm:000d11")->posDelta && *RowOf(r, "skyrim.esm:000d11")->posDelta > 99.0);
    CHECK(ClassOf(r, "skyrim.esm:000d12") == "moved" && RowOf(r, "skyrim.esm:000d12")->rotDelta && *RowOf(r, "skyrim.esm:000d12")->rotDelta > 0.4);
    CHECK(ClassOf(r, "skyrim.esm:000d13") == "disabled");
    CHECK(ClassOf(r, "skyrim.esm:000d14") == "deleted" && RowOf(r, "skyrim.esm:000d14")->fields.empty());
    CHECK(ClassOf(r, "skyrim.esm:000d15") == "disabled");
    CHECK(ClassOf(r, "skyrim.esm:000d16") == "own_edit" && RowOf(r, "skyrim.esm:000d16")->posDelta && *RowOf(r, "skyrim.esm:000d16")->posDelta < 0.01);  // too small to be a move
    CHECK(RowOf(r, "skyrim.esm:000d10")->posDelta && *RowOf(r, "skyrim.esm:000d10")->posDelta == 0.0);
    CHECK(RowOf(r, "skyrim.esm:000800")->posDelta == std::nullopt);  // not a reference
    CHECK(Is(r, "skyrim.esm:000d13", "<flags>", "new_value"));

    // The values are cut at maxValueBytes, with the whole text's length and hash.
    Options small = ScanOptions(dir);
    small.maxValueBytes = 16;
    Scanner cut(g_catalog, small);
    PluginResult rc;
    CHECK(cut.Run((dir / L"Patch.esp").wstring(), &rc, &err));
    {
        const FieldRow* f = FieldOf(RowOf(rc, "skyrim.esm:00080b"), "KWDA");
        const FieldRow* g = FieldOf(RowOf(r, "skyrim.esm:00080b"), "KWDA");
        CHECK(f && g && f->patch.size() == 19 && f->patch.substr(16) == "..." && f->valueLen == g->patch.size() && f->valueHash == g->valueHash && f->valueLen > 16);
    }
    CHECK(sc.Run((dir / L"Missing.esp").wstring(), &r, &err) == false && r.status == "error" && !err.empty());
}

void TestDecisionLoadOrder() {
    auto dir = TestTemp() / L"decisions_data";
    Options o = ScanOptions(dir);
    o.loadOrder = {"Skyrim.esm", "Update.esm", "ModB.esm", "ModA.esm", "Patch.esp"};
    Scanner sc(g_catalog, o);
    PluginResult r;
    std::string err;
    CHECK(sc.Run((dir / L"Patch.esp").wstring(), &r, &err));
    // ModA now loads after ModB: the winner is ModA, and the patch's 3 is ModB's.
    CHECK(Is(r, "skyrim.esm:000800", "DATA.value", "took_master"));
    const RecordRow* x = RowOf(r, "skyrim.esm:000800");
    CHECK(x && x->winner == "ModA.esm" && x->copiesJson == R"(["Skyrim.esm","ModB.esm","ModA.esm"])");
    const FieldRow* f = FieldOf(x, "DATA.value");
    CHECK(f && f->source == "ModB.esm" && !f->rWinner && f->rLastChange == false);
    // The master list's order without a load order.
    Scanner plain(g_catalog, ScanOptions(dir));
    PluginResult q;
    CHECK(plain.Run((dir / L"Patch.esp").wstring(), &q, &err));
    CHECK(Is(q, "skyrim.esm:000800", "DATA.value", "kept_winner") && RowOf(q, "skyrim.esm:000800")->winner == "ModB.esm");
}

void TestDecisionBaseUnknown() {
    auto dir = TestTemp() / L"decisions_data";
    // Patch2: a fifth master that is not on disk.
    Bytes misc = Join({Misc(0x800, "N", 3), Misc(0x03000800, "N", 1), Misc(0x801, "N", 2)});
    WriteBytes(dir / L"Patch2.esp", Join({Tes4Full(0, nullptr, nullptr, {"Skyrim.esm", "ModA.esm", "ModB.esm", "Gone.esm"}), Top("MISC", misc)}));
    Scanner sc(g_catalog, ScanOptions(dir));
    PluginResult r;
    std::string err;
    CHECK(sc.Run((dir / L"Patch2.esp").wstring(), &r, &err));
    CHECK(r.status == "ok" && r.masters.size() == 4 && !r.masters[3].found);
    // Gone.esm loads last (master list order) and may have supplied the record: nothing is decided.
    const RecordRow* a = RowOf(r, "skyrim.esm:000800");
    CHECK(a && a->status == "base_unknown_missing" && a->fields.empty() && a->recordClass.empty());
    // The owner of this one is missing.
    const RecordRow* b = RowOf(r, "gone.esm:000800");
    CHECK(b && b->status == "unresolved_owner");
    // The load order puts Gone.esm first: it cannot hide a later copy.
    Options o = ScanOptions(dir);
    o.loadOrder = {"Gone.esm", "Skyrim.esm", "ModA.esm", "ModB.esm"};
    Scanner first(g_catalog, o);
    PluginResult q;
    CHECK(first.Run((dir / L"Patch2.esp").wstring(), &q, &err));
    CHECK(RowOf(q, "skyrim.esm:000800") && RowOf(q, "skyrim.esm:000800")->status == "ok" && Is(q, "skyrim.esm:000800", "DATA.value", "kept_winner"));
    // An injected record: the owner has no such record and no other master does.
    Bytes inj = Join({Tes4Full(0, nullptr, nullptr, {"Skyrim.esm", "ModA.esm"}), Top("MISC", Misc(0x999, "N", 1))});
    WriteBytes(dir / L"Inj.esp", inj);
    PluginResult ri;
    Options all = ScanOptions(dir);
    all.all = true;
    Scanner sa(g_catalog, all);
    CHECK(sa.Run((dir / L"Inj.esp").wstring(), &ri, &err) && RowOf(ri, "skyrim.esm:000999") && RowOf(ri, "skyrim.esm:000999")->status == "injected");

    // Two different files of one master name: the plugin's own folder wins and the record is not decided.
    auto own = TestTemp() / L"decisions_own";
    std::error_code ec;
    std::filesystem::remove_all(own, ec);
    std::filesystem::create_directories(own);
    WriteBytes(own / L"ModA.esm", Join({Tes4Full(1, nullptr, nullptr, {"Skyrim.esm"}), Top("MISC", Misc(0x800, "N", 77))}));
    WriteBytes(own / L"Patch3.esp", PatchBytes());
    Scanner amb(g_catalog, ScanOptions(dir));
    PluginResult s;
    CHECK(amb.Run((own / L"Patch3.esp").wstring(), &s, &err));
    CHECK(!amb.TakeAmbiguous().empty());
    CHECK(RowOf(s, "skyrim.esm:000800") && RowOf(s, "skyrim.esm:000800")->status == "base_unknown_ambiguous");
    CHECK(RowOf(s, "skyrim.esm:00080d")->status == "ok" || RowOf(s, "skyrim.esm:00080d")->status == "base_unknown_ambiguous");
    CHECK(!s.masters[2].note.empty() && s.masters[2].found);
}

void TestDecisionSkipRules() {
    auto dir = TestTemp() / L"decisions_data";
    std::string err;
    // A Bethesda name, a Bashed Patch by author: skipped. A description with tags: scanned.
    WriteBytes(dir / L"Dawnguard.esm", PatchBytes());
    WriteBytes(dir / L"Bashed Patch, 0.esp", PatchBytes("BASHED PATCH"));
    WriteBytes(dir / L"Tagged.esp", PatchBytes("someone", "{{BASH:Names,Stats}}"));
    WriteBytes(dir / L"Named.esp", PatchBytes("someone", "Bashed Patch in name only"));
    Scanner sc(g_catalog, ScanOptions(dir));
    PluginResult r;
    CHECK(sc.Run((dir / L"Dawnguard.esm").wstring(), &r, &err) && r.status == "skipped" && r.reason == "bethesda plugin" && r.rows.empty());
    CHECK(sc.Run((dir / L"Bashed Patch, 0.esp").wstring(), &r, &err) && r.status == "skipped" && r.reason == "bashed patch" && r.rows.empty());
    CHECK(sc.Run((dir / L"Tagged.esp").wstring(), &r, &err) && r.status == "ok" && r.descTags && !r.rows.empty());
    CHECK(Is(r, "skyrim.esm:000801", "DATA.value", "took_master"));
    CHECK(sc.Run((dir / L"Named.esp").wstring(), &r, &err) && r.status == "ok" && !r.descTags);
    // A plugin with fewer than two mod masters is not a subject, unless --all.
    WriteBytes(dir / L"Small.esp", Join({Tes4Full(0, nullptr, nullptr, {"Skyrim.esm", "ModA.esm"}), Top("MISC", Misc(0x801, "N", 5))}));
    CHECK(sc.Run((dir / L"Small.esp").wstring(), &r, &err) && r.status == "not_subject" && r.rows.empty() && r.modMasters == 1);
    Options all = ScanOptions(dir);
    all.all = true;
    Scanner sa(g_catalog, all);
    CHECK(sa.Run((dir / L"Small.esp").wstring(), &r, &err) && r.status == "ok" && r.rows.size() == 1 && !r.patchLike);
    CHECK(Is(r, "skyrim.esm:000801", "DATA.value", "new_value"));
    CHECK(sa.Run((dir / L"Dawnguard.esm").wstring(), &r, &err) && r.status == "skipped");  // --all does not scan Bethesda plugins
}

void TestDecisionBd() {
    auto dir = TestTemp() / L"decisions_data";
    auto out = TestTemp() / L"decisions_out";
    std::error_code ec;
    std::filesystem::remove_all(out, ec);
    std::filesystem::create_directories(out);
    RunOptions ro;
    ro.scan = ScanOptions(dir);
    ro.db = (out / L"d.db").wstring();
    ro.slice = "test";
    ro.threads = 2;
    ro.commandLine = "test";
    const std::vector<std::wstring> files = {(dir / L"Patch.esp").wstring(), (dir / L"Patch2.esp").wstring(), (dir / L"Dawnguard.esm").wstring(),
                                             (dir / L"Small.esp").wstring(), (dir / L"Patch.esp").wstring() /* twice: once */, (dir / L"Tagged.esp").wstring()};
    RunResult rr;
    CHECK(RunScan(g_catalog, ro, files, &rr));
    CHECK(rr.scanned == 3 && rr.skipped == 1 && rr.notSubject == 1 && rr.failed == 0 && rr.fields > 50);
    // The scan itself, for the numbers.
    Scanner sc(g_catalog, ScanOptions(dir));
    PluginResult p;
    std::string err;
    CHECK(sc.Run((dir / L"Patch.esp").wstring(), &p, &err));
    size_t fields = 0;
    for (const auto& x : p.rows) fields += x.fields.size();
    sqlite3* db = nullptr;
    CHECK(sqlite3_open16(ro.db.c_str(), &db) == SQLITE_OK);
    auto one = [&](const char* sql) {
        sqlite3_stmt* s = nullptr;
        long long v = -1;
        if (sqlite3_prepare_v2(db, sql, -1, &s, nullptr) == SQLITE_OK && sqlite3_step(s) == SQLITE_ROW) v = sqlite3_column_int64(s, 0);
        sqlite3_finalize(s);
        return v;
    };
    CHECK(one("SELECT count(*) FROM plugins") == 5);
    CHECK(one("SELECT count(*) FROM plugins WHERE status='skipped' AND name='Dawnguard.esm'") == 1);
    CHECK(one("SELECT count(*) FROM plugins WHERE name='Tagged.esp' AND desc_tags=1 AND slice='test'") == 1);
    CHECK(one("SELECT patch_like FROM plugins WHERE name='Patch.esp'") == 1);
    CHECK(one("SELECT count(*) FROM decisions d JOIN plugins p ON p.id=d.plugin_id WHERE p.name='Patch.esp'") == static_cast<long long>(fields));
    CHECK(one("SELECT count(*) FROM decisions d JOIN records r ON r.id=d.record_id JOIN plugins p ON p.id=r.plugin_id WHERE p.name='Patch.esp' AND d.class='took_master'") >= 2);
    CHECK(one("SELECT count(*) FROM records WHERE status='base_unknown_missing'") == 2);
    CHECK(one("SELECT r_merge FROM decisions WHERE class='merged_union' AND field='KWDA' LIMIT 1") == 1);
    CHECK(one("SELECT count(*) FROM meta WHERE key='command'") == 1);
    CHECK(one("SELECT count(*) FROM decisions WHERE vanilla IS NULL") > 0);
    sqlite3_close(db);
    // An existing database is refused, and added to with append.
    RunResult r2;
    CHECK(!RunScan(g_catalog, ro, files, &r2) && r2.error.find("exists") != std::string::npos);
    ro.append = true;
    CHECK(RunScan(g_catalog, ro, {(dir / L"Patch.esp").wstring()}, &r2) && r2.scanned == 1);
    CHECK(sqlite3_open16(ro.db.c_str(), &db) == SQLITE_OK && one("SELECT count(*) FROM plugins WHERE name='Patch.esp'") == 2);
    sqlite3_close(db);
    // The CSV summaries.
    std::string serr;
    CHECK(WriteSummaries(ro.db, (out / L"csv").wstring(), &serr));
    for (const wchar_t* n : {L"class_by_type.csv", L"field_rules.csv", L"rules_by_class.csv", L"plugin_summary.csv"}) CHECK(std::filesystem::exists(out / L"csv" / n));
    {
        std::ifstream f(out / L"csv" / L"field_rules.csv", std::ios::binary);
        std::string t((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        CHECK(t.rfind("type,field,rows,conflict_rows,kept_winner", 0) == 0 && t.find("\r\nMISC,DATA.value,") != std::string::npos && t.find("best_rule") != std::string::npos);
        std::ifstream g(out / L"csv" / L"plugin_summary.csv", std::ios::binary);
        std::string u((std::istreambuf_iterator<char>(g)), std::istreambuf_iterator<char>());
        CHECK(u.find("Patch.esp,test,ok,1,0,") != std::string::npos && u.find("Dawnguard.esm,test,skipped") != std::string::npos);
    }
}

void TestDecisionCli() {
    auto dir = TestTemp() / L"decisions_data";
    auto out = TestTemp() / L"decisions_cli";
    std::error_code ec;
    std::filesystem::remove_all(out, ec);
    std::filesystem::create_directories(out);
    const std::wstring base = L"patch-decisions " + Q(dir / L"Patch.esp") + L" --data " + Q(dir);
    const std::string text = RunSkqeedit(base + L" --db " + Q(out / L"c.db") + L" --csv-dir " + Q(out / L"csv") + L" --slice cli --threads 1");
    CHECK(text.find("1 plugin(s) scanned") != std::string::npos);
    CHECK(std::filesystem::exists(out / L"c.db") && std::filesystem::exists(out / L"csv" / L"field_rules.csv"));
    // Refused: no --db, an existing --db, an unknown option, a bad shard.
    CHECK(RunSkqeedit(base).empty());
    CHECK(RunSkqeedit(base + L" --db " + Q(out / L"c.db")).find("scanned") == std::string::npos);
    CHECK(RunSkqeedit(base + L" --db " + Q(out / L"d.db") + L" --bogus").empty() && !std::filesystem::exists(out / L"d.db"));
    CHECK(RunSkqeedit(base + L" --db " + Q(out / L"e.db") + L" --shard 3/2").empty() && !std::filesystem::exists(out / L"e.db"));
    // A shard that holds none of the plugins; --append adds.
    CHECK(RunSkqeedit(base + L" --db " + Q(out / L"c.db") + L" --append --shard 0/1").find("scanned") != std::string::npos);
    // --list.
    WriteText(out / L"list.txt", (dir / L"Patch.esp").string() + "\n");
    CHECK(RunSkqeedit(L"patch-decisions --list " + Q(out / L"list.txt") + L" --data " + Q(dir) + L" --db " + Q(out / L"l.db")).find("1 plugin(s) scanned") != std::string::npos);
    // Nothing is written in a game folder.
    auto game = out / L"game";
    std::filesystem::create_directories(game / L"Data");
    WriteText(game / L"SkyrimSE.exe", "x");
    RunSkqeedit(base + L" --db " + Q(game / L"Data" / L"g.db"));
    CHECK(!std::filesystem::exists(game / L"Data" / L"g.db"));
    const std::string help = RunSkqeedit(L"help");
    CHECK(help.find("skqeedit patch-decisions") != std::string::npos && help.find("--max-value-bytes") != std::string::npos);
}

void RunDecisionTests() {
    TestDecisionFields();
    TestDecisionLoadOrder();
    TestDecisionBaseUnknown();
    TestDecisionSkipRules();
    TestDecisionBd();
    TestDecisionCli();
}

}  // namespace decisions_tests
