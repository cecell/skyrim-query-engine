// The navmesh path list (NAVI.NVPP, "road paths"): reading and writing it, judging what it names, and re-routing the paths that run through a
// navmesh nothing can walk on (deleted, dropped to the bottom of the world, with no edge links, or not there at all).
//
// What the list holds (decoded with the catalogue): a path count (N * N for N road markers), then that many paths (a count and the
// navmeshes of the path, in order), then a marker count (N) and the markers (a navmesh and an index 0..N-1). Path number i * N + j runs from the
// marker with index i to the marker with index j; a marker's own path (i == j) has one step.
//
// What the data shows (every master's list, six thousand steps): each step of a path is a navmesh whose edge link table names the next step
// (links are one way: the reverse link is a different table entry). So a re-route is a walk over edge link tables.
//
// The re-route rule (see Repair): the path keeps everything but a short window around the unusable step. The window is the unusable step with up to
// `maxExtra` steps on each side; the steps either side of the window stay, and the window is replaced by a chain of usable navmeshes
// that goes from the step before it to the step after it along edge links. Of all windows and chains, the one that leaves the shortest path
// wins; then (a rule fitted to the Creation Kit's own runs, three of them: do not read it as a measured accuracy) the smallest window; then the smaller left part of the window; then the chain that keeps the most
// navmeshes the unusable one was linked to; then the one on the most road (the share of preferred triangles in the info map); then the shortest
// (approximate positions); then the smaller FormIDs. Chains of up to `maxChain` navmeshes are tried first; when none exists, the detour is searched with no
// length cap (the shortest chain per window), and then the whole path between its two markers (fewest steps). Nothing found either: the step is reported and the
// path is gone on with: every unusable step of a path is dealt with or reported, never one dropped for another.
// A hop whose first navmesh has no edge link to the second is a problem of the same kind (rule C-NAVM-054) and is re-routed the same way.
// A step may name a navmesh the written plugin cannot refer to yet (its owner is not a master): that is allowed only with allowNewMasters, and said.
//
// Nothing here reads a plugin except ViewGraph, which reads the winners of a nav_finalize_view.h View.
#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "edit/nav_finalize_view.h"
#include "edit/nav_ops.h"

namespace skqe::edit::navnvpp {

using Bytes = std::vector<uint8_t>;

// One step of a path (or a marker's navmesh): the key ("owner.esm:xxxxxx", lower case; empty for a null reference) and, for a step read from bytes,
// the FormID as the plugin stored it (kept so an untouched step is written back exactly).
struct Step {
    std::string key;
    uint32_t raw = 0;
    bool added = false;  // a step made here: written through the caller's naming function
};
struct Marker {
    Step nav;
    uint32_t index = 0;
};
struct Nvpp {
    std::vector<std::vector<Step>> paths;
    std::vector<Marker> markers;
};

// keyOf: a stored FormID (0 included) -> its key. False with *why when the bytes do not read exactly to their end.
bool Parse(const uint8_t* d, size_t n, const std::function<std::string(uint32_t)>& keyOf, Nvpp* out, std::string* why);
// storedOf: a key -> the FormID as the writing plugin stores it (called only for a step made here).
bool Serialize(const Nvpp& v, const std::function<bool(const std::string&, uint32_t*)>& storedOf, Bytes* out, std::string* why);

// Whether the table is a marker grid: N markers with indices 0..N-1 once each and N * N paths. *n is N.
bool IsGrid(const Nvpp& v, size_t* n);
// The marker navmeshes a path runs between (path number idx of a grid); false when the table is not a grid or idx is past it.
bool PathEnds(const Nvpp& v, size_t idx, std::string* from, std::string* to);

// --- what a navmesh is to a path ---------------------------------------------------------------------------------------

enum class Use {
    Usable,
    Invalid,      // no record of that FormID in the world (or the null reference)
    NotNavmesh,   // a record that is not a NAVM
    Deleted,      // the winning record is deleted
    NoGeometry,   // a navmesh record with no NVNM
    Dropped,      // the lowest vertex at or below z -29999 (a navmesh dropped to the bottom of the world)
    NoLinks,      // no edge link at all
};
const char* UseText(Use u);

// The facts of a NVNM a path needs, read without building the whole navmesh: the z extremes, the edge link table.
struct Brief {
    bool ok = false;
    uint32_t vertices = 0, triangles = 0;
    float minZ = 0, maxZ = 0;         // over all vertices
    float usedMinZ = 0;               // over the vertices a triangle uses (a vertex no triangle uses can be a sentinel)
    bool anyUsed = false;
    std::vector<uint32_t> linkNavs;  // the FormID (as stored) of each edge link, in table order
};
bool BriefNvnm(const uint8_t* d, size_t n, Brief* out);

// The navmesh world a path is judged against.
class Graph {
public:
    virtual ~Graph() = default;
    virtual Use UseOf(const std::string& key) = 0;
    // The navmeshes the edge links of a usable navmesh lead to (keys, link table order, each once, itself left out). Empty for anything else.
    virtual const std::vector<std::string>& Out(const std::string& key) = 0;
    // Whether a step made here may name this navmesh (the plugin written must be able to refer to it).
    enum class Name { Now, Master, No };  // Now: the plugin refers to it as it is. Master: only after its owner is added as a master. No: never.
    virtual Name NameOf(const std::string&) { return Name::Now; }
    // What the navmesh info map holds of a navmesh: the share of its triangles that lie on a road (preferred) and its approximate position; known false when it has no entry.
    struct Info {
        bool known = false;
        double pct = 0, x = 0, y = 0, z = 0;
    };
    virtual Info InfoOf(const std::string&) { return Info(); }
    // The navmeshes a navmesh was linked to before it became unusable (what the world held before the run), to prefer among equal detours.
    virtual std::vector<std::string> WasLinkedTo(const std::string&) { return {}; }
};

// --- judging a list --------------------------------------------------------------------------------------------------

struct Problem {
    std::string key;      // the navmesh
    Use use = Use::Usable;
    std::vector<size_t> paths;  // the numbers of the paths that run through it (a single-step path of a navmesh that only has no links is not counted)
    bool marker = false;  // it is also one of the markers
};
// The navmeshes of a list that are not usable, in order of first appearance. A navmesh with no edge links is a problem only on a path of two or more steps.
std::vector<Problem> Problems(const Nvpp& v, Graph& g);

// --- re-routing ------------------------------------------------------------------------------------------------------

struct RepairOptions {
    int maxExtra = 3;          // steps either side of the unusable one that may be replaced with it
    int maxChain = 5;          // navmeshes a chain of the first (all shortest chains) search may hold; longer detours are found by the second search
    size_t searchLimit = SIZE_MAX;  // navmeshes each detour / whole-path search may look at (SIZE_MAX: all of them; 0: no search beyond maxChain)
    bool allowNewMasters = false;   // a step may name a navmesh whose owner is not yet a master of the plugin (the caller adds it)
    bool fixHops = false;           // also re-route a hop whose first navmesh has no edge link to the second
    const std::set<std::string>* hopsOnly = nullptr;  // with fixHops: only hops that touch one of these navmeshes (null: every hop)
    bool windowLast = false;        // tie-break: the smallest window after the road and length (an experiment against the Creation Kit's runs)
    const std::set<std::string>* only = nullptr;  // when set, only these navmeshes count as unusable (a run's own); the rest is left as it is
    bool removeMarkers = false;  // a marker on an unusable navmesh: take it and its paths out (indices close up), as the Creation Kit does when it deletes one
};

struct Change {
    size_t path = 0;           // the number of the path in the list as it was read
    std::string from, to;      // its marker navmeshes (empty when the list is not a grid)
    size_t at = 0;             // the index of the first step replaced
    std::vector<std::string> oldSteps, newSteps;
    std::string how;           // "splice" (a window replaced), "search" (the whole path searched again)
    std::string why;
};
struct Unresolved {
    size_t path = 0;
    std::string from, to, key;
    std::string key2;          // a hop: the second navmesh (key is the first; use is Usable)
    Use use = Use::Usable;
    std::string why;
    std::vector<std::string> needsMasters;  // owners (lower case file names) whose navmeshes would give a route (not masters yet, allowNewMasters off)
    bool capped = false;       // the search stopped at searchLimit
};
struct RepairResult {
    std::vector<Change> changes;
    std::vector<Unresolved> unresolved;
    std::vector<std::string> markersRemoved;  // their navmeshes
    size_t pathsRemoved = 0;                  // paths taken out with the markers
    size_t pathsChanged = 0;                  // distinct paths that got a change
    std::set<std::string> mastersUsed;        // owners (lower case) of the navmeshes a new step names that the plugin cannot name yet (allowNewMasters)
    bool Changed() const { return !changes.empty() || !markersRemoved.empty(); }
};
// Re-routes every path that runs through an unusable navmesh (see the header). *v is changed in place.
RepairResult Repair(Nvpp* v, Graph& g, const RepairOptions& opt);

// The hops of a list (two consecutive steps, both usable) whose first navmesh has no edge link to the second, each pair once, in order of first appearance.
struct Hop {
    std::string a, b;
    std::vector<size_t> paths;  // the paths that hold it
    size_t firstAt = 0;         // the index of a in the first of those paths
};
std::vector<Hop> UnlinkedHops(const Nvpp& v, Graph& g);

// --- the graph over a load order -----------------------------------------------------------------------------------------

// Facts about the navmeshes the winners of a View hold. `scans` are the files the view was built from (to tell a missing form from one of another type).
// `before`: the view without the run's own changes (null: no hints). `nameOf` null: any navmesh may be named.
class ViewGraph : public Graph {
public:
    ViewGraph(const navfin::View& view, std::vector<std::shared_ptr<navfin::FileScan>> scans, const navfin::View* before = nullptr,
              std::function<Name(const std::string&)> nameOf = nullptr);
    Use UseOf(const std::string& key) override;
    const std::vector<std::string>& Out(const std::string& key) override;
    Name NameOf(const std::string& key) override { return nameOf_ ? nameOf_(key) : Name::Now; }
    std::vector<std::string> WasLinkedTo(const std::string& key) override;
    Info InfoOf(const std::string& key) override;
    // Treats a navmesh as unusable whatever the files say (an op that is about to, or has just, made it so): its use, and no edge link leads to it.
    void Assume(const std::string& key, Use u) { assumed_[key] = u; }
    // The key of a FormID as one plugin stores it.
    static std::string KeyIn(const Plugin& p, uint32_t stored);

private:
    struct Facts {
        Use use = Use::Usable;
        std::vector<std::string> out;
        bool filtered = false;
    };
    Facts Read(const navfin::View& v, const std::string& key, bool lookForType);
    const navfin::View& view_;
    const navfin::View* before_;
    std::vector<std::shared_ptr<navfin::FileScan>> scans_;
    std::function<Name(const std::string&)> nameOf_;
    std::map<std::string, Facts> facts_, beforeFacts_, rawFacts_;
    std::map<std::string, Use> assumed_;
    std::map<std::string, Info> infos_;
};

}  // namespace skqe::edit::navnvpp
