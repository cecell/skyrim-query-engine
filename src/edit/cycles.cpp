// Cycles: see cycles.h.
#include "edit/cycles.h"

#include <windows.h>

#include <algorithm>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <sstream>
#include <unordered_set>

#include "db_build.h"
#include "edit/record_body.h"

namespace skqe::edit {

namespace {

struct Frame {
    uint32_t node;
    std::vector<uint32_t> succ;
    size_t k = 0;
};

uint32_t U32At(const uint8_t* p) { return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24; }
uint16_t U16At(const uint8_t* p) { return static_cast<uint16_t>(p[0] | p[1] << 8); }

std::string Lower(std::string s) {
    for (auto& c : s) c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string Hex6(uint32_t v) {
    char buf[16];
    snprintf(buf, sizeof(buf), "%06X", v & 0xFFFFFF);
    return buf;
}

bool IsLeveled(const std::string& t) { return t == "LVLI" || t == "LVLN" || t == "LVSP"; }

}  // namespace

std::vector<std::vector<uint32_t>> CyclicComponents(const std::vector<uint32_t>& starts, const CycleSuccessors& next) {
    struct Info {
        uint32_t index, low;
        bool onStack;
        bool selfLoop;
    };
    std::unordered_map<uint32_t, Info> info;
    std::vector<std::pair<uint32_t, std::vector<uint32_t>>> found;  // root's index, members
    std::vector<uint32_t> members;  // Tarjan's stack
    std::vector<Frame> frames;
    uint32_t counter = 0;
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
                for (size_t q = first; q < members.size(); ++q) info[members[q]].onStack = false;
                if (size > 1 || mine.selfLoop) found.emplace_back(mine.index, std::vector<uint32_t>(members.begin() + static_cast<std::ptrdiff_t>(first), members.end()));
                members.resize(first);
            }
            if (!frames.empty()) {
                Info& parent = info[frames.back().node];
                parent.low = std::min(parent.low, mine.low);
            }
        }
    }
    std::sort(found.begin(), found.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    std::vector<std::vector<uint32_t>> out;
    out.reserve(found.size());
    for (auto& f : found) out.push_back(std::move(f.second));
    return out;
}

std::unordered_map<uint32_t, uint32_t> CyclicNodes(const std::vector<uint32_t>& starts, const CycleSuccessors& next) {
    std::unordered_map<uint32_t, uint32_t> out;
    const auto groups = CyclicComponents(starts, next);
    for (uint32_t g = 0; g < groups.size(); ++g)
        for (uint32_t n : groups[g]) out[n] = g;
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

std::vector<uint32_t> ShortestCycle(uint32_t node, const CycleSuccessors& next) {
    std::unordered_map<uint32_t, uint32_t> parent;  // the node that reached it; `node` for the first step
    std::deque<uint32_t> queue;
    std::vector<uint32_t> succ;
    next(node, &succ);
    for (uint32_t s : succ) {
        if (s == node) return {node};
        if (parent.emplace(s, node).second) queue.push_back(s);
    }
    while (!queue.empty()) {
        const uint32_t n = queue.front();
        queue.pop_front();
        succ.clear();
        next(n, &succ);
        for (uint32_t s : succ) {
            if (s == node) {
                std::vector<uint32_t> path;
                for (uint32_t at = n; at != node; at = parent[at]) path.push_back(at);
                path.push_back(node);
                std::reverse(path.begin(), path.end());
                return path;
            }
            if (parent.emplace(s, n).second) queue.push_back(s);
        }
    }
    return {};
}

// --- the record kinds -------------------------------------------------------------------------------------------------

const std::vector<CycleKind>& CycleKinds() {
    static const std::vector<CycleKind> kinds = {
        {"LVLI", "LVLI", "LEVELED_CYCLE", "X-LVLI-CYCLE", "LVLO", "leveled lists", "leveled list"},
        {"LVLN", "LVLI", "LEVELED_CYCLE", "X-LVLN-CYCLE", "LVLO", "leveled lists", "leveled list"},
        {"LVSP", "LVLI", "LEVELED_CYCLE", "X-LVSP-CYCLE", "LVLO", "leveled lists", "leveled list"},
        {"NPC_", "NPC_", "TEMPLATE_CYCLE", "X-NPC_-TPLT-CYCLE", "TPLT", "NPC_ templates", "NPC_ template chain"},
        {"WRLD", "WRLD", "WORLD_PARENT_CYCLE", "X-WRLD-WNAM-CYCLE", "WNAM", "world parents", "world parent chain"},
        {"LCTN", "LCTN", "LOCATION_PARENT_CYCLE", "X-LCTN-PNAM-CYCLE", "PNAM", "location parents", "location parent chain"},
        {"PERK", "PERK", "PERK_CHAIN_CYCLE", "X-PERK-NNAM-CYCLE", "NNAM", "perk chains", "perk next-perk chain"},
    };
    return kinds;
}

const CycleKind* CycleKindOf(const std::string& recordType) {
    for (const CycleKind& k : CycleKinds())
        if (recordType == k.type) return &k;
    return nullptr;
}

std::vector<const CycleKind*> CycleFamilies() {
    std::vector<const CycleKind*> out;
    for (const CycleKind& k : CycleKinds())
        if (std::strcmp(k.type, k.family) == 0) out.push_back(&k);
    return out;
}

CycleKind FamilyOf(const CycleKind& kind) {
    for (const CycleKind& k : CycleKinds())
        if (std::strcmp(k.type, kind.family) == 0) return k;
    return kind;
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
    const bool leveled = IsLeveled(type);
    const char* sig = kind->field;
    for (const SubView& s : parsed.subs) {
        const std::string name = SigText(s.sig);
        if (leveled) {
            if (name == "LVLD" && s.size >= 1) out->chanceNone = s.data[0];
            else if (name == "LVLF" && s.size >= 1) out->listFlags = s.data[0];
            else if (name == "LVLG" && s.size >= 4) out->chanceGlobal = U32At(s.data);
            else if (name == "LVLO" && s.size >= 12) {
                const uint32_t ref = U32At(s.data + 4);
                const uint16_t count = U16At(s.data + 8);
                if (ref == 0 || count == 0) continue;  // an entry of count 0 is never followed
                out->targets.push_back(ref);
                out->counts.push_back(count);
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

// --- a graph ----------------------------------------------------------------------------------------------------------

int CycleGraph::Found(uint32_t id) {
    int state = 0;
    Lookup(Norm(id), &state);
    return state;
}

void CycleGraph::Successors(const CycleKind& kind, uint16_t mask, uint32_t id, std::vector<uint32_t>* out) {
    int state = 0;
    const Editor::SeenList* form = Lookup(id, &state);
    if (!form || (form->flags & 0x20)) return;  // a deleted record holds no entries
    if (std::strcmp(kind.family, "WRLD") == 0 && !(form->useParent & mask)) return;
    for (uint32_t raw : form->entries) {
        const uint32_t to = Norm(raw);
        int ts = 0;
        const Editor::SeenList* t = Lookup(to, &ts);
        if (ts < 0) {
            unreadable_.insert(to);
            continue;
        }
        const CycleKind* tk = t ? CycleKindOf(t->type) : nullptr;
        if (!tk || std::strcmp(tk->family, kind.family) != 0) continue;
        out->push_back(to);
    }
}

CycleSuccessors CycleGraph::Edges(const CycleKind& kind, uint16_t mask) {
    return [this, &kind, mask](uint32_t n, std::vector<uint32_t>* out) { Successors(kind, mask, n, out); };
}

std::string CycleGraph::Name(uint32_t id) {
    int state = 0;
    const Editor::SeenList* f = Lookup(Norm(id), &state);
    return (f ? f->editorId : std::string()) + " [" + (f ? f->type : std::string("?")) + ":" + Key(id) + "]";
}

bool CycleGraph::Certain(const CycleKind& kind, const std::vector<uint32_t>& members) {
    if (!IsLeveled(kind.type)) return true;
    const std::unordered_set<uint32_t> in(members.begin(), members.end());
    for (uint32_t m : members) {
        int state = 0;
        const Editor::SeenList* list = Lookup(m, &state);
        if (!list) return false;
        if (list->chanceGlobal) {
            if (!GlobalIsZero(list->chanceGlobal)) return false;
        } else if (list->chanceNone != 0) {
            return false;
        }
        bool leads = false, other = false;
        for (uint32_t e : list->entries) {
            if (in.count(Norm(e))) leads = true;
            else other = true;
        }
        if (!leads) return false;
        if (list->listFlags != 0x04 && other) return false;
    }
    return true;
}

std::vector<CycleGroup> CycleGraph::Groups(const CycleKind& kindIn, const std::vector<uint32_t>& starts,
                                           const std::function<bool(const std::vector<uint32_t>&)>& keep,
                                           const std::function<bool(uint32_t)>& prefer) {
    const CycleKind& kind = FamilyOf(kindIn);
    std::vector<CycleGroup> out;
    std::map<std::vector<uint32_t>, size_t> index;  // sorted members -> place in out (a world group found under two bits)
    std::vector<uint16_t> pass = {0};
    if (std::strcmp(kind.family, "WRLD") == 0) pass.assign(std::begin(kWorldWalkBits), std::end(kWorldWalkBits));
    for (uint16_t mask : pass) {
        for (auto& members : CyclicComponents(starts, Edges(kind, mask))) {
            if (keep && !keep(members)) continue;
            if (pass.size() > 1) {
                std::vector<uint32_t> key = members;
                std::sort(key.begin(), key.end());
                auto [it, fresh] = index.emplace(std::move(key), out.size());
                if (!fresh) {
                    out[it->second].mask |= mask;
                    continue;
                }
            }
            CycleGroup g;
            g.members = std::move(members);
            g.mask = mask;
            out.push_back(std::move(g));
        }
    }
    for (CycleGroup& g : out) {
        g.certain = Certain(kind, g.members);
        uint32_t start = g.members.front();
        if (prefer) {
            for (uint32_t m : g.members)
                if (prefer(m)) {
                    start = m;
                    break;
                }
        }
        g.example = ExampleThrough(kind, g, start);
    }
    return out;
}

std::vector<uint32_t> CycleGraph::ExampleThrough(const CycleKind& kindIn, const CycleGroup& g, uint32_t start) {
    const CycleKind& kind = FamilyOf(kindIn);
    const std::unordered_set<uint32_t> in(g.members.begin(), g.members.end());
    const CycleSuccessors all = Edges(kind, g.mask ? static_cast<uint16_t>(g.mask & (~g.mask + 1)) : 0);
    std::vector<uint32_t> example = ShortestCycle(start, [&](uint32_t n, std::vector<uint32_t>* o) {
        std::vector<uint32_t> succ;
        all(n, &succ);
        for (uint32_t s : succ)
            if (in.count(s)) o->push_back(s);
    });
    if (example.empty()) example = {start};
    return example;
}

const CycleKind& CycleGraph::ReportKind(const std::vector<uint32_t>& members) {
    const CycleKind* first = nullptr;
    for (uint32_t m : members) {
        int st = 0;
        const Editor::SeenList* f = Lookup(Norm(m), &st);
        const CycleKind* k = f ? CycleKindOf(f->type) : nullptr;
        if (!k) continue;
        if (!first) first = k;
        if (std::strcmp(k->type, "LVSP") != 0) return *k;
    }
    return first ? *first : CycleKinds().front();
}

std::string CycleGraph::Chain(const std::vector<uint32_t>& c, size_t limit) {
    std::string chain;
    if (c.size() <= limit) {
        for (uint32_t n : c) chain += Name(n) + " -> ";
    } else {
        const size_t head = limit / 2, tail = 3;
        for (size_t i = 0; i < head; ++i) chain += Name(c[i]) + " -> ";
        chain += "... (" + std::to_string(c.size() - head - tail) + " more) -> ";
        for (size_t i = c.size() - tail; i < c.size(); ++i) chain += Name(c[i]) + " -> ";
    }
    return chain + Name(c.front());
}

std::string CycleGraph::Describe(const CycleKind& kind, const CycleGroup& g, const std::string& suffix, size_t limit) {
    const auto& c = g.example;
    const std::string chain = Chain(c, limit);
    std::string text = std::string(kind.what) + " cycle: " + chain + " (";
    if (g.members.size() == c.size()) {
        text += std::to_string(c.size()) + (c.size() == 1 ? " form" : " forms");
    } else {
        text += "a group of " + std::to_string(g.members.size()) + " forms that reach one another, the shortest cycle shown (" +
                std::to_string(c.size()) + (c.size() == 1 ? " form" : " forms") + "); members: ";
        const size_t shown = std::min(g.members.size(), limit);
        for (size_t i = 0; i < shown; ++i) text += (i ? ", " : "") + Name(g.members[i]);
        if (g.members.size() > shown) text += ", ... (" + std::to_string(g.members.size() - shown) + " more)";
    }
    return text + (suffix.empty() ? "" : ", " + suffix) + ")";
}

// --- the walker -------------------------------------------------------------------------------------------------------

CycleWalker::CycleWalker(Editor& ed) : ed_(ed), self_(static_cast<uint32_t>(ed.masters().size())) {}

uint32_t CycleWalker::Norm(uint32_t id) const { return (id >> 24) >= self_ ? (self_ << 24 | (id & 0xFFFFFF)) : id; }

const Editor::SeenList* CycleWalker::Lookup(uint32_t id, int* state) {
    auto [it, fresh] = cache_.try_emplace(id);
    if (fresh) {
        // Without the masters' files a master's form is not looked for (it would be "no such record").
        if ((id >> 24) < self_ && ed_.dataFolder().empty() && !ed_.document().Find(id)) it->second.found = -1;
        else it->second.found = ed_.SeenListOf(id, &it->second.list);
    }
    *state = it->second.found;
    return it->second.found == 1 ? &it->second.list : nullptr;
}

const Editor::SeenList* CycleWalker::Form(uint32_t id) {
    int state = 0;
    return Lookup(Norm(id), &state);
}

std::string CycleWalker::Key(uint32_t id) { return ed_.FormKeyOf(Norm(id)); }

bool CycleWalker::GlobalIsZero(uint32_t global) {
    Editor::Located at;
    if (ed_.Locate(global, &at) != 1 || !at.doc) return false;
    const Node* n = at.doc->At(at.path);
    if (!n || n->isGroup || SigText(n->sig()) != "GLOB") return false;
    Bytes scratch;
    const uint8_t* body;
    size_t size;
    if (!Document::PlainBody(*n, &scratch, &body, &size)) return false;
    for (const SubView& s : ParseBody(body, size).subs) {
        if (SigText(s.sig) == "FLTV" && s.size >= 4) {
            float v;
            std::memcpy(&v, s.data, 4);
            return v == 0.0f;
        }
    }
    return false;
}

std::vector<CycleGroup> CycleWalker::OwnGroups(const CycleKind& kind, const std::vector<uint32_t>& starts) {
    return Groups(kind, starts, [&](const std::vector<uint32_t>& members) {
        for (uint32_t m : members) {
            const Editor::SeenList* f = Form(m);
            if (f && f->own) return true;
        }
        return false;
    }, [&](uint32_t m) {
        const Editor::SeenList* f = Form(m);
        return f && f->own;
    });
}

// --- the load order -----------------------------------------------------------------------------------------------------

bool LoadOrderGraph::ReadOrder(const std::wstring& pluginsTxt, const std::wstring& dir, std::vector<std::string>* names, std::string* error) {
    // build-db's load order (db_build.h): base masters, Skyrim.ccc, the starred plugins.txt lines, masters first.
    BuildOptions o;
    o.data = dir;
    o.loadOrderFile = pluginsTxt;
    error->clear();
    *names = LoadOrder(o, nullptr, error);
    return error->empty();
}

namespace {
std::wstring WidenUtf8(const std::string& s) {
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    std::wstring w(static_cast<size_t>(n > 0 ? n - 1 : 0), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, w.data(), n);
    return w;
}
}  // namespace

std::unique_ptr<LoadOrderGraph> LoadOrderGraph::Build(const std::vector<std::string>& names, const std::wstring& dir, std::vector<std::string>* notes) {
    std::unique_ptr<LoadOrderGraph> g(new LoadOrderGraph());
    const auto& kinds = CycleKinds();
    g->order_.assign(kinds.size(), {});
    g->groups_.assign(kinds.size(), {});
    g->groupsDone_.assign(kinds.size(), false);
    std::unordered_map<std::string, bool> light;  // lower name -> light master
    std::vector<std::string> missing, unreadable;
    std::vector<bool> seenForm;
    for (const std::string& name : names) {
        const std::filesystem::path path = std::filesystem::path(dir) / WidenUtf8(name);
        std::error_code ec;
        if (!std::filesystem::exists(path, ec)) {
            missing.push_back(name);
            continue;
        }
        std::string err;
        auto doc = Document::Open(path.wstring(), &err);
        if (!doc) {
            unreadable.push_back(name + ": " + err);
            continue;
        }
        g->pluginNames_.push_back(name);
        g->pluginLower_.push_back(Lower(name));
        const std::string lowName = Lower(name);
        const std::vector<std::string> masters = MastersOfDocument(*doc);
        const bool isLight = (lowName.size() > 4 && lowName.compare(lowName.size() - 4, 4, ".esl") == 0) || (doc->tes4()->flags() & 0x200) != 0;
        light[lowName] = isLight;
        // A FormID as this plugin stores it -> the form's id in the graph (owner file and object ID).
        auto idOf = [&](uint32_t stored) {
            const uint32_t h = stored >> 24;
            const std::string& owner = h < masters.size() ? masters[h] : name;
            const std::string lowOwner = Lower(owner);
            auto lt = light.find(lowOwner);
            const uint32_t obj = stored & ((lt != light.end() && lt->second) ? 0xFFF : 0xFFFFFF);
            const std::string key = lowOwner + ":" + Hex6(obj);
            auto [it, fresh] = g->ids_.try_emplace(key, static_cast<uint32_t>(g->display_.size()));
            if (fresh) g->display_.push_back(owner + ":" + Hex6(obj));
            return it->second;
        };
        for (const auto& top : doc->root().children) {
            if (!top->isGroup || top->groupType() != 0) continue;
            char label[5] = {0, 0, 0, 0, 0};
            const uint32_t l = top->groupLabel();
            for (int i = 0; i < 4; ++i) label[i] = static_cast<char>(l >> (8 * i));
            const CycleKind* kind = CycleKindOf(label);
            if (!kind) continue;
            const CycleKind family = FamilyOf(*kind);
            size_t ki = 0;  // the family's row of the table
            for (size_t q = 0; q < kinds.size(); ++q)
                if (std::strcmp(kinds[q].type, family.type) == 0) {
                    ki = q;
                    break;
                }
            for (const auto& rec : top->children) {
                if (rec->isGroup) continue;
                CycleFields cf;
                if (!ReadCycleFields(*rec, &cf)) continue;
                const uint32_t id = idOf(rec->formId());
                Editor::SeenList f;
                f.type = kind->type;
                f.editorId = Editor::EditorIdOfRecord(*rec);
                f.flags = rec->flags();
                f.own = false;
                f.chanceNone = cf.chanceNone;
                f.listFlags = cf.listFlags;
                f.useParent = cf.useParent;
                f.chanceGlobal = cf.chanceGlobal ? idOf(cf.chanceGlobal) + 1 : 0;  // unresolved here: any global means "not certain"
                f.plugin = name;
                for (size_t i = 0; i < cf.targets.size(); ++i) {
                    f.entries.push_back(idOf(cf.targets[i]));
                    if (i < cf.counts.size()) f.counts.push_back(cf.counts[i]);
                }
                if (id >= seenForm.size()) seenForm.resize(id + 1, false);
                if (!seenForm[id]) {
                    seenForm[id] = true;
                    g->order_[ki].push_back(id);
                }
                g->forms_[id] = std::move(f);
            }
        }
    }
    if (notes) {
        if (!missing.empty()) notes->push_back(std::to_string(missing.size()) + " plugin(s) of the load order have no file in the data folder (first: " + missing.front() + ")");
        for (const auto& u : unreadable) notes->push_back("load order: not read: " + u);
    }
    return g;
}

uint32_t LoadOrderGraph::FirstOf(const CycleGroup& g, const std::string& plugin) {
    const std::string low = Lower(plugin);
    for (uint32_t m : g.members) {
        int st = 0;
        const Editor::SeenList* f = Lookup(m, &st);
        if (f && Lower(f->plugin) == low) return m;
    }
    return g.members.front();
}

bool LoadOrderGraph::Has(const std::string& plugin) const {
    return std::find(pluginLower_.begin(), pluginLower_.end(), Lower(plugin)) != pluginLower_.end();
}

const Editor::SeenList* LoadOrderGraph::Lookup(uint32_t id, int* state) {
    auto it = forms_.find(id);
    *state = it == forms_.end() ? 0 : 1;
    return it == forms_.end() ? nullptr : &it->second;
}

std::string LoadOrderGraph::Key(uint32_t id) { return id < display_.size() ? display_[id] : std::string("?"); }

std::vector<std::pair<size_t, const CycleGroup*>> LoadOrderGraph::GroupsOf(const std::string& plugin) {
    const auto& kinds = CycleKinds();
    const std::string low = Lower(plugin);
    std::vector<std::pair<size_t, const CycleGroup*>> out;
    for (size_t k = 0; k < kinds.size(); ++k) {
        if (std::strcmp(kinds[k].type, kinds[k].family) != 0) continue;
        if (!groupsDone_[k]) {
            groups_[k] = Groups(kinds[k], order_[k], nullptr);
            for (CycleGroup& g : groups_[k]) {
                std::set<std::string> have;
                for (uint32_t m : g.members) {
                    int st = 0;
                    if (const Editor::SeenList* f = Lookup(m, &st)) have.insert(f->plugin);
                }
                for (const std::string& p : pluginNames_)
                    if (have.count(p)) g.plugins.push_back(p);
            }
            groupsDone_[k] = true;
        }
        for (const CycleGroup& g : groups_[k])
            for (const std::string& p : g.plugins)
                if (Lower(p) == low) {
                    out.emplace_back(k, &g);
                    break;
                }
    }
    return out;
}

// --- what the game does -------------------------------------------------------------------------------------------------

std::string CycleGameText(const CycleKind& kind, bool certain, uint16_t mask) {
    const std::string type = kind.type;
    if (type == "LVSP") {
        return "no crash found in the game code; the list can never resolve: every pick leads back into the loop, so no spell can come out of "
               "these lists (no evaluator of spell lists has been found in the game, so the loop may never be walked)";
    }
    if (type == "LVLI" || type == "LVLN") {
        if (!certain) {
            return "a roll can lead the game back into the same list, but another entry, or the chance of nothing, ends the loop: not a "
                   "certain crash. It skews the odds of every list in the loop (and a long run of bad rolls is a deep recursion)";
        }
        std::string who = type == "LVLI" ? "as soon as a container or actor that uses one of these lists is set up"
                                         : "as soon as a placed actor whose base takes one of these lists as its template is set up";
        return "no roll can leave the loop (chance none is 0, and every list in it uses all its entries or only has entries that lead back "
               "into it): the game evaluates it without end and crashes (stack overflow) " +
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
