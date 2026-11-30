// The navmesh path list (NVPP): nav_nvpp.h (reading, writing, the re-route rule), the integrity rules C-NAVM-050 to 053, and the ops
// drop-navmesh, undelete-navmesh and delete-navmesh, which re-route the paths that run through the navmesh they put out of use.
//
// The synthetic worlds are grids of cells, each with one navmesh that fills the cell (so the finalize of a cell finds the portals to
// its four neighbours): cell (x, y) has the navmesh 0x800 + x + y * cols; Skyrim.esm holds them, the NAVI holds a path list.
// The real-data tests (SKQE_GAME_DATA, SKQE_FIN_BLACKBOX) compare the rule with what the Creation Kit wrote.

namespace navnvpp_tests {

using namespace navgeom_tests;
using namespace navfin_tests;
namespace nn = skqe::edit::navnvpp;
namespace fs = std::filesystem;

// --- a graph by hand ----------------------------------------------------------------------------------------------------------

struct TG : nn::Graph {
    std::map<std::string, std::vector<std::string>> out;  // the usable navmeshes and their edge link targets
    std::map<std::string, nn::Use> use;                   // the rest
    std::map<std::string, std::vector<std::string>> was;
    nn::Use UseOf(const std::string& k) override {
        auto u = use.find(k);
        if (u != use.end()) return u->second;
        auto o = out.find(k);
        if (o == out.end()) return nn::Use::Invalid;
        return o->second.empty() ? nn::Use::NoLinks : nn::Use::Usable;
    }
    const std::vector<std::string>& Out(const std::string& k) override {
        static const std::vector<std::string> none;
        auto u = use.find(k);
        if (u != use.end() && u->second != nn::Use::Usable) return none;
        auto o = out.find(k);
        return o == out.end() ? none : o->second;
    }
    std::vector<std::string> WasLinkedTo(const std::string& k) override {
        auto w = was.find(k);
        return w == was.end() ? std::vector<std::string>() : w->second;
    }
    // Two-way links.
    void Link(const std::string& a, const std::string& b) {
        out[a].push_back(b);
        out[b].push_back(a);
    }
};

nn::Step St(const std::string& k) {
    nn::Step s;
    s.key = k, s.raw = 0x100 + static_cast<uint32_t>(k.size());
    return s;
}
std::vector<nn::Step> Path(std::initializer_list<const char*> keys) {
    std::vector<nn::Step> p;
    for (const char* k : keys) p.push_back(St(k));
    return p;
}
std::vector<std::string> Keys(const std::vector<nn::Step>& p) {
    std::vector<std::string> v;
    for (const nn::Step& s : p) v.push_back(s.key);
    return v;
}
using SV = std::vector<std::string>;

// Two markers (a index 0, c index 1) and their four paths: a to c is `ac`, c to a is its reverse.
nn::Nvpp TwoMarkers(std::initializer_list<const char*> ac) {
    nn::Nvpp v;
    nn::Marker m0, m1;
    m0.nav = St("a"), m0.index = 0, m1.nav = St("c"), m1.index = 1;
    v.markers = {m1, m0};  // the listing order is not the index order
    auto fwd = Path(ac);
    auto rev = fwd;
    std::reverse(rev.begin(), rev.end());
    v.paths = {Path({"a"}), fwd, rev, Path({"c"})};
    return v;
}

void TestNvppParseWrite() {
    // A list as the plugin stores it: 4 paths, 2 markers.
    Bytes b;
    U32(&b, 4);
    U32(&b, 1), U32(&b, 0x800);
    U32(&b, 3), U32(&b, 0x800), U32(&b, 0x801), U32(&b, 0x803);
    U32(&b, 3), U32(&b, 0x803), U32(&b, 0x801), U32(&b, 0x800);
    U32(&b, 1), U32(&b, 0x803);
    U32(&b, 2);
    U32(&b, 0x803), U32(&b, 1);
    U32(&b, 0x800), U32(&b, 0);
    nn::Nvpp v;
    std::string why;
    auto keyOf = [](uint32_t s) { return s ? "p:" + std::to_string(s) : std::string(); };
    CHECK(nn::Parse(b.data(), b.size(), keyOf, &v, &why));
    size_t n = 0;
    CHECK(v.paths.size() == 4 && v.markers.size() == 2 && nn::IsGrid(v, &n) && n == 2);
    std::string from, to;
    CHECK(nn::PathEnds(v, 1, &from, &to) && from == "p:" + std::to_string(0x800) && to == "p:" + std::to_string(0x803));
    CHECK(nn::PathEnds(v, 2, &from, &to) && from == "p:" + std::to_string(0x803) && to == "p:" + std::to_string(0x800));
    Bytes again;
    CHECK(nn::Serialize(v, nullptr, &again, &why) && again == b);
    // A step made here goes through the naming function.
    v.paths[1][1].key = "x", v.paths[1][1].added = true;
    CHECK(!nn::Serialize(v, nullptr, &again, &why));
    CHECK(nn::Serialize(v, [](const std::string& k, uint32_t* s) { return k == "x" && (*s = 0x802, true); }, &again, &why));
    Bytes want = b;
    want[4 + 8 + 4 + 4] = 0x02;  // the middle step of path 1: 0x801 -> 0x802
    CHECK(again == want);
    // Bytes that do not read: refused, not guessed.
    Bytes cut(b.begin(), b.end() - 3);
    CHECK(!nn::Parse(cut.data(), cut.size(), keyOf, &v, &why));
    Bytes extra = b;
    extra.push_back(0);
    CHECK(!nn::Parse(extra.data(), extra.size(), keyOf, &v, &why));
    Bytes huge;
    U32(&huge, 0xFFFFFFFF);
    CHECK(!nn::Parse(huge.data(), huge.size(), keyOf, &v, &why));
    // Not a grid: indices repeat, or the path count is not N * N.
    nn::Nvpp g = TwoMarkers({"a", "b", "c"});
    g.markers[0].index = 0;
    CHECK(!nn::IsGrid(g, &n));
    g = TwoMarkers({"a", "b", "c"});
    g.paths.pop_back();
    CHECK(!nn::IsGrid(g, &n));
}

// A route a - b - c with d between a and c, and e and f (a - d - e - f - c) as the long way round.
TG DiamondGraph() {
    TG g;
    g.Link("a", "b");
    g.Link("b", "c");
    g.Link("a", "d");
    g.Link("d", "c");
    return g;
}

void TestNvppRepairFourKinds() {
    // The four kinds of unusable step: each is re-routed through d, the one navmesh that has links to a and to c.
    struct Kind {
        nn::Use use;
        const char* why;
    };
    for (nn::Use u : {nn::Use::Deleted, nn::Use::Dropped, nn::Use::NoLinks, nn::Use::Invalid, nn::Use::NotNavmesh, nn::Use::NoGeometry}) {
        TG g = DiamondGraph();
        g.use["b"] = u;
        if (u == nn::Use::NoLinks) g.out["b"] = {};
        nn::Nvpp v = TwoMarkers({"a", "b", "c"});
        nn::RepairOptions o;
        const nn::RepairResult r = nn::Repair(&v, g, o);
        CHECK(r.changes.size() == 2 && r.unresolved.empty() && r.markersRemoved.empty());
        CHECK(Keys(v.paths[1]) == SV({"a", "d", "c"}) && Keys(v.paths[2]) == SV({"c", "d", "a"}));
        CHECK(Keys(v.paths[0]) == SV({"a"}) && Keys(v.paths[3]) == SV({"c"}));
        // Which paths, which steps, why.
        CHECK(r.changes[0].path == 1 && r.changes[0].from == "a" && r.changes[0].to == "c" && r.changes[0].at == 1);
        CHECK(r.changes[0].oldSteps == SV({"b"}) && r.changes[0].newSteps == SV({"d"}) && r.changes[0].how == "splice");
        CHECK(r.changes[0].why.find(nn::UseText(u)) != std::string::npos);
        CHECK(r.changes[1].path == 2 && r.changes[1].from == "c" && r.changes[1].to == "a");
        // The new steps are written through the naming function, the old ones as they were.
        CHECK(!v.paths[1][0].added && v.paths[1][1].added && !v.paths[1][2].added);
        // The markers and their count are as they were.
        CHECK(v.markers.size() == 2 && v.paths.size() == 4);
        // A list with nothing in it that is unusable is left alone.
        nn::Nvpp same = TwoMarkers({"a", "d", "c"});
        CHECK(!nn::Repair(&same, g, o).Changed());
    }
}

void TestNvppRepairChains() {
    // No single navmesh bridges: a - b - c, with a - d - e - c and a - d - e - f - c.
    TG g;
    g.Link("a", "b");
    g.Link("b", "c");
    g.Link("a", "d");
    g.Link("d", "e");
    g.Link("e", "c");
    g.use["b"] = nn::Use::Deleted;
    nn::Nvpp v = TwoMarkers({"a", "b", "c"});
    nn::RepairOptions o;
    nn::RepairResult r = nn::Repair(&v, g, o);
    CHECK(r.changes.size() == 2 && Keys(v.paths[1]) == SV({"a", "d", "e", "c"}));
    // A chain longer than maxChain is not found by the first search: the search of the links finds it (a splice of three).
    TG wide;
    wide.Link("a", "b");
    wide.Link("b", "c");
    wide.Link("a", "d");
    wide.Link("d", "e");
    wide.Link("e", "f");
    wide.Link("f", "c");
    wide.use["b"] = nn::Use::Deleted;
    nn::Nvpp w = TwoMarkers({"a", "b", "c"});
    o.maxChain = 2;
    r = nn::Repair(&w, wide, o);
    CHECK(r.changes.size() == 2 && r.changes[0].how == "splice" && Keys(w.paths[1]) == SV({"a", "d", "e", "f", "c"}) && r.unresolved.empty());
    // With the search beyond maxChain off, that is unresolved and the path is left as it was.
    nn::Nvpp x = TwoMarkers({"a", "b", "c"});
    o.searchLimit = 0;
    r = nn::Repair(&x, wide, o);
    CHECK(r.changes.empty() && r.unresolved.size() == 2 && Keys(x.paths[1]) == SV({"a", "b", "c"}));
    CHECK(r.unresolved[0].key == "b" && r.unresolved[0].use == nn::Use::Deleted && !r.unresolved[0].why.empty());
}

void TestNvppRepairNoBridge() {
    // Nothing joins a and c without b: reported, never silently left; the list is not touched.
    TG g;
    g.Link("a", "b");
    g.Link("b", "c");
    g.use["b"] = nn::Use::Dropped;
    nn::Nvpp v = TwoMarkers({"a", "b", "c"});
    const nn::RepairResult r = nn::Repair(&v, g, nn::RepairOptions());
    CHECK(!r.Changed() && r.unresolved.size() == 2);
    CHECK(Keys(v.paths[1]) == SV({"a", "b", "c"}) && Keys(v.paths[2]) == SV({"c", "b", "a"}));
    CHECK(r.unresolved[0].path == 1 && r.unresolved[0].from == "a" && r.unresolved[0].to == "c" && r.unresolved[0].why.find("no route exists") != std::string::npos);
    // The links are one way: d leads from a to c but not back, so the way back has no splice and is searched again (a - d - c is the way there only).
    TG one;
    one.Link("a", "b");
    one.Link("b", "c");
    one.out["a"].push_back("d");
    one.out["d"].push_back("c");
    one.use["b"] = nn::Use::Deleted;
    nn::Nvpp w = TwoMarkers({"a", "b", "c"});
    const nn::RepairResult r2 = nn::Repair(&w, one, nn::RepairOptions());
    CHECK(r2.changes.size() == 1 && Keys(w.paths[1]) == SV({"a", "d", "c"}) && Keys(w.paths[2]) == SV({"c", "b", "a"}) && r2.unresolved.size() == 1 && r2.unresolved[0].path == 2);
}

void TestNvppRepairWindow() {
    // The window around the unusable step: the neighbour the unusable one is only reached through is replaced with it (the Creation Kit's 0FA288 case):
    // x - p - b - s, where b is deleted, p leads only to b, and x - q - r - s is a detour that does not use p.
    TG g;
    g.out["x"] = {"p", "q"};
    g.out["p"] = {"b"};
    g.out["b"] = {"s"};
    g.out["q"] = {"r"};
    g.out["r"] = {"s"};
    g.out["s"] = {};
    g.out["s"].push_back("x");
    g.use["b"] = nn::Use::Deleted;
    nn::Nvpp v;
    nn::Marker m0, m1;
    m0.nav = St("x"), m0.index = 0, m1.nav = St("s"), m1.index = 1;
    v.markers = {m0, m1};
    v.paths = {Path({"x"}), Path({"x", "p", "b", "s"}), Path({"s", "x"}), Path({"s"})};
    const nn::RepairResult r = nn::Repair(&v, g, nn::RepairOptions());
    CHECK(Keys(v.paths[1]) == SV({"x", "q", "r", "s"}) && Keys(v.paths[2]) == SV({"s", "x"}));
    CHECK(r.changes.size() == 1 && r.changes[0].oldSteps == SV({"p", "b"}) && r.changes[0].newSteps == SV({"q", "r"}) && r.changes[0].at == 1);
    // Of equal detours the one the unusable navmesh was linked to wins, else the smaller key.
    TG t = DiamondGraph();
    t.Link("a", "d2");
    t.Link("d2", "c");
    t.use["b"] = nn::Use::Deleted;
    nn::Nvpp v1 = TwoMarkers({"a", "b", "c"});
    nn::Repair(&v1, t, nn::RepairOptions());
    CHECK(Keys(v1.paths[1]) == SV({"a", "d", "c"}));
    t.was["b"] = {"d2"};
    nn::Nvpp v2 = TwoMarkers({"a", "b", "c"});
    nn::Repair(&v2, t, nn::RepairOptions());
    CHECK(Keys(v2.paths[1]) == SV({"a", "d2", "c"}));
    // Two unusable steps in one path are both dealt with.
    TG u;
    u.Link("a", "b");
    u.Link("b", "c");
    u.Link("c", "e");
    u.Link("e", "f");
    u.Link("a", "d");
    u.Link("d", "c");
    u.Link("c", "g");
    u.Link("g", "f");
    u.use["b"] = nn::Use::Deleted;
    u.use["e"] = nn::Use::Dropped;
    nn::Nvpp v3;
    nn::Marker k0, k1;
    k0.nav = St("a"), k0.index = 0, k1.nav = St("f"), k1.index = 1;
    v3.markers = {k0, k1};
    v3.paths = {Path({"a"}), Path({"a", "b", "c", "e", "f"}), Path({"f", "e", "c", "b", "a"}), Path({"f"})};
    const nn::RepairResult r3 = nn::Repair(&v3, u, nn::RepairOptions());
    CHECK(r3.unresolved.empty() && Keys(v3.paths[1]) == SV({"a", "d", "c", "g", "f"}) && Keys(v3.paths[2]) == SV({"f", "g", "c", "d", "a"}));
}

void TestNvppRepairMarkers() {
    // A road marker on an unusable navmesh: without the go-ahead it is reported (its own path), with it the marker and every path from or to it
    // go and the indices close up (what the Creation Kit does when a marker's navmesh is deleted).
    TG g = DiamondGraph();
    g.use["a"] = nn::Use::Deleted;
    nn::Nvpp v = TwoMarkers({"a", "b", "c"});
    nn::RepairOptions o;
    nn::RepairResult r = nn::Repair(&v, g, o);
    CHECK(!r.Changed() && r.unresolved.size() == 1 && r.unresolved[0].key == "a" && r.unresolved[0].why.find("road marker") != std::string::npos && v.paths.size() == 4);
    o.removeMarkers = true;
    r = nn::Repair(&v, g, o);
    CHECK(r.markersRemoved == SV({"a"}) && r.pathsRemoved == 3 && v.markers.size() == 1 && v.paths.size() == 1);
    CHECK(v.markers[0].nav.key == "c" && v.markers[0].index == 0 && Keys(v.paths[0]) == SV({"c"}));
    // Three markers: the middle one goes, the last one's index closes up, and a path between the others that ran through the removed one's
    // navmesh is re-routed.
    TG h;
    h.Link("m0", "x");
    h.Link("x", "m1");
    h.Link("m1", "y");
    h.Link("y", "m2");
    h.Link("m0", "z");
    h.Link("z", "y");
    h.use["m1"] = nn::Use::Deleted;
    nn::Nvpp w;
    for (uint32_t i = 0; i < 3; ++i) {
        nn::Marker m;
        const std::string k = "m" + std::to_string(i);
        m.nav = St(k), m.index = i;
        w.markers.push_back(m);
    }
    w.paths = {Path({"m0"}),           Path({"m0", "x", "m1"}), Path({"m0", "x", "m1", "y", "m2"}),
               Path({"m1", "x", "m0"}), Path({"m1"}),           Path({"m1", "y", "m2"}),
               Path({"m2", "y", "m1", "x", "m0"}), Path({"m2", "y", "m1"}), Path({"m2"})};
    o.removeMarkers = true;
    r = nn::Repair(&w, h, o);
    CHECK(r.markersRemoved == SV({"m1"}) && r.pathsRemoved == 5 && w.markers.size() == 2 && w.paths.size() == 4);
    CHECK(w.markers[0].index == 0 && w.markers[1].nav.key == "m2" && w.markers[1].index == 1);
    CHECK(Keys(w.paths[1]) == SV({"m0", "z", "y", "m2"}) && Keys(w.paths[2]) == SV({"m2", "y", "z", "m0"}) && Keys(w.paths[0]) == SV({"m0"}) && Keys(w.paths[3]) == SV({"m2"}));
    CHECK(r.changes.size() == 2 && r.changes[0].path == 2 && r.changes[0].from == "m0" && r.changes[0].to == "m2");
    // A marker that only has no edge links (a single path of one step) is not an unusable step.
    TG n;
    n.out["m"] = {};
    nn::Nvpp one;
    nn::Marker mk;
    mk.nav = St("m"), mk.index = 0;
    one.markers = {mk};
    one.paths = {Path({"m"})};
    CHECK(nn::Problems(one, n).empty() && !nn::Repair(&one, n, nn::RepairOptions()).Changed());
}

void TestNvppRepairOnly() {
    // `only`: a run repairs what it made unusable; what was unusable before is left (and reported by the check).
    TG g = DiamondGraph();
    g.use["b"] = nn::Use::Deleted;
    g.use["q"] = nn::Use::Deleted;
    g.Link("c", "q");
    g.Link("q", "e");
    nn::Nvpp v = TwoMarkers({"a", "b", "c"});
    v.paths.push_back(Path({"c", "q", "e"}));
    const std::set<std::string> only = {"b"};
    nn::RepairOptions o;
    o.only = &only;
    const nn::RepairResult r = nn::Repair(&v, g, o);
    CHECK(r.changes.size() == 2 && r.unresolved.empty() && Keys(v.paths[4]) == SV({"c", "q", "e"}));
    // The problems of the list as it is.
    TG h = DiamondGraph();
    h.use["b"] = nn::Use::Deleted;
    h.use["zz"] = nn::Use::Invalid;
    nn::Nvpp w = TwoMarkers({"a", "b", "c"});
    w.paths[0] = Path({"a", "zz", "b"});
    const auto problems = nn::Problems(w, h);
    CHECK(problems.size() == 2 && problems[0].key == "zz" && problems[0].use == nn::Use::Invalid && problems[1].key == "b" && problems[1].paths.size() == 3);
}

// A graph whose navmeshes of some owners need a new master to be named.
struct TGM : TG {
    std::set<std::string> needMaster;  // owners (lower case) that are not masters of the plugin yet
    Name NameOf(const std::string& k) override {
        const size_t c = k.rfind(':');
        return c != std::string::npos && needMaster.count(k.substr(0, c)) ? Name::Master : Name::Now;
    }
};

// Every unusable step of a path is mended or reported: the first one that cannot be bridged does not stop the others (a deleted one included).
void TestNvppRepairEveryStep() {
    // a - X - b - D - c: X (deleted) has no bridge (a leads only to X), D (deleted) is bridged by d (b - d - c).
    TG g;
    g.Link("a", "x");
    g.Link("x", "b");
    g.Link("b", "dd");
    g.Link("dd", "c");
    g.Link("b", "d");
    g.Link("d", "c");
    g.use["x"] = nn::Use::Deleted;
    g.use["dd"] = nn::Use::Deleted;
    nn::Nvpp v = TwoMarkers({"a", "x", "b", "dd", "c"});
    nn::RepairResult r = nn::Repair(&v, g, nn::RepairOptions());
    CHECK(Keys(v.paths[1]) == SV({"a", "x", "b", "d", "c"}));
    // The way back: D first, then X.
    CHECK(Keys(v.paths[2]) == SV({"c", "d", "b", "x", "a"}));
    CHECK(r.changes.size() == 2 && r.pathsChanged == 2);
    CHECK(r.unresolved.size() == 2 && r.unresolved[0].key == "x" && r.unresolved[1].key == "x" && r.unresolved[0].path == 1 && r.unresolved[1].path == 2);
    CHECK(r.unresolved[0].why.find("no route exists") != std::string::npos);
    // Two steps with no bridge on one path: both are reported (each once), by name.
    TG h;
    h.Link("a", "x1");
    h.Link("x1", "b");
    h.Link("b", "x2");
    h.Link("x2", "c");
    h.use["x1"] = nn::Use::Deleted;
    h.use["x2"] = nn::Use::Dropped;
    nn::Nvpp w = TwoMarkers({"a", "x1", "b", "x2", "c"});
    r = nn::Repair(&w, h, nn::RepairOptions());
    CHECK(!r.Changed() && r.unresolved.size() == 4);
    size_t onPath1 = 0;
    std::set<std::string> named;
    for (const auto& u : r.unresolved)
        if (u.path == 1) ++onPath1, named.insert(u.key);
    CHECK(onPath1 == 2 && named == std::set<std::string>({"x1", "x2"}));
    CHECK(Keys(w.paths[1]) == SV({"a", "x1", "b", "x2", "c"}));
}

// No route is given up while one exists: detours of any length, and a whole-path search that needs far more than 4,000 navmeshes.
void TestNvppRepairFindsRoutes() {
    // A detour of six navmeshes (more than maxChain = 5): found by the search of the links, as a splice.
    TG g;
    g.Link("a", "b");
    g.Link("b", "c");
    g.use["b"] = nn::Use::Deleted;
    const char* ring[] = {"a", "r1", "r2", "r3", "r4", "r5", "r6", "c"};
    for (int i = 0; i + 1 < 8; ++i) g.Link(ring[i], ring[i + 1]);
    nn::Nvpp v = TwoMarkers({"a", "b", "c"});
    nn::RepairResult r = nn::Repair(&v, g, nn::RepairOptions());
    CHECK(r.unresolved.empty() && r.changes.size() == 2 && Keys(v.paths[1]) == SV({"a", "r1", "r2", "r3", "r4", "r5", "r6", "c"}));
    CHECK(r.changes[0].how == "splice" && r.changes[0].why.find("more than 5") != std::string::npos);
    // With the search beyond maxChain off, the same is unresolved (and says it).
    nn::Nvpp v0 = TwoMarkers({"a", "b", "c"});
    nn::RepairOptions off;
    off.searchLimit = 0;
    r = nn::Repair(&v0, g, off);
    CHECK(!r.Changed() && r.unresolved.size() == 2);
    // A detour of 4,500 navmeshes: nothing caps it.
    TG big;
    big.Link("a", "b");
    big.Link("b", "c");
    big.use["b"] = nn::Use::Deleted;
    std::string prev = "a";
    for (int i = 0; i < 4500; ++i) {
        const std::string k = "n" + std::to_string(i);
        big.Link(prev, k);
        prev = k;
    }
    big.Link(prev, "c");
    nn::Nvpp vb = TwoMarkers({"a", "b", "c"});
    r = nn::Repair(&vb, big, nn::RepairOptions());
    CHECK(r.unresolved.empty() && vb.paths[1].size() == 4502 && vb.paths[1].front().key == "a" && vb.paths[1].back().key == "c");
    bool linked = vb.paths[1].size() == 4502;
    for (size_t i = 0; linked && i + 1 < vb.paths[1].size(); ++i) {
        const auto& o = big.out[vb.paths[1][i].key];
        linked = std::find(o.begin(), o.end(), vb.paths[1][i + 1].key) != o.end();
    }
    CHECK(linked);
    // The whole path searched again after local detours fail (the bad step is far from both ends), through more than 4,000 navmeshes that lead nowhere first.
    TG farG;
    const char* road[] = {"a", "s1", "s2", "s3", "s4", "b", "t1", "t2", "t3", "t4", "c"};
    for (int i = 0; i + 1 < 11; ++i) farG.Link(road[i], road[i + 1]);
    farG.use["b"] = nn::Use::Deleted;
    for (int i = 0; i < 5000; ++i) {
        const std::string f = "f" + std::to_string(i);
        farG.out["a"].push_back(f);
        farG.out[f].push_back("g" + std::to_string(i));
        farG.out["g" + std::to_string(i)].push_back("a");
    }
    farG.Link("a", "q");
    farG.Link("q", "c");
    nn::Nvpp vf = TwoMarkers({"a", "s1", "s2", "s3", "s4", "b", "t1", "t2", "t3", "t4", "c"});
    r = nn::Repair(&vf, farG, nn::RepairOptions());
    CHECK(r.unresolved.empty() && r.changes.size() == 2 && r.changes[0].how == "search" && Keys(vf.paths[1]) == SV({"a", "q", "c"}) && Keys(vf.paths[2]) == SV({"c", "q", "a"}));
    // A limit that stops the search says so: "within the search limit", and the route may still exist.
    nn::Nvpp vl = TwoMarkers({"a", "s1", "s2", "s3", "s4", "b", "t1", "t2", "t3", "t4", "c"});
    nn::RepairOptions lim;
    lim.searchLimit = 100;
    r = nn::Repair(&vl, farG, lim);
    CHECK(!r.unresolved.empty() && r.unresolved[0].capped && Keys(vl.paths[1]) == SV({"a", "s1", "s2", "s3", "s4", "b", "t1", "t2", "t3", "t4", "c"}) && r.unresolved[0].why.find("within the search limit of 100") != std::string::npos);
    // No route at all: said as such, with the number of navmeshes looked at.
    TG none;
    none.Link("a", "b");
    none.Link("b", "c");
    none.use["b"] = nn::Use::Deleted;
    nn::Nvpp vn = TwoMarkers({"a", "b", "c"});
    r = nn::Repair(&vn, none, nn::RepairOptions());
    CHECK(r.unresolved.size() == 2 && !r.unresolved[0].capped && r.unresolved[0].why.find("no route exists") != std::string::npos);
}

// A hop whose first navmesh has no edge link to the second (rule C-NAVM-054) is found, and re-routed when asked.
void TestNvppRepairHops() {
    // a - x and a - d - c; x leads back to a only: the hop x -> c has no link.
    TG g;
    g.out["a"] = {"x", "d"};
    g.out["x"] = {"a"};
    g.out["d"] = {"c", "a"};
    g.out["c"] = {"d"};
    nn::Nvpp v = TwoMarkers({"a", "x", "c"});
    CHECK(nn::Problems(v, g).empty());
    const auto hops = nn::UnlinkedHops(v, g);
    CHECK(hops.size() == 2 && hops[0].a == "x" && hops[0].b == "c" && hops[0].paths == std::vector<size_t>({1}) && hops[1].a == "c" && hops[1].b == "x");
    // Not asked: untouched.
    nn::Nvpp same = v;
    CHECK(!nn::Repair(&same, g, nn::RepairOptions()).Changed());
    nn::RepairOptions o;
    o.fixHops = true;
    const nn::RepairResult r = nn::Repair(&v, g, o);
    CHECK(r.unresolved.empty() && r.changes.size() == 2 && Keys(v.paths[1]) == SV({"a", "d", "c"}) && Keys(v.paths[2]) == SV({"c", "d", "a"}));
    CHECK(nn::UnlinkedHops(v, g).empty());
    CHECK(r.changes[0].why.find("has no edge link") != std::string::npos);
    // Only the hops that touch the navmeshes given.
    nn::Nvpp w = TwoMarkers({"a", "x", "c"});
    const std::set<std::string> touch = {"zz"};
    o.hopsOnly = &touch;
    CHECK(!nn::Repair(&w, g, o).Changed());
    // A hop with no route: reported once, the path left.
    TG bad;
    bad.out["a"] = {"x"};
    bad.out["x"] = {"a"};
    bad.out["c"] = {"x"};
    nn::Nvpp u = TwoMarkers({"a", "x", "c"});
    o.hopsOnly = nullptr;
    const nn::RepairResult r2 = nn::Repair(&u, bad, o);
    CHECK(r2.unresolved.size() == 1 && r2.unresolved[0].path == 1 && r2.unresolved[0].key == "x" && r2.unresolved[0].key2 == "c" && Keys(u.paths[1]) == SV({"a", "x", "c"}));
}

// A re-route never names a navmesh of a plugin that is not a master yet (no master is added for a route): reported, whatever else the graph holds.
void TestNvppRepairMasters() {
    TGM g;
    g.Link("sky:a", "sky:b");
    g.Link("sky:b", "sky:c");
    g.Link("sky:a", "mod.esp:d");
    g.Link("mod.esp:d", "sky:c");
    g.use["sky:b"] = nn::Use::Deleted;
    g.needMaster = {"mod.esp"};
    auto make = [&] {
        nn::Nvpp v;
        nn::Marker m0, m1;
        m0.nav = St("sky:a"), m0.index = 0, m1.nav = St("sky:c"), m1.index = 1;
        v.markers = {m0, m1};
        v.paths = {Path({"sky:a"}), Path({"sky:a", "sky:b", "sky:c"}), Path({"sky:c", "sky:b", "sky:a"}), Path({"sky:c"})};
        return v;
    };
    nn::Nvpp v = make();
    nn::RepairResult r = nn::Repair(&v, g, nn::RepairOptions());
    CHECK(!r.Changed() && r.unresolved.size() == 2);
    CHECK(r.unresolved[0].why.find("no master is added") != std::string::npos && Keys(v.paths[1]) == SV({"sky:a", "sky:b", "sky:c"}));
    // A route through the masters' own navmeshes is taken.
    g.Link("sky:a", "sky:e");
    g.Link("sky:e", "sky:c");
    nn::Nvpp x = make();
    r = nn::Repair(&x, g, nn::RepairOptions());
    CHECK(r.unresolved.empty() && Keys(x.paths[1]) == SV({"sky:a", "sky:e", "sky:c"}));
    // Never nameable: not used.
    struct NoD : TG {
        Name NameOf(const std::string& k) override { return k == "d" ? Name::No : Name::Now; }
    } nd;
    nd.Link("a", "b");
    nd.Link("b", "c");
    nd.Link("a", "d");
    nd.Link("d", "c");
    nd.use["b"] = nn::Use::Deleted;
    nn::Nvpp y = TwoMarkers({"a", "b", "c"});
    r = nn::Repair(&y, nd, nn::RepairOptions());
    CHECK(!r.Changed() && r.unresolved.size() == 2);
}

// --- the worlds ---------------------------------------------------------------------------------------------------------------

constexpr uint32_t kNone16 = 0xFFFF;

// The navmesh that fills cell (x, y), with its links to the neighbours that exist.
Mesh RoadMesh(int x, int y, const std::set<std::pair<int, int>>& cells, int cols, int rows) {
    Mesh m;
    m.world = kWorldId, m.gx = static_cast<int16_t>(x), m.gy = static_cast<int16_t>(y);
    const float x0 = static_cast<float>(x) * 4096.0f, x1 = x0 + 4096.0f, y0 = static_cast<float>(y) * 4096.0f, y1 = y0 + 4096.0f;
    m.verts = {{x0, y0, 0}, {x1, y0, 0}, {x1, y1, 0}, {x0, y1, 0}};
    m.tris = {{{0, 1, 2}, {kNone16, kNone16, 1}, 0}, {{0, 2, 3}, {0, kNone16, kNone16}, 0}};
    auto idOf = [&](int cx, int cy) { return 0x800u + static_cast<uint32_t>(cx + cy * cols); };
    auto add = [&](size_t tri, int edge, int cx, int cy, uint16_t targetTri) {
        if (!cells.count({cx, cy}) || cx < 0 || cy < 0 || cx >= cols || cy >= rows) return;
        m.tris[tri].n[edge] = static_cast<uint16_t>(m.links.size());
        m.tris[tri].word |= 1u << edge;
        m.links.push_back({0, idOf(cx, cy), targetTri});
    };
    add(0, 0, x, y - 1, 1);  // south: its north edge is t1 edge 1
    add(0, 1, x + 1, y, 1);  // east: its west edge is t1 edge 2
    add(1, 1, x, y + 1, 0);  // north: its south edge is t0 edge 0
    add(1, 2, x - 1, y, 0);  // west: its east edge is t0 edge 1
    Regrid(m);
    return m;
}

struct Road {
    int cols = 2, rows = 2;
    std::set<std::pair<int, int>> cells;  // the cells that have a navmesh
    std::set<std::pair<int, int>> empty;  // those whose navmesh has no triangles
    std::set<std::pair<int, int>> bare;   // those whose navmesh has no edge links (the others still link to it)
    std::vector<std::vector<uint32_t>> paths;
    std::vector<std::pair<uint32_t, uint32_t>> markers;
    uint32_t IdOf(int x, int y) const { return 0x800u + static_cast<uint32_t>(x + y * cols); }
    Road(int c, int r) : cols(c), rows(r) {
        for (int x = 0; x < c; ++x)
            for (int y = 0; y < r; ++y) cells.insert({x, y});
    }
    Bytes NvppBytes() const {
        Bytes b;
        U32(&b, static_cast<uint32_t>(paths.size()));
        for (const auto& p : paths) {
            U32(&b, static_cast<uint32_t>(p.size()));
            for (uint32_t s : p) U32(&b, s);
        }
        U32(&b, static_cast<uint32_t>(markers.size()));
        for (const auto& m : markers) U32(&b, m.first), U32(&b, m.second);
        return b;
    }
    // Skyrim.esm: the cells, their navmeshes, and a NAVI with the entries and the path list.
    void Write(navops_tests::NopsWorld& w) const {
        std::vector<CellDef> defs;
        std::vector<Bytes> nvmi;
        for (const auto& c : cells) {
            Mesh m = RoadMesh(c.first, c.second, cells, cols, rows);
            if (bare.count(c)) {
                m.links.clear();
                for (auto& t : m.tris) t.word = 0, t.n[0] = t.n[1] = kNone16;
                m.tris[0].n[2] = 1, m.tris[1].n[0] = 0, m.tris[1].n[1] = m.tris[1].n[2] = kNone16;
            }
            const uint32_t id = IdOf(c.first, c.second);
            if (empty.count(c)) {
                Mesh e;
                e.world = kWorldId, e.gx = static_cast<int16_t>(c.first), e.gy = static_cast<int16_t>(c.second);
                defs.push_back({0x100u + id - 0x800u, c.first, c.second, {{id, e}}, {}, {}});
                continue;
            }
            defs.push_back({0x100u + id - 0x800u, c.first, c.second, {{id, m}}, {}, {}});
            NviSpec s{id};
            for (const Link& l : m.links) s.edge.push_back(l.navmesh);
            s.pref = s.edge;
            nvmi.push_back(Nvmi(s, m));
        }
        Bytes body = Sub("NVER", Bytes{12, 0, 0, 0});
        for (const Bytes& e : nvmi) body = Join({body, Sub("NVMI", e)});
        body = Join({body, Sub("NVPP", NvppBytes())});
        Bytes navi = Group(Label("NAVI"), 0, Rec("NAVI", 0, 0x00012FB4, body));
        WriteStub(w.dir / L"Skyrim.esm", 1, {}, Join({navi, Wrld(defs)}));
        w.LoadOrder({});
    }
};

struct PathList {
    std::vector<std::vector<uint32_t>> paths;
    std::vector<std::pair<uint32_t, uint32_t>> markers;
    bool ok = false;
};
// The NVPP of the NAVI (0x00012FB4) a plugin holds; FormIDs as the plugin stores them.
PathList ReadPaths(const Bytes& file) {
    PathList out;
    for (const auto& sub : SubsOf(file, 0x00012FB4)) {
        if (sub.first != "NVPP") continue;
        const Bytes& b = sub.second;
        nn::Nvpp v;
        std::string why;
        if (!nn::Parse(b.data(), b.size(), [](uint32_t s) { return std::to_string(s); }, &v, &why)) return out;
        for (const auto& p : v.paths) {
            std::vector<uint32_t> ids;
            for (const nn::Step& s : p) ids.push_back(s.raw);
            out.paths.push_back(ids);
        }
        for (const nn::Marker& m : v.markers) out.markers.push_back({m.nav.raw, m.index});
        out.ok = true;
    }
    return out;
}
using IdList = std::vector<uint32_t>;
using Mk = std::vector<std::pair<uint32_t, uint32_t>>;

std::string DropOp(uint32_t id, const char* extra = "") {
    char b[160];
    snprintf(b, sizeof(b), R"({"op":"drop-navmesh","navmesh":"Skyrim.esm:%06X","patch":"yes"%s})", id, extra);
    return b;
}

std::string Report(const OpResult& r) { return ResultJson(r); }

// The C-NAVM-050..054 findings the plugin `out` gets from check (its own path list against it and its masters): written next to its masters under `name`, judged
// as the member after `before` (the plugins of the load order up to it).
size_t PathFindings(navops_tests::NopsWorld& w, const Bytes& out, const char* name, std::vector<const char*> before) {
    WriteBytes(w.dir / name, out);
    navscan::NavCache cache(g_catalog, {w.dir.wstring()});
    std::string why;
    std::vector<navscan::NavCache::Loaded*> members;
    before.push_back(name);
    for (const char* n : before) members.push_back(cache.Get(n, &why));
    navscan::NavWorld world(cache, members);
    navscan::Options o;
    o.enabled = [](const std::string& id) { return id >= "C-NAVM-050" && id <= "C-NAVM-054"; };
    std::vector<navscan::Finding> found;
    world.CheckMember(members.size() - 1, o, &found);
    return found.size();
}

void TestNvppDropReroutes() {
    // 2 x 2: A 800 (0,0), B 801 (1,0), D 802 (0,1), C 803 (1,1). Roads A - B - C; the way round is A - D - C.
    navops_tests::NopsWorld w(L"skqeedit_nvpp_drop");
    Road road(2, 2);
    road.markers = {{0x800, 0}, {0x803, 1}};
    road.paths = {{0x800}, {0x800, 0x801, 0x803}, {0x803, 0x801, 0x800}, {0x803}};
    road.Write(w);
    navops_tests::NopRun run(w, DropOp(0x801));
    CHECK(run.r.ok);
    if (!run.r.ok) printf("  %s: %s\n", run.r.code.c_str(), run.r.message.c_str());
    if (!run.r.ok) return;
    const PathList pl = ReadPaths(run.Out());
    CHECK(pl.ok && pl.paths.size() == 4 && pl.markers.size() == 2);
    if (pl.ok && pl.paths.size() == 4) {
        CHECK(pl.paths[1] == IdList({0x800, 0x802, 0x803}) && pl.paths[2] == IdList({0x803, 0x802, 0x800}));
        CHECK(pl.paths[0] == IdList({0x800}) && pl.paths[3] == IdList({0x803}));
        CHECK(pl.markers == Mk({{0x800, 0}, {0x803, 1}}));
    }
    // What it says: each change with the path, the old step, the new step and why.
    const Value* nv = run.Get("nvpp");
    CHECK(nv && nv->Find("rerouted") && nv->Find("rerouted")->Items().size() == 2);
    if (nv && nv->Find("rerouted") && nv->Find("rerouted")->Items().size() == 2) {
        const Value& c = nv->Find("rerouted")->Items()[0];
        CHECK(c.Find("path")->AsInt() == 1 && c.Find("old_steps")->Items()[0].AsString() == "Skyrim.esm:000801" && c.Find("new_steps")->Items()[0].AsString() == "Skyrim.esm:000802");
        CHECK(c.Find("why")->AsString().find("dropped") != std::string::npos);
    }
    CHECK(run.Get("nvpp_paths_naming_navmesh") && run.Get("nvpp_paths_naming_navmesh")->AsInt() == 2);
    CHECK(run.Get("nvpp_routes_left") && !run.Get("nvpp_routes_left")->AsBool());
    bool changeListed = false;
    for (const auto& ch : run.r.changes) changeListed = changeListed || (std::string(ch.what) == "nvpp-reroute" && ch.before.find("000801") != std::string::npos && ch.after.find("000802") != std::string::npos);
    CHECK(changeListed);
    // The patch reads back: the path list that wins no longer names the dropped navmesh (the check says nothing about it).
    // A navmesh that is on no path: the list is not touched, no NAVI path is written.
    navops_tests::NopRun quiet(w, DropOp(0x802));
    CHECK(quiet.r.ok);
    if (quiet.r.ok) {
        const PathList q = ReadPaths(quiet.Out());
        CHECK(!q.ok || q.paths[1] == IdList({0x800, 0x801, 0x803}));
        CHECK(quiet.Get("nvpp_paths_naming_navmesh") && quiet.Get("nvpp_paths_naming_navmesh")->AsInt() == 0);
    }
}

void TestNvppDropChain() {
    // 3 x 2: A 800 B 801 C 802 (y 0), D 803 E 804 F 805 (y 1). A - B - C; the way round is A - D - E - F - C: three navmeshes.
    navops_tests::NopsWorld w(L"skqeedit_nvpp_chain");
    Road road(3, 2);
    road.markers = {{0x800, 0}, {0x802, 1}};
    road.paths = {{0x800}, {0x800, 0x801, 0x802}, {0x802, 0x801, 0x800}, {0x802}};
    road.Write(w);
    navops_tests::NopRun run(w, DropOp(0x801));
    CHECK(run.r.ok);
    if (!run.r.ok) printf("  %s: %s\n", run.r.code.c_str(), run.r.message.c_str());
    if (!run.r.ok) return;
    const PathList pl = ReadPaths(run.Out());
    CHECK(pl.ok && pl.paths.size() == 4 && pl.paths[1] == IdList({0x800, 0x803, 0x804, 0x805, 0x802}) && pl.paths[2] == IdList({0x802, 0x805, 0x804, 0x803, 0x800}));
}

void TestNvppDropNoBridge() {
    // 3 x 1: A - B - C and nothing else. The route cannot be mended: a question, nothing written; confirmed, the rest is written and the path is said.
    navops_tests::NopsWorld w(L"skqeedit_nvpp_nobridge");
    Road road(3, 1);
    road.markers = {{0x800, 0}, {0x802, 1}};
    road.paths = {{0x800}, {0x800, 0x801, 0x802}, {0x802, 0x801, 0x800}, {0x802}};
    road.Write(w);
    navops_tests::NopRun q(w, DropOp(0x801));
    CHECK(!q.r.ok && q.r.code == "nvpp_route" && q.r.confirm == "nvpp_route");
    CHECK(q.r.message.find("could not be re-routed") != std::string::npos && q.r.message.find("no route exists") != std::string::npos);
    navops_tests::NopRun yes(w, DropOp(0x801, R"(,"confirm":["nvpp_route"])"));
    CHECK(yes.r.ok);
    if (!yes.r.ok) return;
    const PathList pl = ReadPaths(yes.Out());
    CHECK(!pl.ok || pl.paths[1] == IdList({0x800, 0x801, 0x802}));
    CHECK(yes.Get("nvpp_routes_left") && yes.Get("nvpp_routes_left")->AsBool());
    CHECK(Report(yes.r).find("still runs through") != std::string::npos);
}

void TestNvppDropMarker() {
    // The dropped navmesh is a road marker (A, index 0 of three): a question; confirmed, the marker and its paths go and the indices close up.
    navops_tests::NopsWorld w(L"skqeedit_nvpp_marker");
    Road road(3, 1);
    road.markers = {{0x800, 0}, {0x801, 1}, {0x802, 2}};
    road.paths = {{0x800}, {0x800, 0x801}, {0x800, 0x801, 0x802}, {0x801, 0x800}, {0x801}, {0x801, 0x802}, {0x802, 0x801, 0x800}, {0x802, 0x801}, {0x802}};
    road.Write(w);
    navops_tests::NopRun q(w, DropOp(0x800));
    CHECK(!q.r.ok && q.r.code == "nvpp_route" && q.r.message.find("road marker") != std::string::npos);
    navops_tests::NopRun yes(w, DropOp(0x800, R"(,"confirm":["nvpp_route"])"));
    CHECK(yes.r.ok);
    if (!yes.r.ok) {
        printf("  %s: %s\n", yes.r.code.c_str(), yes.r.message.c_str());
        return;
    }
    const PathList pl = ReadPaths(yes.Out());
    CHECK(pl.ok && pl.markers == Mk({{0x801, 0}, {0x802, 1}}));
    CHECK(pl.ok && pl.paths.size() == 4 && pl.paths[0] == IdList({0x801}) && pl.paths[1] == IdList({0x801, 0x802}) && pl.paths[2] == IdList({0x802, 0x801}) && pl.paths[3] == IdList({0x802}));
}

// finalize-navmesh deletes a navmesh with no triangles (the Creation Kit saves it as a deleted record): the paths through it are re-routed in the NAVI it writes.
void TestNvppFinalizeEmpty() {
    navops_tests::NopsWorld w(L"skqeedit_nvpp_fin");
    Road road(2, 2);
    road.empty.insert({1, 0});
    road.markers = {{0x800, 0}, {0x803, 1}};
    road.paths = {{0x800}, {0x800, 0x801, 0x803}, {0x803, 0x801, 0x800}, {0x803}};
    road.Write(w);
    Fixture f(navops_tests::EmptyPatch(), "skqeedit-patch.esp");
    f.ed->SetDataFolder(w.dir.wstring());
    f.ed->SetLoadOrderPath((w.dir / L"plugins.txt").wstring());
    std::string copy = "{\"op\":\"copy-as-override\",\"from\":\"" + std::filesystem::path(w.dir / L"Skyrim.esm").u8string() + "\",\"form\":\"Skyrim.esm:000801\"}";
    for (size_t i = copy.find('\\'); i != std::string::npos; i = copy.find('\\', i + 2)) copy.insert(i, "\\");
    OpResult r = f.ed->Apply(Op(copy.c_str()));
    CHECK(r.ok);
    r = f.ed->Apply(Op(R"({"op":"finalize-navmesh","cell":"Skyrim.esm:000101","empty-navmeshes":"delete"})"));
    CHECK(r.ok);
    if (!r.ok) {
        printf("  %s: %s\n", r.code.c_str(), r.message.c_str());
        return;
    }
    const PathList pl = ReadPaths(f.Out());
    CHECK(pl.ok && pl.paths.size() == 4);
    if (pl.ok && pl.paths.size() == 4) CHECK(pl.paths[1] == IdList({0x800, 0x802, 0x803}) && pl.paths[2] == IdList({0x803, 0x802, 0x800}));
    CHECK(Report(r).find("around 1 unusable") != std::string::npos);
}

// An empty plugin whose masters are the ones given: a plugin judges and repairs its road paths among itself and its masters only.
Bytes OnMasters(std::initializer_list<const char*> masters = {"Skyrim.esm"}) { return PluginWith(0, 0x800, Bytes{}, masters); }

// repair-nvpp mends a list that already names navmeshes nothing can walk on (what the check rules say): no edge links (3), no such record (4); the same op with a navmesh given
// leaves the others.
void TestNvppRepairOp() {
    navops_tests::NopsWorld w(L"skqeedit_nvpp_repair");
    Road road(2, 2);
    road.bare.insert({1, 0});
    road.markers = {{0x800, 0}, {0x803, 1}};
    road.paths = {{0x800}, {0x800, 0x801, 0x803}, {0x803, 0x999, 0x800}, {0x803}};
    road.Write(w);
    // Both: B (no links) on the first path, 0999 (no record) on the second.
    navops_tests::NopRun both(w, R"({"op":"repair-nvpp"})", OnMasters());
    CHECK(both.r.ok);
    if (!both.r.ok) {
        printf("  %s: %s\n", both.r.code.c_str(), both.r.message.c_str());
        return;
    }
    const PathList pl = ReadPaths(both.Out());
    CHECK(pl.ok && pl.paths.size() == 4);
    if (pl.ok && pl.paths.size() == 4) CHECK(pl.paths[1] == IdList({0x800, 0x802, 0x803}) && pl.paths[2] == IdList({0x803, 0x802, 0x800}) && pl.paths[0] == IdList({0x800}));
    CHECK(both.Get("nvpp_paths_naming_navmesh") && both.Get("nvpp_paths_naming_navmesh")->AsInt() == 2);
    // Only the navmesh given: the other path is left as it is.
    navops_tests::NopRun one(w, R"({"op":"repair-nvpp","navmesh":"Skyrim.esm:000999"})", OnMasters());
    CHECK(one.r.ok);
    if (one.r.ok) {
        const PathList p1 = ReadPaths(one.Out());
        CHECK(p1.ok && p1.paths[1] == IdList({0x800, 0x801, 0x803}) && p1.paths[2] == IdList({0x803, 0x802, 0x800}));
    }
    // Nothing unusable: nothing written, nothing said.
    navops_tests::NopsWorld w2(L"skqeedit_nvpp_repair2");
    Road ok(2, 2);
    ok.markers = {{0x800, 0}, {0x803, 1}};
    ok.paths = {{0x800}, {0x800, 0x801, 0x803}, {0x803, 0x801, 0x800}, {0x803}};
    ok.Write(w2);
    navops_tests::NopRun none(w2, R"({"op":"repair-nvpp"})", OnMasters());
    CHECK(none.r.ok && none.r.changes.empty() && none.Get("nvpp_paths_naming_navmesh") && none.Get("nvpp_paths_naming_navmesh")->AsInt() == 0);
    CHECK(!ReadPaths(none.Out()).ok);
}

// The plugin Mine.esp (master Skyrim.esm) holds the navmesh X (01000800) in the empty cell (1, 0) of a 2 x 2 Skyrim.esm, with links to A (0,0) and C (1,1), and
// overrides of A and C that link back; its NAVI has a path list A - X - C. D (0,1) is the way round.
Bytes MineRoad(bool nvpp) {
    const std::set<std::pair<int, int>> cells = {{0, 0}, {0, 1}, {1, 1}, {1, 0}};
    Mesh a = RoadMesh(0, 0, cells, 2, 2), c = RoadMesh(1, 1, cells, 2, 2), x = RoadMesh(1, 0, cells, 2, 2);
    // X is 01000800 here; the links to it in A and C name it so, and X's links name A (800) and C (803); X's link to cell (1,1) is C, to (0,0) is A.
    for (Mesh* m : {&a, &c})
        for (Link& l : m->links)
            if (l.navmesh == 0x801) l.navmesh = 0x01000800;
    Bytes cellX = Join({Sub("EDID", Str("Cell")), Sub("DATA", Bytes{0, 0}), Sub("XCLC", navfin_tests::Xclc(1, 0))});
    Bytes cellA = Join({Sub("EDID", Str("Cell")), Sub("DATA", Bytes{0, 0}), Sub("XCLC", navfin_tests::Xclc(0, 0))});
    Bytes cellC = Join({Sub("EDID", Str("Cell")), Sub("DATA", Bytes{0, 0}), Sub("XCLC", navfin_tests::Xclc(1, 1))});
    auto cellRec = [&](uint32_t id, const Bytes& body, const Bytes& navm) { return Join({Rec("CELL", 0, id, body), Group(id, 6, Group(id, 9, navm))}); };
    Bytes cells3 = Join({cellRec(0x100, cellA, Navm(0x800, a)), cellRec(0x101, cellX, Navm(0x01000800, x)), cellRec(0x103, cellC, Navm(0x803, c))});
    Bytes pc = Rec("CELL", 0x400, 0x200, Join({Sub("EDID", Str("Persistent")), Sub("DATA", Bytes{0, 0}), Sub("XCLC", navfin_tests::Xclc(0, 0))}));
    Bytes world = Group(Label("WRLD"), 0, Join({Rec("WRLD", 0, kWorldId, Sub("EDID", Str("Tamriel"))), Group(kWorldId, 1, Join({pc, Group(0, 4, Group(0, 5, cells3))}))}));
    Bytes body = Sub("NVER", Bytes{12, 0, 0, 0});
    body = Join({body, Sub("NVMI", Nvmi(NviSpec{0x01000800, 0, {0x800, 0x803}}, x))});
    Bytes nv;
    if (nvpp) {
        U32(&nv, 4);
        U32(&nv, 1), U32(&nv, 0x800);
        U32(&nv, 3), U32(&nv, 0x800), U32(&nv, 0x01000800), U32(&nv, 0x803);
        U32(&nv, 3), U32(&nv, 0x803), U32(&nv, 0x01000800), U32(&nv, 0x800);
        U32(&nv, 1), U32(&nv, 0x803);
        U32(&nv, 2), U32(&nv, 0x800), U32(&nv, 0), U32(&nv, 0x803), U32(&nv, 1);
    } else {
        nv = Bytes(8, 0);
    }
    body = Join({body, Sub("NVPP", nv)});
    Bytes navi = Group(Label("NAVI"), 0, Rec("NAVI", 0, 0x00012FB4, body));
    Bytes tes4 = Join({Sub("HEDR", Hedr(1.71f, 0, 0x801)), Sub("MAST", Str("Skyrim.esm")), Sub("DATA", Bytes(8, 0)), Sub("INTV", Bytes{1, 0, 0, 0})});
    return Join({Rec("TES4", 0, 0, tes4), navi, world});
}

void TestNvppDeleteReroutes() {
    // The navmesh X (Mine.esp) is deleted; Skyrim.esm is the 2 x 2 world of the other tests (A 800, B 801, D 802, C 803) with no path list.
    navops_tests::NopsWorld w(L"skqeedit_nvpp_delete");
    Road road(2, 2);
    road.cells.erase({1, 0});
    road.Write(w);
    const Bytes mine = MineRoad(true);
    {
        std::ofstream o(w.dir / L"Mine.esp", std::ios::binary);
        o.write(reinterpret_cast<const char*>(mine.data()), static_cast<std::streamsize>(mine.size()));
    }
    w.LoadOrder({"Mine.esp"});
    navops_tests::NopRun run(w, R"({"op":"delete-navmesh","navmesh":"Mine.esp:000800"})", mine, "Mine.esp");
    CHECK(run.r.ok);
    if (!run.r.ok) {
        printf("  %s: %s\n", run.r.code.c_str(), run.r.message.c_str());
        return;
    }
    const PathList pl = ReadPaths(run.Out());
    CHECK(pl.ok && pl.paths.size() == 4);
    if (pl.ok && pl.paths.size() == 4) CHECK(pl.paths[1] == IdList({0x800, 0x802, 0x803}) && pl.paths[2] == IdList({0x803, 0x802, 0x800}));
    CHECK(run.Get("nvpp_routes_left") && !run.Get("nvpp_routes_left")->AsBool());
    CHECK(run.Get("nvpp_paths_naming_navmesh") && run.Get("nvpp_paths_naming_navmesh")->AsInt() == 2);
}

// The masters (MAST names) a plugin file lists.
std::vector<std::string> MastersOf(const Bytes& f) {
    std::vector<std::string> out;
    if (f.size() < 24) return out;
    const uint32_t sz = f[4] | f[5] << 8 | f[6] << 16 | static_cast<uint32_t>(f[7]) << 24;
    size_t p = 24;
    const size_t end = std::min<size_t>(f.size(), 24 + sz);
    while (p + 6 <= end) {
        const std::string sig(reinterpret_cast<const char*>(&f[p]), 4);
        const size_t n = f[p + 4] | f[p + 5] << 8;
        p += 6;
        if (sig == "MAST" && p + n <= end) out.push_back(std::string(reinterpret_cast<const char*>(&f[p]), n ? n - 1 : 0));
        p += n;
    }
    return out;
}

// Writes Skyrim.esm = the road (2 x 2 grid) and a plugin that deletes the navmesh `id` of the cell (cx, cy) (cell record `cellId`).
void WriteDeleter(navops_tests::NopsWorld& w, const wchar_t* file, uint32_t cellId, int cx, int cy, uint32_t id) {
    CellDef c{cellId, cx, cy, {}, Rec("NAVM", 0x20, id, Bytes{}), {}};
    WriteStub(w.dir / file, 0, {"Skyrim.esm"}, Wrld({c}));
}

// repair-nvpp mends a navmesh that is deleted in the load order (a plugin deletes it), not only the ones the op itself drops or empties.
void TestNvppRepairDeletedOp() {
    navops_tests::NopsWorld w(L"skqeedit_nvpp_repair_del");
    Road road(2, 2);
    road.markers = {{0x800, 0}, {0x803, 1}};
    road.paths = {{0x800}, {0x800, 0x801, 0x803}, {0x803, 0x801, 0x800}, {0x803}};
    road.Write(w);
    WriteDeleter(w, L"Del.esp", 0x101, 1, 0, 0x801);
    w.LoadOrder({"Del.esp"});
    navops_tests::NopRun run(w, R"({"op":"repair-nvpp"})", OnMasters({"Skyrim.esm", "Del.esp"}));
    CHECK(run.r.ok);
    if (!run.r.ok) {
        printf("  %s: %s\n", run.r.code.c_str(), run.r.message.c_str());
        return;
    }
    const PathList pl = ReadPaths(run.Out());
    CHECK(pl.ok && pl.paths.size() == 4);
    if (pl.ok && pl.paths.size() == 4) CHECK(pl.paths[1] == IdList({0x800, 0x802, 0x803}) && pl.paths[2] == IdList({0x803, 0x802, 0x800}));
    const Value* nv = run.Get("nvpp");
    CHECK(nv && nv->Find("rerouted") && nv->Find("rerouted")->Items().size() == 2 && nv->Find("paths_rerouted") && nv->Find("paths_rerouted")->AsInt() == 2);
    CHECK(nv && nv->Find("rerouted")->Items()[0].Find("why")->AsString().find("deleted") != std::string::npos);
    CHECK(run.Get("nvpp_routes_left") && !run.Get("nvpp_routes_left")->AsBool());
    // The rules agree: the list as it was has the error 050, the repaired plugin has none.
    CHECK(run.List("masters_added_for_routes").empty());
}

// repair-nvpp also re-routes a hop no edge link joins (rule C-NAVM-054).
void TestNvppRepairHopOp() {
    navops_tests::NopsWorld w(L"skqeedit_nvpp_repair_hop");
    Road road(3, 1);
    road.markers = {{0x800, 0}, {0x802, 1}};
    road.paths = {{0x800}, {0x800, 0x802}, {0x802, 0x800}, {0x802}};  // A and C are not neighbours: A - C has no edge link
    road.Write(w);
    navops_tests::NopRun run(w, R"({"op":"repair-nvpp"})", OnMasters());
    CHECK(run.r.ok);
    if (!run.r.ok) {
        printf("  %s: %s\n", run.r.code.c_str(), run.r.message.c_str());
        return;
    }
    const PathList pl = ReadPaths(run.Out());
    CHECK(pl.ok && pl.paths.size() == 4);
    if (pl.ok && pl.paths.size() == 4) CHECK(pl.paths[1] == IdList({0x800, 0x801, 0x802}) && pl.paths[2] == IdList({0x802, 0x801, 0x800}));
    const Value* nv = run.Get("nvpp");
    CHECK(nv && nv->Find("hops_not_linked") && nv->Find("hops_not_linked")->AsInt() == 2);
    CHECK(nv && nv->Find("rerouted") && nv->Find("rerouted")->Items().size() == 2 && nv->Find("rerouted")->Items()[0].Find("why")->AsString().find("has no edge link") != std::string::npos);
    // A drop does not touch a hop that was already broken: only the paths through the navmesh it drops.
    navops_tests::NopRun drop(w, DropOp(0x801));
    CHECK(drop.r.ok);
    if (drop.r.ok) {
        const PathList p2 = ReadPaths(drop.Out());
        CHECK(!p2.ok || p2.paths[1] == IdList({0x800, 0x802}));
        CHECK(drop.Get("nvpp_paths_naming_navmesh") && drop.Get("nvpp_paths_naming_navmesh")->AsInt() == 0);
    }
}

// Skyrim.esm: the 2 x 2 road without D (0,1), B (1,0) with no edge links, the path A - B - C. Other.esp (master Skyrim.esm) holds the navmesh X (01000800) in the empty
// cell (0,1) and overrides A and C with links to it: the only way round B is through a navmesh of a plugin that is not a master of the patch.
void WriteMasterRouteWorld(navops_tests::NopsWorld& w, Road* roadOut = nullptr) {
    Road road(2, 2);
    road.cells.erase({0, 1});
    road.bare.insert({1, 0});
    road.markers = {{0x800, 0}, {0x803, 1}};
    road.paths = {{0x800}, {0x800, 0x801, 0x803}, {0x803, 0x801, 0x800}, {0x803}};
    road.Write(w);
    const std::set<std::pair<int, int>> cells = {{0, 0}, {0, 1}, {1, 1}, {1, 0}};
    Mesh a = RoadMesh(0, 0, cells, 2, 2), c = RoadMesh(1, 1, cells, 2, 2), x = RoadMesh(0, 1, cells, 2, 2);
    for (Mesh* m : {&a, &c})
        for (Link& l : m->links)
            if (l.navmesh == 0x802) l.navmesh = 0x01000800;
    CellDef ca{0x100, 0, 0, {{0x800, a}}, {}, {}}, cx{0x102, 0, 1, {{0x01000800, x}}, {}, {}}, cc{0x103, 1, 1, {{0x803, c}}, {}, {}};
    WriteStub(w.dir / L"Other.esp", 0, {"Skyrim.esm"}, Wrld({ca, cx, cc}));
    w.LoadOrder({"Other.esp"});
    if (roadOut) *roadOut = road;
}

void TestNvppRepairMasterRoute() {
    navops_tests::NopsWorld w(L"skqeedit_nvpp_master_route");
    WriteMasterRouteWorld(w);
    // Other.esp is not a master of the patch: the route through it is never taken and no master is added for it. The question says the path cannot be re-routed and names no plugin.
    navops_tests::NopRun no(w, R"({"op":"repair-nvpp"})", OnMasters());
    CHECK(!no.r.ok && no.r.code == "nvpp_route" && no.r.message.find("could not be re-routed") != std::string::npos && no.r.message.find("allow-new-masters") == std::string::npos);
    // Confirmed, the path is left as it is and the plugin gets no new master; the report has no master hints.
    navops_tests::NopRun left(w, R"({"op":"repair-nvpp","confirm":["nvpp_route"]})", OnMasters());
    const Value* nv = left.Get("nvpp");
    CHECK(nv && nv->Find("unresolved") && nv->Find("unresolved")->Items().size() == 2);
    CHECK(nv && !nv->Find("masters_that_would_open_routes") && nv->Find("unresolved") && !nv->Find("unresolved")->Items()[0].Find("needs_masters"));
    CHECK(nv && nv->Find("note") && nv->Find("note")->AsString().find("NAVI is judged on the active plugin") != std::string::npos);
    CHECK(left.r.ok && !left.Get("masters_added_for_routes"));
    if (left.r.ok) {
        const std::vector<std::string> ms = MastersOf(left.Out());
        CHECK(std::find(ms.begin(), ms.end(), "Other.esp") == ms.end());
    }
    // The option is gone: allow-new-masters is refused, saying a route never adds a master.
    navops_tests::NopRun opt(w, R"({"op":"repair-nvpp","allow-new-masters":true})", OnMasters());
    CHECK(!opt.r.ok && opt.r.code == "bad_op" && opt.r.message.find("never adds a master") != std::string::npos);
    // With Other.esp already a master of the plugin (as the scope step of a patch has it): the route runs through its navmesh, and no master is added.
    navops_tests::NopRun yes(w, R"({"op":"repair-nvpp"})", OnMasters({"Skyrim.esm", "Other.esp"}));
    CHECK(yes.r.ok);
    if (!yes.r.ok) {
        printf("  %s: %s\n", yes.r.code.c_str(), yes.r.message.c_str());
        return;
    }
    const Bytes out = yes.Out();
    CHECK(MastersOf(out) == std::vector<std::string>({"Skyrim.esm", "Other.esp"}));
    const PathList pl = ReadPaths(out);
    CHECK(pl.ok && pl.paths.size() == 4);
    if (pl.ok && pl.paths.size() == 4) CHECK(pl.paths[1] == IdList({0x800, 0x01000800, 0x803}) && pl.paths[2] == IdList({0x803, 0x01000800, 0x800}) && pl.paths[0] == IdList({0x800}));
    CHECK(yes.List("masters_added_for_copied_list").empty());
    // The master stays when the plugin's masters are cleaned (a path step names it).
    const OpResult cm = yes.f->ed->Apply(Op(R"({"op":"clean-masters"})"));
    CHECK(cm.ok);
    const std::vector<std::string> after = MastersOf(yes.Out());
    CHECK(std::find(after.begin(), after.end(), "Other.esp") != after.end());
}

// A master a route step was built on is kept when the masters are cleaned, whatever a plugin that is not a master holds. Skyrim.esm: the 2 x 2 road with B (1,0) and
// D (0,1) bare (no edge links of their own), the path A - B - C. M.esp (a master of the patch) overrides A, C and D with full links: the route A - D - C exists
// only in M's copies. P.esp (not a master, loads after M) overrides the same three navmeshes: the whole load order's winner of each is P's.
void TestNvppMasterKeptForRoute() {
    navops_tests::NopsWorld w(L"skqeedit_nvpp_master_kept");
    Road road(2, 2);
    road.bare.insert({1, 0});
    road.bare.insert({0, 1});
    road.markers = {{0x800, 0}, {0x803, 1}};
    road.paths = {{0x800}, {0x800, 0x801, 0x803}, {0x803, 0x801, 0x800}, {0x803}};
    road.Write(w);
    const std::set<std::pair<int, int>> cells = {{0, 0}, {0, 1}, {1, 1}, {1, 0}};
    Mesh a = RoadMesh(0, 0, cells, 2, 2), c = RoadMesh(1, 1, cells, 2, 2), d = RoadMesh(0, 1, cells, 2, 2);
    CellDef ca{0x100, 0, 0, {{0x800, a}}, {}, {}}, cd{0x102, 0, 1, {{0x802, d}}, {}, {}}, cc{0x103, 1, 1, {{0x803, c}}, {}, {}};
    WriteStub(w.dir / L"M.esp", 0, {"Skyrim.esm"}, Wrld({ca, cd, cc}));
    WriteStub(w.dir / L"P.esp", 0, {"Skyrim.esm"}, Wrld({ca, cd, cc}));
    w.LoadOrder({"M.esp", "P.esp"});
    navops_tests::NopRun run(w, R"({"op":"repair-nvpp"})", OnMasters({"Skyrim.esm", "M.esp"}));
    CHECK(run.r.ok);
    if (!run.r.ok) {
        printf("  %s: %s\n", run.r.code.c_str(), run.r.message.c_str());
        return;
    }
    const PathList pl = ReadPaths(run.Out());
    CHECK(pl.ok && pl.paths.size() == 4);
    if (pl.ok && pl.paths.size() == 4) CHECK(pl.paths[1] == IdList({0x800, 0x802, 0x803}));
    CHECK(MastersOf(run.Out()) == std::vector<std::string>({"Skyrim.esm", "M.esp"}));
    // The plain clean-masters (the load order given) keeps M.esp for its own reason: NVPP steps are no master rule 3 (they hold no triangle index), but the route
    // A - D - C is valid only in M's copies, and without M.esp the patch's own check gets C-NAVM-052 on D (nvpp_route).
    CHECK(PathFindings(w, run.Out(), "PatchPre.esp", {"Skyrim.esm", "M.esp"}) == 0);
    const OpResult cm = run.f->ed->Apply(Op(R"({"op":"clean-masters","report":true})"));
    CHECK(cm.ok);
    CHECK(MastersOf(run.Out()) == std::vector<std::string>({"Skyrim.esm", "M.esp"}));
    CHECK(PathFindings(w, run.Out(), "PatchClean.esp", {"Skyrim.esm", "M.esp"}) == 0);
    bool named = false;
    for (const std::string& n : cm.notes) named = named || (n.find("M.esp") != std::string::npos && n.find("nvpp_route") != std::string::npos);
    CHECK(named);
    // Without the master the same patch would be judged worse: its own check against Skyrim.esm alone finds the route broken (what the keep prevents).
    {
        navops_tests::NopRun bad(w, R"({"op":"repair-nvpp"})", OnMasters({"Skyrim.esm", "M.esp"}));
        CHECK(bad.r.ok);
        const OpResult cmNoRoute = bad.f->ed->Apply(Op(R"({"op":"clean-masters","winners":false})"));
        CHECK(cmNoRoute.ok);
        CHECK(MastersOf(bad.Out()) == std::vector<std::string>({"Skyrim.esm"}));
        CHECK(PathFindings(w, bad.Out(), "PatchBad.esp", {"Skyrim.esm"}) > 0);
    }
    // Without --data the refusal says why: the plugin has a path list of its own, the master's file has to be read, and winners:false judges by FormIDs only.
    {
        Fixture g(run.Out(), "Patch.esp");
        const OpResult nd = g.ed->Apply(Op(R"({"op":"clean-masters"})"));
        CHECK(!nd.ok && nd.code == "needs_data");
        CHECK(nd.message.find("path list") != std::string::npos && nd.message.find("winners") != std::string::npos && nd.message.find("--data") != std::string::npos &&
              nd.message.find("route") != std::string::npos);
    }
    // The navmesh ops' master step judges by the plugin's masters alone (winners_among_masters): the route master stays there too.
    navops_tests::NopRun step(w, R"({"op":"repair-nvpp"})", OnMasters({"Skyrim.esm", "M.esp"}));
    CHECK(step.r.ok);
    const OpResult cs = step.f->ed->Apply(Op(R"({"op":"clean-masters","report":true,"winners_among_masters":true})"));
    CHECK(cs.ok);
    CHECK(MastersOf(step.Out()) == std::vector<std::string>({"Skyrim.esm", "M.esp"}));
}

// A master the load order does not list (not active) is ordered where the plugin's master list puts it, not after every listed plugin: M.esp (not in plugins.txt) comes before Q.esp in the
// patch's masters, so Q.esp's bare copy of D wins in the view, the route A - D - C is invalid with every master as it is without them, and M.esp is not kept for it.
void TestNvppMasterRouteUnlistedMaster() {
    navops_tests::NopsWorld w(L"skqeedit_nvpp_master_unlisted");
    Road road(2, 2);
    road.bare.insert({1, 0});
    road.bare.insert({0, 1});
    road.markers = {{0x800, 0}, {0x803, 1}};
    road.paths = {{0x800}, {0x800, 0x802, 0x803}, {0x803, 0x802, 0x800}, {0x803}};
    road.Write(w);
    const std::set<std::pair<int, int>> cells = {{0, 0}, {0, 1}, {1, 1}, {1, 0}};
    Mesh a = RoadMesh(0, 0, cells, 2, 2), c = RoadMesh(1, 1, cells, 2, 2), d = RoadMesh(0, 1, cells, 2, 2), bare = RoadMesh(0, 1, cells, 2, 2);
    bare.links.clear();
    for (auto& t : bare.tris) t.word = 0, t.n[0] = t.n[1] = kNone16;
    bare.tris[0].n[2] = 1, bare.tris[1].n[0] = 0, bare.tris[1].n[1] = bare.tris[1].n[2] = kNone16;
    CellDef ca{0x100, 0, 0, {{0x800, a}}, {}, {}}, cd{0x102, 0, 1, {{0x802, d}}, {}, {}}, cc{0x103, 1, 1, {{0x803, c}}, {}, {}};
    CellDef qd{0x102, 0, 1, {{0x802, bare}}, {}, {}};
    WriteStub(w.dir / L"M.esp", 0, {"Skyrim.esm"}, Wrld({ca, cd, cc}));
    WriteStub(w.dir / L"Q.esp", 0, {"Skyrim.esm"}, Wrld({qd}));
    w.LoadOrder({"Q.esp"});  // M.esp is not listed
    const Bytes navi = Group(Label("NAVI"), 0, Rec("NAVI", 0, 0x00012FB4, Join({Sub("NVER", Bytes{12, 0, 0, 0}), Sub("NVPP", road.NvppBytes())})));
    navops_tests::NopRun run(w, R"({"op":"clean-masters","report":true})", PluginWith(0, 0x800, navi, {"Skyrim.esm", "M.esp", "Q.esp"}));
    CHECK(run.r.ok);
    if (!run.r.ok) {
        printf("  %s: %s\n", run.r.code.c_str(), run.r.message.c_str());
        return;
    }
    CHECK(MastersOf(run.Out()) == std::vector<std::string>({"Skyrim.esm"}));
}

// The master a route was built on is present anyway when it is a master of a master the plugin keeps (Y1's two masters): then it goes. N.esp (named in keep) has M.esp as its master.
void TestNvppMasterRouteTransitive() {
    navops_tests::NopsWorld w(L"skqeedit_nvpp_master_trans");
    Road road(2, 2);
    road.bare.insert({1, 0});
    road.bare.insert({0, 1});
    road.markers = {{0x800, 0}, {0x803, 1}};
    road.paths = {{0x800}, {0x800, 0x801, 0x803}, {0x803, 0x801, 0x800}, {0x803}};
    road.Write(w);
    const std::set<std::pair<int, int>> cells = {{0, 0}, {0, 1}, {1, 1}, {1, 0}};
    Mesh a = RoadMesh(0, 0, cells, 2, 2), c = RoadMesh(1, 1, cells, 2, 2), d = RoadMesh(0, 1, cells, 2, 2);
    CellDef ca{0x100, 0, 0, {{0x800, a}}, {}, {}}, cd{0x102, 0, 1, {{0x802, d}}, {}, {}}, cc{0x103, 1, 1, {{0x803, c}}, {}, {}};
    WriteStub(w.dir / L"M.esp", 0, {"Skyrim.esm"}, Wrld({ca, cd, cc}));
    WriteStub(w.dir / L"N.esp", 0, {"Skyrim.esm", "M.esp"});
    w.LoadOrder({"M.esp", "N.esp"});
    navops_tests::NopRun run(w, R"({"op":"repair-nvpp"})", OnMasters({"Skyrim.esm", "M.esp", "N.esp"}));
    CHECK(run.r.ok);
    if (!run.r.ok) {
        printf("  %s: %s\n", run.r.code.c_str(), run.r.message.c_str());
        return;
    }
    const PathList pl = ReadPaths(run.Out());
    CHECK(pl.ok && pl.paths.size() == 4);
    if (pl.ok && pl.paths.size() == 4) CHECK(pl.paths[1] == IdList({0x800, 0x802, 0x803}));
    const OpResult cm = run.f->ed->Apply(Op(R"({"op":"clean-masters","report":true,"keep":["N.esp"]})"));
    CHECK(cm.ok);
    CHECK(MastersOf(run.Out()) == std::vector<std::string>({"Skyrim.esm", "N.esp"}));
    CHECK(PathFindings(w, run.Out(), "PatchTrans.esp", {"Skyrim.esm", "M.esp", "N.esp"}) == 0);
}

// The copied path list (a master's) names X.esp only through the step that is unusable (a deleted navmesh of X.esp); X.esp holds the only way round, and is a master of M.esp, not of the
// patch. The route never goes through it (and so never makes X.esp a master): the path is reported, not re-routed.
void TestNvppCopiedListNoRouteMaster() {
    navops_tests::NopsWorld w(L"skqeedit_nvpp_copied_route");
    Road road(2, 2);
    road.cells.erase({0, 1});
    road.bare.insert({1, 0});
    road.Write(w);
    const std::set<std::pair<int, int>> cells = {{0, 0}, {0, 1}, {1, 1}, {1, 0}};
    Mesh a = RoadMesh(0, 0, cells, 2, 2), c = RoadMesh(1, 1, cells, 2, 2), x = RoadMesh(0, 1, cells, 2, 2);
    for (Mesh* m : {&a, &c})
        for (Link& l : m->links)
            if (l.navmesh == 0x802) l.navmesh = 0x01000801;
    CellDef ca{0x100, 0, 0, {{0x800, a}}, {}, {}}, cx{0x102, 0, 1, {{0x01000801, x}}, {}, {}}, cc{0x103, 1, 1, {{0x803, c}}, {}, {}};
    cx.refs = Rec("NAVM", 0x20, 0x01000800, Bytes{});  // X.esp's own navmesh on the path is deleted
    WriteStub(w.dir / L"X.esp", 0, {"Skyrim.esm"}, Wrld({ca, cx, cc}));
    Road list(2, 2);
    list.markers = {{0x800, 0}, {0x803, 1}};
    list.paths = {{0x800}, {0x800, 0x01000800, 0x803}, {0x803, 0x01000800, 0x800}, {0x803}};
    WriteStub(w.dir / L"M.esp", 0, {"Skyrim.esm", "X.esp"}, Group(Label("NAVI"), 0, Rec("NAVI", 0, 0x00012FB4, Join({Sub("NVER", Bytes{12, 0, 0, 0}), Sub("NVPP", list.NvppBytes())}))));
    w.LoadOrder({"X.esp", "M.esp"});
    navops_tests::NopRun no(w, R"({"op":"repair-nvpp"})", OnMasters({"Skyrim.esm", "M.esp"}));
    CHECK(!no.r.ok && no.r.code == "nvpp_route");
    navops_tests::NopRun left(w, R"({"op":"repair-nvpp","confirm":["nvpp_route"]})", OnMasters({"Skyrim.esm", "M.esp"}));
    const Value* nv = left.Get("nvpp");
    CHECK(nv && nv->Find("unresolved") && nv->Find("unresolved")->Items().size() == 2);
    CHECK(left.r.ok);
    if (!left.r.ok) printf("  %s: %s\n", left.r.code.c_str(), left.r.message.c_str());
    if (left.r.ok) {
        // Nothing was re-routed, so nothing was written: no list is copied and no master (X.esp) is added for a route.
        CHECK(!ReadPaths(left.Out()).ok);
        CHECK(MastersOf(left.Out()) == std::vector<std::string>({"Skyrim.esm", "M.esp"}));
    }
}

// NAVI is judged on the active plugin (user's decision, 2026-11-30): a later plugin's path list is never consulted, said or warned about, and a plugin with no list
// of its own works from the one that wins among it and its masters. A full load-order NAVI is not supported.
void TestNvppLaterListNotConsulted() {
    navops_tests::NopsWorld w(L"skqeedit_nvpp_later");
    Road road(2, 2);
    road.bare.insert({1, 0});
    road.markers = {{0x800, 0}, {0x803, 1}};
    road.paths = {{0x800}, {0x800, 0x801, 0x803}, {0x803, 0x801, 0x800}, {0x803}};
    road.Write(w);
    const Bytes later = Group(Label("NAVI"), 0, Rec("NAVI", 0, 0x00012FB4, Join({Sub("NVER", Bytes{12, 0, 0, 0}), Sub("NVPP", road.NvppBytes())})));
    WriteStub(w.dir / L"Later.esp", 0, {"Skyrim.esm"}, later);
    w.LoadOrder({"Mid.esp", "Later.esp"});
    // Mid.esp has no list of its own: the list that wins among it and its masters is Skyrim.esm's, and Later.esp (which loads after it) is not looked at or mentioned.
    navops_tests::NopRun run(w, R"({"op":"repair-nvpp"})", OnMasters(), "Mid.esp");
    CHECK(run.r.ok);
    if (!run.r.ok) {
        printf("  %s: %s\n", run.r.code.c_str(), run.r.message.c_str());
        return;
    }
    const std::string rep = Report(run.r);
    CHECK(rep.find("Later.esp") == std::string::npos && rep.find("loads after") == std::string::npos && rep.find("navmesh-world") == std::string::npos && rep.find("runtime") == std::string::npos);
    // Skyrim.esm's list wins among its masters and has a bare navmesh on a path: it is copied into Mid.esp and re-routed there, whatever Later.esp holds.
    CHECK(ReadPaths(run.Out()).ok);
    CHECK(rep.find("NAVI is judged on the active plugin") != std::string::npos);
    // The same plugin with Later.esp left out of the load order: the same result (the later plugin changes nothing).
    w.LoadOrder({"Mid.esp"});
    navops_tests::NopRun alone(w, R"({"op":"repair-nvpp"})", OnMasters(), "Mid.esp");
    CHECK(alone.r.ok && ReadPaths(alone.Out()).ok);
    CHECK(Report(alone.r).find("Later.esp") == std::string::npos);
}

// Master rule 3 and the path list: a step of an NVPP is a FormID (a navmesh) and a road marker a FormID and the number of the marker (no triangle index), so a master
// that wins a navmesh a step names is not kept for it: NVPP steps keep a master by rule 1 only (a FormID it owns). A navmesh's edge link carries a triangle index: it still keeps it.
void TestNvppMasterRule3NoSteps() {
    navops_tests::NopsWorld w(L"skqeedit_nvpp_rule3");
    Road road(2, 2);
    road.bare.insert({1, 0});  // 000801 has no edge links: the path A - B - C is re-routed through D (000802), and a NAVI with its list is written in the patch
    road.markers = {{0x800, 0}, {0x803, 1}};
    road.paths = {{0x800}, {0x800, 0x801, 0x803}, {0x803, 0x801, 0x800}, {0x803}};
    road.Write(w);
    // M.esp wins A, C and D of the road (full copies); the patch names them only through Skyrim.esm's FormIDs.
    const std::set<std::pair<int, int>> cells = {{0, 0}, {0, 1}, {1, 1}, {1, 0}};
    Mesh a = RoadMesh(0, 0, cells, 2, 2), c = RoadMesh(1, 1, cells, 2, 2), d = RoadMesh(0, 1, cells, 2, 2);
    CellDef ca{0x100, 0, 0, {{0x800, a}}, {}, {}}, cd{0x102, 0, 1, {{0x802, d}}, {}, {}}, cc{0x103, 1, 1, {{0x803, c}}, {}, {}};
    WriteStub(w.dir / L"M.esp", 0, {"Skyrim.esm"}, Wrld({ca, cd, cc}));
    w.LoadOrder({"M.esp"});
    // The patch (masters Skyrim.esm and M.esp) holds an override of the navmesh info map whose path list has steps and markers on navmeshes M.esp wins.
    navops_tests::NopRun run(w, R"({"op":"repair-nvpp"})", OnMasters({"Skyrim.esm", "M.esp"}));
    CHECK(run.r.ok);
    if (!run.r.ok) {
        printf("  %s: %s\n", run.r.code.c_str(), run.r.message.c_str());
        return;
    }
    const PathList pl = ReadPaths(run.Out());
    CHECK(pl.ok && pl.paths.size() == 4);
    if (pl.ok && pl.paths.size() == 4) CHECK(pl.paths[1] == IdList({0x800, 0x802, 0x803}));
    const size_t pathsBefore = PathFindings(w, run.Out(), "PatchRule3Pre.esp", {"Skyrim.esm", "M.esp"});
    const OpResult cm = run.f->ed->Apply(Op(R"({"op":"clean-masters","report":true})"));
    CHECK(cm.ok);
    // Nothing in the patch points at M.esp (rule 1), it overrides nothing M.esp holds (rule 2) and has no edge link of its own (rule 3), and the route A - D - C exists in
    // Skyrim.esm's own copies as well (the judgement of the patch's own path list is the same without M.esp): M.esp goes.
    CHECK(MastersOf(run.Out()) == std::vector<std::string>({"Skyrim.esm"}));
    CHECK(pathsBefore == 0 && PathFindings(w, run.Out(), "PatchRule3.esp", {"Skyrim.esm"}) == pathsBefore);
}

// --- the integrity rules ---------------------------------------------------------------------------------------------------------

// A file (named Skyrim.esm, no masters) with the road cells A 800 (0,0), X 801 (1,0), C 802 (2,0), the path A - X - C and A, C as markers; `x` is the cell
// X's navmesh is replaced by: a mesh (any), or a deleted record.
Bytes RuleFile(const Mesh* x, bool deletedX, uint32_t pathStep, bool singleMarkerOnly = false) {
    const std::set<std::pair<int, int>> cells = {{0, 0}, {1, 0}, {2, 0}};
    Mesh a = RoadMesh(0, 0, cells, 3, 1), c = RoadMesh(2, 0, cells, 3, 1);
    CellDef ca{0x100, 0, 0, {{0x800, a}}, {}, {}}, cx{0x101, 1, 0, {}, {}, {}}, cc{0x102, 2, 0, {{0x802, c}}, {}, {}};
    if (deletedX) cx.refs = Rec("NAVM", 0x20, 0x801, Bytes{});
    else if (x) cx.navs.push_back({0x801, *x});
    Bytes body = Sub("NVER", Bytes{12, 0, 0, 0});
    body = Join({body, Sub("NVMI", Nvmi(NviSpec{0x800, 0, {0x801}}, a)), Sub("NVMI", Nvmi(NviSpec{0x802, 0, {0x801}}, c))});
    Bytes nv;
    if (singleMarkerOnly) {
        U32(&nv, 1);
        U32(&nv, 1), U32(&nv, 0x801);
        U32(&nv, 1), U32(&nv, 0x801), U32(&nv, 0);
    } else {
        U32(&nv, 4);
        U32(&nv, 1), U32(&nv, 0x800);
        U32(&nv, 3), U32(&nv, 0x800), U32(&nv, pathStep), U32(&nv, 0x802);
        U32(&nv, 3), U32(&nv, 0x802), U32(&nv, pathStep), U32(&nv, 0x800);
        U32(&nv, 1), U32(&nv, 0x802);
        U32(&nv, 2), U32(&nv, 0x800), U32(&nv, 0), U32(&nv, 0x802), U32(&nv, 1);
    }
    body = Join({body, Sub("NVPP", nv)});
    Bytes navi = Group(Label("NAVI"), 0, Rec("NAVI", 0, 0x00012FB4, body));
    Bytes door = Group(Label("DOOR"), 0, Rec("DOOR", 0, 0x900, Sub("EDID", Str("TestDoor"))));
    return navscan_tests::Plain(1, Join({door, navi, Wrld({ca, cx, cc})}));
}

void TestNvppRules() {
    const char* const ids[4] = {"C-NAVM-050", "C-NAVM-051", "C-NAVM-052", "C-NAVM-053"};
    auto counts = [&](const Bytes& f) {
        std::array<size_t, 4> n{};
        for (int i = 0; i < 4; ++i) n[static_cast<size_t>(i)] = navscan_tests::Rule(f, ids[i]);
        return n;
    };
    using A4 = std::array<size_t, 4>;
    const std::set<std::pair<int, int>> cells = {{0, 0}, {1, 0}, {2, 0}};
    // All as it should be: nothing.
    const Mesh good = RoadMesh(1, 0, cells, 3, 1);
    CHECK(counts(RuleFile(&good, false, 0x801)) == A4({0, 0, 0, 0}));
    // (1) a deleted navmesh.
    CHECK(counts(RuleFile(nullptr, true, 0x801)) == A4({1, 0, 0, 0}));
    // (2) dropped to the bottom: every z shifted so the lowest is -29999; links to it cut (the drop's finalize does), so it also has none: only rule 2 says so.
    Mesh dropped = good;
    for (auto& v : dropped.verts) v[2] -= 29999.0f;
    CHECK(counts(RuleFile(&dropped, false, 0x801)) == A4({0, 1, 0, 0}));
    // Mods drop by other amounts: far below the bottom is dropped too; just above it is not; a vertex no triangle uses (a sentinel) does not make a navmesh dropped.
    Mesh deep = good;
    for (auto& v : deep.verts) v[2] -= 88097.0f;
    CHECK(counts(RuleFile(&deep, false, 0x801)) == A4({0, 1, 0, 0}));
    Mesh justAbove = good;
    for (auto& v : justAbove.verts) v[2] = -29998.9f;
    CHECK(counts(RuleFile(&justAbove, false, 0x801)) == A4({0, 0, 0, 0}));
    Mesh sentinel = good;
    sentinel.verts.push_back({0.0f, 0.0f, -107374176.0f});
    CHECK(counts(RuleFile(&sentinel, false, 0x801)) == A4({0, 0, 0, 0}));
    // A navmesh high up but not at the bottom is fine.
    Mesh high = good;
    for (auto& v : high.verts) v[2] = -5000.0f;
    CHECK(counts(RuleFile(&high, false, 0x801)) == A4({0, 0, 0, 0}));
    // (3) no edge links.
    Mesh bare = good;
    bare.links.clear();
    for (auto& t : bare.tris) t.word = 0, t.n[0] = t.n[1] = kNone16;
    bare.tris[0].n[2] = 1, bare.tris[1].n[0] = 0, bare.tris[1].n[1] = bare.tris[1].n[2] = kNone16;
    CHECK(counts(RuleFile(&bare, false, 0x801)) == A4({0, 0, 1, 0}));
    // A marker on a navmesh with no links whose only path is its own one step: nothing.
    CHECK(counts(RuleFile(&bare, false, 0x801, true)) == A4({0, 0, 0, 0}));
    // (4) a reference to nothing, the null reference, and a record that is not a navmesh (the door 000900).
    CHECK(counts(RuleFile(&good, false, 0x999)) == A4({0, 0, 0, 1}));
    CHECK(counts(RuleFile(&good, false, 0)) == A4({0, 0, 0, 1}));
    CHECK(counts(RuleFile(&good, false, 0x900)) == A4({0, 0, 0, 1}));
    // (5) a hop no edge link joins (054): A - C with the navmesh between left out of the path; A - X - C as it should be is fine.
    CHECK(navscan_tests::Rule(RuleFile(&good, false, 0x801), "C-NAVM-054") == 0);
    CHECK(navscan_tests::Rule(RuleFile(&good, false, 0x802), "C-NAVM-054") == 2);
    {
        const auto rep = validation_tests::Validate(RuleFile(&good, false, 0x802), {"C-NAVM-054"}, "Skyrim.esm", L"");
        bool said = false;
        for (const auto& f : rep.findings)
        for (const auto& f : rep.findings)
            if (f.code == "C-NAVM-054") said = said || f.severity == "warning" && f.what.find("no edge link") != std::string::npos && f.what.find("path 1") != std::string::npos;
        CHECK(said);
    }
    // A hop from or to a navmesh that is not usable is that navmesh's finding (050-053), not a hop.
    CHECK(navscan_tests::Rule(RuleFile(nullptr, true, 0x801), "C-NAVM-054") == 0);
    // The finding says where: the navmesh, the path (the markers it runs between) and how many.
    {
        const auto rep = validation_tests::Validate(RuleFile(nullptr, true, 0x801), {"C-NAVM-050"}, "Skyrim.esm", L"");
        bool said = false;
        for (const auto& f : rep.findings)
            if (f.code == "C-NAVM-050")
                said = f.severity == "error" && f.what.find("path 1") != std::string::npos && f.what.find("Skyrim.esm:000800 to Skyrim.esm:000802") != std::string::npos && f.what.find("1 more path") != std::string::npos &&
                       f.what.find("deleted") != std::string::npos;
        CHECK(said);
    }
}

// navmesh-world: each member plugin's own NAVI is judged against that member and its masters (as check does for it): a later plugin's records and path list are not
// consulted for an earlier member, and an earlier member's list is judged although a later plugin holds a list too.
void TestNvppWorldOwnNavi() {
    navscan_tests::Sky sky(L"skqeedit_nvpp_world_own");
    const std::set<std::pair<int, int>> cells = {{0, 0}, {1, 0}, {2, 0}};
    const Mesh good = RoadMesh(1, 0, cells, 3, 1);
    WriteBytes(sky.dir / L"Skyrim.esm", RuleFile(&good, false, 0x801));
    auto navi = [&](uint32_t step) {
        Bytes nv;
        U32(&nv, 1);
        U32(&nv, 1), U32(&nv, step);
        U32(&nv, 1), U32(&nv, step), U32(&nv, 0);
        return Group(Label("NAVI"), 0, Rec("NAVI", 0, 0x00012FB4, Join({Sub("NVER", Bytes{12, 0, 0, 0}), Sub("NVPP", nv)})));
    };
    // Early.esp: its own list names a navmesh that is nowhere (053). Del.esp: deletes navmesh 000801 that Skyrim.esm's list names, and holds no NAVI.
    // Later.esp: its own list names 000801 and it deletes it itself.
    WriteStub(sky.dir / L"Early.esp", 0, {"Skyrim.esm"}, navi(0x999));
    CellDef cx{0x101, 1, 0, {}, Rec("NAVM", 0x20, 0x801, Bytes{}), {}};
    WriteStub(sky.dir / L"Del.esp", 0, {"Skyrim.esm"}, Wrld({cx}));
    WriteStub(sky.dir / L"Later.esp", 0, {"Skyrim.esm"}, Join({navi(0x801), Wrld({cx})}));
    navscan::NavCache cache(g_catalog, {sky.dir.wstring()});
    std::string why;
    auto count = [&](std::vector<const char*> names, size_t at, const char* rule) {
        std::vector<navscan::NavCache::Loaded*> members;
        for (const char* n : names) members.push_back(cache.Get(n, &why));
        navscan::NavWorld w(cache, members);
        navscan::Options o;
        o.enabled = [&](const std::string& id) { return id == rule; };
        std::vector<navscan::Finding> out;
        w.CheckMember(at, o, &out);
        return out.size();
    };
    // Skyrim.esm: its list names 000801, which Del.esp deletes: not seen (Del.esp is not a master of it and loads after it; the last list of the world is not judged instead).
    CHECK(count({"Skyrim.esm", "Del.esp"}, 0, "C-NAVM-050") == 0);
    // Early.esp: its own list is judged although Later.esp holds a list too.
    CHECK(count({"Skyrim.esm", "Early.esp", "Later.esp"}, 1, "C-NAVM-053") == 1);
    // Later.esp: its own list is judged against it and its masters (it deletes the navmesh itself).
    CHECK(count({"Skyrim.esm", "Early.esp", "Later.esp"}, 2, "C-NAVM-050") == 1);
    // A member with no list of its own (Del.esp) is judged as repair-nvpp acts on it: the list that wins among it and its masters (Skyrim.esm's), for the navmesh Del.esp
    // itself deletes (check finds what repair-nvpp repairs). Early.esp's own list is not judged against Later.esp's deletion.
    CHECK(count({"Skyrim.esm", "Del.esp"}, 1, "C-NAVM-050") == 1);
    CHECK(count({"Skyrim.esm", "Early.esp", "Later.esp"}, 1, "C-NAVM-050") == 0);
    // A member that holds no navmesh and no list gets nothing; a member whose masters are not all in the list before it is not judged, and says why.
    WriteStub(sky.dir / L"Plain.esp", 0, {"Skyrim.esm"});
    CHECK(count({"Skyrim.esm", "Plain.esp"}, 1, "C-NAVM-050") == 0);
    CHECK(count({"Early.esp"}, 0, "C-NAVM-053") == 0);
    {
        navscan::NavCache c2(g_catalog, {sky.dir.wstring()});
        std::string why2;
        std::vector<navscan::NavCache::Loaded*> alone{c2.Get("Early.esp", &why2)};
        navscan::NavWorld w2(c2, alone);
        CHECK(w2.PathsNotJudged(0).find("Skyrim.esm") != std::string::npos);
        // A member with no NAVI and no navmesh has nothing these rules could judge: nothing is said for it although its master is missing.
        std::vector<navscan::NavCache::Loaded*> plainAlone{c2.Get("Plain.esp", &why2)};
        navscan::NavWorld w3(c2, plainAlone);
        CHECK(w3.PathsNotJudged(0).empty());
    }
    // The same answers for a member alone with its masters (what check judges).
    CHECK(count({"Skyrim.esm", "Early.esp"}, 1, "C-NAVM-053") == 1);
}

// --- the real data ---------------------------------------------------------------------------------------------------------------

struct RealGraph {
    navscan::NavCache cache;
    std::vector<navscan::NavCache::Loaded*> chain;
    std::vector<std::shared_ptr<navfin::FileScan>> scans;
    navfin::View view;
    std::string error;
    RealGraph(const std::wstring& data, const std::vector<std::string>& names) : cache(g_catalog, {data}) {
        for (const std::string& n : names) {
            std::string why;
            navscan::NavCache::Loaded* l = cache.Get(n, &why);
            if (!l) {
                error = why;
                return;
            }
            chain.push_back(l);
            scans.push_back(l->scan);
        }
        view = navfin::BuildView(scans);
    }
};

nn::Nvpp LastNvpp(const std::vector<std::shared_ptr<navfin::FileScan>>& scans) {
    nn::Nvpp v;
    for (size_t i = scans.size(); i-- > 0;)
        for (const auto& s : scans[i]->naviSubs)
            if (s.sig == "NVPP") {
                const Plugin* pl = scans[i]->plugin;
                std::string why;
                nn::Parse(s.bytes.data(), s.bytes.size(), [&](uint32_t st) { return nn::ViewGraph::KeyIn(*pl, st); }, &v, &why);
                return v;
            }
    return v;
}

// The paths of a list by their markers: "from>to" -> the steps.
std::map<std::string, std::vector<std::string>> ByEnds(const nn::Nvpp& v) {
    std::map<std::string, std::vector<std::string>> m;
    for (size_t i = 0; i < v.paths.size(); ++i) {
        std::string from, to;
        if (nn::PathEnds(v, i, &from, &to)) m[from + ">" + to] = Keys(v.paths[i]);
    }
    return m;
}

// What the Creation Kit wrote for the same change, against what the rule gives. Prints one line; returns the numbers.
struct CkMatch {
    bool ran = false;
    size_t paths = 0, ckChanged = 0, oursChanged = 0, exact = 0, sameLength = 0, ourUnresolved = 0, ckChangedWeLeft = 0, weChangedCkLeft = 0, ckRemoved = 0;
    size_t splices = 0, searches = 0;
};
CkMatch CompareWithCk(const std::wstring& data, const std::wstring& ckOutput, const std::string& assumeKey, nn::Use use, bool removeMarkers, const char* label) {
    CkMatch r;
    std::string why;
    navscan::NavCache cache(g_catalog, {data});
    navscan::NavCache::Loaded* out = cache.Open(ckOutput, &why);
    if (!out) {
        printf("  %s: %s\n", label, why.c_str());
        return r;
    }
    std::vector<std::string> missing;
    std::vector<navscan::NavCache::Loaded*> chain = cache.Chain(out, &missing);
    chain.pop_back();  // the Creation Kit's output is not an input
    std::vector<std::shared_ptr<navfin::FileScan>> scans;
    for (auto* l : chain) scans.push_back(l->scan);
    const navfin::View view = navfin::BuildView(scans);
    nn::Nvpp before = LastNvpp(scans), ck;
    {
        for (const auto& s : out->scan->naviSubs)
            if (s.sig == "NVPP") {
                const Plugin* pl = out->plugin.get();
                nn::Parse(s.bytes.data(), s.bytes.size(), [&](uint32_t st) { return nn::ViewGraph::KeyIn(*pl, st); }, &ck, &why);
            }
    }
    if (before.paths.empty() || ck.paths.empty()) {
        printf("  %s: no path list (%zu, %zu)\n", label, before.paths.size(), ck.paths.size());
        return r;
    }
    nn::ViewGraph g(view, scans);
    g.Assume(assumeKey, use);
    nn::Nvpp ours = before;
    nn::RepairOptions ro;
    const std::set<std::string> only = {assumeKey};
    ro.only = &only;
    ro.removeMarkers = removeMarkers;
    ro.windowLast = _wgetenv(L"SKQE_NVPP_WINDOW_LAST") != nullptr;  // the experiment: the smallest window after road and length
    const nn::RepairResult rr = nn::Repair(&ours, g, ro);
    const auto b = ByEnds(before), k = ByEnds(ck), o = ByEnds(ours);
    r.ran = true;
    for (const auto& [ends, steps] : b) {
        auto ki = k.find(ends);
        auto oi = o.find(ends);
        if (ki == k.end()) {
            ++r.ckRemoved;
            continue;
        }
        ++r.paths;
        const bool ckDiff = ki->second != steps;
        const bool ourDiff = oi != o.end() && oi->second != steps;
        r.ckChanged += ckDiff;
        r.oursChanged += ourDiff;
        if (ckDiff && oi != o.end() && oi->second == ki->second) ++r.exact;
        if (ckDiff && oi != o.end() && oi->second != ki->second && _wgetenv(L"SKQE_NVPP_VERBOSE")) {
            auto seg = [&](const std::vector<std::string>& x) {
                size_t p = 0, q = 0;
                while (p < x.size() && p < steps.size() && x[p] == steps[p]) ++p;
                while (q < x.size() - p && q < steps.size() - p && x[x.size() - 1 - q] == steps[steps.size() - 1 - q]) ++q;
                std::string t = "[" + std::to_string(p) + "..-" + std::to_string(q) + "]";
                for (size_t i = p; i + q < x.size(); ++i) t += " " + x[i].substr(x[i].rfind(':') + 1);
                return t;
            };
            printf("    miss %s: old %s | CK %s | ours %s\n", ends.c_str(), seg(steps).c_str(), seg(ki->second).c_str(), seg(oi->second).c_str());
        }
        if (ckDiff && oi != o.end() && oi->second.size() == ki->second.size()) ++r.sameLength;
        if (ckDiff && !ourDiff) ++r.ckChangedWeLeft;
        if (!ckDiff && ourDiff) ++r.weChangedCkLeft;
    }
    r.ourUnresolved = rr.unresolved.size();
    for (const auto& c : rr.changes) (c.how == "splice" ? r.splices : r.searches)++;
    printf("  %s: CK changed %zu of %zu paths (and removed %zu); ours changed %zu (%zu splices, %zu searches, %zu unresolved); exactly the CK's %zu, same length %zu; CK-only %zu, ours-only %zu\n", label, r.ckChanged, r.paths,
           r.ckRemoved, r.oursChanged, r.splices, r.searches, r.ourUnresolved, r.exact, r.sameLength, r.ckChangedWeLeft, r.weChangedCkLeft);
    return r;
}

void TestNvppRealMasters() {
    const std::wstring data = kFinGameData;
    if (data.empty()) {
        printf("  (NVPP against the real masters skipped: SKQE_GAME_DATA not set)\n");
        return;
    }
    RealGraph rg(data, {"Skyrim.esm", "Update.esm", "Dawnguard.esm", "HearthFires.esm", "Dragonborn.esm"});
    CHECK(rg.error.empty());
    if (!rg.error.empty()) return;
    // The five masters' path list: the last NAVI that has one.
    const nn::Nvpp v = LastNvpp(rg.scans);
    size_t n = 0;
    CHECK(nn::IsGrid(v, &n) && n == 10 && v.paths.size() == 100);
    nn::ViewGraph g(rg.view, rg.scans);
    // Every step is usable and leads to the next one along an edge link, in every path: the data this module's model is read from.
    size_t steps = 0, unlinked = 0;
    for (const auto& p : v.paths)
        for (size_t i = 0; i < p.size(); ++i) {
            ++steps;
            if (g.UseOf(p[i].key) != nn::Use::Usable) {
                if (!(p.size() == 1 && g.UseOf(p[i].key) == nn::Use::NoLinks)) ++unlinked;
                continue;
            }
            if (i + 1 < p.size()) {
                const auto& out = g.Out(p[i].key);
                if (std::find(out.begin(), out.end(), p[i + 1].key) == out.end()) ++unlinked;
            }
        }
    printf("  the masters' path list: %zu steps, %zu unusable or not linked to the next\n", steps, unlinked);
    CHECK(steps > 6000 && unlinked == 0);
    CHECK(nn::Problems(v, g).empty() && nn::UnlinkedHops(v, g).empty());
    // Parsing and writing it again gives the same bytes.
    for (size_t i = rg.scans.size(); i-- > 0;) {
        bool done = false;
        for (const auto& s : rg.scans[i]->naviSubs)
            if (s.sig == "NVPP") {
                nn::Nvpp p2;
                std::string why;
                const Plugin* pl = rg.scans[i]->plugin;
                CHECK(nn::Parse(s.bytes.data(), s.bytes.size(), [&](uint32_t st) { return nn::ViewGraph::KeyIn(*pl, st); }, &p2, &why));
                Bytes again;
                CHECK(nn::Serialize(p2, nullptr, &again, &why) && again == s.bytes);
                done = true;
            }
        if (done) break;
    }
    // The rules over the five masters (every NAVI): none.
    {
        navscan::NavWorld w(rg.cache, rg.chain);
        navscan::Options o;
        o.enabled = [](const std::string& id) { return id >= "C-NAVM-050" && id <= "C-NAVM-054"; };
        std::vector<navscan::Finding> out;
        for (size_t i = 0; i < rg.chain.size(); ++i) w.CheckMember(i, o, &out);
        printf("  rules 050-054 over the five masters: %zu findings\n", out.size());
        for (const auto& f : out) printf("    %s %s %s\n", f.rule.c_str(), f.plugin.c_str(), f.what.c_str());
        CHECK(out.empty());
    }
}

void TestNvppAgainstCk() {
    if (kFinBlackbox.empty() || kFinGameData.empty()) {
        printf("  (NVPP against the Creation Kit's runs skipped: SKQE_FIN_BLACKBOX / SKQE_GAME_DATA not set)\n");
        return;
    }
    const std::wstring bb = kFinBlackbox + L"\\08-nvpp\\outputs\\";
    // 08-nvpp: delete a navmesh on 24 routes (not as an endpoint); delete a road marker that is also on 8 routes.
    const CkMatch a = CompareWithCk(kFinGameData, bb + L"del-route.plain.esp", "skyrim.esm:0fa2a3", nn::Use::Deleted, false, "del-route (0FA2A3 deleted)");
    const CkMatch b = CompareWithCk(kFinGameData, bb + L"del-marker-c.plain.esp", "skyrim.esm:0b87df", nn::Use::Deleted, true, "del-marker-c (road marker 0B87DF deleted)");
    CHECK(a.ran && b.ran);
    if (a.ran) CHECK(a.ckChanged == 24 && a.oursChanged == 24 && a.weChangedCkLeft == 0 && a.ckChangedWeLeft == 0 && a.ourUnresolved == 0);
    if (a.ran) CHECK(a.exact == 23 && a.sameLength == 23);
    if (b.ran) CHECK(b.ckRemoved == 19 && b.ckChanged == 8 && b.oursChanged == 8 && b.ourUnresolved == 0 && b.exact == 4 && b.sameLength == 8);
    // 17-navmesh-ops Y1: the Creation Kit's drop of Skyrim.esm:0E8687 changed 12 paths.
    const CkMatch y = CompareWithCk(kFinGameData, kFinBlackbox + L"\\17-navmesh-ops\\outputs\\Y1\\NavDropPatchY1.esp", "skyrim.esm:0e8687", nn::Use::Dropped, false, "Y1 (0E8687 dropped)");
    CHECK(y.ran);
    if (y.ran) CHECK(y.ckChanged == 12 && y.oursChanged == 12 && y.ckChangedWeLeft == 0 && y.weChangedCkLeft == 0 && y.ourUnresolved == 0 && y.exact == 12);
}

void RunNavNvppTests() {
    TestNvppParseWrite();
    TestNvppRepairFourKinds();
    TestNvppRepairChains();
    TestNvppRepairNoBridge();
    TestNvppRepairWindow();
    TestNvppRepairMarkers();
    TestNvppRepairOnly();
    TestNvppRepairEveryStep();
    TestNvppRepairFindsRoutes();
    TestNvppRepairHops();
    TestNvppRepairMasters();
    TestNvppRules();
    TestNvppDropReroutes();
    TestNvppDropChain();
    TestNvppDropNoBridge();
    TestNvppDropMarker();
    TestNvppDeleteReroutes();
    TestNvppFinalizeEmpty();
    TestNvppRepairOp();
    TestNvppRepairDeletedOp();
    TestNvppRepairHopOp();
    TestNvppRepairMasterRoute();
    TestNvppMasterKeptForRoute();
    TestNvppMasterRouteTransitive();
    TestNvppMasterRouteUnlistedMaster();
    TestNvppCopiedListNoRouteMaster();
    TestNvppLaterListNotConsulted();
    TestNvppWorldOwnNavi();
    TestNvppMasterRule3NoSteps();
    TestNvppRealMasters();
    TestNvppAgainstCk();
}

}  // namespace navnvpp_tests
