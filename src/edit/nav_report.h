// A navmesh scan of many plugins, written as tables: for each plugin what its navmeshes and navmesh info entries hold that
// is out of the ordinary (connections across cells that do not touch, empty navmeshes, navmeshes in several pieces,
// navmeshes lying on one another) and how many findings each navmesh rule has. Each plugin is judged with its masters
// (nav_scan.h); only the records the plugin holds itself are counted, so a master's navmeshes are not counted again in
// every plugin that depends on it.
#pragma once

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "edit/nav_scan.h"

namespace skqe::edit::navreport {

struct Config {
    std::wstring outDir;       // the tables go here (created)
    bool overlap = true;       // the overlap tables (the slow part)
    bool rules = true;         // the rule counts and findings
    size_t findingCap = 200;   // findings written per plugin and rule (the counts are exact)
    size_t maxNavsPerCell = 80;  // a cell with more navmeshes is not paired (counted as skipped)
    size_t maxParts = 60;      // a navmesh with more disconnected parts is not paired
};

class Report {
public:
    Report(navscan::NavCache& cache, const Config& cfg);
    ~Report();
    bool ok() const;
    const std::string& error() const;
    // Scans one plugin; false with *why when it cannot be read. The plugin is forgotten by the cache afterwards.
    bool AddPlugin(const std::wstring& path, std::string* why);
    // Writes the totals (counts.csv has the per-plugin counters as it goes).
    void Finish();
    const std::map<std::string, uint64_t>& totals() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace skqe::edit::navreport
