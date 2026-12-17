// ESMification: the rules and the analysis (esmify.h). The verifier is in esmify_verify.cpp.
#include "edit/esmify.h"

#include <algorithm>
#include <atomic>
#include <climits>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <mutex>
#include <thread>
#include <tuple>

#include "asset_facts.h"
#include "edit/check.h"
#include "edit/document.h"
#include "edit/eslify.h"
#include "edit/eslify_files.h"
#include "plugin.h"
#include "record_diff.h"

namespace fs = std::filesystem;

namespace skqe::edit {

namespace {

std::string LowerOf(std::string s) {
    for (char& c : s) c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
    return s;
}

bool EndsWithText(const std::string& s, const char* e) {
    const size_t n = std::strlen(e);
    return s.size() >= n && s.compare(s.size() - n, n, e) == 0;
}

bool IsPluginName(const std::string& lower) { return EndsWithText(lower, ".esp") || EndsWithText(lower, ".esm") || EndsWithText(lower, ".esl"); }

uint32_t Le32(const uint8_t* p) { return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24; }

std::string Hex6(uint32_t v) {
    char b[8];
    snprintf(b, sizeof b, "%06X", v & 0xFFFFFF);
    return b;
}

// Runs fn(i) for 0..n-1 on several threads.
void Parallel(size_t n, const std::function<void(size_t)>& fn) {
    std::atomic<size_t> next{0};
    auto work = [&] {
        for (size_t i; (i = next++) < n;) fn(i);
    };
    const size_t threads = std::min<size_t>(n, std::max(1u, std::min(16u, std::thread::hardware_concurrency())));
    std::vector<std::thread> pool;
    for (size_t t = 1; t < threads; ++t) pool.emplace_back(work);
    work();
    for (auto& t : pool) t.join();
}

// A record's subrecords; false when it will not read.
struct Subs {
    Bytes scratch;
    ParsedBody body;
    bool Read(const Node& n) {
        const uint8_t* b;
        size_t size;
        if (!Document::PlainBody(n, &scratch, &b, &size)) return false;
        body = ParseBody(b, size);
        return true;
    }
    const SubView* First(const char* sig) const {
        for (const SubView& s : body.subs)
            if (std::memcmp(s.sig.data(), sig, 4) == 0) return &s;
        return nullptr;
    }
    uint32_t U32(const char* sig, size_t at = 0) const {
        const SubView* s = First(sig);
        return s && s->size >= at + 4 ? Le32(s->data + at) : 0;
    }
};

// Every record of one top-level type.
void EachOfType(const Document& d, const char* type, const std::function<void(const Node&, const Subs&)>& fn) {
    for (const auto& g : d.root().children) {
        if (!g->isGroup || g->groupType() != 0 || std::memcmp(g->header.data() + 8, type, 4) != 0) continue;
        for (const auto& r : g->children) {
            Subs s;
            if (!r->isGroup && s.Read(*r)) fn(*r, s);
        }
    }
}

enum class CellPlace { None, Interior, Grid, Persistent };

// A record of the plugin with the place it sits in.
struct Spot {
    const Node* node = nullptr;
    std::string type;
    uint32_t world = 0, cell = 0;  // as stored; 0: none
    CellPlace place = CellPlace::None;
    uint32_t group = 0;                // the type of the group it sits in
    uint32_t block = 0, subBlock = 0;  // a grid cell's group labels
};

struct Walked {
    std::vector<Spot> placed, landNav, cells;
    std::vector<std::pair<std::string, uint32_t>> refused;  // why, the cell or world
};

CellPlace PlaceIn(uint32_t groupType) {
    return groupType == 3 ? CellPlace::Interior : groupType == 5 ? CellPlace::Grid : groupType == 1 ? CellPlace::Persistent : CellPlace::None;
}

// The child groups of a cell as the game's cell load reads them: an 8 is stepped over, then every 9 in a row is read.
bool CellGroupsRead(const Node& kids, std::string* why) {
    const auto& c = kids.children;
    for (const auto& k : c) {
        if (!k->isGroup) {
            *why = "holds a record outside its persistent and temporary groups";
            return false;
        }
        if (k->groupType() == 10 && !k->children.empty()) {
            *why = "has a Visible When Distant group, which a master's cell load does not read";
            return false;
        }
    }
    size_t i = 0;
    if (i < c.size() && c[i]->groupType() == 8) ++i;
    while (i < c.size() && c[i]->groupType() == 9) ++i;
    for (; i < c.size(); ++i)
        if (c[i]->groupType() == 9) {
            *why = "has its child groups in an order in which the game does not reach the temporary ones";
            return false;
        }
    return true;
}

void WalkTree(const Node& group, const Spot& at, Walked* out) {
    const uint32_t gt = group.isGroup ? group.groupType() : 0;
    for (size_t i = 0; i < group.children.size(); ++i) {
        const Node& n = *group.children[i];
        Spot s = at;
        if (!n.isGroup) {
            s.node = &n;
            s.type = SigText(n.sig());
            s.group = gt;
            if (s.type == "CELL") {
                s.place = PlaceIn(gt);
                out->cells.push_back(s);
            } else if (IsPlacedReferenceType(s.type)) {
                out->placed.push_back(s);
            } else if (s.type == "LAND" || s.type == "NAVM") {
                out->landNav.push_back(s);
                if (at.place == CellPlace::Persistent) out->refused.push_back({"holds " + s.type + " " + Hex6(n.formId()) + ", but it is a world's persistent cell, where a master's is never read", at.cell});
            } else if (gt == 9) {
                out->refused.push_back({"holds a " + s.type + " (" + Hex6(n.formId()) + ") among its temporary references: the game stops reading the cell there", at.cell});
            }
            continue;
        }
        const uint32_t t = n.groupType();
        if (t == 1) {
            s.world = n.groupLabel();
            const Node* before = i ? group.children[i - 1].get() : nullptr;
            if (!before || before->isGroup || SigText(before->sig()) != "WRLD" || before->formId() != s.world)
                out->refused.push_back({"has children in the plugin but no world record before them: a master's cells are found through it", s.world});
        } else if (t == 4) {
            s.block = n.groupLabel();
        } else if (t == 5) {
            s.subBlock = n.groupLabel();
        } else if (t == 6) {
            s.cell = n.groupLabel();
            s.place = PlaceIn(gt);
            const Node* before = i ? group.children[i - 1].get() : nullptr;
            std::string why;
            if (!before || before->isGroup || before->formId() != s.cell || SigText(before->sig()) != "CELL") out->refused.push_back({"has children that do not follow the cell's own record", s.cell});
            else if (!CellGroupsRead(n, &why)) out->refused.push_back({why, s.cell});
        }
        WalkTree(n, s, out);
    }
}

// The copy of a record in another plugin.
struct Holder {
    int at = -1;  // place in the load order; -1: one of the plugin's masters that is not active
    std::string plugin;
    bool master = false, persistent = false, listed = false;
    std::string type;
};

// Which of the plugin's records the other active plugins and its masters hold, and what their ONAM lists.
struct Holders {
    std::unordered_map<uint32_t, std::vector<Holder>> of;
    // Grid cells of the plugin's worlds in the other plugins, as the game finds them: (world, x, y) -> the cell (its FormID as the plugin
    // stores it), in load order.
    struct GridCell {
        int at;  // place in the load order; -1: a master that is not active; kInactive: another plugin that is not (or no order is known)
        uint32_t cell;
        std::string plugin;
        bool master;
        std::string key;  // the cell as Owner.esm:XXXXXX
        bool direct;      // it sits where the world's persistent cell belongs, and is not marked persistent
    };
    static constexpr int kInactive = -2;
    std::map<std::tuple<uint32_t, int32_t, int32_t>, std::vector<GridCell>> grid;
    // The persistent cells other plugins have in the plugin's worlds, in load order.
    struct WorldCell {
        int at;  // place in the load order; -1: a master that is not active (every one of them when no order is known)
        uint32_t cell;
        std::string plugin;
    };
    std::map<uint32_t, std::vector<WorldCell>> worldCells;
    std::unordered_map<uint32_t, std::vector<int>> onamOnly;  // listed in ONAM by a plugin with no record for it
    std::vector<std::string> notRead;
};

// Another plugin's master indexes -> this plugin's (UINT32_MAX: it is none of its masters).
std::vector<uint32_t> IndexMap(const std::string& otherName, const std::vector<std::string>& otherMasters, const std::string& self,
                               const std::vector<std::string>& masters) {
    auto find = [&](const std::string& n) {
        const std::string low = LowerOf(n);
        for (size_t i = 0; i < masters.size(); ++i)
            if (LowerOf(masters[i]) == low) return static_cast<uint32_t>(i);
        return low == LowerOf(self) ? static_cast<uint32_t>(masters.size()) : UINT32_MAX;
    };
    std::vector<uint32_t> map;
    for (const auto& m : otherMasters) map.push_back(find(m));
    map.push_back(find(otherName));
    return map;
}

uint32_t Mapped(const std::vector<uint32_t>& map, uint32_t v) {
    const uint32_t to = map[std::min<size_t>(v >> 24, map.size() - 1)];
    return to == UINT32_MAX ? UINT32_MAX : to << 24 | (v & 0xFFFFFF);
}

bool MapsNothing(const std::vector<uint32_t>& map) {
    return std::all_of(map.begin(), map.end(), [](uint32_t v) { return v == UINT32_MAX; });
}

using HeaderMap = std::map<std::string, const EsmifyHeader*>;

HeaderMap ByName(const std::vector<EsmifyHeader>& headers) {
    HeaderMap m;
    for (const auto& h : headers) m[LowerOf(h.name)] = &h;
    return m;
}

// The grid cells of a plugin the game finds by their place: in a block and sub-block with the right labels (it enters no other), the first
// on each grid; a cell without grid data counts as 0, 0. A cell directly under its world that is not marked persistent is one of them: the
// game takes it for a grid cell.
void EachGridCell(const Plugin& p, const std::function<bool(uint32_t)>& wantsWorld, const std::function<void(const Record&, int32_t, int32_t, bool direct)>& fn) {
    struct Open {
        uint32_t type, label;
    };
    std::vector<Open> open;
    std::set<std::tuple<uint32_t, int32_t, int32_t>> seen;
    for (const FileNode& n : p.nodes()) {
        open.resize(std::min<size_t>(open.size(), static_cast<size_t>(n.depth)));
        if (n.isGroup) {
            const uint8_t* h = p.bytes() + n.offset;
            open.push_back({Le32(h + 12), Le32(h + 8)});
            continue;
        }
        const Record& r = p.records()[static_cast<size_t>(n.recordIndex)];
        if (r.type != "CELL" || (r.flags & 0x400) || open.empty()) continue;
        const bool direct = open.back().type == 1;
        if (!direct && (open.size() < 4 || open.back().type != 5 || open[open.size() - 2].type != 4 || open[open.size() - 3].type != 1)) continue;
        const uint32_t world = direct ? open.back().label : open[open.size() - 3].label;
        std::vector<Plugin::RawSub> subs;
        if (!wantsWorld(world) || !p.RawSubrecords(r, &subs)) continue;
        int32_t x = 0, y = 0;
        for (const auto& s : subs)
            if (s.sig == "XCLC" && s.bytes.size() >= 8) {
                x = static_cast<int32_t>(Le32(s.bytes.data()));
                y = static_cast<int32_t>(Le32(s.bytes.data() + 4));
                break;
            }
        auto label = [&](int shift) { return static_cast<uint32_t>(x >> shift) << 16 | (static_cast<uint32_t>(y >> shift) & 0xFFFF); };
        if ((direct || (open[open.size() - 2].label == label(5) && open.back().label == label(3))) && seen.emplace(world, x, y).second) fn(r, x, y, direct);
    }
}

void FindHolders(const Editor& ed, const EsmifyContext& ctx, const HeaderMap& headers, const std::set<uint32_t>& forms, const std::set<uint32_t>& gridWorlds,
                 const PatternCatalog& catalog, Holders* out) {
    const std::string self = ed.document().name();
    const auto& masters = ed.masters();
    // The active plugins, and the plugin's masters that are not active (all of them without a load order).
    std::vector<std::string> order = ctx.haveOrder ? ctx.oldOrder : std::vector<std::string>();
    const size_t active = order.size();
    for (const auto& m : masters)
        if (std::none_of(order.begin(), order.end(), [&](const std::string& n) { return LowerOf(n) == LowerOf(m); })) order.push_back(m);
    // And every other plugin, for its cells alone: it may be switched on.
    const size_t judged = order.size();
    if (!gridWorlds.empty()) {
        std::set<std::string> known{LowerOf(self)};
        for (const auto& n : order) known.insert(LowerOf(n));
        for (const auto& [low, h] : headers)
            if (h->readable && !known.count(low)) order.push_back(h->name);
    }
    std::mutex lock;
    Parallel(order.size(), [&](size_t i) {
        const auto it = headers.find(LowerOf(order[i]));
        if (it == headers.end() || LowerOf(order[i]) == LowerOf(self)) return;
        const EsmifyHeader& h = *it->second;
        const std::vector<uint32_t> map = IndexMap(h.name, h.masters, self, masters);
        if (h.readable && MapsNothing(map)) return;
        std::string why = h.why;
        const auto p = h.readable ? Plugin::Open(h.path, catalog, &why) : nullptr;
        if (!p) {
            std::lock_guard<std::mutex> g(lock);
            out->notRead.push_back(h.name + ": " + why);
            return;
        }
        const int at = i < active ? static_cast<int>(i) : i < judged ? -1 : Holders::kInactive;
        std::set<uint32_t> listed, held;
        for (uint32_t v : h.onam) listed.insert(Mapped(map, v));
        std::vector<std::pair<uint32_t, Holder>> mine;
        std::vector<std::pair<std::tuple<uint32_t, int32_t, int32_t>, Holders::GridCell>> cells;
        std::vector<std::pair<uint32_t, uint32_t>> persistentCells;  // world, cell
        for (const Record& r : p->records()) {
            if (r.type == "TES4" || at == Holders::kInactive) continue;
            const uint32_t v = Mapped(map, r.formId);
            if (r.type == "CELL" && r.parent && (r.flags & 0x400) && gridWorlds.count(Mapped(map, r.parent))) persistentCells.push_back({Mapped(map, r.parent), v});
            if (v == UINT32_MAX || !forms.count(v)) continue;
            held.insert(v);
            mine.push_back({v, {at, h.name, h.master, (r.flags & 0x400) != 0, listed.count(v) != 0, r.type}});
        }
        // (a deleted cell too: the game finds it by its place all the same)
        EachGridCell(*p, [&](uint32_t world) { return gridWorlds.count(Mapped(map, world)) != 0; },
                     [&](const Record& r, int32_t x, int32_t y, bool direct) { cells.push_back({std::make_tuple(Mapped(map, r.parent), x, y), {at, Mapped(map, r.formId), h.name, h.master, p->FormKey(r.formId), direct}}); });
        std::lock_guard<std::mutex> g(lock);
        for (auto& [v, x] : mine) out->of[v].push_back(std::move(x));
        for (auto& [place, cell] : cells) out->grid[place].push_back(std::move(cell));
        for (const auto& [world, v] : persistentCells) out->worldCells[world].push_back({at, v, h.name});
        for (uint32_t v : listed)
            if (at >= 0 && v != UINT32_MAX && forms.count(v) && !held.count(v)) out->onamOnly[v].push_back(static_cast<int>(i));
    });
    for (auto& [v, list] : out->of) std::stable_sort(list.begin(), list.end(), [](const Holder& a, const Holder& b) { return a.at != b.at ? a.at < b.at : a.plugin < b.plugin; });
    for (auto& [v, list] : out->onamOnly) std::sort(list.begin(), list.end());
    for (auto& [place, list] : out->grid) std::sort(list.begin(), list.end(), [](const auto& a, const auto& b) { return a.at != b.at ? a.at < b.at : a.plugin < b.plugin; });
    for (auto& [world, list] : out->worldCells) std::stable_sort(list.begin(), list.end(), [](const auto& a, const auto& b) { return a.at != b.at ? a.at < b.at : a.plugin < b.plugin; });
    std::sort(out->notRead.begin(), out->notRead.end());
}

// The copy the game uses, of holders in load order (an index into them).
size_t WinnerOf(const std::vector<Holder>& h) {
    const std::string& t = h.front().type;
    const bool placed = IsPlacedReferenceType(t);
    if (!placed && t != "NAVM" && t != "LAND") return h.size() - 1;
    // Read at start, in order: every copy of a plain plugin, a master's persistent ones.
    size_t win = SIZE_MAX;
    for (size_t i = 0; i < h.size(); ++i)
        if (!h[i].master || (placed && h[i].persistent)) win = i;
    if (win != SIZE_MAX) return win;
    // Else made when the cell loads: the last master whose ONAM lists it, or the first copy.
    for (size_t i = h.size(); i-- > 0;)
        if (h[i].listed) return i;
    return 0;
}

}  // namespace

// ---- headers and load order -------------------------------------------------------------------------------------------

bool ReadEsmifyHeader(const std::wstring& path, EsmifyHeader* out) {
    out->path = path;
    out->name = skqe::platform::ToUtf8(fs::path(path).filename().wstring());
    const std::string low = LowerOf(out->name);
    out->master = EndsWithText(low, ".esm") || EndsWithText(low, ".esl");
    auto fail = [&](const std::string& why) {
        out->why = why;
        return false;
    };
    skqe::platform::InputFile in;
    std::string error;
    if (!in.Open(skqe::platform::ResolveCase(LongPathOf(fs::path(path))), &error)) {
        // "error N": the system's number (a file that another program holds open is the usual one).
        const size_t digits = error.find_first_of("0123456789");
        const uint32_t code = digits == std::string::npos ? 0 : static_cast<uint32_t>(strtoul(error.c_str() + digits, nullptr, 10));
        return fail("it cannot be opened: " + (code ? skqe::platform::ErrorText(code) : std::string()) + " (" + error + ")");
    }
    auto readAll = [&](uint8_t* to, size_t n) {
        size_t done = 0, got = 0;
        while (done < n && in.Read(to + done, n - done, &got) && got > 0) done += got;
        return done == n;
    };
    uint8_t head[kHeaderSize];
    if (!readAll(head, sizeof head)) return fail("it is empty or cut short");
    if (std::memcmp(head, "TES4", 4) != 0) return fail("it does not start with a TES4 header record");
    const uint32_t size = Le32(head + 4);
    if (size > (64u << 20)) return fail("its header record is too large");
    Bytes body(size);
    if (!readAll(body.data(), size)) return fail("its header record is cut short");
    out->flags = Le32(head + 8);
    out->master = out->master || (out->flags & 1) != 0;
    for (const SubView& s : ParseBody(body.data(), body.size()).subs) {
        if (std::memcmp(s.sig.data(), "MAST", 4) == 0) out->masters.push_back(TextToUtf8(s.data, strnlen(reinterpret_cast<const char*>(s.data), s.size)));
        if (std::memcmp(s.sig.data(), "ONAM", 4) == 0)
            for (size_t k = 0; k + 4 <= s.size; k += 4) out->onam.push_back(Le32(s.data + k));
    }
    out->readable = true;
    return true;
}

std::vector<EsmifyHeader> EsmifyHeaders(const std::vector<std::wstring>& overlays, const std::wstring& data) {
    std::map<std::string, fs::path> files;
    std::vector<std::wstring> dirs = overlays;
    dirs.push_back(data);
    for (const auto& d : dirs) {
        std::error_code ec;
        for (fs::directory_iterator it(LongPathOf(fs::path(d)), ec), end; !ec && it != end; it.increment(ec)) {
            const std::string low = LowerOf(skqe::platform::ToUtf8(it->path().filename().wstring()));
            std::error_code e2;
            if (IsPluginName(low) && it->is_regular_file(e2)) files.emplace(low, fs::path(d) / it->path().filename());
        }
    }
    std::vector<fs::path> list;
    for (const auto& f : files) list.push_back(f.second);
    std::vector<EsmifyHeader> out(list.size());
    Parallel(list.size(), [&](size_t i) { ReadEsmifyHeader(list[i].wstring(), &out[i]); });
    return out;
}

std::vector<std::string> EsmifyGameOrder(const std::vector<std::string>& order, const std::map<std::string, int>& rank,
                                         const std::map<std::string, const EsmifyHeader*>& headers, const std::set<std::string>& alsoMasters) {
    auto header = [&](const std::string& n) -> const EsmifyHeader* {
        const auto it = headers.find(LowerOf(n));
        return it == headers.end() ? nullptr : it->second;
    };
    auto isMaster = [&](const std::string& n) {
        const EsmifyHeader* h = header(n);
        return alsoMasters.count(LowerOf(n)) != 0 || (h && h->master);
    };
    auto rankOf = [&](const std::string& n) {
        const auto it = rank.find(LowerOf(n));
        return it == rank.end() ? -1 : it->second;
    };
    std::vector<std::string> out, plain;
    for (const auto& n : order) (isMaster(n) ? out : plain).push_back(n);
    // Base masters and Creation Club first (rank -1), the rest in plugins.txt's order.
    for (auto* part : {&out, &plain}) std::stable_sort(part->begin(), part->end(), [&](const std::string& a, const std::string& b) { return rankOf(a) < rankOf(b); });
    out.insert(out.end(), plain.begin(), plain.end());
    // Each master's masters go before it. Plugins that are masters of each other never settle: the bound stops them.
    size_t steps = 0;
    const size_t bound = out.size() * 64 + 64;
    for (size_t i = 0; i < out.size();) {
        bool moved = false;
        const EsmifyHeader* h = steps < bound && isMaster(out[i]) ? header(out[i]) : nullptr;
        if (h) {
            const std::string at = LowerOf(out[i]);
            for (const auto& m : h->masters) {
                const std::string low = LowerOf(m);
                if (low == at) continue;
                for (size_t j = i; j < out.size(); ++j) {
                    if (LowerOf(out[j]) != low) continue;
                    if (j > i) {
                        std::rotate(out.begin() + static_cast<ptrdiff_t>(i), out.begin() + static_cast<ptrdiff_t>(j), out.begin() + static_cast<ptrdiff_t>(j) + 1);
                        moved = true;
                        ++steps;
                    }
                    break;
                }
            }
        }
        if (!moved) ++i;
    }
    return out;
}

bool EsmifyAnalysis::Refused() const { return Count("refuse") != 0; }

size_t EsmifyAnalysis::Count(const std::string& action) const {
    return static_cast<size_t>(std::count_if(items.begin(), items.end(), [&](const EsmifyItem& i) { return i.action == action; }));
}

// ---- the analysis -------------------------------------------------------------------------------------------------------

namespace {

struct Analysis {
    Editor& ed;
    const EsmifyContext& ctx;
    EsmifyAnalysis& out;
    const Document& doc;
    const PatternCatalog& catalog;
    const std::vector<std::string> masters;
    const uint32_t own;
    const std::string self, selfLow;
    const HeaderMap headers;
    Walked w;
    // Lower-case plugin name -> its place in the load order after the run; the two differ when the plugin's own place is not known
    // (EsmifyContext::earlyOrder).
    std::map<std::string, int> newPlace, earlyPlace;
    enum class When { Before, After, Either };
    std::unordered_map<uint32_t, const Spot*> refs;
    Holders holders;
    struct Reason {
        std::string rule, text;
        bool fromOthers;
    };
    std::map<uint32_t, Reason> why;  // a reference to make persistent
    std::set<uint32_t> made;

    Analysis(Editor& e, const EsmifyContext& c, EsmifyAnalysis& o)
        : ed(e), ctx(c), out(o), doc(e.document()), catalog(*e.editData().catalog), masters(e.masters()), own(static_cast<uint32_t>(masters.size())),
          self(doc.name()), selfLow(LowerOf(self)), headers(ByName(c.headers)) {}

    void Add(const std::string& rule, const char* action, const std::string& form, const std::string& type, const std::string& edid, const std::string& what,
             const char* code = "", bool fromOthers = false) {
        out.items.push_back({rule, action, code, form, type, edid, what, fromOthers});
    }
    std::string Key(uint32_t id) { return id ? ed.FormKeyOf(id) : std::string(); }
    static std::string Edid(const Node& n) { return Editor::EditorIdOfRecord(n); }
    static bool Temporary(const Spot& s) { return !(s.node->flags() & 0x400); }
    static bool Deleted(const Spot& s) { return (s.node->flags() & kFlagDeleted) != 0; }
    // The first reason is the one told; one of the plugin's own (or its masters') counts over another plugin's.
    void Want(uint32_t id, const char* rule, const std::string& text, bool fromOthers = false) {
        const auto [it, fresh] = why.emplace(id, Reason{rule, text, fromOthers});
        if (!fresh && it->second.fromOthers && !fromOthers) it->second = {rule, text, false};
    }
    bool MineOrMasters(const std::string& plugin) const {
        const std::string low = LowerOf(plugin);
        return low == selfLow || std::any_of(masters.begin(), masters.end(), [&](const std::string& m) { return LowerOf(m) == low; });
    }

    // Does an active plugin load before or after this one, once this one is a master?
    When Loads(const std::string& plugin) const {
        auto after = [&](const std::map<std::string, int>& place) {
            const auto it = place.find(LowerOf(plugin)), me = place.find(selfLow);
            return it != place.end() && me != place.end() && it->second > me->second;
        };
        const bool late = after(newPlace), early = after(earlyPlace);
        return late && early ? When::After : late || early ? When::Either : When::Before;
    }
    std::string PlaceUnknown(const std::string& plugin) const {
        return self + " is not active and has no line in plugins.txt, so whether it will load before or after " + plugin + " is not known";
    }

    void Masters() {
        if (ed.version() > 0 && ed.version() < 1.0f) Add("E-23", "refuse", "", "TES4", "", "the plugin is in the older (Legendary Edition) format: convert it first", "le_format");
        for (const auto& m : masters) {
            const auto it = headers.find(LowerOf(m));
            if (it == headers.end()) Add("E-23", "refuse", "", "TES4", "", m + " is a master of the plugin and is not in the data folder", "missing_master");
            else if (!it->second->readable) Add("E-23", "refuse", "", "TES4", "", m + " is a master of the plugin and does not read: " + it->second->why, "missing_master");
            else if (!it->second->master)
                Add("E-20", "refuse", "", "TES4", "", m + " is a master of the plugin and has no ESM flag: the game would load it early because of this plugin, and would ignore this plugin's changes to its "
                                                          "references. Convert it first (--with-masters does the chain in order)", "plain_master");
        }
    }

    void Structure() {
        size_t duplicates = 0, badIndex = 0;
        std::string firstDuplicate, firstBad;
        for (const auto& [id, paths] : doc.Index()) {
            for (const Path& p : paths) {
                Bytes scratch;
                const uint8_t* body;
                size_t size;
                if (!Document::PlainBody(*doc.At(p), &scratch, &body, &size)) Add("E-23", "refuse", Key(id), SigText(doc.At(p)->sig()), "", "does not read (damaged compressed data)", "damaged_record");
            }
            if (paths.size() > 1 && ++duplicates == 1) firstDuplicate = Key(id);
            if (id >> 24 > own && ++badIndex == 1) firstBad = Hex6(id >> 24).substr(4) + Hex6(id);
        }
        if (duplicates) Add("E-23", "refuse", firstDuplicate, "", "", std::to_string(duplicates) + " record(s) are in the plugin twice", "duplicate_record");
        if (badIndex) Add("E-23", out.wasMaster ? "report" : "refuse", "", "", "", std::to_string(badIndex) + " record(s) name a master past the end of the master list (first " + firstBad + ")", "bad_master_index");
        for (const auto& [text, at] : w.refused) Add("E-22", "refuse", Key(at), "", "", text, "cell_group");
        for (const Spot& s : w.placed)
            if (s.place == CellPlace::None) Add("E-22", "refuse", Key(s.node->formId()), s.type, "", "is a placed reference outside any cell", "cell_group");
        std::map<std::tuple<uint32_t, int32_t, int32_t>, uint32_t> first;
        for (const Spot& c : w.cells) {
            const uint32_t id = c.node->formId();
            auto unreachable = [&](const std::string& text) { Add("E-21", "refuse", Key(id), "CELL", Edid(*c.node), text, "cell_unreachable"); };
            const bool marked = !Temporary(c);
            if (c.place == CellPlace::Persistent && !marked) unreachable("sits where its world's persistent cell belongs but is not marked persistent: the game would take it for the cell at 0, 0");
            if (c.place != CellPlace::Grid) continue;
            if (marked) {
                unreachable("is a grid cell marked persistent: the game never finds it in a master");
                continue;
            }
            Subs s;
            if (!s.Read(*c.node)) continue;  // refused above
            const int32_t x = static_cast<int32_t>(s.U32("XCLC", 0)), y = static_cast<int32_t>(s.U32("XCLC", 4));
            const std::string grid = std::to_string(x) + ", " + std::to_string(y);
            auto label = [&](int shift) { return static_cast<uint32_t>(x >> shift) << 16 | (static_cast<uint32_t>(y >> shift) & 0xFFFF); };
            if (c.block != label(5) || c.subBlock != label(3)) {
                unreachable("is at grid " + grid + " but sits in another block of the world's groups: the game does not find it in a master");
                continue;
            }
            const auto [it, fresh] = first.emplace(std::make_tuple(c.world, x, y), id);
            if (!fresh) unreachable("is at grid " + grid + " like " + Key(it->second) + ": in a master the game only finds the first");
            // Another master's cell there: the game makes one cell for the grid and reads the children of the plugins that name that cell.
            const auto other = holders.grid.find(std::make_tuple(c.world, x, y));
            if (other == holders.grid.end()) continue;
            // The game makes one cell for a grid, loads every active plugin's record for it in load order, plain plugins too, and the cell ends up
            // with the last one's FormID. Only master-flagged plugins whose cell has that FormID then get their temporary references read.
            auto isActive = [&](const Holders::GridCell& g) { return g.at >= 0; };
            // The cell that stays, when a plugin that loads after this one has the last and it is another than this one's.
            auto beatenIn = [&](const std::map<std::string, int>& place) {
                const auto me = place.find(selfLow);
                const Holders::GridCell* last = nullptr;
                int lastAt = me == place.end() ? INT_MAX : me->second;
                for (const auto& g : other->second) {
                    const auto at = isActive(g) ? place.find(LowerOf(g.plugin)) : place.end();
                    if (at != place.end() && at->second > lastAt) last = &g, lastAt = at->second;
                }
                return last && last->cell != id ? last : nullptr;
            };
            const Holders::GridCell *ofMaster = nullptr, *another = nullptr, *inactive = nullptr;
            for (const auto& g : other->second) {
                if (g.cell == id) continue;
                if (MineOrMasters(g.plugin)) ofMaster = ofMaster ? ofMaster : &g;
                else if (!isActive(g)) inactive = inactive ? inactive : &g;
                else if (!another || (g.master && !another->master)) another = &g;  // (a master's is the one that loses something)
            }
            const Holders::GridCell *beaten = beatenIn(newPlace), *perhaps = beatenIn(earlyPlace);
            auto begin = [&](const Holders::GridCell& g) { return "is at grid " + grid + ", where " + g.plugin + " has another cell (" + g.key + ")" + (g.direct ? ", stored as the world's persistent cell but not marked persistent, so the game takes it for a grid cell" : ""); };
            auto tell = [&](const std::string& text, bool others = false) { Add("E-21", "report", Key(id), "CELL", Edid(*c.node), text, "", others); };
            const std::string one = ". The game makes one cell for a grid and reads a master's temporary references only for the cell of the plugin that loads last there";
            if (beaten && out.wasMaster) {
                // An affair of two plugins, and as it is already: a run on this one makes it neither better nor worse.
                tell(begin(*beaten) + one + ". " + beaten->plugin + " loads after " + self + ", whose references there are lost; esmify does not repair that", true);
            } else if (beaten) {
                unreachable(begin(*beaten) + one + ". " + beaten->plugin + " loads after " + self + ", whose references there would be lost");
            } else if (ofMaster) {
                unreachable(begin(*ofMaster) + one + ", here " + self + "'s: the references lost are those of its master " + ofMaster->plugin + ". Put this plugin's references into that cell instead");
            } else if (perhaps) {
                tell(begin(*perhaps) + one + ". " + PlaceUnknown(perhaps->plugin) + ": the one of the two that loads first loses its references there");
            } else if (another && another->master) {
                tell(begin(*another) + one + ", here " + self + "'s: those in " + another->plugin + "'s cell are lost" + (ctx.assumed ? " once " + self + " is switched on, with the flag or without" : ", as they are today"));
            } else if (another) {
                tell(begin(*another) + one + ", here " + self + "'s. " + another->plugin + " is a plain plugin: its own references are made when the game starts, and the flag changes nothing for them");
            } else if (inactive) {
                const auto h = headers.find(LowerOf(inactive->plugin));
                const bool later = !inactive->master || (h != headers.end() && std::any_of(h->second->masters.begin(), h->second->masters.end(), [&](const std::string& m) { return LowerOf(m) == selfLow; }));
                tell(begin(*inactive) + (ctx.haveOrder ? ". It is not active; if it is switched on, " : ". No load order is known; if both are active, ") +
                     (later ? "it loads after " + self + ", whose references there are then lost" : "the one of the two that loads first loses its references there"));
            }
        }
        // An override that puts a master's cell on another grid.
        std::unordered_map<uint32_t, std::tuple<uint32_t, int32_t, int32_t>> at;
        for (const auto& [place, id] : first) at.emplace(id, place);
        for (const auto& [place, list] : holders.grid)
            for (const auto& cell : list) {
                const uint32_t theirs = cell.cell;
                const std::string& plugin = cell.plugin;
                if (!cell.master) continue;
                const auto mine = at.find(theirs);
                if (mine == at.end() || mine->second == place) continue;
                Add("E-21", "report", Key(theirs), "CELL", "", "is at grid " + std::to_string(std::get<1>(mine->second)) + ", " + std::to_string(std::get<2>(mine->second)) + " here and at " +
                                                                   std::to_string(std::get<1>(place)) + ", " + std::to_string(std::get<2>(place)) + " in " + plugin + ": in a master the game may use either place");
                at.erase(mine);
        }
    }

    std::string LinkText(const PersistenceLink& l) const {
        if (l.referrer.empty()) return "its own " + l.field + " asks for it (" + l.id + ")";
        return l.referrerType + " " + l.referrer + (l.referrerEdid.empty() ? "" : " " + l.referrerEdid) + (LowerOf(l.referrerPlugin) == selfLow ? "" : ", in " + l.referrerPlugin + ",") + " names it in " +
               l.field + " (" + l.id + ")";
    }

    // E-01, E-02, E-31 and --persist: what names the plugin's references and exterior cells.
    void Links() {
        std::vector<uint32_t> targets;
        for (const Spot& s : w.placed) {
            refs[s.node->formId()] = &s;
            if (!Temporary(s)) continue;
            if (!Deleted(s)) targets.push_back(s.node->formId());
            else if (s.group == 8 || s.place == CellPlace::Persistent) Want(s.node->formId(), "E-01", "it is stored with the persistent references");
        }
        std::map<uint32_t, const Node*> cells;
        for (const Spot& c : w.cells) {
            if (c.place != CellPlace::Grid) continue;
            const uint32_t id = c.node->formId();
            const auto h = holders.of.find(id);
            // A plain plugin that holds the cell keeps it in memory from the start.
            if (h != holders.of.end() && std::any_of(h->second.begin(), h->second.end(), [](const Holder& x) { return !x.master && x.at >= 0; })) continue;
            cells[id] = c.node;
            targets.push_back(id);
        }
        // Every plugin that can name one of them: it has the owner as a master. (A master's reference that this plugin changes is there
        // from the start today, for whoever names it.) The plugin's own masters are searched anyway.
        std::set<std::string> owners;
        for (uint32_t id : targets) owners.insert(id >> 24 < own ? LowerOf(masters[id >> 24]) : selfLow);
        std::vector<std::wstring> others;
        for (const auto& h : ctx.headers) {
            if (MineOrMasters(h.name)) continue;
            if (!h.readable) Unread(h.name + ": " + h.why);
            else if (std::any_of(h.masters.begin(), h.masters.end(), [&](const std::string& m) { return owners.count(LowerOf(m)) != 0; })) others.push_back(h.path);
        }
        PersistenceBatch batch;
        PersistenceReasonsOfMany(ed, targets, others, &batch);
        for (const auto& n : batch.notRead) Unread(n);
        const std::string cellText = "is an exterior cell, and in a master it does not exist until it loads: ";
        for (uint32_t id : targets) {
            const auto b = batch.reasons.find(id);
            if (b == batch.reasons.end()) continue;
            const auto& links = b->second;
            if (const auto c = cells.find(id); c != cells.end()) {
                for (const auto& l : links) Add("E-31", "report", Key(id), "CELL", Edid(*c->second), cellText + LinkText(l));
                continue;
            }
            // A link of the plugin's own, or of a master's, is the one to name.
            const auto inside = std::find_if(links.begin(), links.end(), [&](const PersistenceLink& l) { return l.referrer.empty() || MineOrMasters(l.referrerPlugin); });
            Want(id, "E-01", LinkText(inside != links.end() ? *inside : links.front()) + (links.size() > 1 ? " and " + std::to_string(links.size() - 1) + " more" : ""), inside == links.end());
        }
        for (const auto& l : ctx.literals) {
            uint32_t index = own;
            for (uint32_t k = 0; k < own; ++k)
                if (LowerOf(masters[k]) == l.owner) index = k;
            if (index == own && l.owner != selfLow) continue;
            const uint32_t id = index << 24 | (l.objectId & 0xFFFFFF);
            const auto it = refs.find(id);
            if (it != refs.end() && Temporary(*it->second) && !Deleted(*it->second)) Want(id, "E-02", l.where + " names it", true);
            if (cells.count(id)) Add("E-31", "report", Key(id), "CELL", "", cellText + l.where + " names it");
        }
        for (uint32_t id : ctx.persist) {
            const auto it = refs.find(id);
            if (it == refs.end()) Add("E-33", "refuse", Key(id), "", "", "--persist names it, and it is no placed reference in the plugin", "bad_persist");
            else if (Temporary(*it->second)) Want(id, "E-33", "--persist asks for it");
        }
    }

    // A plugin (or records of one) that does not read may name a reference that has to become persistent: nobody can tell.
    std::set<std::string> unread;
    void Unread(const std::string& what) {
        if (!unread.insert(LowerOf(what.substr(0, what.find(": ")))).second) return;
        const bool notItsFault = ctx.checkOnly && out.wasMaster && LowerOf(what.substr(0, what.find(": "))) != selfLow;
        if (ctx.allowUnread || notItsFault) Add("E-32", "report", "", "", "", "not read, so what it needs from the plugin is not known: " + what);
        else Add("E-32", "refuse", "", "", "", what + ". What it needs from the plugin is not known, and a reference it finds by FormID would be lost. Close the program that holds it, or repair or remove it; --allow-unreadable goes on without it", "unreadable_plugin");
    }

    // A world has one persistent cell in the game: the first that is read. Any other plugin's is thrown away with every persistent
    // reference in it, in plain plugins and masters alike.
    void PersistentCells() {
        std::map<uint32_t, std::vector<uint32_t>> mine;  // world -> the plugin's persistent cells there
        for (const Spot& c : w.cells)
            if (c.place == CellPlace::Persistent && !Temporary(c)) mine[c.world].push_back(c.node->formId());
        const std::set<uint32_t> moved(out.place.begin(), out.place.end());
        std::set<uint32_t> needs;  // worlds in which this run puts references into the persistent cell
        for (const Spot& s : w.placed)
            if (s.world && (made.count(s.node->formId()) || moved.count(s.node->formId()))) needs.insert(s.world);
        std::set<uint32_t> worlds = needs;
        for (const auto& [world, cells] : mine) worlds.insert(world);
        const std::string rule = "the game keeps one persistent cell for a world, the first it reads, and drops any other with the references in it";
        for (const uint32_t world : worlds) {
            const auto m = mine.find(world);
            auto refuse = [&](const std::string& text) { Add("E-21", "refuse", Key(world), "WRLD", "", text, "persistent_cell"); };
            if (m != mine.end() && m->second.size() > 1) {
                refuse("has " + std::to_string(m->second.size()) + " persistent cells in the plugin: " + rule);
                continue;
            }
            const auto o = holders.worldCells.find(world);
            if (o == holders.worldCells.end()) continue;
            // In the order the game reads them; a master that is not active is not read, and comes last here. Without a load order the
            // plugin's master list stands for it.
            auto placeOf = [&](const std::string& plugin) {
                const std::string low = LowerOf(plugin);
                if (ctx.haveOrder) {
                    const auto it = newPlace.find(low);
                    return it == newPlace.end() ? INT_MAX : it->second;
                }
                return static_cast<int>(std::find_if(masters.begin(), masters.end(), [&](const std::string& n) { return LowerOf(n) == low; }) - masters.begin());
            };
            std::vector<const Holders::WorldCell*> list;
            for (const auto& c : o->second) list.push_back(&c);
            std::stable_sort(list.begin(), list.end(), [&](const auto* a, const auto* b) { return placeOf(a->plugin) < placeOf(b->plugin); });
            auto isRead = [&](const Holders::WorldCell& c) { return placeOf(c.plugin) != INT_MAX; };
            // The first among the plugin's masters, and whether they agree.
            const Holders::WorldCell* first = nullptr;
            bool agree = true;
            for (const auto* c : list) {
                if (!MineOrMasters(c->plugin)) continue;
                if (!first) first = c;
                else if (c->cell != first->cell) agree = false;
            }
            const bool firstRead = first && isRead(*first);
            if (m != mine.end() && firstRead && first->cell != m->second.front()) {
                refuse("has the persistent cell " + Key(m->second.front()) + " here and " + first->plugin + "'s" + (first->cell == UINT32_MAX ? std::string() : " (" + Key(first->cell) + ")") + ", which is read first: " + rule +
                       ". The references of this one may be missing in the game already. Move them to the first one's cell (move-ref), then delete the emptied cell (delete-record)");
                continue;
            }
            if (m == mine.end() && !agree) {
                refuse("has different persistent cells in the plugin's masters, and references here have to go into one: " + rule);
                continue;
            }
            const uint32_t cell = m != mine.end() ? m->second.front() : first ? first->cell : 0;  // 0: the run would make one
            // Another plugin's cell that is read before this one's, which is read with the first of its masters that has it, or with the plugin.
            auto before = [&](const std::map<std::string, int>& place, const std::string& plugin) {
                const auto at = place.find(LowerOf(plugin)), me = place.find(selfLow), f = firstRead ? place.find(LowerOf(first->plugin)) : place.end();
                return at != place.end() && me != place.end() && at->second < me->second && (f == place.end() || at->second < f->second);
            };
            for (const auto* p : list) {
                const auto& c = *p;
                if (cell && c.cell == cell) continue;
                auto tell = [&](const std::string& text) { Add("E-21", "report", Key(world), "WRLD", "", text); };
                if (MineOrMasters(c.plugin)) {
                    tell("has another persistent cell in the plugin's master " + c.plugin + ", besides " + Key(cell) + ": " + rule + (isRead(c) ? "" : ". " + c.plugin + " is not active; once it is, its cell may be the first"));
                    break;
                }
                const bool late = before(newPlace, c.plugin), early = before(earlyPlace, c.plugin), filled = needs.count(world) != 0;
                if (!cell) refuse("has no persistent cell in the plugin or its masters, and " + c.plugin + " has one of its own: this run would have to make a second, and " + rule);
                else if (late && early && filled) refuse("has a persistent cell in " + c.plugin + ", which loads before the plugin's own: " + rule);
                else if ((late || early) && filled) tell("has another persistent cell in " + c.plugin + ", besides " + Key(cell) + ", and this run puts references into the latter. " + PlaceUnknown(c.plugin) + ", and " + rule);
                else tell("has another persistent cell in " + c.plugin + ", besides " + Key(cell) + ": " + rule);
                break;
            }
        }
    }

    // E-03: a temporary override (a deleted one too) of a reference some master holds persistent.
    void PersistentElsewhere() {
        for (const Spot& s : w.placed) {
            const uint32_t id = s.node->formId();
            if (id >> 24 >= own || !Temporary(s)) continue;
            const auto h = holders.of.find(id);
            if (h == holders.of.end()) continue;
            for (const Holder& x : h->second)
                if (x.master && x.persistent) {
                    Want(id, "E-03", "it is persistent in " + x.plugin + ", so a temporary change of it would be ignored", !MineOrMasters(x.plugin));
                    if (MineOrMasters(x.plugin)) break;
                }
        }
    }

    // E-06: unique actors no location list names.
    void UniqueActors() {
        std::set<uint32_t> listed;
        auto lists = [&](const Document& d, const std::vector<uint32_t>& map) {
            EachOfType(d, "LCTN", [&](const Node&, const Subs& s) {
                for (const SubView& v : s.body.subs)
                    if (std::memcmp(v.sig.data(), "LCUN", 4) == 0 || std::memcmp(v.sig.data(), "ACUN", 4) == 0)
                        for (size_t k = 0; k + 12 <= v.size; k += 12) listed.insert(Mapped(map, Le32(v.data + k + 4)));
            });
        };
        EachDocument(lists);
        std::unordered_map<uint32_t, bool> unique;
        for (const Spot& s : w.placed) {
            const uint32_t id = s.node->formId();
            if (s.type != "ACHR" || !Temporary(s) || Deleted(s) || why.count(id) || listed.count(id)) continue;
            Subs b;
            if (!b.Read(*s.node)) continue;
            const uint32_t base = b.U32("NAME");
            auto it = unique.find(base);
            if (it == unique.end()) {
                bool u = false;
                Editor::Located at;
                Subs n;
                if (base && ed.Locate(base, &at) == 1 && SigText(at.doc->At(at.path)->sig()) == "NPC_" && n.Read(*at.doc->At(at.path))) u = (n.U32("ACBS") & 0x20) != 0;
                it = unique.emplace(base, u).first;
            }
            if (it->second) Want(id, "E-06", "it is a unique actor that no location lists, so quests may not find it while its cell is not loaded");
        }
    }

    // The plugin and its masters, each with the map from its master indexes to the plugin's.
    void EachDocument(const std::function<void(const Document&, const std::vector<uint32_t>&)>& fn) {
        fn(doc, IndexMap(self, masters, self, masters));
        for (uint32_t k = 0; k < own; ++k)
            if (const Document* d = ed.MasterFile(k)) fn(*d, IndexMap(masters[k], MastersOfDocument(*d), self, masters));
    }

    void Scripted() {
        size_t count = 0;
        std::string first;
        for (const Spot& s : w.placed) {
            const uint32_t id = s.node->formId();
            if (id >> 24 < own || !Temporary(s) || Deleted(s) || why.count(id)) continue;
            Subs b;
            if (!b.Read(*s.node) || !b.First("VMAD")) continue;
            if (ctx.persistScripted) Want(id, "E-33", "it has a script (--persist-scripted)");
            else if (++count <= 5) first += (first.empty() ? "" : ", ") + Key(id);
        }
        if (count)
            Add("E-33", "report", "", "REFR", "", std::to_string(count) + " temporary reference(s) have scripts of their own (" + first + (count > 5 ? ", .." : "") +
                                                      "). Today those scripts start with the game; in a master they start when their cell first loads. --persist <forms> or --persist-scripted keeps them as today");
    }

    // A world's OFST as the game reads it: an entry for each cell of the grid from NAM0 to NAM9, row by row, the cell's place
    // in the file counted from the world's record. Right: it names every grid cell the plugin has in the world, and nothing else.
    bool OffsetsRight(const Node& world, const Subs& s) const {
        const SubView *low = s.First("NAM0"), *high = s.First("NAM9"), *table = s.First("OFST");
        if (!low || !high || !table || low->size < 8 || high->size < 8 || !world.span) return false;
        auto grid = [](const SubView* v, size_t at) {
            float f;
            std::memcpy(&f, v->data + at, 4);
            return std::abs(f) < 1e9f ? static_cast<int64_t>(std::floor(f)) >> 12 : INT64_MIN / 4;
        };
        const int64_t x0 = grid(low, 0), y0 = grid(low, 4), x1 = grid(high, 0), y1 = grid(high, 4);
        size_t cells = 0, entries = 0;
        for (const Spot& c : w.cells) {
            if (c.place != CellPlace::Grid || c.world != world.formId()) continue;
            Subs b;
            if (!b.Read(*c.node) || !c.node->span) return false;
            const int64_t x = static_cast<int32_t>(b.U32("XCLC", 0)), y = static_cast<int32_t>(b.U32("XCLC", 4));
            if (x < x0 || x > x1 || y < y0 || y > y1) return false;
            const uint64_t at = static_cast<uint64_t>((x1 - x0 + 1) * (y - y0) + (x - x0)) * 4;
            if (at + 4 > table->size || Le32(table->data + at) != static_cast<uint32_t>(c.node->span - world.span)) return false;
            ++cells;
        }
        for (size_t k = 0; k + 4 <= table->size; k += 4) entries += Le32(table->data + k) != 0;
        return cells == entries;
    }

    // The list of what becomes persistent or moves, in file order.
    void Fixes() {
        for (const Spot& s : w.placed) {
            const uint32_t id = s.node->formId();
            const bool placed = s.group == 8 && (s.place == CellPlace::Interior || s.place == CellPlace::Persistent);
            if (Temporary(s)) {
                const auto it = why.find(id);
                if (it == why.end()) continue;
                out.persist.push_back(id);
                Add(it->second.rule, "fix", Key(id), s.type, Edid(*s.node), "made persistent: " + it->second.text, "", it->second.fromOthers);
            } else if (!placed) {
                out.place.push_back(id);
                const bool grid = s.place == CellPlace::Grid;
                Add(grid ? "E-04" : "E-05", "fix", Key(id), s.type, Edid(*s.node),
                    grid ? "is persistent but stored in a grid cell, where the game does not read a master's: moved to the world's persistent cell"
                         : "is persistent but stored with the temporary references: moved to the persistent ones");
            }
        }
        made.insert(out.persist.begin(), out.persist.end());
        EachOfType(doc, "WRLD", [&](const Node& n, const Subs& s) {
            if (!s.First("OFST")) return;
            out.offsetWorlds.push_back(n.formId());
            if (out.wasMaster && OffsetsRight(n, s)) {
                Add("E-07", "note", Key(n.formId()), "WRLD", Edid(n), "its table of cell positions (OFST) is right for the file as it is; a run that changes the file removes it");
                return;
            }
            out.offsetsWrong = true;
            Add("E-07", "fix", Key(n.formId()), "WRLD", Edid(n), "its table of cell positions (OFST) does not fit the changed file and is removed: the game then finds the cells through the world's groups");
        });
        // ONAM.
        std::set<uint32_t> need, dialogue, have;
        for (const auto& [id, paths] : doc.Index()) {
            if (id >> 24 >= own) continue;
            const Node& n = *doc.At(paths.front());
            const std::string t = SigText(n.sig());
            if (t == "LAND" || t == "NAVM" || (IsPlacedReferenceType(t) && !(n.flags() & 0x400) && !made.count(id))) need.insert(id);
            else if (t == "DIAL" || t == "INFO" || t == "SCEN" || t == "DLBR") dialogue.insert(id);
        }
        if (const auto h = headers.find(selfLow); h != headers.end()) have.insert(h->second->onam.begin(), h->second->onam.end());
        out.onamHave = have.size();
        size_t missing = 0, stale = 0;
        for (uint32_t v : need) missing += !have.count(v);
        for (uint32_t v : have) {
            if (dialogue.count(v)) need.insert(v);
            else stale += !doc.Find(v);  // (an entry for a record the plugin has is harmless at worst: rebuild-onam puts the list right)
        }
        out.onamWant = need.size();
        out.onamWrong = missing || stale;
        if (missing) Add("E-08", "fix", "", "TES4", "", std::to_string(missing) + " change(s) to masters' temporary references, land or navmeshes go into the header's list (ONAM): the game ignores a master's change that is not in it");
        if (doc.tes4()) {
            Subs h;
            uint32_t top = 0;
            for (const auto& [id, paths] : doc.Index())
                if (id >> 24 >= own) top = std::max(top, id & 0xFFFFFF);
            const bool counted = h.Read(*doc.tes4()) && h.U32("HEDR", 4) == doc.CountForHedr();
            const bool next = out.light || top == 0xFFFFFF || (h.U32("HEDR", 8) & 0xFFFFFF) > top;
            // Nothing in the game depends on either: the Creation Kit reads them. A run sets them right along with the rest.
            if (!counted) Add("E-09", "note", "", "TES4", "", "the header's record count is wrong (a run corrects it)");
            if (!next) Add("E-09", "note", "", "TES4", "", "the header's next object ID is not past the plugin's highest one (a run corrects it)");
        }
        if (stale) Add("E-08", "fix", "", "TES4", "", std::to_string(stale) + " entries of the header's list (ONAM) name records the plugin does not have and go: each would take the owner's reference out of the game");
    }

    void DeletedNavmeshes() {
        for (const Spot& s : w.landNav)
            if (s.type == "NAVM" && Deleted(s))
                Add("E-35", "report", Key(s.node->formId()), "NAVM", "", "is a deleted navmesh: in a master the game learns of it only when the cell loads, while the navmesh info counts from the start. undelete-navmesh is the safe form");
    }

    // E-34: large references.
    void LargeReferences() {
        std::set<uint32_t> here, inMasters;
        EachDocument([&](const Document& d, const std::vector<uint32_t>& map) {
            std::set<uint32_t>& to = &d == &doc ? here : inMasters;
            EachOfType(d, "WRLD", [&](const Node&, const Subs& s) {
                for (const SubView& v : s.body.subs)
                    if (std::memcmp(v.sig.data(), "RNAM", 4) == 0)
                        for (size_t k = 8; k + 8 <= v.size; k += 8) to.insert(Mapped(map, Le32(v.data + k)));
            });
        });
        std::unordered_map<uint32_t, float> radius;  // base -> its radius, -1: never large
        size_t large = 0, changed = 0;
        std::string firstLarge, firstChanged;
        auto name = [&](size_t n, std::string* list, uint32_t id) {
            if (n <= 3) *list += (list->empty() ? "" : ", ") + Key(id);
        };
        for (const Spot& s : w.placed) {
            const uint32_t id = s.node->formId();
            if (s.type != "REFR" || s.place == CellPlace::Interior || here.count(id)) continue;
            Subs b;
            if (id >> 24 < own) {
                if (inMasters.count(id) && b.Read(*s.node) && (Deleted(s) || MovedOrRebased(id, b))) name(++changed, &firstChanged, id);
            } else if (!Deleted(s) && b.Read(*s.node) && IsLarge(b, &radius)) {
                name(++large, &firstLarge, id);
            }
        }
        if (large)
            Add("E-34", "report", "", "REFR", "", std::to_string(large) + " big exterior object(s) of the plugin (" + firstLarge + (large > 3 ? ", .." : "") +
                                                      ") are large references today. In a master only those its world lists (RNAM) are, and these are not listed: beyond the loaded cells only their LOD is drawn");
        if (changed)
            Add("E-34", "report", "", "REFR", "", std::to_string(changed) + " large reference(s) of the masters are moved, replaced or deleted here (" + firstChanged + (changed > 3 ? ", .." : "") +
                                                      "): the masters' list keeps their old place, so at a distance they can be drawn wrong");
    }

    // The override against the copy of the last master that holds the reference: another place or another base.
    bool MovedOrRebased(uint32_t id, const Subs& b) {
        for (uint32_t k = own; k-- > 0;) {
            const Document* d = ed.MasterFile(k);
            if (!d) continue;
            const std::vector<std::string> dm = MastersOfDocument(*d);
            const uint32_t theirs = ed.StoredIn(*d, dm, id);
            const auto* f = theirs == UINT32_MAX ? nullptr : d->Find(theirs);
            if (!f || f->empty()) continue;
            Subs m;
            if (!m.Read(*d->At(f->front()))) return false;
            const SubView *x = b.First("DATA"), *y = m.First("DATA");
            return !x || !y || x->size < 12 || y->size < 12 || std::memcmp(x->data, y->data, 12) != 0 || ed.StoredFrom(*d, dm, m.U32("NAME")) != b.U32("NAME");
        }
        return false;
    }

    bool IsLarge(const Subs& b, std::unordered_map<uint32_t, float>* radius) {
        constexpr float kLargeRefMinSize = 512.0f;  // Skyrim.esm's fLargeRefMinSize
        const uint32_t base = b.U32("NAME");
        auto it = radius->find(base);
        if (it == radius->end()) {
            float r = -1;
            Editor::Located at;
            Subs n;
            if (base && ed.Locate(base, &at) == 1 && n.Read(*at.doc->At(at.path))) {
                const std::string t = SigText(at.doc->At(at.path)->sig());
                const SubView *o = n.First("OBND"), *d = n.First("DATA");
                if (o && o->size >= 12 && (t == "STAT" || (t == "MSTT" && d && d->size >= 1 && (d->data[0] & 4)))) {
                    auto i16 = [&](size_t k) { return static_cast<float>(static_cast<int16_t>(o->data[k] | o->data[k + 1] << 8)); };
                    const float x = i16(6) - i16(0), y = i16(8) - i16(2), z = i16(10) - i16(4);
                    r = 0.5f * std::sqrt(x * x + y * y + z * z);
                }
            }
            it = radius->emplace(base, r).first;
        }
        if (it->second < 0) return false;
        auto floats = [&](const char* sig, float* v, size_t n) {
            const SubView* x = b.First(sig);
            if (!x || x->size < n * 4) return false;
            std::memcpy(v, x->data, n * 4);
            return true;
        };
        float bounds[3], scale = 1;
        if (floats("XPRM", bounds, 3)) return 0.5f * std::sqrt(bounds[0] * bounds[0] + bounds[1] * bounds[1] + bounds[2] * bounds[2]) > kLargeRefMinSize;
        floats("XSCL", &scale, 1);
        return it->second * scale > kLargeRefMinSize;
    }

    // E-30, E-36, E-37, E-38.
    void LoadOrder() {
        if (!ctx.haveOrder) {
            out.orderNote = "no load order was given or found";
            return;
        }
        std::map<std::string, int> oldAt, newAt = newPlace, earlyAt = earlyPlace;
        for (size_t i = 0; i < ctx.oldOrder.size(); ++i) oldAt[LowerOf(ctx.oldOrder[i])] = static_cast<int>(i);
        int last = -1;
        for (const auto& m : masters) {
            const auto it = newAt.find(LowerOf(m));
            if (it == newAt.end()) continue;
            if (it->second < last) {
                Add("E-38", "note", "", "TES4", "", "the masters are listed in another order than they load; the game finds each by name, so this does not matter (sort-masters puts them in order)");
                break;
            }
            last = it->second;
        }
        if (!oldAt.count(selfLow) || !newAt.count(selfLow)) {
            out.orderNote = self + " is not active in the load order";
            return;
        }
        out.orderJudged = true;
        if (ctx.assumed)
            out.orderNote = self + " is not active: judged as if it were switched on" + (ctx.earlyOrder.empty() ? ", at its line in plugins.txt" : ", the last in plugins.txt but for the plugins that have it as a master");
        const int myOld = oldAt[selfLow], myNew = newAt[selfLow];
        size_t sharedTopics = 0;
        struct Lost {
            uint32_t id;
            std::string type, winner;
        };
        std::vector<Lost> lost;
        std::map<std::string, std::pair<size_t, std::string>> open;  // its place against this one is not known: plugin -> how many records it could win, the first
        std::map<std::string, std::pair<size_t, std::string>> ignored;  // E-37: plugin -> how many, the first
        for (const auto& [id, all] : holders.of) {
            const auto* f = doc.Find(id);
            std::vector<Holder> list;
            for (const Holder& h : all)
                if (h.at >= 0) list.push_back(h);
            if (!f || f->empty() || list.empty()) continue;
            const Node& n = *doc.At(f->front());
            const std::string t = SigText(n.sig());
            const bool persistent = (n.flags() & 0x400) != 0, persistentAfter = persistent || made.count(id) != 0;
            auto sorted = [](std::vector<Holder> v) {
                std::stable_sort(v.begin(), v.end(), [](const Holder& a, const Holder& b) { return a.at < b.at; });
                return v;
            };
            auto asMaster = [&](std::map<std::string, int>& place) {
                std::vector<Holder> v = list;
                for (Holder& h : v) h.at = place[LowerOf(h.plugin)];
                v.push_back({place[selfLow], self, true, persistentAfter, true, t});
                return sorted(std::move(v));
            };
            std::vector<Holder> before = list;
            before.push_back({myOld, self, out.wasMaster, persistent, true, t});
            before = sorted(std::move(before));
            const std::vector<Holder> after = asMaster(newAt);
            if (t == "DIAL" && std::any_of(list.begin(), list.end(), [&](const Holder& h) { return (h.at < myOld) != (newAt[LowerOf(h.plugin)] < myNew); })) ++sharedTopics;
            const std::string &a = before[WinnerOf(before)].plugin, &b = after[WinnerOf(after)].plugin;
            if (a == self && b != self) lost.push_back({id, t, b});
            if (a == self && b == self && !ctx.earlyOrder.empty()) {
                const std::vector<Holder> early = asMaster(earlyAt);
                if (const std::string& e = early[WinnerOf(early)].plugin; e != self) {
                    auto& x = open[e];
                    if (++x.first == 1 || Key(id) < x.second) x.second = Key(id);
                }
            }
            if (IsPlacedReferenceType(t) && persistentAfter && id >> 24 >= own)
                for (const Holder& h : after)
                    if (h.master && !h.persistent && h.plugin != self) {
                        auto& e = ignored[h.plugin];
                        if (++e.first == 1 || Key(id) < e.second) e.second = Key(id);
                    }
        }
        for (const auto& [plugin, e] : open)
            Add("E-30", "report", e.second, "", "", plugin + " has " + std::to_string(e.first) + " of the plugin's record(s) too, this one the first. " + PlaceUnknown(plugin) + ": the one of the two that loads last wins them");
        for (const auto& [plugin, e] : ignored)
            Add("E-37", "report", e.second, "", "", plugin + " changes " + std::to_string(e.first) + " persistent reference(s) of the plugin as temporary ones: the game ignores those changes, as it does today. skqe-w esmify on " + plugin + " repairs it");
        std::sort(lost.begin(), lost.end(), [](const Lost& a, const Lost& b) { return a.winner != b.winner ? a.winner < b.winner : a.id < b.id; });
        // Do the two copies say the same? Each other plugin is opened once.
        std::string e2;
        const auto mine = lost.empty() ? nullptr : Plugin::Open(doc.path(), catalog, &e2);
        for (size_t i = 0; i < lost.size();) {
            const std::string winner = lost[i].winner;
            const auto it = headers.find(LowerOf(winner));
            const auto theirs = it == headers.end() ? nullptr : Plugin::Open(it->second->path, catalog, &e2);
            std::unordered_map<uint32_t, const Record*> recs;
            if (theirs) {
                const std::vector<uint32_t> map = IndexMap(winner, it->second->masters, self, masters);
                for (const Record& r : theirs->records())
                    if (r.type != "TES4") recs[Mapped(map, r.formId)] = &r;
            }
            for (; i < lost.size() && lost[i].winner == winner; ++i) {
                const Lost& p = lost[i];
                const Record* a = mine ? mine->Find(p.id) : nullptr;
                const auto b = recs.find(p.id);
                recdiff::SigMap x, y;
                const bool read = a && b != recs.end() && recdiff::Decode(*mine, *a, &x) && recdiff::Decode(*theirs, *b->second, &y);
                x.erase("OFST");  // positions in each one's own file
                y.erase("OFST");
                const bool same = read && recdiff::ChangedFields(x, y).empty();
                out.losses.push_back({Key(p.id), p.type, Edid(*doc.At(doc.Find(p.id)->front())), winner, same});
            }
        }
        if (sharedTopics) Add("E-30", "note", "", "DIAL", "", std::to_string(sharedTopics) + " dialogue topic(s) are shared with plugins that change places with this one: the order of their responses may change");
        // E-36: the last plugin whose list names a reference decides who may make it.
        std::map<std::string, std::pair<size_t, std::string>> stale;
        for (const auto& [id, at] : holders.onamOnly) {
            const auto r = refs.find(id);
            if (r == refs.end() || !Temporary(*r->second) || Deleted(*r->second) || made.count(id)) continue;
            const auto h = holders.of.find(id);
            if (h != holders.of.end() && std::any_of(h->second.begin(), h->second.end(), [](const Holder& x) { return x.at >= 0 && (!x.master || x.persistent); })) continue;
            for (int i : at) {
                const std::string& name = ctx.oldOrder[static_cast<size_t>(i)];
                if (Loads(name) == When::Before) continue;
                auto& e = stale[name];
                if (++e.first == 1 || Key(id) < e.second) e.second = Key(id);
                break;
            }
        }
        for (const auto& [plugin, e] : stale)
            Add("E-36", "report", e.second, "", "", plugin + " lists " + std::to_string(e.first) + " temporary reference(s) of the plugin in its header (ONAM) without a record for them: after the flag the game never makes them" + (Loads(plugin) == When::Either ? " if it loads after " + self : std::string()) + ". Run rebuild-onam on " + plugin);
    }

    void Run() {
        out.plugin = self;
        out.wasMaster = InMasterGroup(doc);
        out.light = (doc.tes4()->flags() & 0x200) != 0 || EndsWithText(selfLow, ".esl");
        for (size_t i = 0; i < ctx.newOrder.size(); ++i) newPlace[LowerOf(ctx.newOrder[i])] = static_cast<int>(i);
        for (size_t i = 0; i < ctx.earlyOrder.size(); ++i) earlyPlace[LowerOf(ctx.earlyOrder[i])] = static_cast<int>(i);
        if (earlyPlace.empty()) earlyPlace = newPlace;
        Masters();
        WalkTree(doc.root(), Spot{}, &w);
        std::set<uint32_t> forms, gridWorlds;
        for (const auto& [id, paths] : doc.Index()) forms.insert(id);
        for (const Spot& c : w.cells)
            if (c.world) gridWorlds.insert(c.world);
        FindHolders(ed, ctx, headers, forms, gridWorlds, catalog, &holders);
        Structure();
        for (const auto& n : holders.notRead)
            if (!MineOrMasters(n.substr(0, n.find(": ")))) Unread(n);
        Links();
        PersistentElsewhere();
        UniqueActors();
        Scripted();
        Fixes();
        PersistentCells();
        DeletedNavmeshes();
        LargeReferences();
        LoadOrder();
    }
};

}  // namespace

void AnalyseEsmify(Editor& ed, const EsmifyContext& ctx, EsmifyAnalysis* out) { Analysis(ed, ctx, *out).Run(); }

void EsmifyCopiedCells(const std::wstring& staged, const std::wstring& input, const EsmifyContext& ctx, const PatternCatalog& catalog, EsmifyAnalysis* out) {
    if (!ctx.haveOrder) return;
    std::string why;
    const auto after = Plugin::Open(staged, catalog, &why), before = Plugin::Open(input, catalog, &why);
    if (!after || !before) return;
    const HeaderMap headers = ByName(ctx.headers);
    const std::vector<std::string> masters = after->mastersUtf8();
    const std::string self = after->nameUtf8();
    std::vector<const Record*> copied;
    for (const Record& r : after->records())
        if (r.type == "CELL" && r.formId >> 24 < masters.size() && !before->Find(r.formId)) copied.push_back(&r);
    if (copied.empty()) return;
    std::map<uint32_t, std::string> over;  // the copied cell -> the plugins whose change it hides
    const std::vector<std::string>& early = ctx.earlyOrder.empty() ? ctx.newOrder : ctx.earlyOrder;
    auto placeIn = [](const std::vector<std::string>& order, const std::string& n) { return std::find_if(order.begin(), order.end(), [&](const std::string& o) { return LowerOf(o) == LowerOf(n); }); };
    for (const auto& name : ctx.newOrder) {
        if (LowerOf(name) == LowerOf(self)) break;  // a later plugin still wins
        const bool sure = placeIn(early, name) < placeIn(early, self);
        const auto it = headers.find(LowerOf(name));
        if (it == headers.end() || std::any_of(masters.begin(), masters.end(), [&](const std::string& m) { return LowerOf(m) == LowerOf(name); })) continue;
        const std::vector<uint32_t> map = IndexMap(name, it->second->masters, self, masters);
        if (MapsNothing(map)) continue;
        const auto p = Plugin::Open(it->second->path, catalog, &why);
        if (!p) continue;
        for (const Record& r : p->records()) {
            if (r.type != "CELL") continue;
            for (const Record* c : copied) {
                if (Mapped(map, r.formId) != c->formId) continue;
                recdiff::SigMap x, y;
                if (recdiff::Decode(*p, r, &x) && recdiff::Decode(*after, *c, &y) && !recdiff::ChangedFields(x, y).empty())
                    over[c->formId] += (over[c->formId].empty() ? "" : ", ") + name + (sure ? "" : " (if it loads before " + self + ")");
            }
        }
    }
    for (const auto& [id, names] : over)
        out->items.push_back({"E-30", "report", "", after->FormKey(id), "CELL", "", "the run copied this world's persistent cell from a master to hold persistent references, and the copy wins over the changes of " + names});
}

// ---- scripts and configs ------------------------------------------------------------------------------------------------

bool ReadEsmifyOutside(const std::wstring& data, const std::wstring& overlay, const std::wstring& pluginsTxt, const std::wstring& exeDir,
                       const std::string& plugin, const std::vector<std::string>& masters, EsmifyOutside* out, std::string* error) {
    ConfigFormats formats;
    if (!LoadConfigFormats(exeDir, &formats, error)) return false;
    DataFilesOptions o;
    o.dataDir = data;
    o.outDir = overlay;
    o.loadOrder = pluginsTxt;
    AddArchivePrefixes(plugin, formats, &o, nullptr);
    o.archivePrefixes.push_back("scripts\\");
    DataFiles files;
    if (!files.Open(o, error)) return false;
    const std::string target = LowerOf(plugin);
    auto unknown = [&](const std::string& what) { out->items.push_back({"E-32", "report", "", "", "", "", what}); };
    for (const auto& w : files.Warnings()) unknown("not searched: " + w);
    std::vector<std::string> owners = {target};
    for (const auto& m : masters) owners.push_back(LowerOf(m));
    // The owners a file names: at each ".es" the names that end there.
    auto named = [&](const std::vector<uint8_t>& b) {
        std::set<size_t> found;
        for (size_t dot = 0; dot + 4 <= b.size(); ++dot) {
            if (b[dot] != '.' || (b[dot + 1] | 0x20) != 'e' || (b[dot + 2] | 0x20) != 's') continue;
            for (size_t k = 0; k < owners.size(); ++k) {
                const std::string& n = owners[k];
                if (dot + 4 < n.size()) continue;
                if (std::equal(n.begin(), n.end(), b.begin() + static_cast<ptrdiff_t>(dot + 4 - n.size()),
                               [](char c, uint8_t a) { return static_cast<unsigned char>(c) == (a < 0x80 ? static_cast<uint8_t>(tolower(a)) : a); }))
                    found.insert(k);
            }
        }
        return found;
    };
    for (const auto& f : files.List("scripts\\")) {
        if (!EndsWithText(LowerOf(f.path), ".pex")) continue;
        std::vector<uint8_t> bytes;
        std::string why;
        DataSource source;
        if (!files.Read(f.path, &bytes, &source, &why)) {
            unknown("script " + f.path + " does not read: " + why);
            continue;
        }
        ++out->scriptsRead;
        const std::set<size_t> in = named(bytes);
        if (in.empty()) continue;
        const bool mine = in.count(0) != 0;
        std::vector<assets::FactRow> rows;
        bool more = false;
        const std::string err = assets::ReadFileFacts("pex", bytes.data(), bytes.size(), true, false, &rows, &more, true);
        if (!err.empty() && mine) unknown("script " + f.path + " names the plugin and does not read (" + err + ")");
        size_t computed = 0;
        for (const auto& r : rows) {
            // file_id, idx, object, state, function, ip, callee, kind, raw_id, form_id, plugin, plugin_kind, variable, plugin_variable
            if (r.table != "pex_form_refs" || r.cells.size() < 12) continue;
            const Cell &id = r.cells[9], &name = r.cells[10], &how = r.cells[11];
            const std::string owner = LowerOf(name.s);
            if (how.s == "none" || (how.s == "literal" && std::find(owners.begin(), owners.end(), owner) == owners.end())) continue;
            if (how.s == "literal" && id.t == Cell::T::Int) out->literals.push_back({owner, static_cast<uint32_t>(id.i) & 0xFFFFFF, "script " + f.path + " (" + r.cells[4].s + ")"});
            else if (mine && (how.s != "literal" || owner == target)) ++computed;
        }
        if (computed) unknown("script " + f.path + " works out " + std::to_string(computed) + " form(s) at run time: if one is a temporary reference of the plugin, name it with --persist");
    }
    const MapDocument none;
    for (const auto& [low, f] : ConfigCandidates(files, formats)) {
        const ConfigFormat* fmt = FormatFor(formats, f.path);
        // Base Object Swapper compares the FormIDs of its files with each reference as it loads: none has to be there before.
        if (!fmt || EndsWithText(LowerOf(f.path), "_swap.ini")) continue;
        std::vector<uint8_t> bytes;
        std::string why;
        DataSource source;
        if (!files.Read(f.path, &bytes, &source, &why)) {
            unknown("config " + f.path + " does not read: " + why);
            continue;
        }
        ++out->configsRead;
        if (bytes.size() >= 2 && ((bytes[0] == 0xFF && bytes[1] == 0xFE) || (bytes[0] == 0xFE && bytes[1] == 0xFF))) {
            unknown("config " + f.path + " is in UTF-16 and is not searched");
            continue;
        }
        for (const size_t k : named(bytes)) {
            const ConfigRemap r = RemapConfig(*fmt, std::string(bytes.begin(), bytes.end()), owners[k], none);
            for (const auto& [line, id] : r.ids) out->literals.push_back({owners[k], id & 0xFFFFFF, "config " + f.path + ":" + std::to_string(line)});
            if (k) continue;  // (a master's name in a line that is not understood says nothing about this plugin)
            for (const auto& g : r.findings)
                if (g.tag == "GAP") unknown("config " + f.path + ":" + std::to_string(g.line) + ": " + g.text);
        }
    }
    return true;
}

}  // namespace skqe::edit
