// ESMification: the check of the finished file (esmify.h, VerifyEsmified). It does not use the editor's tree: both files are
// read with skqe::Plugin, and the game's way of reading a master (the start-up pass, the search for an exterior cell, the load
// of a cell's children, the ONAM rule) is repeated here on its own, so a mistake in the ops or in the analysis is not shared.
#include "edit/esmify.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <map>
#include <set>
#include <thread>
#include <tuple>

#include "plugin.h"
#include "record_diff.h"

namespace skqe::edit {

namespace {

uint32_t U32(const uint8_t* p) { return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24; }

std::string LowerOf(std::string s) {
    for (char& c : s) c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
    return s;
}

struct Group {
    uint32_t type = 0, label = 0;
    bool operator==(const Group& o) const { return type == o.type && label == o.label; }
};

// A file's nodes with the groups around each.
struct Laid {
    const Plugin& p;
    std::vector<std::vector<Group>> around;         // per node: the groups it is in, outermost first
    std::unordered_map<uint32_t, size_t> nodeOf;    // stored FormID -> node
    std::vector<uint32_t> order;                    // the records' FormIDs in file order

    explicit Laid(const Plugin& plugin) : p(plugin) {
        std::vector<Group> open;
        for (size_t i = 0; i < p.nodes().size(); ++i) {
            const FileNode& n = p.nodes()[i];
            open.resize(static_cast<size_t>(n.depth));
            around.push_back(open);
            if (n.isGroup) {
                const uint8_t* h = p.bytes() + n.offset;
                open.push_back({U32(h + 12), U32(h + 8)});
            } else if (n.recordIndex > 0 || p.records()[static_cast<size_t>(n.recordIndex)].type != "TES4") {
                const uint32_t id = p.records()[static_cast<size_t>(n.recordIndex)].formId;
                nodeOf.emplace(id, i);
                order.push_back(id);
            }
        }
    }
    const Record& RecordAt(size_t node) const { return p.records()[static_cast<size_t>(p.nodes()[node].recordIndex)]; }
    Group GroupAt(size_t node) const {
        const uint8_t* h = p.bytes() + p.nodes()[node].offset;
        return {U32(h + 12), U32(h + 8)};
    }
};

// What the game reads of a master: at start, and when each cell loads.
struct Reading {
    std::set<uint32_t> atStart, atCell, cellsFound;
};

bool Placed(const std::string& t) { return IsPlacedReferenceType(t); }

Reading ReadAsMaster(const Laid& f, std::vector<std::string>* problems) {
    Reading out;
    const auto& nodes = f.p.nodes();
    // The start-up pass: exterior blocks and temporary children are stepped over.
    for (size_t i = 0; i < nodes.size(); ++i) {
        if (nodes[i].isGroup) continue;
        const Record& r = f.RecordAt(i);
        if (!Placed(r.type)) continue;
        if (std::none_of(f.around[i].begin(), f.around[i].end(), [](const Group& g) { return g.type == 4 || g.type == 5 || g.type == 9; })) out.atStart.insert(r.formId);
    }
    // The cells of each world by grid, as the walk over its groups meets them: a block or sub-block with another label is
    // not entered; a cell marked persistent never matches; one without a grid counts as 0, 0.
    std::map<std::tuple<uint32_t, int32_t, int32_t>, uint32_t> byGrid;
    std::vector<size_t> cells;
    for (size_t i = 0; i < nodes.size(); ++i) {
        if (nodes[i].isGroup) continue;
        const Record& r = f.RecordAt(i);
        if (r.type != "CELL") continue;
        uint32_t world = 0, block = 0, sub = 0;
        bool inWorld = false, inBlock = false, inSub = false;
        for (const Group& g : f.around[i]) {
            if (g.type == 1) world = g.label, inWorld = true;
            if (g.type == 4) block = g.label, inBlock = true;
            if (g.type == 5) sub = g.label, inSub = true;
        }
        if (!inWorld) {
            out.cellsFound.insert(r.formId);  // an interior cell: the game keeps its place from the start-up pass
            cells.push_back(i);
            continue;
        }
        if (r.flags & 0x400) continue;  // the world's persistent cell: read at start only
        int32_t x = 0, y = 0;
        std::vector<Plugin::RawSub> subs;
        if (!f.p.RawSubrecords(r, &subs)) {
            problems->push_back(f.p.FormKey(r.formId) + ": the cell does not read");
            continue;
        }
        for (const auto& s : subs)
            if (s.sig == "XCLC" && s.bytes.size() >= 8) {
                x = static_cast<int32_t>(U32(s.bytes.data()));
                y = static_cast<int32_t>(U32(s.bytes.data() + 4));
                break;
            }
        const uint32_t wantBlock = static_cast<uint32_t>(x >> 5) << 16 | (static_cast<uint32_t>(y >> 5) & 0xFFFF);
        const uint32_t wantSub = static_cast<uint32_t>(x >> 3) << 16 | (static_cast<uint32_t>(y >> 3) & 0xFFFF);
        if ((inBlock && block != wantBlock) || (inSub && sub != wantSub)) continue;
        if (byGrid.emplace(std::make_tuple(world, x, y), r.formId).second) {
            out.cellsFound.insert(r.formId);
            cells.push_back(i);
        }
    }
    // A cell's load: the record, its child group, an optional persistent group stepped over, then the temporary group up to
    // the first record that is no reference, LAND or NAVM, and every further temporary group that follows directly.
    auto next = [&](size_t i) {  // past a group and everything in it
        const int depth = nodes[i].depth;
        for (++i; i < nodes.size() && nodes[i].depth > depth; ++i) {
        }
        return i;
    };
    for (size_t c : cells) {
        const uint32_t id = f.RecordAt(c).formId;
        size_t i = c + 1;
        if (i >= nodes.size() || !nodes[i].isGroup || !(f.GroupAt(i) == Group{6, id})) continue;
        const size_t end = next(i);
        ++i;
        if (i < end && nodes[i].isGroup && f.GroupAt(i).type == 8) i = next(i);
        bool stopped = false;
        while (!stopped && i < end && nodes[i].isGroup && f.GroupAt(i).type == 9) {
            const size_t to = next(i);
            for (++i; i < to; ++i) {
                const bool ok = !nodes[i].isGroup && (Placed(f.RecordAt(i).type) || f.RecordAt(i).type == "LAND" || f.RecordAt(i).type == "NAVM");
                if (!ok) {
                    stopped = true;
                    break;
                }
                out.atCell.insert(f.RecordAt(i).formId);
            }
        }
    }
    return out;
}

using RawSubs = std::vector<Plugin::RawSub>;

bool SameSubs(const RawSubs& a, const RawSubs& b) {
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](const Plugin::RawSub& x, const Plugin::RawSub& y) { return x.sig == y.sig && x.bytes == y.bytes; });
}

void Drop(RawSubs* s, const char* sig) {
    s->erase(std::remove_if(s->begin(), s->end(), [&](const Plugin::RawSub& x) { return x.sig == sig; }), s->end());
}

// The game's reading of the whole file: what it would not find, or lose.
void CheckReading(const Laid& f, bool offsetsToo, EsmifyVerify* v) {
    const Plugin& p = f.p;
    auto problem = [&](uint32_t id, const std::string& text) { v->problems.push_back(p.FormKey(id) + ": " + text); };
    const Reading read = ReadAsMaster(f, &v->problems);
    for (const Record& r : p.records()) {
        ++v->records;
        if (r.type == "WRLD" && offsetsToo) {
            RawSubs s;
            if (p.RawSubrecords(r, &s) && std::any_of(s.begin(), s.end(), [](const Plugin::RawSub& x) { return x.sig == "OFST"; })) problem(r.formId, "the world still has an OFST");
        }
        if (r.type == "CELL") {
            ++v->cells;
            if (!(r.flags & 0x400) && !read.cellsFound.count(r.formId)) problem(r.formId, "the game would not find this cell");
        }
        const bool refr = Placed(r.type), ground = r.type == "LAND" || r.type == "NAVM";
        if (!refr && !ground) continue;
        const bool start = read.atStart.count(r.formId) != 0, cell = read.atCell.count(r.formId) != 0;
        v->atStart += start;
        v->atCellLoad += cell;
        if (refr && (r.flags & 0x400) && !start) problem(r.formId, "a persistent reference that the game would not read at start");
        if (refr && !(r.flags & 0x400) && start) problem(r.formId, "a temporary reference among the persistent ones: the game would lose it when its cell unloads");
        if ((ground || !(r.flags & 0x400)) && !cell) problem(r.formId, "a " + r.type + " that the game would not read when its cell loads");
    }
}

// The grid cells of a plugin as the game's search meets them, and each world's persistent cell.
struct CellsOf {
    std::map<std::tuple<uint32_t, int32_t, int32_t>, uint32_t> grid;  // world, x, y -> the cell, as the plugin stores them
    std::vector<std::pair<uint32_t, uint32_t>> persistent;            // world, cell
};
CellsOf ReadCells(const Plugin& p) {
    CellsOf out;
    uint32_t world = 0, block = 0, sub = 0;
    int worldDepth = -1, blockDepth = -1, subDepth = -1;
    for (const FileNode& n : p.nodes()) {
        if (n.depth <= worldDepth) worldDepth = -1;
        if (n.depth <= blockDepth) blockDepth = -1;
        if (n.depth <= subDepth) subDepth = -1;
        if (n.isGroup) {
            const uint8_t* h = p.bytes() + n.offset;
            const uint32_t type = U32(h + 12), label = U32(h + 8);
            if (type == 1) world = label, worldDepth = n.depth;
            if (type == 4) block = label, blockDepth = n.depth;
            if (type == 5) sub = label, subDepth = n.depth;
            continue;
        }
        const Record& r = p.records()[static_cast<size_t>(n.recordIndex)];
        if (r.type != "CELL" || worldDepth < 0) continue;
        if (r.flags & 0x400) {
            out.persistent.push_back({world, r.formId});
            continue;
        }
        RawSubs subs;
        if (!p.RawSubrecords(r, &subs)) continue;
        int32_t x = 0, y = 0;
        for (const auto& s : subs)
            if (s.sig == "XCLC" && s.bytes.size() >= 8) {
                x = static_cast<int32_t>(U32(s.bytes.data()));
                y = static_cast<int32_t>(U32(s.bytes.data() + 4));
                break;
            }
        const uint32_t wantBlock = static_cast<uint32_t>(x >> 5) << 16 | (static_cast<uint32_t>(y >> 5) & 0xFFFF);
        const uint32_t wantSub = static_cast<uint32_t>(x >> 3) << 16 | (static_cast<uint32_t>(y >> 3) & 0xFFFF);
        if ((blockDepth < 0 || block == wantBlock) && (subDepth < 0 || sub == wantSub)) out.grid.emplace(std::make_tuple(world, x, y), r.formId);
    }
    return out;
}

}  // namespace

EsmifyVerify ReadAsMasterCheck(const std::wstring& path, const PatternCatalog& catalog) {
    EsmifyVerify v;
    std::string why;
    const auto p = Plugin::Open(path, catalog, &why);
    if (!p) v.problems.push_back("the file does not read: " + why);
    else CheckReading(Laid(*p), false, &v);
    return v;
}

EsmifyVerify VerifyEsmified(const std::wstring& input, const std::wstring& staged, const EsmifyAnalysis& plan, const std::vector<EsmifyHeader>& headers,
                            const PatternCatalog& catalog, const std::vector<std::string>& order, const std::vector<std::string>& early) {
    EsmifyVerify v;
    std::string why;
    const auto a = Plugin::Open(input, catalog, &why);
    if (!a) {
        v.problems.push_back("the input does not read: " + why);
        return v;
    }
    const auto b = Plugin::Open(staged, catalog, &why);
    if (!b) {
        v.problems.push_back("the new file does not read: " + why);
        return v;
    }
    const Laid before(*a), after(*b);
    const uint32_t own = static_cast<uint32_t>(a->masters().size());
    const std::set<uint32_t> flagged(plan.persist.begin(), plan.persist.end()), placed(plan.place.begin(), plan.place.end()),
        worlds(plan.offsetWorlds.begin(), plan.offsetWorlds.end());
    auto moved = [&](uint32_t id) { return flagged.count(id) || placed.count(id); };
    auto problem = [&](uint32_t id, const std::string& text) { v.problems.push_back(b->FormKey(id) + ": " + text); };

    // The header record.
    if (a->masters() != b->masters()) v.problems.push_back("the master list changed");
    {
        RawSubs x, y;
        if (!a->RawSubrecords(a->header(), &x) || !b->RawSubrecords(b->header(), &y)) {
            v.problems.push_back("the header does not read");
        } else {
            for (RawSubs* s : {&x, &y}) {
                Drop(s, "ONAM");
                for (auto& r : *s)
                    if (r.sig == "HEDR" && r.bytes.size() >= 12) std::fill(r.bytes.begin() + 4, r.bytes.begin() + 12, uint8_t{0});  // count and next ID
            }
            if (!SameSubs(x, y)) v.problems.push_back("the header changed beyond the flag, the record count, the next object ID and ONAM");
        }
        if (b->header().flags != (a->header().flags | 1)) v.problems.push_back("the header's flags are not the old ones with the ESM flag");
        if (b->info().numRecords != b->nodes().size() - 1) v.problems.push_back("the header's record count is wrong");
        uint32_t top = 0;
        for (const Record& r : b->records())
            if (r.type != "TES4" && r.formId >> 24 >= own) top = std::max(top, r.formId & 0xFFFFFF);
        const uint32_t next = b->info().nextObjectId & 0xFFFFFF;
        if (!b->info().light && next <= top && top != 0xFFFFFF) v.problems.push_back("the header's next object ID is in use");
        if (b->info().light && b->Find(own << 24 | next) && !a->Find(own << 24 | (a->info().nextObjectId & 0xFFFFFF))) v.problems.push_back("the header's next object ID is in use, and was not before");
    }

    // Every record of the input, unchanged but for what was planned.
    if (after.nodeOf.size() != after.order.size()) v.problems.push_back("a record is in the new file twice");
    for (uint32_t id : before.order) {
        const auto at = after.nodeOf.find(id);
        if (at == after.nodeOf.end()) {
            problem(id, "the record is gone");
            continue;
        }
        const size_t na = before.nodeOf.at(id), nb = at->second;
        const Record &ra = before.RecordAt(na), &rb = after.RecordAt(nb);
        const uint8_t *ha = a->bytes() + ra.offset, *hb = b->bytes() + rb.offset;
        // signature; FormID, version control, form version and the rest (the size may change for a WRLD, the flags are judged below)
        if (std::memcmp(ha, hb, 4) != 0 || std::memcmp(ha + 12, hb + 12, 12) != 0) problem(id, "the record's header changed");
        if (rb.flags != (flagged.count(id) ? ra.flags | 0x400 : ra.flags)) problem(id, "the record's flags are not the planned ones");
        if (worlds.count(id)) {
            RawSubs x, y;
            if (!a->RawSubrecords(ra, &x) || !b->RawSubrecords(rb, &y)) {
                problem(id, "the world does not read");
            } else {
                Drop(&x, "OFST");
                if (!SameSubs(x, y)) problem(id, "the world changed beyond its OFST");
            }
        } else {
            std::vector<uint8_t> sa, sb;
            const uint8_t *pa, *pb;
            size_t za, zb;
            if (!a->Body(ra, &sa, &pa, &za) || !b->Body(rb, &sb, &pb, &zb)) {
                if (U32(ha + 4) != U32(hb + 4) || std::memcmp(ha + 24, hb + 24, U32(ha + 4)) != 0) problem(id, "a record that does not read changed");
            } else if (za != zb || std::memcmp(pa, pb, za) != 0) {
                problem(id, "the record's data changed");
            }
        }
        // Its place.
        const auto &ga = before.around[na], &gb = after.around[nb];
        if (!moved(id)) {
            if (ga != gb) problem(id, "the record sits in another place");
            continue;
        }
        const auto world = std::find_if(ga.begin(), ga.end(), [](const Group& g) { return g.type == 1; });
        bool right = false;
        if (world == ga.end()) {  // an interior cell: the same groups, the last one the persistent
            std::vector<Group> want = ga;
            if (!want.empty()) want.back().type = 8;
            right = gb == want;
        } else {  // GRUP World Children > Cell Children > Persistent, of a cell marked persistent
            right = gb.size() == 4 && gb[1] == *world && gb[2].type == 6 && gb[3] == Group{8, gb[2].label};
            const auto cell = right ? after.nodeOf.find(gb[2].label) : after.nodeOf.end();
            right = right && cell != after.nodeOf.end() && after.RecordAt(cell->second).type == "CELL" && (after.RecordAt(cell->second).flags & 0x400);
        }
        if (!right) problem(id, "the reference is not among the persistent ones of its cell or world");
    }
    // The order of everything that did not move.
    {
        std::vector<uint32_t> x, y;
        for (uint32_t id : before.order)
            if (!moved(id)) x.push_back(id);
        for (uint32_t id : after.order)
            if (!moved(id) && before.nodeOf.count(id)) y.push_back(id);
        if (x != y) v.problems.push_back("the order of the records changed");
    }
    // New records: only persistent cells.
    for (uint32_t id : after.order) {
        if (before.nodeOf.count(id)) continue;
        const size_t node = after.nodeOf.at(id);
        const Record& r = after.RecordAt(node);
        const auto& g = after.around[node];
        if (r.type != "CELL" || !(r.flags & 0x400) || g.size() != 2 || g[1].type != 1) {
            problem(id, "a " + r.type + " that was not there before");
            continue;
        }
        v.newCells.push_back(b->FormKey(id));
        if (id >> 24 >= own) continue;
        // A copy: equal to the last master's that holds it.
        const std::vector<std::string> masters = b->mastersUtf8();
        bool found = false;
        for (size_t k = masters.size(); !found && k-- > (id >> 24);) {
            const auto h = std::find_if(headers.begin(), headers.end(), [&](const EsmifyHeader& x) { return LowerOf(x.name) == LowerOf(masters[k]); });
            const auto m = h == headers.end() ? nullptr : Plugin::Open(h->path, catalog, &why);
            if (!m) continue;
            uint32_t index = UINT32_MAX;
            const std::vector<std::string> mm = m->mastersUtf8();
            for (size_t i = 0; i < mm.size(); ++i)
                if (LowerOf(mm[i]) == LowerOf(masters[id >> 24])) index = static_cast<uint32_t>(i);
            if (LowerOf(m->nameUtf8()) == LowerOf(masters[id >> 24])) index = static_cast<uint32_t>(mm.size());
            const Record* theirs = index == UINT32_MAX ? nullptr : m->Find(index << 24 | (id & 0xFFFFFF));
            if (!theirs) continue;
            found = true;
            recdiff::SigMap x, y;
            if (!recdiff::Decode(*m, *theirs, &x) || !recdiff::Decode(*b, r, &y) || !recdiff::ChangedFields(x, y).empty()) problem(id, "the copied persistent cell is not the master's");
        }
        if (!found) problem(id, "a persistent cell of a master that no master holds");
    }

    // ONAM, worked out again: every override of a temporary reference, LAND or NAVM, and nothing else but dialogue.
    {
        std::set<uint32_t> listed, need, dialogue;
        RawSubs subs;
        if (b->RawSubrecords(b->header(), &subs))
            for (const auto& s : subs)
                if (s.sig == "ONAM")
                    for (size_t k = 0; k + 4 <= s.bytes.size(); k += 4) listed.insert(U32(s.bytes.data() + k));
        for (const Record& r : b->records()) {
            if (r.type == "TES4" || r.formId >> 24 >= own) continue;
            if (r.type == "LAND" || r.type == "NAVM" || (Placed(r.type) && !(r.flags & 0x400))) need.insert(r.formId);
            if (r.type == "DIAL" || r.type == "INFO" || r.type == "SCEN" || r.type == "DLBR") dialogue.insert(r.formId);
        }
        for (uint32_t id : need)
            if (!listed.count(id)) problem(id, "a change to a master's record that ONAM does not list");
        for (uint32_t id : listed)
            if (!need.count(id) && !dialogue.count(id)) problem(id, "ONAM lists it and the plugin does not change it");
    }

    // A temporary copy of a reference that one of the plugin's masters holds persistent is never read: the game has the form
    // from the start (the plugin's masters are opened here again, active or not).
    {
        const std::vector<std::string> masters = b->mastersUtf8();
        std::map<std::pair<std::string, uint32_t>, uint32_t> temporary;  // owner (lower case), object ID -> as stored
        for (const Record& r : b->records())
            if (Placed(r.type) && !(r.flags & 0x400) && r.formId >> 24 < masters.size()) temporary[{LowerOf(masters[r.formId >> 24]), r.formId & 0xFFFFFF}] = r.formId;
        // The plugin's cells in masters' worlds: (world's owner, its ID, x, y), and their persistent cells: (world's owner, its ID).
        std::map<std::tuple<std::string, uint32_t, int32_t, int32_t>, uint32_t> cells;
        std::map<std::pair<std::string, uint32_t>, uint32_t> worldCells;
        std::vector<std::string> mineOwners = masters;
        mineOwners.push_back(b->nameUtf8());
        for (auto& o : mineOwners) o = LowerOf(o);
        auto key = [](const std::vector<std::string>& owners, uint32_t id) { return std::make_pair(owners[std::min<size_t>(id >> 24, owners.size() - 1)], id & 0xFFFFFF); };
        {
            const CellsOf own1 = ReadCells(*b);
            for (const auto& [world, cell] : own1.persistent)
                if (!worldCells.emplace(key(mineOwners, world), cell).second) problem(cell, "a second persistent cell of its world: the game would drop it with the references in it");
            for (const auto& [place, cell] : own1.grid) {
                const auto world = key(mineOwners, std::get<0>(place));
                cells[{world.first, world.second, std::get<1>(place), std::get<2>(place)}] = cell;
            }
        }
        auto placeOf = [](const std::vector<std::string>& in, const std::string& n) {  // from 1; 0: not there
            const auto it = std::find_if(in.begin(), in.end(), [&](const std::string& o) { return LowerOf(o) == LowerOf(n); });
            return it == in.end() ? size_t{0} : static_cast<size_t>(it - in.begin()) + 1;
        };

        // Every active plugin, not only the masters. For a grid each plugin's cell there is read into the one cell, in load order, and the
        // last one's FormID stays: when it is another than this plugin's, its references there are skipped. For a world the first persistent
        // cell read stays: what the run put into another one is dropped. `early` is the other end of the places the plugin may get: what is
        // lost at one end only has to be told, and so has a grid loss that was there before the run (a plugin that was flagged already).
        if (!order.empty() && (!cells.empty() || !worldCells.empty())) {
            const std::string me = LowerOf(b->nameUtf8());
            std::set<std::string> worldOwners;
            for (const auto& [place, cell] : cells) worldOwners.insert(std::get<0>(place));
            for (const auto& [world, cell] : worldCells) worldOwners.insert(world.first);
            using Form = std::pair<std::string, uint32_t>;
            struct Other {
                std::string name;
                std::map<std::tuple<std::string, uint32_t, int32_t, int32_t>, Form> cells;
                std::map<Form, Form> worldCells;
            };
            std::vector<Other> all(order.size());
            std::atomic<size_t> next{0};
            auto work = [&] {
                for (size_t i; (i = next++) < order.size();) {
                    Other& o = all[i];
                    o.name = order[i];
                    const auto h = std::find_if(headers.begin(), headers.end(), [&](const EsmifyHeader& x) { return LowerOf(x.name) == LowerOf(o.name); });
                    if (LowerOf(o.name) == me || h == headers.end() || !h->readable) continue;
                    if (!worldOwners.count(LowerOf(o.name)) && std::none_of(h->masters.begin(), h->masters.end(), [&](const std::string& x) { return worldOwners.count(LowerOf(x)) != 0; })) continue;
                    std::string e;
                    const auto p = Plugin::Open(h->path, catalog, &e);
                    if (!p) continue;  // (the analysis has said so)
                    std::vector<std::string> owners = p->mastersUtf8();
                    owners.push_back(p->nameUtf8());
                    for (auto& x : owners) x = LowerOf(x);
                    const CellsOf theirs = ReadCells(*p);
                    for (const auto& [place, cell] : theirs.grid) {
                        const Form w = key(owners, std::get<0>(place));
                        const std::tuple<std::string, uint32_t, int32_t, int32_t> at{w.first, w.second, std::get<1>(place), std::get<2>(place)};
                        if (cells.count(at)) o.cells[at] = key(owners, cell);
                    }
                    for (const auto& [world, cell] : theirs.persistent)
                        if (worldCells.count(key(owners, world))) o.worldCells.emplace(key(owners, world), key(owners, cell));
                }
            };
            std::vector<std::thread> pool;
            for (size_t t = 1; t < std::min<size_t>(order.size(), std::max(1u, std::min(16u, std::thread::hardware_concurrency()))); ++t) pool.emplace_back(work);
            work();
            for (auto& t : pool) t.join();

            auto told = [&](const std::string& form, const std::string& plugin) {
                return std::any_of(plan.items.begin(), plan.items.end(), [&](const EsmifyItem& i) { return i.rule == "E-21" && i.form == form && i.what.find(plugin) != std::string::npos; });
            };
            const std::string low = LowerOf(a->nameUtf8());
            const std::string end = low.size() > 4 ? low.substr(low.size() - 4) : std::string();
            const bool flaggedBefore = (a->header().flags & 1) || end == ".esm" || end == ".esl";
            std::set<uint32_t> filled;  // the persistent cells the run put references into
            for (uint32_t id : after.order)
                if (moved(id) && !after.around[after.nodeOf.at(id)].empty()) filled.insert(after.around[after.nodeOf.at(id)].back().label);
            std::vector<const std::vector<std::string>*> orders{&order};
            if (!early.empty()) orders.push_back(&early);
            // Who takes it, in each of the orders ("" nobody): in all of them it is lost, in one it may be.
            std::map<uint32_t, std::vector<std::string>> gridLost, worldLost;  // cell ->
            std::map<uint32_t, std::set<std::string>> worldForms;              // a persistent cell -> its world, as the plan names it
            for (const auto* in : orders) {
                const size_t mine = placeOf(*in, me);
                if (!mine) {
                    v.problems.push_back("the plugin has no place in the load order it was checked against");
                    break;
                }
                std::vector<size_t> at;
                for (const Other& o : all) at.push_back(placeOf(*in, o.name));
                for (const auto& [place, cell] : cells) {
                    size_t last = SIZE_MAX, lastAt = mine;
                    for (size_t i = 0; i < all.size(); ++i)
                        if (at[i] > lastAt && all[i].cells.count(place)) last = i, lastAt = at[i];
                    if (last != SIZE_MAX && all[last].cells.at(place) != key(mineOwners, cell)) gridLost[cell].push_back(all[last].name);
                }
                for (const auto& [world, cell] : worldCells) {
                    if (!filled.count(cell)) continue;
                    size_t first = SIZE_MAX, firstAt = mine;
                    for (size_t i = 0; i < all.size(); ++i)
                        if (at[i] && at[i] < firstAt && all[i].worldCells.count(world)) first = i, firstAt = at[i];
                    if (first == SIZE_MAX || all[first].worldCells.at(world) == key(mineOwners, cell)) continue;
                    worldLost[cell].push_back(all[first].name);
                    for (uint32_t i = 0; i < mineOwners.size(); ++i)
                        if (mineOwners[i] == world.first) worldForms[cell].insert(b->FormKey(i << 24 | world.second));
                }
            }
            for (const auto& [cell, who] : gridLost)
                if ((who.size() == orders.size() && !flaggedBefore) || !told(b->FormKey(cell), who.front()))
                    problem(cell, "a cell where " + who.front() + ", which loads after it, has another: the game would not read the references of this one");
            for (const auto& [cell, who] : worldLost)
                if (who.size() == orders.size() || std::none_of(worldForms[cell].begin(), worldForms[cell].end(), [&](const std::string& w) { return told(w, who.front()); }))
                    problem(cell, "a persistent cell where " + who.front() + ", which loads before it, has another: the game would drop the references put into this one");
        }

        // In load order: the first master with a persistent cell for a world decides.
        std::vector<std::string> inOrder = masters;
        std::stable_sort(inOrder.begin(), inOrder.end(), [&](const std::string& x, const std::string& y) {
            auto at = [&](const std::string& n) { return std::find_if(order.begin(), order.end(), [&](const std::string& o) { return LowerOf(o) == LowerOf(n); }) - order.begin(); };
            return at(x) < at(y);
        });
        std::set<std::pair<std::string, uint32_t>> decided;
        for (const auto& m : inOrder) {
            if (temporary.empty() && cells.empty() && worldCells.empty()) break;
            const auto h = std::find_if(headers.begin(), headers.end(), [&](const EsmifyHeader& x) { return LowerOf(x.name) == LowerOf(m); });
            const auto p = h == headers.end() ? nullptr : Plugin::Open(h->path, catalog, &why);
            if (!p) {
                v.problems.push_back(m + ": a master that does not read, so its persistent references are not known");
                continue;
            }
            std::vector<std::string> owners = p->mastersUtf8();
            owners.push_back(p->nameUtf8());
            for (auto& o : owners) o = LowerOf(o);
            if (!cells.empty() || !worldCells.empty()) {
                const CellsOf theirs = ReadCells(*p);
                for (const auto& [world, cell] : theirs.persistent) {
                    if (!order.empty() && !placeOf(order, m)) break;  // not active: it is not read
                    const auto w = key(owners, world);
                    const auto c = worldCells.find(w);
                    if (c != worldCells.end() && decided.insert(w).second && key(mineOwners, c->second) != key(owners, cell))
                        problem(c->second, "a persistent cell where " + m + " has another, which is read first: the game would drop this one with the references in it");
                }
                for (const auto& [place, cell] : theirs.grid) {
                    const auto w = key(owners, std::get<0>(place));
                    const auto c = cells.find({w.first, w.second, std::get<1>(place), std::get<2>(place)});
                    if (c != cells.end() && key(mineOwners, c->second) != key(owners, cell)) problem(c->second, "a cell where " + m + " has another: the game would read the references of only one of them");
                }
            }
            for (const Record& r : p->records()) {
                if (!Placed(r.type) || !(r.flags & 0x400)) continue;
                const auto it = temporary.find({owners[std::min<size_t>(r.formId >> 24, owners.size() - 1)], r.formId & 0xFFFFFF});
                if (it != temporary.end()) problem(it->second, "a temporary change of a reference that is persistent in " + m + ": the game would ignore it");
            }
        }
    }

    // The game's reading of the file.
    CheckReading(after, true, &v);
    return v;
}

}  // namespace skqe::edit
