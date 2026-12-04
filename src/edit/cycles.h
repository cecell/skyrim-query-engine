// Cycles in the forms that point at one another: one graph checker over FormID edges, and the record kinds it is applied
// to. A form that leads back to itself makes the game recurse or loop without end (a leveled list that holds itself, an
// actor whose template chain returns to it, a world whose parent chain returns, ...).
//
//   check      reports each strongly connected group once (CycleKinds(): code, rule, what the game does).
//   edit ops   refuse to create one (Editor::Apply: code "cycle"; force writes it with a warning).
//
// The graph spans the plugin and its masters, each form's winning copy as the plugin sees it (CycleWalker); or, with a
// load order, every active plugin, the last copy of each form winning (LoadOrderGraph).
#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

#include "edit/ops.h"

namespace skqe::edit {

// --- the generic checker --------------------------------------------------------------------------------------------
// Nodes are FormIDs (or any 32-bit ids); `next` appends the successors of a node. Called once per node reached (BFS: once
// per node it expands). Every walk is iterative (no recursion that a long chain can overflow) and linear in the nodes
// and edges reached.
using CycleSuccessors = std::function<void(uint32_t node, std::vector<uint32_t>* out)>;

// The strongly connected groups reachable from `starts` that hold a cycle (two or more nodes, or one with an edge to
// itself): Tarjan. Each group lists its members in the order they were first reached (the first is the group's entry);
// the groups come in the order of their first members.
std::vector<std::vector<uint32_t>> CyclicComponents(const std::vector<uint32_t>& starts, const CycleSuccessors& next);

// The nodes of those groups, each with its group's place in CyclicComponents' result.
std::unordered_map<uint32_t, uint32_t> CyclicNodes(const std::vector<uint32_t>& starts, const CycleSuccessors& next);

// The shortest path from `from` to `to` (both included; {from} when equal), or empty when none. Breadth first.
std::vector<uint32_t> ShortestPath(uint32_t from, uint32_t to, const CycleSuccessors& next);

// A shortest cycle through `node`, `node` first ({node} for an edge to itself), or empty when none.
std::vector<uint32_t> ShortestCycle(uint32_t node, const CycleSuccessors& next);

// --- the record kinds -----------------------------------------------------------------------------------------------
struct CycleKind {
    const char* type;     // the record type of the nodes this kind names
    const char* family;   // the graph's name: an edge may lead to any record of the same family (the three leveled list
                          // types are one: the game's evaluator of a list recurses into an entry of any of them)
    const char* code;     // the structural finding code (check): an error, so check exits 1
    const char* rule;     // the validation rule id (skqeedit rules, check --rule)
    const char* field;    // where the edge is held: LVLO.reference, TPLT, WNAM, PNAM, NNAM
    const char* label;    // for the report's list of what could not be followed
    const char* what;     // plain English: what the graph is
};
const std::vector<CycleKind>& CycleKinds();
const CycleKind* CycleKindOf(const std::string& recordType);
// The kinds that name a graph (the first of each family), in the order of the table.
std::vector<const CycleKind*> CycleFamilies();
// The first kind of the kind's family: the one whose graph, starts and groups are used.
CycleKind FamilyOf(const CycleKind& kind);  // (by value: a row of the table, or the kind itself)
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
    uint32_t chanceGlobal = 0;               // leveled lists: LVLG (a GLOB that gives the chance none instead), as stored
    uint16_t useParent = 0;                  // worlds: PNAM
};
// A leveled list's entry with a count of 0 is never an edge (the game stops there).
bool ReadCycleFields(const Node& record, CycleFields* out);

// --- a graph --------------------------------------------------------------------------------------------------------
// One strongly connected group of one kind (and, for worlds, of one use-parent bit set).
struct CycleGroup {
    std::vector<uint32_t> members;   // in the order reached; the first is the entry
    uint16_t mask = 0;               // worlds: the use-parent bits every world in the group has on the edge
    bool certain = true;             // the game certainly walks it (leveled lists: see Certain)
    std::vector<uint32_t> example;   // a shortest cycle through the first member
    std::vector<std::string> plugins;  // load order: the plugins whose copies are the members' winners, in order
};

// The forms of a graph as Editor::SeenList describes them: this plugin and its masters (CycleWalker) or a load order
// (LoadOrderGraph). Ids are the graph's own (a FormID as the plugin stores it, or an interned key).
class CycleGraph {
public:
    virtual ~CycleGraph() = default;
    virtual uint32_t Norm(uint32_t id) const { return id; }
    // The form: state 1 found, 0 no such record, -1 can't tell (a master's file can't be read). Null unless 1.
    virtual const Editor::SeenList* Lookup(uint32_t id, int* state) = 0;
    virtual std::string Key(uint32_t id) = 0;
    // A GLOB's value is 0 (known to be). False when it is not or can't be read.
    virtual bool GlobalIsZero(uint32_t global) { (void)global; return false; }

    // The successors of a node in the graph of `kind` for edge `mask` (worlds: one of kWorldWalkBits, else 0): the
    // targets that are records of the kind's family; a deleted record holds none.
    void Successors(const CycleKind& kind, uint16_t mask, uint32_t id, std::vector<uint32_t>* out);
    CycleSuccessors Edges(const CycleKind& kind, uint16_t mask);
    int Found(uint32_t id);
    // "EditorID [TYPE:Owner.esm:XXXXXX]".
    std::string Name(uint32_t id);
    // Forms an edge led to that could not be followed (a master's file can't be read), counted once each.
    uint64_t notFollowed() const { return unreadable_.size(); }

    // The groups of `kind`'s family reachable from `starts` for which keep(members) holds (null: every one), each with its
    // example cycle and whether the game certainly walks it. The example starts at the first member for which prefer()
    // holds (null: the first member). Worlds: one pass per use-parent bit, a group found under two bits once (mask = both).
    std::vector<CycleGroup> Groups(const CycleKind& kind, const std::vector<uint32_t>& starts,
                                   const std::function<bool(const std::vector<uint32_t>&)>& keep,
                                   const std::function<bool(uint32_t)>& prefer = nullptr);
    // A shortest cycle of the group through `start` (a member), `start` first.
    std::vector<uint32_t> ExampleThrough(const CycleKind& kind, const CycleGroup& group, uint32_t start);
    // The kind a group is reported under: that of its first member that is not a spell list (else the first member's).
    const CycleKind& ReportKind(const std::vector<uint32_t>& members);
    // Leveled lists: at every member chance none is 0 (the LVLG global's value, when there is one, readable and 0), and
    // either the list uses all its entries (LVLF exactly 0x04) or every entry a roll can pick leads on into the group.
    // Every other kind: a loop is a loop.
    bool Certain(const CycleKind& kind, const std::vector<uint32_t>& members);
    // A cycle as "A [LVLI:..] -> B [LVLI:..] -> A", shortened past `limit` forms.
    std::string Chain(const std::vector<uint32_t>& cycle, size_t limit = 100);
    // The finding's text: the example cycle as "A [LVLI:..] -> B [LVLI:..] -> A" (shortened past `limit` forms), then
    // what the group is (a bare cycle, or a group of N forms with its members listed, shortened past `limit`).
    std::string Describe(const CycleKind& kind, const CycleGroup& group, const std::string& suffix, size_t limit = 100);

protected:
    std::set<uint32_t> unreadable_;
};

// The forms of a plugin and its masters as `ed` sees them now (own record first, else the last master's). Cached per
// walker; one walker per question, and not thread safe.
class CycleWalker : public CycleGraph {
public:
    explicit CycleWalker(Editor& ed);
    // A FormID as the plugin stores it (an index past the masters means the plugin itself).
    uint32_t Norm(uint32_t id) const override;
    const Editor::SeenList* Lookup(uint32_t id, int* state) override;
    std::string Key(uint32_t id) override;
    bool GlobalIsZero(uint32_t global) override;
    const Editor::SeenList* Form(uint32_t id);
    // The groups with a form of this plugin (its own record or override) among their members; the example starts at one.
    std::vector<CycleGroup> OwnGroups(const CycleKind& kind, const std::vector<uint32_t>& starts);

private:
    Editor& ed_;
    uint32_t self_;
    struct Entry {
        int found = 0;
        Editor::SeenList list;
    };
    std::unordered_map<uint32_t, Entry> cache_;
};

// Every active plugin of a load order, the last plugin that holds a form winning. Built once from the plugins' files;
// the groups are found once per kind.
class LoadOrderGraph : public CycleGraph {
public:
    // names: the plugins in load order; dir: the folder with their files. Plugins whose file is missing or unreadable
    // are listed in *notes.
    static std::unique_ptr<LoadOrderGraph> Build(const std::vector<std::string>& names, const std::wstring& dir, std::vector<std::string>* notes);
    // The load order of a Skyrim install: skqe::LoadOrder (db_build.h), the one shared function: the five base masters,
    // Skyrim.ccc (beside the Data folder), the starred plugins.txt lines, every master (ESM flag, .esm, .esl) first.
    static bool ReadOrder(const std::wstring& pluginsTxt, const std::wstring& dir, std::vector<std::string>* names, std::string* error);
    bool Has(const std::string& plugin) const;
    // The groups of every family in which a form's winning copy is this plugin's: (family kind index, group). The group's
    // example is the one for the whole order; ExampleThrough starts one at a member this plugin wins.
    std::vector<std::pair<size_t, const CycleGroup*>> GroupsOf(const std::string& plugin);
    const Editor::SeenList* Lookup(uint32_t id, int* state) override;
    std::string Key(uint32_t id) override;
    size_t plugins() const { return pluginNames_.size(); }
    // The first member of the group whose winning copy is `plugin`'s (else the first member).
    uint32_t FirstOf(const CycleGroup& group, const std::string& plugin);

private:
    std::vector<std::string> pluginNames_;
    std::vector<std::string> pluginLower_;
    std::unordered_map<std::string, uint32_t> ids_;
    std::vector<std::string> display_;
    std::unordered_map<uint32_t, Editor::SeenList> forms_;
    std::vector<std::vector<uint32_t>> order_;  // per kind: its forms in the order they first appear
    std::vector<std::vector<CycleGroup>> groups_;
    std::vector<bool> groupsDone_;
};

// What the game does with a cycle of this kind (the finding's "game" text, and the op refusal's tail).
std::string CycleGameText(const CycleKind& kind, bool certain, uint16_t mask);

}  // namespace skqe::edit
