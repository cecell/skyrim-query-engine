#include "edit/nav_nvpp.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <deque>
#include <set>
#include <tuple>
#include <unordered_map>
#include <unordered_set>

namespace skqe::edit::navnvpp {

namespace {
uint32_t U32At(const uint8_t* p) { return p[0] | p[1] << 8 | p[2] << 16 | static_cast<uint32_t>(p[3]) << 24; }
void PutU32(Bytes* b, uint32_t v) {
    for (int i = 0; i < 4; ++i) b->push_back(static_cast<uint8_t>(v >> (8 * i)));
}
}  // namespace

bool Parse(const uint8_t* d, size_t n, const std::function<std::string(uint32_t)>& keyOf, Nvpp* out, std::string* why) {
    *out = Nvpp();
    auto fail = [&](const char* m) {
        if (why) *why = m;
        return false;
    };
    size_t p = 0;
    if (n < 4) return fail("the NVPP is shorter than its path count");
    const uint32_t paths = U32At(d);
    p = 4;
    if (static_cast<uint64_t>(paths) * 4 > n - p) return fail("the path count runs past the data");
    out->paths.resize(paths);
    for (uint32_t i = 0; i < paths; ++i) {
        if (p + 4 > n) return fail("a path runs past the data");
        const uint32_t c = U32At(d + p);
        p += 4;
        if (static_cast<uint64_t>(c) * 4 > n - p) return fail("a path runs past the data");
        out->paths[i].resize(c);
        for (uint32_t k = 0; k < c; ++k, p += 4) {
            Step& s = out->paths[i][k];
            s.raw = U32At(d + p);
            s.key = keyOf(s.raw);
        }
    }
    if (p + 4 > n) return fail("the NVPP has no marker count");
    const uint32_t markers = U32At(d + p);
    p += 4;
    if (static_cast<uint64_t>(markers) * 8 > n - p) return fail("the marker list runs past the data");
    out->markers.resize(markers);
    for (uint32_t i = 0; i < markers; ++i, p += 8) {
        Marker& m = out->markers[i];
        m.nav.raw = U32At(d + p);
        m.nav.key = keyOf(m.nav.raw);
        m.index = U32At(d + p + 4);
    }
    if (p != n) return fail("bytes trail the marker list");
    return true;
}

bool Serialize(const Nvpp& v, const std::function<bool(const std::string&, uint32_t*)>& storedOf, Bytes* out, std::string* why) {
    out->clear();
    auto stored = [&](const Step& s, uint32_t* r) {
        if (!s.added) {
            *r = s.raw;
            return true;
        }
        if (storedOf && storedOf(s.key, r)) return true;
        if (why) *why = s.key + " cannot be named by the plugin written";
        return false;
    };
    PutU32(out, static_cast<uint32_t>(v.paths.size()));
    for (const auto& path : v.paths) {
        PutU32(out, static_cast<uint32_t>(path.size()));
        for (const Step& s : path) {
            uint32_t r = 0;
            if (!stored(s, &r)) return false;
            PutU32(out, r);
        }
    }
    PutU32(out, static_cast<uint32_t>(v.markers.size()));
    for (const Marker& m : v.markers) {
        uint32_t r = 0;
        if (!stored(m.nav, &r)) return false;
        PutU32(out, r);
        PutU32(out, m.index);
    }
    return true;
}

bool IsGrid(const Nvpp& v, size_t* n) {
    const size_t N = v.markers.size();
    if (v.paths.size() != N * N) return false;
    std::vector<bool> seen(N, false);
    for (const Marker& m : v.markers) {
        if (m.index >= N || seen[m.index]) return false;
        seen[m.index] = true;
    }
    if (n) *n = N;
    return true;
}

bool PathEnds(const Nvpp& v, size_t idx, std::string* from, std::string* to) {
    size_t N = 0;
    if (!IsGrid(v, &N) || idx >= v.paths.size()) return false;
    const size_t i = idx / N, j = idx % N;
    for (const Marker& m : v.markers) {
        if (m.index == i) *from = m.nav.key;
        if (m.index == j) *to = m.nav.key;
    }
    return true;
}

const char* UseText(Use u) {
    switch (u) {
        case Use::Usable: return "usable";
        case Use::Invalid: return "not a record of the load order";
        case Use::NotNavmesh: return "not a navmesh record";
        case Use::Deleted: return "deleted";
        case Use::NoGeometry: return "a navmesh with no geometry";
        case Use::Dropped: return "dropped to the bottom of the world";
        case Use::NoLinks: return "a navmesh with no edge links";
    }
    return "";
}

bool BriefNvnm(const uint8_t* d, size_t n, Brief* out) {
    *out = Brief();
    if (n < 20) return false;
    const uint32_t nv = U32At(d + 16);
    size_t p = 20;
    if (static_cast<uint64_t>(nv) * 12 > n - p) return false;
    out->vertices = nv;
    std::vector<float> zs(nv);
    for (uint32_t i = 0; i < nv; ++i) {
        std::memcpy(&zs[i], d + p + static_cast<size_t>(i) * 12 + 8, 4);
        if (i == 0) out->minZ = out->maxZ = zs[0];
        out->minZ = std::min(out->minZ, zs[i]);
        out->maxZ = std::max(out->maxZ, zs[i]);
    }
    p += static_cast<size_t>(nv) * 12;
    if (p + 4 > n) return false;
    const uint32_t nt = U32At(d + p);
    p += 4;
    if (static_cast<uint64_t>(nt) * 16 > n - p) return false;
    out->triangles = nt;
    for (uint32_t t = 0; t < nt; ++t)
        for (int k = 0; k < 3; ++k) {
            const uint32_t vi = d[p + static_cast<size_t>(t) * 16 + 2 * k] | d[p + static_cast<size_t>(t) * 16 + 2 * k + 1] << 8;
            if (vi >= nv) continue;
            if (!out->anyUsed) out->usedMinZ = zs[vi], out->anyUsed = true;
            out->usedMinZ = std::min(out->usedMinZ, zs[vi]);
        }
    p += static_cast<size_t>(nt) * 16;
    if (p + 4 > n) return false;
    const uint32_t ne = U32At(d + p);
    p += 4;
    if (static_cast<uint64_t>(ne) * 10 > n - p) return false;
    out->linkNavs.reserve(ne);
    for (uint32_t i = 0; i < ne; ++i) out->linkNavs.push_back(U32At(d + p + static_cast<size_t>(i) * 10 + 4));
    out->ok = true;
    return true;
}

// --- judging -------------------------------------------------------------------------------------------------------------

std::vector<Problem> Problems(const Nvpp& v, Graph& g) {
    std::vector<Problem> out;
    std::map<std::string, size_t> at;
    std::map<std::string, Use> uses;
    auto useOf = [&](const std::string& k) {
        auto it = uses.find(k);
        if (it == uses.end()) it = uses.emplace(k, k.empty() ? Use::Invalid : g.UseOf(k)).first;
        return it->second;
    };
    auto get = [&](const std::string& k, Use u) -> Problem& {
        auto it = at.find(k);
        if (it == at.end()) {
            it = at.emplace(k, out.size()).first;
            out.push_back(Problem());
            out.back().key = k;
            out.back().use = u;
        }
        return out[it->second];
    };
    for (size_t i = 0; i < v.paths.size(); ++i) {
        std::set<std::string> done;
        for (const Step& s : v.paths[i]) {
            const Use u = useOf(s.key);
            if (u == Use::Usable || (u == Use::NoLinks && v.paths[i].size() == 1)) continue;
            if (!done.insert(s.key).second) continue;
            get(s.key, u).paths.push_back(i);
        }
    }
    for (const Marker& m : v.markers) {
        const Use u = useOf(m.nav.key);
        if (u == Use::Usable) continue;
        if (u == Use::NoLinks && !at.count(m.nav.key)) continue;
        get(m.nav.key, u).marker = true;
    }
    return out;
}

// --- hops ----------------------------------------------------------------------------------------------------------------

std::vector<Hop> UnlinkedHops(const Nvpp& v, Graph& g) {
    std::vector<Hop> out;
    std::map<std::pair<std::string, std::string>, size_t> at;
    std::map<std::string, Use> uses;
    auto useOf = [&](const std::string& k) {
        auto it = uses.find(k);
        if (it == uses.end()) it = uses.emplace(k, k.empty() ? Use::Invalid : g.UseOf(k)).first;
        return it->second;
    };
    for (size_t pi = 0; pi < v.paths.size(); ++pi) {
        const auto& path = v.paths[pi];
        for (size_t i = 0; i + 1 < path.size(); ++i) {
            const std::string& a = path[i].key;
            const std::string& b = path[i + 1].key;
            if (a == b || useOf(a) != Use::Usable || useOf(b) != Use::Usable) continue;
            const auto& o = g.Out(a);
            if (std::find(o.begin(), o.end(), b) != o.end()) continue;
            auto it = at.find({a, b});
            if (it == at.end()) {
                it = at.emplace(std::make_pair(a, b), out.size()).first;
                Hop h;
                h.a = a, h.b = b, h.firstAt = i;
                out.push_back(std::move(h));
            }
            std::vector<size_t>& ps = out[it->second].paths;
            if (ps.empty() || ps.back() != pi) ps.push_back(pi);
        }
    }
    return out;
}

// --- re-routing ----------------------------------------------------------------------------------------------------------

namespace {

struct Whole {
    std::vector<std::string> path;  // empty: none
    bool capped = false, blocked = false;
    size_t looked = 0;
};

struct Ctx {
    Graph& g;
    const RepairOptions& opt;
    bool allowNew;               // a step may name a navmesh that needs a new master (changed for a look-ahead only)
    bool sawBlock = false;       // a search skipped a navmesh because it needs a master that may not be added
    std::map<std::string, Use> uses;
    std::map<std::string, Graph::Name> names;
    // Interned navmeshes for the searches over the whole graph.
    struct Node {
        std::string key;
        Use use = Use::Usable;
        Graph::Name name = Graph::Name::Now;
        bool probed = false, outDone = false;
        std::vector<int> out;
    };
    std::unordered_map<std::string, int> ids;
    std::vector<Node> nodes;
    std::map<std::tuple<std::string, std::string, bool>, Whole> wholes;
    Ctx(Graph& gr, const RepairOptions& o) : g(gr), opt(o), allowNew(o.allowNewMasters) {}

    Use U(const std::string& k) {
        auto it = uses.find(k);
        if (it == uses.end()) it = uses.emplace(k, k.empty() ? Use::Invalid : g.UseOf(k)).first;
        return it->second;
    }
    Graph::Name N(const std::string& k) {
        auto it = names.find(k);
        if (it == names.end()) it = names.emplace(k, g.NameOf(k)).first;
        return it->second;
    }
    bool Nameable(const std::string& k) {
        const Graph::Name n = N(k);
        if (n == Graph::Name::Now) return true;
        if (n == Graph::Name::Master) {
            if (allowNew) return true;
            sawBlock = true;
        }
        return false;
    }
    bool Selected(const std::string& k) const { return !opt.only || opt.only->count(k) != 0; }
    // An unusable step the run has to deal with. A navmesh with no edge links on a path of one step is a marker with nowhere to go: not a step to re-route.
    bool Bad(const std::vector<Step>& path, size_t k) {
        const Use u = U(path[k].key);
        if (u == Use::Usable || !Selected(path[k].key)) return false;
        return !(u == Use::NoLinks && path.size() == 1);
    }
    bool Linked(const std::string& a, const std::string& b) {
        const auto& o = g.Out(a);
        return std::find(o.begin(), o.end(), b) != o.end();
    }
    int Id(const std::string& k) {
        auto it = ids.find(k);
        if (it != ids.end()) return it->second;
        const int i = static_cast<int>(nodes.size());
        ids.emplace(k, i);
        nodes.emplace_back();
        nodes.back().key = k;
        return i;
    }
    void Probe(int i) {
        if (nodes[static_cast<size_t>(i)].probed) return;
        const std::string key = nodes[static_cast<size_t>(i)].key;
        const Use u = U(key);
        const Graph::Name nm = N(key);
        Node& n = nodes[static_cast<size_t>(i)];
        n.probed = true, n.use = u, n.name = nm;
    }
    std::vector<int> Out(int i) {
        if (!nodes[static_cast<size_t>(i)].outDone) {
            const std::string key = nodes[static_cast<size_t>(i)].key;
            std::vector<int> o;
            for (const std::string& k : g.Out(key)) o.push_back(Id(k));
            nodes[static_cast<size_t>(i)].outDone = true;
            nodes[static_cast<size_t>(i)].out = std::move(o);
        }
        return nodes[static_cast<size_t>(i)].out;
    }
};

// All chains of the fewest navmeshes (0 to maxChain) that lead from a to b along edge links over usable navmeshes outside `avoid`.
std::vector<std::vector<std::string>> Chains(Ctx& c, const std::string& a, const std::string& b, const std::set<std::string>& avoid) {
    std::vector<std::vector<std::string>> frontier{{a}};
    for (int depth = 1; depth <= c.opt.maxChain + 1; ++depth) {
        std::vector<std::vector<std::string>> next, found;
        for (const auto& p : frontier) {
            for (const std::string& v : c.g.Out(p.back())) {
                if (v == b) {
                    found.push_back(std::vector<std::string>(p.begin() + 1, p.end()));
                    continue;
                }
                if (depth > c.opt.maxChain) continue;
                if (avoid.count(v) || v == a || std::find(p.begin(), p.end(), v) != p.end()) continue;
                if (c.U(v) != Use::Usable || !c.Nameable(v)) continue;
                next.push_back(p);
                next.back().push_back(v);
            }
        }
        if (!found.empty()) return found;
        frontier = std::move(next);
        if (frontier.size() > 20000) frontier.resize(20000);
        if (frontier.empty()) break;
    }
    return {};
}

// The fewest-navmesh chain (the navmeshes between a and b, none of them a, b or in `avoid`) of usable navmeshes the plugin may name, by a breadth-first
// search over the edge links; the first found of equal ones (link table order). false: none. *capped: the search stopped at searchLimit; *looked: navmeshes expanded.
bool Shortest(Ctx& c, const std::string& a, const std::string& b, const std::set<std::string>* avoid, std::vector<std::string>* chain, bool* capped, size_t* looked) {
    *capped = false;
    *looked = 0;
    chain->clear();
    const int ia = c.Id(a), ib = c.Id(b);
    std::unordered_set<int> avoidIds;
    if (avoid)
        for (const std::string& k : *avoid) avoidIds.insert(c.Id(k));
    std::vector<int> par;
    auto parOf = [&](int i) -> int& {
        if (static_cast<size_t>(i) >= par.size()) par.resize(c.nodes.size() + 64, -2);
        return par[static_cast<size_t>(i)];
    };
    std::vector<int> q{ia};
    parOf(ia) = -1;
    for (size_t head = 0; head < q.size(); ++head) {
        if (*looked >= c.opt.searchLimit) {
            *capped = true;
            return false;
        }
        const int u = q[head];
        ++*looked;
        const std::vector<int> outs = c.Out(u);
        for (int v : outs) {
            if (v == ib) {
                std::vector<int> back;
                for (int x = u; x != ia; x = parOf(x)) back.push_back(x);
                for (size_t i = back.size(); i-- > 0;) chain->push_back(c.nodes[static_cast<size_t>(back[i])].key);
                return true;
            }
            if (v == ia || parOf(v) != -2 || avoidIds.count(v)) continue;
            c.Probe(v);
            if (c.nodes[static_cast<size_t>(v)].use != Use::Usable) continue;
            const std::string key = c.nodes[static_cast<size_t>(v)].key;
            if (!c.Nameable(key)) continue;
            parOf(v) = u;
            q.push_back(v);
        }
    }
    return false;
}

// The whole path from a to b (both included): the fewest steps over usable navmeshes. Remembered per pair.
const Whole& SearchWhole(Ctx& c, const std::string& a, const std::string& b) {
    const auto key = std::make_tuple(a, b, c.allowNew);
    auto it = c.wholes.find(key);
    if (it != c.wholes.end()) {
        if (it->second.blocked) c.sawBlock = true;
        return it->second;
    }
    Whole w;
    const bool before = c.sawBlock;
    c.sawBlock = false;
    if (c.opt.searchLimit != 0) {
        std::vector<std::string> chain;
        if (Shortest(c, a, b, nullptr, &chain, &w.capped, &w.looked)) {
            w.path.push_back(a);
            for (std::string& k : chain) w.path.push_back(std::move(k));
            w.path.push_back(b);
        }
    }
    w.blocked = c.sawBlock;
    c.sawBlock = before || c.sawBlock;
    return c.wholes.emplace(key, std::move(w)).first->second;
}

struct Cand {
    bool have = false;
    size_t total = 0, newMasters = 0, window = 0, lw = 0;  // newMasters: steps that name a navmesh whose owner would have to become a master
    long score = 0;
    double road = 0, length = 0;
    size_t ia = 0, ib = 0;
    std::vector<std::string> chain;
};

bool Better(const Cand& x, const Cand& best, bool windowLast) {
    if (!best.have) return true;
    if (x.total != best.total) return x.total < best.total;
    if (x.newMasters != best.newMasters) return x.newMasters < best.newMasters;
    if (!windowLast) {
        if (x.window != best.window) return x.window < best.window;
        if (x.lw != best.lw) return x.lw < best.lw;
    }
    if (x.score != best.score) return x.score > best.score;
    if (x.road != best.road) return x.road > best.road;
    if (x.length != best.length) return x.length < best.length;
    if (windowLast) {
        if (x.window != best.window) return x.window < best.window;
        if (x.lw != best.lw) return x.lw < best.lw;
    }
    return x.chain < best.chain;
}

void ScoreChain(Ctx& c, const std::set<std::string>& hints, const std::string& a, const std::vector<std::string>& ch, const std::string& b, Cand* out) {
    long score = 0;
    double road = 0, length = 0;
    Graph::Info prev = c.g.InfoOf(a);
    for (size_t i = 0; i <= ch.size(); ++i) {
        const std::string& nk = i < ch.size() ? ch[i] : b;
        const Graph::Info cur = c.g.InfoOf(nk);
        if (i < ch.size()) {
            score += hints.count(nk) ? 1 : 0;
            road += cur.known ? cur.pct : 0;
        }
        if (prev.known && cur.known) length += std::sqrt((prev.x - cur.x) * (prev.x - cur.x) + (prev.y - cur.y) * (prev.y - cur.y) + (prev.z - cur.z) * (prev.z - cur.z));
        prev = cur;
    }
    out->score = score, out->road = road, out->length = length;
}

struct Plan {
    bool ok = false, whole = false;
    Cand cand;                       // a splice
    std::vector<std::string> path;   // the whole path
    bool capped = false;
    size_t looked = 0;
};

// How to mend the problem at `at` of `path`: a step (hop false: the unusable one, with a step either side of it) or the hop from step `at` to `at` + 1.
Plan FindFix(Ctx& c, const std::vector<Step>& path, bool hop, size_t at, const std::set<std::string>& hints) {
    Plan plan;
    const size_t n = path.size();
    const size_t a0 = hop ? at : at - 1, b0 = at + 1;
    Cand best;
    auto window = [&](int lw, int rw, size_t* ia, size_t* ib) {
        if (static_cast<size_t>(lw) > a0 || b0 + static_cast<size_t>(rw) >= n) return false;
        *ia = a0 - static_cast<size_t>(lw), *ib = b0 + static_cast<size_t>(rw);
        return c.U(path[*ia].key) == Use::Usable && c.U(path[*ib].key) == Use::Usable;
    };
    auto avoidOf = [&](size_t ia, size_t ib) {
        std::set<std::string> avoid;
        for (size_t i = 0; i < ia; ++i) avoid.insert(path[i].key);
        for (size_t i = ib + 1; i < n; ++i) avoid.insert(path[i].key);
        return avoid;
    };
    auto consider = [&](size_t ia, size_t ib, int lw, int rw, const std::vector<std::string>& ch) {
        Cand x;
        x.have = true;
        x.total = n - (ib - ia - 1) + ch.size();
        x.window = static_cast<size_t>(lw + rw), x.lw = static_cast<size_t>(lw), x.ia = ia, x.ib = ib, x.chain = ch;
        for (const std::string& k : ch) x.newMasters += c.N(k) == Graph::Name::Master;
        ScoreChain(c, hints, path[ia].key, ch, path[ib].key, &x);
        if (Better(x, best, c.opt.windowLast)) best = std::move(x);
    };
    // 1. every shortest chain of up to maxChain navmeshes.
    for (int lw = 0; lw <= c.opt.maxExtra; ++lw)
        for (int rw = 0; rw <= c.opt.maxExtra; ++rw) {
            size_t ia, ib;
            if (!window(lw, rw, &ia, &ib)) continue;
            for (const auto& ch : Chains(c, path[ia].key, path[ib].key, avoidOf(ia, ib))) consider(ia, ib, lw, rw, ch);
        }
    if (best.have) {
        plan.ok = true;
        plan.cand = std::move(best);
        return plan;
    }
    if (c.opt.searchLimit == 0) return plan;
    // 2. the shortest chain of any length per window.
    for (int lw = 0; lw <= c.opt.maxExtra; ++lw)
        for (int rw = 0; rw <= c.opt.maxExtra; ++rw) {
            size_t ia, ib;
            if (!window(lw, rw, &ia, &ib)) continue;
            std::vector<std::string> ch;
            bool capped = false;
            size_t looked = 0;
            const std::set<std::string> avoid = avoidOf(ia, ib);
            if (Shortest(c, path[ia].key, path[ib].key, &avoid, &ch, &capped, &looked)) consider(ia, ib, lw, rw, ch);
            plan.capped = plan.capped || capped;
            plan.looked += looked;
        }
    // 3. the whole path between its ends, when it is shorter than the best detour or there is none.
    if (c.U(path.front().key) == Use::Usable && c.U(path.back().key) == Use::Usable) {
        const Whole& w = SearchWhole(c, path.front().key, path.back().key);
        plan.capped = plan.capped || w.capped;
        plan.looked += w.looked;
        if (!w.path.empty() && (!best.have || w.path.size() < best.total)) {
            plan.ok = plan.whole = true;
            plan.path = w.path;
            return plan;
        }
    }
    if (best.have) {
        plan.ok = true;
        plan.cand = std::move(best);
    }
    return plan;
}

}  // namespace

RepairResult Repair(Nvpp* v, Graph& g, const RepairOptions& opt) {
    RepairResult r;
    Ctx c(g, opt);
    size_t N = 0;
    const bool grid = IsGrid(*v, &N);
    std::vector<std::string> fromOf(v->paths.size()), toOf(v->paths.size());
    if (grid)
        for (size_t i = 0; i < v->paths.size(); ++i) PathEnds(*v, i, &fromOf[i], &toOf[i]);
    std::vector<size_t> orig(v->paths.size());
    for (size_t i = 0; i < orig.size(); ++i) orig[i] = i;

    // 1. Markers on unusable navmeshes. (A marker that only has no edge links counts only when a path of two or more steps runs through it: as in Problems.)
    std::set<std::string> onMulti;
    for (const auto& path : v->paths)
        if (path.size() > 1)
            for (const Step& s : path) onMulti.insert(s.key);
    std::set<size_t> badMarkerIdx;
    for (const Marker& m : v->markers) {
        const Use u = c.U(m.nav.key);
        if (u == Use::Usable || !c.Selected(m.nav.key)) continue;
        if (u == Use::NoLinks && !onMulti.count(m.nav.key)) continue;
        badMarkerIdx.insert(m.index);
        if (!grid) {
            Unresolved x;
            x.key = m.nav.key, x.use = u;
            x.why = "a road marker on an unusable navmesh, and the list is not a marker grid (indices 0..N-1 and N * N paths): left as it is";
            r.unresolved.push_back(std::move(x));
            badMarkerIdx.erase(m.index);
        }
    }
    std::set<size_t> skip;  // paths of a marker that stays: their own end is the unusable navmesh
    if (!badMarkerIdx.empty()) {
        if (opt.removeMarkers) {
            std::vector<std::vector<Step>> np;
            std::vector<size_t> no;
            for (size_t i = 0; i < v->paths.size(); ++i) {
                if (badMarkerIdx.count(i / N) || badMarkerIdx.count(i % N)) {
                    ++r.pathsRemoved;
                    continue;
                }
                np.push_back(std::move(v->paths[i]));
                no.push_back(orig[i]);
            }
            std::vector<Marker> nm;
            for (const Marker& m : v->markers) {
                if (badMarkerIdx.count(m.index)) {
                    r.markersRemoved.push_back(m.nav.key);
                    continue;
                }
                Marker k = m;
                size_t below = 0;
                for (size_t b : badMarkerIdx) below += b < m.index;
                k.index = static_cast<uint32_t>(m.index - below);
                nm.push_back(std::move(k));
            }
            v->paths = std::move(np);
            v->markers = std::move(nm);
            orig = std::move(no);
        } else {
            for (const Marker& m : v->markers) {
                if (!badMarkerIdx.count(m.index)) continue;
                Unresolved x;
                x.path = static_cast<size_t>(m.index) * N + m.index;
                x.from = x.to = m.nav.key;
                x.key = m.nav.key;
                x.use = c.U(m.nav.key);
                x.why = std::string("a road marker on a navmesh that is ") + UseText(x.use) + ": its " + std::to_string(2 * N - 1) +
                        " path(s) end on it; remove the marker with its paths (as the Creation Kit does when it deletes the navmesh) or leave it";
                r.unresolved.push_back(std::move(x));
            }
            for (size_t i = 0; i < v->paths.size(); ++i)
                if (badMarkerIdx.count(i / N) || badMarkerIdx.count(i % N)) skip.insert(i);
        }
    }

    // 2. The paths: every problem of a path (an unusable step, a hop that is not linked) is mended, or reported when no route exists; the others are gone on with.
    std::set<size_t> changedPaths;
    for (size_t pi = 0; pi < v->paths.size(); ++pi) {
        if (skip.count(pi)) continue;
        std::vector<Step>& path = v->paths[pi];
        const size_t oi = orig[pi];
        const std::string from = grid ? fromOf[oi] : std::string(), to = grid ? toOf[oi] : std::string();
        struct GaveUp {
            std::string why;
            std::vector<std::string> needs;
            bool capped = false;
        };
        std::map<std::string, GaveUp> gave;  // "s:key" a step, "h:a>b" a hop
        auto stepId = [](const std::string& k) { return "s:" + k; };
        auto hopId = [](const std::string& a, const std::string& b) { return "h:" + a + ">" + b; };
        auto hopWanted = [&](const std::string& a, const std::string& b) {
            if (!opt.fixHops) return false;
            if (opt.hopsOnly && !opt.hopsOnly->count(a) && !opt.hopsOnly->count(b)) return false;
            return true;
        };
        for (size_t guard = 0; guard < 8 * (path.size() + 8); ++guard) {
            // The first problem not given up.
            bool found = false, hop = false;
            size_t k = 0;
            for (size_t i = 0; i < path.size() && !found; ++i) {
                if (c.Bad(path, i) && !gave.count(stepId(path[i].key))) {
                    found = true, hop = false, k = i;
                } else if (i + 1 < path.size() && path[i].key != path[i + 1].key && c.U(path[i].key) == Use::Usable && c.U(path[i + 1].key) == Use::Usable &&
                           hopWanted(path[i].key, path[i + 1].key) && !c.Linked(path[i].key, path[i + 1].key) && !gave.count(hopId(path[i].key, path[i + 1].key))) {
                    found = true, hop = true, k = i;
                }
            }
            if (!found) break;
            const std::string bad = path[k].key;
            const std::string bad2 = hop ? path[k + 1].key : std::string();
            const Use use = hop ? Use::Usable : c.U(bad);
            const std::string id = hop ? hopId(bad, bad2) : stepId(bad);
            const std::string what = hop ? "the hop from " + bad + " to " + bad2 + " has no edge link" : bad + " is " + UseText(use);
            if (!hop && path.size() == 1) {
                gave[id] = {"the path is a marker's own and the marker is on a navmesh that is " + std::string(UseText(use)), {}, false};
                continue;
            }
            if (!hop && (k == 0 || k + 1 == path.size())) {
                gave[id] = {std::string("the path ") + (k == 0 ? "starts" : "ends") + " on it and it is " + UseText(use) + " (a road marker's navmesh: the marker has to go, or the navmesh stay)", {}, false};
                continue;
            }
            std::set<std::string> hints;
            if (!hop)
                for (const std::string& h : g.WasLinkedTo(bad)) hints.insert(h);
            c.sawBlock = false;
            const Plan plan = FindFix(c, path, hop, k, hints);
            if (!plan.ok) {
                GaveUp gu;
                gu.capped = plan.capped;
                std::string why = plan.capped ? "no route was found within the search limit of " + std::to_string(opt.searchLimit) + " navmeshes (the search stopped there: a route may exist)"
                                              : "no route exists: no chain of linked usable navmeshes joins the steps around it (within " + std::to_string(opt.maxExtra) +
                                                    " steps either side), and none joins the path's two ends (" + std::to_string(plan.looked) + " navmeshes searched)";
                if (!opt.allowNewMasters && c.sawBlock) {
                    c.allowNew = true;
                    const Plan look = FindFix(c, path, hop, k, hints);
                    c.allowNew = false;
                    if (look.ok) {
                        std::set<std::string> owners;
                        auto note = [&](const std::string& key) {
                            if (c.N(key) == Graph::Name::Master && key.rfind(':') != std::string::npos) owners.insert(key.substr(0, key.rfind(':')));
                        };
                        if (look.whole)
                            for (const std::string& key : look.path) note(key);
                        else
                            for (const std::string& key : look.cand.chain) note(key);
                        gu.needs.assign(owners.begin(), owners.end());
                        std::string list;
                        for (const std::string& o : gu.needs) list += (list.empty() ? "" : ", ") + o;
                        why = "a route exists through navmeshes of " + list + ", which " + (gu.needs.size() == 1 ? "is" : "are") +
                              " not a master of the plugin and is not added unless asked (allow-new-masters); without it: " + why;
                    }
                }
                gu.why = what + ": " + why;
                gave[id] = std::move(gu);
                continue;
            }
            Change ch;
            ch.path = oi, ch.from = from, ch.to = to;
            if (plan.whole) {
                ch.at = 0, ch.how = "search";
                for (const Step& s : path) ch.oldSteps.push_back(s.key);
                ch.newSteps = plan.path;
                ch.why = what + ": no detour joins the steps around it, so the path was searched again from " + plan.path.front() + " to " + plan.path.back() + " (" + std::to_string(plan.path.size()) + " steps)";
                std::vector<Step> np;
                for (size_t i = 0; i < plan.path.size(); ++i) {
                    Step s;
                    if (i == 0 || i + 1 == plan.path.size()) s = path[i == 0 ? 0 : path.size() - 1];
                    else s.key = plan.path[i], s.added = true;
                    np.push_back(s);
                }
                path = std::move(np);
            } else {
                const Cand& cd = plan.cand;
                ch.at = cd.ia + 1, ch.how = "splice";
                for (size_t i = cd.ia + 1; i < cd.ib; ++i) ch.oldSteps.push_back(path[i].key);
                ch.newSteps = cd.chain;
                ch.why = what + ": " + std::to_string(cd.ib - cd.ia - 1) + " step(s) from " + path[cd.ia].key + " to " + path[cd.ib].key + " replaced by " + std::to_string(cd.chain.size()) +
                         " linked navmesh(es)" + (cd.chain.size() > static_cast<size_t>(opt.maxChain) ? " (a detour of more than " + std::to_string(opt.maxChain) + ", found by searching the edge links)" : std::string());
                std::vector<Step> np(path.begin(), path.begin() + static_cast<std::ptrdiff_t>(cd.ia) + 1);
                for (const std::string& x : cd.chain) {
                    Step s;
                    s.key = x, s.added = true;
                    np.push_back(s);
                }
                np.insert(np.end(), path.begin() + static_cast<std::ptrdiff_t>(cd.ib), path.end());
                path = std::move(np);
            }
            changedPaths.insert(oi);
            r.changes.push_back(std::move(ch));
        }
        // Whatever is still wrong on the path is said, each once.
        std::set<std::string> said;
        for (size_t i = 0; i < path.size(); ++i) {
            for (int kind = 0; kind < 2; ++kind) {
                if (kind == 1 && i + 1 >= path.size()) continue;
                const std::string id = kind == 0 ? stepId(path[i].key) : hopId(path[i].key, path[i + 1].key);
                auto gi = gave.find(id);
                if (gi == gave.end() || !said.insert(id).second) continue;
                if (kind == 0 && !c.Bad(path, i)) continue;
                Unresolved x;
                x.path = oi, x.from = from, x.to = to, x.key = path[i].key;
                if (kind == 1) x.key2 = path[i + 1].key;
                x.use = kind == 0 ? c.U(path[i].key) : Use::Usable;
                x.why = gi->second.why, x.needsMasters = gi->second.needs, x.capped = gi->second.capped;
                r.unresolved.push_back(std::move(x));
            }
        }
    }
    r.pathsChanged = changedPaths.size();
    // The masters a route needs: from the final list (a step a later change dropped needs none).
    for (const auto& path : v->paths)
        for (const Step& st : path)
            if (st.added && c.N(st.key) == Graph::Name::Master && st.key.rfind(':') != std::string::npos) r.mastersUsed.insert(st.key.substr(0, st.key.rfind(':')));
    return r;
}

// --- the graph over a load order ---------------------------------------------------------------------------------------

std::string ViewGraph::KeyIn(const Plugin& p, uint32_t stored) { return stored ? navfin::LowerKey(p.FormKey(stored)) : std::string(); }

ViewGraph::ViewGraph(const navfin::View& view, std::vector<std::shared_ptr<navfin::FileScan>> scans, const navfin::View* before, std::function<Name(const std::string&)> nameOf)
    : view_(view), before_(before), scans_(std::move(scans)), nameOf_(std::move(nameOf)) {}

ViewGraph::Facts ViewGraph::Read(const navfin::View& v, const std::string& key, bool lookForType) {
    Facts f;
    auto w = v.navs.find(key);
    if (w == v.navs.end()) {
        f.use = Use::Invalid;
        if (!lookForType) return f;
        // A record of that FormID of another type?
        const size_t colon = key.rfind(':');
        if (colon == std::string::npos) return f;
        const std::string owner = key.substr(0, colon);
        const uint32_t id = static_cast<uint32_t>(std::strtoul(key.c_str() + colon + 1, nullptr, 16)) & 0xFFFFFF;
        for (const auto& s : scans_) {
            if (!s->plugin || navfin::LowerKey(s->name) != owner) continue;
            const Record* rec = s->plugin->Find((static_cast<uint32_t>(s->plugin->masters().size()) << 24) | id);
            if (rec && rec->type != "NAVM") f.use = Use::NotNavmesh;
        }
        return f;
    }
    const navfin::ScanNav& sn = v.Nav(w->second);
    if (sn.deleted) {
        f.use = Use::Deleted;
        return f;
    }
    if (!sn.hasNvnm) {
        f.use = Use::NoGeometry;
        return f;
    }
    const Plugin* pl = w->second.file->plugin;
    const Record* rec = pl ? pl->Find(sn.stored) : nullptr;
    std::vector<Plugin::RawSub> subs;
    Brief b;
    bool read = false;
    if (rec && pl->RawSubrecords(*rec, &subs))
        for (const auto& s : subs)
            if (s.sig == "NVNM") {
                read = BriefNvnm(s.bytes.data(), s.bytes.size(), &b);
                break;
            }
    if (!read) {
        f.use = Use::NoGeometry;
        return f;
    }
    if (b.vertices > 0 && (b.anyUsed ? b.usedMinZ : b.minZ) <= navops::kDropZ) f.use = Use::Dropped;
    else if (b.linkNavs.empty()) f.use = Use::NoLinks;
    std::set<std::string> seen;
    for (uint32_t st : b.linkNavs) {
        const std::string k = KeyIn(*pl, st);
        if (k.empty() || k == key || !seen.insert(k).second) continue;
        f.out.push_back(k);
    }
    return f;
}

Use ViewGraph::UseOf(const std::string& key) {
    auto as = assumed_.find(key);
    if (as != assumed_.end()) return as->second;
    auto it = facts_.find(key);
    if (it == facts_.end()) it = facts_.emplace(key, Read(view_, key, true)).first;
    return it->second.use;
}

const std::vector<std::string>& ViewGraph::Out(const std::string& key) {
    static const std::vector<std::string> kNone;
    if (UseOf(key) != Use::Usable) return kNone;
    Facts& f = facts_.at(key);
    if (assumed_.empty()) return f.out;
    // Links into an assumed-unusable navmesh are not links: the list is filtered once.
    if (!f.filtered) {
        f.out.erase(std::remove_if(f.out.begin(), f.out.end(), [&](const std::string& k) { return assumed_.count(k) != 0; }), f.out.end());
        f.filtered = true;
    }
    return f.out;
}

Graph::Info ViewGraph::InfoOf(const std::string& key) {
    auto it = infos_.find(key);
    if (it != infos_.end()) return it->second;
    Info info;
    auto w = view_.nvmi.find(key);
    if (w != view_.nvmi.end() && w->second.file && w->second.sub < w->second.file->naviSubs.size()) {
        navfin::Nvmi e;
        std::string why;
        const auto& b = w->second.file->naviSubs[w->second.sub].bytes;
        if (navfin::ParseNvmi(b.data(), b.size(), [](uint32_t) { return navfin::Handle(0); }, &e, &why)) {
            info.known = true;
            info.pct = e.pct, info.x = e.approx[0], info.y = e.approx[1], info.z = e.approx[2];
        }
    }
    return infos_.emplace(key, info).first->second;
}

std::vector<std::string> ViewGraph::WasLinkedTo(const std::string& key) {
    std::map<std::string, Facts>& cache = before_ ? beforeFacts_ : rawFacts_;
    auto it = cache.find(key);
    if (it == cache.end()) it = cache.emplace(key, Read(before_ ? *before_ : view_, key, false)).first;
    return it->second.out;
}

}  // namespace skqe::edit::navnvpp
