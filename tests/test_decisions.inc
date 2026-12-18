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

Bytes RefrXesp(uint32_t id, uint32_t parent, uint8_t flags, uint8_t pad = 0) {
    Bytes name, x;
    U32(&name, 0x800);
    U32(&x, parent);
    x.push_back(flags);
    for (int i = 0; i < 3; ++i) x.push_back(pad);
    return Rec("REFR", 0, id, Join({Sub("NAME", name), Sub("DATA", Bytes(24, 0)), Sub("XESP", x)}));
}

// An NPC with `snam` faction entries and, after them, a number NAM8.
Bytes NpcNam(uint32_t id, int snam, uint32_t nam8) {
    Bytes b = Join({Sub("EDID", Str("NamNpc")), Sub("ACBS", profile_tests::AcbsOf(0, 1))});
    for (int i = 0; i < snam; ++i) {
        Bytes f;
        U32(&f, 0x800 + static_cast<uint32_t>(i));
        f.push_back(0);
        for (int k = 0; k < 3; ++k) f.push_back(0);
        b = Join({b, Sub("SNAM", f)});
    }
    Bytes n;
    U32(&n, nam8);
    return Rec("NPC_", 0, id, Join({b, Sub("NAM8", n)}));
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
                       Misc(0x80E, "N", 1), Misc(0x80F, "n", 1), Misc(0x811, "n", 1), Misc(0x812, "N", 1), Misc(0x815, "N", 1), Kw(0x816, k12),
                       Misc(0x817, "N", 1), Kw(0x818, k12), Kw(0x819, k12), Kw(0x81A, k12)});
    Bytes refs = Join({RefrAt(0xD10, 0, 0, 0, 0), RefrAt(0xD11, 0, 0, 0, 0), RefrAt(0xD12, 0, 0, 0, 0), RefrAt(0xD13, 0, 0, 0, 0), RefrAt(0xD14, 0, 0, 0, 0),
                       RefrAt(0xD15, 0, 0, 0, 0), RefrAt(0xD16, 0, 0, 0, 0), RefrAt(0xD17, 0, 0, 0, 0), RefrAt(0xD18, 0, 0, 0, 0), RefrAt(0xD19, 100000, 0, 0, 0), RefrAt(0xD20, 0, 0, 0, 0)});
    using profile_tests::Lvlo;
    using profile_tests::LvliRec;
    Bytes lvli = Join({LvliRec(0xC00, "Loot", {Lvlo(1, 0x800, 1)}), LvliRec(0xC01, "Loot", {Lvlo(1, 0x800, 1)}), LvliRec(0xC02, "Loot", {Lvlo(1, 0x800, 1)}),
                       LvliRec(0xC03, "Loot", {Lvlo(1, 0x800, 1)}), LvliRec(0xC04, "Loot", {Lvlo(1, 0x800, 1), Lvlo(1, 0x802, 1)})});
    Bytes cont = profile_tests::ContRec(0xE00, "Chest", {profile_tests::Cnto(0x800, 1), profile_tests::Cnto(0x801, 2)});
    return Join({Tes4Full(1, nullptr, nullptr, {}), Top("MISC", misc), Top("NPC_", Join({NpcFlags(0xA00, 0), NpcFlags(0xA01, 0), NpcFlags(0xA02, 0), NpcNam(0xA10, 1, 1)})),
                 Top("FSTS", Join({Fsts(0xB00, {0, 0, 0, 0, 0}), Fsts(0xB01, {0, 0, 0, 0, 0})})), Top("LVLI", lvli), Top("CONT", cont), RefsCell(0xD00, refs)});
}
Bytes UpdateBytes() { return Join({Tes4Full(1, nullptr, nullptr, {"Skyrim.esm"}), Top("MISC", Misc(0x806, "N", 2))}); }
Bytes ModABytes() {
    std::vector<uint32_t> k12{K1, K2}, k123{K1, K2, K3}, k1v{K1}, k21{K2, K1};
    Bytes misc = Join({Misc(0x800, "N", 2), Misc(0x801, "N", 2), Misc(0x802, "N", 2), Misc(0x803, "N", 2), Misc(0x806, "N", 3), Kw(0x807, k12), Kw(0x808, k12),
                       Kw(0x809, k123), Kw(0x80A, k12), Kw(0x80B, k12), Kw(0x80C, k12), Misc(0x80D, "N", 1), Misc(0x80E, "N", 2), Misc(0x80F, "a", 1),
                       Misc(0x811, "n", 2), Misc(0x01000800, "N", 4), Misc(0x01000801, "N", 4), Misc(0x812, "N", 1), Kw(0x816, k1v), Kw(0x818, k21),
                       Misc(0x00000813, "N", 9), Kw(0x819, k1v), Kw(0x81A, k1v)});
    using profile_tests::Lvlo;
    using profile_tests::LvliRec;
    Bytes lvli = Join({LvliRec(0xC00, "Loot", {Lvlo(1, 0x800, 1), Lvlo(1, 0x801, 1)}), LvliRec(0xC01, "Loot", {Lvlo(1, 0x800, 1), Lvlo(1, 0x800, 1)}),
                       LvliRec(0xC02, "Loot", {Lvlo(1, 0x800, 2)}), LvliRec(0xC03, "Loot", {Lvlo(1, 0x800, 1), Lvlo(1, 0x800, 1)})});
    Bytes cont = profile_tests::ContRec(0xE00, "Chest", {profile_tests::Cnto(0x800, 1), profile_tests::Cnto(0x801, 2), profile_tests::Cnto(0x802, 3)});
    return Join({Tes4Full(1, nullptr, nullptr, {"Skyrim.esm"}), Top("MISC", misc), Top("NPC_", Join({NpcFlags(0xA00, 1), NpcFlags(0xA02, 3), NpcNam(0xA10, 2, 2)})),
                 Top("FSTS", Fsts(0xB00, {1, 0, 0, 0, 0})), Top("LVLI", lvli), Top("CONT", cont), RefsCell(0xD00, Join({RefrAt(0xD17, 50, 0, 0, 0), RefrXesp(0xD20, 0x800, 0)}))});
}
Bytes ModBBytes() {
    std::vector<uint32_t> k13{K1, K3}, k123b{K1, K2, K3};
    Bytes misc = Join({Misc(0x800, "N", 3), Misc(0x801, "N", 3), Kw(0x807, k13), Kw(0x808, k13), Kw(0x80B, k13), Kw(0x80C, k13), Misc(0x80E, "N", 3),
                       Misc(0x80F, "n", 3), Misc(0x811, "n", 3), Misc(0x01000800, "N", 5), Misc(0x01000801, "N", 5), Misc(0x02000800, "N", 6), Misc(0x812, "N", 3), Kw(0x816, k13), Kw(0x819, k123b), Kw(0x81A, k123b)});
    using profile_tests::Lvlo;
    using profile_tests::LvliRec;
    Bytes lvli = Join({LvliRec(0xC00, "Loot", {Lvlo(1, 0x800, 1), Lvlo(1, 0x802, 1)}), LvliRec(0xC01, "Loot", {Lvlo(1, 0x800, 1), Lvlo(1, 0x802, 1)}),
                       LvliRec(0xC03, "Loot", {Lvlo(1, 0x800, 1), Lvlo(1, 0x802, 1)})});
    return Join({Tes4Full(1, nullptr, nullptr, {"Skyrim.esm", "ModA.esm"}), Top("MISC", misc), Top("NPC_", Join({NpcFlags(0xA00, 2), NpcFlags(0xA02, 4)})),
                 Top("FSTS", Fsts(0xB00, {0, 2, 0, 0, 0})), Top("LVLI", lvli), RefsCell(0xD00, RefrAt(0xD17, 70, 0, 0, 0))});
}

// Patch.esp over Skyrim, Update, ModA, ModB (so ModA's records are 02xxxxxx here and ModB's 03xxxxxx).
Bytes PatchBytes(const char* author = nullptr, const char* desc = nullptr) {
    std::vector<uint32_t> k123{K1, K2, K3}, k23{K2, K3}, k13{K1, K3}, k124{K1, K2, K4}, k1234{K1, K2, K3, K4}, k21{K2, K1}, k13p{K1, K3}, k134{K1, K3, K4};
    Bytes misc = Join({Misc(0x800, "N", 3), Misc(0x801, "N", 2), Misc(0x802, "N", 1), Misc(0x803, "N", 9), Misc(0x804, "Added", 1), Misc(0x805, nullptr, 1),
                       Misc(0x806, "N", 1), Kw(0x807, k123), Kw(0x808, k23), Kw(0x809, k13), Kw(0x80A, k124), Kw(0x80B, k1234), Kw(0x80C, k13),
                       Misc(0x80D, "N", 1), Misc(0x80E, "N", 2), Misc(0x80F, "a", 3), Misc(0x811, "own", 2), Misc(0x02000800, "N", 4),
                       Misc(0x02000801, "N", 5), Misc(0x03000800, "N", 7), Misc(0x812, "N", 1), Kw(0x816, k123), Misc(0x817, "aaaaaaaaaaaaaa\xC3\xA9", 1),
                       Kw(0x818, k21), Misc(0x813, "N", 10), Kw(0x819, k13p), Kw(0x81A, k134)});
    Bytes refs = Join({RefrAt(0xD10, 0, 0, 0, 0), RefrAt(0xD11, 100, 0, 0, 0), RefrAt(0xD12, 0, 0, 0, 0.5f), RefrAt(0xD13, 0, 0, 0, 0, 0x800),
                       RefrAt(0xD14, 0, 0, 0, 0, 0x20), RefrAt(0xD15, 0, 0, -30000, 0), RefrAt(0xD16, 0.001f, 0, 0, 0), RefrAt(0xD17, 50, 0, 0, 0),
                       RefrAt(0xD18, 0, 0, 0, 6.2831855f), RefrAt(0xD19, 100000.05f, 0, 0, 0), RefrXesp(0xD20, 0x800, 1)});
    using profile_tests::Lvlo;
    using profile_tests::LvliRec;
    Bytes lvli = Join({LvliRec(0xC00, "Loot", {Lvlo(1, 0x800, 1), Lvlo(1, 0x801, 1), Lvlo(1, 0x802, 1)}),
                       LvliRec(0xC01, "Loot", {Lvlo(1, 0x800, 1), Lvlo(1, 0x800, 1), Lvlo(1, 0x802, 1)}), LvliRec(0xC02, "Loot", {Lvlo(1, 0x800, 2)}),
                       LvliRec(0xC03, "Loot", {Lvlo(1, 0x800, 1), Lvlo(1, 0x802, 1), Lvlo(1, 0x802, 1)}),
                       LvliRec(0xC04, "Loot", {Lvlo(1, 0x802, 1), Lvlo(1, 0x800, 1)})});
    Bytes cont = profile_tests::ContRec(0xE00, "Chest", {profile_tests::Cnto(0x802, 3)});
    return Join({Tes4Full(0, author, desc, {"Skyrim.esm", "Update.esm", "ModA.esm", "ModB.esm"}), Top("MISC", misc),
                 Top("NPC_", Join({NpcFlags(0xA00, 3), NpcFlags(0xA01, 7), NpcFlags(0xA02, 1), NpcNam(0xA10, 2, 2)})),
                 Top("FSTS", Join({Fsts(0xB00, {1, 2, 0, 0, 0}), Fsts(0xB01, {1, 2, 7, 0, 0})})), Top("LVLI", lvli), Top("CONT", cont), RefsCell(0xD00, refs)});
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
    CHECK(Is(r, "skyrim.esm:000c00", "LLCT", "count_of_list"));

    // Elements and flags.
    CHECK(Is(r, "skyrim.esm:000b00", "XCNT", "elementwise_merge"));
    {
        const FieldRow* f = FieldOf(RowOf(r, "skyrim.esm:000b00"), "XCNT");
        CHECK(f && f->detailJson == R"({"ModA.esm":1,"ModB.esm":1})" && f->source == "ModA.esm+ModB.esm" && !f->rMerge && !f->rLastChange);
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
    // (a missing master that loads before the last copy may have held a copy too: decided, marked incomplete)
    CHECK(RowOf(q, "skyrim.esm:000800") && RowOf(q, "skyrim.esm:000800")->status == "copies_incomplete" && Is(q, "skyrim.esm:000800", "DATA.value", "kept_winner"));
    CHECK(FieldOf(RowOf(q, "skyrim.esm:000800"), "DATA.value")->incomplete && q.scanned >= 2);
    Options mid = ScanOptions(dir);
    mid.loadOrder = {"Skyrim.esm", "Gone.esm", "ModA.esm", "ModB.esm"};  // between two copies
    Scanner between(g_catalog, mid);
    PluginResult qm;
    CHECK(between.Run((dir / L"Patch2.esp").wstring(), &qm, &err) && RowOf(qm, "skyrim.esm:000800")->status == "copies_incomplete");
    PluginResult qp;
    Scanner whole(g_catalog, ScanOptions(dir));
    CHECK(whole.Run((dir / L"Patch.esp").wstring(), &qp, &err) && RowOf(qp, "skyrim.esm:000800")->status == "ok" && !FieldOf(RowOf(qp, "skyrim.esm:000800"), "DATA.value")->incomplete);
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
    CHECK(skqe::SqliteOpen16(ro.db, &db) == SQLITE_OK);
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
    CHECK(skqe::SqliteOpen16(ro.db, &db) == SQLITE_OK && one("SELECT count(*) FROM plugins WHERE name='Patch.esp'") == 2);
    sqlite3_close(db);
    // The CSV summaries.
    std::string serr;
    CHECK(WriteSummaries(ro.db, (out / L"csv").wstring(), &serr));
    for (const wchar_t* n : {L"class_by_type.csv", L"field_rules.csv", L"rules_by_class.csv", L"plugin_summary.csv"}) CHECK(std::filesystem::exists(out / L"csv" / n));
    {
        std::ifstream f(out / L"csv" / L"field_rules.csv", std::ios::binary);
        std::string t((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        CHECK(t.rfind("type,field,rows,conflict_rows,contested_rows,kept_winner", 0) == 0 && t.find("\r\nMISC,DATA.value,") != std::string::npos && t.find("best_rule") != std::string::npos);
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
    // A --csv-dir that holds a file that is not one of the summary tables is refused before the scan: no database either.
    {
        const auto csv = out / L"csv_foreign";
        std::filesystem::create_directories(csv);
        WriteText(csv / L"plugin_summary.csv", "my own notes\n");
        const std::string said = RunSkqeedit(base + L" --db " + Q(out / L"f.db") + L" --csv-dir " + Q(csv));
        CHECK(said.find("scanned") == std::string::npos && !std::filesystem::exists(out / L"f.db") && !std::filesystem::exists(csv / L"class_by_type.csv"));
        CHECK(RunTool(base + L" --db " + Q(out / L"f.db") + L" --csv-dir " + Q(csv)) == 2 && !std::filesystem::exists(out / L"f.db"));
        // ... and a table of an older version (another header, the same columns) is replaced.
        {
            // the table of a version without its last column
            std::ifstream h(out / L"csv" / L"plugin_summary.csv", std::ios::binary);
            std::string head;
            std::getline(h, head);
            if (!head.empty() && head.back() == '\r') head.pop_back();
            CHECK(head.size() > 7 && head.compare(head.size() - 7, 7, ",not_ok") == 0);
            WriteText(csv / L"plugin_summary.csv", head.substr(0, head.size() - 7) + "\n");
        }
        CHECK(RunSkqeedit(base + L" --db " + Q(out / L"f.db") + L" --csv-dir " + Q(csv) + L" --slice cli --threads 1").find("1 plugin(s) scanned") != std::string::npos);
        std::ifstream g(csv / L"plugin_summary.csv", std::ios::binary);
        std::string first;
        std::getline(g, first);
        CHECK(first.find("scanned_records") != std::string::npos);
    }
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
    CHECK(help.find("skqe-w patch-decisions") != std::string::npos && help.find("--max-value-bytes") != std::string::npos);
}

// The review round: multisets, the base rule, derived counts, unread text, placements, statuses, batches.
void TestDecisionReview() {
    auto dir = TestTemp() / L"decisions_data";
    Scanner sc(g_catalog, ScanOptions(dir));
    PluginResult r;
    std::string err;
    CHECK(sc.Run((dir / L"Patch.esp").wstring(), &r, &err));

    // A copy is a source only when it changed the field from the base: ModA's copy equals the vanilla one, so going back is a revert.
    CHECK(Is(r, "skyrim.esm:000812", "DATA.value", "reverted_vanilla"));
    CHECK(FieldOf(RowOf(r, "skyrim.esm:000812"), "DATA.value")->source == "Skyrim.esm");
    CHECK(ClassOf(r, "skyrim.esm:000812") == "forward_vanilla");
    CHECK(ClassOf(r, "skyrim.esm:00080e") == "forward_master");  // negative: a changed copy forwarded whole is still forward_master
    CHECK(Is(r, "skyrim.esm:000801", "DATA.value", "took_master"));  // negative: ModA changed the field

    // One field at one level: a list of structures is the whole subrecord, never "LVLO.count".
    CHECK(Is(r, "skyrim.esm:000c02", "LVLO", "kept_winner") && !FieldOf(RowOf(r, "skyrim.esm:000c02"), "LVLO.count"));
    CHECK(RowOf(r, "skyrim.esm:000c02")->fields.size() == 1);  // the count LLCT does not differ
    CHECK(FieldOf(RowOf(r, "skyrim.esm:000d11"), "DATA.pos_x") != nullptr);  // negative: a plain structure keeps its members

    // Entries are multisets: duplicates count.
    CHECK(Is(r, "skyrim.esm:000c01", "LVLO", "merged_union"));
    CHECK(FieldOf(RowOf(r, "skyrim.esm:000c01"), "LVLO")->rMerge);
    CHECK(Is(r, "skyrim.esm:000c03", "LVLO", "new_entries"));  // P has the second e2 that no copy has
    CHECK(!FieldOf(RowOf(r, "skyrim.esm:000c03"), "LVLO")->rMerge);
    // The same entries in another order: reordered (a positional list), not an unchanged field.
    CHECK(Is(r, "skyrim.esm:000c04", "LVLO", "reordered"));
    // A set-like list that differs only in order is no row, and is counted as agreeing.
    CHECK(RowOf(r, "skyrim.esm:000818") && RowOf(r, "skyrim.esm:000818")->fields.empty() && RowOf(r, "skyrim.esm:000818")->nSame >= 3);
    CHECK(ClassOf(r, "skyrim.esm:000818") == "identical_winner");

    // A single occurrence of an inventory entry [item, count] is one entry, not an array of its two members.
    CHECK(Is(r, "skyrim.esm:000e00", "CNTO", "removed_entries"));
    {
        const FieldRow* f = FieldOf(RowOf(r, "skyrim.esm:000e00"), "CNTO");
        CHECK(f && f->detailJson.find("\"counts\":{\"ModA.esm\":1,\"removed\":2}") != std::string::npos && f->detailJson.find("000802") != std::string::npos);
    }

    // merged_union keeps only the base entries no copy removed.
    CHECK(Is(r, "skyrim.esm:000816", "KWDA", "merged_partial"));  // P keeps k2, which both copies dropped
    CHECK(Is(r, "skyrim.esm:000807", "KWDA", "merged_union"));    // negative

    // Derived counts are not judged, and do not make a record an own edit.
    CHECK(Is(r, "skyrim.esm:000e00", "COCT", "count_of_list") && Is(r, "skyrim.esm:000c00", "LLCT", "count_of_list"));
    CHECK(Is(r, "skyrim.esm:000800", "DATA.value", "kept_winner"));  // negative: a plain number is judged
    {
        const FieldRow* f = FieldOf(RowOf(r, "skyrim.esm:000c00"), "LLCT");
        CHECK(f && !f->rWinner && !f->rLastChange && !f->rMerge && !f->rBase);
    }
    CHECK(ClassOf(r, "skyrim.esm:000c00") == "mixed");

    // Flags with the base as a supplier: base 000, A 011, B 100, P 001.
    CHECK(Is(r, "skyrim.esm:000a02", "ACBS.flags", "flag_merge"));
    {
        const FieldRow* f = FieldOf(RowOf(r, "skyrim.esm:000a02"), "ACBS.flags");
        CHECK(f && f->detailJson == R"({"ModA.esm":1,"base":2})" && f->source == "ModA.esm+Skyrim.esm");
    }

    // Contested: a copy other than the winner holds an edit the winner does not.
    CHECK(FieldOf(RowOf(r, "skyrim.esm:000800"), "DATA.value")->contested && RowOf(r, "skyrim.esm:000800")->nContested == 1);
    CHECK(!FieldOf(RowOf(r, "skyrim.esm:000802"), "DATA.value")->contested && RowOf(r, "skyrim.esm:000802")->nContested == 0);  // only the winner differs
    CHECK(FieldOf(RowOf(r, "skyrim.esm:000802"), "DATA.value")->conflict);                                                          // conflict is its own question

    // A record the owner lacks and another master has is not decided.
    {
        const RecordRow* x = RowOf(r, "skyrim.esm:000813");
        CHECK(x && x->status == "injected_by_master" && x->fields.empty());
        CHECK(RowOf(r, "skyrim.esm:000800")->status == "ok");  // negative
    }

    // Placed references: a master's own placement, a full turn, float jitter.
    CHECK(ClassOf(r, "skyrim.esm:000d17") == "moved_as_master");
    CHECK(ClassOf(r, "skyrim.esm:000d11") == "moved");  // negative: no copy has this position
    CHECK(ClassOf(r, "skyrim.esm:000d18") == "own_edit" && *RowOf(r, "skyrim.esm:000d18")->rotDelta < 1e-3);  // 2 pi is no rotation
    CHECK(ClassOf(r, "skyrim.esm:000d12") == "moved");                                                       // negative: half a radian is
    CHECK(ClassOf(r, "skyrim.esm:000d19") == "own_edit" && *RowOf(r, "skyrim.esm:000d19")->posDelta > 0.01);  // jitter at 100000 units out

    // A merge of two changed lists beats "a copy holds all of P": base {a,b}, ModA {a}, winner ModB {a,b,c}, P {a,c}.
    CHECK(Is(r, "skyrim.esm:000819", "KWDA", "merged_union"));
    CHECK(FieldOf(RowOf(r, "skyrim.esm:000819"), "KWDA")->rMerge && FieldOf(RowOf(r, "skyrim.esm:000819"), "KWDA")->source == "ModA.esm+ModB.esm");
    CHECK(Is(r, "skyrim.esm:00081a", "KWDA", "merged_plus_new"));  // the same with an entry nobody has
    CHECK(Is(r, "skyrim.esm:000809", "KWDA", "removed_entries"));  // negative: one changed copy only, that copy holds all of P
    CHECK(Is(r, "skyrim.esm:00080a", "KWDA", "new_entries"));

    // Only the copies from the base on are edits: Skyrim 1, Update 2 (vanilla), ModA 3 is not contested; the copies disagree all the same.
    {
        const FieldRow* f = FieldOf(RowOf(r, "skyrim.esm:000806"), "DATA.value");
        CHECK(f && !f->contested && f->conflict && f->nDistinct == 2);
        CHECK(FieldOf(RowOf(r, "skyrim.esm:000800"), "DATA.value")->nDistinct == 3);  // negative: all three are after the base
    }

    // One structure at one level: XESP is absent in one copy and differs in a member in another.
    {
        const RecordRow* x = RowOf(r, "skyrim.esm:000d20");
        CHECK(x && x->fields.size() == 1 && x->fields[0].field == "XESP");
        CHECK(!FieldOf(x, "XESP.flags") && !FieldOf(x, "XESP.parent_ref"));
        CHECK(FieldOf(RowOf(r, "skyrim.esm:000d11"), "DATA.pos_x") != nullptr);  // negative: where every copy has it the members stay
    }

    // A number that merely sits near a list is no count: NAM8 follows the faction list, it does not precede it.
    CHECK(Is(r, "skyrim.esm:000a10", "NAM8", "kept_winner") && Is(r, "skyrim.esm:000a10", "SNAM", "kept_winner"));
    CHECK(Is(r, "skyrim.esm:000e00", "COCT", "count_of_list"));  // negative: a known count is one

    // Values are cut between characters.
    Options small = ScanOptions(dir);
    small.maxValueBytes = 16;
    Scanner cut(g_catalog, small);
    PluginResult rc;
    CHECK(cut.Run((dir / L"Patch.esp").wstring(), &rc, &err));
    {
        const FieldRow* f = FieldOf(RowOf(rc, "skyrim.esm:000817"), "FULL");
        CHECK(f && f->patch == "\"aaaaaaaaaaaaaa..." && f->valueLen == 18);
    }
    CHECK(FieldOf(RowOf(r, "skyrim.esm:000817"), "FULL")->patch == "\"aaaaaaaaaaaaaa\xC3\xA9\"");  // negative: not cut when it fits
}

void TestDecisionUnknownText() {
    auto dir = TestTemp() / L"decisions_data";
    Bytes data;
    U32(&data, 1);
    data = Join({data, F32(1.0f)});
    Bytes five;
    U32(&five, 5);
    WriteBytes(dir / L"ModLoc.esm", Join({Tes4Full(0x81, nullptr, nullptr, {"Skyrim.esm"}),
                                          Top("MISC", Rec("MISC", 0, 0x815, Join({Sub("EDID", Str("E815")), Sub("FULL", five), Sub("DATA", data)})))}));
    WriteBytes(dir / L"Patch4.esp", Join({Tes4Full(0, nullptr, nullptr, {"Skyrim.esm", "ModLoc.esm", "ModB.esm"}), Top("MISC", Misc(0x815, "Z", 1))}));
    Scanner sc(g_catalog, ScanOptions(dir));
    PluginResult r;
    std::string err;
    CHECK(sc.Run((dir / L"Patch4.esp").wstring(), &r, &err));
    // A localized string whose text could not be read is not judged: not kept_winner, not new_value.
    CHECK(Is(r, "skyrim.esm:000815", "FULL", "unknown_text"));
    const FieldRow* f = FieldOf(RowOf(r, "skyrim.esm:000815"), "FULL");
    CHECK(f && !f->rWinner && !f->rLastChange && !f->rMerge && !f->rBase && f->source.empty());
    // negative: the same record with readable text is judged.
    WriteBytes(dir / L"Patch5.esp", Join({Tes4Full(0, nullptr, nullptr, {"Skyrim.esm", "ModA.esm", "ModB.esm"}), Top("MISC", Misc(0x803, "Z", 9))}));
    PluginResult q;
    CHECK(sc.Run((dir / L"Patch5.esp").wstring(), &q, &err) && Is(q, "skyrim.esm:000803", "FULL", "new_value"));
}

void TestDecisionUnusedField() {
    // Every copy has the reference's XESP; the patch changes only its padding (as a resave can leave it): that row is not judged.
    auto dir = TestTemp() / L"decisions_unused";
    std::filesystem::create_directories(dir);
    WriteBytes(dir / L"Skyrim.esm", Join({Tes4Full(1, nullptr, nullptr, {}), RefsCell(0xD00, RefrXesp(0xD20, 0x800, 0))}));
    WriteBytes(dir / L"ModA.esm", Join({Tes4Full(1, nullptr, nullptr, {"Skyrim.esm"}), RefsCell(0xD00, RefrXesp(0xD20, 0x801, 0))}));
    WriteBytes(dir / L"ModB.esm", Join({Tes4Full(1, nullptr, nullptr, {"Skyrim.esm"}), RefsCell(0xD00, RefrXesp(0xD20, 0x800, 1))}));
    auto run = [&](const wchar_t* name, const Bytes& refr, PluginResult* r) {
        WriteBytes(dir / name, Join({Tes4Full(0, nullptr, nullptr, {"Skyrim.esm", "ModA.esm", "ModB.esm"}), RefsCell(0xD00, refr)}));
        Scanner sc(g_catalog, ScanOptions(dir));
        std::string err;
        CHECK(sc.Run((dir / name).wstring(), r, &err));
        const RecordRow* rec = RowOf(*r, "skyrim.esm:000d20");
        if (getenv("SKQE_DEC_DEBUG") && rec)
            for (const auto& f : rec->fields) printf("  [%s] %s\n", f.field.c_str(), f.cls.c_str());
        return rec;
    };
    PluginResult r;
    const RecordRow* rec = run(L"PatchU.esp", RefrXesp(0xD20, 0x801, 1, 7), &r);
    CHECK(rec != nullptr);
    int unused = 0, judgedUnused = 0;
    if (rec)
        for (const auto& f : rec->fields) {
            if (f.cls == "unused_field") {
                ++unused;
                CHECK(f.field.find("unused") != std::string::npos && !f.rWinner && !f.rLastChange && !f.rMerge && !f.rBase);
            } else if (f.field.find("unused") != std::string::npos) {
                ++judgedUnused;
            }
        }
    CHECK(unused == 1 && judgedUnused == 0);
    // negative: the parent and flags rows of the same subrecord are judged as usual (the patch merged ModA's parent and ModB's flags).
    CHECK(rec && FieldOf(rec, "XESP.parent_ref") && FieldOf(rec, "XESP.parent_ref")->cls == "took_master");
}

void TestDecisionLoadOrderPlacement() {
    auto dir = TestTemp() / L"decisions_data";
    std::string err;
    // Masters the load order does not name keep their master list place relative to the ones it names.
    Options o = ScanOptions(dir);
    o.loadOrder = {"Skyrim.esm", "ModB.esm"};
    Scanner sc(g_catalog, o);
    PluginResult r;
    CHECK(sc.Run((dir / L"Patch.esp").wstring(), &r, &err));
    CHECK(RowOf(r, "skyrim.esm:000800")->copiesJson == R"(["Skyrim.esm","ModA.esm","ModB.esm"])");  // not ModA first
    CHECK(Is(r, "skyrim.esm:000800", "DATA.value", "kept_winner"));
    // One named before the first named master in the master list stays first; named ones keep their own order.
    Options o2 = ScanOptions(dir);
    o2.loadOrder = {"ModB.esm", "ModA.esm", "Skyrim.esm"};  // the Bethesda master is first all the same
    Scanner sc2(g_catalog, o2);
    PluginResult r2;
    CHECK(sc2.Run((dir / L"Patch.esp").wstring(), &r2, &err));
    CHECK(RowOf(r2, "skyrim.esm:000800")->copiesJson == R"(["Skyrim.esm","ModB.esm","ModA.esm"])");

    // The Creation Club list: a plugin it names counts as a Bethesda plugin.
    WriteText(dir / L"Skyrim.ccc", "ModA.esm\r\n");
    Options oc = ScanOptions(dir);
    oc.cccPath = (dir / L"Skyrim.ccc").wstring();
    Scanner scc(g_catalog, oc);
    PluginResult rc;
    CHECK(scc.Run((dir / L"Patch.esp").wstring(), &rc, &err) && rc.status == "not_subject" && rc.modMasters == 1 && rc.masters[2].bethesda);
    Scanner scn(g_catalog, ScanOptions(dir));
    PluginResult rn;
    CHECK(scn.Run((dir / L"Patch.esp").wstring(), &rn, &err) && rn.status == "ok" && !rn.masters[2].bethesda);  // negative: no list, a mod
    const std::string text = RunSkqeedit(L"patch-decisions " + Q(dir / L"Patch.esp") + L" --data " + Q(dir) + L" --ccc " + Q(dir / L"Skyrim.ccc") + L" --db " +
                                         Q(TestTemp() / L"decisions_ccc.db"));
    CHECK(text.find("1 not subjects") != std::string::npos);
}

void TestDecisionListShapes() {
    using V = std::vector<Value>;
    auto one = [](Value v) { return std::vector<V>{V{std::move(v)}}; };
    const Value pair = Value::List({Value::Str("a.esm:000001"), Value::Int(3)});
    CHECK(!testing::IsListLike(one(pair)));                                                      // a lone [item, count] is one value
    CHECK(testing::IsListLike({V{pair, pair}}));                                                 // listed twice: a list
    CHECK(testing::IsListLike(one(Value::List({Value::Str("a.esm:000001"), Value::Str("b.esm:000002")}))));  // an array of FormIDs
    CHECK(testing::IsListLike(one(Value::List())));                                             // an empty array
    Value m = Value::Map();
    m.Set("x", Value::Int(1));
    CHECK(testing::IsListLike(one(Value::List({m}))));                       // an array of structures
    CHECK(!testing::IsListLike(one(Value::List({Value::Int(1), Value::Int(2)}))));  // numbers are compared position by position
    CHECK(!testing::IsListLike(one(m)));                                       // one structure
    CHECK(!testing::IsListLike(one(Value::List({Value::Str("a.esm:000001"), Value::Str("name")}))));  // a tuple of mixed values
}

void TestDecisionBethesdaFirst() {
    auto dir = TestTemp() / L"decisions_data";
    std::string err;
    // The Creation Club list puts its plugins ahead of the mods whatever the load order says.
    WriteText(dir / L"Skyrim.ccc", "ModA.esm\r\n");
    Options o = ScanOptions(dir);
    o.all = true;
    o.cccPath = (dir / L"Skyrim.ccc").wstring();
    o.loadOrder = {"ModB.esm", "ModA.esm", "Skyrim.esm"};
    Scanner sc(g_catalog, o);
    PluginResult r;
    CHECK(sc.Run((dir / L"Patch.esp").wstring(), &r, &err));
    CHECK(RowOf(r, "skyrim.esm:000800")->copiesJson == R"(["Skyrim.esm","ModA.esm","ModB.esm"])");
    CHECK(RowOf(r, "skyrim.esm:000800")->winner == "ModB.esm");
    // Without the list ModA is a mod and the load order rules it.
    Options o2 = ScanOptions(dir);
    o2.loadOrder = o.loadOrder;
    Scanner sc2(g_catalog, o2);
    PluginResult r2;
    CHECK(sc2.Run((dir / L"Patch.esp").wstring(), &r2, &err));
    CHECK(RowOf(r2, "skyrim.esm:000800")->copiesJson == R"(["Skyrim.esm","ModB.esm","ModA.esm"])");
    // The five base masters keep their own order even when the load order reverses them.
    Options o3 = ScanOptions(dir);
    o3.loadOrder = {"ModA.esm", "Update.esm", "Skyrim.esm"};
    Scanner sc3(g_catalog, o3);
    PluginResult r3;
    CHECK(sc3.Run((dir / L"Patch.esp").wstring(), &r3, &err));
    CHECK(RowOf(r3, "skyrim.esm:000806")->copiesJson == R"(["Skyrim.esm","Update.esm","ModA.esm"])");
}

void TestDecisionFailedPlugin() {
    auto dir = TestTemp() / L"decisions_data";
    auto out = TestTemp() / L"decisions_fail";
    std::error_code ec;
    std::filesystem::remove_all(out, ec);
    std::filesystem::create_directories(out);
    WriteBytes(dir / L"Patch5.esp", Join({Tes4Full(0, nullptr, nullptr, {"Skyrim.esm", "ModA.esm", "ModB.esm"}), Top("MISC", Misc(0x803, "Z", 9))}));
    RunOptions ro;
    ro.scan = ScanOptions(dir);
    ro.scan.batchRecords = 2;
    ro.scan.failAfterRecords = 5;  // Patch.esp breaks after two batches went to the writer; Patch5.esp has one record
    ro.db = (out / L"f.db").wstring();
    ro.threads = 1;
    RunResult rr;
    CHECK(RunScan(g_catalog, ro, {(dir / L"Patch.esp").wstring(), (dir / L"Patch5.esp").wstring()}, &rr));
    CHECK(rr.failed == 1 && rr.scanned == 1 && rr.records == 1 && rr.fields == 2);
    sqlite3* h = nullptr;
    CHECK(skqe::SqliteOpen16(ro.db, &h) == SQLITE_OK);
    auto num = [&](const char* sql) {
        sqlite3_stmt* st = nullptr;
        long long v = -1;
        if (sqlite3_prepare_v2(h, sql, -1, &st, nullptr) == SQLITE_OK && sqlite3_step(st) == SQLITE_ROW) v = sqlite3_column_int64(st, 0);
        sqlite3_finalize(st);
        return v;
    };
    CHECK(num("SELECT count(*) FROM plugins WHERE name='Patch.esp' AND status='error'") == 1);
    CHECK(num("SELECT count(*) FROM records r JOIN plugins p ON p.id=r.plugin_id WHERE p.name='Patch.esp'") == 0);
    CHECK(num("SELECT count(*) FROM decisions d JOIN plugins p ON p.id=d.plugin_id WHERE p.name='Patch.esp'") == 0);
    CHECK(num("SELECT count(*) FROM decisions d JOIN plugins p ON p.id=d.plugin_id WHERE p.name='Patch5.esp'") == 2);  // negative: the good one stays
    sqlite3_close(h);
}

void TestDecisionBatches() {
    auto dir = TestTemp() / L"decisions_data";
    auto out = TestTemp() / L"decisions_batch";
    std::error_code ec;
    std::filesystem::remove_all(out, ec);
    std::filesystem::create_directories(out);
    auto count = [&](const std::wstring& db, const char* sql) {
        sqlite3* h = nullptr;
        long long v = -1;
        if (skqe::SqliteOpen16(db, &h) == SQLITE_OK) {
            sqlite3_stmt* s = nullptr;
            if (sqlite3_prepare_v2(h, sql, -1, &s, nullptr) == SQLITE_OK && sqlite3_step(s) == SQLITE_ROW) v = sqlite3_column_int64(s, 0);
            sqlite3_finalize(s);
        }
        sqlite3_close(h);
        return v;
    };
    RunOptions a;
    a.scan = ScanOptions(dir);
    a.db = (out / L"whole.db").wstring();
    a.threads = 2;
    a.scan.batchRecords = 0;  // no batches: one hand-over per plugin
    RunResult ra;
    CHECK(RunScan(g_catalog, a, {(dir / L"Patch.esp").wstring(), (dir / L"Patch2.esp").wstring()}, &ra));
    RunOptions b = a;
    b.db = (out / L"batched.db").wstring();
    b.scan.batchRecords = 4;  // many small hand-overs, one transaction each
    RunResult rb;
    CHECK(RunScan(g_catalog, b, {(dir / L"Patch.esp").wstring(), (dir / L"Patch2.esp").wstring()}, &rb));
    CHECK(ra.scanned == 2 && rb.scanned == 2);
    CHECK(ra.fields == rb.fields);
    CHECK(ra.records == rb.records);
    CHECK(rb.fields > 20);
    for (const char* sql : {"SELECT count(*) FROM records", "SELECT count(*) FROM decisions", "SELECT count(*) FROM plugins",
                            "SELECT scanned_records FROM plugins WHERE name='Patch.esp'", "SELECT overrides FROM plugins WHERE name='Patch.esp'",
                            "SELECT count(*) FROM decisions WHERE contested=1"})
        CHECK(count(a.db, sql) == count(b.db, sql) && count(a.db, sql) > 0);
    CHECK(count(b.db, "SELECT count(*) FROM plugins WHERE name='Patch.esp'") == 1);  // one plugin row however many batches
    CHECK(count(b.db, "SELECT count(*) FROM sqlite_master WHERE type='index' AND name='decisions_type_field'") == 1);  // built after the inserts
    CHECK(count(b.db, "SELECT count(*) FROM records WHERE status='copies_incomplete'") == 0);
    CHECK(count(b.db, "SELECT count(*) FROM records WHERE n_contested>0") > 0);
    // The CSV: contested columns.
    std::string serr;
    CHECK(WriteSummaries(b.db, (out / L"csv").wstring(), &serr));
    std::ifstream f(out / L"csv" / L"class_by_type.csv", std::ios::binary);
    std::string t((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    CHECK(t.rfind("kind,type,class,count,contested", 0) == 0);
    std::ifstream g(out / L"csv" / L"field_rules.csv", std::ios::binary);
    std::string u((std::istreambuf_iterator<char>(g)), std::istreambuf_iterator<char>());
    CHECK(u.find("count_of_list") == std::string::npos);  // the rule statistics leave derived counts out
    CHECK(t.find("count_of_list") != std::string::npos);  // the class counts show them
}

void RunDecisionTests() {
    TestDecisionFields();
    TestDecisionLoadOrder();
    TestDecisionBaseUnknown();
    TestDecisionSkipRules();
    TestDecisionBd();
    TestDecisionCli();
    TestDecisionReview();
    TestDecisionUnknownText();
    TestDecisionUnusedField();
    TestDecisionLoadOrderPlacement();
    TestDecisionBatches();
    TestDecisionListShapes();
    TestDecisionBethesdaFirst();
    TestDecisionFailedPlugin();
}

}  // namespace decisions_tests
