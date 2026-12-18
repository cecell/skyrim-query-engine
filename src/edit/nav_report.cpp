#include "edit/nav_report.h"
#include "side_files.h"

#include "platform/platform.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <set>

#include "edit/nav_overlap.h"

namespace skqe::edit::navreport {

using navscan::NavCache;
using navscan::NavWorld;
namespace ni = navint;

namespace {

std::string CsvEsc(const std::string& s) {
    bool q = false;
    for (char c : s) q = q || c == ',' || c == '"' || c == '\n' || c == '\r';
    if (!q) return s;
    std::string o = "\"";
    for (char c : s) {
        if (c == '"') o += '"';
        o += c == '\n' || c == '\r' ? ' ' : c;
    }
    return o + "\"";
}

std::string Num(double d) {
    char b[48];
    std::snprintf(b, sizeof(b), "%.4g", d);
    return b;
}

struct Table {
    FILE* f = nullptr;
    bool Open(const std::filesystem::path& p, const char* header) {
        f = skqe::platform::OpenFile(p, "wb");
        if (!f) return false;
        std::fputs(header, f);
        std::fputc('\n', f);
        return true;
    }
    void Row(const std::vector<std::string>& cols) {
        std::string line;
        for (size_t i = 0; i < cols.size(); ++i) line += (i ? "," : "") + CsvEsc(cols[i]);
        line += '\n';
        std::fwrite(line.data(), 1, line.size(), f);
    }
    ~Table() {
        if (f) std::fclose(f);
    }
};

// Where a navmesh is: an exterior cell of a world, or an interior cell.
struct Pos {
    bool known = false, exterior = false;
    bool gridKnown = false;  // exterior: the grid position is known (a CELL record of the world, else the navmesh's own key or its info entry)
    std::string world, cell;
    int gx = 0, gy = 0;
    std::string Text() const {
        if (!known) return "unresolved";
        if (!exterior) return "interior " + cell;
        if (!gridKnown) return "world " + world + " (grid unknown)";
        return "world " + world + " " + std::to_string(gx) + "," + std::to_string(gy);
    }
};

// unknown_position and unresolved are listed with the non-adjoining ones but are not claims about distance.
bool NonAdjoining(const std::string& cls) { return cls == "diagonal" || cls == "dist2plus" || cls == "other_world" || cls == "interior_exterior" || cls == "interior_other_cell"; }

std::string Classify(const Pos& a, const Pos& b) {
    if (!a.known || !b.known) return "unresolved";
    if (a.exterior && b.exterior) {
        if (a.world != b.world) return "other_world";
        if (!a.gridKnown || !b.gridKnown) return "unknown_position";  // no CELL record of the world has a grid position for one of them
        const int dx = std::abs(a.gx - b.gx), dy = std::abs(a.gy - b.gy);
        if (dx == 0 && dy == 0) return "same_cell";
        if (dx + dy == 1) return "adjoining_orth";
        if (dx == 1 && dy == 1) return "diagonal";
        return "dist2plus";
    }
    if (a.exterior != b.exterior) return "interior_exterior";
    return a.cell == b.cell ? "same_cell" : "interior_other_cell";
}

}  // namespace

struct Report::Impl {
    NavCache& cache;
    Config cfg;
    bool ok = false;
    std::string error;
    Table plugins, i1, i2, i3, i4, i5, findings, counts;
    std::map<std::string, uint64_t> totals;

    Impl(NavCache& c, const Config& g) : cache(c), cfg(g) {}

    bool Init() {
        std::error_code ec;
        std::filesystem::create_directories(cfg.outDir, ec);
        const std::filesystem::path d(cfg.outDir);
        // Every table is checked before any is opened: a refusal leaves the folder as it was.
        struct Item {
            Table* t;
            const wchar_t* name;
            std::string header;
        };
        const std::vector<Item> items = {
            {&plugins, L"plugins.csv", "plugin,masters_missing,own_navmeshes,own_nvmi,note"},
            {&i1, L"item1_navi_connections.csv", "plugin,navmesh,cell,target,target_cell,class,list"},
            {&i2, L"item2_portals.csv", "plugin,navmesh,cell,target,target_cell,class,link_type,target_triangle"},
            {&i3, L"item3_empty_navmeshes.csv", "plugin,navmesh,cell,reason,vertices,triangles"},
            {&i4, L"item4_disconnected_parts.csv", "plugin,navmesh,cell,parts,triangles_per_part,portals_per_part,vertex_components,ck_would_split,blocking_open_slot_shared_pair,blocking_slot_without_pair,blocking_same_direction"},
            {&i5, L"item5_overlaps.csv", "plugin,scope,cell,navmesh_a,navmesh_b,part_a,part_b,own_a,own_b,tris_a,tris_b,verts_a,verts_b,"
                     "ab_inxy,ab_w1,ab_w2,ab_w8,ab_w16,ab_w64,ba_inxy,ba_w1,ba_w2,ba_w8,ba_w16,ba_w64,"
                     "a_xy_pct,a_w1_pct,a_w2_pct,a_w8_pct,a_w16_pct,a_w64_pct,b_xy_pct,b_w1_pct,b_w2_pct,b_w8_pct,b_w16_pct,b_w64_pct,"
                     "mean_gap,max_gap,class"},
            {&findings, L"findings.csv", "plugin,rule,navmesh,cell,triangle,edge,triangle2,edge2,other,what"},
            {&counts, L"counts.csv", "plugin,counter,value"},
        };
        std::vector<std::pair<std::wstring, std::string>> files = {{(d / L"totals.csv").wstring(), "counter,value"}};
        for (const auto& i : items) files.emplace_back((d / i.name).wstring(), i.header);
        std::string why;
        ok = skqe::MayWriteTables(files, &why);
        for (size_t i = 0; ok && i < items.size(); ++i) ok = items[i].t->Open(d / items[i].name, items[i].header.c_str());
        if (!ok) error = why.empty() ? "cannot write the tables in " + std::filesystem::path(cfg.outDir).string() : why;
        return ok;
    }

    Pos PosOfInfo(const navfin::Nvmi& e) {
        Pos p;
        p.known = true;
        p.exterior = e.world != 0;
        if (p.exterior) p.world = cache.Text(e.world), p.gx = e.gx, p.gy = e.gy, p.gridKnown = true;
        else p.cell = cache.Text(e.cell);
        return p;
    }

    Pos PosOfNav(NavWorld& w, const std::string& key) {
        Pos p;
        const NavWorld::NavRef* r = w.Ref(key);
        if (r && r->cellKnown) {
            p.known = true;
            p.exterior = r->exterior;
            p.world = r->worldKey, p.cell = r->cellKey, p.gx = r->gx, p.gy = r->gy;
            p.gridKnown = r->gridKnown;
            if (p.exterior && !p.gridKnown) {
                // No CELL record of the world gives the position: the navmesh's own pathing key, else its info entry, hold it.
                if (const navfin::Nav* nv = w.NavOf(key); nv && nv->exterior) p.gx = nv->gx, p.gy = nv->gy, p.gridKnown = true;
                else if (const navfin::Nvmi* e = w.InfoOf(key); e && e->world != 0) p.gx = e->gx, p.gy = e->gy, p.gridKnown = true;
            }
            return p;
        }
        if (const navfin::Nvmi* e = w.InfoOf(key)) return PosOfInfo(*e);
        return p;
    }

    // --- the screens and exact areas of two triangle sets ---------------------------------------------------------------
    struct Side {
        const navfin::Nav* nav = nullptr;
        std::vector<uint32_t> tris;
        std::unique_ptr<ni::TriGrid> grid;
        double box[4] = {0, 0, 0, 0};
        bool hasBox = false;
        void Init(const navfin::Nav* n, std::vector<uint32_t> t) {
            nav = n;
            tris = std::move(t);
            grid = std::make_unique<ni::TriGrid>(*n, tris, false);
            hasBox = ni::BoxXY(*n, tris, &box[0], &box[1], &box[2], &box[3]);
        }
    };

    struct Compared {
        bool flagged = false;
        std::string cls;
        ni::Screen ab, ba;
        ni::Exact eab, eba;
    };

    Compared Compare(const Side& a, const Side& b) {
        Compared c;
        if (!a.hasBox || !b.hasBox || a.box[2] < b.box[0] || b.box[2] < a.box[0] || a.box[3] < b.box[1] || b.box[3] < a.box[1]) return c;
        c.ab = ni::ScreenVertices(*a.nav, a.tris, *b.nav, *b.grid);
        c.ba = ni::ScreenVertices(*b.nav, b.tris, *a.nav, *a.grid);
        // No vertex of either lies over the other and no triangle crosses one of the other's: the pair does not overlap.
        if (c.ab.inXY == 0 && c.ba.inXY == 0 && !ni::PlanOverlap(*a.nav, a.tris, *b.nav, *b.grid)) return c;
        c.flagged = true;
        c.eab = ni::ExactOverlap(*a.nav, a.tris, *b.nav, *b.grid);
        c.eba = ni::ExactOverlap(*b.nav, b.tris, *a.nav, *a.grid);
        const double xy = std::max(c.eab.xyArea, c.eba.xyArea);
        if (xy < 1.0) {
            c.cls = "touching";
            return c;
        }
        auto frac = [](double part, double whole) { return whole > 0 ? part / whole : 0.0; };
        if (ni::SameVertexSet(*a.nav, a.tris, *b.nav, b.tris)) c.cls = "exact_copy";
        else if (frac(c.eab.within[1], c.eab.planArea) >= 0.9 && frac(c.eba.within[1], c.eba.planArea) >= 0.9) c.cls = "near_duplicate";
        else if (frac(c.eab.within[kLevelsIndex64()], c.eab.xyArea) < 0.05 && frac(c.eba.within[kLevelsIndex64()], c.eba.xyArea) < 0.05) c.cls = "stacked_layer";
        else c.cls = "partial_overlap";
        return c;
    }
    static int kLevelsIndex64() { return ni::kLevels - 1; }

    void Count(std::map<std::string, uint64_t>* per, const std::string& k, uint64_t n = 1) {
        (*per)[k] += n;
        totals[k] += n;
    }

    void WriteOverlapRow(const std::string& plugin, const char* scope, const std::string& cell, const std::string& na, const std::string& nb, int ia, int ib, bool ownA, bool ownB, const Side& a, const Side& b,
                         const Compared& c) {
        auto pct = [](double part, double whole) { return whole > 0 ? Num(100.0 * part / whole) : std::string("0"); };
        std::vector<std::string> row = {plugin, scope, cell, na, nb, ia < 0 ? "" : std::to_string(ia), ib < 0 ? "" : std::to_string(ib), ownA ? "1" : "0", ownB ? "1" : "0", std::to_string(a.tris.size()),
                                        std::to_string(b.tris.size()), std::to_string(c.ab.vertices), std::to_string(c.ba.vertices)};
        for (const ni::Screen* s : {&c.ab, &c.ba}) {
            row.push_back(std::to_string(s->inXY));
            for (int l = 0; l < ni::kLevels; ++l)
                row.push_back(std::to_string(s->within[l]));
        }
        const bool exact = c.eab.planArea > 0 || c.eba.planArea > 0;
        for (const ni::Exact* e : {&c.eab, &c.eba}) {
            row.push_back(exact ? pct(e->xyArea, e->planArea) : "");
            for (int l = 0; l < ni::kLevels; ++l) row.push_back(exact ? pct(e->within[l], e->planArea) : "");
        }
        row.push_back(exact ? Num((c.eab.meanGap + c.eba.meanGap) / 2) : "");
        row.push_back(exact ? Num(std::max(c.eab.maxGap, c.eba.maxGap)) : "");
        row.push_back(c.cls);
        i5.Row(row);
    }

    void Overlaps(NavWorld& w, size_t idx, const std::string& plugin, std::map<std::string, uint64_t>* per) {
        NavCache::Loaded* me = w.members()[idx];
        std::set<std::string> cells;
        std::set<std::string> ownKeys;
        for (const navfin::ScanNav& sn : me->scan->navs) {
            if (sn.deleted || !sn.hasNvnm) continue;
            const NavWorld::NavRef* r = w.Ref(sn.key);
            if (!r || !r->live || r->file != me || r->flag80) continue;  // a navmesh flagged 0x80000000 is no overlap partner
            ownKeys.insert(sn.key);
            if (!r->cellKey.empty()) cells.insert(r->cellKey);
        }
        for (const std::string& cell : cells) {
            std::vector<std::string> keys;
            for (const std::string& k : w.NavsOfCell(cell))
                if (const NavWorld::NavRef* kr = w.Ref(k); kr && !kr->flag80) keys.push_back(k);
            if (keys.size() < 2 || cell == "skyrim.esm:000025") continue;  // 25: the generation scratch cell
            if (keys.size() > cfg.maxNavsPerCell) {
                Count(per, "i5.cells_skipped_big");
                continue;
            }
            std::vector<std::unique_ptr<Side>> sides(keys.size());
            auto side = [&](size_t i) -> Side* {
                if (!sides[i]) {
                    const navfin::Nav* n = w.NavOf(keys[i]);
                    if (!n) return nullptr;
                    std::vector<uint32_t> all;
                    for (size_t t = 0; t < n->tris.size(); ++t) all.push_back(static_cast<uint32_t>(t));
                    sides[i] = std::make_unique<Side>();
                    sides[i]->Init(n, std::move(all));
                }
                return sides[i].get();
            };
            const std::string cellText = w.CellText(cell);
            for (size_t i = 0; i < keys.size(); ++i)
                for (size_t j = i + 1; j < keys.size(); ++j) {
                    const bool oa = ownKeys.count(keys[i]) != 0, ob = ownKeys.count(keys[j]) != 0;
                    if (!oa && !ob) continue;
                    Side *a = side(i), *b = side(j);
                    if (!a || !b) continue;
                    Count(per, "i5.nav_pairs_checked");
                    const Compared c = Compare(*a, *b);
                    if (!c.flagged) continue;
                    Count(per, "i5.nav_pairs_flagged");
                    Count(per, "i5.nav_pair." + c.cls);
                    if (c.cls != "touching") WriteOverlapRow(plugin, "navmesh_pair", cellText, cache.Proper(keys[i]), cache.Proper(keys[j]), -1, -1, oa, ob, *a, *b, c);
                }
        }
        // Disconnected parts of one navmesh against one another.
        for (const std::string& key : ownKeys) {
            const navfin::Nav* n = w.NavOf(key);
            if (!n) continue;
            const std::vector<std::vector<uint32_t>> isl = navfin::DisconnectedParts(*n);
            if (isl.size() < 2) continue;
            if (isl.size() > cfg.maxParts) {
                Count(per, "i5.navmeshes_skipped_many_parts");
                continue;
            }
            std::vector<Side> sides(isl.size());
            for (size_t k = 0; k < isl.size(); ++k) sides[k].Init(n, isl[k]);
            const NavWorld::NavRef* r = w.Ref(key);
            const std::string cellText = w.CellText(r->cellKey);
            for (size_t a = 0; a < isl.size(); ++a)
                for (size_t b = a + 1; b < isl.size(); ++b) {
                    Count(per, "i5.part_pairs_checked");
                    const Compared c = Compare(sides[a], sides[b]);
                    if (!c.flagged) continue;
                    Count(per, "i5.part_pairs_flagged");
                    Count(per, "i5.part_pair." + c.cls);
                    if (c.cls != "touching") WriteOverlapRow(plugin, "part_pair", cellText, cache.Proper(key), cache.Proper(key), static_cast<int>(a), static_cast<int>(b), true, true, sides[a], sides[b], c);
                }
        }
    }

    bool AddPlugin(const std::wstring& path, std::string* why) {
        if (!ok) {
            if (why) *why = "the tables cannot be written";
            return false;
        }
        {
            const size_t slash = path.find_last_of(L"\\/");
            cache.SetLocalDir(slash == std::wstring::npos ? std::wstring() : path.substr(0, slash));
        }
        NavCache::Loaded* me = cache.Open(path, why);
        if (!me) return false;
        const std::string plugin = me->name;
        std::map<std::string, uint64_t> per;
        std::vector<std::string> missing;
        std::vector<NavCache::Loaded*> chain = cache.Chain(me, &missing);
        std::string ambiguous;
        for (const std::string& a : cache.TakeAmbiguous()) ambiguous += (ambiguous.empty() ? "" : "; ") + a;
        NavWorld w(cache, chain);
        if (ambiguous.empty()) ambiguous = w.ambiguity();
        if (!ambiguous.empty()) {
            // Plugins are identified by path; two files of one name in one world cannot be told apart by their FormIDs: not judged, said.
            Count(&per, "plugins_ambiguous");
            plugins.Row({plugin, "", "", "", "not judged, ambiguous file name: " + ambiguous});
            for (const auto& [k, v] : per) counts.Row({plugin, k, std::to_string(v)});
            std::fflush(plugins.f), std::fflush(counts.f);
            cache.Release(me);
            cache.ClearLocal();
            return true;
        }
        const size_t idx = chain.size() - 1;
        std::string note;
        std::string miss;
        for (const std::string& m : missing) miss += (miss.empty() ? "" : ";") + m;
        if (!missing.empty()) Count(&per, "plugins_with_missing_masters");

        uint64_t ownNavs = 0;
        for (const navfin::ScanNav& sn : me->scan->navs) ownNavs += 1, (void)sn;
        Count(&per, "own.navmeshes", ownNavs);
        Count(&per, "own.nvmi", me->scan->nvmi.size());

        // Item 1: connections in the info map.
        for (const navfin::ScanNvmi& se : me->scan->nvmi) {
            const navfin::Nvmi* e = cache.NvmiOf(me, se.sub);
            if (!e) continue;
            Pos a = PosOfNav(w, se.key);
            if (!a.known) a = PosOfInfo(*e);
            std::set<navfin::Handle> seen;
            bool any = false;
            for (int list = 0; list < 2; ++list) {
                for (navfin::Handle t : list == 0 ? e->edge : e->prefEdge) {
                    if (!t || !seen.insert(t).second) continue;
                    const bool inBoth = list == 0 ? std::find(e->prefEdge.begin(), e->prefEdge.end(), t) != e->prefEdge.end() : false;
                    const Pos b = PosOfNav(w, cache.Text(t));
                    const std::string cls = Classify(a, b);
                    Count(&per, "i1." + cls);
                    if (NonAdjoining(cls) || cls == "unresolved" || cls == "unknown_position") {
                        any = any || NonAdjoining(cls);
                        i1.Row({plugin, cache.Proper(se.key), a.Text(), cache.Proper(t), b.Text(), cls, list == 1 ? "pref" : inBoth ? "both" : "edge"});
                    }
                }
            }
            if (any) Count(&per, "i1.entries_with_nonadjoining");
        }

        // Items 2 to 4: the navmeshes the plugin holds.
        for (const navfin::ScanNav& sn : me->scan->navs) {
            const Pos here = PosOfNav(w, sn.key);
            const std::string cellText = w.CellText(sn.cellKey);
            const std::string navText = cache.Proper(sn.key);
            if (sn.deleted) {
                Count(&per, "i3.deleted");
                i3.Row({plugin, navText, cellText, "deleted", "", ""});
                continue;
            }
            if (!sn.hasNvnm) {
                Count(&per, "i3.no_nvnm");
                i3.Row({plugin, navText, cellText, "no NVNM", "", ""});
                continue;
            }
            const navfin::Nav* nav = cache.NavOf(me, sn.stored, nullptr);
            if (!nav) {
                Count(&per, "i3.undecodable");
                i3.Row({plugin, navText, cellText, "NVNM does not decode", "", ""});
                continue;
            }
            Count(&per, "own.live_navmeshes");
            if (nav->verts.empty() || nav->tris.empty()) {
                std::string reason;
                if (nav->verts.empty()) Count(&per, "i3.zero_vertices"), reason += "zero vertices";
                if (nav->tris.empty()) Count(&per, "i3.zero_triangles"), reason += std::string(reason.empty() ? "" : ", ") + "zero triangles";
                i3.Row({plugin, navText, cellText, reason, std::to_string(nav->verts.size()), std::to_string(nav->tris.size())});
            }
            // Item 2: portals to navmeshes in cells that do not touch.
            {
                std::set<navfin::Handle> seen;
                bool any = false;
                for (const navfin::ELink& l : nav->links) {
                    if (!l.nav || !seen.insert(l.nav).second) continue;
                    const Pos b = PosOfNav(w, cache.Text(l.nav));
                    const std::string cls = Classify(here, b);
                    Count(&per, "i2." + cls);
                    if (NonAdjoining(cls) || cls == "unresolved" || cls == "unknown_position") {
                        any = any || NonAdjoining(cls);
                        i2.Row({plugin, navText, here.Text(), cache.Proper(l.nav), b.Text(), cls, std::to_string(l.type), std::to_string(l.tri)});
                    }
                }
                if (any) Count(&per, "i2.navmeshes_with_nonadjoining");
            }
            // Item 4: disconnected parts.
            if (!nav->tris.empty()) {
                const std::vector<std::vector<uint32_t>> isl = navfin::DisconnectedParts(*nav);
                Count(&per, "i4.navmeshes_with_triangles");
                // Components by shared vertex (any one vertex joins).
                std::vector<size_t> parent(nav->verts.size() + 1);
                for (size_t i = 0; i < parent.size(); ++i) parent[i] = i;
                auto find = [&](size_t x) {
                    while (parent[x] != x) x = parent[x] = parent[parent[x]];
                    return x;
                };
                for (const navfin::Tri& t : nav->tris)
                    for (int k = 1; k < 3; ++k)
                        if (t.v[0] < nav->verts.size() && t.v[k] < nav->verts.size()) parent[find(t.v[0])] = find(t.v[k]);
                std::set<size_t> comps;
                for (const navfin::Tri& t : nav->tris)
                    if (t.v[0] < nav->verts.size()) comps.insert(find(t.v[0]));
                // The Creation Kit splits disconnected parts at save only in a navmesh with no inconsistent edge.
                const navfin::SplitGate gate = navfin::CheckSplitGate(*nav);
                if (!gate.wouldSplit) Count(&per, isl.size() >= 2 ? "i4.multi_part_blocked" : "i4.single_part_blocked");
                if (isl.size() < 2) Count(&per, "i4.single_part");
                if (isl.size() >= 2) {
                    Count(&per, "i4.multi_part");
                    Count(&per, gate.wouldSplit ? "i4.multi_part_ck_would_split" : "i4.multi_part_ck_would_not_split");
                    if (gate.openSlotSharedPair) Count(&per, "i4.multi_part_blocked_open_slot_shared_pair");
                    if (gate.slotWithoutPair) Count(&per, "i4.multi_part_blocked_slot_without_pair");
                    if (gate.sameDirection) Count(&per, "i4.multi_part_blocked_same_direction");
                    std::string tris, portals;
                    int withPortals = 0;
                    for (size_t k = 0; k < isl.size(); ++k) {
                        int p = 0;
                        for (uint32_t t : isl[k])
                            for (int e = 0; e < 3; ++e)
                                if (nav->tris[t].Link(e) && nav->tris[t].slot[e] < nav->links.size()) ++p;
                        withPortals += p > 0;
                        tris += (k ? ";" : "") + std::to_string(isl[k].size());
                        portals += (k ? ";" : "") + std::to_string(p);
                    }
                    Count(&per, withPortals == 0 ? "i4.multi_part_portals0" : withPortals == 1 ? "i4.multi_part_portals1" : "i4.multi_part_portals2plus");
                    i4.Row({plugin, navText, cellText, std::to_string(isl.size()), tris, portals, std::to_string(comps.size()), gate.wouldSplit ? "yes" : "no", std::to_string(gate.openSlotSharedPair), std::to_string(gate.slotWithoutPair), std::to_string(gate.sameDirection)});
                }
                if (comps.size() >= 2) Count(&per, "i4.multi_vertex_component");
            }
        }

        // Item 5: overlap.
        if (cfg.overlap) Overlaps(w, idx, plugin, &per);

        // Item 6: the rules.
        if (cfg.rules) {
            navscan::Options opt;
            std::set<std::string> miss2(missing.begin(), missing.end());
            opt.enabled = [&](const std::string& id) {
                const int n = std::atoi(id.c_str() + 7);
                if (n < 18) return false;
                return missing.empty() || n < 24 || n == 37 || n == 38 || n >= 41;
            };
            std::vector<navscan::Finding> fs;
            w.CheckMember(idx, opt, &fs);
            std::map<std::string, uint64_t> shown;
            for (const navscan::Finding& f : fs) {
                Count(&per, "rule." + f.rule, f.count);  // exact: a row can stand for many (the closing row of a capped list)
                if (shown[f.rule]++ >= cfg.findingCap) continue;
                findings.Row({plugin, f.rule, f.nav, f.cell, std::to_string(f.tri), std::to_string(f.edge), std::to_string(f.tri2), std::to_string(f.edge2), f.other, f.what});
            }
        }

        plugins.Row({plugin, miss, std::to_string(ownNavs), std::to_string(me->scan->nvmi.size()), note});
        for (const auto& [k, v] : per) counts.Row({plugin, k, std::to_string(v)});
        std::fflush(plugins.f), std::fflush(counts.f), std::fflush(findings.f), std::fflush(i1.f), std::fflush(i2.f), std::fflush(i3.f), std::fflush(i4.f), std::fflush(i5.f);
        cache.Release(me);
        cache.ClearLocal();
        return true;
    }
};

Report::Report(NavCache& cache, const Config& cfg) : impl_(new Impl(cache, cfg)) { impl_->Init(); }
Report::~Report() = default;
bool Report::ok() const { return impl_->ok; }
const std::string& Report::error() const { return impl_->error; }
bool Report::AddPlugin(const std::wstring& path, std::string* why) { return impl_->AddPlugin(path, why); }
const std::map<std::string, uint64_t>& Report::totals() const { return impl_->totals; }

void Report::Finish() {
    FILE* f = nullptr;
    const std::filesystem::path p = std::filesystem::path(impl_->cfg.outDir) / L"totals.csv";
    f = skqe::platform::OpenFile(p, "wb");
    if (!f) return;
    std::fputs("counter,value\n", f);
    for (const auto& [k, v] : impl_->totals) std::fprintf(f, "%s,%llu\n", k.c_str(), static_cast<unsigned long long>(v));
    std::fclose(f);
}

}  // namespace skqe::edit::navreport
