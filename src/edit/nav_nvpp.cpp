#include "edit/nav_nvpp.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <deque>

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
    for (uint32_t i = 0; i < nv; ++i) {
        float z;
        std::memcpy(&z, d + p + static_cast<size_t>(i) * 12 + 8, 4);
        if (i == 0) out->minZ = out->maxZ = z;
        out->minZ = std::min(out->minZ, z);
        out->maxZ = std::max(out->maxZ, z);
    }
    p += static_cast<size_t>(nv) * 12;
    if (p + 4 > n) return false;
    const uint32_t nt = U32At(d + p);
    p += 4;
    if (static_cast<uint64_t>(nt) * 16 > n - p) return false;
    out->triangles = nt;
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

// --- re-routing ----------------------------------------------------------------------------------------------------------

namespace {

struct Ctx {
    Graph& g;
    const RepairOptions& opt;
    std::map<std::string, Use> uses;
    Use U(const std::string& k) {
        auto it = uses.find(k);
        if (it == uses.end()) it = uses.emplace(k, k.empty() ? Use::Invalid : g.UseOf(k)).first;
        return it->second;
    }
    bool Selected(const std::string& k) const { return !opt.only || opt.only->count(k) != 0; }
    // An unusable step the run has to deal with. A navmesh with no edge links on a path of one step is a marker with nowhere to go: not a step to re-route.
    bool Bad(const std::vector<Step>& path, size_t k) {
        const Use u = U(path[k].key);
        if (u == Use::Usable || !Selected(path[k].key)) return false;
        return !(u == Use::NoLinks && path.size() == 1);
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
                if (c.U(v) != Use::Usable || !c.g.CanName(v)) continue;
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

// The path searched again from a to b: the fewest steps over usable navmeshes. Empty when none is reached within the limit.
std::vector<std::string> SearchWhole(Ctx& c, const std::string& a, const std::string& b) {
    if (c.opt.searchLimit == 0) return {};
    std::map<std::string, std::string> parent;
    std::deque<std::string> q;
    parent[a] = std::string();
    q.push_back(a);
    size_t looked = 0;
    while (!q.empty() && looked < c.opt.searchLimit) {
        const std::string u = q.front();
        q.pop_front();
        ++looked;
        for (const std::string& v : c.g.Out(u)) {
            if (parent.count(v)) continue;
            if (v != b && (c.U(v) != Use::Usable || !c.g.CanName(v))) continue;
            parent[v] = u;
            if (v == b) {
                std::vector<std::string> path{b};
                while (path.back() != a) path.push_back(parent[path.back()]);
                std::reverse(path.begin(), path.end());
                return path;
            }
            q.push_back(v);
        }
    }
    return {};
}

}  // namespace

RepairResult Repair(Nvpp* v, Graph& g, const RepairOptions& opt) {
    RepairResult r;
    Ctx c{g, opt, {}};
    size_t N = 0;
    const bool grid = IsGrid(*v, &N);
    std::vector<std::string> fromOf(v->paths.size()), toOf(v->paths.size());
    if (grid)
        for (size_t i = 0; i < v->paths.size(); ++i) PathEnds(*v, i, &fromOf[i], &toOf[i]);
    std::vector<size_t> orig(v->paths.size());
    for (size_t i = 0; i < orig.size(); ++i) orig[i] = i;

    // 1. Markers on unusable navmeshes.
    std::set<size_t> badMarkerIdx;
    for (const Marker& m : v->markers) {
        const Use u = c.U(m.nav.key);
        if (u == Use::Usable || !c.Selected(m.nav.key)) continue;
        if (u == Use::NoLinks && v->markers.size() <= 1) continue;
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

    // 2. The paths.
    for (size_t pi = 0; pi < v->paths.size(); ++pi) {
        if (skip.count(pi)) continue;
        std::vector<Step>& path = v->paths[pi];
        const size_t oi = orig[pi];
        const std::string from = grid ? fromOf[oi] : std::string(), to = grid ? toOf[oi] : std::string();
        for (size_t guard = 0; guard < path.size() + 8; ++guard) {
            size_t k = SIZE_MAX;
            for (size_t i = 0; i < path.size(); ++i)
                if (c.Bad(path, i)) {
                    k = i;
                    break;
                }
            if (k == SIZE_MAX) break;
            const std::string bad = path[k].key;
            const Use use = c.U(bad);
            auto unresolved = [&](const std::string& why) {
                Unresolved x;
                x.path = oi, x.from = from, x.to = to, x.key = bad, x.use = use, x.why = why;
                r.unresolved.push_back(std::move(x));
            };
            if (path.size() == 1) {
                unresolved("the path is a marker's own and the marker is on a navmesh that is " + std::string(UseText(use)));
                break;
            }
            if (k == 0 || k + 1 == path.size()) {
                unresolved(std::string("the path ") + (k == 0 ? "starts" : "ends") + " on it and it is " + UseText(use) + " (a road marker's navmesh: the marker has to go, or the navmesh stay)");
                break;
            }
            // The best window and chain.
            const std::vector<std::string> hintList = g.WasLinkedTo(bad);
            const std::set<std::string> hints(hintList.begin(), hintList.end());
            struct Best {
                bool have = false;
                size_t total = 0, window = 0, lw = 0;
                long score = 0;
                double road = 0, length = 0;
                size_t ia = 0, ib = 0;
                std::vector<std::string> chain;
            } best;
            for (int lw = 0; lw <= opt.maxExtra; ++lw)
                for (int rw = 0; rw <= opt.maxExtra; ++rw) {
                    if (static_cast<size_t>(lw) + 1 > k || k + 1 + static_cast<size_t>(rw) >= path.size()) continue;
                    const size_t ia = k - 1 - static_cast<size_t>(lw), ib = k + 1 + static_cast<size_t>(rw);
                    const std::string& a = path[ia].key;
                    const std::string& b = path[ib].key;
                    if (c.U(a) != Use::Usable || c.U(b) != Use::Usable) continue;
                    std::set<std::string> avoid;
                    for (size_t i = 0; i < ia; ++i) avoid.insert(path[i].key);
                    for (size_t i = ib + 1; i < path.size(); ++i) avoid.insert(path[i].key);
                    for (const auto& ch : Chains(c, a, b, avoid)) {
                        const size_t total = path.size() - (ib - ia - 1) + ch.size();
                        long score = 0;
                        double road = 0, length = 0;
                        {
                            Graph::Info prev = c.g.InfoOf(a);
                            std::string prevKey = a;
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
                        }
                        const size_t window = static_cast<size_t>(lw + rw);
                        bool better = !best.have;
                        if (!better) {
                            if (total != best.total) better = total < best.total;
                            else if (window != best.window) better = window < best.window;
                            else if (static_cast<size_t>(lw) != best.lw) better = static_cast<size_t>(lw) < best.lw;
                            else if (score != best.score) better = score > best.score;
                            else if (road != best.road) better = road > best.road;
                            else if (length != best.length) better = length < best.length;
                            else better = ch < best.chain;
                        }
                        if (better) best = {true, total, window, static_cast<size_t>(lw), score, road, length, ia, ib, ch};
                    }
                }
            if (best.have) {
                Change ch;
                ch.path = oi, ch.from = from, ch.to = to, ch.at = best.ia + 1, ch.how = "splice";
                for (size_t i = best.ia + 1; i < best.ib; ++i) ch.oldSteps.push_back(path[i].key);
                ch.newSteps = best.chain;
                ch.why = bad + " is " + UseText(use) + ": " + std::to_string(best.ib - best.ia - 1) + " step(s) from " + path[best.ia].key + " to " + path[best.ib].key + " replaced by " +
                         std::to_string(best.chain.size()) + " linked navmesh(es)";
                std::vector<Step> np(path.begin(), path.begin() + static_cast<std::ptrdiff_t>(best.ia) + 1);
                for (const std::string& x : best.chain) {
                    Step s;
                    s.key = x, s.added = true;
                    np.push_back(s);
                }
                np.insert(np.end(), path.begin() + static_cast<std::ptrdiff_t>(best.ib), path.end());
                path = std::move(np);
                r.changes.push_back(std::move(ch));
                continue;
            }
            const std::vector<std::string> whole = SearchWhole(c, path.front().key, path.back().key);
            if (!whole.empty()) {
                Change ch;
                ch.path = oi, ch.from = from, ch.to = to, ch.at = 0, ch.how = "search";
                for (const Step& s : path) ch.oldSteps.push_back(s.key);
                ch.newSteps = whole;
                ch.why = bad + " is " + UseText(use) + ": no detour of up to " + std::to_string(opt.maxChain) + " navmeshes joins the steps around it, so the path was searched again from " + whole.front() + " to " + whole.back();
                std::vector<Step> np;
                for (size_t i = 0; i < whole.size(); ++i) {
                    Step s;
                    if (i == 0 || i + 1 == whole.size()) s = path[i == 0 ? 0 : path.size() - 1];
                    else s.key = whole[i], s.added = true;
                    np.push_back(s);
                }
                path = std::move(np);
                r.changes.push_back(std::move(ch));
                continue;
            }
            unresolved(std::string("no usable navmesh bridges the steps around it (a chain of up to ") + std::to_string(opt.maxChain) + " linked navmeshes within " + std::to_string(opt.maxExtra) +
                       " steps either side, or a new path between the markers within " + std::to_string(opt.searchLimit) + " navmeshes)");
            break;
        }
    }
    return r;
}

// --- the graph over a load order ---------------------------------------------------------------------------------------

std::string ViewGraph::KeyIn(const Plugin& p, uint32_t stored) { return stored ? navfin::LowerKey(p.FormKey(stored)) : std::string(); }

ViewGraph::ViewGraph(const navfin::View& view, std::vector<std::shared_ptr<navfin::FileScan>> scans, const navfin::View* before, std::function<bool(const std::string&)> canName)
    : view_(view), before_(before), scans_(std::move(scans)), canName_(std::move(canName)) {}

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
    if (b.vertices > 0 && b.minZ <= kDroppedZ) f.use = Use::Dropped;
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
