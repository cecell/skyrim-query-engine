// `skqe bash-tags`: the bash tags of plugins as a BashTags.csv, a thin wrapper over the profile engine (profile.h): the same
// Profiler, tag table and CSV writer `skqeedit profile --bash-tags-csv` uses, so the output is the same bytes. Read only.
//
// The input is one of:
//   1. a plugin path (.esp / .esm / .esl);
//   2. a .txt in plugins.txt layout ('*' = active, '#' comments, blank lines, CR LF): its active plugins (every listed one with
//      allPlugins); the file is also the load order, unless loadOrderFile is given. A line is a plugin name (found in the Data
//      folder) or a path;
//   3. a ';'-separated list of plugins, each a path or a name (found in the Data folder).
// An item with a '\', '/' or ':' is a path; anything else is a name. Two files of one name in different folders are fine
// by path. A name is refused as ambiguous when the same input also lists another file of that name by path.
#pragma once

#include <functional>
#include <string>
#include <vector>

#include "pattern_engine.h"
#include "profile.h"

namespace skqe::profile {

struct BashTagsRun {
    std::wstring input;
    std::wstring data;           // the Data folder; empty: the saved one, else the installed game's, else the first plugin's folder
    std::wstring loadOrderFile;  // plugins.txt for the master resolution; empty: the input .txt, else the game's own plugins.txt
    bool allPlugins = false;     // input .txt: every listed plugin, not only the starred ones
    bool analyzer = false;       // data/bash_tags_analyzer.csv instead of data/bash_tags.csv
    unsigned threads = 0;        // 0: one per core, at most 16
    unsigned pendingMb = 0;      // 0: Options::maxPendingBytes as it is; else the bound on finished profiles waiting for an earlier file, in MiB
    bool includeBethesda = false;  // scan the Bethesda plugins too (they are skipped as subjects by default, see plugin_skip.h)
};

struct BashTagsResult {
    std::string csv;                    // the BashTags.csv text: header, then one row per plugin that has tags
    std::string error;                  // set when the run is refused
    std::vector<std::string> messages;  // one line each: plugins that could not be read, masters found as two files
    size_t read = 0, failed = 0;
    // Plugins not scanned (plugin_skip.h), "name: reason" in input order; read + failed + skipped = the plugins of the input. A plugin
    // skipped for "bashed patch" or "bethesda plugin" has no row; "tags in description" has one with the author's tags.
    size_t skipped = 0;
    std::vector<std::string> skippedLines;
    std::vector<std::pair<std::string, size_t>> skippedByReason;  // reason, count
    DescriptionTagStats descTags;  // the deprecated, split and renamed names of the description blocks, and what the scans for the split ones found
    double seconds = 0;
};

// The plugin files the input names, in order (the .txt's order, the list's order), and the .txt to use as load order (empty:
// none). False with *error when something cannot be resolved or is ambiguous.
bool ResolveBashTagsInput(const BashTagsRun& run, const std::wstring& data, std::vector<std::wstring>* files, std::wstring* txtLoadOrder,
                          std::string* error);

// What a RunProfiles run did, for the summary and the measurements.
struct RunStats {
    unsigned threads = 0;           // worker threads used
    MasterCache::Stats masters;     // the shared master cache: files opened, hits, evictions, the largest size held
    std::vector<size_t> startOrder; // the input indexes in the order the workers took them (biggest file first)
    size_t maxPending = 0;          // the most finished profiles that waited for an earlier file at any time
    uint64_t maxPendingBytes = 0;   // the most estimated bytes (EstimateBytes) they held at any time
    uint64_t maxProfileBytes = 0;   // the largest single estimate
};

// One Profile per file, in input order: called once for each file as soon as it and every file before it are done (one call at a time, under a
// lock, from a worker thread). `ok` is false with `error` set when the plugin could not be read (the profile then holds the error too).
using ProfileSink = std::function<void(size_t index, Profile& profile, bool ok, const std::string& error)>;

// Profiles `files` with one Profiler per thread (threads 0: one per core, at most 16; always 1 when opt.itm, which uses a process-wide masters
// folder) and hands the results to `sink` in input order. Returns the masters found as two different files ("name: a (used) and b differ").
// Both RunBashTags and `skqeedit profile` go through it. The biggest files (by size on disk) are started first, so the long
// ones do not end up last; the sink still gets the results in input order. Finished profiles wait for the ones before them; their estimated
// bytes (EstimateBytes) are bounded by Options::maxPendingBytes (1.5 GiB): at the bound the workers start only the file the sink needs next (when
// not started), else wait for it (it is running, so the wait ends); RunStats::maxPendingBytes reports the most held. No worker waits for a file nobody is running. All workers share one master cache (master_cache.h:
// each master opened once, bounded by Options::masterCacheBytes; pass Options::masterCache to share it across runs). An exception thrown by the sink is caught: the first
// one's text goes to *sinkError (when given), the remaining files are still profiled and handed over.
std::vector<std::string> RunProfiles(const PatternCatalog& catalog, const Options& opt, const std::vector<std::wstring>& files, unsigned threads,
                                     const ProfileSink& sink, std::string* sinkError = nullptr, RunStats* stats = nullptr);

// The plugin paths of a list file: one per line (a UTF-8 BOM and CR LF dropped, blank lines skipped); nothing is checked or de-duplicated.
bool ReadPluginList(const std::wstring& listFile, std::vector<std::wstring>* files, std::string* error);

// False with result->error when the run is refused (bad input, no tag table, no Data folder for a load order).
bool RunBashTags(const PatternCatalog& catalog, const BashTagsRun& run, BashTagsResult* result);

}  // namespace skqe::profile
