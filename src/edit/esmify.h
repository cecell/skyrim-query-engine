// ESMification (skqe-w esmify): what has to be right before a plugin gets the ESM flag, and the check that it is.
//
// The flag makes the game treat a plugin as a master: its temporary references exist only while their cell is loaded, its
// overrides of other masters' temporary references count only when ONAM lists them, its exterior cells are found through the
// world's groups, and it loads before every plugin that is no master. Here: the rules (E-01 ..), the load order before and
// after, and a reader of its own that repeats on the finished file what the game does with it.
//
// Nothing here writes a plugin: the ops do (persist-refs, remove-sub, set-header, rebuild-onam, refresh-header).
// Doc: SKQE_W_REFERENCE.md.
#pragma once

#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

#include "edit/ops.h"
#include "edit/persistence.h"
#include "pattern_engine.h"

namespace skqe::edit {

// A plugin's header facts, without reading its records.
struct EsmifyHeader {
    std::string name;
    std::wstring path;
    bool readable = false;
    std::string why;  // when not
    uint32_t flags = 0;
    bool master = false;  // the ESM flag, .esm or .esl
    std::vector<std::string> masters;
    std::vector<uint32_t> onam;  // as stored
};
bool ReadEsmifyHeader(const std::wstring& path, EsmifyHeader* out);

// Every plugin of the data folder and the overlay folders (the first folder that has a name wins).
std::vector<EsmifyHeader> EsmifyHeaders(const std::vector<std::wstring>& overlays, const std::wstring& data);

// The order the game loads: `order` with the masters first (both parts in their order), then every master's own masters moved
// before it, plain ones too. `rank`: a plugin's line in plugins.txt (-1: loaded before them); it places a plugin that has only
// now become a master among the others. Names in lower case in the maps.
std::vector<std::string> EsmifyGameOrder(const std::vector<std::string>& order, const std::map<std::string, int>& rank,
                                         const std::map<std::string, const EsmifyHeader*>& headers, const std::set<std::string>& alsoMasters);

// A FormID of the plugin that something outside the plugins names.
struct EsmifyLiteral {
    std::string owner;  // the plugin it names (lower case): this one, or a master whose reference this one changes
    uint32_t objectId = 0;
    std::string where;  // "script foo.pex (Function)", "config SKSE\Plugins\x.ini:12"
};

struct EsmifyContext {
    std::vector<EsmifyHeader> headers;       // EsmifyHeaders
    bool haveOrder = false;
    std::vector<std::string> oldOrder, newOrder;  // active plugins, as EsmifyGameOrder gives them
    // The plugin is not active. It and its masters are in the two lists all the same, as if they were switched on. Where plugins.txt has
    // no line for it, the old one has it last but for what has it as a master, the new one last of the masters, and `earlyOrder` is `newOrder` with it right after its masters: a plugin that is before it in
    // one and after it in the other has no known place (empty: every place is known).
    bool assumed = false;
    std::vector<std::string> earlyOrder;
    std::vector<EsmifyLiteral> literals;
    std::set<uint32_t> persist;              // stored FormIDs the user asked for
    bool persistScripted = false;
    bool allowUnread = false;                // go on although a plugin, or records of it, could not be read
    bool checkOnly = false;                  // a plugin that is flagged already is only looked at: another that does not read is reported
};

// One thing found.
struct EsmifyItem {
    std::string rule;    // "E-01"
    std::string action;  // "fix", "refuse", "report", "note"
    std::string code;    // refuse: a stable name
    std::string form, type, edid;
    std::string what;
    bool fromOthers = false;  // a fix that only another plugin, a script or a config asks for
};

// A record whose winning copy changes when the plugin moves up.
struct EsmifyLoss {
    std::string form, type, edid, winner;
    bool same = false;  // the two copies hold the same data
};

struct EsmifyAnalysis {
    std::string plugin;
    bool wasMaster = false, light = false;
    std::vector<uint32_t> persist;      // references to make persistent (stored FormIDs, file order)
    std::vector<uint32_t> place;        // references that are persistent and sit where the game does not read them at start
    std::vector<uint32_t> offsetWorlds; // WRLD records with an OFST (a run removes it)
    bool offsetsWrong = false;          // one of them does not fit the file as it is, or is about to
    size_t onamHave = 0, onamWant = 0;
    bool onamWrong = false;
    std::vector<EsmifyItem> items;
    std::vector<EsmifyLoss> losses;
    bool orderJudged = false;
    std::string orderNote;  // why not

    bool Refused() const;
    bool NeedsWork() const { return !wasMaster || !persist.empty() || !place.empty() || offsetsWrong || onamWrong; }
    size_t Count(const std::string& action) const;
};

// The whole analysis of the editor's plugin (its data folder and overlays set).
void AnalyseEsmify(Editor& ed, const EsmifyContext& ctx, EsmifyAnalysis* out);

// The persistent cells the run copied into the plugin: does the copy replace a later edit of another plugin? (after staging)
void EsmifyCopiedCells(const std::wstring& staged, const std::wstring& input, const EsmifyContext& ctx, const PatternCatalog& catalog, EsmifyAnalysis* out);

// The finished file against the input and against the game's own way of reading a master. Empty: it is right.
struct EsmifyVerify {
    std::vector<std::string> problems;
    std::vector<std::string> newCells;  // persistent cells the run added
    size_t records = 0, atStart = 0, atCellLoad = 0, cells = 0;
};
// `order`: the load order after the run: which of two persistent cells comes first, which cell of a grid comes last. Empty: the plugin's
// master list, and no other plugin is looked at. `early`: EsmifyContext::earlyOrder.
EsmifyVerify VerifyEsmified(const std::wstring& input, const std::wstring& staged, const EsmifyAnalysis& plan, const std::vector<EsmifyHeader>& headers,
                            const PatternCatalog& catalog, const std::vector<std::string>& order = {}, const std::vector<std::string>& early = {});

// A file that is master-flagged already, read as the game reads a master (the second half of the above; an OFST is left to the analysis).
EsmifyVerify ReadAsMasterCheck(const std::wstring& path, const PatternCatalog& catalog);

// The FormIDs of `plugin` and of its `masters` that compiled scripts and config files name. *items gets what cannot be told
// of the plugin's own (E-32).
struct EsmifyOutside {
    std::vector<EsmifyLiteral> literals;
    std::vector<EsmifyItem> items;
    size_t scriptsRead = 0, configsRead = 0;
};
bool ReadEsmifyOutside(const std::wstring& data, const std::wstring& overlay, const std::wstring& pluginsTxt, const std::wstring& exeDir,
                       const std::string& plugin, const std::vector<std::string>& masters, EsmifyOutside* out, std::string* error);

}  // namespace skqe::edit
