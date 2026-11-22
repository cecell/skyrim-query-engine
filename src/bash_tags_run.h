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

#include <string>
#include <vector>

#include "pattern_engine.h"

namespace skqe::profile {

struct BashTagsRun {
    std::wstring input;
    std::wstring data;           // the Data folder; empty: the saved one, else the installed game's, else the first plugin's folder
    std::wstring loadOrderFile;  // plugins.txt for the master resolution; empty: the input .txt, else the game's own plugins.txt
    bool allPlugins = false;     // input .txt: every listed plugin, not only the starred ones
    bool analyzer = false;       // data/bash_tags_analyzer.csv instead of data/bash_tags.csv
    unsigned threads = 0;        // 0: one per core, at most 16
};

struct BashTagsResult {
    std::string csv;                    // the BashTags.csv text: header, then one row per plugin that has tags
    std::string error;                  // set when the run is refused
    std::vector<std::string> messages;  // one line each: plugins that could not be read, masters found as two files
    size_t read = 0, failed = 0;
    double seconds = 0;
};

// The plugin files the input names, in order (the .txt's order, the list's order), and the .txt to use as load order (empty:
// none). False with *error when something cannot be resolved or is ambiguous.
bool ResolveBashTagsInput(const BashTagsRun& run, const std::wstring& data, std::vector<std::wstring>* files, std::wstring* txtLoadOrder,
                          std::string* error);

// False with result->error when the run is refused (bad input, no tag table, no Data folder for a load order).
bool RunBashTags(const PatternCatalog& catalog, const BashTagsRun& run, BashTagsResult* result);

}  // namespace skqe::profile
