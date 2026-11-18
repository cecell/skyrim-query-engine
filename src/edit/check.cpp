// check: scan and advise. See check.h.
#include "edit/check.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <thread>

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
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

std::wstring Widen(const std::string& s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    std::wstring w(static_cast<size_t>(std::max(n - 1, 0)), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, w.data(), n);
    return w;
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

struct Checker {
    Document& doc;
    Editor& ed;
    const CheckOptions& opt;
    CheckReport& rep;
    std::vector<std::string> masters;
    uint32_t self = 0;

    std::string FormKey(uint32_t stored) const {
        uint32_t h = stored >> 24;
        const std::string& owner = h < masters.size() ? masters[h] : doc.name();
        return owner + ":" + Hex(stored & 0xFFFFFF, 6);
    }

    static Finding Make(const char* severity, const char* code, std::string form, std::string type, std::string field,
                        std::string what, std::string game, std::string fix) {
        return Finding{severity, code, std::move(form), std::move(type), std::move(field), std::move(what), std::move(game), std::move(fix)};
    }

    void Run() {
        masters = MastersOfDocument(doc);
        self = static_cast<uint32_t>(masters.size());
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

        // Per record, on all cores; findings kept in file order.
        std::vector<std::vector<Finding>> per(recs.size());
        unsigned threads = std::max(1u, std::thread::hardware_concurrency());
        std::vector<std::vector<char>> usedBy(threads, std::vector<char>(self + 1, 0));
        std::vector<uint64_t> unscanned(threads, 0);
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

                if (n.flags() & 0x4000) {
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
                if (h == self && !isSkyrim && !lowIdsRead171 && (id & 0xFFFFFF) < 0x800) {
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
                std::vector<std::pair<Sig, uint32_t>> ids;
                if (!ed.FormIdsOf(n, &ids)) {
                    ++unscanned[slot];
                    continue;
                }
                size_t lowRefs = 0;
                std::string firstLow;
                for (const auto& [sig, v] : ids) {
                    uint32_t vh = v >> 24;
                    if (v == 0) continue;
                    if (vh < self) used[vh] = 1;
                    // A low ID of any master other than Skyrim.esm (by name, at any index: set-header's rule) is read
                    // as Skyrim.esm's while the header is below 1.71.
                    if (!lowIdsRead171 && vh < self && (v & 0xFFFFFF) < 0x800 && Lower(masters[vh]) != "skyrim.esm") {
                        if (lowRefs++ == 0) firstLow = SigText(sig) + " -> " + FormKey(v);
                    }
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

        HeaderChecks(hdr, lowIdsRead171);
        MasterChecks(used, notScanned);
        OnamChecks(hdr);
        for (auto& v : per)
            for (auto& f : v) rep.findings.push_back(std::move(f));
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
            rep.findings.push_back(Make("warning", "HEDR_VERSION_UNKNOWN", "", "TES4", "HEDR.version",
                                        std::string("HEDR version ") + vt + " is none the Creation Kit writes (0.94, 1.70, 1.71)",
                                        "the game reads object IDs below 0x800 as its own forms unless the version is 1.71 or more", ""));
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
        for (const auto& en : doc.Index()) {
            if ((en.first >> 24) < self) continue;
            maxOwn = std::max(maxOwn, en.first & 0xFFFFFF);
            any = true;
        }
        if (any && (hdr.next & 0xFFFFFF) <= maxOwn) {
            rep.findings.push_back(Make("note", "NEXT_OBJECT_ID", "", "TES4", "HEDR.next",
                                        "next object ID " + Hex(hdr.next & 0xFFFFFF, 6) + " is not past the highest own object ID " + Hex(maxOwn, 6),
                                        "the Creation Kit hands out new object IDs upward from the stored value (at least 0x800); the game does not use it",
                                        "refresh-header"));
        }
    }

    void MasterChecks(const std::vector<char>& used, uint64_t notScanned) {
        std::wstring dir = opt.data;
        if (dir.empty() && !rep.path.empty()) dir = std::filesystem::path(rep.path).parent_path().wstring();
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
            rep.skipped.push_back("masters: no folder with the masters' files (give --data)");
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

    void OnamChecks(const Header& hdr) {
        if (!InMasterGroup(doc)) return;
        std::vector<uint32_t> required, accepted;
        OnamExpected(doc, self, &required, &accepted);
        std::vector<uint32_t> have = hdr.onam;
        std::sort(have.begin(), have.end());
        auto typeOf = [&](uint32_t id) -> std::string {
            const std::vector<Path>* p = doc.Find(id);
            if (!p || p->empty()) return "";
            const Node* n = doc.At(p->front());
            return n ? SigText(n->sig()) : "";
        };
        for (uint32_t id : required) {
            if (std::binary_search(have.begin(), have.end(), id)) continue;
            rep.findings.push_back(Make("warning", "ONAM_MISSING", FormKey(id), typeOf(id), "ONAM",
                                        "override of a temporary reference, LAND or NAVM not listed in the header's ONAM",
                                        "the game reads ONAM to find a master-group plugin's overrides of temporary forms",
                                        "refresh-header"));
        }
        for (uint32_t id : have) {
            if (std::binary_search(required.begin(), required.end(), id) || std::binary_search(accepted.begin(), accepted.end(), id)) continue;
            rep.findings.push_back(Make("note", "ONAM_EXTRA", FormKey(id), typeOf(id), "ONAM",
                                        "ONAM lists a form that is no override in this file of a temporary reference, LAND, NAVM or dialogue",
                                        "the game looks the form up in vain", "refresh-header"));
        }
    }
};

void Analyse(Document& doc, const EditData& data, const CheckOptions& opt, CheckReport* rep) {
    rep->opened = true;
    Editor ed(&doc, &data);
    Checker c{doc, ed, opt, *rep};
    c.Run();
    // Most severe first, the file's order kept within a severity.
    auto rank = [](const std::string& s) { return s == "error" ? 0 : s == "warning" ? 1 : 2; };
    std::stable_sort(rep->findings.begin(), rep->findings.end(),
                     [&](const Finding& a, const Finding& b) { return rank(a.severity) < rank(b.severity); });
}

void FileFinding(CheckReport* rep, const std::string& why, const uint8_t* head, size_t n, size_t total) {
    if (why.rfind("damaged plugin", 0) == 0 || why == "truncated header") {
        rep->findings.push_back(Finding{"error", "DAMAGED_STRUCTURE", "", "", "", why,
                                        "the game and the Creation Kit stop reading the file there or crash", ""});
    } else {
        rep->findings.push_back(Finding{"error", "NOT_A_PLUGIN", "", "", "", "not a plugin: " + WhatIsIt(head, n, total),
                                        "the game and the Creation Kit cannot load it", ""});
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
        std::ifstream f(path, std::ios::binary);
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
        if (f.fix.empty()) {
            if (!codes.empty()) skip(where + ": no automatic fix");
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
    return ops;
}

std::string CheckJson(const CheckReport& r) {
    std::string j = "{\"plugin\":" + JsonStr(r.plugin) + ",\"records\":" + std::to_string(r.records) + ",\"findings\":[";
    for (size_t i = 0; i < r.findings.size(); ++i) {
        const Finding& f = r.findings[i];
        if (i) j += ",";
        j += "{\"severity\":" + JsonStr(f.severity) + ",\"code\":" + JsonStr(f.code) + ",\"form\":" + JsonStr(f.form) +
             ",\"type\":" + JsonStr(f.type) + ",\"field\":" + JsonStr(f.field) + ",\"what\":" + JsonStr(f.what) +
             ",\"game\":" + JsonStr(f.game) + ",\"fix\":" + JsonStr(f.fix) + "}";
    }
    j += "],\"skipped\":[";
    for (size_t i = 0; i < r.skipped.size(); ++i) j += (i ? "," : "") + JsonStr(r.skipped[i]);
    j += "]}";
    return j;
}

std::string CheckLog(const CheckReport& r) {
    size_t counts[3] = {0, 0, 0};
    for (const Finding& f : r.findings) ++counts[f.severity == "error" ? 0 : f.severity == "warning" ? 1 : 2];
    std::string s = r.plugin + ": " + std::to_string(r.records) + " records, " + std::to_string(counts[0]) + " error(s), " +
                    std::to_string(counts[1]) + " warning(s), " + std::to_string(counts[2]) + " note(s)\n";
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
        s += "  " + std::string(sev) + " " + f.code + "  " + where + ": " + f.what + ". Game/CK: " + f.game + ". Fix: " +
             (f.fix.empty() ? "none" : f.fix) + "\n";
    }
    for (const std::string& k : r.skipped) s += "  skipped  " + k + "\n";
    return s;
}

}  // namespace skqe::edit
