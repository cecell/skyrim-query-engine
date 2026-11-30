// Navmesh integrity across a load order: the plugins a navmesh sees (its masters, or a whole load order), their cells,
// navmeshes, doors and navmesh info map (NAVI), and the checks that need more than one navmesh (portals, the info map, doors,
// overlap, the same navmesh held by two master files). The per-navmesh checks are nav_integrity.h's.
//
// Findings are about the records a plugin holds itself (its own navmeshes, its NAVI entries, its doors), judged against the winners of the
// whole list (a later plugin override of a navmesh counts, a deleted record hides one); only C-NAVM-034 and 036 look at the order of the files.
#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "edit/nav_finalize.h"
#include "edit/nav_finalize_view.h"
#include "edit/nav_integrity.h"
#include "edit/nav_nvpp.h"
#include "plugin.h"

namespace skqe::edit::navscan {

using navfin::FileScan;
using navfin::Handle;
using navfin::Nav;
using navfin::Nvmi;
using navfin::View;

// One finding about a navmesh (or its info entry, or a door that names it).
struct Finding {
    std::string rule;    // C-NAVM-nnn
    std::string plugin;  // the plugin whose record it is
    std::string nav;     // the navmesh, Owner.esm:XXXXXX (empty for a finding that has none)
    std::string cell;    // its cell as text
    int64_t tri = -1, edge = -1, tri2 = -1, edge2 = -1;
    std::string other;   // the other navmesh, target or door, as text
    std::string what;
    uint64_t count = 1;   // how many findings this row stands for (the closing row of a capped list: the number not listed)
    bool mirror = false;  // the same as an earlier finding seen from the other triangle
};

// The plugins and what is read from them once: opened files, their scans and parsed navmeshes, one table of FormID keys
// (so a key means the same in every world built from the cache).
class NavCache {
public:
    // dirs: the folders the plugins are searched in, in order (a masters' Data folder first).
    NavCache(const PatternCatalog& catalog, std::vector<std::wstring> dirs);
    ~NavCache();

    struct Loaded {
        std::string name;  // the file name
        std::string path;  // the cache key: the full path, lower case (mem:name for bytes)
        std::unique_ptr<Plugin> plugin;
        std::shared_ptr<FileScan> scan;
    };
    // A plugin by file name from the folders; null with *why when it cannot be opened. Kept until Release.
    Loaded* Get(const std::string& name, std::string* why);
    // A plugin opened by the caller (path, or null path with bytes), kept under its name.
    Loaded* Open(const std::wstring& path, std::string* why);
    Loaded* OpenBytes(const uint8_t* bytes, size_t size, const std::string& name, std::string* why);
    // Forgets a plugin and its parsed navmeshes.
    void Release(Loaded* l);
    // Whether two plugins are the same bytes (a copy of a file in another folder is not another plugin).
    bool SameContent(const Loaded* a, const Loaded* b) const;
    // The masters found as two different files (a fixed folder and the own folder of the plugin), or that carry the file name of the plugin
    // itself, since the last call: one line each.
    std::vector<std::string> TakeAmbiguous();
    // A folder searched after the fixed ones, for the masters of the plugin being scanned (a mod folder). What is read from it
    // is forgotten by ClearLocal, so a master of the same name in another mod folder is not mistaken for it.
    void SetLocalDir(const std::wstring& dir) { local_ = dir; }
    void ClearLocal();

    // The plugins a plugin needs, in load order: its masters (through their own) with the five base masters first, then
    // the rest in the order their dependencies need; the plugin itself last. *missing: masters no folder holds.
    std::vector<Loaded*> Chain(Loaded* plugin, std::vector<std::string>* missing);

    // The key table: "owner.esm:xxxxxx" lower case <-> a small number.
    Handle Of(const std::string& lowerKey);
    const std::string& Text(Handle h) const;
    // "Owner.esm:XXXXXX" with the owner as its file is named.
    std::string Proper(const std::string& lowerKey) const;
    std::string Proper(Handle h) const { return Proper(Text(h)); }

    const PatternCatalog& catalog() const { return catalog_; }

    // The parsed NVNM of the navmesh `stored` in `file`; null when it has none or does not read (*why says). The grid cells are not kept.
    const Nav* NavOf(Loaded* file, uint32_t stored, std::string* why);
    // The parsed NVMI entry number `sub` of the file's NAVI.
    const Nvmi* NvmiOf(Loaded* file, size_t sub);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    const PatternCatalog& catalog_;
    std::vector<std::wstring> dirs_;
    std::wstring local_;
    std::vector<std::string> localLoaded_;  // path keys
    std::set<std::string> ambiguous_;
    void ReleaseKey(const std::string& key);
    std::vector<std::string> text_{std::string()};
    std::map<std::string, Handle> ids_;
    std::map<std::string, std::string> proper_;
};

struct Options {
    std::function<bool(const std::string&)> enabled;  // a rule id is wanted (null: all)
    bool Want(const char* id) const { return !enabled || enabled(id); }
    // Overlap: report a navmesh whose centroids lie in another's triangles from this share on (0 and above: every one).
    double overlapShare = 0.0;
    bool simulateSaveFlip = false;  // judge the links of the mesh as a Creation Kit save leaves it after turning clockwise triangles over (downfacing findings are the original's)
    bool keepMirrors = false;  // keep a finding that repeats another seen from the other triangle (a log prints both)
};

// A load order's plugins (earlier first) and the checks over them.
class NavWorld {
public:
    NavWorld(NavCache& cache, std::vector<NavCache::Loaded*> members);

    const View& view() const { return view_; }
    NavCache& cache() { return cache_; }
    const std::vector<NavCache::Loaded*>& members() const { return members_; }

    // Every finding for the records members()[idx] holds.
    void CheckMember(size_t idx, const Options& opt, std::vector<Finding>* out);
    // Empty when the road path rules (C-NAVM-050 to 054) are judged for members()[idx] (or have nothing to judge there: no NAVI and no navmesh); else why not: a master of it (or of its masters) is not a member before it, so the view
    // its path list is judged in would be smaller than the one the game has (check turns the rules off the same way).
    std::string PathsNotJudged(size_t idx) const;

    // --- what the report reads ------------------------------------------------------------------------------------------
    struct NavRef {
        std::string key;            // lower-case key
        bool live = false;          // the winner is a record with an NVNM, not deleted
        bool deleted = false, hasNvnm = false;
        NavCache::Loaded* file = nullptr;  // the winner's plugin
        size_t fileIdx = 0;
        std::string cellKey, worldKey;     // the cell and its world (empty: interior)
        bool cellKnown = false, exterior = false;
        bool gridKnown = false;  // exterior: the grid position was found in a CELL record of the world (a deleted copy takes it from the master's)
        bool flag80 = false;     // record flag 0x80000000: not a partner of any overlap or open-edge test
        bool scratch = false;    // no parent cell, or record flag 0x80000000: the Creation Kit files it under its scratch cell (no worldspace)
        int gx = 0, gy = 0;
    };
    // The winner of a navmesh key (null: no plugin of the world has it).
    const NavRef* Ref(const std::string& key);
    // The parsed NVNM of a navmesh's winner (null: not live, or unreadable).
    const Nav* NavOf(const std::string& key);
    std::string CellText(const std::string& cellKey);
    // The grid position of an exterior cell from the last CELL record of the world that has one (a deleted or persistent copy has none).
    bool CellGrid(const std::string& cellKey, int* gx, int* gy);
    // Non-empty when two plugins of the world have one file name (FormIDs name their owner by file name, so the world is ambiguous).
    const std::string& ambiguity() const { return ambiguity_; }
    // The navmeshes (keys) of a cell, in array order, live ones only.
    const std::vector<std::string>& NavsOfCell(const std::string& cellKey) const;
    // The info entry that wins for a navmesh key (null: none).
    const Nvmi* InfoOf(const std::string& key);
    // The file that holds the winning info entry.
    NavCache::Loaded* InfoFile(const std::string& key);
    // The NVSI list (deleted navmeshes) of a member's NAVI, as lower-case keys.
    const std::vector<std::string>& DeletedList(size_t idx);

    size_t IndexOf(const NavCache::Loaded* f) const;

private:
    NavCache& cache_;
    std::vector<NavCache::Loaded*> members_;
    View view_;
    std::map<std::string, NavRef> refs_;
    std::map<size_t, std::vector<std::string>> nvsi_;
    std::set<size_t> nvsiDone_;
    std::vector<std::string> noNavs_;
    std::map<std::string, bool> doorDeleted_;  // a door reference key -> its last record in the world is a deleted one (only references the scan holds)
    bool doorsDone_ = false;
    bool DoorIsDeleted(const std::string& key);
    std::string ambiguity_;
    std::map<std::string, std::pair<int, int>> cellGrids_;
    bool cellGridsDone_ = false;
    std::set<std::string> leftOut_;  // info entries the map leaves out at load: flag 0x08, or listed as a deleted navmesh
    bool dropsDone_ = false;
    std::set<std::string> dropped_;                              // keys the info map drops at load (deleted, no navmesh, listed deleted)
    std::map<std::string, std::vector<std::string>> infosOfCell_;  // info cell text -> navmesh keys
    void BuildInfoCells();
    std::string InfoCellKey(const Nvmi& e);
    void CheckNavs(size_t idx, const Options& opt, std::vector<Finding>* out);
    void CheckInfos(size_t idx, const Options& opt, std::vector<Finding>* out);
    void CheckDoors(size_t idx, const Options& opt, std::vector<Finding>* out);
    void CheckNonParent(size_t idx, const Options& opt, std::vector<Finding>* out);
    void CheckPaths(size_t idx, const Options& opt, std::vector<Finding>* out);
    struct PathWorld {
        std::unique_ptr<View> view;  // null: the world's own view (the member and its masters are every member)
        std::unique_ptr<navnvpp::ViewGraph> graph;
    };
    // The members a path list of member idx is judged with: itself and its masters (through their own) among the members before it. *missing: the first master (by name)
    // of those that is not a member before it (empty: none).
    std::set<size_t> PathScope(size_t idx, std::string* missing) const;
    // The graph over the members `in` (kept only while one member is judged: nothing is cached, so a large load order does not hold a view per plugin).
    PathWorld PathGraphOf(const std::set<size_t>& in);
    Finding Base(const char* rule, size_t idx, const std::string& navKey);
};

// The rule ids this file and nav_integrity.h emit.
std::vector<std::string> NavIntegrityRuleIds();

}  // namespace skqe::edit::navscan
