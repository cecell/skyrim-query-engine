// Cycles: see cycles.h.
#include "edit/cycles.h"

#include <algorithm>
#include <cstring>
#include <deque>
#include <set>

#include "edit/record_body.h"

namespace skqe::edit {

namespace {

constexpr uint32_t kOnDone = UINT32_MAX;

struct Frame {
    uint32_t node;
    std::vector<uint32_t> succ;
    size_t k = 0;
};

uint32_t U32At(const uint8_t* p) { return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24; }
uint16_t U16At(const uint8_t* p) { return static_cast<uint16_t>(p[0] | p[1] << 8); }

std::string Hex6(uint32_t v) {
    char buf[16];
    snprintf(buf, sizeof(buf), "%06X", v & 0xFFFFFF);
    return buf;
}

}  // namespace

std::vector<std::vector<uint32_t>> FindCycles(const std::vector<uint32_t>& starts, const CycleSuccessors& next) {
    std::vector<std::vector<uint32_t>> out;
    std::unordered_map<uint32_t, uint32_t> state;  // the node's place on the path, or kOnDone
    std::vector<Frame> stack;
    std::set<std::vector<uint32_t>> seen;  // the members of the cycles found, sorted
    auto push = [&](uint32_t n) {
        state[n] = static_cast<uint32_t>(stack.size());
        stack.push_back(Frame{n, {}, 0});
        next(n, &stack.back().succ);
    };
    for (uint32_t s : starts) {
        if (state.count(s)) continue;
        push(s);
        while (!stack.empty()) {
            Frame& f = stack.back();
            if (f.k >= f.succ.size()) {
                state[f.node] = kOnDone;
                stack.pop_back();
                continue;
            }
            const uint32_t to = f.succ[f.k++];
            auto it = state.find(to);
            if (it == state.end()) {
                push(to);
                continue;
            }
            if (it->second == kOnDone) continue;
            std::vector<uint32_t> cycle;
            for (size_t q = it->second; q < stack.size(); ++q) cycle.push_back(stack[q].node);
            std::vector<uint32_t> key = cycle;
            std::sort(key.begin(), key.end());
            if (seen.insert(std::move(key)).second) out.push_back(std::move(cycle));
        }
    }
    return out;
}

std::unordered_map<uint32_t, uint32_t> CyclicNodes(const std::vector<uint32_t>& starts, const CycleSuccessors& next) {
    struct Info {
        uint32_t index, low;
        bool onStack;
        bool selfLoop;
    };
    std::unordered_map<uint32_t, Info> info;
    std::unordered_map<uint32_t, uint32_t> out;
    std::vector<uint32_t> members;  // Tarjan's stack
    std::vector<Frame> frames;
    uint32_t counter = 0, component = 0;
    auto begin = [&](uint32_t n) {
        info[n] = Info{counter, counter, true, false};
        ++counter;
        members.push_back(n);
        frames.push_back(Frame{n, {}, 0});
        next(n, &frames.back().succ);
    };
    for (uint32_t s : starts) {
        if (info.count(s)) continue;
        begin(s);
        while (!frames.empty()) {
            Frame& f = frames.back();
            if (f.k < f.succ.size()) {
                const uint32_t to = f.succ[f.k++];
                if (to == f.node) info[f.node].selfLoop = true;
                auto it = info.find(to);
                if (it == info.end()) {
                    begin(to);
                } else if (it->second.onStack) {
                    Info& me = info[f.node];
                    me.low = std::min(me.low, it->second.index);
                }
                continue;
            }
            const uint32_t n = f.node;
            const Info mine = info[n];
            frames.pop_back();
            if (mine.low == mine.index) {
                size_t first = members.size();
                while (members[first - 1] != n) --first;
                --first;
                const size_t size = members.size() - first;
                if (size > 1 || mine.selfLoop) {
                    for (size_t q = first; q < members.size(); ++q) out[members[q]] = component;
                    ++component;
                }
                for (size_t q = first; q < members.size(); ++q) info[members[q]].onStack = false;
                members.resize(first);
            }
            if (!frames.empty()) {
                Info& parent = info[frames.back().node];
                parent.low = std::min(parent.low, mine.low);
            }
        }
    }
    return out;
}

std::vector<uint32_t> ShortestPath(uint32_t from, uint32_t to, const CycleSuccessors& next) {
    if (from == to) return {from};
    std::unordered_map<uint32_t, uint32_t> parent;
    parent[from] = from;
    std::deque<uint32_t> queue{from};
    std::vector<uint32_t> succ;
    while (!queue.empty()) {
        const uint32_t n = queue.front();
        queue.pop_front();
        succ.clear();
        next(n, &succ);
        for (uint32_t s : succ) {
            if (!parent.emplace(s, n).second) continue;
            if (s == to) {
                std::vector<uint32_t> path{to};
                for (uint32_t at = to; at != from;) {
                    at = parent[at];
                    path.push_back(at);
                }
                std::reverse(path.begin(), path.end());
                return path;
            }
            queue.push_back(s);
        }
    }
    return {};
}

// --- the record kinds -------------------------------------------------------------------------------------------------

const std::vector<CycleKind>& CycleKinds() {
    static const std::vector<CycleKind> kinds = {
        {"LVLI", "LEVELED_CYCLE", "X-LVLI-CYCLE", "LVLO", "leveled lists", "leveled list"},
        {"LVLN", "LEVELED_CYCLE", "X-LVLN-CYCLE", "LVLO", "leveled lists", "leveled list"},
        {"LVSP", "LEVELED_CYCLE", "X-LVSP-CYCLE", "LVLO", "leveled lists", "leveled list"},
        {"NPC_", "TEMPLATE_CYCLE", "X-NPC_-TPLT-CYCLE", "TPLT", "NPC_ templates", "NPC_ template chain"},
        {"WRLD", "WORLD_PARENT_CYCLE", "X-WRLD-WNAM-CYCLE", "WNAM", "world parents", "world parent chain"},
        {"LCTN", "LOCATION_PARENT_CYCLE", "X-LCTN-PNAM-CYCLE", "PNAM", "location parents", "location parent chain"},
        {"PERK", "PERK_CHAIN_CYCLE", "X-PERK-NNAM-CYCLE", "NNAM", "perk chains", "perk next-perk chain"},
    };
    return kinds;
}

const CycleKind* CycleKindOf(const std::string& recordType) {
    for (const CycleKind& k : CycleKinds())
        if (recordType == k.type) return &k;
    return nullptr;
}

std::vector<std::string> CycleRuleIds() {
    std::vector<std::string> ids;
    for (const CycleKind& k : CycleKinds()) ids.push_back(k.rule);
    return ids;
}

bool ReadCycleFields(const Node& record, CycleFields* out) {
    *out = CycleFields{};
    if (record.isGroup) return false;
    const std::string type = SigText(record.sig());
    const CycleKind* kind = CycleKindOf(type);
    if (!kind) return true;
    Bytes scratch;
    const uint8_t* body;
    size_t size;
    if (!Document::PlainBody(record, &scratch, &body, &size)) return false;
    ParsedBody parsed = ParseBody(body, size);
    const bool leveled = type == "LVLI" || type == "LVLN" || type == "LVSP";
    const char* sig = kind->field;
    for (const SubView& s : parsed.subs) {
        const std::string name = SigText(s.sig);
        if (leveled) {
            if (name == "LVLD" && s.size >= 1) out->chanceNone = s.data[0];
            else if (name == "LVLF" && s.size >= 1) out->listFlags = s.data[0];
            else if (name == "LVLO" && s.size >= 12) {
                const uint32_t ref = U32At(s.data + 4);
                if (ref == 0) continue;
                out->targets.push_back(ref);
                out->counts.push_back(U16At(s.data + 8));
            }
            continue;
        }
        if (type == "WRLD" && name == "PNAM" && s.size >= 2) out->useParent = U16At(s.data);
        if (name == sig && s.size >= 4) {
            // A single FormID: the last one wins, as in the game.
            out->targets.clear();
            if (const uint32_t ref = U32At(s.data)) out->targets.push_back(ref);
        }
    }
    return true;
}

// --- the walker -------------------------------------------------------------------------------------------------------

CycleWalker::CycleWalker(Editor& ed) : ed_(ed), self_(static_cast<uint32_t>(ed.masters().size())) {}

uint32_t CycleWalker::Norm(uint32_t id) const { return (id >> 24) >= self_ ? (self_ << 24 | (id & 0xFFFFFF)) : id; }

CycleWalker::Entry& CycleWalker::Get(uint32_t id) {
    auto [it, fresh] = cache_.try_emplace(id);
    if (fresh) {
        // Without the masters' files a master's form is not looked for (it would be "no such record").
        if ((id >> 24) < self_ && ed_.dataFolder().empty() && !ed_.document().Find(id)) it->second.found = -1;
        else it->second.found = ed_.SeenListOf(id, &it->second.list);
    }
    return it->second;
}

int CycleWalker::Found(uint32_t id) { return Get(Norm(id)).found; }

const Editor::SeenList* CycleWalker::Form(uint32_t id) {
    Entry& e = Get(Norm(id));
    return e.found == 1 ? &e.list : nullptr;
}

void CycleWalker::Successors(const CycleKind& kind, uint16_t mask, uint32_t id, std::vector<uint32_t>* out) {
    Entry& e = Get(Norm(id));
    if (e.found != 1 || (e.list.flags & 0x20)) return;  // a deleted record holds no entries
    if (kind.type[0] == 'W' && std::strcmp(kind.type, "WRLD") == 0 && !(e.list.useParent & mask)) return;
    for (uint32_t raw : e.list.entries) {
        const uint32_t to = Norm(raw);
        Entry& t = Get(to);
        if (t.found < 0) {
            unreadable_.insert(to);
            continue;
        }
        if (t.found == 0 || t.list.type != kind.type) continue;
        out->push_back(to);
    }
}

CycleSuccessors CycleWalker::Edges(const CycleKind& kind, uint16_t mask) {
    return [this, &kind, mask](uint32_t n, std::vector<uint32_t>* out) { Successors(kind, mask, n, out); };
}

std::string CycleWalker::Key(uint32_t id) { return ed_.FormKeyOf(Norm(id)); }

std::string CycleWalker::Name(uint32_t id) {
    const Entry& e = Get(Norm(id));
    return e.list.editorId + " [" + e.list.type + ":" + Key(id) + "]";
}

std::vector<std::vector<uint32_t>> CycleWalker::OwnCycles(const CycleKind& kind, const std::vector<uint32_t>& starts,
                                                          std::vector<uint16_t>* masks) {
    std::vector<std::vector<uint32_t>> out;
    masks->clear();
    std::map<std::vector<uint32_t>, size_t> index;  // sorted members -> place in out
    std::vector<uint16_t> pass = {0};
    if (std::strcmp(kind.type, "WRLD") == 0) pass.assign(std::begin(kWorldWalkBits), std::end(kWorldWalkBits));
    for (uint16_t mask : pass) {
        for (auto& cycle : FindCycles(starts, Edges(kind, mask))) {
            bool ours = false;
            for (uint32_t n : cycle) ours = ours || Get(n).list.own;
            if (!ours) continue;
            std::vector<uint32_t> key = cycle;
            std::sort(key.begin(), key.end());
            auto [it, fresh] = index.emplace(std::move(key), out.size());
            if (fresh) {
                out.push_back(std::move(cycle));
                masks->push_back(mask);
            } else {
                (*masks)[it->second] |= mask;
            }
        }
    }
    return out;
}

bool CycleWalker::Certain(const CycleKind& kind, const std::vector<uint32_t>& cycle) {
    const std::string type = kind.type;
    if (type != "LVLI" && type != "LVLN" && type != "LVSP") return true;
    for (size_t i = 0; i < cycle.size(); ++i) {
        const uint32_t to = Norm(cycle[(i + 1) % cycle.size()]);
        const Editor::SeenList* list = Form(cycle[i]);
        if (!list || list->chanceNone != 0) return false;
        bool leads = false, otherPickable = false;
        for (size_t k = 0; k < list->entries.size(); ++k) {
            const uint16_t count = k < list->counts.size() ? list->counts[k] : 1;
            if (count == 0) continue;
            if (Norm(list->entries[k]) == to) leads = true;
            else otherPickable = true;
        }
        if (!leads) return false;
        const bool useAll = (list->listFlags & 0x04) != 0 && (list->listFlags & 0x02) == 0;
        if (!useAll && otherPickable) return false;
    }
    return true;
}

std::string CycleWalker::Chain(const std::vector<uint32_t>& cycle, size_t limit) {
    std::string text;
    if (cycle.size() <= limit) {
        for (uint32_t c : cycle) text += Name(c) + " -> ";
    } else {
        const size_t head = limit / 2, tail = 3;
        for (size_t i = 0; i < head; ++i) text += Name(cycle[i]) + " -> ";
        text += "... (" + std::to_string(cycle.size() - head - tail) + " more) -> ";
        for (size_t i = cycle.size() - tail; i < cycle.size(); ++i) text += Name(cycle[i]) + " -> ";
    }
    return text + Name(cycle.front());
}

std::string CycleGameText(const CycleKind& kind, bool certain, uint16_t mask) {
    const std::string type = kind.type;
    if (type == "LVLI" || type == "LVLN" || type == "LVSP") {
        if (!certain) {
            return "a roll can lead the game back into the same list, but another entry, or the chance of nothing, ends the loop: not a "
                   "certain crash. It skews the odds of every list in the loop (and a long run of bad rolls is a deep recursion)";
        }
        std::string who = type == "LVLI"   ? "as soon as a container or actor that uses one of these lists is set up"
                          : type == "LVLN" ? "as soon as a placed actor whose base takes one of these lists as its template is set up"
                                           : "if the game ever evaluates one of these spell lists (no evaluator of spell lists has been found, so it may stay unused)";
        return "no roll can leave the loop (chance none is 0, and every list in it uses all its entries or has only the looping entry "
               "to pick): the game evaluates it without end and crashes (stack overflow) " +
               who;
    }
    if (type == "NPC_") {
        return "the game copies every actor's template while it loads the plugins at startup and the chain never ends: it crashes (stack "
               "overflow) at startup, whether or not the actor is placed anywhere";
    }
    if (type == "WRLD") {
        std::string bits;
        for (uint16_t b : kWorldWalkBits) {
            if (!(mask & b)) continue;
            bits += (bits.empty() ? "" : ", ") + std::string(b == 0x01 ? "land" : b == 0x02 ? "LOD" : "climate");
        }
        return "these worlds take their parent's " + bits +
               " (PNAM use-parent bits) and the parents lead back round: when the game asks a world of the loop for it (a tree of the world "
               "is set up, or the player enters it) it " +
               (mask == 0x01 ? "recurses until it crashes (stack overflow)" : "loops without end (the game freezes; asking for land recurses and crashes)");
    }
    if (type == "LCTN") {
        return "the game walks the parent chain without end: it freezes when a location condition tests something inside the loop, or when "
               "it looks up the music of a cell in it";
    }
    return "the game walks the next-perk chain without end: it freezes when the skills menu shows a perk of a skill tree that leads into "
           "the loop";
}

}  // namespace skqe::edit
