// What navmesh finalize reads out of a load order: for each plugin its cells, navmeshes, doors that teleport and its
// navmesh info map (NAVI), kept as keys ("owner.esm:xxxxxx", lower case) so plugins can be put together; and the
// merged view of a list of plugins in load order, where a later copy of a record wins.
#pragma once

#include <map>
#include <memory>
#include <string>
#include <tuple>
#include <vector>

#include "edit/nav_finalize.h"
#include "plugin.h"

namespace skqe::edit::navfin {

std::string LowerKey(std::string s);
// "Owner.esm:xxxxxx" (any case) -> the lower-case key with six hex digits; empty when it is not one.
std::string NormalKey(const std::string& text);

struct ScanCell {
    std::string key, worldKey;  // worldKey empty: an interior cell
    uint32_t flags = 0;         // the record's flags
    bool hasGrid = false;       // XCLC present
    int32_t gx = 0, gy = 0;
    bool deleted = false;
    bool persistent = false;    // the world's persistent cell: not a grid cell
};

struct ScanNav {
    std::string key, cellKey;
    bool deleted = false;
    bool hasNvnm = false;
    uint32_t stored = 0;  // as the plugin stores it
    uint32_t order = 0;   // among this plugins navmeshes
    uint32_t flags = 0;   // the record flags
};

struct ScanDoor {
    std::string key, cellKey, partnerKey;
    bool deleted = false, hasXtel = false;
    V3 pos;                 // XTEL's position
    bool hasPlace = false;  // DATA present: refPos is where the reference stands
    V3 refPos;
    std::string baseKey;    // NAME: the base form, "owner.esm:xxxxxx" in lower case
    bool hasXndp = false;
    std::string xndpKey;
    uint16_t xndpTri = 0;
    bool xndpPadSet = false;  // XNDP has a non-zero byte in its two unused bytes
    uint32_t stored = 0;
    uint32_t order = 0;
};

struct ScanNvmi {
    std::string key;
    size_t sub = 0;  // into FileScan::naviSubs
};

struct FileScan {
    std::string name;
    const Plugin* plugin = nullptr;  // owned by whoever opened it; must outlive the scan
    std::vector<ScanCell> cells;
    std::vector<ScanNav> navs;
    std::vector<ScanDoor> doors;     // references with XTEL or XNDP, deleted ones, and overrides of a master's reference without either
    bool hasNavi = false;
    uint32_t naviStored = 0;
    std::vector<Plugin::RawSub> naviSubs;
    std::vector<ScanNvmi> nvmi;
};

std::shared_ptr<FileScan> ScanFile(const Plugin& p, const std::string& name);

// The plugins merged in load order (earlier first).
struct View {
    struct NavW {
        const FileScan* file = nullptr;
        size_t idx = 0;
        size_t firstFile = 0;
        uint32_t firstOrder = 0;
    };
    struct CellW {
        const FileScan* file = nullptr;
        size_t idx = 0;
    };
    struct DoorW {
        const FileScan* file = nullptr;
        size_t idx = 0;
        size_t firstFile = 0;
        uint32_t firstOrder = 0;
    };
    struct NviW {
        const FileScan* file = nullptr;
        size_t sub = 0;
    };
    std::map<std::string, NavW> navs;                                // the winner of each navmesh (deleted ones too)
    std::map<std::string, CellW> cells;
    std::map<std::tuple<std::string, int, int>, std::string> grid;   // (world, x, y) -> an exterior grid cell
    std::map<std::string, std::vector<std::string>> navsOfCell;      // live navmeshes of a cell in array order
    std::map<std::string, DoorW> doors;                              // live references with XTEL
    std::map<std::string, DoorW> refs;                               // the winner of every reference scanned (XTEL, XNDP, or an override of one that has none)
    std::map<std::string, NviW> nvmi;                                // the info entry of each navmesh
    const FileScan* lastNavi = nullptr;                              // the last plugin with a NAVI record

    const ScanNav& Nav(const NavW& w) const { return w.file->navs[w.idx]; }
    const ScanCell& Cell(const CellW& w) const { return w.file->cells[w.idx]; }
    const ScanDoor& Door(const DoorW& w) const { return w.file->doors[w.idx]; }
};

View BuildView(const std::vector<std::shared_ptr<FileScan>>& files);

}  // namespace skqe::edit::navfin
