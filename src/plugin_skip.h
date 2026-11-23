// Which plugins a scan (`skqeedit profile`, `skqe bash-tags`) does not read as subjects, and why. Read only.
//
//   1. The 80 Bethesda plugins (the 5 base masters and the Creation Club plugins), by file name against the data file
//      bethesda_plugins.txt (lower case, one per line; looked up like the other data files, see data_files.h). They stay
//      usable as masters. When the data file is missing the five base masters are the list.
//   2. A Bashed Patch: the TES4 author is exactly "BASHED PATCH" (as Wrye Bash tests it), whatever the file is called.
//      A plugin merely named "Bashed Patch, N.esp" whose author differs is scanned, and noted (SkipInfo::note).
//   3. A plugin whose TES4 description holds a Wrye Bash tag block {{BASH:Tag1,Tag2,...}}: the author's tags win, the records
//      are not read. The block is found as Wrye Bash finds it (the pattern {{ *BASH *:([^}]+)}}, case-insensitive; the first
//      match counts, an empty body is no block, a block may start inside a run of braces; the text after the colon is split at commas,
//      each name stripped of blanks) and its names are put through what Wrye Bash does with them (ResolveDescriptionTags): the names
//      it dropped (Merge, ScriptContents) go and are reported, old names with one successor are renamed in place, old names it split into
//      several tags (Invent -> Invent.Add, Invent.Remove; ...) are not carried forward: the plugin is scanned for the successors that
//      are SSE tags and only what the scan finds is carried (SplitTag; the scan is in bash_tags_run.cpp), and names Wrye Bash does not know
//      for SSE (IsWryeBashSseTag) are dropped. There is no removal prefix in a description (a leading minus belongs to the BashTags files):
//      "-Names" is an unknown name. A block with nothing left (for example {{BASH: }}) is the author saying "no tags".
// Only the TES4 record is read to decide.
#pragma once

#include <functional>
#include <set>
#include <string>
#include <vector>

#include "pattern_engine.h"

namespace skqe::profile {

// File names (lower case) of the Bethesda plugins; read once from bethesda_plugins.txt.
const std::set<std::string>& BethesdaPluginNames();
bool IsBethesdaPlugin(const std::string& fileName);  // case-insensitive
// A Bashed Patch by name: "Bashed Patch, <digits>.esp" (any case).
bool LooksLikeBashedPatchName(const std::string& fileName);

struct DescriptionTags {
    bool present = false;            // a well-formed block was found
    std::vector<std::string> tags;   // as written, in order, each once, empty names left out
    std::string block;               // the block as found, {{...}}
};
DescriptionTags ParseDescriptionTags(const std::string& description);

struct ResolvedTag {
    std::string tag;   // empty for a split placeholder
    std::string from;  // the name as written when this one replaced it (Derel -> Relations.Remove), else empty; a split placeholder: the old name
    bool split = false;  // the place in the order where a split old name stood (see SplitTag); its successors are found by scanning the plugin
};
// An old name Wrye Bash replaced by several successors (Invent -> Invent.Add, Invent.Remove). It is not carried forward: the caller scans the plugin
// for `known` (the successors that are SSE tags) and carries what the scan finds.
struct SplitTag {
    std::string from;
    std::vector<std::string> successors;  // every successor, in Wrye Bash's order
    std::vector<std::string> known;       // the successors `known` accepts (the SSE tags), in the same order
};
struct DroppedTag {
    std::string name;
    std::string why;  // "removed by Wrye Bash" or "unknown tag"
};
struct ResolvedTags {
    std::vector<ResolvedTag> kept;  // in the order written, each once: author's tags, one-to-one renames in place, a placeholder where a split name stood
    std::vector<DroppedTag> dropped;
    std::vector<std::string> deprecated;  // the names Wrye Bash removed with no successor (also in `dropped`, why "removed by Wrye Bash")
    std::vector<SplitTag> splits;         // the names that became several tags, in the order written, each once (its placeholder is in `kept`)
};
// What Wrye Bash makes of the names a description lists, with one change: a name it split into several tags is not expanded (see SplitTag).
// Removed names are dropped and reported (`deprecated`); an old name with one successor is renamed in place; then only the names `known` accepts
// stay (the replacements too: a successor the game has no tag for is dropped).
ResolvedTags ResolveDescriptionTags(const std::vector<std::string>& written, const std::function<bool(const std::string&)>& known);

struct SkipInfo {
    std::string reason;                 // empty: scan the plugin. Else "bethesda plugin", "bashed patch" or "tags in description"
    std::vector<std::string> tags;      // "tags in description": the names the author wrote (see ResolveDescriptionTags)
    std::string block;                  // "tags in description": the block as found
    std::string note;                   // a remark that does not skip (a Bashed Patch by name only)
};

// Decides for one plugin file (reads only its TES4 record). `includeBethesda`: do not skip the Bethesda plugins (a Bashed Patch
// and description tags are never scanned either way). A file that cannot be read is not skipped: the scan reports it.
SkipInfo ClassifyPlugin(const std::wstring& path, const PatternCatalog& catalog, bool includeBethesda);

// The 74 tags Wrye Bash knows for Skyrim SE (data/wrye_bash_sse_tags.txt, from its documentation and code: its importer tags plus Deactivate,
// Filter, MustBeActiveIfImported and NoMerge; IIM is Oblivion's). Exact case. This is the list a description's names are judged by, whatever
// bash tag table a run uses. When the data file is missing every name counts as known (nothing can be judged).
bool IsWryeBashSseTag(const std::string& tag);

// The same from a header already read (tests): file name, author and description of the TES4 record.
SkipInfo ClassifyHeader(const std::string& fileName, const std::string& author, const std::string& description, bool includeBethesda);

}  // namespace skqe::profile
