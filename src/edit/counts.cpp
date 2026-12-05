#include "edit/counts.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <set>

namespace skqe::edit {
namespace {

uint64_t LE(const uint8_t* p, size_t n) {
    uint64_t v = 0;
    for (size_t i = 0; i < n && i < 8; ++i) v |= static_cast<uint64_t>(p[i]) << (8 * i);
    return v;
}

bool Is(const Sig& s, const char* t) { return std::memcmp(s.data(), t, 4) == 0; }

// A disagreement. `walks`: the game reads the count to size the list it walks (an error in check, else a warning);
// `setPath` / `actualN` / `limit`: the automatic fix (set the count to the list's length; the field's largest value).
CountMismatch& Add(std::vector<CountMismatch>* out, const std::string& field, const std::string& stored, const std::string& actual,
                   const std::string& what, bool /*unused: the severity is Classify's*/ = false, const std::string& setPath = "", uint64_t actualN = 0, uint64_t limit = 0) {
    CountMismatch m;
    m.field = field;
    m.key = field + "|" + stored + "|" + actual;
    m.what = what;
    m.setPath = setPath;
    m.actual = actualN;
    m.limit = limit;
    out->push_back(std::move(m));
    return out->back();
}

uint64_t WidthMax(int width) { return width >= 8 ? ~uint64_t{0} : (uint64_t{1} << (8 * width)) - 1; }

// What is known of each count, from the game's loader code (read, not run) and the Creation Kit's saves: the severity
// check gives a disagreement and the validation rule that judges the same count. An error where the game reads the list
// through the count or crashes on a wrong one; a warning where the game repairs or ignores it, or no game read was found.
void Classify(CountMismatch* m, const std::string& rt) {
    const std::string& f = m->field;
    const uint64_t stored = std::strtoull(m->key.c_str() + f.size() + 1, nullptr, 10);
    const std::string none = "no game read of this count was found; the Creation Kit rewrites it from the list on a save";
    auto set = [&](const char* sev, const char* rule, const std::string& game) {
        m->severity = sev;
        m->rule = rule;
        m->game = game;
    };
    if (f == "KSIZ") set("error", "S-SHARED-100", "the game reads KSIZ x 4 bytes from whatever field follows the count");
    else if (f == "COCT" && stored > m->actual) set("error", "S-SHARED-103", "the game allocates one slot per counted item and uses every slot with no test: a count above the items crashes");
    else if (f == "COCT") set("warning", "S-SHARED-104", "the items past the count are not read; the Creation Kit rewrites the count from the list on a save");
    else if (f == "SPCT") set("warning", "S-SHARED-111", none);
    else if (f == "PRKZ") set("error", "S-SHARED-110", "the game reads PRKZ entries from the next subrecords without checking their type");
    else if (f == "CITC")
        set("error", rt == "SMQN" ? "E-SMQN-002" : rt == "PACK" ? "" : "S-SHARED-040", "the game loops CITC times over the next subrecords: a wrong count swallows subrecords or leaves conditions");
    else if (f == "QNAM") set("error", "E-SMQN-001", "the story manager node's quest count is read through the count");
    else if (f == "LLCT") set("warning", "C-LVLI-003", "the game keeps its own byte counter when it adds entries and repairs a wrong LLCT; the Creation Kit rebuilds it (a list over 255 entries is R-SHARED-002)");
    else if (f == "XWCN" || f == "XWCS") set("error", "A-CELL-021", "the Creation Kit reads the velocities through the count (no game read was traced)");
    else if (f == "XRMR.linked_rooms_count") set("error", "", "the game trusts the room count and flag bits and reads the next fields without looking at their tags");
    else if (f.rfind("DNAM.", 0) == 0 && rt == "IMAD") set("error", "", "the loader allocates the counted keys and reads at most count x 8 bytes: fewer keys drop the rest, more add zero keys");
    else if (f == "DEST.count") set("warning", "S-SHARED-121", none);
    else if (f == "DATA.counter_effect_count") set("warning", "G-MGEF-004", none);
    else if (f == "IDLC") set("warning", "", "the game reads IDLA only when its size is exactly IDLC x 4 and drops the whole list otherwise; the Creation Kit rewrites IDLC from the list on a save");
    else if (f == "KWDA" || f == "IDLA") set("warning", "", "the list is read in 4-byte entries (the Creation Kit cuts it at count x 4 - 1 bytes, so the last ID loses its top byte); a remainder is half an entry");
    else set("warning", "", none);  // PKCU, PRCB: no game read found
}

std::string Num(uint64_t v) { return std::to_string(v); }

size_t Occurrences(const std::vector<SubView>& subs, const char* sig) {
    size_t n = 0;
    for (const SubView& s : subs) n += Is(s.sig, sig);
    return n;
}

size_t First(const std::vector<SubView>& subs, const char* sig) {
    for (size_t i = 0; i < subs.size(); ++i)
        if (Is(subs[i].sig, sig)) return i;
    return SIZE_MAX;
}

// ---- class B: a list's length in a subrecord of its own ---------------------------------------------------------------

uint64_t ListLength(const std::vector<SubView>& subs, size_t from, size_t to, const CountedList& c) {
    uint64_t n = 0;
    for (size_t i = from; i < to; ++i)
        if (Is(subs[i].sig, c.list)) n += c.bytes4 ? subs[i].size / 4 : 1;
    return n;
}

void ListCounts(const std::string& rt, const std::vector<SubView>& subs, std::vector<CountMismatch>* out) {
    for (const CountedList& c : kCounted) {
        if (!CountAppliesTo(c.rt, rt) || Is(MakeSig(c.list), "CTDA")) continue;
        std::vector<size_t> counts;
        for (size_t i = 0; i < subs.size(); ++i)
            if (Is(subs[i].sig, c.count)) counts.push_back(i);
        const std::string field = c.count;
        if (c.bytes4)  // a list of 4-byte entries: a remainder is half an entry (array_index_ck.csv: size(KWDA) % 4 == 0)
            for (const SubView& sv : subs)
                if (Is(sv.sig, c.list) && sv.size % 4)
                    Add(out, std::string(c.list), "size", Num(sv.size), std::string(c.list) + " is " + Num(sv.size) + " bytes, not a whole number of 4-byte entries", false)
                        .noFix = std::string(c.list) + " is " + Num(sv.size) + " bytes: set it by raw to a whole number of 4-byte entries (the count then follows)";
        if (counts.empty()) {
            const uint64_t n = ListLength(subs, 0, subs.size(), c);
            if (n && c.required && rt != "QUST") {
                CountMismatch& m = Add(out, field, "none", Num(n), field + " is missing, the record holds " + Num(n) + " " + c.list, false);
                if (c.width < 8 && n > WidthMax(c.width)) m.key = field + "|none|over";
            }
            continue;
        }
        // One count: the whole record's list. Several (a quest's aliases each count their own items): the run of the list
        // (and its COED followers) right after each.
        // (counts of under 4 bytes (LLCT, IDLC) are one count of the whole list: a second one is no run's own)
        const bool perRun = c.width >= 4 && (counts.size() > 1 || rt == "QUST");
        for (size_t k = 0; k < counts.size(); ++k) {
            const SubView& cs = subs[counts[k]];
            uint64_t n;
            if (!perRun) {
                n = ListLength(subs, 0, subs.size(), c);
            } else {
                size_t end = counts[k] + 1;
                while (end < subs.size() && (Is(subs[end].sig, c.list) || Is(subs[end].sig, "COED"))) ++end;
                n = ListLength(subs, counts[k] + 1, end, c);
            }
            if (cs.size < static_cast<size_t>(c.width)) {
                Add(out, field, "short", Num(n), field + " is " + Num(cs.size) + " bytes, " + Num(static_cast<uint64_t>(c.width)) + " needed", false);
                continue;
            }
            const uint64_t v = LE(cs.data, static_cast<size_t>(c.width));
            if (v != n) {
                CountMismatch& m = Add(out, field, Num(v), Num(n), field + " is " + Num(v) + ", the record holds " + Num(n) + " " + c.list, false,
                                       counts.size() > 1 ? field + "[" + Num(k) + "]" : field, n, WidthMax(c.width));
                // A list longer than its count can say is one finding whatever its length (R-SHARED-002 judges how long): a removal
                // that leaves it over-long does not make a count wrong that was not.
                if (c.width < 8 && n > WidthMax(c.width)) m.key = field + "|" + Num(v) + "|over";
                // A fix that writes LLCT = the entries makes the loader's array LLCT + the growth: not one the op would write when that passes 255.
                if (std::strcmp(c.list, "LVLO") == 0 && c.width == 1 && n <= WidthMax(c.width) && !m.setPath.empty())
                    if (const LvloGrowth g = LvloGrowthOf(subs, static_cast<int64_t>(n)); g.slots > WidthMax(c.width))
                        m.noFix = field + " would be " + Num(n) + ", and with it the loader's array has " + Num(g.slots) + " slots (the most the count can say is " + Num(WidthMax(c.width)) +
                                  "): not fixable (put the entries in level order, or shorten the list)";
            }
        }
    }
    for (const CountInField& c : kCountedInField) {
        if (!CountAppliesTo(c.rt, rt)) continue;
        const size_t h = First(subs, c.holder);
        if (h == SIZE_MAX || Occurrences(subs, c.holder) != 1 || subs[h].size < c.offset + static_cast<size_t>(c.width)) continue;
        const uint64_t v = LE(subs[h].data + c.offset, static_cast<size_t>(c.width));
        const uint64_t n = Occurrences(subs, c.list);
        const std::string field = std::string(c.holder) + "." + c.field;
        if (v != n) {
            CountMismatch& m = Add(out, field, Num(v), Num(n), field + " is " + Num(v) + ", the record holds " + Num(n) + " " + c.list, false, field, n, CountInFieldMax(c));
            if (n > CountInFieldMax(c)) m.key = field + "|" + Num(v) + "|over";
        }
    }
}

// CITC counts the conditions (CTDA, each with its CIS1 / CIS2) right after it. FACT, MUST, SMBN, SMEN and SMQN hold
// one while they have conditions (and SMBN, SMEN, SMQN always); a package's belong to its procedure branches.
void ConditionCounts(const std::string& rt, const std::vector<SubView>& subs, std::vector<CountMismatch>* out) {
    const bool made = rt == "FACT" || rt == "MUST" || rt == "SMBN" || rt == "SMEN" || rt == "SMQN";
    if (!made && rt != "PACK") return;
    auto isCond = [](const Sig& s) { return Is(s, "CTDA") || Is(s, "CIS1") || Is(s, "CIS2"); };
    bool any = false;
    size_t citcs = 0;
    for (const SubView& s : subs) citcs += Is(s.sig, "CITC");
    size_t citcIndex = 0;
    for (size_t i = 0; i < subs.size(); ++i) {
        if (!Is(subs[i].sig, "CITC")) continue;
        const size_t nth = citcIndex++;
        any = true;
        uint64_t n = 0;
        for (size_t j = i + 1; j < subs.size() && isCond(subs[j].sig); ++j) n += Is(subs[j].sig, "CTDA");
        if (subs[i].size < 4) {
            Add(out, "CITC", "short", Num(n), "CITC is " + Num(subs[i].size) + " bytes, 4 needed");
            continue;
        }
        const uint64_t v = LE(subs[i].data, 4);
        if (v != n) Add(out, "CITC", Num(v), Num(n), "CITC is " + Num(v) + ", " + Num(n) + " CTDA follow it", false, citcs > 1 ? "CITC[" + Num(nth) + "]" : "CITC", n, 0xFFFFFFFFull);
    }
    if (any || !made) return;
    const size_t c = First(subs, "CTDA");
    if (c != SIZE_MAX) {
        uint64_t n = 0;
        for (size_t j = c; j < subs.size() && isCond(subs[j].sig); ++j) n += Is(subs[j].sig, "CTDA");
        Add(out, "CITC", "none", Num(n), "CITC is missing, " + Num(n) + " CTDA are there");
    }
}

// ---- class C ------------------------------------------------------------------------------------------------------------

// The package's procedure tree: branches (ANAM and what follows it) in pre-order from the first ANAM after XNAM, each
// branch's PRCB the number of branches directly below it.
bool PackageTreeFollowsCounts(const std::vector<SubView>& subs, size_t xnam) {
    static const char* const kMembers[] = {"CNAM", "PLDT", "PTDA", "PDTO", "TPIC", "CITC", "CTDA", "CIS1", "CIS2", "PRCB", "PNAM", "FNAM", "PKC2", "PFO2", "PFOR"};
    struct Branch {
        size_t prcb;
    };
    std::vector<Branch> tree;
    for (size_t j = xnam + 1; j < subs.size() && Is(subs[j].sig, "ANAM");) {
        Branch br{SIZE_MAX};
        size_t k = j + 1;
        while (k < subs.size()) {
            bool member = false;
            for (const char* m : kMembers) member = member || Is(subs[k].sig, m);
            if (!member) break;
            if (Is(subs[k].sig, "PRCB") && subs[k].size >= 4) br.prcb = k;
            ++k;
        }
        tree.push_back(br);
        j = k;
    }
    if (tree.empty()) return true;
    size_t pos = 0;
    bool ok = true;
    std::function<void()> walk = [&]() {
        if (!ok || pos >= tree.size()) {
            ok = false;
            return;
        }
        const size_t me = pos++;
        if (tree[me].prcb != SIZE_MAX)
            for (uint64_t c = LE(subs[tree[me].prcb].data, 4); c-- > 0 && ok;) walk();
    };
    walk();
    return ok && pos == tree.size();
}

struct ImadArray {
    const char* count;  // DNAM leaf
    const char* sig;
};
const ImadArray kImadNamed[] = {{"tint_color", "TNAM"},           {"blur_radius", "BNAM"},           {"double_vision_strength", "VNAM"},
                                {"radial_blur_strength", "RNAM"}, {"radial_blur_ramp_up", "SNAM"},   {"radial_blur_start", "UNAM"},
                                {"radial_blur_ramp_down", "NAM1"}, {"radial_blur_down_start", "NAM2"}, {"fade_color", "NAM3"},
                                {"dof_strength", "WNAM"},         {"dof_distance", "XNAM"},          {"dof_range", "YNAM"},
                                {"motion_blur_strength", "NAM4"}};
const char* const kImadPairs[] = {"hdr_eye_adapt_speed",   "hdr_bloom_blur_radius", "hdr_bloom_threshold",  "hdr_scale",           "hdr_target_lum_min",
                                  "hdr_target_lum_max",    "hdr_sunlight_scale",    "hdr_sky_scale",        "hdr_unused_1",        "hdr_unused_2",
                                  "hdr_unused_3",          "hdr_unused_4",          "hdr_unused_5",         "hdr_unused_6",        "hdr_unused_7",
                                  "hdr_unused_8",          "hdr_unused_9",          "cinematic_saturation", "cinematic_brightness", "cinematic_contrast",
                                  "cinematic_unused"};

// IMAD: DNAM's counts are the entries of the key arrays: the 42 "?IAD" arrays (mult, add; for each of 21 values, the
// signature's first byte 0..20 for mult and '@' + n for add) and the 13 named ones.
void ImadCounts(const std::string& rt, uint16_t formVersion, bool localized, const std::vector<SubView>& subs, const PatternCatalog& cat,
                std::vector<CountMismatch>* out) {
    const size_t d = First(subs, "DNAM");
    if (d == SIZE_MAX || Occurrences(subs, "DNAM") != 1) return;
    const Pattern* dp = cat.Find(rt, "DNAM");
    if (!dp) return;
    RecordContext rc(rt, formVersion, localized);
    Value dnam;
    std::map<std::string, uint64_t> entries;  // by the signature's text
    for (size_t i = 0; i < subs.size(); ++i) {
        const std::string fs = SigText(subs[i].sig);
        const DecodeContext& ctx = rc.Next(fs, subs[i].data, subs[i].size);
        if (i == d) {
            try {
                dnam = DecodeSubrecord(*dp, subs[i].data, subs[i].size, ctx);
            } catch (const std::exception&) {
                return;  // DNAM does not decode: nothing to compare
            }
            continue;
        }
        const Pattern* p = cat.Find(rt, fs);
        if (!p) continue;
        if (fs.size() == 4 && fs.compare(1, 3, "IAD") != 0 && fs != "TNAM" && fs != "BNAM" && fs != "VNAM" && fs != "RNAM" && fs != "SNAM" && fs != "UNAM" &&
            fs != "NAM1" && fs != "NAM2" && fs != "NAM3" && fs != "WNAM" && fs != "XNAM" && fs != "YNAM" && fs != "NAM4")
            continue;
        try {
            Value v = DecodeSubrecord(*p, subs[i].data, subs[i].size, ctx);
            if (v.kind() == Value::Kind::List) entries[fs] += v.Items().size();
        } catch (const std::exception&) {
            entries[fs] += 0;
        }
    }
    if (dnam.kind() != Value::Kind::Map) return;
    auto check = [&](const std::string& leaf, const std::string& sig) {
        const Value* cv = dnam.Find(leaf);
        int64_t stored;
        if (!cv || !cv->ToInt(&stored)) return;
        auto it = entries.find(sig);
        const uint64_t n = it == entries.end() ? 0 : it->second;
        if (static_cast<uint64_t>(stored) != n) {
            const std::string name = "DNAM." + leaf;
            Add(out, name, Num(static_cast<uint64_t>(stored)), Num(n), name + " is " + Num(static_cast<uint64_t>(stored)) + ", the array " + (sig.size() == 4 && sig.compare(1, 3, "IAD") == 0 ? std::string("(IAD)") : sig) + " holds " + Num(n), false, name, n, 0xFFFFFFFFull);
        }
    };
    for (size_t k = 0; k < sizeof(kImadPairs) / sizeof(kImadPairs[0]); ++k) {
        std::string mult(4, 'I'), add(4, 'I');
        mult = std::string(1, static_cast<char>(k)) + "IAD";
        add = std::string(1, static_cast<char>('@' + k)) + "IAD";
        check(std::string(kImadPairs[k]) + "_mult_count", mult);
        check(std::string(kImadPairs[k]) + "_add_count", add);
    }
    for (const ImadArray& a : kImadNamed) check(a.count, a.sig);
}

void DerivedCounts(const std::string& rt, uint16_t formVersion, bool localized, const std::vector<SubView>& subs, const PatternCatalog& cat,
                   std::vector<CountMismatch>* out) {
    // DEST: its stage count, one DSTD per stage.
    if (size_t d = First(subs, "DEST"); d != SIZE_MAX && Occurrences(subs, "DEST") == 1 && subs[d].size >= 5) {
        const uint64_t v = subs[d].data[4], n = Occurrences(subs, "DSTD");
        if (v != n) {
            CountMismatch& m = Add(out, "DEST.count", Num(v), Num(n), "DEST.count is " + Num(v) + ", the record holds " + Num(n) + " DSTD", false, "DEST.count", n, 0xFF);
            if (n > 0xFF) m.key = "DEST.count|" + Num(v) + "|over";
        }
    }
    // A list without its holder: the game reads the list through the holder's count.
    if (First(subs, "DEST") == SIZE_MAX && Occurrences(subs, "DSTD")) {
        Add(out, "DEST.count", "none", Num(Occurrences(subs, "DSTD")), "DEST is missing, the record holds " + Num(Occurrences(subs, "DSTD")) + " DSTD", false);
    }
    if (First(subs, "XRMR") == SIZE_MAX && Occurrences(subs, "XLRM")) {
        Add(out, "XRMR.linked_rooms_count", "none", Num(Occurrences(subs, "XLRM")), "XRMR is missing, the record holds " + Num(Occurrences(subs, "XLRM")) + " XLRM", false);
    }
    // The velocity count is XWCN, or XWCS in the older cells and references (Skyrim.esm's cells at form version 34).
    if (First(subs, "XWCN") == SIZE_MAX && First(subs, "XWCS") == SIZE_MAX && First(subs, "XWCU") != SIZE_MAX)
        Add(out, "XWCN", "none", "list", "XWCN is missing, XWCU holds velocities", false);
    // XRMR: the rooms linked, one XLRM each (bits 0-13 of its first 16 bits).
    if (size_t r = First(subs, "XRMR"); r != SIZE_MAX && Occurrences(subs, "XRMR") == 1 && subs[r].size >= 2) {
        const uint64_t v = LE(subs[r].data, 2) & 0x3FFF, n = Occurrences(subs, "XLRM");
        if (v != n) {
            CountMismatch& m = Add(out, "XRMR.linked_rooms_count", Num(v), Num(n), "XRMR.linked_rooms_count is " + Num(v) + ", the record holds " + Num(n) + " XLRM", false,
                                   cat.Find(rt, "XRMR") ? "XRMR.linked_rooms_count" : "", n, 0x3FFF);
            if (n > 0x3FFF) m.key = "XRMR.linked_rooms_count|" + Num(v) + "|over";
        }
    }
    // XWCN / XWCS: the water current's velocities, 16 bytes each in XWCU.
    for (const char* holder : {"XWCN", "XWCS"}) {
        if (size_t w = First(subs, holder); w != SIZE_MAX && Occurrences(subs, holder) == 1 && subs[w].size >= 4) {
            const size_t u = First(subs, "XWCU");
            const uint64_t v = LE(subs[w].data, 4), n = u == SIZE_MAX ? 0 : subs[u].size / 16;
            const std::string h = holder;
            if (v != n) Add(out, h, Num(v), Num(n), h + " is " + Num(v) + ", XWCU holds " + Num(n) + " velocities", false, h == "XWCN" ? "XWCN[0]" : h, n, 0xFFFFFFFFull);
        }
    }
    if (rt == "PACK") {
        const size_t xnam = First(subs, "XNAM"), pkcu = First(subs, "PKCU");
        if (xnam != SIZE_MAX) {
            if (pkcu != SIZE_MAX && subs[pkcu].size == 12) {
                uint64_t n = 0;
                for (size_t i = 0; i < xnam; ++i) n += Is(subs[i].sig, "ANAM");
                const uint64_t v = LE(subs[pkcu].data, 4);
                if (v != n) Add(out, "PKCU.data_input_count", Num(v), Num(n), "PKCU.data_input_count is " + Num(v) + ", the package holds " + Num(n) + " data inputs (ANAM before XNAM)", false,
                                                  "PKCU.data_input_count", n, 0xFFFFFFFFull);
            }
            if (!PackageTreeFollowsCounts(subs, xnam)) Add(out, "PRCB.branch_count", "tree", "tree", "the procedure tree does not follow the branch counts (PRCB.branch_count)", false);
        }
    }
    if (rt == "IMAD") ImadCounts(rt, formVersion, localized, subs, cat, out);
}

// ---- class A: counts inside a subrecord ----------------------------------------------------------------------------------

void InSubrecordCounts(const std::string& rt, uint16_t formVersion, bool localized, const std::vector<SubView>& subs, const PatternCatalog& cat,
                       std::vector<CountMismatch>* out) {
    RecordContext rc(rt, formVersion, localized);
    for (const SubView& s : subs) {
        const std::string fs = SigText(s.sig);
        const DecodeContext& ctx = rc.Next(fs, s.data, s.size);
        const Pattern* p = cat.Find(rt, fs);
        if (!p) continue;
        const PatternCounts pc = CountsOfPattern(*p);
        if (!pc.any()) continue;
        std::string names;
        for (const std::string& n : pc.names) names += (names.empty() ? "" : " / ") + n;
        if (pc.prefixed) names += (names.empty() ? "" : " / ") + std::string("list length");
        const std::string field = fs + " (" + names + ")";
        FieldCapture cap;
        try {
            CaptureSubrecord(*p, s.data, s.size, ctx, [](uint32_t) { return true; }, &cap);
        } catch (const std::exception&) {
            Add(out, field, "short", "short", fs + " is shorter than its counts need (" + names + ")", true).decode = true;
            continue;
        }
        if (!cap.tail.empty()) {
            Add(out, field, "tail", Num(cap.tail.size()), fs + " has " + Num(cap.tail.size()) + " byte(s) past the entries its counts name (" + names + ")", true).decode = true;
        }
    }
}

const DerivedLeaf kDerivedLeaves[] = {{nullptr, "DEST", "count", "DSTD"},
                                      {"PACK", "PKCU", "data_input_count", "its data inputs (the ANAM before XNAM)"},
                                      {"PACK", "PRCB", "branch_count", "the branches below it"},
                                      {"REFR|ACHR|PGRE|PHZD|PMIS|PARW|PBEA|PFLA|PCON|PBAR|CELL", "XRMR", "linked_rooms_count", "XLRM"},
                                      {nullptr, "XWCN", "[0]", "the velocities of XWCU"},
                                      {nullptr, "XWCS", "", "the velocities of XWCU"}};

}  // namespace

bool ImadSyncedDnam(const std::string& rt, uint16_t formVersion, bool localized, const std::vector<SubView>& subs, const PatternCatalog& cat,
                    const std::string& changedSig, Bytes* out) {
    out->clear();
    const size_t d = First(subs, "DNAM");
    const Pattern* dp = cat.Find(rt, "DNAM");
    if (d == SIZE_MAX || !dp) return false;
    RecordContext rc(rt, formVersion, localized);
    std::vector<TraceLeaf> leaves;
    std::map<std::string, uint64_t> entries;
    for (size_t i = 0; i < subs.size(); ++i) {
        const std::string fs = SigText(subs[i].sig);
        const DecodeContext& ctx = rc.Next(fs, subs[i].data, subs[i].size);
        const Pattern* p = cat.Find(rt, fs);
        if (!p) continue;
        try {
            if (i == d) {
                TraceSubrecord(*p, subs[i].data, subs[i].size, ctx, &leaves);
            } else if (fs == changedSig) {
                Value v = DecodeSubrecord(*p, subs[i].data, subs[i].size, ctx);
                if (v.kind() == Value::Kind::List) entries[fs] += v.Items().size();
            }
        } catch (const std::exception&) {
            return false;
        }
    }
    Bytes dnam(subs[d].data, subs[d].data + subs[d].size);
    bool any = false;
    auto put = [&](const std::string& leaf, const std::string& sig) {
        if (sig != changedSig) return;
        for (const TraceLeaf& l : leaves) {
            if (l.path != leaf || l.size != 4 || l.offset + 4 > dnam.size()) continue;
            const uint32_t n = static_cast<uint32_t>(entries.count(sig) ? entries[sig] : 0);
            for (int k = 0; k < 4; ++k) dnam[l.offset + static_cast<size_t>(k)] = static_cast<uint8_t>(n >> (8 * k));
            any = true;
        }
    };
    for (size_t k = 0; k < sizeof(kImadPairs) / sizeof(kImadPairs[0]); ++k) {
        put(std::string(kImadPairs[k]) + "_mult_count", std::string(1, static_cast<char>(k)) + "IAD");
        put(std::string(kImadPairs[k]) + "_add_count", std::string(1, static_cast<char>('@' + k)) + "IAD");
    }
    for (const ImadArray& a : kImadNamed) put(a.count, a.sig);
    if (any && dnam != Bytes(subs[d].data, subs[d].data + subs[d].size)) *out = std::move(dnam);
    return any;
}

const char* DerivedLeafOf(const std::string& rt, const std::string& sig, const std::string& path) {
    for (const DerivedLeaf& d : kDerivedLeaves)
        if (CountAppliesTo(d.rt, rt) && sig == d.sig && path == d.path) return d.list;
    if (rt == "IMAD" && sig == "DNAM") {
        for (const char* p : kImadPairs)
            if (path == std::string(p) + "_mult_count" || path == std::string(p) + "_add_count") return "its key array (the IAD subrecords)";
        for (const ImadArray& a : kImadNamed)
            if (path == a.count) return "its key array";
    }
    return nullptr;
}

std::vector<CountMismatch> CountMismatches(const std::string& rt, uint16_t formVersion, bool localized, const std::vector<SubView>& subs,
                                           const PatternCatalog& cat) {
    std::vector<CountMismatch> out;
    ListCounts(rt, subs, &out);
    ConditionCounts(rt, subs, &out);
    DerivedCounts(rt, formVersion, localized, subs, cat, &out);
    InSubrecordCounts(rt, formVersion, localized, subs, cat, &out);
    for (CountMismatch& m : out)
        if (!m.decode) Classify(&m, rt);
    return out;
}

std::string StoredCountText(const std::string& rt, const std::vector<SubView>& subs, const std::string& field) {
    for (const CountedList& c : kCounted)
        if (CountAppliesTo(c.rt, rt) && field == c.count) {
            const size_t at = First(subs, c.count);
            return at == SIZE_MAX || subs[at].size < static_cast<size_t>(c.width) ? "none" : Num(LE(subs[at].data, static_cast<size_t>(c.width)));
        }
    for (const CountInField& c : kCountedInField)
        if (CountAppliesTo(c.rt, rt) && field == std::string(c.holder) + "." + c.field) {
            const size_t at = First(subs, c.holder);
            return at == SIZE_MAX || subs[at].size < c.offset + static_cast<size_t>(c.width) ? "none" : Num(LE(subs[at].data + c.offset, static_cast<size_t>(c.width)));
        }
    if (field == "DEST.count") {
        const size_t at = First(subs, "DEST");
        return at == SIZE_MAX || subs[at].size < 5 ? "none" : Num(subs[at].data[4]);
    }
    if (field == "XRMR.linked_rooms_count") {
        const size_t at = First(subs, "XRMR");
        return at == SIZE_MAX || subs[at].size < 2 ? "none" : Num(LE(subs[at].data, 2) & 0x3FFF);
    }
    return "";
}

uint64_t CountInFieldMax(const CountInField& c) { return c.width == 2 ? 0x7FFF : WidthMax(c.width); }  // MGEF's count is a signed 16-bit number

LvloGrowth LvloGrowthOf(const std::vector<SubView>& subs, int64_t llctOverride) {
    struct Slot {
        uint16_t level = 0;
        uint32_t form = 0;
    };
    LvloGrowth g;
    const size_t at = First(subs, "LLCT");
    if (at != SIZE_MAX && subs[at].size >= 1) g.llct = subs[at].data[0];
    if (llctOverride >= 0) g.llct = static_cast<uint64_t>(llctOverride);
    std::vector<Slot> entries;
    for (const SubView& s : subs) {
        if (!Is(s.sig, "LVLO")) continue;
        Slot e;
        e.level = s.size >= 2 ? static_cast<uint16_t>(s.data[0] | s.data[1] << 8) : 0;
        e.form = s.size >= 8 ? static_cast<uint32_t>(LE(s.data + 4, 4)) : 0;
        entries.push_back(e);
    }
    g.entries = entries.size();
    // The array as it grows, the byte not wrapped.
    {
        std::vector<Slot> arr(g.llct);
        for (const Slot& e : entries) {
            size_t i = 0;
            bool empty = false;
            while (i < arr.size() && arr[i].level <= e.level) {
                if (arr[i].form == 0) {
                    empty = true;
                    break;
                }
                ++i;
            }
            if (empty) {
                arr[i] = e;
                continue;
            }
            ++(i < arr.size() ? g.outOfOrder : g.pastFree);
            arr.insert(arr.begin() + static_cast<std::ptrdiff_t>(i), e);
        }
        g.slots = arr.size();
    }
    if (g.slots <= 255) return g;
    // The same with the byte: it wraps at 256 slots and the next entry starts a new array.
    std::vector<Slot> arr(g.llct);
    unsigned cnt = static_cast<unsigned>(g.llct & 0xFF);
    for (const Slot& e : entries) {
        size_t i = 0;
        bool empty = false;
        while (i < cnt && i < arr.size() && arr[i].level <= e.level) {
            if (arr[i].form == 0) {
                empty = true;
                break;
            }
            ++i;
        }
        if (empty) {
            arr[i] = e;
            continue;
        }
        std::vector<Slot> grown(static_cast<size_t>(cnt) + 1);
        for (size_t k = 0; k < i && k < arr.size(); ++k) grown[k] = arr[k];
        grown[i] = e;
        for (size_t k = i; k < cnt && k < arr.size(); ++k) grown[k + 1] = arr[k];
        arr = std::move(grown);
        cnt = (cnt + 1) & 0xFF;
    }
    for (size_t k = 0; k < cnt && k < arr.size(); ++k) g.savedKept += arr[k].form != 0;
    g.savedKept &= 0xFF;
    return g;
}

bool CountRuleTypeNamed(const std::string& rt) {
    static const std::set<std::string> kTypes = {"LVLI", "LVLN", "LVSP", "IDLM", "PACK", "MGEF",
                                                 // DEST holders
                                                 "ACTI", "ALCH", "AMMO", "APPA", "ARMO", "BOOK", "CONT", "DOOR", "FLOR", "FURN", "INGR", "KEYM", "LIGH", "MISC",
                                                 "MSTT", "NPC_", "PROJ", "SCRL", "SLGM", "TACT", "WEAP",
                                                 // XRMR holders
                                                 "REFR", "ACHR", "PGRE", "PHZD", "PMIS", "PARW", "PBEA", "PFLA", "PCON", "PBAR", "CELL"};
    return kTypes.count(rt) != 0;
}

std::vector<CountOverflow> CountOverflows(const std::string& rt, const std::vector<SubView>& subs) {
    std::vector<CountOverflow> out;
    auto add = [&](const std::string& list, const std::string& count, int width, uint64_t length, uint64_t max, const std::string& unit) {
        CountOverflow o;
        o.list = list;
        o.count = count;
        o.width = width;
        o.length = length;
        o.max = max;
        o.key = count + " (" + unit + ")";
        o.what = rt + " " + list + " holds " + Num(length) + " entries and " + count + " (" + unit + ") can say at most " + Num(max) +
                 ": the count cannot hold the length of the list";
        // Where the limit comes from (the Creation Kit's own behaviour, array_index_ck.csv count_width rows).
        if (list == "LVLO") o.what += "; the count byte wraps and entries are lost: the Creation Kit keeps only the last ones (300 are saved as the last 44), and in the game the 257th entry frees the earlier ones";
        if (list == "DSTD") o.what += "; DEST.count is one byte, so it wraps and the game reads fewer destruction stages than the record holds (what it does with the rest was not traced)";
        if (list == "XLRM") o.what += "; the room count is 14 bits of XRMR, so it wraps and the game reads fewer linked rooms than the record holds (what it does with the rest was not traced)";
        if (list == "IDLA") o.what += "; the game reads IDLA only when its size is IDLC x 4, and IDLC is one byte";
        if (list == "ESCE") o.what += "; the Creation Kit asserts above 32767 (0x7FFF) and stores the count in 16 bits, and the game's reading of the sign is not known";
        out.push_back(std::move(o));
    };
    auto bytes = [](int w) { return std::to_string(w) + " byte" + (w > 1 ? "s" : ""); };
    for (const CountedList& c : kCounted) {
        if (!CountAppliesTo(c.rt, rt) || c.width >= 4) continue;
        const uint64_t max = WidthMax(c.width);
        size_t counts = 0;
        for (const SubView& s : subs) counts += Is(s.sig, c.count);
        // a count of under 4 bytes counts the whole list; a second one is no run's own count
        if (counts > 1) {
            CountOverflow o;
            o.list = c.list;
            o.count = c.count;
            o.key = std::string(c.count) + " twice";
            o.width = c.width;
            o.length = counts;
            o.max = 1;
            o.second = true;
            o.what = rt + " holds " + Num(counts) + " " + c.count + ": the list has one count (" + c.count + ", " + bytes(c.width) + ") and its length is judged as a whole (what the game does with a second one is not known)";
            out.push_back(std::move(o));
        }
        const uint64_t n = ListLength(subs, 0, subs.size(), c);
        if (std::strcmp(c.list, "LVLO") == 0 && c.width == 1) {
            // A leveled list: the array the loader makes is LLCT + the growth of the entries out of level order, not only the entries.
            const LvloGrowth g = LvloGrowthOf(subs);
            if (g.slots <= max) continue;
            if (g.outOfOrder == 0 && g.slots == g.entries) {
                add(c.list, c.count, c.width, n, max, bytes(c.width));
                continue;
            }
            CountOverflow o;
            o.list = c.list;
            o.count = c.count;
            o.key = std::string(c.count) + " (" + bytes(c.width) + ")";
            o.width = c.width;
            o.length = g.slots;
            o.max = max;
            const uint64_t grows = g.outOfOrder + g.pastFree;
            std::string why;
            if (g.outOfOrder) why += g.outOfOrder == 1 ? "1 entry is below the highest level before it" : Num(g.outOfOrder) + " entries are below the highest level before them";
            if (g.pastFree) why += (why.empty() ? "" : ", ") + (g.pastFree == 1 ? std::string("1 is past the free slots") : Num(g.pastFree) + " are past the free slots");
            o.what = rt + " LVLO: " + Num(g.entries) + (g.entries == 1 ? " entry" : " entries") + " under LLCT " + Num(g.llct) + " need " + Num(g.slots) +
                     " slots in the array the loader builds (" + Num(grows) + (grows == 1 ? " of them grows it" : " of them grow it") + (why.empty() ? "" : ": " + why) + ") and " + c.count +
                     " (" + bytes(c.width) + ") can say at most " + Num(max) + "; the count byte wraps and entries are lost: the Creation Kit saves LLCT " + Num(g.savedKept) +
                     (g.savedKept == 0 ? std::string(" and no entries (the byte ends as 0)")
                                       : " with the last " + (g.savedKept == 1 ? std::string("entry") : Num(g.savedKept) + " entries") + " that " + (g.savedKept == 1 ? "has" : "have") + " a form") +
                     " (when the byte passes 256 the loader starts a new array, and every entry after it grows that one too), and in the game the entry that passes 256 frees the earlier ones";
            out.push_back(std::move(o));
            continue;
        }
        if (n > max) add(c.list, c.count, c.width, n, max, bytes(c.width));
    }
    for (const CountInField& c : kCountedInField) {
        if (!CountAppliesTo(c.rt, rt)) continue;
        const uint64_t n = Occurrences(subs, c.list), max = CountInFieldMax(c);
        if (n > max) add(c.list, std::string(c.holder) + "." + c.field, c.width, n, max, bytes(c.width) + (c.width == 2 ? ", signed" : ""));
    }
    // class C counts that sit in a field narrower than their list can grow: DEST.count (one byte) of the DSTD stages, and
    // the 14 bits of XRMR's linked rooms.
    // (judged whether the holder is there or not: a list with no DEST / XRMR is no longer than its count could say either)
    if (const uint64_t n = Occurrences(subs, "DSTD"); n > 0xFF) add("DSTD", "DEST.count", 1, n, 0xFF, "1 byte");
    if (const uint64_t n = Occurrences(subs, "XLRM"); n > 0x3FFF) add("XLRM", "XRMR.linked_rooms_count", 2, n, 0x3FFF, "14 bits");
    return out;
}

std::vector<CountMismatch> NewCountMismatches(const std::vector<CountMismatch>& now, const std::vector<CountMismatch>* before) {
    std::set<std::string> was;
    if (before)
        for (const CountMismatch& m : *before) was.insert(m.key);
    std::vector<CountMismatch> out;
    for (const CountMismatch& m : now)
        if (!was.count(m.key)) out.push_back(m);
    return out;
}

FileCounts FileCountsOf(const Node& root) {
    FileCounts fc;
    std::function<uint32_t(const Node&, bool)> walk = [&](const Node& n, bool interior) -> uint32_t {
        uint32_t count = 0;
        for (const auto& c : n.children) {
            ++count;
            if (c->isGroup) {
                count += walk(*c, interior || c->groupType() == 2 || c->groupType() == 3);
            } else if (interior && Is(c->sig(), "CELL")) {
                ++fc.interiorCells;
            }
        }
        return count;
    };
    fc.records = walk(root, false);
    if (fc.records) --fc.records;  // TES4
    if (root.children.empty() || root.children.front()->isGroup) return fc;
    Bytes scratch;
    const uint8_t* body;
    size_t size;
    if (!Document::PlainBody(*root.children.front(), &scratch, &body, &size)) return fc;
    for (const SubView& s : ParseBody(body, size).subs) {
        if (Is(s.sig, "HEDR") && s.size >= 8 && !fc.hasHedr) {
            fc.hasHedr = true;
            fc.hedr = static_cast<uint32_t>(LE(s.data + 4, 4));
        } else if (Is(s.sig, "INCC") && s.size >= 4 && !fc.hasIncc) {
            fc.hasIncc = true;
            fc.incc = static_cast<uint32_t>(LE(s.data, 4));
        }
    }
    return fc;
}

std::vector<CountMismatch> FileCountMismatches(const FileCounts& now, const FileCounts& before) {
    std::vector<CountMismatch> out;
    if (now.hasHedr && before.hasHedr && before.hedr == before.records && now.hedr != now.records) {
        Add(&out, "HEDR.num_records", Num(now.hedr), Num(now.records), "HEDR.num_records is " + Num(now.hedr) + ", the plugin holds " + Num(now.records) + " records and groups");
    }
    if (now.hasIncc && before.hasIncc && before.incc == before.interiorCells && now.incc != now.interiorCells) {
        Add(&out, "INCC.interior_cell_count", Num(now.incc), Num(now.interiorCells), "INCC is " + Num(now.incc) + ", the plugin holds " + Num(now.interiorCells) + " interior cells");
    }
    return out;
}

}  // namespace skqe::edit
