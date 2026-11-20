// Cycles in the forms that point at one another: one graph checker over FormID edges, and the record kinds it is applied
// to. A form that leads back to itself makes the game recurse or loop without end (a leveled list that holds itself, an
// actor whose template chain returns to it, a world whose parent chain returns, ...).
//
//   check      reports each cycle once (CycleKinds(): code, rule, what the game does).
//   edit ops   refuse to create one (Editor::Apply: code "cycle"; force writes it with a warning).
//
// The graph spans the plugin and its masters, each form's winning copy as the plugin sees it (Editor::SeenListOf).
#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

#include "edit/ops.h"

namespace skqe::edit {

// --- the generic checker --------------------------------------------------------------------------------------------
// Nodes are FormIDs (or any 32-bit ids); `next` appends the successors of a node. Called once per node reached. Every
// walk is iterative (no recursion that a long chain can overflow) and linear in the nodes and edges reached.
using CycleSuccessors = std::function<void(uint32_t node, std::vector<uint32_t>* out)>;

// Cycles reachable from `starts`, depth first in the order given: one per back edge found, so a self-loop, a 2-cycle and a
// long ring each count once. Each cycle lists its members in walk order from the first one reached; the last one leads
// back to the first. A cycle is never listed twice (the same set of members). Not every cycle of a graph that has
// several through one node, but one for every back edge, so no strongly connected group with a cycle is missed.
std::vector<std::vector<uint32_t>> FindCycles(const std::vector<uint32_t>& starts, const CycleSuccessors& next);

// The nodes reachable from `starts` that lie on a cycle (in a strongly connected group of two or more, or with an edge to
// themselves), each with its group's number. Tarjan, iterative.
std::unordered_map<uint32_t, uint32_t> CyclicNodes(const std::vector<uint32_t>& starts, const CycleSuccessors& next);

// The shortest path from `from` to `to` (both included; {from} when equal), or empty when none. Breadth first.
std::vector<uint32_t> ShortestPath(uint32_t from, uint32_t to, const CycleSuccessors& next);

// --- the record kinds -----------------------------------------------------------------------------------------------
struct CycleKind {
    const char* type;     // the record type: every node of the graph, and the only type an edge may lead to
    const char* code;     // the structural finding code (check): an error, so check exits 1
    const char* rule;     // the validation rule id (skqeedit rules, check --rule)
    const char* field;    // where the edge is held: LVLO.reference, TPLT, WNAM, PNAM, NNAM
    const char* label;    // for the report's list of what could not be followed
    const char* what;     // plain English: what the graph is
};
const std::vector<CycleKind>& CycleKinds();
const CycleKind* CycleKindOf(const std::string& recordType);
// The rule ids of the kinds, in the order of the table.
std::vector<std::string> CycleRuleIds();

// A world's PNAM bits that make the game walk to the parent: land (0x01, a call that recurses), LOD (0x02) and climate
// (0x10, loops). An edge of a world is held per bit.
constexpr uint16_t kWorldWalkBits[] = {0x01, 0x02, 0x10};

// What the cycle fields of a record hold. False when the record body can't be read.
struct CycleFields {
    std::vector<uint32_t> targets;           // the FormIDs the cycle field holds, as stored (nonzero)
    std::vector<uint16_t> counts;            // leveled lists: each entry's count, parallel to targets
    uint8_t chanceNone = 0, listFlags = 0;   // leveled lists: LVLD, LVLF
    uint16_t useParent = 0;                  // worlds: PNAM
};
bool ReadCycleFields(const Node& record, CycleFields* out);

// --- the graph of an editor -----------------------------------------------------------------------------------------
// The forms of a plugin and its masters as `ed` sees them now (own record first, else the last master's). Cached per
// walker; one walker per question, and not thread safe.
class CycleWalker {
public:
    explicit CycleWalker(Editor& ed);
    // A FormID as the plugin stores it (an index past the masters means the plugin itself).
    uint32_t Norm(uint32_t id) const;
    // The form's data: null when there is no such record or it can't be read (found() tells which). Cached.
    const Editor::SeenList* Form(uint32_t id);
    // 1 found, 0 no such record, -1 not readable (a master's file can't be read).
    int Found(uint32_t id);
    // The successors of a node in the graph of `kind` for edge `mask` (worlds: one of kWorldWalkBits, else 0): the
    // targets that are records of the kind's own type; a deleted record holds none.
    void Successors(const CycleKind& kind, uint16_t mask, uint32_t id, std::vector<uint32_t>* out);
    CycleSuccessors Edges(const CycleKind& kind, uint16_t mask);
    // Owner.esm:XXXXXX, and "EditorID [TYPE:Owner.esm:XXXXXX]".
    std::string Key(uint32_t id);
    std::string Name(uint32_t id);
    // Forms an edge led to that could not be followed (a master's file can't be read), counted once each.
    uint64_t notFollowed() const { return unreadable_.size(); }
    bool followed(uint32_t id) { return Found(id) >= 0; }

    // The cycles of `kind` among the records of `starts` (this plugin's forms), with the masters' forms they pass
    // through. Each as FindCycles gives it; every one has a member that is this plugin's own record or override.
    std::vector<std::vector<uint32_t>> OwnCycles(const CycleKind& kind, const std::vector<uint32_t>& starts, std::vector<uint16_t>* masks);

    // Is the cycle one the game certainly walks? Leveled lists: at every member chance none is 0, and either every entry
    // is walked (use all: LVLF 4 without 2) or every entry a roll can pick (count 1 or more) leads on. Every other kind:
    // a loop is a loop.
    bool Certain(const CycleKind& kind, const std::vector<uint32_t>& cycle);
    // The finding's text: the chain as "A [LVLI:..] -> B [LVLI:..] -> A", shortened past `limit` members.
    std::string Chain(const std::vector<uint32_t>& cycle, size_t limit = 100);

private:
    Editor& ed_;
    uint32_t self_;
    struct Entry {
        int found = 0;
        Editor::SeenList list;
    };
    std::unordered_map<uint32_t, Entry> cache_;
    std::set<uint32_t> unreadable_;
    Entry& Get(uint32_t id);
};

// What the game does with a cycle of this kind (the finding's "game" text, and the op refusal's tail).
std::string CycleGameText(const CycleKind& kind, bool certain, uint16_t mask);

}  // namespace skqe::edit
