// ESLification, plan and verify (skqeedit eslify): what a renumbering of one plugin (the target) has to touch in
// every plugin that depends on it, and the check that a compacted set of plugins did exactly that.
//
// Read only: nothing here writes a plugin. The numbering itself is compact-light's (ops.cpp); this file takes its map.
#pragma once

#include <cstdint>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "edit/formid_map.h"
#include "pattern_engine.h"
#include "pattern_value.h"

namespace skqe::edit {

// Size, CRC32 and SHA-256 of a file, read once.
struct FileStamp {
    uint64_t size = 0;
    std::string crc32;   // 8 upper-case hex digits
    std::string sha256;  // 64 upper-case hex digits
};
bool StampFile(const std::wstring& path, FileStamp* out);

// One record a renumbering touches in one plugin.
struct RecordVisit {
    uint32_t formId = 0;  // as stored in that plugin (high byte = its master index)
    bool isOverride = false;  // the record is one of the target's (its FormID is renumbered)
    int refs = 0;             // FormID fields the decoder found pointing at a renumbered record
    int raw = 0;              // old FormIDs in the bytes of subrecords the decoder could not decode (a safety net)
};

// What the renumbering does to one plugin (the target itself counts, as its own first dependent).
struct DependentAnalysis {
    std::string plugin;
    int masterIndex = -1;  // of the target in this plugin's master list (the target: its own index)
    float hedr = 0;
    std::vector<RecordVisit> visit;
    int overrides = 0;       // visited records that are overrides of renumbered records
    int expected = 0;        // refs + overrides
    int rawOnly = 0;         // visited only because of the raw-byte safety net
    int lookalikes = 0;      // records whose only old-FormID-looking bytes sit in decoded non-FormID data (not visited)
    int lowWrites = 0;       // new IDs below 0x800 this plugin would receive
    std::vector<std::string> injected;  // "TYPE XXXXXX" of records it defines under the target's index that the target does not have
    int injectedCount = 0;
    int missingRefs = 0;     // references into the target that no record answers (CRITICAL)
    std::vector<std::string> missingExamples;
};

// `oldToNew`: the map's object IDs. `masterOwn`: the target's own object IDs (to find references no record answers
// and records injected under its index); null for the target itself.
bool AnalyseDependent(const std::wstring& path, const std::string& name, const std::string& target,
                      const std::unordered_map<uint32_t, uint32_t>& oldToNew, const PatternCatalog& catalog, bool self,
                      const std::unordered_set<uint32_t>* masterOwn, DependentAnalysis* out, std::string* error);

// The target's own object IDs (records whose index is its own), for AnalyseDependent. Also: how many records name a
// master index above its master list (0 = sound).
bool OwnIdsOf(const std::wstring& path, const PatternCatalog& catalog, std::unordered_set<uint32_t>* own, size_t* badMasterIndex,
              std::string* error);

// The plan as a JSON-shaped value is `plan` (see the tool); verify reads these members of it:
//   data, plugin, target{plugin,own_index,esl_flag,next_object_id}, dependents[{plugin,active,status,master_index,
//   records[[form,override,refs,raw]]}], stamps[{plugin,size,crc32,sha256}]; `map` is the plan's map document.
struct VerifyReport {
    std::vector<std::string> lines;  // "ok    ...", "WARN  ...", "FAIL  ...", "note  ..."
    int fails = 0, warns = 0;
};
VerifyReport VerifyCompacted(const Value& plan, const MapDocument& map, const std::wstring& compactedDir, const PatternCatalog& catalog);

// A JSON text with one line for each member of the top level and each element of a list one level down; the rest
// compact. For plan.json: readable, still plain JSON.
std::string PrettyJson(const Value& v);

}  // namespace skqe::edit
