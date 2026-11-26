// `skqe invalid-refs`: every reference to a form that does not exist, read from a plugin database (build-db's invalid_refs
// module), for the whole load order or only some plugins. Read only.
//
// A reference is invalid when the FormID it holds names a form no plugin of the load order defines:
//   missing_master  the FormID's owner is a master that is not in the load order
//   undefined       the owner is loaded but has no record with that object ID (and no other plugin injects one)
// Skyrim.esm's object IDs below 0x800 are the engine's own forms (the player's reference 000014 among them): the game
// makes some that no file holds, so they are left out unless includeEngineIds.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace skqe {

struct InvalidRefsOptions {
    std::wstring db;                   // the plugin database; empty: the one skqe dbq remembers, else the newest plugin
                                       // snapshot in the output folder (skqe settings output.dir)
    std::vector<std::string> plugins;  // only references held by records of these plugins (names, any case); empty: all
    bool usedOnly = false;             // only those held by a record something else references (plugin_facts.invalid_refs)
    bool includeEngineIds = false;     // keep Skyrim.esm object IDs below 0x800
};

struct InvalidRef {
    std::string plugin;    // the plugin whose record holds the reference
    int64_t loadOrder = -1;
    std::string form;      // that record: "Owner.esm:XXXXXX"
    std::string type;      // its record type
    std::string edid;      // its editor ID (may be empty)
    std::string field;     // where in the record: the reference path
    std::string pointsTo;  // the FormID it holds: "Owner.esm:XXXXXX"
    std::string target;    // the owner plugin of that FormID
    std::string reason;    // missing_master | undefined
    bool holderUsed = false;    // another form references the record holding it
    bool holderInCell = false;  // the record sits in a CELL, WRLD or DIAL
};

struct InvalidRefsPluginCount {
    std::string plugin;
    int64_t loadOrder = -1;
    int64_t count = 0;
};

struct InvalidRefsResult {
    std::string error;           // set when refused
    std::wstring db;             // the database read
    std::string dbSource;        // "--db", "remembered" or "newest snapshot"
    std::string builtAt, schemaVersion, loadOrderSource;
    bool stale = false;          // the load order file changed after the build
    std::vector<std::string> plugins;  // the filter, as the database names them
    std::vector<InvalidRef> refs;      // load order, then holding form, then field
    std::vector<InvalidRefsPluginCount> perPlugin;  // plugins with at least one, in load order
    int64_t skippedEngineIds = 0;
    int64_t skippedUnused = 0;
};

InvalidRefsResult FindInvalidRefs(const InvalidRefsOptions& opt);

// The result as text (a summary line, then the references grouped by plugin), JSON or CSV. summaryOnly: counts per plugin.
std::string InvalidRefsText(const InvalidRefsResult& r, bool summaryOnly);
std::string InvalidRefsJson(const InvalidRefsResult& r, bool summaryOnly);
std::string InvalidRefsCsv(const InvalidRefsResult& r, bool summaryOnly);

}  // namespace skqe
