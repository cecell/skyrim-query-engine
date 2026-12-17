// check: scan and advise. See check.h.
#include "edit/check.h"

#include "platform/platform.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <thread>
#include <unordered_map>

#include "edit/counts.h"
#include "edit/cycles.h"
#include "edit/nav_scan.h"
#include "edit/persistence.h"
#include "edit/record_body.h"

namespace skqe::edit {

namespace {

uint32_t U32(const uint8_t* p) { return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24; }

std::string Lower(std::string s) {
    for (auto& c : s) c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string Hex(uint32_t v, int digits) {
    char buf[16];
    snprintf(buf, sizeof(buf), "%0*X", digits, v);
    return buf;
}

bool EndsWith(const std::string& low, const char* ext) {
    size_t n = std::strlen(ext);
    return low.size() >= n && low.compare(low.size() - n, n, ext) == 0;
}

std::string Narrow(const std::wstring& w) {
    return skqe::platform::ToUtf8(w);
}

std::wstring Widen(const std::string& s) {
    return skqe::platform::FromUtf8(s);
}

// The record types whose header flag 0x4000 is Partial Form (the reference flag tables name it on these three only;
// on every other type the bit has no name).
bool PartialFormType(const std::string& t) { return t == "CELL" || t == "WRLD" || t == "DIAL"; }

std::string LabelText(uint32_t label) {
    std::string s;
    for (int i = 0; i < 4; ++i) {
        char c = static_cast<char>(label >> (8 * i));
        s += (c >= 0x20 && c <= 0x7E) ? c : '?';
    }
    return s;
}

// Every code a check can report (UnknownCheckCodes).
const char* const kCodes[] = {"NOT_A_PLUGIN", "DAMAGED_STRUCTURE", "DAMAGED_RECORD", "COMPRESSED_WONT_INFLATE", "PARTIAL_FORM",
                              "UNNAMED_RECORD_FLAG", "PERSISTENT_GROUP_NOT_FLAGGED", "FLAGGED_IN_TEMPORARY_GROUP", "LOW_ID_WITHOUT_171",
                              "LOW_ID_REF_WITHOUT_171", "LOW_ID_NO_MASTER", "CK_CRASH_FIELD", "HEDR_MISSING", "HEDR_170", "HEDR_094", "HEDR_VERSION_UNKNOWN",
                              "HEDR_COUNT", "NEXT_OBJECT_ID", "NEXT_OBJECT_ID_LIGHT", "MASTER_DUPLICATE", "MASTER_UNUSED", "MASTER_MISSING",
                              "MASTER_ORDER", "MASTER_GROUP_ORDER", "ONAM_MISSING", "ONAM_EXTRA", "TOP_GROUP_LABEL", "INVALID_REF",
                              "WRONG_TYPE", "LEVELED_CYCLE", "TEMPLATE_CYCLE", "WORLD_PARENT_CYCLE", "LOCATION_PARENT_CYCLE",
                              "PERK_CHAIN_CYCLE", "HEADER_DAMAGED", "LOCALIZED_DAMAGE", "MEMBER_OUTSIDE_ITEM",
                              "ITEM_NOT_CLOSED", "COUNT_MISMATCH", "SUBRECORD_UNDECODABLE", "SUBRECORD_UNKNOWN_LAYOUT"};

// The validation rules that only say a count equals (or does not exceed) its list: COUNT_MISMATCH is their one judge.
bool IsCountRule(const std::string& id) {
    static const char* const kIds[] = {"A-CELL-021", "C-LVLI-003", "E-SMQN-001", "E-SMQN-002", "G-MGEF-004", "S-SHARED-040", "S-SHARED-100",
                                       "S-SHARED-103", "S-SHARED-104", "S-SHARED-110", "S-SHARED-111", "S-SHARED-121"};
    for (const char* k : kIds)
        if (id == k) return true;
    if (id.rfind("B-IMAD-", 0) == 0) {
        const int n = std::atoi(id.c_str() + 7);
        return n >= 2 && n <= 56;
    }
    return false;
}

bool IsPlaced(const std::string& t) {
    return t == "REFR" || t == "ACHR" || t == "PGRE" || t == "PMIS" || t == "PARW" || t == "PBEA" || t == "PFLA" ||
           t == "PCON" || t == "PBAR" || t == "PHZD";
}

// Field signatures the Creation Kit crashes on when it loads them on that record type (a round-trip test of every
// field signature no Bethesda plugin holds, each loaded and saved by the CK). XPPA crashes there because the
// fields that follow it on a reference are missing; PKE2 only together with PKFD.
struct CrashField {
    const char* type;
    const char* sig;
    const char* with;  // crashes only when this one is in the record too
};
const CrashField kCrashFields[] = {
    {"CELL", "XAPR", nullptr}, {"CELL", "XPPA", nullptr}, {"PACK", "PKDD", nullptr}, {"PACK", "PKPT", nullptr},
    {"PACK", "PKE2", "PKFD"},  {"PARW", "XPPA", nullptr}, {"PBEA", "XPPA", nullptr}, {"PCON", "XPPA", nullptr},
    {"PFLA", "XPPA", nullptr}, {"PGRE", "XPPA", nullptr}, {"PHZD", "XPPA", nullptr}, {"PMIS", "XPPA", nullptr},
};

// What the first bytes of a file that is not a plugin look like.
std::string WhatIsIt(const uint8_t* p, size_t n, size_t total) {
    if (total == 0) return "an empty file";
    bool zeros = true;
    for (size_t i = 0; i < n && zeros; ++i) zeros = p[i] == 0;
    if (zeros) return n == total ? "zero-filled" : "zero-filled at the start";
    size_t i = 0;
    if (n >= 3 && p[0] == 0xEF && p[1] == 0xBB && p[2] == 0xBF) i = 3;
    while (i < n && (p[i] == ' ' || p[i] == '\t' || p[i] == '\r' || p[i] == '\n')) ++i;
    if (i < n && p[i] == '<') return "XML or HTML text (a saved web page or an error page instead of the plugin?)";
    if (n >= 4 && std::memcmp(p, "PK\x03\x04", 4) == 0) return "a zip archive";
    if (n >= 4 && std::memcmp(p, "Rar!", 4) == 0) return "a RAR archive";
    if (n >= 4 && std::memcmp(p, "7z\xBC\xAF", 4) == 0) return "a 7z archive";
    if (n >= 4 && std::memcmp(p, "BSA\0", 4) == 0) return "a BSA archive";
    if (n >= 4 && std::memcmp(p, "TES3", 4) == 0) return "a Morrowind plugin (TES3)";
    std::string head;
    for (size_t k = 0; k < std::min<size_t>(n, 4); ++k) head += (k ? " " : "") + Hex(p[k], 2);
    return "no TES4 header (starts with " + head + ")";
}

struct RecordAt {
    const Node* node;
    uint32_t groupType;  // the group it sits in directly
};

void Collect(const Node& n, uint32_t groupType, std::vector<RecordAt>* out, std::vector<uint32_t>* labels) {
    for (const auto& c : n.children) {
        if (c->isGroup) {
            uint32_t t = c->groupType();
            if (t == 1 || (t >= 6 && t <= 10)) labels->push_back(c->groupLabel());
            Collect(*c, t, out, labels);
        } else {
            out->push_back({c.get(), groupType});
        }
    }
}

struct Header {
    bool usable = false;
    float version = 0;
    uint32_t count = 0, next = 0;
    bool hasOnam = false;
    std::vector<uint32_t> onam;
};

Header ReadHeader(const Document& doc) {
    Header h;
    Bytes scratch;
    const uint8_t* body;
    size_t size;
    if (!Document::PlainBody(*doc.tes4(), &scratch, &body, &size)) return h;
    ParsedBody p = ParseBody(body, size);
    for (const SubView& s : p.subs) {
        std::string sig = SigText(s.sig);
        if (sig == "HEDR" && s.size >= 12 && !h.usable) {
            std::memcpy(&h.version, s.data, 4);
            h.count = U32(s.data + 4);
            h.next = U32(s.data + 8);
            h.usable = true;
        } else if (sig == "ONAM") {
            h.hasOnam = true;
            h.onam.clear();  // the last ONAM wins, as in the game and the Creation Kit
            for (size_t k = 0; k + 4 <= s.size; k += 4) h.onam.push_back(U32(s.data + k));
        }
    }
    return h;
}

// Whether the cycle rule of `kind` is selected (check --rule); with the validation layer off every one is.
bool CycleKindSelected(const CycleKind& kind, const CheckOptions& opt) {
    if (!opt.validation.rules) return true;
    const ValidationRule* r = opt.validation.rules->Find(kind.rule);
    return !r || RuleSelected(*r, opt.validation);
}

}  // namespace

// The cycle findings of one plugin in a load order: a group is reported when this plugin's copy wins one of its members; the
// example cycle starts at such a member.
void LoadOrderCycleFindings(LoadOrderGraph& graph, const std::string& plugin, const CheckOptions& opt, std::vector<Finding>* out) {
    for (auto& [k, g] : graph.GroupsOf(plugin)) {
        CycleGroup mine = *g;
        mine.example = graph.ExampleThrough(CycleKinds()[k], mine, graph.FirstOf(mine, plugin));
        const CycleKind& kind = graph.ReportKind(mine.members);
        if (!CycleKindSelected(kind, opt)) continue;
        std::string plugins;
        for (const std::string& p : g->plugins) plugins += (plugins.empty() ? "" : ", ") + p;
        Finding f{"error", kind.code, graph.Key(mine.example.front()), kind.type, kind.field,
                  graph.Describe(kind, mine, "seen in the load order; the plugins whose copies make it: " + plugins),
                  CycleGameText(kind, g->certain, g->mask), "", "", kind.rule};
        out->push_back(std::move(f));
    }
}

CheckReport CycleOnlyReport(const std::string& plugin, const CheckOptions& opt) {
    CheckReport rep;
    rep.plugin = plugin;
    rep.opened = true;
    if (!opt.loadOrder || !opt.loadOrder->Has(plugin)) {
        rep.skipped.push_back("cycles: " + plugin + " is not in the load order");
        return rep;
    }
    LoadOrderCycleFindings(*opt.loadOrder, plugin, opt, &rep.findings);
    return rep;
}

namespace {

struct Checker {
    Document& doc;
    Editor& ed;
    const CheckOptions& opt;
    CheckReport& rep;
    std::vector<std::string> masters;
    uint32_t self = 0;
    std::wstring dir;  // the masters' folder, or empty
    std::set<uint32_t> danglingOwn;  // own object IDs that references name and no record holds
    const PatternCatalog* catalog = nullptr;
    bool localizedPlugin = false;
    std::vector<std::vector<Finding>> validationPer;  // the validation layer's findings, per record

    std::string FormKey(uint32_t stored) const {
        uint32_t h = stored >> 24;
        const std::string& owner = h < masters.size() ? masters[h] : doc.name();
        return owner + ":" + Hex(stored & 0xFFFFFF, 6);
    }

    static Finding Make(const char* severity, const char* code, std::string form, std::string type, std::string field,
                        std::string what, std::string game, std::string fix) {
        return Finding{severity, code, std::move(form), std::move(type), std::move(field), std::move(what), std::move(game), std::move(fix), ""};
    }

    // A reference that resolved to `type` (or to nothing: found false): its finding, if any.
    void JudgeRef(const std::string& form, const std::string& rt, const Editor::FormRef& r, bool found, const std::string& type,
                  std::vector<Finding>* out) const {
        const std::string sig = SigText(r.sig);
        const std::string field = sig + (r.path.empty() ? "" : r.path[0] == '[' ? r.path : "." + r.path);
        if (!found) {
            uint32_t h = r.value >> 24;
            const std::string& owner = h < masters.size() ? masters[h] : doc.name();
            // Skyrim.esm's object IDs below 0x800 are the engine's own forms (the player's reference 000014 among
            // them): the game makes some that no file holds.
            if (Lower(owner) == "skyrim.esm" && (r.value & 0xFFFFFF) < 0x800) return;
            out->push_back(Make("warning", "INVALID_REF", form, rt, sig,
                                field + " -> " + FormKey(r.value) + ": " + owner + " has no record with that ID",
                                "the reference names no form: the game and the Creation Kit read it as none", ""));
            return;
        }
        const std::vector<std::string>* allowed =
            r.typed ? (r.types.empty() ? nullptr : &r.types) : Editor::FieldFormTypes(rt, r.sig, r.path);
        if (!allowed || std::find(allowed->begin(), allowed->end(), type) != allowed->end()) return;
        std::string list;
        for (const auto& t : *allowed) list += (list.empty() ? "" : " or ") + t;
        out->push_back(Make("warning", "WRONG_TYPE", form, rt, sig,
                            field + " -> " + FormKey(r.value) + " is a " + type + "; " + rt + "." + field + " holds " + list,
                            "the game expects a " + list + " there: a form of another type is not used as one", ""));
    }

    void Run() {
        masters = MastersOfDocument(doc);
        localizedPlugin = (doc.tes4()->flags() & 0x80) != 0;
        self = static_cast<uint32_t>(masters.size());
        dir = opt.data;
        if (dir.empty() && !rep.path.empty()) dir = std::filesystem::path(rep.path).parent_path().wstring();
        if (!dir.empty()) ed.SetDataFolder(dir);
        doc.Index();  // built once, before the threads read it
        Header hdr = ReadHeader(doc);
        std::vector<RecordAt> recs;
        std::vector<uint32_t> labels;
        Collect(doc.root(), 0, &recs, &labels);
        if (!recs.empty() && SigText(recs.front().node->sig()) == "TES4") recs.erase(recs.begin());
        rep.records = recs.size();

        const bool lowIdsRead171 = hdr.usable && hdr.version >= 1.705f;
        // An LE plugin (HEDR 0.94): its low IDs are fixed by converting it, not by stamping 1.71 on unconverted records.
        const bool le = hdr.usable && hdr.version >= 0.935f && hdr.version < 0.945f;
        const std::string leNote = le ? "; HEDR 0.94 (a plugin for the 2011 game): its records need converting to the SE layout (form 44) "
                                        "first, which a 1.71 header stamp does not do, so no fix is offered"
                                      : "";
        const std::string lowFix = le ? "" : "set-header-171";
        const bool isSkyrim = Lower(doc.name()) == "skyrim.esm";
        std::string versionText = "?";
        if (hdr.usable) {
            char vt[32];
            snprintf(vt, sizeof(vt), "%.2f", hdr.version);
            versionText = vt;
        }

        // Per record, on all cores; findings kept in file order. References into masters this file doesn't override
        // are judged afterwards, on one thread (the masters' files are opened then).
        struct Pending {
            size_t rec;
            Editor::FormRef ref;
        };
        std::vector<std::vector<Finding>> per(recs.size());
        // COED +4 that is a Global's FormID by the ops' rule (an NPC_ owner): judged with the other references, so
        // INVALID_REF and the next object ID agree with what the ops (refresh-header, renumber ...) do with it.
        const std::unordered_map<const Node*, std::vector<Editor::FormRef>> coedGlobals = ed.CoedGlobalRefs();
        unsigned threads = std::max(1u, std::thread::hardware_concurrency());
        std::vector<std::vector<Pending>> pending(threads);
        std::vector<std::vector<char>> usedBy(threads, std::vector<char>(self + 1, 0));
        std::vector<uint64_t> unscanned(threads, 0);
        std::vector<std::vector<uint32_t>> danglingBy(threads);
        std::atomic<size_t> nextRec{0};
        auto work = [&](unsigned slot) {
            std::vector<char>& used = usedBy[slot];
            for (size_t i; (i = nextRec++) < recs.size();) {
                const Node& n = *recs[i].node;
                std::vector<Finding>& out = per[i];
                const std::string type = SigText(n.sig());
                const uint32_t id = n.formId();
                const std::string form = FormKey(id);
                const uint32_t h = id >> 24;
                if (h < self) used[h] = 1;
                const bool override_ = h < self;

                if ((n.flags() & 0x4000) && !PartialFormType(type)) {
                    out.push_back(Make("note", "UNNAMED_RECORD_FLAG", form, type, "flags",
                                       "record flag 0x4000 is set; on a " + type + " it has no name (Partial Form is a CELL, WRLD and DIAL flag)",
                                       "no effect of it on this record type is known", ""));
                } else if (n.flags() & 0x4000) {
                    out.push_back(Make("warning", "PARTIAL_FORM", form, type, "flags",
                                       "record flag 0x4000 (partial form) is set",
                                       override_ ? "the Creation Kit reads none of this record's fields and a CK save writes the master's data in their place"
                                                 : "no original to complete: the game and the Creation Kit skip the record",
                                       ""));
                }
                if (recs[i].groupType == 8 && IsPlaced(type) && !(n.flags() & 0x400)) {
                    out.push_back(Make("warning", "PERSISTENT_GROUP_NOT_FLAGGED", form, type, "flags",
                                       "in a cell's persistent group without the Persistent flag (0x400)",
                                       "the group and the flag disagree; other editors refuse to save the plugin", ""));
                } else if (recs[i].groupType == 9 && IsPlaced(type) && (n.flags() & 0x400)) {
                    out.push_back(Make("note", "FLAGGED_IN_TEMPORARY_GROUP", form, type, "flags",
                                       "Persistent flag (0x400) set on a reference in a cell's temporary group",
                                       "a Creation Kit save moves it to the persistent group; in a master-group plugin the game creates it only when its cell loads",
                                       ""));
                }
                // No masters: every object ID below 0x800 is the engine's own form, whatever the version.
                if (self == 0 && !isSkyrim && (id & 0xFFFFFF) != 0 && (id & 0xFFFFFF) < 0x800) {
                    out.push_back(Make("error", "LOW_ID_NO_MASTER", form, type, "",
                                       "object ID below 0x800 in a plugin with no masters",
                                       "the game reads it as one of the engine's own forms: this record is lost or overrides the wrong form", ""));
                } else if (h == self && !isSkyrim && !lowIdsRead171 && (id & 0xFFFFFF) < 0x800) {
                    out.push_back(Make("error", "LOW_ID_WITHOUT_171", form, type, "",
                                       "object ID below 0x800 in a plugin with HEDR " + versionText + " (below 1.71)",
                                       "the game reads it as Skyrim.esm's form with that ID: this record is lost or overrides the wrong form" + leNote,
                                       lowFix));
                }

                Bytes scratch;
                const uint8_t* body;
                size_t size;
                if (!Document::PlainBody(n, &scratch, &body, &size)) {
                    out.push_back(Make("error", "COMPRESSED_WONT_INFLATE", form, type, "",
                                       "the compressed record body will not inflate", "the record cannot be read", ""));
                    continue;
                }
                ParsedBody parsed = ParseBody(body, size);
                if (parsed.issue != BodyIssue::None) {
                    bool trailing = parsed.issue == BodyIssue::TrailingBytes;
                    out.push_back(Make(trailing ? "warning" : "error", "DAMAGED_RECORD", form, type, "",
                                       std::string("the body does not split into fields: ") + BodyIssueName(parsed.issue) +
                                           " at body offset " + std::to_string(parsed.issueOffset),
                                       trailing ? "the bytes after the last field are not read" : "fields from that point are read wrong or not at all",
                                       ""));
                    continue;
                }
                // A field written only inside an item that runs to an end marker (a quest alias's, a perk entry point's)
                // standing outside every such item: the Creation Kit and the game read it as no alias's (or drop it).
                for (size_t k : ed.MembersOutsideItems(type, parsed.subs)) {
                    std::string sig(parsed.subs[k].sig.data(), 4);
                    out.push_back(Make("warning", "MEMBER_OUTSIDE_ITEM", form, type, sig,
                                       sig + " (subrecord " + std::to_string(k) + ") is a field of an item it stands outside of",
                                       "the field belongs to an alias or a perk entry and is read by its place there", ""));
                }
                for (size_t k : ed.UnclosedItems(type, parsed.subs)) {
                    std::string sig(parsed.subs[k].sig.data(), 4);
                    out.push_back(Make("warning", "ITEM_NOT_CLOSED", form, type, sig,
                                       sig + " (subrecord " + std::to_string(k) + ") opens an item whose end marker never comes (another item opens first, or the record ends)",
                                       "the fields after it are read as the next item's, or the item runs on", ""));
                }
                // A structural count that disagrees with its list, in every record, changed or not (counts.h).
                if (catalog) {
                    for (const CountMismatch& m : CountMismatches(type, n.formVersion(), localizedPlugin, parsed.subs, *catalog)) {
                        // A subrecord that is too short for its own counts or has bytes left past them is not a count
                        // against a list: it may be damage or a layout the catalogue does not know, and no check code
                        // is for it (the ops still refuse to make one).
                        if (m.decode) continue;
                        // The severity of the validation rule that judges the same count when the rules are loaded, else the
                        // count's own class (counts.cpp: error where the game reads the list through the count or crashes).
                        std::string sev = m.severity;
                        if (opt.validation.rules && !m.rule.empty())
                            if (const ValidationRule* vr = opt.validation.rules->Find(m.rule)) sev = vr->severity == "info" ? "note" : vr->severity;
                        Finding f = Make(sev.c_str(), "COUNT_MISMATCH", form, type, m.field, m.what, m.game, "");
                        if (!m.setPath.empty()) {
                            if (!m.noFix.empty()) {
                                f.noFix = m.noFix;
                            } else if (m.limit && m.actual > m.limit) {
                                f.noFix = m.field + " holds at most " + std::to_string(m.limit) + " and the list has " + std::to_string(m.actual) +
                                          " entries: not fixable (the list is too long for its count; shorten the list)";
                            } else {
                                f.fix = "set-count";
                                f.fixField = m.setPath;
                                f.fixValue = std::to_string(m.actual);
                            }
                        }
                        if (m.setPath.empty()) f.noFix = !m.noFix.empty() ? m.noFix : m.field + ": no automatic fix (add or remove the count by hand: add-sub / remove-sub)";
                        out.push_back(std::move(f));
                    }
                    // A subrecord that does not decode with the catalogue, or has bytes left past its layout.
                    if (type != "NVNM") {  // (navmeshes: C-NAVM-017)
                        RecordContext rc(type, n.formVersion(), localizedPlugin);
                        for (const SubView& sv : parsed.subs) {
                            const std::string fs = SigText(sv.sig);
                            const DecodeContext& dctx = rc.Next(fs, sv.data, sv.size);
                            const Pattern* pat = catalog->Find(type, fs);
                            if (!pat || fs == "NVNM") continue;
                            // Text stored where a localized plugin keeps a string ID is LOCALIZED_DAMAGE's: only that string
                            // part is left out (GMST.DATA and PERK.EPFD hold an lstring in one arm of a union).
                            const bool hasLstring = localizedPlugin && !catalog->LstringClass(type, fs).empty();
                            std::string problem;
                            std::vector<UnknownLayout> unknown;
                            try {
                                UnknownLayoutScope watch(&unknown);
                                FieldCapture cap;
                                CaptureSubrecord(*pat, sv.data, sv.size, dctx, [](uint32_t) { return true; }, &cap);
                                bool stringPart = false;
                                if (hasLstring && !cap.tail.empty()) {
                                    std::vector<TraceLeaf> leaves;
                                    TraceSubrecord(*pat, sv.data, sv.size, dctx, &leaves);
                                    for (const TraceLeaf& l : leaves) stringPart = stringPart || (l.pattern && LeafTypeName(*l.pattern) == "lstring");
                                }
                                if (!cap.tail.empty() && !stringPart) problem = fs + " has " + std::to_string(cap.tail.size()) + " byte(s) left over past its layout (" + std::to_string(sv.size) + " bytes, " +
                                                                 std::to_string(sv.size - cap.tail.size()) + " read)";
                            } catch (const std::exception& ex) {
                                if (!(hasLstring && LeafTypeName(*pat) == "lstring"))
                                    problem = fs + " (" + std::to_string(sv.size) + " bytes) does not decode: " + ex.what();
                            }
                            // A size or value the catalogue's cases do not cover, read as raw bytes ("unknown"): the field
                            // decodes, but only as bytes, so no value of it is known or editable.
                            for (const UnknownLayout& u : unknown) {
                                std::string known;
                                for (const std::string& c : u.cases) known += (known.empty() ? "" : ", ") + c;
                                const bool bySize = u.selector == "$_remaining";
                                out.push_back(Make("warning", "SUBRECORD_UNKNOWN_LAYOUT", form, type, fs,
                                                   fs + " (" + std::to_string(sv.size) + " bytes) only decodes as raw bytes: the catalogue knows " +
                                                       (bySize ? "the sizes " : "the values ") + known + (bySize ? " (bytes)" : " of " + u.selector),
                                                   "the layout is not one the catalogue knows: the field's values are not decoded and cannot be edited by name",
                                                   ""));
                            }
                            if (!problem.empty())
                                out.push_back(Make("warning", "SUBRECORD_UNDECODABLE", form, type, fs, problem,
                                                   "the game reads the field by its layout: bytes past it are not read, and a field too short for it reads wrong or not at all; "
                                                   "or the catalogue does not know this layout",
                                                   ""));
                        }
                    }
                }
                for (const CrashField& c : kCrashFields) {
                    if (type != c.type) continue;
                    bool has = false, hasWith = c.with == nullptr;
                    for (const SubView& s : parsed.subs) {
                        if (std::memcmp(s.sig.data(), c.sig, 4) == 0) has = true;
                        if (c.with && std::memcmp(s.sig.data(), c.with, 4) == 0) hasWith = true;
                    }
                    if (has && hasWith) {
                        out.push_back(Make("error", "CK_CRASH_FIELD", form, type, c.sig,
                                           std::string(c.sig) + (c.with ? std::string(" with ") + c.with : std::string()) + " on " + type +
                                               ": field signature the Creation Kit never writes there",
                                           "the Creation Kit crashes loading the plugin", ""));
                    }
                }
                std::vector<Editor::FormRef> ids;
                if (!ed.FormRefsOf(n, &ids)) {
                    ++unscanned[slot];
                    continue;
                }
                if (auto cg = coedGlobals.find(&n); cg != coedGlobals.end()) ids.insert(ids.end(), cg->second.begin(), cg->second.end());
                size_t lowRefs = 0;
                std::string firstLow, firstOwnLow;
                size_t ownLowRefs = 0;
                for (const Editor::FormRef& ref : ids) {
                    const Sig& sig = ref.sig;
                    const uint32_t v = ref.value;
                    uint32_t vh = v >> 24;
                    if (v == 0) continue;
                    if (vh < self) used[vh] = 1;
                    // Where it points: this file's records (its own, and its overrides) here; the rest of a master's
                    // forms after the threads.
                    const uint32_t key = vh >= self ? (self << 24 | (v & 0xFFFFFF)) : v;
                    const std::vector<Path>* at = doc.Find(key);
                    const Node* target = at && !at->empty() ? doc.At((*at)[0]) : nullptr;
                    if (target) {
                        JudgeRef(form, type, ref, true, SigText(target->sig()), &out);
                    } else if (vh >= self) {
                        JudgeRef(form, type, ref, false, "", &out);
                        // An own ID no record holds: HEDR's next object ID must stay past it (below 0x800 without
                        // masters or under 1.70 it is the engine's or Skyrim.esm's form, not this plugin's).
                        const uint32_t oid = v & 0xFFFFFF;
                        if (oid != 0 && !((self == 0 || !lowIdsRead171) && oid < 0x800)) danglingBy[slot].push_back(oid);
                    } else {
                        pending[slot].push_back({i, ref});
                    }
                    // A low ID of any master other than Skyrim.esm (by name, at any index: set-header's rule) is read
                    // as Skyrim.esm's while the header is below 1.71.
                    if (!lowIdsRead171 && vh < self && (v & 0xFFFFFF) < 0x800 && Lower(masters[vh]) != "skyrim.esm") {
                        if (lowRefs++ == 0) firstLow = SigText(sig) + " -> " + FormKey(v);
                    }
                    if (self == 0 && !isSkyrim && (v & 0xFFFFFF) < 0x800) {
                        if (ownLowRefs++ == 0) firstOwnLow = SigText(sig) + " -> " + FormKey(v);
                    }
                }
                if (ownLowRefs) {
                    // A warning: a plugin with no masters may mean the engine's form (the player, 000014).
                    out.push_back(Make("warning", "LOW_ID_NO_MASTER", form, type, firstOwnLow.substr(0, 4),
                                       std::to_string(ownLowRefs) + " reference(s) to an object ID below 0x800 in a plugin with no masters, first " + firstOwnLow,
                                       "the game reads them as the engine's own forms, never as this plugin's", ""));
                }
                if (lowRefs) {
                    out.push_back(Make("error", "LOW_ID_REF_WITHOUT_171", form, type, firstLow.substr(0, 4),
                                       std::to_string(lowRefs) + " reference(s) to a master's object ID below 0x800 with HEDR below 1.71, first " + firstLow,
                                       "the game reads them as Skyrim.esm's forms with those IDs" + leNote, lowFix));
                }
            }
        };
        std::vector<std::thread> pool;
        for (unsigned t = 1; t < threads; ++t) pool.emplace_back(work, t);
        work(0);
        for (auto& t : pool) t.join();

        std::vector<char> used(self + 1, 0);
        for (const auto& u : usedBy)
            for (size_t k = 0; k < used.size(); ++k) used[k] = used[k] || u[k];
        for (uint32_t l : labels)
            if ((l >> 24) < self) used[l >> 24] = 1;
        uint64_t notScanned = 0;
        for (uint64_t u : unscanned) notScanned += u;
        for (const auto& d : danglingBy) danglingOwn.insert(d.begin(), d.end());

        // References into masters: resolved in their files (the last master that holds the form wins, so forms a
        // later master injects under an earlier one's index are found). Without the files: not judged, and said.
        std::unordered_map<uint32_t, std::pair<int, std::string>> seen;
        uint64_t notChecked = 0;
        std::vector<Pending> all;
        for (auto& v : pending) all.insert(all.end(), v.begin(), v.end());
        std::stable_sort(all.begin(), all.end(), [](const Pending& a, const Pending& b) { return a.rec < b.rec; });
        for (const Pending& p : all) {
            auto it = seen.find(p.ref.value);
            if (it == seen.end()) {
                std::string t;
                int there = -1;
                if (!dir.empty()) there = ed.FormTypeOf(p.ref.value, &t);
                it = seen.emplace(p.ref.value, std::make_pair(there, t)).first;
            }
            if (it->second.first < 0) {
                ++notChecked;
                continue;
            }
            const Node& n = *recs[p.rec].node;
            JudgeRef(FormKey(n.formId()), SigText(n.sig()), p.ref, it->second.first == 1, it->second.second, &per[p.rec]);
        }
        if (notChecked && !dir.empty()) {
            rep.skipped.push_back("references: " + std::to_string(notChecked) +
                                  " reference(s) into masters whose files can't be read were not checked");
        }

        if (opt.validation.rules) {
            validationPer.assign(recs.size(), {});
            Validate(recs);
        }

        DamageChecks();
        HeaderChecks(hdr, lowIdsRead171);
        TopGroupChecks();
        MasterChecks(used, notScanned);
        OnamChecks(hdr);
        for (size_t i = 0; i < per.size(); ++i) {
            // One finding per count: where COUNT_MISMATCH reports a record's count, the validation rule that says the
            // same of it (the equality rules of counts) is left out.
            bool counted = false;
            for (const Finding& f : per[i]) counted = counted || f.code == "COUNT_MISMATCH";
            for (auto& f : per[i]) rep.findings.push_back(std::move(f));
            if (i < validationPer.size()) {
                for (auto& f : validationPer[i]) {
                    if (counted && IsCountRule(f.code)) continue;
                    rep.findings.push_back(std::move(f));
                }
            }
        }
        CycleChecks(recs);
    }

    // Light masters by file: the game finds a light master's form by the low 12 bits of its object ID.
    bool MasterIsLight(uint32_t h) {
        if (h >= masters.size() || dir.empty()) return false;
        std::string low = Lower(masters[h]);
        if (EndsWith(low, ".esl")) return true;
        std::filesystem::path p = std::filesystem::path(dir) / std::filesystem::path(Widen(masters[h]));
        std::ifstream f(p, std::ios::binary);
        uint8_t head[12] = {};
        if (!f.read(reinterpret_cast<char*>(head), sizeof(head))) return false;
        return std::memcmp(head, "TES4", 4) == 0 && (U32(head + 8) & 0x200) != 0;
    }

    // The navmesh integrity rules (nav_scan.h): the plugin's navmeshes, info entries and doors, judged with its masters.
    void NavChecks() {
        const auto want = [&](const std::string& id) {
            const ValidationRule* r = opt.validation.rules->Find(id);
            return r && r->status == "code" && RuleSelected(*r, opt.validation);
        };
        bool any = false;
        for (const std::string& id : navscan::NavIntegrityRuleIds()) any = any || want(id);
        if (!any) return;
        static std::mutex navLock;
        static std::map<std::wstring, std::unique_ptr<navscan::NavCache>> caches;
        std::lock_guard<std::mutex> guard(navLock);
        auto& slot = caches[dir];
        if (!slot) slot = std::make_unique<navscan::NavCache>(*catalog, dir.empty() ? std::vector<std::wstring>() : std::vector<std::wstring>{dir});
        navscan::NavCache& cache = *slot;
        std::string why;
        navscan::NavCache::Loaded* me = doc.path().empty() ? cache.OpenBytes(doc.input(), doc.inputSize(), doc.name(), &why) : cache.Open(doc.path(), &why);
        if (!me) {
            rep.skipped.push_back("navmesh checks: the plugin could not be read again (" + why + ")");
            return;
        }
        bool relevant = !me->scan->navs.empty() || me->scan->hasNavi;
        for (const auto& d : me->scan->doors) relevant = relevant || d.hasXndp;
        if (!relevant) {
            cache.Release(me);
            return;
        }
        std::vector<std::string> missing;
        std::vector<navscan::NavCache::Loaded*> chain = cache.Chain(me, &missing);
        if (const std::vector<std::string> amb = cache.TakeAmbiguous(); !amb.empty()) {
            for (const std::string& a : amb) rep.skipped.push_back("navmesh checks: ambiguous file name, not judged: " + a);
            cache.Release(me);
            return;
        }
        navscan::Options no;
        no.enabled = [&](const std::string& id) {
            if (!want(id)) return false;
            // With a master missing, what points into the masters is not judged.
            const int n = std::atoi(id.c_str() + 7);
            return missing.empty() || n < 24 || n == 37 || n == 38 || (n >= 41 && n < 50) || n == 55;
        };
        if (!missing.empty()) {
            std::string list;
            for (const std::string& m : missing) list += (list.empty() ? "" : ", ") + m;
            rep.skipped.push_back("navmesh checks: " + list + " not found (give --data): portals, navmesh info entries, doors and navmeshes held by two master files were not judged");
        }
        std::vector<navscan::Finding> fs;
        navscan::NavWorld world(cache, chain);
        if (!world.ambiguity().empty()) {
            rep.skipped.push_back("navmesh checks: " + world.ambiguity());
            cache.Release(me);
            return;
        }
        world.CheckMember(chain.size() - 1, no, &fs);
        for (navscan::Finding& f : fs) {
            const ValidationRule* r = opt.validation.rules->Find(f.rule);
            if (!r) continue;
            const int n = std::atoi(f.rule.c_str() + 7);
            const bool info = n == 29 || n == 30 || n == 31 || n == 32 || n == 34 || n == 39 || n == 40 || (n >= 50 && n <= 54);
            std::string value;
            if (f.tri >= 0) value += "triangle " + std::to_string(f.tri);
            if (f.edge >= 0) value += (value.empty() ? "" : " ") + std::string("edge ") + std::to_string(f.edge);
            if (f.tri2 >= 0) value += (value.empty() ? "" : " and ") + std::string("triangle ") + std::to_string(f.tri2);
            if (f.edge2 >= 0) value += " edge " + std::to_string(f.edge2);
            if (value.empty()) value = f.other.empty() ? "navmesh" : f.other;
            std::string what = (f.cell.empty() ? std::string() : f.cell + ": ") + f.what;
            rep.findings.push_back(Finding{r->severity, r->id, n == 33 && !f.other.empty() ? f.other : f.nav, n == 33 ? "REFR" : info ? "NAVI" : "NAVM", n == 33 ? "XNDP" : n >= 50 && n <= 54 ? "NVPP" : info ? "NVMI" : "NVNM", std::move(what), RuleReason(*r), "", std::move(value)});
        }
        cache.Release(me);
    }

    // The validation layer: every value a rule rejects, as findings of this check.
    void Validate(const std::vector<RecordAt>& recs) {
        std::vector<const Node*> nodes;
        nodes.reserve(recs.size());
        for (const RecordAt& r : recs) nodes.push_back(r.node);
        std::mutex lock;
        std::unordered_map<uint32_t, std::pair<int, std::string>> cache;
        std::vector<int> lightOf(masters.size(), -1);
        TargetTypeFn typeOf = [&](uint32_t stored, std::string* type) -> int {
            const uint32_t h = stored >> 24;
            if (h >= self) {
                const std::vector<Path>* at = doc.Find(self << 24 | (stored & 0xFFFFFF));
                if (!at || at->empty()) return 0;
                *type = SigText(doc.At((*at)[0])->sig());
                return 1;
            }
            if (const std::vector<Path>* at = doc.Find(stored); at && !at->empty()) {
                *type = SigText(doc.At((*at)[0])->sig());
                return 1;
            }
            std::lock_guard<std::mutex> g(lock);
            auto it = cache.find(stored);
            if (it == cache.end()) {
                std::string t;
                int r = dir.empty() ? -1 : ed.FormTypeOf(stored, &t);
                if (r == 0) {
                    if (lightOf[h] < 0) lightOf[h] = MasterIsLight(h) ? 1 : 0;
                    // A light master: only the low 12 bits of the object ID count, as in the game.
                    if (lightOf[h] == 1 && (stored & 0xFFFFFF) > 0xFFF) {
                        r = ed.FormTypeOf(stored & 0xFF000FFF, &t);
                        if (r == 1) t += "@" + Hex(stored & 0xFFF, 6);  // the message says which ID it was found as
                    }
                }
                it = cache.emplace(stored, std::make_pair(r, t)).first;
            }
            *type = it->second.second;
            return it->second.first;
        };
        std::vector<std::vector<RuleFinding>> per;
        std::vector<RuleFinding> file;
        ValidateRecords(doc, nodes, *catalog, opt.validation, typeOf, masters, &per, &file, &rep.validation);
        auto convert = [](RuleFinding& f) {
            return Finding{f.rule->severity, f.rule->id, std::move(f.form), std::move(f.type), std::move(f.field), std::move(f.what),
                           RuleReason(*f.rule), "", std::move(f.value)};
        };
        for (auto& f : file) rep.findings.push_back(convert(f));
        // The persistence rules (persistence.h): code rules that read the plugin, its masters and their references.
        {
            auto selected = [&](const std::string& id) {
                const ValidationRule* r = opt.validation.rules->Find(id);
                return r && r->status == "code" && RuleSelected(*r, opt.validation);
            };
            std::vector<PersistenceFinding> pf;
            CheckPersistence(ed, selected, &pf, &rep.skipped);
            std::unordered_map<const Node*, size_t> at;
            for (size_t i = 0; i < recs.size(); ++i) at[recs[i].node] = i;
            for (auto& f : pf) {
                const ValidationRule* r = opt.validation.rules->Find(f.rule);
                if (!r) continue;
                Finding x{r->severity, r->id, std::move(f.form), std::move(f.type), std::move(f.field), std::move(f.what),
                          f.game.empty() ? RuleReason(*r) : std::move(f.game), "", std::move(f.value)};
                auto it = f.record ? at.find(f.record) : at.end();
                if (it != at.end() && it->second < validationPer.size()) validationPer[it->second].push_back(std::move(x));
                else rep.findings.push_back(std::move(x));
            }
        }
        NavChecks();
        for (const RuleIssue& i : opt.validation.rules->issues())
            rep.skipped.push_back("validation rules: line " + std::to_string(i.line) + (i.rule.empty() ? "" : " (" + i.rule + ")") + ": " + i.reason);
        for (size_t i = 0; i < per.size() && i < validationPer.size(); ++i)
            for (auto& f : per[i]) validationPer[i].push_back(convert(f));
        if (rep.validation.notJudged) {
            const ValidationStats& st = rep.validation;
            const uint64_t other = st.notJudged - st.noRecord - st.unreadable;
            std::string why;
            if (st.noRecord) why += std::to_string(st.noRecord) + " FormID(s) that name no record (see INVALID_REF)";
            if (st.unreadable) why += std::string(why.empty() ? "" : ", ") + std::to_string(st.unreadable) + " into masters whose files can't be read";
            if (other) why += std::string(why.empty() ? "" : ", ") + std::to_string(other) + " of another kind than the rule reads (a text, a list)";
            rep.skipped.push_back("validation: " + std::to_string(st.notJudged) + " value(s) not judged: " + why);
        }
        if (rep.validation.undecodable)
            rep.skipped.push_back("validation: " + std::to_string(rep.validation.undecodable) +
                                  " field(s) do not decode with the catalog and were not judged");
    }

    // A top group's label names the type of the records directly in it (CELL, WRLD and DIAL keep their children in
    // sub-groups).
    void TopGroupChecks() {
        for (const auto& c : doc.root().children) {
            if (!c->isGroup || c->groupType() != 0) continue;
            const std::string label = LabelText(c->groupLabel());
            std::map<std::string, size_t> other;
            for (const auto& k : c->children)
                if (!k->isGroup && SigText(k->sig()) != label) ++other[SigText(k->sig())];
            if (other.empty()) continue;
            std::string list;
            for (const auto& [t, count] : other) list += (list.empty() ? "" : ", ") + std::to_string(count) + " " + t;
            rep.findings.push_back(Make("error", "TOP_GROUP_LABEL", "", "GRUP", label,
                                        "top group labelled " + label + " holds records of another type (" + list + ")",
                                        "the game and the Creation Kit read a top group by its label: its records are read as the wrong type or not at all",
                                        ""));
        }
    }

    // Forms that lead back to themselves (cycles.h): leveled lists (LVLI, LVLN, LVSP) through their entries, NPC_ records
    // through their templates, worlds through a parent whose land, LOD or climate they take, locations, perks. As this
    // plugin sees them: its own records and overrides, and with the masters' files the masters' forms (the last master
    // that holds one wins); or, with a load order (CheckOptions::loadOrder), as the whole order has them, the last plugin
    // that holds a form winning. One finding per strongly connected group, named from the first form of it reached,
    // reported when one of its forms is this file's (load order: when this plugin's copy is a member's winner). A cycle is
    // a structural error: the game crashes or freezes on it. The rule of a kind (X-LVLI-CYCLE, ...) is selected by --rule
    // like the other code rules.
    void CycleChecks(const std::vector<RecordAt>& recs) {
        const auto selected = [&](const CycleKind& kind) { return CycleKindSelected(kind, opt); };
        if (opt.loadOrder) {
            if (opt.loadOrder->Has(doc.name())) {
                LoadOrderCycleFindings(*opt.loadOrder, doc.name(), opt, &rep.findings);
                return;
            }
            rep.skipped.push_back("cycles: " + doc.name() + " is not in the load order: judged with its masters only");
        }
        std::map<std::string, uint64_t> notFollowed;  // label -> forms
        for (const CycleKind* family : CycleFamilies()) {
            bool any = false;
            for (const CycleKind& k : CycleKinds()) any = any || (std::strcmp(k.family, family->type) == 0 && selected(k));
            if (!any) continue;
            std::vector<uint32_t> starts;
            CycleWalker walker(ed);
            for (const RecordAt& r : recs) {
                const CycleKind* k = CycleKindOf(SigText(r.node->sig()));
                if (k && std::strcmp(k->family, family->type) == 0) starts.push_back(walker.Norm(r.node->formId()));
            }
            if (starts.empty()) continue;
            for (const CycleGroup& g : walker.OwnGroups(*family, starts)) {
                const CycleKind& kind = walker.ReportKind(g.members);
                if (!selected(kind)) continue;
                rep.findings.push_back(Make("error", kind.code, walker.Key(g.example.front()), kind.type, kind.field,
                                            walker.Describe(kind, g, "seen from this plugin and its masters"),
                                            CycleGameText(kind, g.certain, g.mask), ""));
                rep.findings.back().rule = kind.rule;
            }
            if (walker.notFollowed()) notFollowed[family->label] += walker.notFollowed();
        }
        if (!dir.empty()) {
            for (const auto& [label, n] : notFollowed)
                rep.skipped.push_back(label + ": " + std::to_string(n) + " form(s) in masters' files that can't be read not followed");
        }
    }

    // What every skqe-w op refuses: a damaged header (bad_header), a localized plugin with text inline under the
    // flag (localized_damage). One finding each, with the list.
    void DamageChecks() {
        auto listOf = [](const std::vector<std::string>& d) {
            std::string list;
            for (size_t i = 0; i < d.size() && i < 5; ++i) list += (list.empty() ? "" : "; ") + d[i];
            if (d.size() > 5) list += "; and " + std::to_string(d.size() - 5) + " more";
            return list;
        };
        std::vector<std::string> header = HeaderDamageOf(doc);
        if (!header.empty()) {
            rep.findings.push_back(Make("error", "HEADER_DAMAGED", "", "TES4", "", "the header is damaged: " + listOf(header),
                                        "what the game and the Creation Kit make of it is not established; every skqe-w op refuses the plugin "
                                        "(bad_header)",
                                        ""));
        }
        const std::vector<std::string>& text = ed.LocalizedDamage();
        if (!text.empty()) {
            rep.findings.push_back(Make("error", "LOCALIZED_DAMAGE", "", "TES4", "",
                                        "flagged localized, but " + std::to_string(text.size()) +
                                            " text field(s) hold text where a 4-byte string ID belongs: " + listOf(text),
                                        "under the flag the game reads those bytes as string IDs: the text shows wrong or empty. A Creation Kit "
                                        "save of a localized plugin leaves it so; skqe-w refuses text ops on it (localized_damage)",
                                        ""));
        }
    }

    void HeaderChecks(const Header& hdr, bool lowIdsRead171) {
        if (!hdr.usable) {
            rep.findings.push_back(Make("error", "HEDR_MISSING", "", "TES4", "HEDR", "no HEDR of 12 bytes in the header",
                                        "the game and the Creation Kit read the version, record count and next object ID as defaults", ""));
            return;
        }
        (void)lowIdsRead171;
        float v = hdr.version;
        char vt[32];
        snprintf(vt, sizeof(vt), "%.2f", v);
        if (v >= 1.695f && v < 1.705f) {
            rep.findings.push_back(Make("note", "HEDR_170", "", "TES4", "HEDR.version", "HEDR version 1.70",
                                        "a Creation Kit save writes 1.71 and changes nothing else; 1.71 lets object IDs start at 0x001",
                                        "set-header-171"));
        } else if (v >= 0.935f && v < 0.945f) {
            rep.findings.push_back(Make("note", "HEDR_094", "", "TES4", "HEDR.version", "HEDR version 0.94: a plugin made for the 2011 game",
                                        "the game loads it; records with old form versions may read differently (a Creation Kit save converts them)", ""));
        } else if (!(v >= 1.705f && v < 1.715f)) {
            const bool newer = v >= 1.715f;
            rep.findings.push_back(Make("error", "HEDR_VERSION_UNKNOWN", "", "TES4", "HEDR.version",
                                        std::string("HEDR version ") + vt + (newer ? " is newer than any" : " is none") +
                                            " the Creation Kit writes (0.94, 1.70, 1.71)",
                                        std::string(newer ? "the Creation Kit refuses a plugin newer than 1.71; " : "") +
                                            "the game reads object IDs below 0x800 as its own forms unless the version is 1.71 or more",
                                        ""));
        }
        uint32_t count = doc.CountForHedr();
        if (hdr.count != count) {
            rep.findings.push_back(Make("note", "HEDR_COUNT", "", "TES4", "HEDR.count",
                                        "HEDR record count " + std::to_string(hdr.count) + ", the file holds " + std::to_string(count) +
                                            " records and groups",
                                        "a Creation Kit save writes the true count; no game use of it is known", "refresh-header"));
        }
        uint32_t maxOwn = 0;
        bool any = false;
        std::vector<uint32_t> ownIds;
        for (const auto& en : doc.Index()) {
            if ((en.first >> 24) < self) continue;
            maxOwn = std::max(maxOwn, en.first & 0xFFFFFF);
            ownIds.push_back(en.first & 0xFFFFFF);
            any = true;
        }
        std::sort(ownIds.begin(), ownIds.end());
        const uint32_t next = hdr.next & 0xFFFFFF;
        const std::string low = Lower(doc.name());
        const bool light = (doc.tes4()->flags() & 0x200) != 0 || EndsWith(low, ".esl");
        // The same rule as the ops that set it (renumber, compact-light, apply-map, refresh-header). The Creation Kit
        // hands out new object IDs upward from the stored value, stepping past IDs that records hold; an own ID that
        // only a broken reference names is no record, so a new form would take it and the reference would name that.
        // A light plugin with HEDR 1.71 and a master counts from 0x001: a free ID below its highest record is fine.
        const bool light171 = light && hdr.version >= 1.705f && self > 0;
        uint32_t bound = 0;  // one past the highest own ID a broken reference names (a light plugin: up to 0xFFF)
        for (uint32_t d : danglingOwn)
            if (!light || d <= 0xFFE) bound = std::max(bound, d + 1);
        if (!light171 && any && next <= maxOwn) {
            rep.findings.push_back(Make("note", "NEXT_OBJECT_ID", "", "TES4", "HEDR.next",
                                        "next object ID " + Hex(next, 6) + " is not past the highest own object ID " + Hex(maxOwn, 6),
                                        "the Creation Kit hands out new object IDs upward from the stored value (at least 0x800); the game does not use it",
                                        "refresh-header"));
        } else if (next < bound) {
            rep.findings.push_back(Make("note", "NEXT_OBJECT_ID", "", "TES4", "HEDR.next",
                                        "next object ID " + Hex(next, 6) + " is not past own object ID " + Hex(bound - 1, 6) +
                                            ", which references here name with no record holding it",
                                        "the Creation Kit hands out new object IDs upward from the stored value: a new form would take that ID and "
                                        "the broken reference would name it",
                                        "refresh-header"));
        }
        if (light && next > 0xFFF) {
            // A note: every Creation Club light plugin has a next object ID past 0xFFF (they were compacted after
            // they were made), so nothing breaks from it on its own.
            std::string room;
            std::string fix;
            if (light171) {
                uint32_t n = LightNextObjectId(std::set<uint32_t>(danglingOwn.begin(), danglingOwn.end()), ownIds);
                if (n <= 0xFFF) {
                    room = "; " + Hex(n, 6) + " is the lowest free ID (refresh-header sets it there)";
                    fix = "refresh-header";
                } else {
                    room = "; every object ID up to 0xFFF is held: the plugin is full";
                }
            }
            rep.findings.push_back(Make("note", "NEXT_OBJECT_ID_LIGHT", "", "TES4", "HEDR.next",
                                        "next object ID " + Hex(next, 6) + " is past 0xFFF, the last object ID a light plugin holds" + room,
                                        "a new form would get an ID a light plugin can't hold (skqe-w's add-record refuses it); the game "
                                        "does not use the value, and Bethesda's light plugins have such values too",
                                        fix));
        }
    }

    void MasterChecks(const std::vector<char>& used, uint64_t notScanned) {
        // Duplicates: one name twice in the list.
        for (size_t i = 0; i < masters.size(); ++i) {
            for (size_t j = 0; j < i; ++j) {
                if (Lower(masters[i]) != Lower(masters[j])) continue;
                rep.findings.push_back(Make("note", "MASTER_DUPLICATE", "", "TES4", masters[i],
                                            masters[i] + " is listed again as master " + std::to_string(i) + " (first as " + std::to_string(j) + ")",
                                            "both entries name the same file; how the game resolves the second index is not established", ""));
                break;
            }
        }
        // Unused.
        for (size_t i = 0; i < masters.size(); ++i) {
            if (used[i]) continue;
            std::string what = "no FormID in the plugin points at " + masters[i];
            if (notScanned) what += " (" + std::to_string(notScanned) + " record(s) could not be decoded and were not searched)";
            rep.findings.push_back(Make("note", "MASTER_UNUSED", "", "TES4", masters[i], what,
                                        "the game still requires the file to be present", "clean-masters"));
        }
        if (masters.empty()) return;
        if (dir.empty()) {
            rep.skipped.push_back("masters: no folder with the masters' files (give --data); references into them and cycles through them "
                                  "(leveled lists, NPC_ templates, world and location parents, perk chains) were not checked");
            return;
        }
        // Facts from the masters' files.
        size_t n = masters.size();
        std::vector<bool> known(n, false), group(n, false);
        std::vector<std::vector<std::string>> deps(n);
        for (size_t i = 0; i < n; ++i) {
            std::string why;
            bool g = false;
            if (ed.MasterFactsOf(masters[i], dir, &g, &deps[i], &why)) {
                known[i] = true;
                group[i] = g;
            } else {
                std::string low = Lower(masters[i]);
                group[i] = EndsWith(low, ".esm") || EndsWith(low, ".esl");
                rep.findings.push_back(Make("error", "MASTER_MISSING", "", "TES4", masters[i],
                                            masters[i] + " is not in " + Narrow(dir) + " (" + why + ")",
                                            "the game does not start with a plugin whose master is missing; the Creation Kit refuses to load it",
                                            ""));
            }
        }
        // The sort rules: the masters group before the rest, and every master before the plugins in the list that
        // depend on it.
        auto listed = [&](size_t i, size_t j) {  // master i lists master j as one of its own
            for (const auto& d : deps[i])
                if (Lower(d) == Lower(masters[j])) return true;
            return false;
        };
        // Warnings: no crash from either order is established (plugins that list their masters this way are found
        // active in real load orders). One finding per misplaced master, naming the masters it should precede; a
        // missing master is not judged (its group is not known from its name alone).
        auto names = [](const std::vector<std::string>& v) {
            std::string out;
            for (size_t k = 0; k < v.size(); ++k) out += (k ? ", " : "") + v[k];
            return out;
        };
        const char* orderGame = "not the order the Creation Kit writes; a crash from it is not established (plugins with this order "
                                "are found active in real load orders)";
        for (size_t j = 0; j < n; ++j) {
            if (!known[j]) continue;
            std::vector<std::string> dependents, plain;
            for (size_t i = 0; i < j; ++i) {
                if (!known[i]) continue;
                if (listed(i, j)) dependents.push_back(masters[i]);
                else if (group[j] && !group[i] && !listed(j, i)) plain.push_back(masters[i]);
            }
            if (!dependents.empty()) {
                rep.findings.push_back(Make("warning", "MASTER_ORDER", "", "TES4", masters[j],
                                            masters[j] + " is listed after " + names(dependents) + ", which " +
                                                (dependents.size() == 1 ? "has" : "have") + " it as a master",
                                            orderGame, "sort-masters"));
            } else if (!plain.empty()) {
                rep.findings.push_back(Make("warning", "MASTER_GROUP_ORDER", "", "TES4", masters[j],
                                            masters[j] + " (masters group) is listed after " + names(plain) + " (not a master)",
                                            orderGame, "sort-masters"));
            }
        }
        size_t unknown = static_cast<size_t>(std::count(known.begin(), known.end(), false));
        if (unknown) rep.skipped.push_back("master order: " + std::to_string(unknown) + " master file(s) missing, their place not judged");
    }

    // What the game does with an ONAM entry for a master's form that this plugin holds no record for. The game keeps
    // one map FormID -> file, filled from every plugin's ONAM as the headers are read (a later plugin's entry replaces
    // an earlier one's). When a cell loads, each master-flagged file's temporary children (placed references, LAND,
    // NAVM) are read in load order, and a record is taken only when the map has no entry for it or names that file.
    // So the entry stops every master's copy, and this plugin has none to give. It has no effect on a form that
    // exists before any cell loads: a persistent reference (read at start) or a copy held by a plugin that is not a
    // master (all of its records are read at start).
    struct OnamGap {
        int verdict = -1;  // 1 the game never makes the form, 0 no effect, -1 can't tell (a master's file not read)
        std::string type, holder, why;
    };
    OnamGap JudgeOnamGap(uint32_t stored) {
        OnamGap g;
        const uint32_t h = stored >> 24, id = stored & 0xFFFFFF;
        bool unknown = dir.empty(), temporary = false;
        for (uint32_t m = h; m < self && !dir.empty(); ++m) {
            Document* d = ed.MasterFile(m);
            if (!d) {
                unknown = true;
                continue;
            }
            // The owner's index in that file's own master list (the owner's own file: its own index).
            std::vector<std::string> ms = MastersOfDocument(*d);
            uint32_t index = static_cast<uint32_t>(ms.size());
            if (m != h) {
                index = UINT32_MAX;
                for (size_t i = 0; i < ms.size(); ++i)
                    if (Lower(ms[i]) == Lower(masters[h])) index = static_cast<uint32_t>(i);
                if (index == UINT32_MAX) continue;
            }
            const std::vector<Path>* found = d->Find(index << 24 | id);
            if (!found || found->empty()) continue;
            const Node* n = d->At(found->front());
            if (!n) continue;
            const std::string t = SigText(n->sig());
            if (g.type.empty()) g.type = t;
            if (t != "LAND" && t != "NAVM" && !IsPlaced(t)) {
                g.verdict = 0;
                g.why = "it is a " + t + " in " + masters[m] + ", not a placed reference, LAND or NAVM: ONAM is used only when a cell's temporary children load";
                return g;
            }
            if (IsPlaced(t) && (n->flags() & 0x400)) {
                g.verdict = 0;
                g.why = "it is a persistent reference in " + masters[m] + ": persistent references are made when the game starts, without ONAM";
                return g;
            }
            if (!InMasterGroup(*d)) {
                g.verdict = 0;
                g.why = masters[m] + " is not a master (no ESM flag, not .esm or .esl): all of its records are made when the game starts, without ONAM";
                return g;
            }
            temporary = true;
            g.type = t;
            g.holder = masters[m];
        }
        if (temporary) {
            g.verdict = 1;
        } else if (!unknown) {
            g.verdict = 0;
            g.why = "no master holds a record with that ID";
        }
        return g;
    }

    void OnamChecks(const Header& hdr) {
        const bool master = InMasterGroup(doc);
        if (!master && hdr.onam.empty()) return;
        std::vector<uint32_t> required, accepted;
        OnamExpected(doc, self, &required, &accepted);
        std::vector<uint32_t> have = hdr.onam;
        std::sort(have.begin(), have.end());
        have.erase(std::unique(have.begin(), have.end()), have.end());
        auto recordOf = [&](uint32_t id) -> const Node* {
            const std::vector<Path>* p = doc.Find(id);
            if (!p || p->empty()) return nullptr;
            return doc.At(p->front());
        };
        // Missing entries matter only in a master: a plugin that is not one has all of its records made at start.
        if (master) {
            for (uint32_t id : required) {
                if (std::binary_search(have.begin(), have.end(), id)) continue;
                const Node* n = recordOf(id);
                rep.findings.push_back(Make("warning", "ONAM_MISSING", FormKey(id), n ? SigText(n->sig()) : "", "ONAM",
                                            "override of a master's temporary reference, LAND or NAVM not listed in the header's ONAM",
                                            "the game ignores this override: when a cell loads, a master-flagged plugin's copy of a master's "
                                            "temporary reference, LAND or NAVM is used only if its ONAM lists it, so the master's copy stays",
                                            "refresh-header"));
            }
        }
        const char* fix = master ? "refresh-header" : "rebuild-onam";
        for (uint32_t id : have) {
            if (std::binary_search(required.begin(), required.end(), id) || std::binary_search(accepted.begin(), accepted.end(), id)) continue;
            const Node* n = recordOf(id);
            const std::string form = FormKey(id);
            if ((id >> 24) >= self) {
                // This plugin's own form (or an index past its masters, read as its own).
                if (!master) continue;
                rep.findings.push_back(Make("note", "ONAM_EXTRA", form, n ? SigText(n->sig()) : "", "ONAM",
                                            "ONAM lists " + form + ", a form of this plugin's own",
                                            "no effect: ONAM decides which file's copy of a form is used, and only this plugin has one", fix));
                continue;
            }
            if (n) {
                // A record is here (a persistent reference, another record type): the game makes this plugin's copy
                // as it would without the entry.
                if (!master) continue;
                const std::string t = SigText(n->sig());
                const std::string what = IsPlaced(t) ? "a persistent " + t + " override" : "a " + t + " override";
                rep.findings.push_back(Make("note", "ONAM_EXTRA", form, t, "ONAM",
                                            "ONAM lists " + form + ", " + what + " in this file, not an override of a temporary reference, LAND or NAVM",
                                            "no effect: ONAM is used only when a cell's temporary references, LAND and NAVM load, and this "
                                            "file's record is made as it would be without the entry", fix));
                continue;
            }
            OnamGap g = JudgeOnamGap(id);
            if (g.verdict == 0) {
                rep.findings.push_back(Make("note", "ONAM_EXTRA", form, g.type, "ONAM",
                                            "ONAM lists " + form + " and this file holds no record for it", "no effect: " + g.why, fix));
            } else if (g.verdict == 1) {
                rep.findings.push_back(Make("warning", "ONAM_EXTRA", form, g.type, "ONAM",
                                            "ONAM lists " + form + ", a temporary " + g.type + " of " + g.holder + ", and this file holds no record for it",
                                            "the game removes it: when the cell loads it takes this " + g.type +
                                                " only from the file ONAM names, and this file has no copy, so it is never made (unless a "
                                                "plugin later in the load order lists it in its own ONAM and holds a copy)",
                                            fix));
            } else {
                rep.findings.push_back(Make("warning", "ONAM_EXTRA", form, "", "ONAM",
                                            "ONAM lists " + form + " and this file holds no record for it (the masters' files were not read)",
                                            "if it names a master's temporary reference, LAND or NAVM, the game removes it: when the cell "
                                            "loads it takes it only from the file ONAM names, and this file has no copy, so it is never made "
                                            "(give --data with the masters to check)",
                                            fix));
            }
        }
    }
};

void Analyse(Document& doc, const EditData& data, const CheckOptions& opt, CheckReport* rep) {
    rep->opened = true;
    Editor ed(&doc, &data);
    Checker c{doc, ed, opt, *rep};
    c.catalog = data.catalog;
    c.Run();
    // Most severe first, the file's order kept within a severity.
    auto rank = [](const std::string& s) { return s == "error" ? 0 : s == "warning" ? 1 : s == "note" ? 2 : 3; };
    std::stable_sort(rep->findings.begin(), rep->findings.end(),
                     [&](const Finding& a, const Finding& b) { return rank(a.severity) < rank(b.severity); });
}

void FileFinding(CheckReport* rep, const std::string& why, const uint8_t* head, size_t n, size_t total) {
    if (why.rfind("damaged plugin", 0) == 0 || why == "truncated header") {
        rep->findings.push_back(Finding{"error", "DAMAGED_STRUCTURE", "", "", "", why,
                                        "the game and the Creation Kit stop reading the file there or crash", "", ""});
    } else {
        rep->findings.push_back(Finding{"error", "NOT_A_PLUGIN", "", "", "", "not a plugin: " + WhatIsIt(head, n, total),
                                        "the game and the Creation Kit cannot load it", "", ""});
    }
}

std::string JsonStr(const std::string& s) {
    std::string q;
    WriteJson(Value::Str(s), &q);
    return q;
}

}  // namespace

bool InMasterGroup(const Document& doc) {
    std::string low = Lower(doc.name());
    return (doc.tes4()->flags() & 1) != 0 || EndsWith(low, ".esm") || EndsWith(low, ".esl");
}

bool OnamRequired(const std::string& t, uint32_t flags) {
    bool persistent = (flags & 0x400) != 0, deleted = (flags & 0x20) != 0;
    return !deleted && (t == "LAND" || t == "NAVM" || (IsPlaced(t) && !persistent));
}

bool OnamAccepted(const std::string& t, uint32_t flags) {
    bool persistent = (flags & 0x400) != 0, deleted = (flags & 0x20) != 0;
    if (deleted && (t == "LAND" || t == "NAVM" || (IsPlaced(t) && !persistent))) return true;
    return t == "DIAL" || t == "INFO" || t == "SCEN" || t == "DLBR";
}

void OnamExpected(const Document& doc, uint32_t selfIndex, std::vector<uint32_t>* required, std::vector<uint32_t>* accepted) {
    required->clear();
    accepted->clear();
    for (const auto& [id, paths] : doc.Index()) {
        if ((id >> 24) >= selfIndex || paths.empty()) continue;  // not an override
        const Node* n = doc.At(paths.front());
        if (!n) continue;
        std::string t = SigText(n->sig());
        if (OnamRequired(t, n->flags())) required->push_back(id);
        else if (OnamAccepted(t, n->flags())) accepted->push_back(id);
    }
    std::sort(required->begin(), required->end());
    std::sort(accepted->begin(), accepted->end());
}

CheckReport CheckBytes(const uint8_t* bytes, size_t size, const std::string& name, const EditData& data, const CheckOptions& opt) {
    CheckReport rep;
    rep.plugin = name;
    std::string why;
    auto doc = Document::FromMemory(bytes, size, name, &why);
    if (!doc) {
        FileFinding(&rep, why, bytes, std::min<size_t>(size, 1 << 20), size);
        return rep;
    }
    Analyse(*doc, data, opt, &rep);
    return rep;
}

CheckReport CheckFile(const std::wstring& path, const EditData& data, const CheckOptions& opt) {
    CheckReport rep;
    rep.path = path;
    rep.plugin = Narrow(std::filesystem::path(path).filename().wstring());
    std::string why;
    auto doc = Document::Open(path, &why);
    if (!doc) {
        if (why.rfind("cannot open", 0) == 0 || why.rfind("cannot map", 0) == 0) {
            rep.skipped.push_back("file: " + why);
            return rep;
        }
        std::ifstream f(skqe::platform::FsPath(path), std::ios::binary);
        std::vector<uint8_t> head(1 << 20);
        f.read(reinterpret_cast<char*>(head.data()), static_cast<std::streamsize>(head.size()));
        size_t n = static_cast<size_t>(f.gcount());
        std::error_code ec;
        size_t total = static_cast<size_t>(std::filesystem::file_size(path, ec));
        FileFinding(&rep, why, head.data(), n, total);
        return rep;
    }
    Analyse(*doc, data, opt, &rep);
    return rep;
}

std::vector<Value> FixOps(const CheckReport& report, const std::set<std::string>& codes, const std::wstring& dataDir,
                          std::vector<std::string>* notFixed) {
    // With no codes, only errors are fixed; notes and warnings only when their codes are named.
    bool le = false;
    for (const Finding& f : report.findings) le = le || f.code == "HEDR_094";
    const std::string leRefusal = ": refused: HEDR 0.94 (a plugin for the 2011 game) needs its records converted to the SE layout, not a 1.71 header stamp";
    std::set<std::string> fixes;
    std::map<std::pair<std::string, std::string>, std::string> countFixes;  // (form, field) -> the list's length
    std::set<std::string> said;
    auto skip = [&](const std::string& line) {
        if (notFixed && said.insert(line).second) notFixed->push_back(line);
    };
    for (const Finding& f : report.findings) {
        if (codes.empty() ? f.severity != "error" : !codes.count(f.code)) continue;
        const std::string where = f.code + " " + (f.form.empty() ? f.field : f.form);
        const bool lowId = f.code == "LOW_ID_WITHOUT_171" || f.code == "LOW_ID_REF_WITHOUT_171";
        if (le && (lowId || f.fix == "set-header-171")) {  // never stamp 1.71 on unconverted records
            skip(f.code + leRefusal);
            continue;
        }
        if (f.fix.empty() && !f.noFix.empty()) {
            skip(where + " " + f.field + ": " + f.noFix);
            continue;
        }
        if (f.fix.empty()) {
            if (!codes.empty()) skip(where + ": no automatic fix");
            continue;
        }
        if (f.fix == "set-count") {
            countFixes.emplace(std::make_pair(f.form, f.fixField), f.fixValue);
            continue;
        }
        if (f.code == "MASTER_UNUSED" && Lower(f.field) == "skyrim.esm") {
            skip(where + ": kept: removing Skyrim.esm is never done automatically");
            continue;
        }
        fixes.insert(f.fix);
    }
    // Masters first (they renumber), then the version, then the counts that follow everything else.
    std::vector<Value> ops;
    auto op = [](const char* name) {
        Value v = Value::Map();
        v.Set("op", Value::Str(name));
        return v;
    };
    if (fixes.count("clean-masters")) {
        Value v = op("clean-masters");
        Value keep = Value::List();
        keep.Items().push_back(Value::Str("Skyrim.esm"));
        v.Set("keep", std::move(keep));
        // The masters' copies and navmesh winners need the data folder; without it the FormID-only rule is the honest one.
        if (dataDir.empty()) v.Set("winners", Value::Bool(false));
        else v.Set("data", Value::Str(Narrow(dataDir)));
        ops.push_back(std::move(v));
    }
    if (fixes.count("sort-masters")) {
        Value v = op("sort-masters");
        std::wstring dir = dataDir;
        if (dir.empty() && !report.path.empty()) dir = std::filesystem::path(report.path).parent_path().wstring();
        if (!dir.empty()) v.Set("data", Value::Str(Narrow(dir)));
        ops.push_back(std::move(v));
    }
    if (fixes.count("set-header-171")) {
        Value v = op("set-header");
        v.Set("version", Value::Float(1.71));
        ops.push_back(std::move(v));
    }
    if (fixes.count("refresh-header")) ops.push_back(op("refresh-header"));
    else if (fixes.count("rebuild-onam")) ops.push_back(op("rebuild-onam"));  // a plugin that is no master but keeps ONAM
    // A count set to its list's length (a set that puts a wrong count right needs no force).
    for (const auto& [key, value] : countFixes) {
        Value v = op("set");
        v.Set("form", Value::Str(key.first));
        v.Set("field", Value::Str(key.second));
        v.Set("value", Value::Int(static_cast<int64_t>(std::stoull(value))));
        ops.push_back(std::move(v));
    }
    return ops;
}

bool ApplyFixes(Editor& ed, const std::vector<Value>& ops, std::vector<std::string>* notFixed, std::vector<std::string>* log,
                size_t* countsNotFixed) {
    for (const Value& op : ops) {
        OpResult r = ed.Apply(op);
        if (log) log->push_back(ResultJson(r));
        if (r.ok) continue;
        const Value* name = op.Find("op");
        if (name && name->IsString() && name->AsString() == "set") {
            const Value* form = op.Find("form");
            const Value* field = op.Find("field");
            if (notFixed)
                notFixed->push_back("COUNT_MISMATCH " + (form && form->IsString() ? form->AsString() : std::string()) + " " +
                                    (field && field->IsString() ? field->AsString() : std::string()) + ": " + r.code + " " + r.message);
            if (countsNotFixed) ++*countsNotFixed;
            continue;
        }
        return false;
    }
    return true;
}

std::vector<std::string> UnknownCheckCodes(const std::set<std::string>& codes) {
    std::vector<std::string> out;
    for (const std::string& c : codes)
        if (std::find_if(std::begin(kCodes), std::end(kCodes), [&](const char* k) { return c == k; }) == std::end(kCodes)) out.push_back(c);
    return out;
}

std::string CheckJson(const CheckReport& r) {
    std::string j = "{\"plugin\":" + JsonStr(r.plugin) + ",\"records\":" + std::to_string(r.records) + ",\"findings\":[";
    for (size_t i = 0; i < r.findings.size(); ++i) {
        const Finding& f = r.findings[i];
        if (i) j += ",";
        j += "{\"severity\":" + JsonStr(f.severity) + ",\"code\":" + JsonStr(f.code) + ",\"form\":" + JsonStr(f.form) +
             ",\"type\":" + JsonStr(f.type) + ",\"field\":" + JsonStr(f.field) + ",\"what\":" + JsonStr(f.what) +
             ",\"game\":" + JsonStr(f.game) + ",\"fix\":" + JsonStr(f.fix) +
             (f.value.empty() ? std::string() : ",\"value\":" + JsonStr(f.value)) +
             (f.rule.empty() ? std::string() : ",\"rule\":" + JsonStr(f.rule)) + "}";
    }
    j += "],\"skipped\":[";
    for (size_t i = 0; i < r.skipped.size(); ++i) j += (i ? "," : "") + JsonStr(r.skipped[i]);
    j += "]}";
    return j;
}

std::string CheckLog(const CheckReport& r) {
    size_t counts[4] = {0, 0, 0, 0};
    for (const Finding& f : r.findings) ++counts[f.severity == "error" ? 0 : f.severity == "warning" ? 1 : f.severity == "note" ? 2 : 3];
    std::string s = r.plugin + ": " + std::to_string(r.records) + " records, " + std::to_string(counts[0]) + " error(s), " +
                    std::to_string(counts[1]) + " warning(s), " + std::to_string(counts[2]) + " note(s)" +
                    (counts[3] ? ", " + std::to_string(counts[3]) + " info" : std::string()) + "\n";
    // At most 20 lines per code; the JSON has all of them.
    std::map<std::string, size_t> shown, total;
    for (const Finding& f : r.findings) ++total[f.code];
    for (const Finding& f : r.findings) {
        size_t& k = shown[f.code];
        if (k++ >= 20) {
            if (k == 21) s += "  ...      " + f.code + ": " + std::to_string(total[f.code] - 20) + " more (see --json)\n";
            continue;
        }
        char sev[16];
        snprintf(sev, sizeof(sev), "%-8s", f.severity.c_str());
        std::string where = f.form.empty() ? "-" : f.form;
        if (!f.type.empty()) where += " " + f.type;
        if (!f.field.empty()) where += " " + f.field;
        if (!f.value.empty()) {  // a validation finding: the rule's reason, no fix
            s += "  " + std::string(sev) + " " + f.code + "  " + where + ": " + f.what + ". " + f.game + "\n";
            continue;
        }
        s += "  " + std::string(sev) + " " + f.code + (f.rule.empty() ? "" : " (" + f.rule + ")") + "  " + where + ": " + f.what + ". Game/CK: " + f.game + ". Fix: " +
             (f.fix.empty() ? "none" : f.fix) + "\n";
    }
    for (const std::string& k : r.skipped) s += "  skipped  " + k + "\n";
    return s;
}

}  // namespace skqe::edit
