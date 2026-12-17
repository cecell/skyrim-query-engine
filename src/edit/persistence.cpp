#include "edit/persistence.h"
#include "db_build.h"

#include "platform/platform.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <fstream>
#include <filesystem>
#include <map>
#include <mutex>
#include <set>
#include <sstream>
#include <thread>
#include <unordered_map>
#include <unordered_set>

#include <sqlite3.h>

#include "edit/check.h"

namespace skqe::edit {

namespace {

const char* const kPlacedTypes[] = {"REFR", "ACHR", "PGRE", "PMIS", "PARW", "PBEA", "PFLA", "PCON", "PBAR", "PHZD"};

std::string LowerText(std::string s) {
    for (auto& c : s) c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string HexId(uint32_t v) {
    char b[8];
    snprintf(b, sizeof(b), "%06X", v & 0xFFFFFF);
    return b;
}

uint32_t Le32(const uint8_t* p) { return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24; }

std::string Utf8(const std::wstring& w) {
    return skqe::platform::ToUtf8(w);
}

std::wstring Wide(const std::string& s) {
    return skqe::platform::FromUtf8(s);
}

// A record's subrecords (plain body kept in *scratch). False when it will not inflate or split.
bool SubsOf(const Node& n, Bytes* scratch, ParsedBody* pb) {
    const uint8_t* body;
    size_t size;
    if (n.isGroup || !Document::PlainBody(n, scratch, &body, &size)) return false;
    *pb = ParseBody(body, size);
    return pb->issue == BodyIssue::None || pb->issue == BodyIssue::TrailingBytes;
}

const SubView* FirstSub(const ParsedBody& pb, const char* sig) {
    for (const SubView& s : pb.subs)
        if (std::memcmp(s.sig.data(), sig, 4) == 0) return &s;
    return nullptr;
}

std::string EdidOf(const Node& n) {
    Bytes scratch;
    ParsedBody pb;
    if (!SubsOf(n, &scratch, &pb)) return "";
    const SubView* e = FirstSub(pb, "EDID");
    if (!e) return "";
    return std::string(reinterpret_cast<const char*>(e->data), strnlen(reinterpret_cast<const char*>(e->data), e->size));
}

// The owner of a FormID as document d stores it (its master list dm).
std::string OwnerOf(const Document& d, const std::vector<std::string>& dm, uint32_t v) {
    uint32_t h = v >> 24;
    return h < dm.size() ? dm[h] : d.name();
}

// The value as document d stores a form of `owner` (lower case): UINT32_MAX when d can't name it.
uint32_t LocalIn(const Document& d, const std::vector<std::string>& dm, const std::string& ownerLower, uint32_t id) {
    for (size_t i = 0; i < dm.size(); ++i)
        if (LowerText(dm[i]) == ownerLower) return static_cast<uint32_t>(i) << 24 | (id & 0xFFFFFF);
    if (LowerText(d.name()) == ownerLower) return static_cast<uint32_t>(dm.size()) << 24 | (id & 0xFFFFFF);
    return UINT32_MAX;
}

// The path inside a field without list indexes: "door_links[3].door_ref" -> "door_links.door_ref".
std::string PlainPath(const std::string& p) {
    std::string out;
    for (size_t i = 0; i < p.size(); ++i) {
        if (p[i] == '[') {
            size_t e = p.find(']', i);
            if (e == std::string::npos) break;
            i = e;
            continue;
        }
        out += p[i];
    }
    if (!out.empty() && out[0] == '.') out.erase(0, 1);
    return out;
}

// Where a placed reference sits in its document.
struct Placement {
    uint32_t parentGroup = 0;  // the type of the group holding it (8 persistent children, 9 temporary)
    enum Cell { Unknown, Interior, Grid, PersistentCell } cell = Unknown;
    uint32_t world = 0;  // as the document stores it; 0: not in a world
};

Placement PlaceOf(const Document& d, const Path& p) {
    Placement out;
    std::vector<const Node*> chain;
    if (!d.At(p, &chain) || chain.size() < 2) return out;
    const Node* parent = chain[chain.size() - 2];
    if (parent->isGroup) out.parentGroup = parent->groupType();
    for (const Node* n : chain)
        if (n->isGroup && n->groupType() == 1) out.world = n->groupLabel();
    if (chain.size() >= 4) {
        const Node* kids = chain[chain.size() - 3];
        const Node* up = chain[chain.size() - 4];
        if (kids->isGroup && kids->groupType() == 6 && up->isGroup) {
            if (up->groupType() == 1) out.cell = Placement::PersistentCell;
            else if (up->groupType() == 5) out.cell = Placement::Grid;
            else if (up->groupType() == 3) out.cell = Placement::Interior;
        }
    }
    return out;
}

// Every record of a document (groups walked, TES4 left out).
void RecordsOf(const Node& n, std::vector<const Node*>* out) {
    for (const auto& c : n.children) {
        if (c->isGroup) RecordsOf(*c, out);
        else if (std::memcmp(c->header.data(), "TES4", 4) != 0) out->push_back(c.get());
    }
}

struct RecordWithPath {
    const Node* node;
    Path path;
};

void PlacedOf(const Node& n, Path* at, std::vector<RecordWithPath>* out) {
    for (uint32_t i = 0; i < n.children.size(); ++i) {
        const Node& c = *n.children[i];
        at->push_back(i);
        if (c.isGroup) PlacedOf(c, at, out);
        else if (IsPlacedReferenceType(SigText(c.sig()))) out->push_back({&c, *at});
        at->pop_back();
    }
}

// Base objects the Creation Kit always keeps persistent (Skyrim.esm forms).
struct FixedBase {
    uint32_t id;
    const char* reason;
};
const FixedBase kFixedBases[] = {{0x000010, "P-001"}, {0x000034, "P-002"}, {0x00003B, "P-003"}, {0x00001F, "P-004"},
                                 {0x000015, "P-005"}, {0x000004, "P-006"}, {0x000005, "P-007"}, {0x000006, "P-008"},
                                 {0x000012, "P-009"}, {0x0138C0, "P-013"}, {0x03DF55, "P-013"}};

std::string Fill(std::string s, const std::map<std::string, std::string>& vars) {
    for (const auto& [k, v] : vars) {
        const std::string key = "{" + k + "}";
        for (size_t p = s.find(key); p != std::string::npos; p = s.find(key, p + v.size())) s.replace(p, key.size(), v);
    }
    return s;
}

std::string Display(const std::string& key, const std::string& edid) { return edid.empty() ? key : edid + " (" + key + ")"; }

// A reason found (before its text is filled).
struct Raw {
    std::string id, field;
    std::string referrerKey, referrerType, referrerEdid, referrerPlugin;
};

// What the base object of a reference is, as the plugin sees it.
struct BaseFacts {
    int found = 0;  // 1, 0 none, -1 can't tell
    std::string key, type, edid;
    bool wnam = false, tnam = false;
};

class BaseCache {
public:
    explicit BaseCache(Editor& ed) : ed_(ed) {}
    // `stored`: as the plugin stores it.
    const BaseFacts& Of(uint32_t stored) {
        auto it = cache_.find(stored);
        if (it != cache_.end()) return it->second;
        BaseFacts f;
        f.key = ed_.FormKeyOf(stored);
        Editor::Located at;
        f.found = ed_.Locate(stored, &at);
        if (f.found == 1) {
            const Node& n = *at.doc->At(at.path);
            f.type = SigText(n.sig());
            Bytes scratch;
            ParsedBody pb;
            if (SubsOf(n, &scratch, &pb)) {
                if (const SubView* e = FirstSub(pb, "EDID")) f.edid.assign(reinterpret_cast<const char*>(e->data), strnlen(reinterpret_cast<const char*>(e->data), e->size));
                if (const SubView* w = FirstSub(pb, "WNAM"); w && w->size >= 4 && Le32(w->data) != 0) f.wnam = true;
                f.tnam = FirstSub(pb, "TNAM") != nullptr;
            }
        }
        return cache_.emplace(stored, std::move(f)).first->second;
    }

private:
    Editor& ed_;
    std::unordered_map<uint32_t, BaseFacts> cache_;
};

// The reference's own reasons (base object, extra data, where it is stored). d / dm: the document holding the copy
// judged; `toPlugin` maps its FormIDs to the plugin's numbering.
void SelfReasons(const Document& d, const std::vector<std::string>& dm, const Node& ref, const Path& path,
                 const std::function<uint32_t(uint32_t)>& toPlugin, BaseCache& bases, std::vector<Raw>* out, BaseFacts* baseOut) {
    const std::string rt = SigText(ref.sig());
    const bool actor = rt == "ACHR";
    Bytes scratch;
    ParsedBody pb;
    const bool parsed = SubsOf(ref, &scratch, &pb);
    BaseFacts base;
    if (parsed) {
        if (const SubView* name = FirstSub(pb, "NAME"); name && name->size >= 4) {
            const uint32_t v = Le32(name->data);
            const std::string owner = LowerText(OwnerOf(d, dm, v));
            if (!actor && owner == "skyrim.esm") {
                for (const FixedBase& f : kFixedBases)
                    if ((v & 0xFFFFFF) == f.id) out->push_back({f.reason, "NAME"});
            }
            const uint32_t ours = toPlugin(v);
            if (ours != UINT32_MAX) base = bases.Of(ours);
            if (base.found == 1 && !actor) {
                if (base.type == "TXST") out->push_back({"P-010", "NAME"});
                if (base.type == "ACTI" && base.wnam) out->push_back({"P-011", "NAME"});
                if (base.type == "DOOR" && base.tnam) out->push_back({"P-012", "NAME"});
                if (base.type == "DOOR" && FirstSub(pb, "XTEL")) out->push_back({"P-020", "XTEL"});
            }
        }
        if (const SubView* x = FirstSub(pb, "XLCN"); x && x->size >= 4) {
            const uint32_t v = Le32(x->data);
            if (LowerText(OwnerOf(d, dm, v)) == "skyrim.esm" && (v & 0xFFFFFF) == 0x0216A7) out->push_back({"P-021", "XLCN"});
        }
    }
    if ((ref.flags() & 0x10000) && !actor && base.found == 1 && base.type != "LIGH" && base.type != "NPC_")
        out->push_back({"P-022", "Record Header.flags"});
    const Placement pl = PlaceOf(d, path);
    if (!(ref.flags() & 0x400) && (pl.parentGroup == 8 || pl.cell == Placement::PersistentCell)) out->push_back({"P-080", "group"});
    if (baseOut) *baseOut = base;
}

// A hit: a record of some document that points at a target.
struct Hit {
    size_t target = 0;
    size_t docIndex = 0;
    std::string referrerOwner;  // as named
    uint32_t referrerId = 0;
    std::string referrerType, referrerEdid, plugin, field, reason;
};

// Scans one document's records for FormIDs naming the targets (`locals`: the value as d stores it -> target index).
// prefilter: only records whose bytes hold one of the values are traced.
struct UnreadRecords {
    size_t count = 0;
    uint32_t first = 0;  // the lowest FormID among them
    std::string type;
};

// unread (when given): the records that could not be read whole.
void ScanDocument(const Editor& ed, const Document& d, const std::vector<std::string>& dm, size_t docIndex,
                  const std::unordered_map<uint32_t, size_t>& locals, std::vector<Hit>* out, UnreadRecords* unread = nullptr, bool oneThread = false) {
    if (locals.empty()) return;
    std::vector<const Node*> recs;
    RecordsOf(d.root(), &recs);
    // Only records whose bytes hold one of the values are decoded: a bit per hash first, then the table.
    constexpr uint32_t kBits = 1u << 20;
    std::vector<uint64_t> bits(kBits / 64);
    auto bitOf = [](uint32_t v) { return (v * 2654435761u) >> 12; };
    for (const auto& [v, t] : locals) bits[bitOf(v) / 64] |= uint64_t{1} << (bitOf(v) % 64);
    std::mutex lock;
    std::atomic<size_t> next{0};
    auto work = [&]() {
        std::vector<Hit> mine;
        for (size_t i; (i = next++) < recs.size();) {
            const Node& n = *recs[i];
            if (n.flags() & kFlagDeleted) continue;
            const std::string rt = SigText(n.sig());
            if (rt == "LAND") continue;  // holds no reference to a placed reference
            Bytes scratch;
            ParsedBody pb;
            auto notRead = [&] {
                if (!unread) return;
                std::lock_guard<std::mutex> g(lock);
                if (++unread->count == 1 || n.formId() < unread->first) {
                    unread->first = n.formId();
                    unread->type = rt;
                }
            };
            if (!SubsOf(n, &scratch, &pb)) {
                notRead();
                continue;
            }
            if (pb.issue != BodyIssue::None) notRead();  // what is left of it after the damage is unknown
            auto holdsOne = [&](const SubView& s) {
                for (size_t o = 0; o + 4 <= s.size; ++o) {
                    const uint32_t w = Le32(s.data + o), b = bitOf(w);
                    if ((bits[b / 64] >> (b % 64) & 1) && w != n.formId() && locals.count(w)) return true;
                }
                return false;
            };
            if (std::none_of(pb.subs.begin(), pb.subs.end(), holdsOne)) continue;
            std::vector<Editor::FormRef> refs;
            std::vector<size_t> undecoded;
            if (!ed.FormRefsOf(n, &refs, &undecoded)) {
                if (pb.issue == BodyIssue::None) notRead();
                continue;
            }
            // A field that does not decode (a script's, cut short) and holds one of the values: perhaps a link, perhaps not.
            if (std::any_of(undecoded.begin(), undecoded.end(), [&](size_t k) { return k < pb.subs.size() && holdsOne(pb.subs[k]); })) notRead();
            std::string edid;
            bool edidRead = false;
            for (const auto& r : refs) {
                auto it = locals.find(r.value);
                if (it == locals.end() || r.value == n.formId()) continue;  // a form pointing at itself does not count
                std::string reason = LinkReason(rt, SigText(r.sig), r.path, r.value, &pb.subs);
                if (reason.empty()) continue;
                if (!edidRead) {
                    if (const SubView* e = FirstSub(pb, "EDID")) edid.assign(reinterpret_cast<const char*>(e->data), strnlen(reinterpret_cast<const char*>(e->data), e->size));
                    edidRead = true;
                }
                Hit h;
                h.target = it->second;
                h.docIndex = docIndex;
                h.referrerOwner = OwnerOf(d, dm, n.formId());
                h.referrerId = n.formId() & 0xFFFFFF;
                h.referrerType = rt;
                h.referrerEdid = edid;
                h.plugin = d.name();
                const std::string pp = PlainPath(r.path);
                h.field = SigText(r.sig) + (pp.empty() ? "" : "." + pp);
                h.reason = reason;
                mine.push_back(std::move(h));
            }
        }
        std::lock_guard<std::mutex> g(lock);
        out->insert(out->end(), mine.begin(), mine.end());
    };
    unsigned threads = std::max(1u, std::min(16u, std::thread::hardware_concurrency()));
    if (recs.size() < 2000 || oneThread) threads = 1;
    std::vector<std::thread> pool;
    for (unsigned t = 1; t < threads; ++t) pool.emplace_back(work);
    work();
    for (auto& t : pool) t.join();
}

struct ScanDoc {
    const Document* doc = nullptr;
    std::vector<std::string> masters;
    std::string name;    // file name (a load order entry not opened yet: doc is null)
    std::wstring path;
};

// The value as a plugin named `name` with masters `dm` stores a form of `owner` (lower case), by names alone.
uint32_t LocalInNames(const std::string& name, const std::vector<std::string>& dm, const std::string& ownerLower, uint32_t id) {
    for (size_t i = 0; i < dm.size(); ++i)
        if (LowerText(dm[i]) == ownerLower) return static_cast<uint32_t>(i) << 24 | (id & 0xFFFFFF);
    if (LowerText(name) == ownerLower) return static_cast<uint32_t>(dm.size()) << 24 | (id & 0xFFFFFF);
    return UINT32_MAX;
}

// A plugin's master names from its header alone (the file is not opened as a document). False with *why.
bool HeaderMasters(const std::wstring& path, std::vector<std::string>* out, std::string* why) {
    std::ifstream f(skqe::platform::FsPath(path), std::ios::binary);
    uint8_t head[24] = {};
    if (!f.read(reinterpret_cast<char*>(head), 24) || std::memcmp(head, "TES4", 4) != 0) {
        *why = "not a plugin (no TES4 header)";
        return false;
    }
    const uint32_t size = Le32(head + 4);
    if (size > (64u << 20) || (Le32(head + 8) & kFlagCompressed)) {
        *why = "its header can't be read";
        return false;
    }
    Bytes body(size);
    if (size && !f.read(reinterpret_cast<char*>(body.data()), size)) {
        *why = "its header is cut short";
        return false;
    }
    for (const SubView& v : ParseBody(body.data(), body.size()).subs)
        if (std::memcmp(v.sig.data(), "MAST", 4) == 0)
            out->emplace_back(reinterpret_cast<const char*>(v.data), strnlen(reinterpret_cast<const char*>(v.data), v.size));
    return true;
}

// Drops hits whose referrer a later document (in scan order) also holds: the later copy wins, whatever its masters.
// `open` opens a load order entry that is not open yet (false: it can't be read).
void DropShadowed(std::vector<ScanDoc>& docs, std::vector<Hit>* hits, const std::function<bool(size_t)>& open) {
    std::vector<Hit> kept;
    for (Hit& h : *hits) {
        const std::string owner = LowerText(h.referrerOwner);
        bool shadowed = false;
        for (size_t j = h.docIndex + 1; j < docs.size() && !shadowed; ++j) {
            const std::string& name = docs[j].doc ? docs[j].doc->name() : docs[j].name;
            if (LocalInNames(name, docs[j].masters, owner, h.referrerId) == UINT32_MAX) continue;  // can't hold it
            if (!docs[j].doc && !open(j)) continue;
            const uint32_t local = LocalIn(*docs[j].doc, docs[j].masters, owner, h.referrerId);
            if (local == UINT32_MAX) continue;
            const auto* f = docs[j].doc->Find(local);
            shadowed = f && !f->empty();
        }
        if (!shadowed) kept.push_back(std::move(h));
    }
    *hits = std::move(kept);
}

// The load order of build-db (db_build.h LoadOrder): the five base masters, Skyrim.ccc (beside the data folder), then
// plugins.txt's active (starred) plugins, every master (ESM flag, .esm, .esl) before the others.
std::vector<std::string> FullLoadOrder(const std::wstring& pluginsTxt, const std::wstring& data, std::string* error) {
    BuildOptions o;
    o.data = data;
    o.loadOrderFile = pluginsTxt;
    std::vector<std::string> missing;
    std::vector<std::string> order = LoadOrder(o, nullptr, error, &missing);
    // What the order lists and the Data folder lacks stays in it (the reasons say "listed in the load order, not
    // installed"), ahead of the plugins that are there.
    order.insert(order.begin(), missing.begin(), missing.end());
    return order;
}

bool HasLandRecord(const Node& n) {
    for (const auto& c : n.children) {
        if (c->isGroup ? HasLandRecord(*c) : std::memcmp(c->header.data(), "LAND", 4) == 0) return true;
    }
    return false;
}

// Whether a world (as the plugin stores it) has any LAND in the plugin or its masters: 1 yes, 0 none anywhere, -1
// none found and a master's file could not be read.
int WorldHasAnyLand(Editor& ed, uint32_t world) {
    const Document& self = ed.document();
    const std::vector<std::string> masters = ed.masters();
    const std::string owner = LowerText(OwnerOf(self, masters, world));
    bool unread = false;
    auto in = [&](const Document& d, const std::vector<std::string>& dm) {
        const uint32_t local = LocalIn(d, dm, owner, world);
        const auto* f = local == UINT32_MAX ? nullptr : d.Find(local);
        if (!f || f->empty()) return false;
        const Path& wp = (*f)[0];
        const Node* parent = d.At(Path(wp.begin(), wp.end() - 1));
        const size_t k = wp.back() + 1;
        if (!parent || k >= parent->children.size()) return false;
        const Node& kids = *parent->children[k];
        return kids.isGroup && kids.groupType() == 1 && kids.groupLabel() == local && HasLandRecord(kids);
    };
    if (in(self, masters)) return 1;
    for (uint32_t m = 0; m < masters.size(); ++m) {
        Document* d = ed.MasterFile(m);
        if (!d) {
            unread = true;
            continue;
        }
        if (in(*d, MastersOfDocument(*d))) return 1;
    }
    return unread ? -1 : 0;
}

const PersistenceText* TextOf(const Editor& ed, const std::string& id) {
    const auto& t = ed.editData().persistence;
    return t ? t->Find(id) : nullptr;
}

PersistenceReason MakeReason(const Editor& ed, const Raw& r, const std::string& refDisplay, const std::string& baseDisplay, bool masterGroup) {
    PersistenceReason out;
    out.id = r.id;
    out.field = r.field;
    out.referrer = r.referrerKey;
    out.referrerType = r.referrerType;
    out.referrerEdid = r.referrerEdid;
    out.referrerPlugin = r.referrerPlugin;
    const PersistenceText* t = TextOf(ed, r.id);
    std::map<std::string, std::string> vars = {{"ref", refDisplay},
                                               {"base", baseDisplay},
                                               {"field", r.field},
                                               {"referrer", r.referrerKey.empty() ? std::string() : Display(r.referrerKey, r.referrerEdid)},
                                               {"referrer_type", r.referrerType}};
    if (t) {
        out.kind = t->kind;
        out.severity = t->severity;
        out.confidence = t->confidence;
        out.whyShort = Fill(t->whyShort, vars);
        out.fixHint = Fill(t->fixHint, vars);
        out.consequence = masterGroup ? t->consequenceEsm : t->consequenceEsp;
        for (const auto& s : t->whySteps) out.whySteps.push_back(Fill(s, vars));
    } else {
        out.kind = r.referrerKey.empty() ? "self" : "referenced_by";
        out.severity = "warning";
        out.whyShort = r.id + (r.referrerKey.empty() ? "" : " (" + r.field + " of " + r.referrerKey + ")");
    }
    return out;
}

// Referrers from a build-db database: rows of form_refs naming the target, from the winning copies.
bool DbReferrers(const std::wstring& dbPath, const std::string& ownerName, uint32_t id, const std::string& pluginName,
                 const std::function<bool(const std::string&, uint32_t)>& pluginHolds, std::vector<Raw>* out, std::string* note, std::string* error) {
    sqlite3* db = nullptr;
    if (sqlite3_open_v2(Utf8(dbPath).c_str(), &db, SQLITE_OPEN_READONLY, nullptr) != SQLITE_OK) {
        *error = "cannot open the database: " + std::string(db ? sqlite3_errmsg(db) : "out of memory");
        sqlite3_close(db);
        return false;
    }
    auto done = [&](bool ok) {
        sqlite3_close(db);
        return ok;
    };
    std::map<int64_t, std::pair<std::string, int64_t>> plugins;  // plugin_no -> name, load_order
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db, "SELECT plugin_no, name, load_order FROM plugins", -1, &st, nullptr) != SQLITE_OK) {
        *error = "not a build-db database (no plugins table)";
        return done(false);
    }
    while (sqlite3_step(st) == SQLITE_ROW)
        plugins[sqlite3_column_int64(st, 0)] = {reinterpret_cast<const char*>(sqlite3_column_text(st, 1)),
                                                sqlite3_column_type(st, 2) == SQLITE_NULL ? -1 : sqlite3_column_int64(st, 2)};
    sqlite3_finalize(st);
    int64_t ownerNo = -1, selfOrder = INT64_MAX;
    for (const auto& [no, p] : plugins) {
        if (LowerText(p.first) == LowerText(ownerName)) ownerNo = no;
        if (LowerText(p.first) == LowerText(pluginName)) selfOrder = p.second;
    }
    *note = "database " + Utf8(dbPath) + " (" + std::to_string(plugins.size()) + " plugins)";
    if (ownerNo < 0) {
        *note += "; it does not hold " + ownerName + ", so no plugin of it can point at this reference";
        return done(true);
    }
    const char* q =
        "SELECT r.form_key, p.type, p.path, f.edid, f.flags, r.plugin_no FROM form_refs r JOIN ref_paths p USING (path_id) "
        "JOIN forms f ON f.form_key = r.form_key AND f.plugin_no = r.plugin_no WHERE r.ref_key = ? AND f.is_winner";
    if (sqlite3_prepare_v2(db, q, -1, &st, nullptr) != SQLITE_OK) {
        *error = std::string("the database has no form_refs: ") + sqlite3_errmsg(db);
        return done(false);
    }
    const int64_t refKey = ownerNo << 24 | (id & 0xFFFFFF);
    sqlite3_bind_int64(st, 1, refKey);
    while (sqlite3_step(st) == SQLITE_ROW) {
        const int64_t formKey = sqlite3_column_int64(st, 0);
        const std::string rt = reinterpret_cast<const char*>(sqlite3_column_text(st, 1));
        const std::string path = reinterpret_cast<const char*>(sqlite3_column_text(st, 2));
        const char* edid = reinterpret_cast<const char*>(sqlite3_column_text(st, 3));
        const int64_t flags = sqlite3_column_int64(st, 4);
        const int64_t inPlugin = sqlite3_column_int64(st, 5);
        if (formKey == refKey || (flags & kFlagDeleted)) continue;
        auto owner = plugins.find(formKey >> 24);
        auto where = plugins.find(inPlugin);
        if (owner == plugins.end() || where == plugins.end()) continue;
        // The plugin itself is read directly; a referrer it holds wins over a copy that loads before it.
        if (LowerText(where->second.first) == LowerText(pluginName)) continue;
        if (where->second.second < selfOrder && pluginHolds(owner->second.first, static_cast<uint32_t>(formKey & 0xFFFFFF))) continue;
        const size_t dot = path.find('.');
        const std::string sig = path.substr(0, dot), member = dot == std::string::npos ? "" : path.substr(dot + 1);
        const std::string reason = LinkReason(rt, sig, member, 0, nullptr);
        if (reason.empty()) continue;
        Raw r;
        r.id = reason;
        r.field = path;
        r.referrerKey = owner->second.first + ":" + HexId(static_cast<uint32_t>(formKey));
        r.referrerType = rt;
        r.referrerEdid = edid ? edid : "";
        r.referrerPlugin = where->second.first;
        out->push_back(std::move(r));
    }
    sqlite3_finalize(st);
    return done(true);
}

// Whether the database's winning copy of a form is in a plugin that loads after `pluginName` (then that copy, not the
// plugin's, is the one the game uses).
bool DbLaterWinner(const std::wstring& dbPath, const std::string& owner, uint32_t id, const std::string& pluginName) {
    sqlite3* db = nullptr;
    if (sqlite3_open_v2(Utf8(dbPath).c_str(), &db, SQLITE_OPEN_READONLY, nullptr) != SQLITE_OK) {
        sqlite3_close(db);
        return false;
    }
    bool later = false;
    sqlite3_stmt* st = nullptr;
    const char* q =
        // A form key is the owner's plugin_no * 2^24 + the object id, so the key is computed and index forms_key finds the form.
        "SELECT w.load_order, s.load_order FROM plugins o JOIN forms f ON f.form_key = (o.plugin_no << 24) + ?3 JOIN plugins w ON "
        "w.plugin_no = f.plugin_no LEFT JOIN plugins s ON s.name = ?1 WHERE o.name = ?2 AND f.is_winner";
    if (sqlite3_prepare_v2(db, q, -1, &st, nullptr) == SQLITE_OK) {
        sqlite3_bind_text(st, 1, pluginName.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, 2, owner.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(st, 3, id & 0xFFFFFF);
        if (sqlite3_step(st) == SQLITE_ROW && sqlite3_column_type(st, 1) != SQLITE_NULL)
            later = sqlite3_column_int64(st, 0) > sqlite3_column_int64(st, 1);
        sqlite3_finalize(st);
    }
    sqlite3_close(db);
    return later;
}

std::vector<std::string> SplitCsvLine(const std::string& text, size_t* pos) {
    std::vector<std::string> cells;
    std::string cur;
    bool quoted = false;
    size_t i = *pos;
    for (; i < text.size(); ++i) {
        char c = text[i];
        if (quoted) {
            if (c == '"') {
                if (i + 1 < text.size() && text[i + 1] == '"') {
                    cur += '"';
                    ++i;
                } else {
                    quoted = false;
                }
            } else {
                cur += c;
            }
        } else if (c == '"') {
            quoted = true;
        } else if (c == ',') {
            cells.push_back(std::move(cur));
            cur.clear();
        } else if (c == '\n') {
            ++i;
            break;
        } else if (c != '\r') {
            cur += c;
        }
    }
    cells.push_back(std::move(cur));
    *pos = i;
    return cells;
}

}  // namespace

bool IsPlacedReferenceType(const std::string& type) {
    for (const char* t : kPlacedTypes)
        if (type == t) return true;
    return false;
}

bool PersistenceTexts::Load(const std::string& csvText, std::string* error) {
    rows_.clear();
    size_t pos = 0;
    if (csvText.size() >= 3 && static_cast<uint8_t>(csvText[0]) == 0xEF) pos = 3;
    std::vector<std::string> header;
    while (pos < csvText.size()) {
        size_t lineStart = pos;
        if (csvText[pos] == '#') {
            size_t e = csvText.find('\n', pos);
            pos = e == std::string::npos ? csvText.size() : e + 1;
            continue;
        }
        auto cells = SplitCsvLine(csvText, &pos);
        if (pos == lineStart) break;
        if (cells.size() == 1 && cells[0].empty()) continue;
        if (header.empty()) {
            header = cells;
            continue;
        }
        auto col = [&](const char* name) -> std::string {
            for (size_t i = 0; i < header.size(); ++i)
                if (header[i] == name) return i < cells.size() ? cells[i] : "";
            return "";
        };
        PersistenceText t;
        t.id = col("id");
        if (t.id.empty()) continue;
        t.kind = col("kind");
        t.scope = col("scope");
        t.severity = col("severity");
        t.confidence = atoi(col("confidence").c_str());
        t.whyShort = col("why_short");
        t.fixHint = col("fix_hint");
        t.consequenceEsm = col("consequence_esm");
        t.consequenceEsp = col("consequence_esp");
        const std::string steps = col("why_steps");
        for (size_t p = 0; p <= steps.size();) {
            size_t q = steps.find(" | ", p);
            if (q == std::string::npos) q = steps.size();
            std::string s = steps.substr(p, q - p);
            if (!s.empty()) t.whySteps.push_back(s);
            p = q + 3;
        }
        rows_.push_back(std::move(t));
    }
    bool ok = false;
    for (const auto& h : header) ok = ok || h == "why_short";
    if (!ok) {
        *error = "not a persistence reasons file (no header with why_short)";
        rows_.clear();
        return false;
    }
    return true;
}

const PersistenceText* PersistenceTexts::Find(const std::string& id) const {
    for (const auto& r : rows_)
        if (r.id == id) return &r;
    return nullptr;
}

std::string LinkReason(const std::string& rt, const std::string& sig, const std::string& rawPath, uint32_t value, const std::vector<SubView>* body) {
    const std::string path = PlainPath(rawPath);
    auto typedEntry = [&](const char* s, const char* member) {
        // PLDT / PLVD / PTDA: type 0 (a reference) at byte 0, the FormID at byte 4.
        if (!body || value == 0) return true;
        for (const SubView& v : *body)
            if (std::memcmp(v.sig.data(), s, 4) == 0 && v.size >= 8 && Le32(v.data + 4) == value && v.data[0] == 0) return true;
        (void)member;
        return false;
    };
    if (sig == "VMAD") return "P-050";
    if (sig == "CTDA") {
        if (path == "reference") return "P-054";
        // IsCloserToAThanB (577) reads its reference parameters without a check: a missing one crashes the game.
        if (body && value != 0)
            for (const SubView& v : *body)
                if (std::memcmp(v.sig.data(), "CTDA", 4) == 0 && v.size >= 20 && (v.data[8] | v.data[9] << 8) == 577 &&
                    (Le32(v.data + 12) == value || Le32(v.data + 16) == value))
                    return "P-062";
        return "P-055";
    }
    if (IsPlacedReferenceType(rt)) {
        if (sig == "XLKR") return path == "ref" || path.empty() ? "P-030" : "P-061";
        if (sig == "XESP") return "P-031";
        if (sig == "XAPR") return "P-032";
        if (sig == "XTEL") return "P-033";
        if (sig == "XMBR") return "P-034";
        if (sig == "XPOD") return "P-035";
        if (sig == "XLRM") return "P-036";
        if (sig == "XORD") return "P-037";
        if (sig == "XRTM") return "P-038";
        if (sig == "XATR") return "P-039";
        if (sig == "XHOR") return "P-040";
        if (sig == "XCZR") return "P-041";
        if (sig == "XPWR") return "P-042";
        if (sig == "XLTW") return "P-043";
        if (sig == "XSPC") return "P-044";
        if (sig == "XMRC") return "P-045";
        if (sig == "XLRT" || sig == "XLCN") return "";  // location ref type / persist location: no persistence (P-070, P-073)
    }
    if (rt == "QUST" && sig == "ALFR") return "P-051";
    if (sig == "PLDT") return typedEntry("PLDT", "location_value") ? "P-052" : "P-061";
    if (sig == "PTDA") return typedEntry("PTDA", "target") ? "P-053" : "P-061";
    if (rt == "FACT") {
        if (sig == "PLVD") return typedEntry("PLVD", "location_value") ? "P-052" : "P-061";
        if (sig == "JAIL" || sig == "WAIT" || sig == "STOL" || sig == "PLCN" || sig == "VENC") return "P-056";
    }
    if (rt == "LCTN") {
        if (sig == "MNAM") return "P-057";
        if (sig == "NAM0") return "P-058";
        // The location's lists the Creation Kit builds from the references: no persistence (P-070 to P-074). An
        // enable point's parent is not one of them.
        // The RC* lists (RCPR, RCSR, RCUN) are the same lists as LCPR / LCSR / LCUN, kept by the editor for references
        // changed since: Update.esm leaves the 3 RCPR targets temporary.
        if (sig == "LCSR" || sig == "ACSR" || sig == "LCID" || sig == "ACID" || sig == "LCPR" || sig == "ACPR" || sig == "LCUN" || sig == "ACUN" ||
            sig == "RCPR" || sig == "RCSR" || sig == "RCUN")
            return "";
        if ((sig == "LCEP" || sig == "ACEP") && path != "enable_parent") return "";
    }
    if (rt == "FLST" && sig == "LNAM") return "P-059";
    if ((rt == "NAVM" && sig == "NVNM") || (rt == "NAVI" && sig == "NVMI")) return path.find("door_ref") != std::string::npos ? "P-060" : "P-061";
    if (rt == "NAVM" && sig == "ONAM") return "";  // P-076
    if (rt == "WRLD" && sig == "RNAM") return "";  // P-075
    return "P-061";
}

std::vector<std::string> PersistenceRuleIds() {
    std::vector<std::string> ids = {"P-001", "P-002", "P-003", "P-004", "P-005", "P-006", "P-007", "P-008", "P-009", "P-010", "P-011",
                                    "P-012", "P-013", "P-020", "P-021", "P-022"};
    for (int i = 30; i <= 45; ++i) ids.push_back("P-0" + std::to_string(i));
    for (int i = 50; i <= 62; ++i) ids.push_back("P-0" + std::to_string(i));
    ids.push_back("P-080");
    ids.push_back("P-090");
    ids.push_back("P-091");
    return ids;
}

PersistenceResult PersistenceReasons(Editor& ed, const std::string& form, const PersistenceScope& scope) {
    PersistenceResult res;
    // Owner.esm:XXXXXX -> stored, through the plugin's master list.
    const size_t colon = form.rfind(':');
    uint32_t stored = UINT32_MAX;
    if (colon != std::string::npos) {
        const std::string owner = LowerText(form.substr(0, colon));
        char* end = nullptr;
        const unsigned long id = strtoul(form.c_str() + colon + 1, &end, 16);
        if (*end == 0 && colon + 1 < form.size()) {
            const auto& m = ed.masters();
            for (size_t i = 0; i < m.size(); ++i)
                if (LowerText(m[i]) == owner) stored = static_cast<uint32_t>(i) << 24 | (id & 0xFFFFFF);
            if (stored == UINT32_MAX && owner == LowerText(ed.document().name())) stored = static_cast<uint32_t>(m.size()) << 24 | (id & 0xFFFFFF);
            if (stored == UINT32_MAX) {
                res.code = "bad_form";
                res.message = form + ": " + form.substr(0, colon) + " is neither " + ed.document().name() + " nor one of its masters";
                return res;
            }
        }
    }
    if (stored == UINT32_MAX) {
        res.code = "bad_form";
        res.message = "expected Owner.esm:XXXXXX, got " + form;
        return res;
    }
    return PersistenceReasonsOf(ed, stored, scope);
}

PersistenceResult PersistenceReasonsOf(Editor& ed, uint32_t stored, const PersistenceScope& scope) {
    PersistenceResult res;
    const Document& self = ed.document();
    const std::vector<std::string> masters = ed.masters();
    res.ref = ed.FormKeyOf(stored);
    Editor::Located at;
    const int found = ed.Locate(stored, &at);
    if (found != 1) {
        res.code = found < 0 ? "needs_data" : "not_found";
        res.message = found < 0 ? res.ref + " is a master's form and the masters' files were not found (give --data)"
                                : res.ref + " is in neither " + self.name() + " nor its masters";
        return res;
    }
    const Node& ref = *at.doc->At(at.path);
    res.type = SigText(ref.sig());
    if (!IsPlacedReferenceType(res.type)) {
        res.code = "not_a_reference";
        res.message = res.ref + " is a " + res.type + ", not a placed reference";
        return res;
    }
    res.ok = true;
    res.edid = EdidOf(ref);
    res.plugin = at.doc->name();
    res.persistent = (ref.flags() & 0x400) != 0;
    res.masterGroup = InMasterGroup(self);
    BaseCache bases(ed);
    std::vector<Raw> raws;
    BaseFacts base;
    const Document* refDoc = at.doc;
    const std::vector<std::string> refMasters = at.masters;
    SelfReasons(*refDoc, refMasters, ref, at.path, [&](uint32_t v) { return ed.StoredFrom(*refDoc, refMasters, v); }, bases, &raws, &base);
    if (base.found == 1 || !base.key.empty()) {
        res.base = base.key;
        res.baseType = base.type;
        res.baseEdid = base.edid;
    }

    // Referrers.
    const std::string ownerName = stored >> 24 < masters.size() ? masters[stored >> 24] : self.name();
    const std::string ownerLower = LowerText(ownerName);
    const uint32_t id = stored & 0xFFFFFF;
    // Plugin names as their files spell them (the data folder's listing; else as given).
    std::unordered_map<std::string, std::string> fileNames;
    if (!ed.dataFolder().empty()) {
        std::error_code ec;
        for (auto it = std::filesystem::directory_iterator(ed.dataFolder(), ec); !ec && it != std::filesystem::directory_iterator(); it.increment(ec)) {
            const std::string n = Utf8(it->path().filename().wstring());
            fileNames.emplace(LowerText(n), n);
        }
    }
    auto Canon = [&](const std::string& n) {
        auto it = fileNames.find(LowerText(n));
        return it == fileNames.end() ? n : it->second;
    };
    std::vector<ScanDoc> docs;
    std::vector<std::unique_ptr<Document>> opened;
    auto masterIndex = [&](const std::string& n) -> int {
        for (size_t i = 0; i < masters.size(); ++i)
            if (LowerText(masters[i]) == LowerText(n)) return static_cast<int>(i);
        return -1;
    };
    if (!scope.loadOrder.empty()) {
        res.scope = "load_order";
        std::string err;
        std::vector<std::string> order = FullLoadOrder(scope.loadOrder, ed.dataFolder(), &err);
        if (!err.empty()) {
            res.notSearched.push_back("load order: " + err);
        }
        // Every installed plugin of the load order is an entry: those that can name the reference's owner are searched
        // for links, and any later one that holds a referrer's record replaces its copy (opened when needed).
        bool selfListed = false;
        for (const auto& n : order) {
            if (LowerText(n) == LowerText(self.name())) {
                docs.push_back({&self, masters, self.name(), {}});
                res.searched.push_back(Canon(self.name()));
                selfListed = true;
                continue;
            }
            if (int mi = masterIndex(n); mi >= 0) {
                Document* d = ed.MasterFile(static_cast<uint32_t>(mi));
                if (!d) {
                    res.notSearched.push_back(Canon(n) + ": listed in the load order, not installed");
                    continue;
                }
                docs.push_back({d, MastersOfDocument(*d), d->name(), {}});
                res.searched.push_back(Canon(n));
                continue;
            }
            if (ed.dataFolder().empty()) {
                res.notSearched.push_back(n + ": no data folder");
                continue;
            }
            std::filesystem::path p = std::filesystem::path(ed.dataFolder()) / Wide(n);
            std::error_code ec;
            if (!std::filesystem::exists(p, ec)) {
                res.notSearched.push_back(n + ": listed in the load order, not installed");
                continue;
            }
            std::string why;
            std::vector<std::string> dm;
            if (!HeaderMasters(p.wstring(), &dm, &why)) {
                res.notSearched.push_back(Canon(n) + ": " + why);
                continue;
            }
            docs.push_back({nullptr, dm, n, p.wstring()});
            res.searched.push_back(Canon(n));
        }
        if (!selfListed) {
            docs.push_back({&self, masters, self.name(), {}});
            res.searched.push_back(Canon(self.name()));
        }
    } else {
        res.scope = scope.db.empty() ? "plugin_and_masters" : "db";
        if (scope.db.empty()) {
            for (uint32_t i = 0; i < masters.size(); ++i) {
                Document* d = ed.MasterFile(i);
                if (!d) {
                    res.notSearched.push_back(masters[i] + (ed.dataFolder().empty() ? ": no data folder (give --data)" : ": not found in the data folder"));
                    continue;
                }
                docs.push_back({d, MastersOfDocument(*d), d->name(), {}});
                res.searched.push_back(Canon(masters[i]));
            }
        }
        docs.push_back({&self, masters, self.name(), {}});
        res.searched.push_back(Canon(self.name()));
    }
    auto open = [&](size_t k) {
        if (docs[k].doc) return true;
        std::string why;
        auto d = Document::Open(docs[k].path, &why);
        if (!d) {
            res.notSearched.push_back(Canon(docs[k].name) + ": " + why);
            docs[k].path.clear();
            return false;
        }
        docs[k].doc = d.get();
        opened.push_back(std::move(d));
        return true;
    };
    std::vector<Hit> hits;
    for (size_t k = 0; k < docs.size(); ++k) {
        // Only a plugin that can name the reference's owner can point at it.
        const std::string& name = docs[k].doc ? docs[k].doc->name() : docs[k].name;
        if (LocalInNames(name, docs[k].masters, ownerLower, id) == UINT32_MAX) continue;
        if (!docs[k].doc && (docs[k].path.empty() || !open(k))) continue;
        const uint32_t local = LocalIn(*docs[k].doc, docs[k].masters, ownerLower, id);
        if (local == UINT32_MAX) continue;
        docs[k].doc->Index();
        std::unordered_map<uint32_t, size_t> locals = {{local, 0}};
        ScanDocument(ed, *docs[k].doc, docs[k].masters, k, locals, &hits);
    }
    DropShadowed(docs, &hits, [&](size_t k) { return !docs[k].path.empty() && open(k); });
    for (const Hit& h : hits) {
        if (!scope.db.empty() && DbLaterWinner(scope.db, h.referrerOwner, h.referrerId, self.name())) continue;
        raws.push_back({h.reason, h.field, Canon(h.referrerOwner) + ":" + HexId(h.referrerId), h.referrerType, h.referrerEdid, Canon(h.plugin)});
    }
    if (!scope.db.empty()) {
        std::string note, err;
        auto holds = [&](const std::string& owner, uint32_t oid) {
            const uint32_t local = LocalIn(self, masters, LowerText(owner), oid);
            const auto* f = local == UINT32_MAX ? nullptr : self.Find(local);
            return f && !f->empty();
        };
        const size_t first = raws.size();
        if (DbReferrers(scope.db, ownerName, id, self.name(), holds, &raws, &note, &err)) {
            res.searched.push_back(note);
            for (size_t i = first; i < raws.size(); ++i) {
                Raw& r = raws[i];
                const size_t colon = r.referrerKey.rfind(':');
                if (colon != std::string::npos) r.referrerKey = Canon(r.referrerKey.substr(0, colon)) + r.referrerKey.substr(colon);
                r.referrerPlugin = Canon(r.referrerPlugin);
            }
            // The database holds no navmesh door links (NVNM / NVMI door references): not searched there.
            res.notSearched.push_back("navmesh door links of the database's plugins (P-060): the database does not hold them; " +
                                      self.name() + "'s own were read from its file, and --load-order searches every plugin's");
        } else {
            res.notSearched.push_back("database: " + err);
        }
    }
    // Sorted: the reference's own reasons first, then by reason id and referrer; each (reason, referrer, field) once.
    std::stable_sort(raws.begin(), raws.end(), [](const Raw& a, const Raw& b) {
        if (a.referrerKey.empty() != b.referrerKey.empty()) return a.referrerKey.empty();
        if (a.id != b.id) return a.id < b.id;
        return a.referrerKey < b.referrerKey;
    });
    std::set<std::string> seen;
    const std::string refDisplay = Display(res.ref, res.edid);
    const std::string baseDisplay = res.base.empty() ? std::string("its base object") : Display(res.base, res.baseEdid);
    for (const Raw& r : raws) {
        if (!seen.insert(r.id + "|" + r.referrerKey + "|" + r.field).second) continue;
        res.reasons.push_back(MakeReason(ed, r, refDisplay, baseDisplay, res.masterGroup));
    }
    return res;
}

void PersistenceReasonsOfMany(Editor& ed, const std::vector<uint32_t>& targets, const std::vector<std::wstring>& files, PersistenceBatch* out) {
    const Document& self = ed.document();
    const std::vector<std::string> masters = ed.masters();
    const uint32_t own = static_cast<uint32_t>(masters.size());
    self.Index();
    BaseCache bases(ed);
    std::vector<uint32_t> wanted;
    std::vector<std::vector<Raw>> raws;
    for (uint32_t t : targets) {
        const auto* f = self.Find(t);
        if (!f || f->empty()) continue;
        const Path& path = f->front();
        const Node& n = *self.At(path);
        if (n.flags() & kFlagDeleted) continue;
        std::vector<Raw> r;
        if (IsPlacedReferenceType(SigText(n.sig()))) {
            BaseFacts base;
            SelfReasons(self, masters, n, path, [](uint32_t v) { return v; }, bases, &r, &base);
            if (base.found < 0) ++out->baseUnknown;
        }
        wanted.push_back(t);
        raws.push_back(std::move(r));
    }
    std::mutex lock;
    auto scan = [&](const Document& d, const std::vector<std::string>& dm, bool oneThread) {
        std::vector<uint32_t> indexIn(own + 1);  // this plugin's master index -> that file's (UINT32_MAX: it can't name the owner)
        for (uint32_t k = 0; k <= own; ++k) {
            const uint32_t local = LocalIn(d, dm, LowerText(k < own ? masters[k] : self.name()), 0);
            indexIn[k] = local == UINT32_MAX ? UINT32_MAX : local >> 24;
        }
        std::unordered_map<uint32_t, size_t> locals;
        for (size_t i = 0; i < wanted.size(); ++i) {
            const uint32_t to = indexIn[std::min(wanted[i] >> 24, own)];
            if (to != UINT32_MAX) locals[to << 24 | (wanted[i] & 0xFFFFFF)] = i;
        }
        std::vector<Hit> hits;
        UnreadRecords unread;
        ScanDocument(ed, d, dm, 0, locals, &hits, &unread, oneThread);
        std::lock_guard<std::mutex> g(lock);
        if (unread.count)
            out->notRead.push_back(d.name() + ": " + std::to_string(unread.count) + " damaged record(s), the first " + unread.type + " " + OwnerOf(d, dm, unread.first) + ":" + HexId(unread.first));
        for (const Hit& h : hits)
            raws[h.target].push_back({h.reason, h.field, h.referrerOwner + ":" + HexId(h.referrerId), h.referrerType, h.referrerEdid, h.plugin});
    };
    scan(self, masters, false);
    for (uint32_t k = 0; k < own; ++k) {
        Document* d = ed.MasterFile(k);
        if (!d) out->notRead.push_back(masters[k] + ": a master that was not found or does not read");
        else scan(*d, MastersOfDocument(*d), false);
    }
    // Many files, most of them small: one thread each, and the few big ones on their own.
    std::vector<std::wstring> small, big;
    for (const std::wstring& path : files) {
        std::error_code ec;
        const auto size = std::filesystem::file_size(skqe::platform::FsPath(path), ec);
        (!ec && size > (uint64_t{16} << 20) ? big : small).push_back(path);
    }
    auto one = [&](const std::wstring& path, bool oneThread) {
        std::string why;
        const auto d = Document::Open(path, &why);
        if (d) {
            scan(*d, MastersOfDocument(*d), oneThread);
            return;
        }
        std::lock_guard<std::mutex> g(lock);
        out->notRead.push_back(Utf8(std::filesystem::path(path).filename().wstring()) + ": " + why);
    };
    std::atomic<size_t> next{0};
    auto work = [&] {
        for (size_t i; (i = next++) < small.size();) one(small[i], true);
    };
    std::vector<std::thread> pool;
    for (size_t t = 1; t < std::min<size_t>(small.size(), std::max(1u, std::min(16u, std::thread::hardware_concurrency()))); ++t) pool.emplace_back(work);
    work();
    for (auto& t : pool) t.join();
    for (const auto& path : big) one(path, false);
    std::sort(out->notRead.begin(), out->notRead.end());
    // The files were searched at the same time: the order must not show it. Of two copies of a referrer the plugin's own is the one to name,
    // then its masters', then the others' by name.
    std::unordered_map<std::string, uint32_t> place{{LowerText(self.name()), 0}};
    for (uint32_t k = 0; k < own; ++k) place.emplace(LowerText(masters[k]), k + 1);
    auto placeOf = [&](const std::string& plugin) {
        const auto it = place.find(LowerText(plugin));
        return it == place.end() ? UINT32_MAX : it->second;
    };
    for (size_t i = 0; i < wanted.size(); ++i) {
        if (raws[i].empty()) continue;
        std::set<std::string> seen;
        std::vector<PersistenceLink> list;
        std::stable_sort(raws[i].begin(), raws[i].end(), [&](const Raw& a, const Raw& b) {
            if (a.id != b.id) return a.id < b.id;
            if (a.referrerKey != b.referrerKey) return a.referrerKey < b.referrerKey;
            const uint32_t x = placeOf(a.referrerPlugin), y = placeOf(b.referrerPlugin);
            if (x != y) return x < y;
            return a.referrerPlugin != b.referrerPlugin ? a.referrerPlugin < b.referrerPlugin : a.field < b.field;
        });
        for (const Raw& r : raws[i])
            if (seen.insert(r.id + "|" + r.referrerKey + "|" + r.field).second)
                list.push_back({r.id, r.field, r.referrerKey, r.referrerType, r.referrerEdid, r.referrerPlugin});
        out->reasons.emplace(wanted[i], std::move(list));
    }
}

Value PersistenceJson(const PersistenceResult& r) {
    Value v = Value::Map();
    v.Set("ok", Value::Bool(r.ok));
    if (!r.ok) {
        v.Set("code", Value::Str(r.code));
        v.Set("message", Value::Str(r.message));
        v.Set("ref", Value::Str(r.ref));
        return v;
    }
    v.Set("ref", Value::Str(r.ref));
    v.Set("type", Value::Str(r.type));
    v.Set("edid", Value::Str(r.edid));
    v.Set("plugin", Value::Str(r.plugin));
    Value b = Value::Map();
    b.Set("form", Value::Str(r.base));
    b.Set("type", Value::Str(r.baseType));
    b.Set("edid", Value::Str(r.baseEdid));
    v.Set("base", std::move(b));
    v.Set("persistent", Value::Bool(r.persistent));
    v.Set("should_be_persistent", Value::Bool(!r.reasons.empty()));
    v.Set("master_group", Value::Bool(r.masterGroup));
    Value s = Value::Map();
    s.Set("kind", Value::Str(r.scope));
    Value list = Value::List();
    for (const auto& x : r.searched) list.Items().push_back(Value::Str(x));
    s.Set("searched", std::move(list));
    list = Value::List();
    for (const auto& x : r.notSearched) list.Items().push_back(Value::Str(x));
    s.Set("not_searched", std::move(list));
    v.Set("scope", std::move(s));
    Value reasons = Value::List();
    for (const PersistenceReason& x : r.reasons) {
        Value m = Value::Map();
        m.Set("id", Value::Str(x.id));
        m.Set("kind", Value::Str(x.kind));
        m.Set("severity", Value::Str(x.severity));
        m.Set("confidence", Value::Int(x.confidence));
        if (x.referrer.empty()) {
            m.Set("referrer", Value());
        } else {
            Value rf = Value::Map();
            rf.Set("form", Value::Str(x.referrer));
            rf.Set("type", Value::Str(x.referrerType));
            rf.Set("edid", Value::Str(x.referrerEdid));
            rf.Set("plugin", Value::Str(x.referrerPlugin));
            m.Set("referrer", std::move(rf));
        }
        m.Set("field", Value::Str(x.field));
        m.Set("why_short", Value::Str(x.whyShort));
        Value steps = Value::List();
        for (const auto& st : x.whySteps) steps.Items().push_back(Value::Str(st));
        m.Set("why_steps", std::move(steps));
        m.Set("fix_hint", Value::Str(x.fixHint));
        m.Set("consequence", Value::Str(x.consequence));
        reasons.Items().push_back(std::move(m));
    }
    v.Set("reasons", std::move(reasons));
    std::string summary;
    if (r.reasons.empty()) {
        summary = "no reason found" + std::string(r.persistent ? ": the Persistent flag is not needed for anything searched" : "");
    } else {
        summary = std::to_string(r.reasons.size()) + " reason(s); " +
                  (r.persistent ? "it is persistent, as it should be" : "it is temporary: this reference should be persistent");
    }
    v.Set("summary", Value::Str(summary));
    return v;
}

std::string PersistenceReport(const PersistenceResult& r) {
    std::string out;
    if (!r.ok) return r.code + ": " + r.message + "\n";
    out += r.type + " " + Display(r.ref, r.edid) + " in " + r.plugin;
    if (!r.base.empty()) out += ", base " + Display(r.base, r.baseEdid) + (r.baseType.empty() ? "" : " (" + r.baseType + ")");
    out += std::string(": ") + (r.persistent ? "persistent" : "temporary") + "\n";
    std::string list;
    for (const auto& s : r.searched) list += (list.empty() ? "" : ", ") + s;
    out += "Searched (" + std::string(r.scope == "load_order" ? "the load order" : r.scope == "db" ? "the plugin and the database" : "the plugin and its masters") +
           "): " + list + "\n";
    for (const auto& s : r.notSearched) out += "Not searched: " + s + "\n";
    if (r.reasons.empty()) {
        out += "\nNo reason found: nothing searched needs this reference to be persistent.\n";
        if (r.persistent) out += "Its Persistent flag may have been set by hand; it can be cleared if nothing else needs it.\n";
        return out;
    }
    out += "\n" + std::string(r.persistent ? "This reference is persistent, as it should be. " : "This reference should be persistent. ") +
           std::to_string(r.reasons.size()) + " reason(s):\n";
    for (size_t i = 0; i < r.reasons.size(); ++i) {
        const PersistenceReason& x = r.reasons[i];
        out += "\n" + std::to_string(i + 1) + ". " + x.whyShort + " [" + x.id + ", " + x.severity + "]\n";
        if (!x.whySteps.empty()) {
            out += "   Why?\n";
            for (size_t k = 0; k < x.whySteps.size(); ++k) out += "     " + std::to_string(k + 1) + ". " + x.whySteps[k] + "\n";
        }
        if (!x.fixHint.empty()) out += "   Fix: " + x.fixHint + "\n";
        if (!r.persistent && !x.consequence.empty()) out += "   If it stays temporary: " + x.consequence + "\n";
    }
    return out;
}

std::string PersistencePayload(const std::string& kind, const std::string& question, const std::vector<PersistenceResult>& refs) {
    Value v = Value::Map();
    v.Set("kind", Value::Str(kind));
    v.Set("question", Value::Str(question));
    const bool written = kind == "make_persistent";
    Value opts = Value::List();
    struct Opt {
        const char* answer;
        const char* label;
        bool yes, remember;
    };
    for (const Opt& o : {Opt{"yes", "Yes", true, false}, Opt{"yes_always", "Yes, and don't show this again", true, true},
                         Opt{"no", "No", false, false}, Opt{"no_always", "No, and don't show this again", false, true}}) {
        Value m = Value::Map();
        m.Set("answer", Value::Str(o.answer));
        m.Set("label", Value::Str(o.label));
        m.Set("confirm", Value::Bool(o.yes));
        m.Set("remember", Value::Bool(o.remember));
        opts.Items().push_back(std::move(m));
    }
    v.Set("options", std::move(opts));
    v.Set("default", Value::Str("no"));
    v.Set("written", Value::Bool(written));
    v.Set("yes", Value::Str(written ? "undo the op and send it again with \"confirm\":[\"make_persistent\"]: the references are made persistent"
                                    : "send the op again with \"confirm\":[\"persistence_needed\"]: the flag is cleared anyway"));
    v.Set("no", Value::Str(written ? "keep the op as written: the references stay temporary" : "nothing was written: the references stay persistent"));
    Value list = Value::List();
    for (const auto& r : refs) list.Items().push_back(PersistenceJson(r));
    v.Set("refs", std::move(list));
    std::string s;
    WriteJson(v, &s);
    return s;
}

void CheckPersistence(Editor& ed, const std::function<bool(const std::string&)>& selected, std::vector<PersistenceFinding>* out,
                      std::vector<std::string>* skipped) {
    const Document& doc = ed.document();
    const std::vector<std::string> masters = ed.masters();
    const uint32_t self = static_cast<uint32_t>(masters.size());
    doc.Index();
    bool anyReason = false;
    for (const auto& id : PersistenceRuleIds())
        if (id != "P-090" && id != "P-091" && selected(id)) anyReason = true;
    const bool noLand = selected("P-090"), noReason = selected("P-091");
    if (!anyReason && !noLand && !noReason) return;
    const bool masterGroup = InMasterGroup(doc);

    std::vector<RecordWithPath> refs;
    {
        Path at;
        PlacedOf(doc.root(), &at, &refs);
    }
    std::unordered_map<uint32_t, size_t> byId;  // the plugin's stored FormID -> refs index
    for (size_t i = 0; i < refs.size(); ++i) byId[refs[i].node->formId()] = i;
    std::vector<std::vector<Raw>> raws(refs.size());
    std::vector<BaseFacts> baseOf(refs.size());
    BaseCache bases(ed);
    uint64_t baseUnknown = 0;
    if (anyReason || noReason) {
        for (size_t i = 0; i < refs.size(); ++i) {
            if (refs[i].node->flags() & kFlagDeleted) continue;
            SelfReasons(doc, masters, *refs[i].node, refs[i].path, [](uint32_t v) { return v; }, bases, &raws[i], &baseOf[i]);
            if (baseOf[i].found < 0) ++baseUnknown;
        }
    }

    // The plugin's own records pointing at placed references: its own, and its masters'.
    struct MasterLink {
        uint32_t value;
        Raw raw;
    };
    std::vector<MasterLink> masterLinks;
    if (anyReason || noReason) {
        std::vector<const Node*> recs;
        RecordsOf(doc.root(), &recs);
        std::mutex lock;
        std::atomic<size_t> next{0};
        auto work = [&]() {
            std::vector<std::pair<size_t, Raw>> own;
            std::vector<MasterLink> theirs;
            for (size_t i; (i = next++) < recs.size();) {
                const Node& n = *recs[i];
                if (n.flags() & kFlagDeleted) continue;
                const std::string rt = SigText(n.sig());
                if (rt == "LAND") continue;
                std::vector<Editor::FormRef> fr;
                if (!ed.FormRefsOf(n, &fr)) continue;
                Bytes scratch;
                ParsedBody pb;
                bool parsed = false;
                std::string edid;
                for (const auto& r : fr) {
                    if (r.value == 0 || r.value == n.formId()) continue;
                    const uint32_t key = r.value >> 24 >= self ? (self << 24 | (r.value & 0xFFFFFF)) : r.value;
                    auto it = byId.find(key);
                    const bool ownTarget = it != byId.end();
                    if (!ownTarget && r.value >> 24 >= self) continue;
                    if (!ownTarget) {
                        const auto* f = doc.Find(key);
                        if (f && !f->empty()) continue;  // a record of the plugin that is no placed reference
                    }
                    if (!parsed) {
                        parsed = SubsOf(n, &scratch, &pb);
                        if (const SubView* e = parsed ? FirstSub(pb, "EDID") : nullptr)
                            edid.assign(reinterpret_cast<const char*>(e->data), strnlen(reinterpret_cast<const char*>(e->data), e->size));
                    }
                    std::string reason = LinkReason(rt, SigText(r.sig), r.path, r.value, parsed ? &pb.subs : nullptr);
                    if (reason.empty()) continue;
                    const std::string pp = PlainPath(r.path);
                    Raw raw{reason, SigText(r.sig) + (pp.empty() ? "" : "." + pp), "", rt, edid, doc.name()};
                    raw.referrerKey = OwnerOf(doc, masters, n.formId()) + ":" + HexId(n.formId());
                    if (ownTarget) own.emplace_back(it->second, std::move(raw));
                    else theirs.push_back({r.value, std::move(raw)});
                }
            }
            std::lock_guard<std::mutex> g(lock);
            for (auto& [k, raw] : own) raws[k].push_back(std::move(raw));
            masterLinks.insert(masterLinks.end(), theirs.begin(), theirs.end());
        };
        unsigned threads = std::max(1u, std::min(16u, std::thread::hardware_concurrency()));
        if (recs.size() < 2000) threads = 1;
        std::vector<std::thread> pool;
        for (unsigned t = 1; t < threads; ++t) pool.emplace_back(work);
        work();
        for (auto& t : pool) t.join();
    }

    // Overrides of masters' references whose master copy may have referrers in the masters: those the plugin made
    // temporary (the master's copy is persistent), and persistent ones (for P-091).
    if (anyReason || noReason) {
        std::vector<size_t> want;
        for (size_t i = 0; i < refs.size(); ++i) {
            const Node& n = *refs[i].node;
            if ((n.flags() & kFlagDeleted) || n.formId() >> 24 >= self) continue;
            const bool persistent = (n.flags() & 0x400) != 0;
            if (persistent ? !noReason : !anyReason) continue;
            if (!persistent) {
                Editor::Located m;
                // the master's copy: the plugin's own copy is found first, so look in the masters' files
                bool masterPersistent = false;
                for (uint32_t k = self; k-- > (n.formId() >> 24);) {
                    Document* d = ed.MasterFile(k);
                    if (!d) continue;
                    std::vector<std::string> dm = MastersOfDocument(*d);
                    uint32_t local = LocalIn(*d, dm, LowerText(masters[n.formId() >> 24]), n.formId());
                    const auto* f = local == UINT32_MAX ? nullptr : d->Find(local);
                    if (!f || f->empty()) continue;
                    masterPersistent = (d->At((*f)[0])->flags() & 0x400) != 0;
                    break;
                }
                if (!masterPersistent) continue;
            }
            want.push_back(i);
        }
        if (!want.empty()) {
            std::vector<ScanDoc> docs;
            for (uint32_t k = 0; k < self; ++k) {
                Document* d = ed.MasterFile(k);
                docs.push_back({d, d ? MastersOfDocument(*d) : std::vector<std::string>{}});
            }
            docs.push_back({&doc, masters});
            std::vector<Hit> hits;
            uint64_t unread = 0;
            for (size_t k = 0; k < self; ++k) {
                if (!docs[k].doc) {
                    ++unread;
                    continue;
                }
                docs[k].doc->Index();
                std::unordered_map<uint32_t, size_t> locals;
                for (size_t w : want) {
                    const uint32_t v = refs[w].node->formId();
                    const uint32_t local = LocalIn(*docs[k].doc, docs[k].masters, LowerText(masters[v >> 24]), v);
                    if (local != UINT32_MAX) locals[local] = w;
                }
                ScanDocument(ed, *docs[k].doc, docs[k].masters, k, locals, &hits);
            }
            DropShadowed(docs, &hits, [](size_t) { return false; });
            for (const Hit& h : hits)
                raws[h.target].push_back({h.reason, h.field, h.referrerOwner + ":" + HexId(h.referrerId), h.referrerType, h.referrerEdid, h.plugin});
            if (unread) skipped->push_back("persistence: " + std::to_string(unread) + " master file(s) not read (give --data): references from them not searched");
        }
    }

    auto add = [&](const std::string& rule, const Node* record, const std::string& form, const std::string& type, const std::string& field,
                   const std::string& value, const std::string& what, const std::string& game) {
        std::string g = game;
        while (!g.empty() && g.back() == '.') g.pop_back();
        out->push_back({rule, record, form, type, field, value, what, g});
    };
    auto report = [&](const Node* record, const std::string& form, const std::string& type, const std::string& edid,
                      const BaseFacts& base, std::vector<Raw> list) {
        // One finding per reason id: the first referrer named, the others counted.
        std::stable_sort(list.begin(), list.end(), [](const Raw& a, const Raw& b) { return a.id < b.id; });
        const std::string refDisplay = Display(form, edid);
        const std::string baseDisplay = base.key.empty() ? std::string("its base object") : Display(base.key, base.edid);
        for (size_t i = 0; i < list.size();) {
            size_t j = i;
            std::set<std::string> referrers;
            while (j < list.size() && list[j].id == list[i].id) referrers.insert(list[j++].referrerKey);
            if (selected(list[i].id)) {
                PersistenceReason r = MakeReason(ed, list[i], refDisplay, baseDisplay, masterGroup);
                std::string what = "temporary: " + r.whyShort;
                if (!what.empty() && what.back() == '.') what.pop_back();
                if (referrers.size() > 1) what += " (and " + std::to_string(referrers.size() - 1) + " more of this kind)";
                std::string field = list[i].referrerKey.empty() ? list[i].field : list[i].referrerType + "." + list[i].field;
                add(list[i].id, record, form, type, field, list[i].referrerKey.empty() ? base.key : list[i].referrerKey, what, r.consequence);
            }
            i = j;
        }
    };
    uint64_t landUnknown = 0, landless = 0;
    std::unordered_map<uint32_t, int> landed;  // world -> WorldHasAnyLand
    for (size_t i = 0; i < refs.size(); ++i) {
        const Node& n = *refs[i].node;
        if (n.flags() & kFlagDeleted) continue;
        const std::string form = ed.FormKeyOf(n.formId()), type = SigText(n.sig());
        const bool persistent = (n.flags() & 0x400) != 0;
        if (!persistent && !raws[i].empty()) {
            report(&n, form, type, EdidOf(n), baseOf[i], raws[i]);
        }
        if (persistent && noReason && raws[i].empty()) {
            add("P-091", &n, form, type, "Record Header.flags", "", "persistent, and no reason was found in this plugin or its masters",
                "A persistent reference is loaded from game start and never unloaded; without a reason the flag only costs memory "
                "(a plugin that is not a master makes every reference persistent anyway).");
        }
        if (persistent && noLand) {
            const Placement pl = PlaceOf(doc, refs[i].path);
            if (pl.world == 0 || (pl.cell != Placement::Grid && pl.cell != Placement::PersistentCell)) continue;
            Bytes scratch;
            ParsedBody pb;
            float pos[3] = {0, 0, 0};
            if (SubsOf(n, &scratch, &pb))
                if (const SubView* d = FirstSub(pb, "DATA"); d && d->size >= 12) std::memcpy(pos, d->data, 12);
            auto grid = [](float v) {
                double g = std::floor(static_cast<double>(v) / 4096.0);
                if (!(g > -268435456.0)) g = -268435456.0;
                if (!(g < 268435456.0)) g = 268435456.0;
                return static_cast<int32_t>(g);
            };
            const int32_t gx = grid(pos[0]), gy = grid(pos[1]);
            uint32_t landWorld = 0;
            const int has = ed.GridLand(pl.world, gx, gy, &landWorld);
            if (has < 0) {
                ++landUnknown;
                continue;
            }
            if (has == 0) {
                // A world with no land at all (the parent's, for a world that uses it) is built of statics: skipped.
                auto known = landed.find(landWorld);
                if (known == landed.end()) known = landed.emplace(landWorld, WorldHasAnyLand(ed, landWorld)).first;
                if (known->second != 1) {
                    ++landless;
                    continue;
                }
                auto nameOf = [&](uint32_t w) {
                    Editor::Located l;
                    std::string e;
                    if (ed.Locate(w, &l) == 1) e = EdidOf(*l.doc->At(l.path));
                    return e.empty() ? ed.FormKeyOf(w) : e;
                };
                const std::string world = nameOf(pl.world);
                std::string what = "persistent at (" + std::to_string(gx) + ", " + std::to_string(gy) + ") of " + world +
                                   ", where no cell has land" + (landWorld != pl.world ? " (" + world + " uses the land of " + nameOf(landWorld) + ")" : "");
                add("P-090", &n, form, type, "DATA.position", "(" + std::to_string(gx) + ", " + std::to_string(gy) + ")", what,
                    "The reference lies outside the known area of its world: nothing there is drawn under it, and the player cannot "
                    "normally reach it. Usually a reference moved there by mistake.");
            }
        }
    }
    if (landless)
        skipped->push_back("persistence: " + std::to_string(landless) +
                           " persistent exterior reference(s) in worlds with no land at all: not judged for land (P-090)");
    if (landUnknown) skipped->push_back("persistence: " + std::to_string(landUnknown) + " persistent exterior reference(s) not judged for land: the masters' files were not read");
    if (baseUnknown) skipped->push_back("persistence: " + std::to_string(baseUnknown) + " reference(s) whose base object is in a master that was not read: base rules not judged");

    // The plugin's links to masters' references it does not override: temporary as the plugin sees them.
    if (anyReason && !masterLinks.empty()) {
        std::map<uint32_t, std::vector<Raw>> byTarget;
        for (auto& l : masterLinks) byTarget[l.value].push_back(std::move(l.raw));
        uint64_t unknown = 0;
        for (auto& [v, list] : byTarget) {
            Editor::Located l;
            const int f = ed.Locate(v, &l);
            if (f < 0) {
                ++unknown;
                continue;
            }
            if (f != 1 || l.own) continue;
            const Node& n = *l.doc->At(l.path);
            if (!IsPlacedReferenceType(SigText(n.sig())) || (n.flags() & (0x400 | kFlagDeleted))) continue;
            BaseFacts none;
            report(nullptr, ed.FormKeyOf(v), SigText(n.sig()), EdidOf(n), none, list);
        }
        if (unknown) skipped->push_back("persistence: " + std::to_string(unknown) + " FormID(s) into masters that were not read: not judged");
    }
}

}  // namespace skqe::edit
