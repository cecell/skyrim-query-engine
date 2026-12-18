// The mod profile (src/profile.h), the record diff (record_diff.h) and the bash tag rules (bash_tags.h), on hand-built plugins
// and hand-built decoded records.

namespace profile_tests {

using namespace skqe::profile;
namespace bt = skqe::bashtags;
namespace rd = skqe::recdiff;

Bytes F32(float f) {
    Bytes b;
    uint32_t v;
    std::memcpy(&v, &f, 4);
    U32(&b, v);
    return b;
}

Bytes Tes4Of(uint32_t flags, std::initializer_list<const char*> masters) {
    Bytes b = Sub("HEDR", Hedr(1.71f, 0, 0x900));
    for (const char* m : masters) b = Join({b, Sub("MAST", Str(m)), Sub("DATA", Bytes(8, 0))});
    return Rec("TES4", flags, 0, b);
}

Bytes Top(const char* type, const Bytes& records) { return Group(Label(type), 0, records); }

Bytes MiscRec(uint32_t id, const char* edid, const char* full, int32_t value, float weight, uint32_t flags = 0) {
    Bytes data;
    U32(&data, static_cast<uint32_t>(value));
    data = Join({data, F32(weight)});
    if (flags & 0x20) return Rec("MISC", flags, id, Bytes{});
    return Rec("MISC", flags, id, Join({Sub("EDID", Str(edid)), Sub("FULL", Str(full)), Sub("DATA", data)}));
}

Bytes AcbsOf(uint32_t flags, uint16_t level) {
    Bytes b;
    U32(&b, flags);
    for (uint16_t v : {uint16_t(0), uint16_t(0), level, uint16_t(0), uint16_t(0), uint16_t(100), uint16_t(0), uint16_t(0), uint16_t(0), uint16_t(0)}) U16(&b, v);
    return b;
}
Bytes NpcRec(uint32_t id, const char* edid, uint16_t level) {
    return Rec("NPC_", 0, id, Join({Sub("EDID", Str(edid)), Sub("ACBS", AcbsOf(0, level))}));
}

Bytes Lvlo(uint16_t level, uint32_t ref, uint16_t count) {
    Bytes b;
    U16(&b, level);
    U16(&b, 0);
    U32(&b, ref);
    U16(&b, count);
    U16(&b, 0);
    return b;
}
Bytes LvliRec(uint32_t id, const char* edid, std::vector<Bytes> entries) {
    Bytes b = Join({Sub("EDID", Str(edid)), Sub("LVLD", Bytes{0}), Sub("LVLF", Bytes{0}), Sub("LLCT", Bytes{static_cast<uint8_t>(entries.size())})});
    for (const Bytes& e : entries) b = Join({b, Sub("LVLO", e)});
    return Rec("LVLI", 0, id, b);
}

Bytes Cnto(uint32_t item, int32_t count) {
    Bytes b;
    U32(&b, item);
    U32(&b, static_cast<uint32_t>(count));
    return b;
}
Bytes ContRec(uint32_t id, const char* edid, std::vector<Bytes> items) {
    Bytes b = Join({Sub("EDID", Str(edid))});
    for (const Bytes& e : items) b = Join({b, Sub("CNTO", e)});
    b = Join({b, Sub("COCT", Bytes{static_cast<uint8_t>(items.size()), 0, 0, 0})});
    return Rec("CONT", 0, id, b);
}

Bytes KywdRec(uint32_t id, const char* edid) { return Rec("KYWD", 0, id, Join({Sub("EDID", Str(edid)), Sub("CNAM", Bytes{1, 2, 3, 4})})); }

Bytes RefrRec(uint32_t id, uint32_t base) {
    Bytes b;
    U32(&b, base);
    return Rec("REFR", 0, id, Join({Sub("NAME", b), Sub("DATA", Bytes(24, 0))}));
}
Bytes AchrRec(uint32_t id, uint32_t base) {
    Bytes b;
    U32(&b, base);
    return Rec("ACHR", 0, id, Join({Sub("NAME", b), Sub("DATA", Bytes(24, 0))}));
}

// An interior cell with its temporary references.
Bytes IntCell(uint32_t cellId, const char* edid, const Bytes& refs, const Bytes& cellFlags = Bytes{1, 0}) {
    Bytes cell = Rec("CELL", 0, cellId, Join({Sub("EDID", Str(edid)), Sub("DATA", cellFlags)}));
    Bytes kids = refs.empty() ? Bytes{} : Group(cellId, 6, Group(cellId, 9, refs));
    return Group(1, 2, Group(0, 3, Join({cell, kids})));
}

std::filesystem::path g_profDir;

// M1.esm: five MISC / NPC_ / LVLI / CONT / KYWD / an interior cell with a reference.
Bytes M1Bytes() {
    Bytes cellRefs = RefrRec(0x00000810, 0x00000800);
    return Join({Tes4Of(1, {}),
                 Top("MISC", Join({MiscRec(0x800, "Coin", "Gold Coin", 10, 1.0f), MiscRec(0x801, "Gem", "Ruby", 100, 0.5f),
                                   MiscRec(0x806, "Junk", "Junk", 1, 1.0f)})),
                 Top("NPC_", NpcRec(0x802, "Bob", 5)),
                 Top("LVLI", LvliRec(0x803, "Loot", {Lvlo(1, 0x800, 1), Lvlo(1, 0x801, 1)})),
                 Top("CONT", ContRec(0x804, "Chest", {Cnto(0x800, 1), Cnto(0x801, 2)})),
                 Top("KYWD", KywdRec(0x808, "KwOne")),
                 Group(Label("CELL"), 0, IntCell(0x805, "Room", cellRefs))});
}

// M2.esm (master M1.esm): overrides M1's MISC 800 (value 20), adds MISC 01000800.
Bytes M2Bytes() {
    return Join({Tes4Of(1, {"M1.esm"}), Top("MISC", Join({MiscRec(0x00000800, "Coin", "Gold Coin", 20, 1.0f), MiscRec(0x01000800, "M2Thing", "Thing", 5, 1.0f)}))});
}

// P.esp (masters M1.esm, M2.esm), the profile's subject.
Bytes PBytes() {
    Bytes miscs = Join({MiscRec(0x00000800, "Coin", "Gold Coin", 20, 2.0f),   // vs M2's copy: weight only
                        MiscRec(0x00000801, "Gem", "Ruby!", 150, 0.5f),       // name and value
                        MiscRec(0x00000806, "Junk", "Junk", 1, 1.0f, 0x20),   // deleted
                        MiscRec(0x00000999, "Injected", "Injected", 1, 1.0f), // M1 has no 999
                        MiscRec(0x01000800, "M2Thing", "Thing Two", 5, 1.0f), // M2's record, new name
                        MiscRec(0x02000800, "Own", "Own", 1, 1.0f)});
    Bytes cell805 = IntCell(0x00000805, "Room", RefrRec(0x02000810, 0x02000800));
    Bytes cell900 = IntCell(0x02000900, "NewRoom", Join({RefrRec(0x02000901, 0x02000800), AchrRec(0x02000902, 0x00000802)}));
    // A world with one exterior cell holding a reference.
    Bytes ext = Rec("CELL", 0, 0x02000A01, Join({Sub("EDID", Str("ExtCell")), Sub("DATA", Bytes{0, 0})}));
    Bytes extKids = Group(0x02000A01, 6, Group(0x02000A01, 9, RefrRec(0x02000A02, 0x02000800)));
    Bytes wrld = Join({Rec("WRLD", 0, 0x02000A00, Sub("EDID", Str("NewWorld"))), Group(0x02000A00, 1, Group(0, 4, Group(0, 5, Join({ext, extKids}))))});
    return Join({Tes4Of(0, {"M1.esm", "M2.esm"}), Top("MISC", miscs), Top("NPC_", NpcRec(0x00000802, "Bob", 6)),
                 Top("LVLI", LvliRec(0x00000803, "Loot", {Lvlo(1, 0x00000800, 1)})),
                 Top("CONT", ContRec(0x00000804, "Chest", {Cnto(0x00000800, 1), Cnto(0x00000801, 2), Cnto(0x02000800, 1)})),
                 Top("KYWD", KywdRec(0x00000808, "KwOne")),
                 Group(Label("CELL"), 0, Join({cell805, cell900})), Group(Label("WRLD"), 0, wrld)});
}

const TypeRow* TypeOf(const Profile& p, const char* t) {
    for (const auto& r : p.types)
        if (r.type == t) return &r;
    return nullptr;
}
const TagRow* TagOf(const Profile& p, const char* t) {
    for (const auto& r : p.tags)
        if (r.tag == t) return &r;
    return nullptr;
}

bt::Table& RealTable() {
    static bt::Table t;
    static bool loaded = false;
    if (!loaded) {
        std::string err;
        if (!t.LoadFile(g_testDataDir + L"bash_tags.csv", &err)) printf("bash_tags.csv: %s\n", err.c_str());
        loaded = true;
    }
    return t;
}

// A record's decoded subrecords from JSON: {"SIG": [occurrence, ...], ...}.
rd::SigMap SM(const char* json) {
    rd::SigMap m;
    Value v;
    std::string err;
    if (!ParseJson(json, &v, &err)) {
        printf("bad SigMap JSON: %s\n", err.c_str());
        return m;
    }
    for (const auto& e : v.Members()) m[e.first] = e.second.Items();
    return m;
}

// The tags a table of `csv` rows finds for a record of `type`.
std::vector<std::string> Fire(const char* rows, const char* type, const char* over, const char* base) {
    bt::Table t;
    std::string err;
    if (!t.Parse(std::string("tag,record,field,flag_bit,mode\n") + rows, &err)) printf("table: %s\n", err.c_str());
    std::vector<std::string> out;
    bt::Evaluate(t, type, SM(over), SM(base), [&](const bt::Evidence& e) { out.push_back(e.tag + ":" + e.what); });
    return out;
}

void TestBashTagTable() {
    bt::Table t;
    std::string err;
    CHECK(t.Parse("tag,record,field,flag_bit,mode\nA,MISC,FULL,,default\nB,NPC_,ACBS.flags,3,flag_bits\n", &err));
    CHECK(t.rules().size() == 2 && t.tags().size() == 2 && t.RulesFor("MISC") && !t.RulesFor("WEAP"));
    CHECK(!t.Parse("tag,record,field,flag_bit,mode\nA,MISC,FULL,,sideways\n", &err) && err.find("unknown mode") != std::string::npos);
    CHECK(!t.Parse("tag,record,field,flag_bit,mode\nA,MISC,FULL,0,flag_bits\n", &err));
    CHECK(!t.Parse("tag,record,field,flag_bit,mode\nA,MISC,FULL\n", &err));
    CHECK(!t.Parse("tag,record,field,flag_bit,mode\n", &err));

    // The shipped table: 70 tags, every record type and subrecord is one the catalog knows, every mode is used.
    bt::Table& real = RealTable();
    CHECK(real.tags().size() == 70 && real.anyMaster());
    size_t bad = 0, modes[16] = {};
    for (const auto& r : real.rules()) {
        ++modes[static_cast<int>(r.mode)];
        std::vector<std::string> parts;
        for (const auto& a : rd::Split(r.field, '|'))
            for (const auto& b : rd::Split(a, ','))
                for (const auto& c : rd::Split(b, '+')) parts.push_back(c);
        // A block ("A+B") or alternatives ("A|B") need one known subrecord; a plain field needs its own.
        size_t known = 0;
        for (const auto& p : parts)
            if (p[0] == '<' || g_catalog.Find(r.record, p.substr(0, 4))) ++known;
        if (known == 0 || (parts.size() == 1 && known != 1)) {
            ++bad;
            printf("  bash_tags.csv: %s has no %s\n", r.record.c_str(), r.field.c_str());
        }
    }
    CHECK(bad == 0);
    for (bt::Mode m : {bt::Mode::Default, bt::Mode::FlagBits, bt::Mode::ListRelev, bt::Mode::Winner, bt::Mode::EntryAdd, bt::Mode::EntryRemove,
                       bt::Mode::EntryChange, bt::Mode::Delev})
        CHECK(modes[static_cast<int>(m)] > 0);
    // The analyzer table: 59 tags it gives, compared with the winning copy only.
    bt::Table an;
    std::string e;
    CHECK(an.LoadAnalyzerData(&e) && an.analyzerCompat() && !an.anyMaster() && an.tags().size() >= 50);
    size_t cnt = 0, fc = 0;
    for (const auto& r : an.rules()) {
        cnt += r.mode == bt::Mode::ListAdd || r.mode == bt::Mode::ListDelev || r.mode == bt::Mode::ListRelev;
        fc += r.mode == bt::Mode::FlagCount;
    }
    CHECK(cnt > 0 && fc == 2);
}

void TestBashTagModes() {
    // default: differs, added, removed, same, unknown text.
    const char* names = "Names,MISC,FULL,,default\n";
    CHECK(Fire(names, "MISC", R"({"FULL":["B"]})", R"({"FULL":["A"]})") == std::vector<std::string>{"Names:changed"});
    CHECK(Fire(names, "MISC", R"({"FULL":["A"]})", R"({"FULL":["A"]})").empty());
    CHECK(Fire(names, "MISC", R"({"FULL":["A"]})", R"({})") == std::vector<std::string>{"Names:added"});
    CHECK(Fire(names, "MISC", R"({})", R"({"FULL":["A"]})") == std::vector<std::string>{"Names:removed"});
    CHECK(Fire(names, "MISC", R"({})", R"({})").empty());
    CHECK(Fire(names, "MISC", R"({"FULL":["[LSTRING:0x00000042]"]})", R"({"FULL":["A"]})").empty());
    CHECK(Fire(names, "WEAP", R"({"FULL":["B"]})", R"({"FULL":["A"]})").empty());  // another record type
    // A member of a structure; a whole subrecord; a block of subrecords.
    const char* stats = "Stats,MISC,DATA.value,,default\nStats,MISC,DATA,,default\n";
    CHECK(Fire(stats, "MISC", R"({"DATA":[{"value":2,"weight":1.0}]})", R"({"DATA":[{"value":1,"weight":1.0}]})").size() == 2);
    CHECK(Fire(stats, "MISC", R"({"DATA":[{"value":1,"weight":2.0}]})", R"({"DATA":[{"value":1,"weight":1.0}]})") == std::vector<std::string>{"Stats:changed"});
    const char* blk = "Destructible,ACTI,DEST+DSTD,,default\n";
    CHECK(Fire(blk, "ACTI", R"({"DEST":[{"h":1}],"DSTD":[{"a":1},{"a":2}]})", R"({"DEST":[{"h":1}],"DSTD":[{"a":1}]})").size() == 1);
    CHECK(Fire(blk, "ACTI", R"({"DEST":[{"h":1}],"DSTD":[{"a":1}]})", R"({"DEST":[{"h":1}],"DSTD":[{"a":1}]})").empty());
    CHECK(Fire(blk, "ACTI", R"({"EDID":["x"]})", R"({"EDID":["y"]})").empty());  // not part of the block

    // flag_bits: only the listed bit counts (1 = lowest).
    const char* bit3 = "Actors.ACBS,NPC_,ACBS.flags,3,flag_bits\n";
    CHECK(Fire(bit3, "NPC_", R"({"ACBS":[{"flags":4}]})", R"({"ACBS":[{"flags":0}]})") == std::vector<std::string>{"Actors.ACBS:bit 3 changed"});
    CHECK(Fire(bit3, "NPC_", R"({"ACBS":[{"flags":3}]})", R"({"ACBS":[{"flags":0}]})").empty());
    CHECK(Fire(bit3, "NPC_", R"({"ACBS":[{"flags":5}]})", R"({"ACBS":[{"flags":1}]})").size() == 1);
    CHECK(Fire(bit3, "NPC_", R"({"ACBS":[{"flags":4}]})", R"({"ACBS":[{"flags":4}]})").empty());
    CHECK(Fire(bit3, "NPC_", R"({})", R"({"ACBS":[{"flags":4}]})").size() == 1);  // missing counts as zero
    CHECK(Fire(bit3, "NPC_", R"({})", R"({})").empty());

    // list_add: an entry the master's list lacks, or one more instance.
    const char* add = "Invent.Add,CONT,CNTO[0],,list_add\n";
    CHECK(Fire(add, "CONT", R"({"CNTO":[["a:1",1],["b:2",3]]})", R"({"CNTO":[["a:1",1]]})") == std::vector<std::string>{"Invent.Add:added"});
    CHECK(Fire(add, "CONT", R"({"CNTO":[["a:1",1],["a:1",1]]})", R"({"CNTO":[["a:1",1]]})").size() == 1);  // instances counted
    CHECK(Fire(add, "CONT", R"({"CNTO":[["a:1",1]]})", R"({"CNTO":[["a:1",1],["b:2",1]]})").empty());       // only removals: not add
    CHECK(Fire(add, "CONT", R"({"CNTO":[["a:1",5]]})", R"({"CNTO":[["a:1",1]]})").empty());                  // count change of one instance: not add
    CHECK(Fire(add, "CONT", R"({})", R"({})").empty());
    // list of plain values (an outfit).
    const char* outfit = "Outfits.Add,OTFT,INAM,,list_add\nOutfits.Remove,OTFT,INAM,,list_delev\n";
    CHECK(Fire(outfit, "OTFT", R"({"INAM":[["a:1","b:2"]]})", R"({"INAM":[["a:1"]]})") == std::vector<std::string>{"Outfits.Add:added"});
    CHECK(Fire(outfit, "OTFT", R"({"INAM":[["a:1"]]})", R"({"INAM":[["a:1","b:2"]]})") == std::vector<std::string>{"Outfits.Remove:removed"});

    // list_delev: an entry gone, or one instance fewer.
    const char* del = "Delev,LVLI,LVLO.reference,,list_delev\n";
    CHECK(Fire(del, "LVLI", R"({"LVLO":[{"reference":"a:1","count":1}]})", R"({"LVLO":[{"reference":"a:1","count":1},{"reference":"b:2","count":1}]})") ==
          std::vector<std::string>{"Delev:removed"});
    CHECK(Fire(del, "LVLI", R"({"LVLO":[{"reference":"a:1"}]})", R"({"LVLO":[{"reference":"a:1"},{"reference":"a:1"}]})").size() == 1);  // one instance fewer
    CHECK(Fire(del, "LVLI", R"({"LVLO":[{"reference":"a:1"},{"reference":"c:3"}]})", R"({"LVLO":[{"reference":"a:1"}]})").empty());  // an addition is not delev
    CHECK(Fire(del, "LVLI", R"({"LVLO":[{"reference":"a:1"}]})", R"({"LVLO":[{"reference":"a:1"}]})").empty());

    // list_relev: entries in both lists whose (item, level, count) changed.
    const char* rel = "Relev,LVLI,\"LVLO.reference,LVLO.count,LVLO.level\",,list_relev\n";
    CHECK(Fire(rel, "LVLI", R"({"LVLO":[{"reference":"a:1","count":1,"level":5}]})", R"({"LVLO":[{"reference":"a:1","count":1,"level":1}]})") ==
          std::vector<std::string>{"Relev:re-leveled"});
    CHECK(Fire(rel, "LVLI", R"({"LVLO":[{"reference":"a:1","count":2,"level":1}]})", R"({"LVLO":[{"reference":"a:1","count":1,"level":1}]})").size() == 1);
    CHECK(Fire(rel, "LVLI", R"({"LVLO":[{"reference":"a:1","count":1,"level":1},{"reference":"b:2","count":1,"level":1}]})", R"({"LVLO":[{"reference":"a:1","count":1,"level":1}]})").empty());  // an addition
    CHECK(Fire(rel, "LVLI", R"({"LVLO":[]})", R"({"LVLO":[{"reference":"a:1","count":1,"level":1}]})").empty());  // a removal
    CHECK(Fire(rel, "LVLI", R"({"LVLO":[{"reference":"a:1","count":1,"level":1},{"reference":"a:1","count":1,"level":1}]})", R"({"LVLO":[{"reference":"a:1","count":1,"level":1}]})").empty());  // one more instance
    CHECK(Fire(rel, "LVLI", R"({"LVLO":[{"reference":"a:1","count":1,"level":1},{"reference":"a:1","count":1,"level":9}]})",
               R"({"LVLO":[{"reference":"a:1","count":1,"level":1},{"reference":"a:1","count":1,"level":2}]})").size() == 1);  // one instance changed
    // Positional members (an inventory entry is [item, count]).
    const char* inv = "Invent.Change,CONT,\"CNTO[0],CNTO[1]\",,list_relev\n";
    CHECK(Fire(inv, "CONT", R"({"CNTO":[["a:1",15]]})", R"({"CNTO":[["a:1",5]]})") == std::vector<std::string>{"Invent.Change:re-leveled"});
    CHECK(Fire(inv, "CONT", R"({"CNTO":[["a:1",5]]})", R"({"CNTO":[["a:1",5]]})").empty());

    // equivalent: two names of one field.
    const char* eq = "Graphics,ARMA,BODT.first_person_flags|BOD2.first_person_flags,,equivalent\n";
    CHECK(Fire(eq, "ARMA", R"({"BOD2":[{"first_person_flags":4}]})", R"({"BODT":[{"first_person_flags":4}]})").empty());
    CHECK(Fire(eq, "ARMA", R"({"BOD2":[{"first_person_flags":8}]})", R"({"BODT":[{"first_person_flags":4}]})").size() == 1);
    CHECK(Fire(eq, "ARMA", R"({"BODT":[{"first_person_flags":4}]})", R"({"BODT":[{"first_person_flags":4}]})").empty());
    CHECK(Fire(eq, "ARMA", R"({})", R"({"BODT":[{"first_person_flags":4}]})").size() == 1);
    // Without the equivalence the two names are two fields.
    const char* two = "Graphics,ARMA,BODT.first_person_flags,,default\n";
    CHECK(Fire(two, "ARMA", R"({"BOD2":[{"first_person_flags":4}]})", R"({"BODT":[{"first_person_flags":4}]})").size() == 1);
}

void TestChangedFields() {
    using V = std::vector<std::string>;
    auto diff = [](const char* a, const char* b) { return rd::ChangedFields(SM(a), SM(b)); };
    CHECK(diff(R"({"EDID":["a"]})", R"({"EDID":["a"]})").empty());
    CHECK(diff(R"({"EDID":["a"]})", R"({"EDID":["b"]})") == V{"EDID"});
    CHECK(diff(R"({"DATA":[{"value":2,"weight":1.0}]})", R"({"DATA":[{"value":1,"weight":1.0}]})") == V{"DATA.value"});
    CHECK((diff(R"({"DATA":[{"value":2,"weight":3.0}]})", R"({"DATA":[{"value":1,"weight":1.0}]})") == V{"DATA.value", "DATA.weight"}));
    // 1 and 1.0 are one number.
    CHECK(diff(R"({"DATA":[{"value":1.0}]})", R"({"DATA":[{"value":1}]})").empty());
    // A subrecord in one copy only, or listed a different number of times: its signature.
    CHECK(diff(R"({"EDID":["a"],"KWDA":[["k:1"]]})", R"({"EDID":["a"]})") == V{"KWDA"});
    CHECK(diff(R"({"CTDA":[{"x":1},{"x":1}]})", R"({"CTDA":[{"x":1}]})") == V{"CTDA"});
    // A list of scalars: one path; a list of structures: member by member.
    CHECK(diff(R"({"KWDA":[["k:1","k:2"]]})", R"({"KWDA":[["k:1","k:3"]]})") == V{"KWDA"});
    CHECK(diff(R"({"SNAM":[{"f":"a","r":1},{"f":"b","r":2}]})", R"({"SNAM":[{"f":"a","r":1},{"f":"b","r":3}]})") == V{"SNAM.r"});
    // An unread localized string is no change.
    CHECK(diff(R"({"FULL":["[LSTRING:0x00000010]"]})", R"({"FULL":["Name"]})").empty());
    rd::DiffStats st;
    rd::ChangedFields(SM(R"({"FULL":["[LSTRING:0x00000010]"]})"), SM(R"({"FULL":["Name"]})"), &st);
    CHECK(st.unknownText == 1);
    // Pick.
    CHECK(rd::Pick(SM(R"({"CNTO":[["a:1",2],["b:2",3]]})"), "CNTO[1]").size() == 2);
    CHECK(rd::Pick(SM(R"({"AAAA":[1],"BBBB":[2]})"), "AAAA+BBBB").size() == 2);
    CHECK(rd::Pick(SM(R"({"AAAA":[1]})"), "CCCC").empty() && rd::Pick(SM(R"({"AAAA":[1]})"), "C").empty());
}

Options ProfOptions(const std::filesystem::path& data) {
    Options o;
    o.dataDirs = {data.wstring()};
    o.tags = &RealTable();
    o.itm = true;
    return o;
}

void TestProfilePlugin() {
    std::error_code ec;
    g_profDir = TestTemp() / L"profile_data";
    std::filesystem::remove_all(g_profDir, ec);
    std::filesystem::create_directories(g_profDir);
    WriteBytes(g_profDir / L"M1.esm", M1Bytes());
    WriteBytes(g_profDir / L"M2.esm", M2Bytes());
    WriteBytes(g_profDir / L"P.esp", PBytes());
    Profiler prof(g_catalog, ProfOptions(g_profDir));
    Profile p;
    std::string err;
    CHECK(prof.Run((g_profDir / L"P.esp").wstring(), &p, &err));
    CHECK(p.error.empty() && p.masters.size() == 2 && p.mastersMissing == 0 && p.mastersAmbiguous == 0);
    CHECK(p.masters[0].kind == MasterKind::Mod && p.masters[1].kind == MasterKind::Mod && p.masters[0].found);

    // 1: new records and references.
    CHECK(p.records == 18);
    CHECK(p.added == 8 && p.overrides == 10 && p.injected == 1 && p.deleted == 1);
    CHECK(p.newRefs == 4 && p.newRefTypes["REFR"] == 3 && p.newRefTypes["ACHR"] == 1);
    CHECK(p.newRefCells == 3 && p.newRefInteriorCells == 2 && p.newRefWorlds == 1);
    CHECK(p.cells.size() == 3 && p.cells[0].refs["REFR"] + p.cells[0].refs["ACHR"] == 2 && p.cells[0].edid == "NewRoom" && p.cells[0].newCell);
    bool sawOverrideCell = false, sawExterior = false;
    for (const auto& c : p.cells) {
        if (c.edid == "Room") sawOverrideCell = !c.newCell && c.world.empty();
        if (c.edid == "ExtCell") sawExterior = c.newCell && !c.world.empty();
    }
    CHECK(sawOverrideCell && sawExterior);
    // 2: new against override, per type.
    const TypeRow* misc = TypeOf(p, "MISC");
    CHECK(misc && misc->total == 6 && misc->added == 1 && misc->overrides == 5 && misc->deleted == 1 && misc->injected == 1 && misc->resolved == 3);
    const TypeRow* refr = TypeOf(p, "REFR");
    CHECK(refr && refr->added == 3 && refr->overrides == 0);
    // 3: the histogram.
    CHECK(p.topType == "MISC" && !p.dominant50);
    // 4: what the overrides change, against the winning master copy (M2's, not M1's).
    CHECK(misc && misc->changed == 3 && misc->sigs.size() == 3);
    std::map<std::string, uint32_t> sigs;
    for (const auto& s : misc->sigs) sigs[s.signature] = s.count;
    CHECK(sigs["DATA.weight"] == 1 && sigs["DATA.value|FULL"] == 1 && sigs["FULL"] == 1);
    const TypeRow* npc = TypeOf(p, "NPC_");
    CHECK(npc && npc->sigs.size() == 1 && npc->sigs[0].signature == "ACBS.Level" && npc->sigs[0].share == 1.0);
    const TypeRow* lvli = TypeOf(p, "LVLI");
    CHECK(lvli && lvli->sigs.size() == 1 && lvli->sigs[0].signature == "LLCT|LVLO");
    const TypeRow* kywd = TypeOf(p, "KYWD");
    CHECK(kywd && kywd->unchanged == 1 && kywd->changed == 0 && kywd->sigs.size() == 1 && kywd->sigs[0].signature == "(identical)");
    CHECK(p.unchanged == 2 && p.unresolved == 0);  // the KYWD and the cell
    CHECK(p.itmKnown && p.itm == 1);
    // Owners: records of two mods (M2 is only ever overridden once).
    CHECK(p.masters[0].overridden == 7 && p.masters[1].overridden == 1 && p.ownerMods == 2 && p.patchLike);
    // Bash tags.
    auto tag = [&](const char* t) -> uint32_t {
        const TagRow* r = TagOf(p, t);
        return r ? r->records : 0;
    };
    CHECK(tag("Names") == 2 && tag("Stats") == 2 && tag("Actors.ACBS") == 1 && tag("Delev") == 1 && tag("Invent.Add") == 1);
    CHECK(tag("Relev") == 0 && tag("C.Water") == 0 && tag("Invent.Remove") == 0);
    const TagRow* names = TagOf(p, "Names");
    CHECK(names && names->evidence.size() == 2 && names->evidence[0].ev.field == "FULL");
    bool sawRuby = false;
    for (const auto& e : names->evidence) sawRuby = sawRuby || (e.record.find("[MISC]") != std::string::npos && e.ev.newValue == "\"Ruby!\"" && e.ev.oldValue == "\"Ruby\"");
    CHECK(sawRuby);
    CHECK(!p.category.empty() && p.categoryRule == "R03");  // overrides two mods' records, mostly overrides... 10 of 18 are overrides
    // The library call a wrapper makes: tags in first-fired order, in BashTags.csv's layout.
    {
        bt::Table loaded;
        CHECK(loaded.LoadData(&err) && loaded.tags().size() == 70);
        Options to;
        to.dataDirs = {g_profDir.wstring()};
        to.tags = &loaded;
        to.itm = false;
        to.evidencePerTag = 1;
        Profiler lib(g_catalog, to);
        Profile lp;
        CHECK(lib.Run((g_profDir / L"P.esp").wstring(), &lp, &err));
        CHECK(!lp.tags.empty() && lp.tags[0].evidence.size() == 1);
        const std::string row = BashTagsCsvRow(lp);
        CHECK(BashTagsCsvHeader() == "\"Plugin\",\"Bash Tags\"\r\n" && row.rfind("\"P.esp\",\"", 0) == 0 && row.find("Names") != std::string::npos &&
              row.size() > 2 && row.substr(row.size() - 2) == "\r\n");
        Profile none;
        none.name = "x.esp";
        CHECK(BashTagsCsvRow(none).empty());
    }
    // JSON carries the same answers.
    Value j = ToJson(p);
    const Value* recs = j.Find("records");
    CHECK(recs && recs->Find("new") && recs->Find("new")->AsInt() == 8 && j.Find("patch_like") && j.Find("patch_like")->AsBool());

    // Without tags and ITM.
    Options o = ProfOptions(g_profDir);
    o.tags = nullptr;
    o.itm = false;
    Profiler plain(g_catalog, o);
    Profile q;
    CHECK(plain.Run((g_profDir / L"P.esp").wstring(), &q, &err) && q.tags.empty() && !q.itmKnown && q.records == 18);

    // A plugin that cannot be read.
    Profile bad;
    CHECK(!prof.Run((g_profDir / L"missing.esp").wstring(), &bad, &err) && !bad.error.empty());
}

void TestProfileMasters() {
    // A master that is not there: its overrides are unresolved, ITM is not computed.
    std::error_code ec;
    auto dir = TestTemp() / L"profile_missing";
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir);
    WriteBytes(dir / L"P.esp", PBytes());
    WriteBytes(dir / L"M1.esm", M1Bytes());  // M2.esm is missing
    Profiler prof(g_catalog, ProfOptions(dir));
    Profile p;
    std::string err;
    CHECK(prof.Run((dir / L"P.esp").wstring(), &p, &err));
    CHECK(p.mastersMissing == 1 && !p.masters[1].found && !p.itmKnown);
    // The override of M2's record is unresolved; the others may have an M2 copy: see TestProfileBaseUnknown.
    CHECK(p.unresolved == 1 && p.baseUnknown == 8);
    const TypeRow* misc = TypeOf(p, "MISC");
    CHECK(misc && misc->unresolved == 1);

    // Two different files of one name: the plugin's own folder wins, and the ambiguity is reported.
    auto own = TestTemp() / L"profile_own";
    std::filesystem::remove_all(own, ec);
    std::filesystem::create_directories(own);
    WriteBytes(own / L"P.esp", PBytes());
    Bytes other = M1Bytes();
    other.push_back(0);  // not the same file
    WriteBytes(own / L"M1.esm", other);
    Profiler amb(g_catalog, ProfOptions(g_profDir));
    Profile a;
    CHECK(amb.Run((own / L"P.esp").wstring(), &a, &err));
    CHECK(a.mastersAmbiguous == 1 && a.masters[0].note.find("differ") != std::string::npos && a.masters[0].path.find(L"profile_own") != std::wstring::npos);
    CHECK(!amb.TakeAmbiguous().empty() && amb.TakeAmbiguous().empty());
    // The same bytes in two places: not ambiguous.
    auto own2 = TestTemp() / L"profile_own2";
    std::filesystem::remove_all(own2, ec);
    std::filesystem::create_directories(own2);
    WriteBytes(own2 / L"P.esp", PBytes());
    WriteBytes(own2 / L"M1.esm", M1Bytes());
    Profile same;
    CHECK(amb.Run((own2 / L"P.esp").wstring(), &same, &err) && same.mastersAmbiguous == 0);
    // Master kinds: the base masters, the Creation Club list, the rest.
    auto ccc = TestTemp() / L"profile_kinds.ccc";
    WriteText(ccc, "ccTestsse001-Thing.esl\r\n");
    Options o = ProfOptions(g_profDir);
    o.cccPath = ccc.wstring();
    auto kd = TestTemp() / L"profile_kinds";
    std::filesystem::remove_all(kd, ec);
    std::filesystem::create_directories(kd);
    Bytes k = Join({Tes4Of(0, {"Skyrim.esm", "ccTestsse001-Thing.esl", "Other.esp"}), Top("MISC", MiscRec(0x03000800, "K", "K", 1, 1.0f))});
    WriteBytes(kd / L"K.esp", k);
    Profiler kp(g_catalog, o);
    Profile kprof;
    CHECK(kp.Run((kd / L"K.esp").wstring(), &kprof, &err));
    CHECK(kprof.masters.size() == 3 && kprof.masters[0].kind == MasterKind::Bethesda && kprof.masters[1].kind == MasterKind::CreationClub &&
          kprof.masters[2].kind == MasterKind::Mod && kprof.mastersMissing == 3);
    // Without the list a Creation Club name is told by its shape.
    Options o2 = ProfOptions(g_profDir);
    Profiler kp2(g_catalog, o2);
    Profile kprof2;
    CHECK(kp2.Run((kd / L"K.esp").wstring(), &kprof2, &err) && kprof2.masters[1].kind == MasterKind::CreationClub);
}

// The focus flags: M3.esm holds ten MISC records, the plugins override them.
void TestProfileFocus() {
    std::error_code ec;
    auto dir = TestTemp() / L"profile_focus";
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir);
    Bytes recs;
    for (uint32_t i = 0; i < 10; ++i) recs = Join({recs, MiscRec(0x800 + i, ("E" + std::to_string(i)).c_str(), "Name", 10, 1.0f)});
    WriteBytes(dir / L"M3.esm", Join({Tes4Of(1, {}), Top("MISC", recs)}));
    auto over = [&](const char* name, const std::vector<std::tuple<int, const char*, int32_t, float, const char*>>& changes) {
        Bytes r;
        for (const auto& c : changes) {
            const uint32_t id = 0x800 + std::get<0>(c);
            r = Join({r, MiscRec(id, std::get<4>(c), std::get<1>(c), std::get<2>(c), std::get<3>(c))});
        }
        WriteBytes(dir / name, Join({Tes4Of(0, {"M3.esm"}), Top("MISC", r)}));
    };
    // F: nine overrides change the value only, one the name: one signature covers 90 percent.
    std::vector<std::tuple<int, const char*, int32_t, float, const char*>> f;
    for (int i = 0; i < 9; ++i) f.push_back({i, "Name", 11, 1.0f, ("E" + std::to_string(i)).c_str()});
    // (the EDID text must outlive the tuple: build them in a stable store)
    std::vector<std::string> edids;
    for (int i = 0; i < 10; ++i) edids.push_back("E" + std::to_string(i));
    f.clear();
    for (int i = 0; i < 9; ++i) f.push_back({i, "Name", 11, 1.0f, edids[i].c_str()});
    f.push_back({9, "New name", 10, 1.0f, edids[9].c_str()});
    over("F.esp", f);
    // G: four value changes, three name changes, three that change four fields: no signature or few fields cover 75 percent.
    std::vector<std::tuple<int, const char*, int32_t, float, const char*>> g;
    for (int i = 0; i < 4; ++i) g.push_back({i, "Name", 11, 1.0f, edids[i].c_str()});
    for (int i = 4; i < 7; ++i) g.push_back({i, "Other", 10, 1.0f, edids[i].c_str()});
    for (int i = 7; i < 10; ++i) g.push_back({i, "Other", 12, 2.0f, "Renamed"});
    over("G.esp", g);
    Profiler prof(g_catalog, ProfOptions(dir));
    std::string err;
    Profile pf, pg;
    CHECK(prof.Run((dir / L"F.esp").wstring(), &pf, &err) && prof.Run((dir / L"G.esp").wstring(), &pg, &err));
    const TypeRow* tf = TypeOf(pf, "MISC");
    CHECK(tf && tf->changed == 10 && tf->topSignature == "DATA.value" && tf->topShare > 0.89 && tf->topShare < 0.91);
    CHECK(tf && tf->focused75 && tf->focused90 && tf->cover90Sigs == 1 && tf->cover90Fields == 1);
    CHECK(pf.focused75Types.size() == 1 && pf.focused90Types.size() == 1);
    const TypeRow* tg = TypeOf(pg, "MISC");
    CHECK(tg && tg->changed == 10 && tg->topShare < 0.41 && !tg->focused75 && !tg->focused90 && tg->cover75Fields == 4 && tg->cover75Sigs == 3);
    CHECK(pg.focused75Types.empty());
    // The one-type plugins: the histogram flags.
    CHECK(pf.topType == "MISC" && pf.topTypeShare == 1.0 && pf.dominant50 && pf.dominant75 && pf.dominant90);
    CHECK(pf.overrides == 10 && pf.added == 0 && pf.patchLike == false && pf.ownerMods == 1);
    // Fewer than three changed overrides are never focused.
    Bytes one = Join({Tes4Of(0, {"M3.esm"}), Top("MISC", MiscRec(0x800, "E0", "Name", 99, 1.0f))});
    WriteBytes(dir / L"H.esp", one);
    Profile ph;
    CHECK(prof.Run((dir / L"H.esp").wstring(), &ph, &err));
    const TypeRow* th = TypeOf(ph, "MISC");
    CHECK(th && th->changed == 1 && th->topShare == 1.0 && !th->focused75);
}

Profile Shape(uint32_t records, uint32_t added, uint32_t refs, uint32_t owners, const char* topType) {
    Profile p;
    p.records = records;
    p.added = added;
    p.overrides = records - added;
    p.newRefs = refs;
    p.ownerMods = owners;
    p.patchLike = owners >= 2;
    p.topType = topType;
    TypeRow t;
    t.type = topType;
    t.total = records;
    t.added = added;
    t.overrides = records - added;
    p.types.push_back(t);
    return p;
}

void TestCategories() {
    auto cat = [](const Profile& p) {
        std::string c, r;
        Categorize(p, &c, &r);
        return r;
    };
    Profile e;
    e.error = "x";
    CHECK(cat(e) == "R01");
    CHECK(cat(Profile()) == "R02");
    CHECK(cat(Shape(100, 10, 0, 2, "NPC_")) == "R03");           // two mods' records, mostly overrides
    CHECK(cat(Shape(100, 90, 0, 2, "NPC_")) != "R03");           // mostly new: not a patch
    CHECK(cat(Shape(100, 90, 20, 0, "CELL")) == "R04");          // new cells
    CHECK(cat(Shape(100, 90, 20, 0, "NPC_")) == "R05");          // placed references, no new cell, new NPC_
    CHECK(cat(Shape(100, 90, 20, 0, "STAT")) == "R06");
    CHECK(cat(Shape(100, 90, 0, 0, "ARMO")) == "R07");
    CHECK(cat(Shape(100, 90, 0, 0, "NPC_")) == "R08");           // (no refs: new actors)
    CHECK(cat(Shape(100, 90, 0, 0, "QUST")) == "R09");
    CHECK(cat(Shape(100, 90, 0, 0, "SPEL")) == "R10");
    CHECK(cat(Shape(100, 90, 0, 0, "STAT")) == "R11");
    CHECK(cat(Shape(100, 30, 0, 0, "ARMO")) == "R12");
    CHECK(cat(Shape(100, 0, 0, 1, "LVLI")) == "R14");
    CHECK(cat(Shape(100, 0, 0, 1, "CELL")) == "R16");
    CHECK(cat(Shape(100, 0, 0, 1, "NPC_")) == "R17");
    CHECK(cat(Shape(100, 0, 0, 1, "WEAP")) == "R18");
    CHECK(cat(Shape(100, 0, 0, 1, "SPEL")) == "R19");
    CHECK(cat(Shape(100, 0, 0, 1, "REFR")) == "R20");
    CHECK(cat(Shape(100, 0, 0, 1, "GMST")) == "R21");
    Profile same = Shape(10, 0, 0, 1, "ARMO");
    same.itmKnown = true;
    same.itm = 10;
    CHECK(cat(same) == "R13");
    Profile text = Shape(10, 0, 0, 1, "ARMO");
    text.types[0].sigs = {{"FULL", 6, 1, 0.6}, {"DATA.value", 4, 1, 0.4}};
    CHECK(cat(text) == "R15");
    // Text is told by (type, field): RNAM is a race on an NPC_, never text there.
    Profile npcRace = Shape(10, 0, 0, 1, "NPC_");
    npcRace.types[0].sigs = {{"RNAM", 10, 1, 1.0}};
    CHECK(cat(npcRace) == "R17");
    Profile flagsOnly = Shape(10, 0, 0, 1, "ARMO");
    flagsOnly.types[0].sigs = {{"<flags>", 10, 1, 1.0}};
    CHECK(cat(flagsOnly) == "R18");
    // Injected records count as new ones.
    Profile inj = Shape(100, 0, 0, 1, "ARMO");
    inj.injected = 60;
    inj.types[0].injected = 60;
    CHECK(cat(inj) == "R07");
    // Every rule has an id, a category and a text, and the ids are unique.
    std::set<std::string> ids;
    for (const auto& r : CategoryRules()) {
        CHECK(r.id && r.category && r.text && ids.insert(r.id).second);
    }
}

void TestProfileCli() {
    auto data = g_profDir;
    auto out = TestTemp() / L"profile_out";
    std::error_code ec;
    std::filesystem::remove_all(out, ec);
    // JSON on stdout.
    Value v = RunJson(L"profile " + Q(data / L"P.esp") + L" --data " + Q(data) + L" --json");
    const Value* recs = v.Find("records");
    CHECK(recs && recs->Find("total") && recs->Find("total")->AsInt() == 18);
    const Value* tags = v.Find("bash_tags");
    CHECK(tags && tags->kind() == Value::Kind::List && tags->Items().size() >= 4);
    // The tables.
    std::string text = RunSkqeedit(L"profile " + Q(data / L"P.esp") + L" " + Q(data / L"M2.esm") + L" --data " + Q(data) + L" --out " + Q(out));
    CHECK(text.find("2 plugin(s) read") != std::string::npos);
    for (const wchar_t* f : {L"plugins.csv", L"types.csv", L"signatures.csv", L"masters.csv", L"tags.csv", L"evidence.csv", L"cells.csv"})
        CHECK(std::filesystem::exists(out / f));
    Bytes pl = ReadBytes(out / L"plugins.csv");
    CHECK(std::count(pl.begin(), pl.end(), '\n') == 3);  // header and two plugins
    std::string plText(pl.begin(), pl.end());
    CHECK(plText.find("P.esp") != std::string::npos && plText.find("patch for several mods") != std::string::npos);
    Bytes sg = ReadBytes(out / L"signatures.csv");
    std::string sgText(sg.begin(), sg.end());
    CHECK(sgText.find("DATA.value|FULL") != std::string::npos);
    // The CSV summary and the plain text.
    std::string csv = RunSkqeedit(L"profile " + Q(data / L"P.esp") + L" --data " + Q(data) + L" --csv --no-itm");
    CHECK(csv.find("plugin,category") == 0 && csv.find("P.esp") != std::string::npos);
    std::string plain = RunSkqeedit(L"profile " + Q(data / L"P.esp") + L" --data " + Q(data));
    CHECK(plain.find("bash tags:") != std::string::npos && plain.find("category:") != std::string::npos);
    // A shard writes tables with its number in the name.
    auto out2 = TestTemp() / L"profile_out_shard";
    std::filesystem::remove_all(out2, ec);
    RunSkqeedit(L"profile " + Q(data / L"P.esp") + L" " + Q(data / L"M2.esm") + L" --data " + Q(data) + L" --shard 1/2 --out " + Q(out2));
    CHECK(std::filesystem::exists(out2 / L"plugins.1.csv"));
    // A load order names the plugins.
    WriteText(TestTemp() / L"profile_plugins.txt", "*M1.esm\n*M2.esm\n*P.esp\n");
    std::string lo = RunSkqeedit(L"profile --load-order " + Q(TestTemp() / L"profile_plugins.txt") + L" --data " + Q(data) + L" --csv --no-itm");
    CHECK(std::count(lo.begin(), lo.end(), '\n') >= 4);

    // Tables of an older version (another header) are replaced; a file that is not a table stops the run before any
    // table is cut, so the folder is never half new, half old.
    {
        auto out3 = TestTemp() / L"profile_out_old";
        std::filesystem::remove_all(out3, ec);
        const std::wstring cmd = L"profile " + Q(data / L"P.esp") + L" " + Q(data / L"M2.esm") + L" --data " + Q(data) + L" --out " + Q(out3);
        CHECK(RunTool(cmd) == 0);
        auto text3 = [&](const wchar_t* f) {
            Bytes b = ReadBytes(out3 / f);
            return std::string(b.begin(), b.end());
        };
        std::string masters = text3(L"masters.csv");
        const std::string header = masters.substr(0, masters.find('\n'));
        CHECK(header.size() > 5 && header.compare(header.size() - 5, 5, ",note") == 0);
        WriteText(out3 / L"masters.csv", header.substr(0, header.size() - 5) + "\n" + masters.substr(masters.find('\n') + 1));
        CHECK(RunTool(cmd) == 0);
        CHECK(text3(L"masters.csv").substr(0, header.size() + 1) == header + "\n");
        // Not a table: refused before any table is opened.
        WriteText(out3 / L"types.csv", "my own notes\n");
        const std::string pluginsBefore = text3(L"plugins.csv"), mastersBefore = text3(L"masters.csv");
        CHECK(RunTool(cmd) == 2);
        CHECK(text3(L"types.csv") == "my own notes\n" && text3(L"plugins.csv") == pluginsBefore && text3(L"masters.csv") == mastersBefore);
    }
}


// --- review round: load order, defining copy, missing masters, real list modes, header flags, floats, positional lists ---

Bytes Perk(uint32_t perk, uint8_t rank) {
    Bytes b;
    U32(&b, perk);
    b.push_back(rank);
    b.insert(b.end(), 3, 0);
    return b;
}
Bytes Xnam(uint32_t faction, uint32_t modifier, uint32_t reaction) {
    Bytes b;
    U32(&b, faction);
    U32(&b, modifier);
    U32(&b, reaction);
    return b;
}
Bytes IdList(std::initializer_list<uint32_t> ids) {
    Bytes b;
    for (uint32_t i : ids) U32(&b, i);
    return b;
}
Bytes Obnd(std::initializer_list<int16_t> v) {
    Bytes b;
    for (int16_t i : v) U16(&b, static_cast<uint16_t>(i));
    return b;
}
Bytes SpitOf(uint32_t cost) {
    Bytes b;
    U32(&b, cost);
    for (int i = 0; i < 8; ++i) U32(&b, 0);
    return b;
}

// L0.esm: an NPC with a perk, a faction with a relation, an outfit, a leveled list, a container, a MISC with a float and a MISC with bounds, a spell.
Bytes L0Bytes() {
    Bytes npc = Rec("NPC_", 0, 0x800, Join({Sub("EDID", Str("Npc")), Sub("ACBS", AcbsOf(0, 5)), Sub("PRKR", Perk(0x810, 1))}));
    Bytes fact = Rec("FACT", 0, 0x801, Join({Sub("EDID", Str("Fact")), Sub("XNAM", Xnam(0x811, 0, 0))}));
    Bytes otft = Rec("OTFT", 0, 0x802, Join({Sub("EDID", Str("Outfit")), Sub("INAM", IdList({0x812}))}));
    Bytes misc = Join({MiscRec(0x805, "Flt", "Flt", 1, 0.0f),
                       Rec("MISC", 0, 0x806, Join({Sub("EDID", Str("Box")), Sub("OBND", Obnd({-10, -30, 0, 10, 30, 5})), Sub("FULL", Str("Box"))}))});
    Bytes spel = Rec("SPEL", 0, 0x807, Join({Sub("EDID", Str("Spell")), Sub("SPIT", SpitOf(10))}));
    return Join({Tes4Of(1, {}), Top("NPC_", npc), Top("FACT", fact), Top("OTFT", otft), Top("LVLI", LvliRec(0x803, "Loot", {Lvlo(1, 0x812, 1)})),
                 Top("CONT", ContRec(0x804, "Chest", {Cnto(0x812, 1)})), Top("MISC", misc), Top("SPEL", spel)});
}

float Denormal() {
    uint32_t bits = 100;  // about 1.4e-43
    float f;
    std::memcpy(&f, &bits, 4);
    return f;
}

Bytes QBytes() {
    Bytes npc = Rec("NPC_", 0x400, 0x00000800,
                    Join({Sub("EDID", Str("Npc")), Sub("ACBS", AcbsOf(0, 5)), Sub("PRKR", Perk(0x810, 2)), Sub("PRKR", Perk(0x813, 1))}));
    Bytes fact = Rec("FACT", 0, 0x00000801, Join({Sub("EDID", Str("Fact")), Sub("XNAM", Xnam(0x811, 5, 0))}));
    Bytes otft = Rec("OTFT", 0, 0x00000802, Join({Sub("EDID", Str("Outfit")), Sub("INAM", IdList({0x812, 0x814}))}));
    Bytes misc = Join({MiscRec(0x805, "Flt", "Flt", 1, Denormal()),
                       Rec("MISC", 0, 0x806, Join({Sub("EDID", Str("Box")), Sub("OBND", Obnd({-30, -10, 0, 30, 10, 5})), Sub("FULL", Str("Box"))}))});
    Bytes spel = Rec("SPEL", 0, 0x807, Join({Sub("EDID", Str("Spell")), Sub("SPIT", SpitOf(99))}));
    return Join({Tes4Of(0, {"L0.esm"}), Top("NPC_", npc), Top("FACT", fact), Top("OTFT", otft), Top("LVLI", LvliRec(0x803, "Loot", {Lvlo(5, 0x812, 1)})),
                 Top("CONT", ContRec(0x804, "Chest", {Cnto(0x812, 4)})), Top("MISC", misc), Top("SPEL", spel)});
}

void TestProfileListModesAndHeaderFlags() {
    std::error_code ec;
    auto dir = TestTemp() / L"profile_modes";
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir);
    WriteBytes(dir / L"L0.esm", L0Bytes());
    WriteBytes(dir / L"Q.esp", QBytes());
    std::string err;
    Profiler prof(g_catalog, ProfOptions(dir));
    Profile p;
    CHECK(prof.Run((dir / L"Q.esp").wstring(), &p, &err) && p.unresolved == 0 && p.baseUnknown == 0);
    auto tag = [&](const Profile& pr, const char* t) -> uint32_t {
        const TagRow* r = TagOf(pr, t);
        return r ? r->records : 0;
    };
    // Real decoded shapes, one record each.
    CHECK(tag(p, "NPC.Perks.Add") == 1 && tag(p, "NPC.Perks.Change") == 1 && tag(p, "NPC.Perks.Remove") == 0);
    CHECK(tag(p, "Relations.Change") == 1 && tag(p, "Relations.Add") == 0 && tag(p, "Relations.Remove") == 0);
    CHECK(tag(p, "Outfits.Add") == 1 && tag(p, "Outfits.Remove") == 0);
    CHECK(tag(p, "Relev") == 1 && tag(p, "Delev") == 0);
    CHECK(tag(p, "Invent.Change") == 1 && tag(p, "Invent.Add") == 0 && tag(p, "Invent.Remove") == 0);
    // The record flag tags look at the header flags (the NPC_'s changed, its ACBS did not); SpellStats covers SPEL.
    CHECK(tag(p, "Actors.RecordFlags") == 1 && tag(p, "Actors.ACBS") == 0 && tag(p, "SpellStats") == 1);
    // A denormal float is no change; permuted bounds are (OBND is positional).
    const TypeRow* misc = TypeOf(p, "MISC");
    CHECK(misc && misc->unchanged == 1 && misc->changed == 1 && misc->sigs.size() == 2 && tag(p, "ObjectBounds") == 1 && tag(p, "Stats") == 0);

    // The analyzer's rules: record flags as how many subrecord flags are set, no SPEL row, tags it never gives.
    bt::Table compat;
    std::string e2;
    CHECK(compat.LoadAnalyzerData(&e2));
    CHECK(compat.analyzerCompat());
    Options o = ProfOptions(dir);
    o.tags = &compat;
    Profiler cp(g_catalog, o);
    Profile c;
    CHECK(cp.Run((dir / L"Q.esp").wstring(), &c, &err) && c.analyzerCompat);
    CHECK(tag(c, "NPC.Perks.Add") == 0 && tag(c, "Outfits.Add") == 0 && tag(c, "Relations.Change") == 0);
    CHECK(tag(c, "Actors.RecordFlags") == 0 && tag(c, "Relev") == 1 && tag(c, "Invent.Change") == 1 && tag(c, "ObjectBounds") == 1);
    // The analyzer's CSV writer drops a tag that is a substring of an earlier tag.
    Profile w;
    w.name = "w.esp";
    TagRow a, b;
    a.tag = "Actors.Stats", b.tag = "Stats";
    w.tags = {a, b};
    CHECK(BashTagsCsvRow(w).find("\"Actors.Stats, Stats\"") != std::string::npos);
    w.analyzerCompat = true;
    CHECK(BashTagsCsvRow(w).find("\"Actors.Stats\"") != std::string::npos && BashTagsCsvRow(w).find("Stats, Stats") == std::string::npos &&
          BashTagsCsvRow(w).find(", Stats") == std::string::npos);
}

// The copy a plugin overrides: the last master in load order, not in master list order; the defining copy on request.
void TestProfileLoadOrder() {
    std::error_code ec;
    auto dir = TestTemp() / L"profile_order";
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir);
    auto plug = [&](const wchar_t* name, std::initializer_list<const char*> masters, int32_t value, uint32_t id, const char* full) {
        WriteBytes(dir / name, Join({Tes4Of(masters.size() ? 0 : 1, masters), Top("MISC", MiscRec(id, "Thing", full, value, 1.0f))}));
    };
    plug(L"B0.esm", {}, 1, 0x800, "Thing");
    plug(L"A.esm", {"B0.esm"}, 2, 0x00000800, "Thing");
    plug(L"F.esm", {"B0.esm"}, 3, 0x00000800, "Thing");
    // X lists its masters F then A, but the load order is A then F.
    plug(L"X.esp", {"B0.esm", "F.esm", "A.esm"}, 3, 0x00000800, "Renamed");
    std::string err;
    auto sigOf = [&](Options o) {
        Profiler prof(g_catalog, o);
        Profile p;
        CHECK(prof.Run((dir / L"X.esp").wstring(), &p, &err));
        const TypeRow* t = TypeOf(p, "MISC");
        return t && t->sigs.size() == 1 ? t->sigs[0].signature : std::string("?");
    };
    Options plain = ProfOptions(dir);
    CHECK(sigOf(plain) == "DATA.value|FULL");  // master list order: A is last (value 2)
    Options ordered = ProfOptions(dir);
    ordered.loadOrder = {"Skyrim.esm", "B0.esm", "A.esm", "F.esm", "X.esp"};
    CHECK(sigOf(ordered) == "FULL");           // load order: F is last (value 3)
    Options reversed = ProfOptions(dir);
    reversed.loadOrder = {"B0.esm", "F.esm", "A.esm", "X.esp"};
    CHECK(sigOf(reversed) == "DATA.value|FULL");
    Options defining = ordered;
    defining.baseDefining = true;
    CHECK(sigOf(defining) == "DATA.value|FULL");  // B0's own copy (value 1)
    // A master the load order does not name counts as loading first.
    Options partial = ProfOptions(dir);
    partial.loadOrder = {"A.esm"};
    CHECK(sigOf(partial) == "DATA.value|FULL");  // A last (value 2)
}

// A missing master that loads after the copy found, or may have supplied it, makes the base unknown: not compared, not tagged.
void TestProfileBaseUnknown() {
    std::error_code ec;
    auto dir = TestTemp() / L"profile_unknown";
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir);
    WriteBytes(dir / L"M1.esm", M1Bytes());  // M2.esm is missing
    WriteBytes(dir / L"P.esp", PBytes());
    Profiler prof(g_catalog, ProfOptions(dir));
    Profile p;
    std::string err;
    CHECK(prof.Run((dir / L"P.esp").wstring(), &p, &err));
    CHECK(p.mastersMissing == 1);
    // M2's own record: owner missing, unresolved. Every other non-deleted override of M1's records may have an M2 copy: base unknown.
    CHECK(p.unresolved == 1 && p.baseUnknown == 8 && p.injected == 0);
    const TypeRow* misc = TypeOf(p, "MISC");
    CHECK(misc && misc->unresolved == 1 && misc->baseUnknown == 3 && misc->resolved == 0 && misc->sigs.empty());
    CHECK(p.tags.empty() && p.unchanged == 0 && !p.unresolvedSamples.empty());
    // Only the missing master's position matters: with the load order putting it before M1 nothing is unknown.
    Options o = ProfOptions(dir);
    o.loadOrder = {"M2.esm", "M1.esm", "P.esp"};
    Profiler early(g_catalog, o);
    Profile q;
    CHECK(early.Run((dir / L"P.esp").wstring(), &q, &err) && q.baseUnknown == 1 && q.unresolved == 1 && q.injected == 0);  // only the record M1 lacks may be M2's
    CHECK(TagOf(q, "Actors.ACBS") != nullptr);
    // An ambiguous master (two different files of one name) that holds the copy: the base is unknown too.
    auto own = TestTemp() / L"profile_unknown_own";
    std::filesystem::remove_all(own, ec);
    std::filesystem::create_directories(own);
    Bytes other = M1Bytes();
    other.push_back(0);
    WriteBytes(own / L"M1.esm", other);
    WriteBytes(own / L"M2.esm", M2Bytes());
    WriteBytes(own / L"P.esp", PBytes());
    Profiler amb(g_catalog, ProfOptions(dir));
    Profile a;
    CHECK(amb.Run((own / L"P.esp").wstring(), &a, &err) && a.mastersAmbiguous == 1 && a.baseUnknown > 0 && !TagOf(a, "Actors.ACBS"));
}

// The game-folder guard of the CLI: a folder with SkyrimSE.exe beside its Data folder is refused, nothing is written.
void TestProfileGameFolder() {
    std::error_code ec;
    auto game = TestTemp() / L"profile_game";
    std::filesystem::remove_all(game, ec);
    std::filesystem::create_directories(game / L"Data");
    WriteText(game / L"SkyrimSE.exe", "x");
    RunSkqeedit(L"profile " + Q(g_profDir / L"P.esp") + L" --data " + Q(g_profDir) + L" --out " + Q(game / L"Data" / L"tables"));
    CHECK(!std::filesystem::exists(game / L"Data" / L"tables"));
    RunSkqeedit(L"profile " + Q(g_profDir / L"P.esp") + L" --data " + Q(g_profDir) + L" --bash-tags-csv " + Q(game / L"Data" / L"tags.csv"));
    CHECK(!std::filesystem::exists(game / L"Data" / L"tags.csv"));
    // Outside a game folder the same call writes.
    auto fine = TestTemp() / L"profile_notgame";
    std::filesystem::remove_all(fine, ec);
    std::filesystem::create_directories(fine);
    RunSkqeedit(L"profile " + Q(g_profDir / L"P.esp") + L" --data " + Q(g_profDir) + L" --bash-tags-csv " + Q(fine / L"tags.csv"));
    CHECK(std::filesystem::exists(fine / L"tags.csv"));
}

void TestFloatsAndText() {
    // Denormal leftovers, -0 and tiny differences are no change; real ones are.
    CHECK(rd::SameValue(Value::Float(1.96e-44), Value::Float(0.0)));
    CHECK(rd::SameValue(Value::Float(-0.0), Value::Float(0.0)));
    CHECK(rd::SameValue(Value::Float(1.0), Value::Float(1.0000001)));
    CHECK(!rd::SameValue(Value::Float(1.0), Value::Float(1.001)));
    CHECK(!rd::SameValue(Value::Float(0.0), Value::Float(1e-6)));
    // A string that could not be read is counted once, however deep it sits.
    rd::DiffStats st;
    rd::ChangedFields(SM(R"({"XXXX":[{"a":{"b":"[LSTRING:0x00000010]"}}]})"), SM(R"({"XXXX":[{"a":{"b":"Name"}}]})"), &st);
    CHECK(st.unknownText == 1);
    // The header flags are a field of their own ("<flags>", compression bit left out): a table row can name them.
    const char* hf = "HF,NPC_,<flags>,,default\nHB,NPC_,<flags>,11,flag_bits\n";
    CHECK(Fire(hf, "NPC_", R"({"<flags>":[1024]})", R"({"<flags>":[0]})").size() == 2);
    CHECK(Fire(hf, "NPC_", R"({"<flags>":[1024]})", R"({"<flags>":[1024]})").empty());
    // Positional lists compare by position, sets in any order.
    const char* box = "ObjectBounds,MISC,OBND,,default\nKeywords,MISC,KWDA,,default\n";
    CHECK(Fire(box, "MISC", R"({"OBND":[[-30,-10,0,30,10,5]]})", R"({"OBND":[[-10,-30,0,10,30,5]]})").size() == 1);
    CHECK(Fire(box, "MISC", R"({"KWDA":[["b:2","a:1"]]})", R"({"KWDA":[["a:1","b:2"]]})").empty());
}

Bytes IdBytes(uint32_t id) {
    Bytes b;
    U32(&b, id);
    return b;
}

// Wrye Bash's semantics: a value that differs from ANY master's own copy counts; ignored records, FormIDs into plugins that are not loaded,
// and interior water heights are left out; the analyzer table compares with the winning copy only.
void TestWryeBashSemantics() {
    std::error_code ec;
    auto dir = TestTemp() / L"profile_wb";
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir);
    auto plug = [&](const wchar_t* name, std::initializer_list<const char*> masters, int32_t value, uint32_t id, const char* full, uint32_t flags = 0) {
        WriteBytes(dir / name, Join({Tes4Of(masters.size() ? 0 : 1, masters), Top("MISC", MiscRec(id, "Thing", full, value, 1.0f, flags))}));
    };
    plug(L"B0.esm", {}, 1, 0x800, "Thing");
    plug(L"A.esm", {"B0.esm"}, 2, 0x00000800, "Thing");
    plug(L"Y.esp", {"B0.esm", "A.esm"}, 2, 0x00000800, "Thing");           // equals the winner A, differs from B0
    plug(L"W.esp", {"B0.esm", "A.esm"}, 2, 0x00000800, "Renamed", 0x1000);  // an ignored record
    std::string err;
    Options o = ProfOptions(dir);
    o.loadOrder = {"B0.esm", "A.esm", "Y.esp", "W.esp"};
    Profiler prof(g_catalog, o);
    Profile y, w;
    CHECK(prof.Run((dir / L"Y.esp").wstring(), &y, &err) && prof.Run((dir / L"W.esp").wstring(), &w, &err));
    const TypeRow* ty = TypeOf(y, "MISC");
    CHECK(ty && ty->unchanged == 1);                         // the profile compares with the winner: nothing changed
    CHECK(TagOf(y, "Stats") != nullptr);                     // Wrye Bash: differs from B0's copy
    CHECK(w.tags.empty());                                   // ignored: never a source
    // The analyzer table: the winning copy only.
    bt::Table an;
    std::string e;
    CHECK(an.LoadAnalyzerData(&e));
    Options oa = o;
    oa.tags = &an;
    Profiler pa(g_catalog, oa);
    Profile ya;
    CHECK(pa.Run((dir / L"Y.esp").wstring(), &ya, &err) && ya.tags.empty() && ya.analyzerCompat);

    // A FormID into a plugin that is not loaded skips the record for the tag.
    plug(L"G.esm", {}, 1, 0x800, "Ghost");
    Bytes npcBase = Join({Tes4Of(1, {}), Top("NPC_", Rec("NPC_", 0, 0x800, Join({Sub("EDID", Str("N")), Sub("ACBS", AcbsOf(0, 5))})))});
    WriteBytes(dir / L"N0.esm", npcBase);
    Bytes npcOver = Join({Tes4Of(0, {"N0.esm", "G.esm"}), Top("NPC_", Rec("NPC_", 0, 0x00000800, Join({Sub("EDID", Str("N")), Sub("ACBS", AcbsOf(0, 5)),
                                                                                                       Sub("RNAM", IdBytes(0x01000800))})))});
    WriteBytes(dir / L"Z.esp", npcOver);
    Options on = ProfOptions(dir);
    Profiler withoutOrder(g_catalog, on);
    Profile z0;
    CHECK(withoutOrder.Run((dir / L"Z.esp").wstring(), &z0, &err) && TagOf(z0, "NPC.Race") != nullptr);  // no load order: not checked
    on.loadOrder = {"N0.esm", "Z.esp"};                                                                  // G.esm is not loaded
    Profiler withOrder(g_catalog, on);
    Profile z1;
    CHECK(withOrder.Run((dir / L"Z.esp").wstring(), &z1, &err) && TagOf(z1, "NPC.Race") == nullptr);
    on.loadOrder = {"N0.esm", "G.esm", "Z.esp"};
    Profiler loaded(g_catalog, on);
    Profile z2;
    CHECK(loaded.Run((dir / L"Z.esp").wstring(), &z2, &err) && TagOf(z2, "NPC.Race") != nullptr);

    // An interior cell's water height is not carried.
    const char* water = "C.Water,CELL,XCLW,,default\n";
    CHECK(Fire(water, "CELL", R"({"DATA":[{"flags":1}],"XCLW":[1.0]})", R"({"DATA":[{"flags":1}],"XCLW":[2.0]})").empty());
    CHECK(Fire(water, "CELL", R"({"DATA":[{"flags":0}],"XCLW":[1.0]})", R"({"DATA":[{"flags":0}],"XCLW":[2.0]})").size() == 1);

    // The entry engine: equal entries first, then same key = change, the rest add / remove; padding bytes count.
    const char* ent = "Perks.Add,NPC_,PRKR,,entry_add\nPerks.Change,NPC_,PRKR,,entry_change\nPerks.Remove,NPC_,PRKR,,entry_remove\n";
    CHECK(Fire(ent, "NPC_", R"({"PRKR":[{"Perk":"a:000001","Rank":1,"Unused":"000000"}]})", R"({"PRKR":[{"Perk":"a:000001","Rank":1,"Unused":"000000"}]})").empty());
    CHECK(Fire(ent, "NPC_", R"({"PRKR":[{"Perk":"a:000001","Rank":2,"Unused":"000000"}]})", R"({"PRKR":[{"Perk":"a:000001","Rank":1,"Unused":"000000"}]})") ==
          std::vector<std::string>{"Perks.Change:changed"});
    CHECK(Fire(ent, "NPC_", R"({"PRKR":[{"Perk":"a:000001","Rank":1,"Unused":"000001"}]})", R"({"PRKR":[{"Perk":"a:000001","Rank":1,"Unused":"000000"}]})") ==
          std::vector<std::string>{"Perks.Change:changed"});  // the unused bytes are part of the entry
    CHECK(Fire(ent, "NPC_", R"({"PRKR":[{"Perk":"a:000002","Rank":1,"Unused":"000000"}]})", R"({"PRKR":[{"Perk":"a:000001","Rank":1,"Unused":"000000"}]})").size() == 2);
    // Delev: an entry any master has that the plugin lacks.
    const char* del = "Delev,LVLI,LVLO.reference,,delev\n";
    bt::Table dt;
    std::string de;
    CHECK(dt.Parse(std::string("tag,record,field,flag_bit,mode\n") + del, &de));
    rd::SigMap over = SM(R"({"LVLO":[{"reference":"a:000001"}]})"), m1 = SM(R"({"LVLO":[{"reference":"a:000001"}]})"), m2 = SM(R"({"LVLO":[{"reference":"a:000002"}]})");
    bt::EvalContext ctx;
    ctx.bases = {&m1, &m2};
    ctx.winner = &m2;
    int fired = 0;
    bt::Evaluate(dt, "LVLI", over, ctx, [&](const bt::Evidence&) { ++fired; });
    CHECK(fired == 1);  // m2's entry is missing, though the winner m2 and m1 together hold it
}


// --- last review round: compression-only record flags, ForceAdd as a suggestion, the importer-wide FormID skip, float ULPs, Delev cap ---

struct Ev {
    std::string tag, what;
    bool possible;
};
std::vector<Ev> Run(const char* rows, const char* type, const char* over, const char* base, const std::set<std::string>* active = nullptr) {
    bt::Table t;
    std::string err;
    if (!t.Parse(std::string("tag,record,field,flag_bit,mode\n") + rows, &err)) printf("table: %s\n", err.c_str());
    rd::SigMap o = SM(over), b = SM(base);
    bt::EvalContext ctx;
    ctx.bases = {&b};
    ctx.winner = &b;
    ctx.active = active;
    std::vector<Ev> out;
    bt::Evaluate(t, type, o, ctx, [&](const bt::Evidence& e) { out.push_back({e.tag, e.what, e.possible}); });
    return out;
}

void TestLastRound() {
    // Record flags: the whole dword, the compression bit included, is a tag like any other bit (Wrye Bash carries it).
    const char* rf = "Actors.RecordFlags,NPC_,<flags32>,,default\n";
    auto c = Run(rf, "NPC_", R"({"<flags32>":[262144]})", R"({"<flags32>":[0]})");
    CHECK(c.size() == 1 && !c[0].possible && c[0].what == "changed");
    auto d = Run(rf, "NPC_", R"({"<flags32>":[262400]})", R"({"<flags32>":[0]})");  // 0x40100: compression and another bit
    CHECK(d.size() == 1 && !d[0].possible);
    auto e = Run(rf, "NPC_", R"({"<flags32>":[1024]})", R"({"<flags32>":[0]})");
    CHECK(e.size() == 1 && !e[0].possible);
    CHECK(Run(rf, "NPC_", R"({"<flags32>":[262144]})", R"({"<flags32>":[262144]})").empty());
    // The ForceAdd tags are suggestions only.
    const char* fa = "Actors.SpellsForceAdd,NPC_,SPLO,,possible_add\n";
    auto f = Run(fa, "NPC_", R"({"SPLO":["a:000001","b:000002"]})", R"({"SPLO":["a:000001"]})");
    CHECK(f.size() == 1 && f[0].possible && f[0].what == "added");
    CHECK(Run(fa, "NPC_", R"({"SPLO":["a:000001"]})", R"({"SPLO":["a:000001"]})").empty());

    // A FormID into a plugin that is not loaded skips the record for every tag of the importer (the NPC_ tags), not for another importer.
    const char* imp = "Actors.ACBS,NPC_,ACBS.Level,,default\nNPC.Race,NPC_,RNAM,,default\nNames,NPC_,FULL,,default\n";
    std::set<std::string> active = {"a.esm"};
    const char* over = R"({"ACBS":[{"Level":9}],"RNAM":["ghost.esm:000800"],"FULL":["New"]})";
    const char* base = R"({"ACBS":[{"Level":5}],"RNAM":["a.esm:000800"],"FULL":["Old"]})";
    auto g = Run(imp, "NPC_", over, base, &active);
    CHECK(g.size() == 1 && g[0].tag == "Names");  // Actors.ACBS and NPC.Race skipped together
    CHECK(Run(imp, "NPC_", over, base).size() == 3);  // no load order: nothing is checked

    // Float32 values compare by ULP: one or two ULP apart is the same value, three is a change.
    const float one = 1.0f;
    float up1, up3;
    uint32_t bits;
    std::memcpy(&bits, &one, 4);
    bits += 1;
    std::memcpy(&up1, &bits, 4);
    bits += 2;
    std::memcpy(&up3, &bits, 4);
    CHECK(rd::SameValue(Value::Float(one), Value::Float(up1)) && !rd::SameValue(Value::Float(one), Value::Float(up3)));
    CHECK(!rd::SameValue(Value::Float(200000.0f), Value::Float(200000.1f)));  // a real nudge at a world coordinate is kept
    CHECK(rd::SameValue(Value::Float(-1e-40), Value::Float(1e-40)) && !rd::SameValue(Value::Float(-1.0), Value::Float(1.0)));

    // Delev's evidence is capped per rule, not per master.
    bt::Table dt;
    std::string de;
    CHECK(dt.Parse("tag,record,field,flag_bit,mode\nDelev,LVLI,LVLO.reference,,delev\n", &de));
    rd::SigMap over2 = SM(R"({"LVLO":[]})");
    rd::SigMap m1 = SM(R"({"LVLO":[{"reference":"a:1"},{"reference":"a:2"},{"reference":"a:3"}]})");
    rd::SigMap m2 = SM(R"({"LVLO":[{"reference":"b:1"},{"reference":"b:2"},{"reference":"b:3"}]})");
    bt::EvalContext ctx;
    ctx.bases = {&m1, &m2};
    ctx.winner = &m2;
    int fired = 0;
    bt::Evaluate(dt, "LVLI", over2, ctx, [&](const bt::Evidence&) { ++fired; }, 3);
    CHECK(fired == 3);

    // The shipped table: Delev and Relev look at the entries (Relev also at the whole flags), never at chance none, global or model;
    // the ForceAdd tags are suggestions.
    for (const auto& r : RealTable().rules()) {
        if (r.tag == "Delev") CHECK(r.field == "LVLO.reference" && r.mode == bt::Mode::Delev);
        if (r.tag == "Relev") CHECK(r.field == "LVLF" || r.mode == bt::Mode::ListRelev);
        if (r.tag == "Actors.SpellsForceAdd" || r.tag == "Actors.AIPackagesForceAdd") CHECK(r.mode == bt::Mode::PossibleAdd);
    }

    // On a real plugin: a ForceAdd suggestion is not a tag.
    std::error_code ec;
    auto dir = TestTemp() / L"profile_force";
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir);
    Bytes base0 = Join({Tes4Of(1, {}), Top("NPC_", Rec("NPC_", 0, 0x800, Join({Sub("EDID", Str("N")), Sub("ACBS", AcbsOf(0, 5))})))});
    Bytes over0 = Join({Tes4Of(0, {"B.esm"}), Top("NPC_", Rec("NPC_", 0, 0x00000800, Join({Sub("EDID", Str("N")), Sub("ACBS", AcbsOf(0, 5)), Sub("SPLO", IdBytes(0x00000810))})))});
    WriteBytes(dir / L"B.esm", base0);
    WriteBytes(dir / L"S.esp", over0);
    Profiler prof(g_catalog, ProfOptions(dir));
    Profile p;
    std::string err;
    CHECK(prof.Run((dir / L"S.esp").wstring(), &p, &err));
    CHECK(!TagOf(p, "Actors.SpellsForceAdd") && p.possible.size() == 1 && p.possible[0].tag == "Actors.SpellsForceAdd");
    CHECK(BashTagsCsvRow(p).find("ForceAdd") == std::string::npos);
}

// ---- skqe bash-tags (src/bash_tags_run.h): the three input forms, the ambiguity refusal, and the CLI ----

std::string RunSkqe(const std::wstring& args) {
    const std::wstring exe = skqe::platform::ExePath();
    std::filesystem::path p = std::filesystem::path(exe).parent_path() / kSkqeExe;
    if (!std::filesystem::exists(p)) return "<no skqe.exe>";
    std::string out;
    RunCaptured(L"\"" + p.wstring() + L"\" " + args, &out);
    return out;
}

// What the profile engine gives for these files: the header and BashTagsCsvRow of each, the way skqe-w profile writes them.
std::string ExpectedTagsCsv(const std::vector<std::filesystem::path>& files, const std::filesystem::path& data, bool analyzer) {
    bt::Table t;
    std::string err;
    CHECK(analyzer ? t.LoadAnalyzerData(&err) : t.LoadData(&err));
    t.SetUnorderedLists(true);
    Options o;
    o.dataDirs = {data.wstring()};
    o.tags = &t;
    o.itm = false;
    Profiler prof(g_catalog, o);
    std::string csv = BashTagsCsvHeader();
    for (const auto& f : files) {
        Profile p;
        prof.Run(f.wstring(), &p, &err);
        csv += BashTagsCsvRow(p);
    }
    return csv;
}

void TestBashTagsInputs() {
    std::error_code ec;
    auto dir = TestTemp() / L"bashtags_cmd";
    std::filesystem::remove_all(dir, ec);
    auto data = dir / L"Data";
    std::filesystem::create_directories(data);
    WriteBytes(data / L"M1.esm", M1Bytes());
    WriteBytes(data / L"M2.esm", M2Bytes());
    WriteBytes(data / L"P.esp", PBytes());
    WriteText(dir / L"order.txt", "*M1.esm\r\n*M2.esm\r\n*P.esp\r\n");
    const std::string want = ExpectedTagsCsv({data / L"P.esp"}, data, false);
    const std::string wantPM2 = ExpectedTagsCsv({data / L"P.esp", data / L"M2.esm"}, data, false);
    const std::string wantAll = ExpectedTagsCsv({data / L"M1.esm", data / L"P.esp", data / L"M2.esm"}, data, false);
    CHECK(want.size() > BashTagsCsvHeader().size() && want.find("\"P.esp\",\"") != std::string::npos);
    auto run = [&](const std::wstring& input, bool all = false, bool analyzer = false, unsigned threads = 1, const wchar_t* order = L"order.txt") {
        BashTagsRun r;
        r.input = input;
        r.data = data.wstring();
        r.loadOrderFile = order ? (dir / order).wstring() : L"";
        r.allPlugins = all;
        r.analyzer = analyzer;
        r.threads = threads;
        BashTagsResult res;
        const bool ok = RunBashTags(g_catalog, r, &res);
        return std::make_pair(ok, ok ? res.csv : res.error);
    };
    // 1. one plugin, by path and by name (a name is looked up in the Data folder).
    CHECK(run((data / L"P.esp").wstring()) == std::make_pair(true, want));
    CHECK(run(L"P.esp") == std::make_pair(true, want));
    // 3. a ;-list: paths and names mixed, spaces around items, an empty item, the order kept; the plugin without tags has no row.
    CHECK(run(L"M1.esm ; " + (data / L"P.esp").wstring() + L";;M2.esm") == std::make_pair(true, wantAll));
    // 2. a .txt of names: comments, blank lines, CR LF, a BOM; only the starred plugins unless --all-plugins.
    WriteText(dir / L"list.txt", "\xEF\xBB\xBF# plugins to tag\r\n\r\nM1.esm\r\n*P.esp\r\n  # another comment\r\n*M2.esm\r\n");
    CHECK(run((dir / L"list.txt").wstring()) == std::make_pair(true, wantPM2));
    {
        BashTagsRun r;
        r.input = (dir / L"list.txt").wstring();
        r.data = data.wstring();
        r.loadOrderFile = (dir / L"order.txt").wstring();
        BashTagsResult res;
        CHECK(RunBashTags(g_catalog, r, &res) && res.read == 2 && res.failed == 0);
        r.allPlugins = true;
        BashTagsResult all;
        CHECK(RunBashTags(g_catalog, r, &all) && all.read == 3 && all.csv == wantAll);
    }
    // A .txt of paths, anywhere (not beside the Data folder), is the load order too when --load-order is not given.
    {
        auto elsewhere = dir / L"elsewhere";
        std::filesystem::create_directories(elsewhere);
        WriteText(elsewhere / L"paths.txt", "*" + (data / L"M1.esm").string() + "\r\n*" + (data / L"P.esp").string() + "\r\n");
        CHECK(run((elsewhere / L"paths.txt").wstring(), false, false, 1, nullptr) == std::make_pair(true, want));
        WriteText(elsewhere / L"names.txt", "*P.esp\r\n");
        CHECK(run((elsewhere / L"names.txt").wstring(), false, false, 1, nullptr) == std::make_pair(true, want));
    }
    // The analyzer table, and threads change nothing but the table.
    const std::string analyzer = ExpectedTagsCsv({data / L"P.esp"}, data, true);
    CHECK(run(L"P.esp", false, true) == std::make_pair(true, analyzer));
    CHECK(run(L"P.esp;M1.esm;M2.esm", false, false, 4) == std::make_pair(true, ExpectedTagsCsv({data / L"P.esp", data / L"M1.esm", data / L"M2.esm"}, data, false)));
    // Same-named plugins in different folders are allowed by path: one row each.
    auto other = dir / L"other";
    std::filesystem::create_directories(other);
    WriteBytes(other / L"P.esp", PBytes());
    {
        auto r = run((data / L"P.esp").wstring() + L";" + (other / L"P.esp").wstring());
        CHECK(r.first && r.second == BashTagsCsvHeader() + want.substr(BashTagsCsvHeader().size()) + want.substr(BashTagsCsvHeader().size()));
    }
    // A name that the same input also lists by path as a different file is ambiguous: refused, nothing read.
    auto third = dir / L"third";
    std::filesystem::create_directories(third);
    Bytes changed = PBytes();
    changed.push_back(0);
    WriteBytes(third / L"P.esp", changed);
    {
        auto r = run(L"P.esp;" + (third / L"P.esp").wstring());
        CHECK(!r.first && r.second.find("ambiguous") != std::string::npos && r.second.find("P.esp") != std::string::npos);
        // The same file by name and by path is no ambiguity, and is read once.
        auto same = run(L"P.esp;" + (data / L"P.esp").wstring());
        CHECK(same == std::make_pair(true, want));
        // Both by path is fine.
        CHECK(run((data / L"P.esp").wstring() + L";" + (third / L"P.esp").wstring()).first);
    }
    // Refusals: a missing file, a name not in Data, an empty or unreadable list, no input.
    CHECK(!run((data / L"Nope.esp").wstring()).first);
    CHECK(run(L"Nope.esp").second.find("not in the Data folder") != std::string::npos);
    WriteText(dir / L"empty.txt", "# nothing\r\n*\r\n");
    CHECK(!run((dir / L"empty.txt").wstring()).first);
    CHECK(!run((dir / L"missing.txt").wstring()).first);
    CHECK(!run(L"").first);
    // A damaged plugin is reported, and the others are still read.
    WriteBytes(data / L"Junk.esp", Bytes{1, 2, 3});
    {
        BashTagsRun r;
        r.input = L"Junk.esp;P.esp";
        r.data = data.wstring();
        r.loadOrderFile = (dir / L"order.txt").wstring();
        BashTagsResult res;
        CHECK(RunBashTags(g_catalog, r, &res) && res.read == 1 && res.failed == 1 && res.csv == want && res.messages.size() == 1);
    }
}

void TestBashTagsCli() {
    auto dir = TestTemp() / L"bashtags_cmd";
    auto data = dir / L"Data";
    if (RunSkqe(L"help") == "<no skqe.exe>") {
        printf("FAILED: skqe.exe not found next to the tests\n");
        ++g_failed;
        return;
    }
    const std::string want = ExpectedTagsCsv({data / L"P.esp"}, data, false);
    const std::wstring common = L" --data " + Q(data) + L" --load-order " + Q(dir / L"order.txt");
    CHECK(RunSkqe(L"bash-tags " + Q(data / L"P.esp") + common) == want);
    CHECK(RunSkqe(L"--bash-tags " + Q(data / L"P.esp") + common) == want);
    CHECK(RunSkqe(L"bash-tags \"P.esp;M1.esm\"" + common) == ExpectedTagsCsv({data / L"P.esp", data / L"M1.esm"}, data, false));
    CHECK(RunSkqe(L"bash-tags " + Q(dir / L"list.txt") + common) == ExpectedTagsCsv({data / L"P.esp", data / L"M2.esm"}, data, false));
    CHECK(RunSkqe(L"bash-tags " + Q(dir / L"list.txt") + common + L" --all-plugins --threads 2") ==
          ExpectedTagsCsv({data / L"M1.esm", data / L"P.esp", data / L"M2.esm"}, data, false));
    CHECK(RunSkqe(L"bash-tags P.esp" + common + L" --tags-compat analyzer") == ExpectedTagsCsv({data / L"P.esp"}, data, true));
    // --out writes the same bytes and prints no CSV.
    auto out = dir / L"cli_out.csv";
    CHECK(RunSkqe(L"bash-tags P.esp" + common + L" --out " + Q(out)).empty());
    {
        std::ifstream f(out, std::ios::binary);
        std::string got((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        CHECK(got == want);
    }
    // Help, and refused command lines print no CSV.
    const std::string help = RunSkqe(L"bash-tags --help");
    CHECK(help.find("--tags-compat") != std::string::npos && help.find("--all-plugins") != std::string::npos && help.find("a ;-separated list") != std::string::npos);
    CHECK(RunSkqe(L"--bash-tags --help") == help && RunSkqe(L"help bash-tags") == help);
    CHECK(RunSkqe(L"bash-tags").empty() && RunSkqe(L"bash-tags P.esp --bogus").empty() && RunSkqe(L"bash-tags P.esp --tags-compat other" + common).empty());
    CHECK(RunSkqe(L"bash-tags \"P.esp;" + (dir / L"third" / L"P.esp").wstring() + L"\"" + common).empty());
    // Nothing is written in a game folder.
    auto game = dir / L"game";
    std::filesystem::create_directories(game / L"Data");
    WriteText(game / L"SkyrimSE.exe", "x");
    RunSkqe(L"bash-tags P.esp" + common + L" --out " + Q(game / L"Data" / L"tags.csv"));
    CHECK(!std::filesystem::exists(game / L"Data" / L"tags.csv"));
}


// The bashed patch predictor (src/bashed_patch.h) and the table features it relies on.
void TestBashedPatchTable() {
    // A list element, a whole struct and a model group.
    const char* skills = "Actors.Stats,NPC_,DNAM.skill_values[1],,default\n";
    CHECK(Fire(skills, "NPC_", R"({"DNAM":[{"skill_values":[1,5,3]}]})", R"({"DNAM":[{"skill_values":[1,2,3]}]})").size() == 1);
    CHECK(Fire(skills, "NPC_", R"({"DNAM":[{"skill_values":[9,2,9]}]})", R"({"DNAM":[{"skill_values":[1,2,3]}]})").empty());
    bt::Table& real = RealTable();
    CHECK(real.Covers("NPC_", "DNAM.skill_values") && real.Covers("NPC_", "DNAM.skill_offsets"));
    const char* model = "Graphics,ARMO,MOD2+MO2S,,default\n";
    CHECK(Fire(model, "ARMO", R"({"MOD2":["a.nif"],"MO2S":[[["x:1","t:1",1],["x:0","t:0",0]]]})", R"({"MOD2":["a.nif"],"MO2S":[[["x:0","t:0",0],["x:1","t:1",1]]]})").empty());
    CHECK(Fire(model, "ARMO", R"({"MOD2":["b.nif"],"MO2S":[[["x:0","t:0",0]]]})", R"({"MOD2":["a.nif"],"MO2S":[[["x:0","t:0",0]]]})").size() == 1);
    // BODT and BOD2 are one field.
    const char* biped = "Graphics,ARMO,BODT.first_person_flags|BOD2.first_person_flags,,equivalent\n";
    CHECK(Fire(biped, "ARMO", R"({"BOD2":[{"first_person_flags":128}]})", R"({"BODT":[{"first_person_flags":128}]})").empty());
    CHECK(Fire(biped, "ARMO", R"({"BOD2":[{"first_person_flags":129}]})", R"({"BODT":[{"first_person_flags":128}]})").size() == 1);
    // The last occurrence of a repeated subrecord only.
    const char* desc = "Text,QUST,NNAM@last,,default\n";
    CHECK(Fire(desc, "QUST", R"({"NNAM":["step 2 changed","quest"]})", R"({"NNAM":["step 2","quest"]})").empty());
    CHECK(Fire(desc, "QUST", R"({"NNAM":["step 2","quest changed"]})", R"({"NNAM":["step 2","quest"]})").size() == 1);
    // ObjectBounds is one attribute: a member that did not change still comes with the others.
    size_t obnd = 0;
    for (const auto& r : real.rules()) obnd += r.tag == "ObjectBounds" && r.record == "MISC";
    CHECK(obnd == 1);
    // The fid mark: only the importer's FormID attributes skip a record whose FormID points into a plugin that is not loaded.
    bt::Table t;
    std::string err;
    CHECK(t.Parse("tag,record,field,flag_bit,mode,fid\nA,MISC,SNAM,,default,1\n", &err));
    const std::set<std::string> active = {"a.esm"};
    rd::SigMap over = SM(R"({"SNAM":["gone.esm:000001"]})"), base = SM(R"({"SNAM":["a.esm:000001"]})");
    bt::EvalContext ctx;
    ctx.bases = {&base};
    ctx.winner = &base;
    ctx.active = &active;
    std::vector<std::string> fired;
    bt::Evaluate(t, "MISC", over, ctx, [&](const bt::Evidence& e) { fired.push_back(e.tag); });
    CHECK(fired.empty());  // a FormID attribute pointing outside: the record is skipped for the importer
    CHECK(t.Parse("tag,record,field,flag_bit,mode,fid\nA,MISC,SNAM,,default,\nB,MISC,FULL,,default,1\n", &err));
    fired.clear();
    bt::Evaluate(t, "MISC", over, ctx, [&](const bt::Evidence& e) { fired.push_back(e.tag); });
    CHECK(fired.size() == 1);  // the table has a mark, A's field is not marked: it fires even though its FormID points outside
    // Subset keeps the rules of the tags asked for.
    bt::Table sub = real.Subset({"Names", "Stats"});
    CHECK(sub.tags().size() == 2 && sub.RulesFor("WEAP") && !sub.RulesFor("LVLI"));
    // Slot values: a flag bit.
    bt::Rule bit;
    bit.tag = "X", bit.record = "NPC_", bit.field = "ACBS.flags", bit.bit = 3, bit.mode = bt::Mode::FlagBits;
    auto bv = bt::SlotValues(real, bit, SM(R"({"ACBS":[{"flags":4}]})"));
    CHECK(bv.size() == 1 && bv[0].AsInt() == 1);
}

// Builds a small load order in a temp folder and checks what the predictor makes of it.
void TestBashedPatchPredictor() {
    namespace bp = skqe::bashpatch;
    std::error_code ec;
    auto dir = TestTemp() / L"bashpatch";
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir);
    auto plug = [&](const wchar_t* name, std::initializer_list<const char*> masters, uint32_t id, const char* full, int32_t value) {
        WriteBytes(dir / name, Join({Tes4Of(masters.size() ? 0 : 1, masters), Top("MISC", MiscRec(id, "Thing", full, value, 1.0f))}));
    };
    plug(L"B0.esm", {}, 0x800, "Thing", 1);
    plug(L"S1.esp", {"B0.esm"}, 0x800, "Thing", 5);    // value changed (tag Stats)
    plug(L"S2.esp", {"B0.esm"}, 0x800, "Renamed", 7);  // later source: new name (tag Names) and value 7 (no Stats tag)
    plug(L"S3.esp", {"B0.esm"}, 0x800, "Thing", 9);    // loads last, not a source: the winner
    plug(L"S4.esp", {"B0.esm"}, 0x800, "Other", 1);    // a source that is not loaded
    bt::Table table;
    std::string err;
    CHECK(table.Parse("tag,record,field,flag_bit,mode\nStats,MISC,DATA.value,,default\nNames,MISC,FULL,,default\n", &err));
    bp::Config cfg;
    cfg.data = dir.wstring();
    cfg.loadOrder = {"B0.esm", "S1.esp", "S2.esp", "S3.esp"};
    cfg.allOrder = {"B0.esm", "S1.esp", "S2.esp", "S3.esp", "S4.esp"};
    cfg.tags["S1.esp"] = {"Stats"};
    cfg.tags["S2.esp"] = {"Names"};
    cfg.tags["S4.esp"] = {"Names"};
    bp::Predictor p(g_catalog, table, cfg);
    CHECK(p.Run({}, &err));
    const auto& recs = p.records();
    auto it = recs.find("b0.esm:000800");
    CHECK(it != recs.end() && it->second.winnerPlugin == "s3.esp");
    if (it != recs.end()) {
        std::string stats, names;
        for (const auto& f : it->second.fields) {
            if (f.tag == "Stats") stats = f.source + "=" + std::to_string(f.value[0].AsInt());
            if (f.tag == "Names") names = f.source + "=" + f.value[0].AsString();
        }
        CHECK(stats == "s1.esp=5");      // S2 carries no Stats tag, S3 is the winner but not a source
        CHECK(names == "s4.esp=Other");  // S4 is later in the load order file than S2: its name replaces S2's (a source that is not loaded still counts)
    }
    // The importer list limits the sources.
    bp::Config c2 = cfg;
    c2.sources["Stats"] = {"S1.esp"};
    c2.sources["Names"] = {"S2.esp"};
    bp::Predictor p2(g_catalog, table, c2);
    CHECK(p2.Run({}, &err));
    auto it2 = p2.records().find("b0.esm:000800");
    CHECK(it2 != p2.records().end());
    if (it2 != p2.records().end())
        for (const auto& f : it2->second.fields)
            if (f.tag == "Names") CHECK(f.source == "s2.esp");
    // The config file.
    bp::Config c3;
    CHECK(bp::LoadConfigJson(R"({"loadOrder":["A.esm","B.esp"],"tags":{"B.esp":["Names"]},"importers":{"Names":{"sources":["B.esp"]},"Stats":{}},"excluded":["X.esp"],"mergers315":false})", &c3, &err));
    CHECK(c3.loadOrder.size() == 2 && c3.tags.count("b.esp") && c3.sources["Names"].size() == 1 && c3.importers.count("Stats") && !c3.mergers315 && c3.excluded.count("x.esp"));
    CHECK(bp::PatchOmitsField("CELL", "XCLW", SM(R"({"DATA":[{"flags":1}]})")) && !bp::PatchOmitsField("CELL", "XCLW", SM(R"({"DATA":[{"flags":0}]})")) &&
          !bp::PatchOmitsField("CELL", "FULL", SM(R"({"DATA":[{"flags":1}]})")));
    CHECK(bp::ImporterOfTag("Invent.Add") == "Inventory" && bp::ImporterOfTag("Actors.Factions") == "Actors.Factions" && bp::ImporterOfTag("NoMerge").empty());
}

// ---- bashed patch predictor: list merges, spells and AI packages, FormID skip, graphics write rule, comparison states, runner order ----

Bytes NpcFull(uint32_t id, std::initializer_list<std::pair<const char*, uint32_t>> ids, uint32_t acbsFlags = 0) {
    Bytes b = Join({Sub("EDID", Str("Npc")), Sub("ACBS", AcbsOf(acbsFlags, 1))});
    for (const auto& e : ids) b = Join({b, Sub(e.first, IdBytes(e.second))});
    return Rec("NPC_", 0, id, b);
}

void WritePlug(const std::filesystem::path& f, std::initializer_list<const char*> masters, std::vector<std::pair<const char*, Bytes>> tops, bool esm = false) {
    Bytes b = Tes4Of(esm || masters.size() == 0 ? 1 : 0, masters);
    for (const auto& t : tops) b = Join({b, Top(t.first, t.second)});
    WriteBytes(f, b);
}

std::vector<std::string> SplitCsvLine(const std::string& l) {
    std::vector<std::string> o;
    std::string cur;
    bool q = false;
    for (char c : l) {
        if (c == '"') q = !q;
        else if (c == ',' && !q) o.push_back(cur), cur.clear();
        else cur += c;
    }
    o.push_back(cur);
    return o;
}

void TestBashedPatchModels() {
    namespace bp = skqe::bashpatch;
    std::error_code ec;
    auto dir = TestTemp() / L"bashpatch_models";
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir);
    std::string err;
    auto predict = [&](const std::string& csv, bp::Config cfg, bp::Predictor** keep = nullptr) {
        auto* t = new bt::Table();
        if (!t->Parse(csv, &err)) printf("table: %s\n", err.c_str());
        cfg.data = dir.wstring();
        static std::vector<std::unique_ptr<bt::Table>> tables;
        tables.emplace_back(t);
        auto* p = new bp::Predictor(g_catalog, *t, cfg);
        if (!p->Run({}, &err)) printf("run: %s\n", err.c_str());
        (void)keep;
        return std::unique_ptr<bp::Predictor>(p);
    };

    // 1. The version 315 list merge: removal by key, a change goes to the end, an addition only while the key is absent.
    WritePlug(dir / L"B0.esm", {}, {{"CONT", Join({ContRec(0x800, "Box", {Cnto(0x10, 1), Cnto(0x11, 1), Cnto(0x12, 1)})})}});
    WritePlug(dir / L"S1.esp", {"B0.esm"}, {{"CONT", ContRec(0x800, "Box", {Cnto(0x11, 1), Cnto(0x12, 2), Cnto(0x13, 1)})}});
    WritePlug(dir / L"S2.esp", {"B0.esm"}, {{"CONT", ContRec(0x800, "Box", {Cnto(0x10, 1), Cnto(0x11, 1), Cnto(0x12, 1), Cnto(0x13, 1)})}});
    WritePlug(dir / L"W.esp", {"B0.esm"}, {{"CONT", ContRec(0x800, "Box", {Cnto(0x10, 1), Cnto(0x11, 1), Cnto(0x12, 1)})}});
    const std::string inv = "tag,record,field,flag_bit,mode\nInvent.Add,CONT,CNTO,,entry_add\nInvent.Remove,CONT,CNTO,,entry_remove\nInvent.Change,CONT,CNTO,,entry_change\n";
    bp::Config c1;
    c1.loadOrder = {"B0.esm", "S1.esp", "S2.esp", "W.esp"};
    c1.tags["S1.esp"] = {"Invent.Add", "Invent.Remove", "Invent.Change"};
    c1.tags["S2.esp"] = {"Invent.Add"};
    auto p1 = predict(inv, c1);
    auto it = p1->records().find("b0.esm:000800");
    CHECK(it != p1->records().end());
    if (it != p1->records().end()) {
        CHECK(it->second.fields.size() == 1 && it->second.fields[0].list);
        const auto& v = it->second.fields[0].value;
        // [11, 12 x2, 13]: 10 removed, 12 replaced by its changed entry at the end of the kept ones, 13 added once (S2's addition finds the key)
        CHECK(v.size() == 3 && v[0].Items()[0].AsString() == "b0.esm:000011" && v[1].Items()[0].AsString() == "b0.esm:000012" && v[1].Items()[1].AsInt() == 2 &&
              v[2].Items()[0].AsString() == "b0.esm:000013");
    }
    // The newer merge (by entry and count) adds the second 13 that S2 brings.
    bp::Config c1d = c1;
    c1d.mergers315 = false;
    auto p1d = predict(inv, c1d);
    auto itd = p1d->records().find("b0.esm:000800");
    CHECK(itd != p1d->records().end() && itd->second.fields.size() == 1);

    // 2. Actor spells and AI packages: merged by position, the order of AI packages kept.
    WritePlug(dir / L"B1.esm", {}, {{"NPC_", Join({NpcFull(0x800, {{"SPLO", 0x20}, {"SPLO", 0x21}, {"PKID", 0x30}, {"PKID", 0x31}})})}});
    WritePlug(dir / L"T1.esp", {"B1.esm"}, {{"NPC_", NpcFull(0x800, {{"SPLO", 0x20}, {"SPLO", 0x22}, {"PKID", 0x31}, {"PKID", 0x30}, {"PKID", 0x32}})}});
    WritePlug(dir / L"V.esp", {"B1.esm"}, {{"NPC_", NpcFull(0x800, {{"SPLO", 0x20}, {"SPLO", 0x21}, {"PKID", 0x30}, {"PKID", 0x31}})}});
    const std::string sp = "tag,record,field,flag_bit,mode\nActors.Spells,NPC_,SPLO,,winner\nActors.AIPackages,NPC_,PKID,,winner\n";
    bp::Config c2;
    c2.loadOrder = {"B1.esm", "T1.esp", "V.esp"};
    c2.tags["T1.esp"] = {"Actors.Spells", "Actors.AIPackages"};
    auto p2 = predict(sp, c2);
    auto it2 = p2->records().find("b1.esm:000800");
    CHECK(it2 != p2->records().end());
    if (it2 != p2->records().end()) {
        std::string spells, pkgs;
        for (const auto& f : it2->second.fields) {
            std::string& o = f.field == "SPLO" ? spells : pkgs;
            for (const auto& e : f.value) o += e.AsString().substr(e.AsString().size() - 2) + " ";
        }
        CHECK(spells == "20 22 ");        // the source's list: its 22 replaces the master's 21
        CHECK(pkgs == "31 30 32 ");       // positions of the source kept
    }

    // 3. The FormID skip: a FormID attribute pointing into a plugin that is not loaded skips the record for the whole importer.
    WritePlug(dir / L"X.esp", {}, {{"MISC", MiscRec(0x800, "X", "X", 1, 1.0f)}});
    WritePlug(dir / L"B2.esm", {}, {{"NPC_", Join({NpcFull(0x801, {{"CNAM", 0x40}, {"RNAM", 0x41}}), NpcFull(0x802, {{"CNAM", 0x40}, {"RNAM", 0x41}})})}});
    WritePlug(dir / L"U1.esp", {"B2.esm", "X.esp"},
              {{"NPC_", Join({NpcFull(0x801, {{"CNAM", 0x01000050}, {"RNAM", 0x43}}), NpcFull(0x802, {{"CNAM", 0x40}, {"RNAM", 0x43}})})}});
    WritePlug(dir / L"V2.esp", {"B2.esm"},
              {{"NPC_", Join({NpcFull(0x801, {{"CNAM", 0x40}, {"RNAM", 0x41}}), NpcFull(0x802, {{"CNAM", 0x40}, {"RNAM", 0x41}})})}});
    const std::string fid = "tag,record,field,flag_bit,mode,fid\nNPC.Class,NPC_,CNAM,,default,1\nNPC.Race,NPC_,RNAM,,default,\n";
    bp::Config c3;
    c3.loadOrder = {"B2.esm", "U1.esp", "V2.esp"};  // X.esp is not loaded
    c3.tags["U1.esp"] = {"NPC.Class", "NPC.Race"};
    auto p3 = predict(fid, c3);
    CHECK(p3->records().count("b2.esm:000801") == 0);  // skipped: CNAM points into X.esp
    CHECK(p3->records().count("b2.esm:000802") == 1);  // RNAM alone is carried

    // 4. Graphics: a record is written only when a field differs ignoring case.
    WritePlug(dir / L"B3.esm", {}, {{"MISC", Join({MiscRec(0x800, "A", "Thing", 1, 1.0f), MiscRec(0x801, "B", "Thing", 1, 1.0f)})}});
    WritePlug(dir / L"G1.esp", {"B3.esm"}, {{"MISC", Join({MiscRec(0x800, "A", "THING", 1, 1.0f), MiscRec(0x801, "B", "Other", 1, 1.0f)})}});
    WritePlug(dir / L"G2.esp", {"B3.esm"}, {{"MISC", Join({MiscRec(0x800, "A", "Thing", 1, 1.0f), MiscRec(0x801, "B", "Thing", 1, 1.0f)})}});
    bp::Config c4;
    c4.loadOrder = {"B3.esm", "G1.esp", "G2.esp"};
    c4.tags["G1.esp"] = {"Graphics"};
    auto p4 = predict("tag,record,field,flag_bit,mode\nGraphics,MISC,FULL,,default\n", c4);
    CHECK(p4->records().count("b3.esm:000800") == 0 && p4->records().count("b3.esm:000801") == 1);

    // 5. Records only inactive plugins hold: only the list mergers write them.
    WritePlug(dir / L"I1.esp", {}, {{"MISC", MiscRec(0x800, "N", "New", 1, 1.0f)}});
    WritePlug(dir / L"I2.esp", {"I1.esp"}, {{"MISC", MiscRec(0x800, "N", "New", 9, 1.0f)}});
    bp::Config c5;
    c5.loadOrder = {};
    c5.allOrder = {"I1.esp", "I2.esp"};
    c5.tags["I2.esp"] = {"Stats"};
    auto p5 = predict("tag,record,field,flag_bit,mode\nStats,MISC,DATA.value,,default\n", c5);
    CHECK(p5->records().empty());

    // 6. A source with a master that cannot be read is marked.
    WritePlug(dir / L"M9.esp", {"Gone.esm"}, {{"MISC", MiscRec(0x00000800, "M", "M", 3, 1.0f)}});
    bp::Config c6;
    c6.loadOrder = {"B3.esm", "M9.esp", "G2.esp"};
    c6.tags["M9.esp"] = {"Graphics"};
    auto p6 = predict("tag,record,field,flag_bit,mode\nGraphics,MISC,FULL,,default\n", c6);
    bool anyMsg = false;
    for (const auto& m : p6->messages()) anyMsg = anyMsg || m.find("m9.esp") != std::string::npos;
    CHECK(anyMsg);

    // 7. The load order is checked.
    bp::Config bad;
    bad.loadOrder = {"S1.esp", "Skyrim.esm"};
    std::string oerr;
    CHECK(!bp::ValidateOrder(bad, &oerr) && !oerr.empty());
    bp::Config bad2;
    bad2.loadOrder = {"B0.esm", "S1.esp"};
    bad2.allOrder = {"S1.esp", "B0.esm"};
    CHECK(!bp::ValidateOrder(bad2, &oerr));
    bp::Config good;
    good.loadOrder = {"B0.esm", "S1.esp"};
    good.allOrder = {"B0.esm", "X.esp", "S1.esp"};
    CHECK(bp::ValidateOrder(good, &oerr));
    {
        bp::Config noSky;
        noSky.data = dir.wstring();
        WritePlug(dir / L"Skyrim.esm", {}, {{"MISC", MiscRec(0x800, "S", "S", 1, 1.0f)}});
        noSky.loadOrder = {"B0.esm"};
        CHECK(!bp::ValidateOrder(noSky, &oerr));  // the Data folder has Skyrim.esm: a game order starts with it
        std::filesystem::remove(dir / L"Skyrim.esm");
    }
    // LoadOrderFromFiles: the base masters first, then the active lines, the inactive ones in allOrder after the line before them.
    WritePlug(dir / L"Update.esm", {}, {{"MISC", MiscRec(0x800, "U", "U", 1, 1.0f)}});
    WritePlug(dir / L"Skyrim.esm", {}, {{"MISC", MiscRec(0x800, "S", "S", 1, 1.0f)}});
    WriteText(dir / L"plugins.txt", "*B0.esm\nOff.esp\n*S1.esp\n");
    bp::Config lf;
    lf.data = dir.wstring();
    CHECK(bp::LoadOrderFromFiles((dir / L"plugins.txt").wstring(), &lf, &oerr));
    CHECK(lf.loadOrder.size() >= 3 && lf.loadOrder[0] == "Skyrim.esm");
    size_t ib = 0, io = 0, is = 0;
    for (size_t i = 0; i < lf.allOrder.size(); ++i) {
        if (lf.allOrder[i] == "B0.esm") ib = i;
        if (lf.allOrder[i] == "Off.esp") io = i;
        if (lf.allOrder[i] == "S1.esp") is = i;
    }
    CHECK(io == ib + 1 && is == io + 1 && bp::ValidateOrder(lf, &oerr));
    std::filesystem::remove(dir / L"Skyrim.esm");
    std::filesystem::remove(dir / L"Update.esm");

    // 8. ComparePatch: every state.
    WritePlug(dir / L"C0.esm", {},
              {{"MISC", Join({MiscRec(0x800, "A", "A", 1, 1.0f), MiscRec(0x801, "B", "B", 1, 1.0f), MiscRec(0x802, "C", "C", 1, 1.0f), MiscRec(0x803, "D", "D", 1, 1.0f),
                              MiscRec(0x804, "E", "E", 1, 1.0f)})},
               {"NPC_", Join({NpcFull(0x900, {}, 0), NpcFull(0x901, {{"PKID", 0x30}, {"PKID", 0x31}})})}});
    WritePlug(dir / L"C1.esp", {"C0.esm"},
              {{"MISC", Join({MiscRec(0x800, "A", "A", 5, 1.0f), MiscRec(0x801, "B", "B", 5, 1.0f), MiscRec(0x802, "C", "C", 1, 1.0f), MiscRec(0x803, "D", "D", 5, 1.0f),
                              MiscRec(0x804, "E", "E", 5, 1.0f)})},
               {"NPC_", NpcFull(0x901, {{"PKID", 0x31}, {"PKID", 0x30}, {"PKID", 0x32}})}});
    WritePlug(dir / L"CW.esp", {"C0.esm"},
              {{"MISC", Join({MiscRec(0x800, "A", "A", 1, 1.0f), MiscRec(0x801, "B", "B", 1, 1.0f), MiscRec(0x802, "C", "C", 1, 1.0f), MiscRec(0x803, "D", "D", 1, 1.0f),
                              MiscRec(0x804, "E", "E", 1, 1.0f)})},
               {"NPC_", NpcFull(0x901, {{"PKID", 0x30}, {"PKID", 0x31}})}});
    WritePlug(dir / L"PATCH.esp", {"C0.esm"},
              {{"MISC", Join({MiscRec(0x800, "A", "A", 5, 1.0f), MiscRec(0x802, "C", "C", 7, 1.0f), MiscRec(0x803, "D", "D", 6, 1.0f), MiscRec(0x804, "E", "E", 1, 1.0f)})},
               {"NPC_", Join({NpcFull(0x900, {}, 0x10), NpcFull(0x901, {{"PKID", 0x30}, {"PKID", 0x31}, {"PKID", 0x32}})})}});
    bt::Table t8;
    CHECK(t8.Parse("tag,record,field,flag_bit,mode\nStats,MISC,DATA.value,,default\nActors.ACBS,NPC_,ACBS.flags,3,flag_bits\nActors.AIPackages,NPC_,PKID,,winner\n", &err));
    bp::Config c8;
    c8.data = dir.wstring();
    c8.loadOrder = {"C0.esm", "C1.esp", "CW.esp"};
    c8.tags["C1.esp"] = {"Stats", "Actors.AIPackages"};
    bp::CompareResult res;
    auto outDir = TestTemp() / L"bashpatch_models_out";
    std::filesystem::remove_all(outDir, ec);
    CHECK(bp::ComparePatch(g_catalog, t8, c8, (dir / L"PATCH.esp").wstring(), outDir.wstring(), &res));
    Bytes sl = ReadBytes(outDir / L"slots.csv");
    std::string slText(sl.begin(), sl.end());
    std::map<std::string, std::string> state;  // key|field -> state
    {
        size_t at = 0;
        while (at < slText.size()) {
            size_t e = slText.find('\n', at);
            if (e == std::string::npos) e = slText.size();
            auto c = SplitCsvLine(slText.substr(at, e - at));
            if (c.size() > 8) state[c[0] + "|" + c[5]] = c[7];
            at = e + 1;
        }
    }
    CHECK(state["c0.esm:000800|DATA.value"] == "match");
    CHECK(state["c0.esm:000801|DATA.value"] == "record_missing");
    CHECK(state["c0.esm:000802|DATA.value"] == "patch_only");
    CHECK(state["c0.esm:000803|DATA.value"] == "differs");
    CHECK(state["c0.esm:000804|DATA.value"] == "not_in_patch");
    CHECK(state["c0.esm:000901|PKID"] == "order_only");
    CHECK(state["c0.esm:000900|ACBS.flags"] == "patch_only_uncovered");  // bit 5 of the flags: the rule carries bit 3 only
    CHECK(slText.find("uncovered member") != std::string::npos);
}

// RunProfiles hands the results over in input order, a slow first plugin included, and survives a sink that throws.
void TestRunProfilesOrder() {
    std::error_code ec;
    auto dir = TestTemp() / L"runprofiles";
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir);
    std::vector<std::wstring> files;
    Bytes big;
    for (uint32_t i = 0; i < 3000; ++i) big = Join({big, MiscRec(0x800 + i, "Thing", "Thing", 1, 1.0f)});
    WriteBytes(dir / L"A0.esp", Join({Tes4Of(1, {}), Top("MISC", big)}));
    files.push_back((dir / L"A0.esp").wstring());
    for (int i = 1; i < 12; ++i) {
        std::wstring n = L"A" + std::to_wstring(i) + L".esp";
        WriteBytes(dir / n, Join({Tes4Of(1, {}), Top("MISC", MiscRec(0x800, "Thing", "Thing", i, 1.0f))}));
        files.push_back((dir / n).wstring());
    }
    Options o = ProfOptions(dir);
    o.itm = false;
    std::vector<size_t> order;
    skqe::profile::RunProfiles(g_catalog, o, files, 4, [&](size_t i, Profile& p, bool ok, const std::string&) {
        order.push_back(i);
        if (!ok || p.name.empty()) order.push_back(9999);
    });
    CHECK(order.size() == 12);
    for (size_t i = 0; i < order.size(); ++i) CHECK(order[i] == i);
    std::string sinkErr;
    size_t seen = 0;
    skqe::profile::RunProfiles(g_catalog, o, files, 3, [&](size_t i, Profile&, bool, const std::string&) {
        ++seen;
        if (i == 2) throw std::runtime_error("table full");
    }, &sinkErr);
    CHECK(seen == 12 && sinkErr.find("table full") != std::string::npos);
}

// skqe-w profile --threads and --list: the tables do not depend on the thread count.
void TestProfileThreadsCli() {
    auto data = g_profDir;
    std::error_code ec;
    auto o1 = TestTemp() / L"profile_t1", o4 = TestTemp() / L"profile_t4";
    std::filesystem::remove_all(o1, ec);
    std::filesystem::remove_all(o4, ec);
    WriteText(TestTemp() / L"profile_list.txt", (data / L"P.esp").string() + "\n" + (data / L"M2.esm").string() + "\n" + (data / L"M1.esm").string() + "\n");
    std::string a = RunSkqeedit(L"profile --list " + Q(TestTemp() / L"profile_list.txt") + L" --data " + Q(data) + L" --no-itm --threads 1 --out " + Q(o1));
    std::string b = RunSkqeedit(L"profile --list " + Q(TestTemp() / L"profile_list.txt") + L" --data " + Q(data) + L" --no-itm --threads 4 --out " + Q(o4));
    CHECK(a.find("3 plugin(s) read") != std::string::npos && b.find("3 plugin(s) read") != std::string::npos);
    for (const wchar_t* f : {L"types.csv", L"signatures.csv", L"masters.csv", L"tags.csv", L"evidence.csv"}) {
        Bytes x = ReadBytes(o1 / f), y = ReadBytes(o4 / f);
        CHECK(!x.empty() && x == y);
    }
    // plugins.csv: the last column is the time
    auto strip = [](Bytes bt) {
        std::string t(bt.begin(), bt.end()), out;
        size_t at = 0;
        while (at < t.size()) {
            size_t e = t.find('\n', at);
            if (e == std::string::npos) e = t.size();
            std::string l = t.substr(at, e - at);
            out += l.substr(0, l.rfind(',')) + "\n";
            at = e + 1;
        }
        return out;
    };
    CHECK(strip(ReadBytes(o1 / L"plugins.csv")) == strip(ReadBytes(o4 / L"plugins.csv")));
}

// ---- plugins that are not scanned as subjects (src/plugin_skip.h) ----

Bytes Tes4Info(uint32_t flags, const char* author, const char* description) {
    Bytes b = Sub("HEDR", Hedr(1.71f, 0, 0x900));
    if (author) b = Join({b, Sub("CNAM", Str(author))});
    if (description) b = Join({b, Sub("SNAM", Str(description))});
    return Rec("TES4", flags, 0, b);
}

void TestSkipClassify() {
    using namespace skqe::profile;
    // The data file: exactly the 80 Bethesda plugins, the five base masters among them.
    CHECK(BethesdaPluginNames().size() == 80);
    for (const char* n : {"skyrim.esm", "update.esm", "dawnguard.esm", "hearthfires.esm", "dragonborn.esm", "ccbgssse002-exoticarrows.esl", "_resourcepack.esl", "ccafdsse001-dwesanctuary.esm"})
        CHECK(BethesdaPluginNames().count(n) == 1);
    CHECK(BethesdaPluginNames().count("ctda_test.esp") == 0);
    // Every one of them is skipped, in any letter case; the same file under another name is not.
    for (const auto& n : BethesdaPluginNames()) {
        CHECK(ClassifyHeader(n, "", "", false).reason == "bethesda plugin");
        std::string up = n;
        for (auto& c : up) c = static_cast<char>(toupper(static_cast<unsigned char>(c)));
        CHECK(ClassifyHeader(up, "Bethesda", "", false).reason == "bethesda plugin");
        CHECK(ClassifyHeader(n, "", "", true).reason.empty());  // --include-bethesda
    }
    CHECK(ClassifyHeader("Skyrim.esm.bak.esp", "", "", false).reason.empty());
    CHECK(ClassifyHeader("MyMod.esp", "me", "", false).reason.empty());
    // A Bashed Patch: by author, whatever the name; the name alone only gets a note.
    CHECK(ClassifyHeader("Renamed Thing.esp", "BASHED PATCH", "", false).reason == "bashed patch");
    CHECK(ClassifyHeader("Renamed Thing.esp", "Bashed Patch", "", false).reason.empty());  // exact, as Wrye Bash tests it
    CHECK(ClassifyHeader("Renamed Thing.esp", " BASHED PATCH ", "", false).reason.empty());
    CHECK(ClassifyHeader("Bashed Patch, 0.esp", "BASHED PATCH", "", true).reason == "bashed patch");
    {
        SkipInfo si = ClassifyHeader("Bashed Patch, 3.esp", "Somebody", "", false);
        CHECK(si.reason.empty() && si.note.find("Bashed Patch") != std::string::npos && si.note.find("Somebody") != std::string::npos);
        CHECK(ClassifyHeader("bashed patch, 12.ESP", "x", "", false).note.size() > 0);
        CHECK(ClassifyHeader("Bashed Patch, x.esp", "x", "", false).note.empty());
        CHECK(ClassifyHeader("Bashed Patch.esp", "x", "", false).note.empty());
    }
    // The description block.
    auto tags = [](const std::string& d) {
        DescriptionTags t = ParseDescriptionTags(d);
        std::string s = t.present ? "<" : "none";
        for (size_t i = 0; i < t.tags.size(); ++i) s += (i ? "|" : "") + t.tags[i];
        return t.present ? s + ">" : s;
    };
    CHECK(tags("") == "none");
    CHECK(tags("A mod. No tags here.") == "none");
    CHECK(tags("Text {{BASH:Graphics,Sound}} more") == "<Graphics|Sound>");
    CHECK(tags("{{BASH:Names}}") == "<Names>");
    CHECK(tags("{{ bash : Relev , Delev ,, Relev }}") == "<Relev|Delev>");           // case, blanks, empty names, a repeat
    CHECK(tags("{{BASH:Actors.ACBS,\n  C.Climate}}") == "<Actors.ACBS|C.Climate>");  // a line break is a blank
    CHECK(tags("{{BASH:namesx,-Names,Bogus Tag}}") == "<namesx|-Names|Bogus Tag>");  // kept as written: unknown names are kept
    CHECK(tags("{{BASH:}}") == "none");  // an empty body is no block
    CHECK(tags("{{BASH:}} {{BASH:X}}") == "<X>");  // the search goes on to a later block
    CHECK(tags("{{BASH: , }}") == "<>");  // a body with nothing in it: the author says no tags
    CHECK(tags("{{{BASH:X}}") == "<X>");  // a block starting inside a run of braces
    CHECK(ParseDescriptionTags("a {{ Bash :X,Y}} b").block == "{{ Bash :X,Y}}");
    CHECK(tags("{{BASH:X}} and {{BASH:Y}}") == "<X>");  // the first block counts
    CHECK(tags("{{BASH:A,B") == "none");                // not closed
    CHECK(tags("{{BASH:A,B}") == "none");               // one brace
    CHECK(tags("{{BASH A,B}}") == "none");              // no colon
    CHECK(tags("{BASH:A}") == "none");
    CHECK(tags("{{BASHES:A}}") == "none");
    CHECK(tags("{{BASH:A {{BASH:B}}") == "<A {{BASH:B>");  // [^}]* runs to the first }
    CHECK(tags("{{BASH A}} then {{BASH:Z}}") == "<Z>");     // a well-formed block counts after a malformed one
    {
        SkipInfo si = ClassifyHeader("T.esp", "me", "x {{BASH:Graphics,Sound}}", false);
        CHECK(si.reason == "tags in description" && si.tags.size() == 2 && si.tags[0] == "Graphics" && si.tags[1] == "Sound");
        // a block does not hide a Bashed Patch or a Bethesda name
        CHECK(ClassifyHeader("T.esp", "BASHED PATCH", "{{BASH:Names}}", false).reason == "bashed patch");
        CHECK(ClassifyHeader("Skyrim.esm", "", "{{BASH:Names}}", false).reason == "bethesda plugin");
    }
}

void TestResolveDescriptionTags() {
    using namespace skqe::profile;
    const auto known = [](const std::string& t) {
        const auto& names = RealTable().tags();
        return IsWryeBashSseTag(t);
    };
    // kept|dropped|splits. A split name is a placeholder [Name] in the order written and is listed with its SSE successors; deprecated names are in dropped.
    auto show = [&](std::vector<std::string> w) {
        const ResolvedTags r = ResolveDescriptionTags(w, known);
        std::string s;
        for (const auto& k : r.kept) s += (k.split ? "[" + k.from + "]" : k.tag + (k.from.empty() ? "" : "<" + k.from)) + ";";
        s += "|";
        for (const auto& d : r.dropped) s += d.name + ":" + d.why + ";";
        s += "|";
        for (const auto& st : r.splits) {
            s += st.from + ">";
            for (size_t i = 0; i < st.known.size(); ++i) s += (i ? "," : "") + st.known[i];
            s += ";";
        }
        return s;
    };
    CHECK(show({"Names", "Graphics"}) == "Names;Graphics;||");
    CHECK(show({"Invent"}) == "[Invent];||Invent>Invent.Add,Invent.Remove;");
    CHECK(show({"Invent", "Invent", "Names"}) == "[Invent];Names;||Invent>Invent.Add,Invent.Remove;");  // each once
    CHECK(show({"Invent", "Invent.Add"}) == "[Invent];Invent.Add;||Invent>Invent.Add,Invent.Remove;");  // a current name the author wrote stays his
    CHECK(show({"Factions"}) == "[Factions];||Factions>Actors.Factions.Add,Actors.Factions.Change,Actors.Factions.Remove;");
    CHECK(show({"Actors.Factions", "Names"}) ==
          "[Actors.Factions];Names;||Actors.Factions>Actors.Factions.Add,Actors.Factions.Change,Actors.Factions.Remove;");
    CHECK(show({"InventOnly"}) == "[InventOnly];|IIM (from InventOnly):unknown tag;|InventOnly>Invent.Add,Invent.Remove;");  // IIM is Oblivion's tag
    CHECK(show({"NpcFaces"}) == "[NpcFaces];|NPC.Eyes (from NpcFaces):unknown tag;NPC.Hair (from NpcFaces):unknown tag;NPC.FaceGen (from NpcFaces):unknown tag;|NpcFaces>;");
    CHECK(show({"R.Relations"}).find("[R.Relations];|R.Relations.Add (from R.Relations):unknown tag;") == 0);
    CHECK(show({"IIM"}) == "|IIM:unknown tag;|");
    CHECK(show({"Relations"}) == "[Relations];||Relations>Relations.Add,Relations.Change;");
    // one successor: a rename in place
    CHECK(show({"Derel"}) == "Relations.Remove<Derel;||");
    CHECK(show({"C.GridFlags"}) == "C.ForceHideLand<C.GridFlags;||");
    CHECK(show({"Actors.Perks.Add", "Actors.Perks.Change", "Actors.Perks.Remove"}) == "NPC.Perks.Add<Actors.Perks.Add;NPC.Perks.Change<Actors.Perks.Change;NPC.Perks.Remove<Actors.Perks.Remove;||");
    CHECK(show({"Body-Size-F", "Voice-M", "Names"}) == "R.Body-Size-F<Body-Size-F;R.Voice-M<Voice-M;Names;||");
    CHECK(show({"Derel", "Relations.Remove"}) == "Relations.Remove<Derel;||");  // the renamed tag and the written one are one
    CHECK(show({"Merge", "ScriptContents"}) == "|Merge:removed by Wrye Bash;ScriptContents:removed by Wrye Bash;|");
    {
        const ResolvedTags r = ResolveDescriptionTags({"Merge", "Names", "ScriptContents", "Merge"}, known);
        CHECK(r.deprecated.size() == 3 && r.deprecated[0] == "Merge" && r.deprecated[1] == "ScriptContents" && r.deprecated[2] == "Merge");
    }
    CHECK(show({"Hair"}) == "|R.Hair (from Hair):unknown tag;|");  // the successor is not a Skyrim tag
    CHECK(show({"Deactivate", "NoMerge", "Filter", "MustBeActiveIfImported"}) == "Deactivate;NoMerge;Filter;MustBeActiveIfImported;||");
    {  // the list is Wrye Bash's 74 SSE tags and every tag of the table is on it
        size_t n = 0;
        for (const auto& t : RealTable().tags()) {
            CHECK(IsWryeBashSseTag(t));
            ++n;
        }
        CHECK(n == 70 && !IsWryeBashSseTag("IIM") && IsWryeBashSseTag("Invent.Add") && !IsWryeBashSseTag("invent.add"));
    }
    CHECK(show({"invent", "C.Region", "-Names"}) == "|invent:unknown tag;C.Region:unknown tag;-Names:unknown tag;|");
    CHECK(show({}) == "||");
}

void TestSkipsEndToEnd() {
    std::error_code ec;
    auto dir = TestTemp() / L"skips_e2e";
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir);
    const Bytes body = Top("MISC", MiscRec(0x800, "Thing", "Thing", 1, 1.0f));
    // A Bethesda base master name, a CC .esl, a Bashed Patch by author under another name, a patch named like one with another
    // author, a description with tags (two unknown), a description with a malformed block, an empty block, a plain plugin.
    WriteBytes(dir / L"Skyrim.esm", Join({Tes4Info(1, "Bethesda", ""), body}));
    WriteBytes(dir / L"ccbgssse002-exoticarrows.esl", Join({Tes4Info(0x201, "Bethesda", ""), body}));
    WriteBytes(dir / L"My Bash.esp", Join({Tes4Info(0, "BASHED PATCH", "Bashed patch made by Wrye Bash"), body}));
    WriteBytes(dir / L"Bashed Patch, 1.esp", Join({Tes4Info(0, "Not Wrye", ""), body}));
    WriteBytes(dir / L"Described.esp", Join({Tes4Info(0, "me", "Does things. {{BASH:Graphics,Invent,Sound,Bogus.Tag,Deactivate,Merge,Body-F,invent}}"), body}));
    WriteBytes(dir / L"Broken Block.esp", Join({Tes4Info(0, "me", "{{BASH:Graphics"), body}));
    WriteBytes(dir / L"Empty Block.esp", Join({Tes4Info(0, "me", "{{BASH: }}"), body}));
    WriteBytes(dir / L"Plain.esp", Join({Tes4Info(0, "me", "nothing"), body}));
    std::vector<std::wstring> files;
    for (const wchar_t* n : {L"Plain.esp", L"Skyrim.esm", L"ccbgssse002-exoticarrows.esl", L"My Bash.esp", L"Bashed Patch, 1.esp", L"Described.esp", L"Broken Block.esp", L"Empty Block.esp"})
        files.push_back((dir / n).wstring());
    Options o = ProfOptions(dir);
    o.itm = false;
    for (unsigned threads : {1u, 4u}) {
        std::vector<std::string> reasons(files.size());
        std::vector<std::string> tagText(files.size());
        std::vector<size_t> order;
        skqe::profile::RunProfiles(g_catalog, o, files, threads, [&](size_t i, Profile& p, bool ok, const std::string&) {
            CHECK(ok);
            order.push_back(i);
            reasons[i] = p.skipReason;
            for (const auto& t : p.tags) tagText[i] += t.tag + ";";
            if (!p.skipReason.empty()) CHECK(p.records == 0 && p.masters.empty());  // not read
            if (p.name == "Described.esp") {
                // Wrye Bash's reading: Invent was split (Invent.Add, Invent.Remove): not carried forward, the plugin is scanned for them (this one has no master:
                // nothing is found); Merge is a removed tag, Body-F becomes R.Body-F which Skyrim has no tag for, Bogus.Tag and the lower-case invent are
                // unknown: dropped. The evidence keeps the block and says what was dropped or split.
                CHECK(p.tagSource == "description" && p.tags.size() == 3 && p.tags[0].evidence.size() == 1);
                CHECK(p.tags[0].tag == "Graphics" && p.tags[1].tag == "Sound" && p.tags[2].tag == "Deactivate" && p.tags[1].source == "description");
                CHECK(p.tags[0].evidence[0].ev.what == "author's tag" && p.tags[0].evidence[0].ev.newValue == "Graphics" &&
                      p.tags[0].evidence[0].ev.oldValue == "{{BASH:Graphics,Invent,Sound,Bogus.Tag,Deactivate,Merge,Body-F,invent}}");
                CHECK(p.possible.size() == 5 && p.possible[0].tag == "Bogus.Tag" && p.possible[0].evidence[0].ev.what == "dropped: unknown tag" &&
                      p.possible[1].tag == "Merge" && p.possible[1].evidence[0].ev.what == "dropped: removed by Wrye Bash" && p.possible[2].tag == "R.Body-F (from Body-F)" &&
                      p.possible[3].tag == "invent" && p.possible[4].tag == "Invent" && p.possible[4].evidence[0].ev.what == "split: not carried forward; scanned, none found");
                CHECK(p.deprecatedTags == std::vector<std::string>{"Merge"} && p.splits.size() == 1 && p.splits[0].from == "Invent" && p.splits[0].found.empty() && p.splits[0].scanned);
                CHECK(p.note.find("Invent -> Invent.Add, Invent.Remove: scanned, none found") != std::string::npos && p.note.find("Bogus.Tag (unknown tag)") != std::string::npos &&
                      p.note.find("Merge (removed by Wrye Bash)") != std::string::npos && p.note.find("deprecated by Wrye Bash, not carried forward: Merge") != std::string::npos);
                CHECK(BashTagsCsvRow(p) == "\"Described.esp\",\"Graphics, Sound, Deactivate\"\r\n");
            }
            if (p.name == "Bashed Patch, 1.esp") CHECK(p.skipReason.empty() && p.note.find("Not Wrye") != std::string::npos);
        });
        CHECK(order.size() == files.size());
        for (size_t i = 0; i < order.size(); ++i) CHECK(order[i] == i);
        CHECK(reasons[0].empty() && reasons[1] == "bethesda plugin" && reasons[2] == "bethesda plugin" && reasons[3] == "bashed patch");
        CHECK(reasons[4].empty() && reasons[5] == "tags in description" && reasons[6].empty() && reasons[7] == "tags in description");
        CHECK(tagText[7].empty() && tagText[5] == "Graphics;Sound;Deactivate;");
    }
    // --include-bethesda scans the Bethesda names; a Bashed Patch is still skipped.
    {
        Options o2 = o;
        o2.includeBethesda = true;
        std::vector<std::string> reasons(files.size());
        skqe::profile::RunProfiles(g_catalog, o2, files, 2, [&](size_t i, Profile& p, bool, const std::string&) {
            reasons[i] = p.skipReason;
            if (i == 1) CHECK(p.records == 1);
        });
        CHECK(reasons[1].empty() && reasons[2].empty() && reasons[3] == "bashed patch");
    }
    // skqe bash-tags: no row for a skipped plugin, the tags of the description as the row of a described one; the counts reconcile.
    {
        std::string list;
        for (const auto& f : files) list += "*" + std::filesystem::path(f).filename().string() + "\r\n";
        WriteText(dir / L"list.txt", list);
        BashTagsRun r;
        r.input = (dir / L"list.txt").wstring();
        r.data = dir.wstring();
        r.loadOrderFile = (dir / L"list.txt").wstring();
        r.threads = 3;
        BashTagsResult res;
        CHECK(RunBashTags(g_catalog, r, &res));
        // the same row whichever table the run uses (analyzer mode) and with none at all
        {
            BashTagsRun ra = r;
            ra.analyzer = true;
            BashTagsResult resA;
            CHECK(RunBashTags(g_catalog, ra, &resA));
            CHECK(resA.csv.find("\"Described.esp\",\"Graphics, Sound, Deactivate\"\r\n") != std::string::npos);
            Options none = o;
            none.tags = nullptr;
            std::vector<std::wstring> one = {(dir / L"Described.esp").wstring()};
            skqe::profile::RunProfiles(g_catalog, none, one, 1, [&](size_t, Profile& p, bool, const std::string&) {
                CHECK(BashTagsCsvRow(p) == "\"Described.esp\",\"Graphics, Sound, Deactivate\"\r\n");
            });
        }
        CHECK(res.csv == BashTagsCsvHeader() + "\"Described.esp\",\"Graphics, Sound, Deactivate\"\r\n");
        CHECK(res.read == 3 && res.failed == 0 && res.skipped == 5 && res.read + res.failed + res.skipped == files.size());
        std::map<std::string, size_t> by(res.skippedByReason.begin(), res.skippedByReason.end());
        CHECK(by["bethesda plugin"] == 2 && by["bashed patch"] == 1 && by["tags in description"] == 2);
        CHECK(res.skippedLines.size() == 5 && res.skippedLines[0] == "Skyrim.esm: bethesda plugin");
        std::string msgs;
        for (const auto& m : res.messages) msgs += m + "\n";
        CHECK(msgs.find("skipped My Bash.esp: bashed patch") != std::string::npos && msgs.find("Bogus.Tag") != std::string::npos &&
              msgs.find("Bashed Patch, 1.esp: named like a Bashed Patch") != std::string::npos);
        CHECK(msgs.find("Skyrim.esm") == std::string::npos);  // the Bethesda plugins are counted, not listed
        r.includeBethesda = true;
        BashTagsResult inc;
        CHECK(RunBashTags(g_catalog, r, &inc) && inc.skipped == 3 && inc.read == 5);
    }
    // skqe-w profile --out: the plugins table says why, the tags table has the author's tags, the summary counts them.
    {
        auto out = TestTemp() / L"skips_tables";
        std::filesystem::remove_all(out, ec);
        std::string text = RunSkqeedit(L"profile " + Q(dir / L"Skyrim.esm") + L" " + Q(dir / L"Described.esp") + L" " + Q(dir / L"Plain.esp") + L" --data " + Q(dir) +
                                       L" --no-itm --out " + Q(out));
        CHECK(text.find("1 plugin(s) read, 0 not, 2 skipped (bethesda plugin 1, tags in description 1)") != std::string::npos);
        Bytes pl = ReadBytes(out / L"plugins.csv"), tg = ReadBytes(out / L"tags.csv");
        std::string pls(pl.begin(), pl.end()), tgs(tg.begin(), tg.end());
        CHECK(pls.find(",skipped,tag_source,deprecated_tags,split_tags,split_found,renamed_tags,seconds") != std::string::npos);
        CHECK(pls.find(",bethesda plugin,") != std::string::npos && pls.find(",tags in description,description") != std::string::npos);
        CHECK(tgs.find("Described.esp") != std::string::npos && tgs.find("Graphics") != std::string::npos && tgs.find("Bogus.Tag") == std::string::npos && tgs.find("Skyrim.esm") == std::string::npos);
        Bytes ev = ReadBytes(out / L"evidence.csv");
        std::string evs(ev.begin(), ev.end());
        CHECK(evs.find("split: not carried forward") != std::string::npos && evs.find("dropped: unknown tag") != std::string::npos && evs.find("dropped: removed by Wrye Bash") != std::string::npos);
    }
}


// ---- description tags: deprecated, split and renamed names (src/plugin_skip.h, bash_tags_run.cpp) ----

Bytes Tes4Desc(const char* description) {
    Bytes b = Join({Sub("HEDR", Hedr(1.71f, 0, 0x900)), Sub("CNAM", Str("me")), Sub("SNAM", Str(description)), Sub("MAST", Str("M1.esm")), Sub("DATA", Bytes(8, 0))});
    return Rec("TES4", 0, 0, b);
}

// The body of the test plugins (master M1.esm). A: the chest gains an item (Invent.Add). B: it gains one and loses one (Invent.Add and Invent.Remove).
// C: only a coin's value changes (Stats: no Invent tag, no Actors.Factions tag).
Bytes SplitBody(char variant) {
    if (variant == 'C') return Top("MISC", MiscRec(0x00000800, "Coin", "Gold Coin", 20, 1.0f));
    std::vector<Bytes> items = variant == 'A' ? std::vector<Bytes>{Cnto(0x00000800, 1), Cnto(0x00000801, 2), Cnto(0x01000800, 1)} : std::vector<Bytes>{Cnto(0x00000800, 1), Cnto(0x01000800, 1)};
    return Join({Top("MISC", MiscRec(0x01000800, "Own", "Own", 1, 1.0f)), Top("CONT", ContRec(0x00000804, "Chest", items))});
}

std::string TagList(const Profile& p) {
    std::string s;
    for (const auto& t : p.tags) s += (s.empty() ? "" : ",") + t.tag;
    return s;
}
std::string SourceList(const Profile& p) {
    std::string s;
    for (const auto& t : p.tags) s += (s.empty() ? "" : "|") + t.source;
    return s;
}

void TestDescriptionSplitTags() {
    std::error_code ec;
    auto dir = TestTemp() / L"desc_split";
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir);
    WriteBytes(dir / L"M1.esm", M1Bytes());
    struct Item {
        const wchar_t* file;
        const char* desc;
        char variant;
    };
    const std::vector<Item> items = {
        {L"SplitA.esp", "{{BASH:Invent}}", 'A'},                                              // 0 the scan finds Invent.Add
        {L"SplitB.esp", "{{BASH:Invent}}", 'B'},                                              // 1 both successors
        {L"SplitC.esp", "{{BASH:Invent}}", 'C'},                                              // 2 none
        {L"Mix.esp", "{{BASH:Graphics,Merge,Invent,Derel,Body-Size-F,Hair,Sound}}", 'A'},     // 3 normal tags, removed, split, renamed, unknown
        {L"Explicit.esp", "{{BASH:Invent,Invent.Remove}}", 'A'},                              // 4 a successor written in full stays the author's
        {L"Explicit2.esp", "{{BASH:Invent,Invent.Remove}}", 'C'},                             // 5
        {L"Dep.esp", "{{BASH:Merge,ScriptContents,Names}}", 'C'},                             // 6 removed only: no scan
        {L"Fact.esp", "{{BASH:Factions,Names}}", 'A'},                                         // 7 successors the plugin does not fire
        {L"Plain.esp", "nothing", 'A'},                                                       // 8 scanned as before
        {L"Many.esp", "{{BASH:InventOnly,Invent,NpcFaces}}", 'B'},                            // 9 two split names with common successors; NpcFaces has no SSE successor
    };
    std::vector<std::wstring> files;
    for (const auto& it : items) {
        WriteBytes(dir / it.file, Join({Tes4Desc(it.desc), SplitBody(it.variant)}));
        files.push_back((dir / it.file).wstring());
    }
    auto checks = [&](const std::vector<Profile>& ps, bool scanning) {
        CHECK(ps.size() == items.size());
        const Profile& a = ps[0];
        CHECK(a.skipReason == "tags in description" && a.tagSource == "description");
        // rule 2: split, scanned, only what is found
        if (scanning) {
            CHECK(TagList(a) == "Invent.Add" && SourceList(a) == "detected (split from Invent)" && a.tags[0].records == 1 && !a.tags[0].evidence.empty());
            CHECK(a.tags[0].evidence[0].ev.rule == nullptr);
            CHECK(a.splits.size() == 1 && a.splits[0].from == "Invent" && a.splits[0].successors == std::vector<std::string>({"Invent.Add", "Invent.Remove"}) &&
                  a.splits[0].found == std::vector<std::string>({"Invent.Add"}) && a.splits[0].scanned);
            CHECK(BashTagsCsvRow(a) == "\"SplitA.esp\",\"Invent.Add\"\r\n");
            CHECK(a.possible.size() == 1 && a.possible[0].tag == "Invent" && a.possible[0].evidence[0].ev.what == "split: not carried forward; scanned, found Invent.Add");
            CHECK(a.note.find("Invent -> Invent.Add, Invent.Remove: scanned, found Invent.Add") != std::string::npos);
            CHECK(a.records == 0 && a.masters.empty());  // still not read as a plugin: only the successors were looked for
            CHECK(TagList(ps[1]) == "Invent.Add,Invent.Remove" && ps[1].splits[0].found.size() == 2);
            // none found: no tags
            CHECK(ps[2].tags.empty() && ps[2].splits.size() == 1 && ps[2].splits[0].found.empty() && ps[2].splits[0].scanned);
            CHECK(BashTagsCsvRow(ps[2]).empty());
            // a mix: order as written, a split name's tags in place
            const Profile& m = ps[3];
            CHECK(TagList(m) == "Graphics,Invent.Add,Relations.Remove,R.Body-Size-F,Sound");
            CHECK(SourceList(m) == "description|detected (split from Invent)|description|description|description");
            CHECK(m.tags[2].evidence[0].ev.what == "renamed from Derel");
            CHECK(m.deprecatedTags == std::vector<std::string>({"Merge"}));
            CHECK(m.renamedTags.size() == 2 && m.renamedTags[0] == std::make_pair(std::string("Derel"), std::string("Relations.Remove")));
            CHECK(BashTagsCsvRow(m) == "\"Mix.esp\",\"Graphics, Invent.Add, Relations.Remove, R.Body-Size-F, Sound\"\r\n");
            // a successor the author wrote himself is his; the scan looks only for the other
            const Profile& e = ps[4];
            CHECK(TagList(e) == "Invent.Add,Invent.Remove" && SourceList(e) == "detected (split from Invent)|description");
            CHECK(e.splits[0].successors == std::vector<std::string>({"Invent.Add"}));
            CHECK(TagList(ps[5]) == "Invent.Remove" && SourceList(ps[5]) == "description" && ps[5].splits[0].found.empty());
            // successors the plugin does not fire
            CHECK(TagList(ps[7]) == "Names" && ps[7].splits.size() == 1 && ps[7].splits[0].from == "Factions" && ps[7].splits[0].found.empty());
            // two split names with a common successor: one row; the scan sees each successor once
            const Profile& many = ps[9];
            CHECK(TagList(many) == "Invent.Add,Invent.Remove" && many.splits.size() == 3);
            CHECK(SourceList(many) == "detected (split from InventOnly, Invent)|detected (split from InventOnly, Invent)");
            CHECK(many.splits[2].from == "NpcFaces" && many.splits[2].successors.empty() && many.splits[2].scanned);
            CHECK(many.splits[0].found.size() == 2 && many.splits[1].found.size() == 2);
        } else {
            for (size_t i : {size_t(0), size_t(1), size_t(2), size_t(7)}) CHECK(ps[i].splits.size() == 1);
            CHECK(!ps[0].splits[0].scanned && ps[0].tags.empty() && ps[0].note.find("not scanned (no bash tag table)") != std::string::npos);
            CHECK(TagList(ps[3]) == "Graphics,Relations.Remove,R.Body-Size-F,Sound");
        }
        // rule 1: removed names are reported, not carried, and need no scan
        const Profile& d = ps[6];
        CHECK(TagList(d) == "Names" && d.deprecatedTags == std::vector<std::string>({"Merge", "ScriptContents"}) && d.splits.empty());
        CHECK(d.note.find("deprecated by Wrye Bash, not carried forward: Merge, ScriptContents") != std::string::npos);
        // a plugin with no block is scanned as before
        if (scanning) CHECK(ps[8].skipReason.empty() && ps[8].records == 2 && TagOf(ps[8], "Invent.Add") && TagOf(ps[8], "Invent.Add")->source.empty());
        CHECK(ps[8].splits.empty() && ps[8].deprecatedTags.empty());
    };
    auto run = [&](const Options& o, unsigned threads) {
        std::vector<Profile> ps(files.size());
        skqe::profile::RunProfiles(g_catalog, o, files, threads, [&](size_t i, Profile& p, bool ok, const std::string& e) {
            CHECK(ok && e.empty());
            ps[i] = p;
        });
        return ps;
    };
    Options o = ProfOptions(dir);
    o.itm = false;
    for (unsigned threads : {1u, 4u}) checks(run(o, threads), true);
    // analyzer-compat mode (decision): the scan uses the analyzer table's rules for the successors, its writer rule (a tag that is a substring of an earlier tag is left out)
    // is not applied to a described plugin's row, and the analyzer table has no Actors.Factions.Add/Change/Remove, so those are never found.
    {
        bt::Table compat;
        std::string e2;
        CHECK(compat.LoadAnalyzerData(&e2));
        Options oa = o;
        oa.tags = &compat;
        const std::vector<Profile> ps = run(oa, 2);
        CHECK(TagList(ps[0]) == "Invent.Add" && ps[0].tags[0].source == "detected (split from Invent)");
        CHECK(TagList(ps[1]) == "Invent.Add,Invent.Remove");
        CHECK(TagList(ps[7]) == "Names" && ps[7].splits[0].found.empty());
        CHECK(BashTagsCsvRow(ps[3]) == "\"Mix.esp\",\"Graphics, Invent.Add, Relations.Remove, R.Body-Size-F, Sound\"\r\n");
    }
    // no tag table: nothing can be scanned; the split names are reported and not carried
    {
        Options on = o;
        on.tags = nullptr;
        checks(run(on, 2), false);
    }
    // the run summary
    {
        const std::vector<Profile> ps = run(o, 3);
        DescriptionTagStats st;
        for (const auto& p : ps) st.Add(p);
        CHECK(st.described == 9 && st.deprecatedPlugins == 2 && st.deprecated["Merge"] == 2 && st.deprecated["ScriptContents"] == 1);
        CHECK(st.splitPlugins == 8 && st.renamedPlugins == 1);
        auto& inv = st.splits["Invent"];
        CHECK(inv.plugins == 7 && inv.noneFound == 2 && inv.found["Invent.Add"] == 5 && inv.found["Invent.Remove"] == 2 && inv.notScanned == 0);
        CHECK(st.splits["Factions"].plugins == 1 && st.splits["Factions"].noneFound == 1);
        std::string lines;
        for (const auto& l : st.Lines()) lines += l + "\n";
        CHECK(lines.find("9 plugin(s) with a block; deprecated tags in 2 (Merge 2, ScriptContents 1); split tags in 8; renamed tags in 1") != std::string::npos);
        CHECK(lines.find("split Invent: 7 plugin(s); found: Invent.Add 5, Invent.Remove 2, none found 2") != std::string::npos);
    }
    // skqe bash-tags: the rows and the summary
    {
        std::string list;
        for (const auto& f : files) list += "*" + std::filesystem::path(f).filename().string() + "\r\n";
        WriteText(dir / L"list.txt", list);
        BashTagsRun r;
        r.input = (dir / L"list.txt").wstring();
        r.data = dir.wstring();
        r.loadOrderFile = (dir / L"list.txt").wstring();
        r.threads = 3;
        BashTagsResult res;
        CHECK(RunBashTags(g_catalog, r, &res));
        CHECK(res.csv.find("\"SplitA.esp\",\"Invent.Add\"\r\n") != std::string::npos && res.csv.find("\"SplitC.esp\"") == std::string::npos);
        CHECK(res.csv.find("\"Mix.esp\",\"Graphics, Invent.Add, Relations.Remove, R.Body-Size-F, Sound\"\r\n") != std::string::npos);
        CHECK(res.csv.find("\"Dep.esp\",\"Names\"\r\n") != std::string::npos);
        CHECK(res.descTags.splitPlugins == 8 && res.descTags.deprecatedPlugins == 2 && res.descTags.splits["Invent"].found["Invent.Add"] == 5);
    }
    // skqe-w profile --out: the new columns, the tag source, the summary
    {
        auto out = TestTemp() / L"desc_split_tables";
        std::filesystem::remove_all(out, ec);
        std::string text = RunSkqeedit(L"profile " + Q(dir / L"Mix.esp") + L" " + Q(dir / L"SplitB.esp") + L" " + Q(dir / L"Dep.esp") + L" --data " + Q(dir) + L" --no-itm --out " + Q(out));
        CHECK(text.find("profile: description tags: 3 plugin(s) with a block; deprecated tags in 2 (Merge 2, ScriptContents 1); split tags in 2; renamed tags in 1") != std::string::npos);
        CHECK(text.find("profile:   split Invent: 2 plugin(s); found: Invent.Add 2, Invent.Remove 1") != std::string::npos);
        Bytes pl = ReadBytes(out / L"plugins.csv"), tg = ReadBytes(out / L"tags.csv");
        std::string pls(pl.begin(), pl.end()), tgs(tg.begin(), tg.end());
        CHECK(pls.find(",skipped,tag_source,deprecated_tags,split_tags,split_found,renamed_tags,seconds") != std::string::npos);
        CHECK(pls.find(",tags in description,description,Merge,Invent,Invent:Invent.Add,Derel>Relations.Remove;Body-Size-F>R.Body-Size-F,") != std::string::npos);
        CHECK(pls.find(",tags in description,description,Merge;ScriptContents,,,,") != std::string::npos);
        CHECK(tgs.find("override_records,source") != std::string::npos && tgs.find("Invent.Remove,1,,,,,detected (split from Invent)") != std::string::npos &&
              tgs.find("Graphics,0,0,0,0,0,description") != std::string::npos);
    }
}

// ---- the shared master cache (src/master_cache.h) ----

void TestMasterCache() {
    const std::wstring m1 = (g_profDir / L"M1.esm").wstring(), m2 = (g_profDir / L"M2.esm").wstring();
    // Concurrent readers get the one plugin, opened once.
    {
        skqe::profile::MasterCache cache(g_catalog, 1ull << 30);
        std::vector<std::thread> pool;
        std::vector<const skqe::Plugin*> got(8, nullptr);
        std::atomic<int> bad{0};
        for (int t = 0; t < 8; ++t)
            pool.emplace_back([&, t] {
                for (int k = 0; k < 40; ++k) {
                    std::string err;
                    auto p = cache.Get(m1, &err);
                    if (!p || p->records().size() < 2) ++bad;
                    if (k == 0) got[t] = p.get();
                }
            });
        for (auto& t : pool) t.join();
        CHECK(bad == 0);
        for (int t = 1; t < 8; ++t) CHECK(got[t] == got[0] && got[0]);
        auto st = cache.stats();
        CHECK(st.opens == 1 && st.hits == 8 * 40 - 1 && st.evictions == 0);
        std::string err;
        auto again = cache.Get(m1, &err);
        CHECK(again.get() == got[0]);
        // The key is the path, case-insensitive.
        std::wstring up = m1;
        for (auto& c : up) c = static_cast<wchar_t>(towupper(c));
        CHECK(cache.Get(up, &err).get() == got[0]);
    }
    // A file that cannot be opened is not remembered (the next Get tries again, and finds the file once it is there); a file that opens but is
    // not a plugin fails the same way every time and is remembered.
    {
        skqe::profile::MasterCache cache(g_catalog, 1ull << 30);
        std::string e1, e2;
        const std::wstring later = (g_profDir / L"Later.esm").wstring();
        std::filesystem::remove(later);
        CHECK(!cache.Get(later, &e1) && !cache.Get(later, &e2) && !e1.empty() && e1 == e2);
        CHECK(cache.stats().opens == 0);
        std::filesystem::copy_file(m1, later, std::filesystem::copy_options::overwrite_existing);
        CHECK(cache.Get(later, &e1) && cache.stats().opens == 1);
        const std::wstring junk = (g_profDir / L"Junk.esm").wstring();
        WriteText(g_profDir / L"Junk.esm", "this is not a plugin");
        CHECK(!cache.Get(junk, &e1) && !cache.Get(junk, &e2) && !e1.empty() && e1 == e2);
        CHECK(cache.stats().opens == 2);  // one more, not two
    }
    // The bound: an entry nobody holds is dropped when the cache is over it; one a thread holds stays valid.
    {
        skqe::profile::MasterCache cache(g_catalog, 1);
        std::string err;
        auto a = cache.Get(m1, &err);
        CHECK(a && cache.stats().evictions == 0);  // held: stays
        auto b = cache.Get(m2, &err);
        CHECK(b && a->name() == "M1.esm" && b->name() == "M2.esm");
        a.reset();
        b.reset();
        auto c = cache.Get((g_profDir / L"P.esp").wstring(), &err);  // a load trims the entries nobody holds
        CHECK(c && cache.stats().evictions == 2 && cache.stats().opens == 3);
        CHECK(cache.Get(m1, &err) && cache.stats().opens == 4);
    }
    // The results do not depend on the cache or the thread count: one thread with the default cache, six threads with a cache that
    // drops everything it can, the same profiles in the same order.
    {
        std::vector<std::wstring> files;
        for (int k = 0; k < 8; ++k)
            for (const wchar_t* n : {L"P.esp", L"M2.esm", L"M1.esm"}) files.push_back((g_profDir / n).wstring());
        auto run = [&](unsigned threads, uint64_t cacheBytes) {
            Options o = ProfOptions(g_profDir);
            o.itm = false;
            o.masterCacheBytes = cacheBytes;
            std::vector<std::string> out(files.size());
            skqe::profile::RunStats st;
            skqe::profile::RunProfiles(g_catalog, o, files, threads, [&](size_t i, Profile& p, bool ok, const std::string&) {
                CHECK(ok);
                p.seconds = 0;
                out[i] = skqe::recdiff::Dump(skqe::profile::ToJson(p));
            }, nullptr, &st);
            CHECK(st.threads == std::min<unsigned>(threads, static_cast<unsigned>(files.size())));
            return out;
        };
        const auto one = run(1, 1ull << 30);
        CHECK(one[0].find("\"records\"") != std::string::npos);
        CHECK(run(6, 1ull << 30) == one);
        CHECK(run(6, 1) == one);
    }
}

// The biggest files are started first, the results still come out in input order, and the bound on finished profiles cannot deadlock
// however the sizes are arranged (the file the sink needs next is the last one the schedule reaches).
void TestRunProfilesSchedule() {
    std::error_code ec;
    auto dir = TestTemp() / L"runprofiles_sched";
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir);
    // 700 files, sizes falling with the index reversed: file 0 is the smallest, the last the biggest.
    std::vector<std::wstring> files;
    for (int i = 0; i < 700; ++i) {
        Bytes recs;
        for (int k = 0; k < 1 + i / 100; ++k) recs = Join({recs, MiscRec(0x800 + k, "Thing", "Thing", k, 1.0f)});
        std::wstring n = L"S" + std::to_wstring(i) + L".esp";
        WriteBytes(dir / n, Join({Tes4Of(0, {}), Top("MISC", recs)}));
        files.push_back((dir / n).wstring());
    }
    Options o = ProfOptions(dir);
    o.itm = false;
    for (unsigned threads : {1u, 3u, 8u}) {
        std::vector<size_t> order;
        std::vector<uint32_t> records;
        skqe::profile::RunProfiles(g_catalog, o, files, threads, [&](size_t i, Profile& p, bool ok, const std::string&) {
            CHECK(ok);
            order.push_back(i);
            records.push_back(p.records);
        });
        CHECK(order.size() == files.size());
        for (size_t i = 0; i < order.size(); ++i) CHECK(order[i] == i);
        CHECK(records[0] == 1 && records[699] == 7);
    }
    // The bound on finished profiles (estimated bytes) holds when the file the sink waits for is a slow one that is running (the biggest file is first in the
    // input and starts first, the other 400 finish long before it): the workers wait instead of piling their profiles up.
    {
        auto d3 = TestTemp() / L"runprofiles_head";
        std::filesystem::remove_all(d3, ec);
        std::filesystem::create_directories(d3);
        std::vector<std::wstring> many;
        Bytes huge;
        for (uint32_t i = 0; i < 60000; ++i) huge = Join({huge, MiscRec(0x800 + i, "Thing", "Thing", 1, 1.0f)});
        WriteBytes(d3 / L"H0.esp", Join({Tes4Of(0, {}), Top("MISC", huge)}));
        many.push_back((d3 / L"H0.esp").wstring());
        for (int i = 1; i < 400; ++i) {
            std::wstring n = L"H" + std::to_wstring(i) + L".esp";
            WriteBytes(d3 / n, Join({Tes4Of(0, {}), Top("MISC", MiscRec(0x800, "Thing", "Thing", i, 1.0f))}));
            many.push_back((d3 / n).wstring());
        }
        Options o3 = ProfOptions(d3);
        o3.itm = false;
        o3.maxPendingBytes = 8000;  // about six tiny profiles (an estimate is about 1.4 KB each)
        for (unsigned threads : {2u, 6u}) {
            // The big file waits until a worker has waited at the bound, so the bound is reached however the machine schedules the threads (a cap of
            // 60 s keeps a broken run from hanging the suite).
            std::mutex hm;
            std::condition_variable hcv;
            bool waited = false;
            o3.testOnWait = [&]() {
                std::lock_guard<std::mutex> l(hm);
                waited = true;
                hcv.notify_all();
            };
            o3.testBeforeFile = [&](size_t i) {
                if (i != 0) return;
                std::unique_lock<std::mutex> l(hm);
                hcv.wait_for(l, std::chrono::seconds(60), [&] { return waited; });
            };
            skqe::profile::RunStats st;
            std::vector<size_t> order;
            skqe::profile::RunProfiles(g_catalog, o3, many, threads, [&](size_t i, Profile&, bool ok, const std::string&) {
                CHECK(ok);
                order.push_back(i);
            }, nullptr, &st);
            CHECK(order.size() == many.size());
            for (size_t i = 0; i < order.size(); ++i) CHECK(order[i] == i);
            CHECK(st.maxProfileBytes > 500 && st.maxPendingBytes <= o3.maxPendingBytes + threads * st.maxProfileBytes);  // the bound plus the files running when it is reached
            CHECK(st.maxPendingBytes >= o3.maxPendingBytes && st.maxPending < 200);  // the bound was reached (the test means something) and held a fraction of the 399
            CHECK(st.startOrder.size() == many.size() && st.startOrder[0] == 0);
            CHECK(waited);
        }
    }
    // The start order: with one thread, the biggest file first, then down; ties keep the input order.
    {
        auto d2 = TestTemp() / L"runprofiles_sched2";
        std::filesystem::remove_all(d2, ec);
        std::filesystem::create_directories(d2);
        std::vector<std::wstring> three;
        for (const auto& pr : std::vector<std::pair<const wchar_t*, int>>{{L"A.esp", 5}, {L"B.esp", 300}, {L"C.esp", 5}, {L"D.esp", 100}}) {
            Bytes recs;
            for (int k = 0; k < pr.second; ++k) recs = Join({recs, MiscRec(0x800 + k, "T", "T", 1, 1.0f)});
            WriteBytes(d2 / pr.first, Join({Tes4Of(0, {}), Top("MISC", recs)}));
            three.push_back((d2 / pr.first).wstring());
        }
        Options o2 = ProfOptions(d2);
        o2.itm = false;
        skqe::profile::RunStats st;
        std::vector<size_t> order;
        skqe::profile::RunProfiles(g_catalog, o2, three, 1, [&](size_t i, Profile&, bool, const std::string&) { order.push_back(i); }, nullptr, &st);
        CHECK((order == std::vector<size_t>{0, 1, 2, 3}));
        CHECK((st.startOrder == std::vector<size_t>{1, 3, 0, 2}));
    }
}

void RunProfileTests() {
    TestBashTagsInputs();
    TestBashTagsCli();
    if (GetEnvW(L"SKQE_TRACE")) printf("%s\n", "TestBashTagTable");
    TestBashTagTable();
    if (GetEnvW(L"SKQE_TRACE")) printf("%s\n", "TestBashTagModes");
    TestBashTagModes();
    if (GetEnvW(L"SKQE_TRACE")) printf("%s\n", "TestChangedFields");
    TestChangedFields();
    if (GetEnvW(L"SKQE_TRACE")) printf("%s\n", "TestProfilePlugin");
    TestProfilePlugin();
    if (GetEnvW(L"SKQE_TRACE")) printf("%s\n", "TestProfileMasters");
    TestProfileMasters();
    if (GetEnvW(L"SKQE_TRACE")) printf("%s\n", "TestProfileFocus");
    TestProfileFocus();
    if (GetEnvW(L"SKQE_TRACE")) printf("%s\n", "TestCategories");
    TestCategories();
    if (GetEnvW(L"SKQE_TRACE")) printf("%s\n", "TestProfileCli");
    TestProfileCli();
    TestProfileListModesAndHeaderFlags();
    TestProfileLoadOrder();
    TestProfileBaseUnknown();
    TestProfileGameFolder();
    TestFloatsAndText();
    TestWryeBashSemantics();
    TestLastRound();
    TestBashedPatchTable();
    TestBashedPatchPredictor();
    TestBashedPatchModels();
    TestRunProfilesOrder();
    TestProfileThreadsCli();
    TestSkipClassify();
    TestResolveDescriptionTags();
    TestSkipsEndToEnd();
    TestDescriptionSplitTags();
    TestMasterCache();
    TestRunProfilesSchedule();
}

}  // namespace profile_tests
