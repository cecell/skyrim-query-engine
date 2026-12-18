#include "platform/platform.h"
#include "platform/fs.h"
#include "bashed_patch.h"
#include "side_files.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <thread>
#include <unordered_map>

#include "db_build.h"
#include "plugin.h"
#include "pattern_value.h"

namespace skqe::bashpatch {

namespace fs = std::filesystem;
using bashtags::Mode;
using bashtags::Rule;
using recdiff::SigMap;

namespace {

std::string Lower(std::string s) {
    for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::wstring Widen(const std::string& s) {
    std::wstring w;
    for (unsigned char c : s) w += static_cast<wchar_t>(c);  // file names here are plain ASCII or 1252
    return w;
}

std::string Join(const std::vector<std::string>& v, const char* sep) {
    std::string s;
    for (size_t i = 0; i < v.size(); ++i) s += (i ? sep : "") + v[i];
    return s;
}

const std::map<std::string, std::string>& TagImporters() {
    static const std::map<std::string, std::string> m = [] {
        std::map<std::string, std::string> r;
        for (const char* t : {"Actors.ACBS", "Actors.AIData", "Actors.RecordFlags", "Actors.Stats", "Actors.CombatStyle", "Actors.DeathItem", "Actors.Voice",
                              "NPC.AIPackageOverrides", "NPC.AttackRace", "NPC.Class", "NPC.CrimeFaction", "NPC.DefaultOutfit", "NPC.Race"})
            r[t] = "Actors";
        r["Actors.AIPackages"] = r["Actors.AIPackagesForceAdd"] = "Actors.AIPackages";
        r["Actors.Factions"] = "Actors.Factions";  // the single tag of version 315 (data/bash_tags_wb315.csv)
        for (const char* t : {"Actors.Factions.Add", "Actors.Factions.Change", "Actors.Factions.Remove"}) r[t] = "Actors.Factions";
        for (const char* t : {"NPC.Perks.Add", "NPC.Perks.Change", "NPC.Perks.Remove"}) r[t] = "Actors.Perks";
        r["Actors.Spells"] = r["Actors.SpellsForceAdd"] = "Actors.Spells";
        for (const char* t : {"C.Acoustic", "C.Climate", "C.Encounter", "C.ForceHideLand", "C.ImageSpace", "C.Light", "C.Location", "C.LockList", "C.MiscFlags",
                              "C.Music", "C.Name", "C.Owner", "C.RecordFlags", "C.Regions", "C.SkyLighting", "C.Water"})
            r[t] = "Cells";
        r["EffectStats"] = "EffectStats";
        r["EnchantmentStats"] = "EnchantmentStats";
        r["Enchantments"] = "Enchantments";
        r["Graphics"] = "Graphics";
        for (const char* t : {"Invent.Add", "Invent.Change", "Invent.Remove"}) r[t] = "Inventory";
        r["Keywords"] = "Keywords";
        r["Names"] = "Names";
        r["ObjectBounds"] = "ObjectBounds";
        for (const char* t : {"Outfits.Add", "Outfits.Remove"}) r[t] = "Outfits";
        for (const char* t : {"R.Body-Size-F", "R.Body-Size-M", "R.Description", "R.Skills", "R.Stats", "R.Voice-F", "R.Voice-M"}) r[t] = "Races";
        r["R.AddSpells"] = r["R.ChangeSpells"] = "Races.Spells";
        for (const char* t : {"Relations.Add", "Relations.Change", "Relations.Remove"}) r[t] = "Relations";
        r["Sound"] = "Sounds";
        r["SpellStats"] = "SpellStats";
        r["Text"] = "Text";
        r["Stats"] = "Stats";
        r["Destructible"] = "Destructible";
        r["Delev"] = r["Relev"] = "LeveledLists";
        return r;
    }();
    return m;
}

}  // namespace

bool PatchOmitsField(const std::string& type, const std::string& field, const recdiff::SigMap& record) {
    if (type != "CELL" || field != "XCLW") return false;
    for (const auto& v : recdiff::Pick(record, "DATA.flags")) {
        if (v.kind() == Value::Kind::List && !v.Items().empty()) return v.Items()[0].kind() == Value::Kind::Int && (v.Items()[0].AsInt() & 1);
        if (v.kind() == Value::Kind::Int || v.kind() == Value::Kind::Bool) return (v.AsInt() & 1) != 0;
    }
    return false;
}

const std::vector<std::string>& ImporterNames() {
    static const std::vector<std::string> v = {"Actors", "Actors.AIPackages", "Actors.Factions", "Actors.Perks", "Actors.Spells", "Cells", "EffectStats",
                                               "EnchantmentStats", "Enchantments", "Graphics", "Inventory", "Keywords", "Names", "ObjectBounds", "Outfits",
                                               "Races", "Races.Spells", "Relations", "Sounds", "SpellStats", "Text", "Stats", "Destructible", "LeveledLists"};
    return v;
}

std::string ImporterOfTag(const std::string& tag) {
    auto it = TagImporters().find(tag);
    return it == TagImporters().end() ? std::string() : it->second;
}

bool LoadConfigJson(const std::string& text, Config* cfg, std::string* error) {
    Value root;
    if (!ParseJson(text, &root, error)) return false;
    if (root.kind() != Value::Kind::Map) {
        *error = "the config is not a JSON object";
        return false;
    }
    auto strings = [](const Value* v, std::vector<std::string>* out) {
        if (v && v->kind() == Value::Kind::List)
            for (const auto& i : v->Items())
                if (i.IsString()) out->push_back(i.AsString());
    };
    strings(root.Find("loadOrder"), &cfg->loadOrder);
    strings(root.Find("allOrder"), &cfg->allOrder);
    if (const Value* t = root.Find("tags"); t && t->kind() == Value::Kind::Map)
        for (const auto& m : t->Members()) {
            std::vector<std::string> v;
            strings(&m.second, &v);
            cfg->tags[Lower(m.first)] = std::set<std::string>(v.begin(), v.end());
        }
    if (const Value* t = root.Find("importers"); t && t->kind() == Value::Kind::Map)
        for (const auto& m : t->Members()) {
            cfg->importers.insert(m.first);
            std::vector<std::string> v;
            if (m.second.kind() == Value::Kind::Map && m.second.Find("sources")) {
                strings(m.second.Find("sources"), &v);
                cfg->sources[m.first] = v;
            }
        }
    std::vector<std::string> ex;
    strings(root.Find("excluded"), &ex);
    for (auto& e : ex) cfg->excluded.insert(Lower(e));
    if (const Value* v = root.Find("winnerOnly")) cfg->winnerOnly = v->AsBool();
    if (const Value* v = root.Find("carryCompression")) cfg->carryCompression = v->AsBool();
    if (const Value* v = root.Find("mergers315")) cfg->mergers315 = v->AsBool();
    return true;
}

// ---- the predictor ---------------------------------------------------------------------------------------------------

namespace {

constexpr uint32_t kCompressed = 0x00040000u;

struct SlotAcc {
    std::string importer, tag, field, source;
    int bit = 0;
    Mode mode = Mode::Default;
    std::vector<Value> value;
};

struct DeltaAcc {
    std::string source;  // lower case plugin name
    // version 315: the keys removed, the entries added (new keys) and the entries changed (same key, different entry)
    bool v315 = false;
    std::set<std::string> removeKeys;
    std::vector<Value> addEntries, changeEntries;
    std::vector<Value> removed;
    std::vector<std::pair<Value, int>> added;
    std::vector<std::pair<Value, Value>> changed;
    bool useRemoved = false, useAdded = false, useChanged = false;
};

struct ListAcc {
    std::string importer, field, addTag, changeTag, removeTag;
    std::vector<DeltaAcc> deltas;
};

struct MergedAcc {  // actor spells and AI packages
    std::string importer, tag, field;
    bool exists = false;
    std::vector<Value> merged, deleted;
    std::vector<std::string> sources;
};

struct RaceSpellsAcc {
    bool hasOverride = false;
    std::vector<Value> override, add;
    std::vector<std::string> sources;
};

struct RecAcc {
    std::string type;
    std::map<std::string, SlotAcc> slots;  // tag|field|bit
    std::map<std::string, ListAcc> lists;  // importer|field
    std::map<std::string, MergedAcc> merged;
    RaceSpellsAcc race;
};

bool IsListMode(Mode m) { return m == Mode::EntryAdd || m == Mode::EntryRemove || m == Mode::EntryChange; }

std::string SlotKey(const std::string& tag, const std::string& field, int bit) { return tag + "|" + field + "|" + std::to_string(bit); }

bool ContainsValue(const std::vector<Value>& v, const Value& x) {
    for (const auto& i : v)
        if (recdiff::SameValue(i, x)) return true;
    return false;
}

int IndexOfValue(const std::vector<Value>& v, const Value& x) {
    for (size_t i = 0; i < v.size(); ++i)
        if (recdiff::SameValue(v[i], x)) return static_cast<int>(i);
    return -1;
}

// What the merge engine calls the entries of a source against the effective master list: removed (master entries the source lacks), added
// (each with how many entries of its key the source has) and changed (master entry, source entry).
void EntriesDiff(const std::vector<Value>& masterEntries, const std::vector<Value>& modEntries, DeltaAcc* d) {
    std::vector<Value> removed = masterEntries;
    std::vector<Value> fresh;
    for (const auto& e : modEntries) {
        const int i = IndexOfValue(removed, e);
        if (i >= 0) removed.erase(removed.begin() + i);
        else fresh.push_back(e);
    }
    std::map<std::string, int> counts;
    for (const auto& e : modEntries) ++counts[bashtags::EntryKey(e)];
    for (const auto& e : fresh) {
        const std::string k = bashtags::EntryKey(e);
        int at = -1;
        for (size_t i = 0; i < removed.size(); ++i)
            if (bashtags::EntryKey(removed[i]) == k) {
                at = static_cast<int>(i);
                break;
            }
        if (at >= 0) {
            d->changed.push_back({removed[at], e});
            removed.erase(removed.begin() + at);
        } else {
            d->added.push_back({e, counts[k]});
        }
    }
    d->removed = std::move(removed);
}

// Removals (an equal entry, else the first with the key), changes in place, then additions up to the source's count of the key.
std::vector<Value> MergeDelta(const DeltaAcc& d, std::vector<Value> entries) {
    auto find = [&](const Value& e) -> int {
        const int i = IndexOfValue(entries, e);
        if (i >= 0) return i;
        const std::string k = bashtags::EntryKey(e);
        for (size_t j = 0; j < entries.size(); ++j)
            if (bashtags::EntryKey(entries[j]) == k) return static_cast<int>(j);
        return -1;
    };
    if (d.useRemoved)
        for (const auto& old : d.removed) {
            const int i = find(old);
            if (i >= 0) entries.erase(entries.begin() + i);
        }
    if (d.useChanged)
        for (const auto& c : d.changed) {
            const int i = find(c.first);
            if (i >= 0) entries[static_cast<size_t>(i)] = c.second;
        }
    if (d.useAdded) {
        std::map<std::string, int> counts;
        for (const auto& e : entries) ++counts[bashtags::EntryKey(e)];
        for (const auto& a : d.added) {
            int& n = counts[bashtags::EntryKey(a.first)];
            if (n < a.second) {
                entries.push_back(a.first);
                ++n;
            }
        }
    }
    return entries;
}

// Version 315: removals by key, changes by key (the old entry leaves, the new one goes to the end), additions when the key is not there yet.
std::vector<Value> Merge315(const DeltaAcc& d, std::vector<Value> entries) {
    if (d.useRemoved && !d.removeKeys.empty()) {
        std::vector<Value> keep;
        for (auto& e : entries)
            if (!d.removeKeys.count(bashtags::EntryKey(e))) keep.push_back(std::move(e));
        entries = std::move(keep);
    }
    if (d.useChanged && !d.changeEntries.empty()) {
        std::vector<Value> drop, add;
        for (const auto& c : d.changeEntries) {
            const std::string k = bashtags::EntryKey(c);
            for (const auto& cur : entries)
                if (bashtags::EntryKey(cur) == k) {
                    drop.push_back(cur);
                    add.push_back(c);
                    break;
                }
        }
        if (!drop.empty()) {
            std::vector<Value> keep;
            for (auto& e : entries)
                if (!ContainsValue(drop, e)) keep.push_back(std::move(e));
            for (auto& a : add) keep.push_back(std::move(a));
            entries = std::move(keep);
        }
    }
    if (d.useAdded && !d.addEntries.empty()) {
        std::set<std::string> have;
        for (const auto& e : entries) have.insert(bashtags::EntryKey(e));
        for (const auto& a : d.addEntries)
            if (!have.count(bashtags::EntryKey(a))) entries.push_back(a);
    }
    return entries;
}

// The version 315 delta of a source's entries against the effective master entries.
void Diff315(const std::vector<Value>& master, const std::vector<Value>& mod, DeltaAcc* d) {
    d->v315 = true;
    std::set<std::string> mk, ok;
    for (const auto& e : master) mk.insert(bashtags::EntryKey(e));
    for (const auto& e : mod) ok.insert(bashtags::EntryKey(e));
    for (const auto& k : mk)
        if (!ok.count(k)) d->removeKeys.insert(k);
    for (const auto& e : mod) {
        const std::string k = bashtags::EntryKey(e);
        if (!mk.count(k)) d->addEntries.push_back(e);
        else if (!ContainsValue(master, e)) d->changeEntries.push_back(e);
    }
}

// Inserts `item` (position `index` in `src`) into `merged` next to the nearest neighbour of the source list that merged already has.
void InsertByNeighbour(std::vector<Value>* merged, const std::vector<Value>& src, size_t index, const Value& item) {
    if (index == 0) {
        merged->insert(merged->begin(), item);
    } else if (index + 1 == src.size()) {
        merged->push_back(item);
    } else {
        bool done = false;
        for (size_t i = index; i-- > 0 && !done;) {
            const int at = IndexOfValue(*merged, src[i]);
            if (at >= 0) merged->insert(merged->begin() + at + 1, item), done = true;
        }
        for (size_t i = index + 1; i < src.size() && !done; ++i) {
            const int at = IndexOfValue(*merged, src[i]);
            if (at >= 0) merged->insert(merged->begin() + at, item), done = true;
        }
    }
}

// One source's spell (or AI package) list against one older master's list, merged into what the earlier sources made.
void MergeByPosition(MergedAcc* acc, const std::vector<Value>& temp, const std::vector<Value>& masterList, bool forceAdd) {
    std::vector<Value> deleted;
    for (const auto& m : masterList)
        if (!ContainsValue(temp, m)) deleted.push_back(m);
    if (!acc->exists) {
        acc->exists = true;
        acc->merged = temp;
        acc->deleted = deleted;
        return;
    }
    for (const auto& d : deleted) {
        const int at = IndexOfValue(acc->merged, d);
        if (at >= 0) acc->merged.erase(acc->merged.begin() + at);
        acc->deleted.push_back(d);
    }
    if (acc->merged.empty()) {
        for (const auto& s : temp) {
            if (ContainsValue(acc->deleted, s) && !forceAdd) continue;
            acc->merged.push_back(s);
        }
        return;
    }
    for (size_t index = 0; index < temp.size(); ++index) {
        const Value& item = temp[index];
        const int dex = IndexOfValue(acc->merged, item);
        if (dex < 0) {
            if (forceAdd || !ContainsValue(acc->deleted, item)) InsertByNeighbour(&acc->merged, temp, index, item);
            continue;
        }
        if (static_cast<int>(index) == dex || temp.size() - index == acc->merged.size() - static_cast<size_t>(dex)) continue;
        acc->merged.erase(acc->merged.begin() + dex);
        InsertByNeighbour(&acc->merged, temp, index, item);
    }
}

// The importer of graphics decides whether a record is written with a looser comparison than the master test: strings are equal ignoring case,
// and a model group ("MODL+MODS") is its path alone, ignoring case.
bool GraphicsEqual(const std::string& field, const std::vector<Value>& a, const std::vector<Value>& b) {
    auto lower = [](std::string x) {
        for (auto& c : x) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return x;
    };
    auto same = [&](const Value& x, const Value& y) {
        if (x.IsString() && y.IsString()) return lower(x.AsString()) == lower(y.AsString());
        return recdiff::SameValue(x, y);
    };
    if (field.find('+') != std::string::npos) {
        const std::string sig = field.substr(0, 4);
        auto paths = [&](const std::vector<Value>& v) {
            std::vector<Value> out;
            for (const auto& x : v)
                if (x.kind() == Value::Kind::List && x.Items().size() == 2 && x.Items()[0].IsString() && x.Items()[0].AsString() == sig) out.push_back(x.Items()[1]);
            return out;
        };
        const auto pa = paths(a), pb = paths(b);
        if (pa.size() != pb.size()) return false;
        for (size_t i = 0; i < pa.size(); ++i)
            if (!same(pa[i], pb[i])) return false;
        return true;
    }
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i)
        if (!same(a[i], b[i])) return false;
    return true;
}

struct Interner {
    std::unordered_map<std::string, uint32_t> ids;
    uint32_t Add(const std::string& s) { return ids.emplace(s, static_cast<uint32_t>(ids.size())).first->second; }
    int Find(const std::string& s) const {
        auto it = ids.find(s);
        return it == ids.end() ? -1 : static_cast<int>(it->second);
    }
};

bool SplitKey(const std::string& key, std::string* owner, uint32_t* id) {
    const size_t c = key.rfind(':');
    if (c == std::string::npos || key.size() != c + 7) return false;
    *owner = key.substr(0, c);
    *id = static_cast<uint32_t>(std::strtoul(key.c_str() + c + 1, nullptr, 16));
    return true;
}

const Record* FindByKey(const Plugin& p, const std::string& owner, uint32_t id) {
    const auto names = p.mastersUtf8();
    for (size_t i = 0; i < names.size(); ++i)
        if (Lower(names[i]) == owner) return p.Find((static_cast<uint32_t>(i) << 24) | id);
    if (Lower(p.nameUtf8()) == owner) return p.Find((static_cast<uint32_t>(names.size()) << 24) | id);
    return nullptr;
}

std::string EdidOf(const SigMap& m) {
    auto e = m.find("EDID");
    return e != m.end() && !e->second.empty() && e->second[0].IsString() ? e->second[0].AsString() : std::string();
}

}  // namespace

struct Predictor::Impl {
    const PatternCatalog& cat;
    const bashtags::Table& table;
    Config cfg;
    std::map<std::string, size_t> lo;  // lower plugin name -> load order position
    std::mutex mu;
    std::map<std::string, std::shared_ptr<Plugin>> cache;
    std::map<std::string, std::unique_ptr<bashtags::Table>> subsets;
    std::map<std::string, RecAcc> acc;
    std::map<std::string, RecordPrediction> out;
    std::map<std::string, int> winnerIdx;  // key -> load order position (-1: none)
    Stats stats;
    std::vector<std::string> messages;
    std::set<std::string> activeNames;
    std::set<std::string> incomplete;  // sources with a master that could not be read
    std::vector<std::string> cand;  // the plugins a record's winning copy may come from, in order: the active ones and the importers' sources

    Impl(const PatternCatalog& c, const bashtags::Table& t, Config g) : cat(c), table(t), cfg(std::move(g)) {
        for (size_t i = 0; i < cfg.loadOrder.size(); ++i) lo[Lower(cfg.loadOrder[i])] = i;
        for (const auto& n : cfg.loadOrder) activeNames.insert(Lower(n));
        std::map<std::string, std::set<std::string>> t2;
        for (auto& e : cfg.tags) t2[Lower(e.first)] = e.second;
        cfg.tags = std::move(t2);
    }

    std::shared_ptr<Plugin> Get(const std::string& lowerName) {
        {
            std::lock_guard<std::mutex> g(mu);
            auto it = cache.find(lowerName);
            if (it != cache.end()) return it->second;
        }
        std::string err;
        std::wstring path = cfg.data;
        if (!path.empty() && path.back() != L'\\' && path.back() != L'/') path += platform::kSep;
        path += Widen(lowerName);
        std::shared_ptr<Plugin> p = Plugin::Open(path, cat, &err);
        std::lock_guard<std::mutex> g(mu);
        if (!p) messages.push_back(lowerName + ": " + err);
        else ++stats.pluginsOpened;
        cache[lowerName] = p;
        return p;
    }

    const bashtags::Table* SubsetFor(const std::set<std::string>& tags) {
        std::string k;
        for (const auto& t : tags) k += t + ";";
        auto it = subsets.find(k);
        if (it == subsets.end()) it = subsets.emplace(k, std::make_unique<bashtags::Table>(table.Subset(tags))).first;
        return it->second.get();
    }

    bool Scan(std::string* error);
    void FindWinners(const std::set<std::string>& extra);
    void Build();
};

Predictor::Predictor(const PatternCatalog& catalog, const bashtags::Table& table, Config cfg) : impl_(new Impl(catalog, table, std::move(cfg))) {}
Predictor::~Predictor() = default;
const std::map<std::string, RecordPrediction>& Predictor::records() const { return impl_->out; }
const Stats& Predictor::stats() const { return impl_->stats; }
const std::vector<std::string>& Predictor::messages() const { return impl_->messages; }
const Config& Predictor::config() const { return impl_->cfg; }

bool Predictor::Winner(const std::string& key, std::string* plugin, SigMap* copy) const {
    Impl& I = *impl_;
    auto it = I.winnerIdx.find(key);
    if (it == I.winnerIdx.end() || it->second < 0) return false;
    const std::string name = I.cand[static_cast<size_t>(it->second)];
    std::shared_ptr<Plugin> p = I.Get(name);
    std::string owner;
    uint32_t id;
    if (!p || !SplitKey(key, &owner, &id)) return false;
    const Record* r = FindByKey(*p, owner, id);
    if (!r || !recdiff::Decode(*p, *r, copy)) return false;
    *plugin = I.cand[static_cast<size_t>(it->second)];
    return true;
}

namespace {

// What one plugin does for one importer.
struct Plan {
    std::string importer;
    std::set<std::string> tags;               // the plugin's tags of this importer
    const bashtags::Table* flat = nullptr;    // the plain rules (default, equivalent, flag bits)
    bool spells = false, ai = false, forceSpells = false, forceAi = false, raceAdd = false, raceChange = false;
    std::set<std::string> types;              // record types with a rule here
    std::map<std::string, std::vector<const Rule*>> listRules;  // type -> entry rules
};

}  // namespace

bool Predictor::Impl::Scan(std::string* error) {
    // The importers that ran and their sources.
    std::map<std::string, std::set<std::string>> srcs;
    for (const auto& imp : ImporterNames()) {
        if (!cfg.importers.empty() && !cfg.importers.count(imp)) continue;
        if (imp == "LeveledLists") continue;
        std::set<std::string>& s = srcs[imp];
        auto it = cfg.sources.find(imp);
        if (it != cfg.sources.end()) {
            for (const auto& n : it->second) s.insert(Lower(n));
        } else {
            for (const auto& e : cfg.tags)
                for (const auto& t : e.second)
                    if (ImporterOfTag(t) == imp) s.insert(e.first);
        }
    }
    // The plugins to read, in load order.
    std::set<std::string> want;
    for (auto& e : srcs)
        for (auto& n : e.second) want.insert(n);
    std::vector<std::string> order;
    {
        // the order of the load order file (inactive plugins included); a source it does not list reads last
        std::set<std::string> placed;
        for (const auto& n : cfg.allOrder.empty() ? cfg.loadOrder : cfg.allOrder)
            if (want.count(Lower(n)) && !cfg.excluded.count(Lower(n)) && placed.insert(Lower(n)).second) order.push_back(Lower(n));
        for (const auto& n : want)
            if (!cfg.excluded.count(n) && placed.insert(n).second) order.push_back(n);
    }
    stats.sourcePlugins = order.size();

    for (const std::string& pn : order) {
        // Plans.
        std::vector<Plan> plans;
        const auto& applied = cfg.tags[pn];
        for (const auto& imp : ImporterNames()) {
            auto si = srcs.find(imp);
            if (si == srcs.end() || !si->second.count(pn)) continue;
            Plan pl;
            pl.importer = imp;
            for (const auto& t : applied)
                if (ImporterOfTag(t) == imp) pl.tags.insert(t);
            if (pl.tags.empty()) continue;
            std::set<std::string> flatTags;
            for (const auto& t : pl.tags) {
                if (t == "Actors.Spells") pl.spells = true;
                else if (t == "Actors.SpellsForceAdd") pl.forceSpells = true;
                else if (t == "Actors.AIPackages") pl.ai = true;
                else if (t == "Actors.AIPackagesForceAdd") pl.forceAi = true;
                else if (t == "R.AddSpells") pl.raceAdd = true;
                else if (t == "R.ChangeSpells") pl.raceChange = true;
                else flatTags.insert(t);
            }
            std::set<std::string> flat;
            for (const auto& r : table.rules()) {
                if (!pl.tags.count(r.tag)) continue;
                if (IsListMode(r.mode)) {
                    pl.listRules[r.record].push_back(&r);
                    pl.types.insert(r.record);
                } else if (r.mode == Mode::Default || r.mode == Mode::FlagBits || r.mode == Mode::Equivalent) {
                    flat.insert(r.tag);
                    pl.types.insert(r.record);
                } else if (r.mode == Mode::Winner || r.mode == Mode::PossibleAdd) {
                    pl.types.insert(r.record);
                }
            }
            if (!flat.empty()) pl.flat = SubsetFor(flat);
            plans.push_back(std::move(pl));
        }
        if (plans.empty()) continue;
        std::shared_ptr<Plugin> Pp = Get(pn);
        if (!Pp) {
            ++stats.skippedUnreadable;
            continue;
        }
        const Plugin& P = *Pp;
        const auto rawMasters = P.masters();
        const auto names = P.mastersUtf8();
        const size_t M = rawMasters.size();
        std::vector<std::shared_ptr<Plugin>> mp(M);
        std::set<std::string> masterSet;
        for (size_t i = 0; i < M; ++i) {
            masterSet.insert(Lower(names[i]));
            if (cfg.excluded.count(Lower(names[i]))) continue;
            mp[i] = Get(Lower(names[i]));
        }
        for (size_t i = 0; i < M; ++i)
            if (!mp[i]) {
                incomplete.insert(pn);
                messages.push_back("source " + pn + ": master " + names[i] + " could not be read (its predictions are marked)");
            }
        std::vector<std::vector<int>> idxIn(M, std::vector<int>(M, -1));
        for (size_t j = 0; j < M; ++j) {
            if (!mp[j]) continue;
            const auto jm = mp[j]->mastersUtf8();
            for (size_t i = 0; i < M; ++i) {
                if (Lower(names[i]) == Lower(mp[j]->nameUtf8())) idxIn[j][i] = static_cast<int>(jm.size());
                else
                    for (size_t k = 0; k < jm.size(); ++k)
                        if (Lower(jm[k]) == Lower(names[i])) {
                            idxIn[j][i] = static_cast<int>(k);
                            break;
                        }
            }
        }
        std::vector<size_t> byLoad(M);
        std::vector<size_t> loKey(M, 0);
        for (size_t k = 0; k < M; ++k) {
            byLoad[k] = k;
            auto it = lo.find(Lower(names[k]));
            loKey[k] = it == lo.end() ? 0 : it->second + 1;
        }
        std::stable_sort(byLoad.begin(), byLoad.end(), [&](size_t a, size_t b) { return loKey[a] < loKey[b]; });

        std::set<std::string> allTypes;
        for (auto& pl : plans) allTypes.insert(pl.types.begin(), pl.types.end());
        const auto& recs = P.records();
        for (size_t ri = 1; ri < recs.size(); ++ri) {
            const Record& r = recs[ri];
            if (!allTypes.count(r.type)) continue;
            if (r.flags & 0x20u || r.flags & 0x1000u) continue;  // deleted or ignored: no source
            const size_t idx = r.formId >> 24;
            if (idx >= M) continue;                    // new record: never imported
            // every master's own copy, in master list order
            std::vector<const Record*> copyRec;
            std::vector<size_t> copyOf;
            for (size_t j = 0; j < M; ++j) {
                if (!mp[j] || idxIn[j][idx] < 0) continue;
                if (const Record* c = mp[j]->Find((static_cast<uint32_t>(idxIn[j][idx]) << 24) | (r.formId & 0xFFFFFF))) copyRec.push_back(c), copyOf.push_back(j);
            }
            if (copyRec.empty()) continue;  // injected
            ++stats.recordsScanned;
            SigMap so;
            if (!recdiff::Decode(P, r, &so)) continue;
            std::vector<SigMap> copies(copyRec.size());
            bool ok = true;
            for (size_t c = 0; c < copyRec.size() && ok; ++c) ok = recdiff::Decode(*mp[copyOf[c]], *copyRec[c], &copies[c]);
            if (!ok) continue;
            // the winning copy among the masters: the last in load order
            size_t winC = 0;
            {
                size_t best = 0;
                bool any = false;
                for (size_t c = 0; c < copyOf.size(); ++c) {
                    const size_t k = loKey[copyOf[c]];
                    if (!any || k >= best) best = k, winC = c, any = true;
                }
            }
            const std::string key = Lower(P.FormKey(r.formId));
            bool contributed = false;
            for (auto& pl : plans) {
                if (!pl.types.count(r.type)) continue;
                // plain rules
                if (pl.flat && pl.flat->RulesFor(r.type)) {
                    bashtags::EvalContext ctx;
                    for (const auto& c : copies) ctx.bases.push_back(&c);
                    ctx.winner = &copies[winC];
                    ctx.active = &activeNames;
                    bashtags::Evaluate(*pl.flat, r.type, so, ctx, [&](const bashtags::Evidence& ev) {
                        if (!ev.rule) return;
                        if (ev.possible) return;
                        RecAcc& a = acc[key];
                        a.type = r.type;
                        SlotAcc& s = a.slots[SlotKey(ev.rule->tag, ev.rule->field, ev.rule->bit)];
                        s.importer = pl.importer, s.tag = ev.rule->tag, s.field = ev.rule->field, s.bit = ev.rule->bit, s.mode = ev.rule->mode;
                        s.source = pn;
                        s.value = bashtags::SlotValues(table, *ev.rule, so);
                        contributed = true;
                    });
                }
                // entry lists: the delta of this source against the effective master list
                auto lr = pl.listRules.find(r.type);
                if (lr != pl.listRules.end()) {
                    std::set<std::string> fields;
                    for (const Rule* rule : lr->second) fields.insert(rule->field);
                    for (const auto& field : fields) {
                        std::string addTag, changeTag, removeTag;
                        for (const Rule* rule : lr->second) {
                            if (rule->field != field) continue;
                            (rule->mode == Mode::EntryAdd ? addTag : rule->mode == Mode::EntryChange ? changeTag : removeTag) = rule->tag;
                        }
                        RecAcc& a = acc[key];
                        a.type = r.type;
                        ListAcc& la = a.lists[pl.importer + "|" + field];
                        la.importer = pl.importer, la.field = field, la.addTag = addTag, la.changeTag = changeTag, la.removeTag = removeTag;
                        const std::vector<Value> masterList = bashtags::ListEntries(copies.back(), field);
                        std::vector<Value> eff = masterList;
                        for (const auto& d : la.deltas)
                            if (masterSet.count(d.source)) eff = cfg.mergers315 ? Merge315(d, masterList) : MergeDelta(d, eff);  // 315 applies each one to the original list
                        DeltaAcc d;
                        d.source = pn;
                        d.useRemoved = !removeTag.empty() && pl.tags.count(removeTag);
                        d.useAdded = !addTag.empty() && pl.tags.count(addTag);
                        d.useChanged = !changeTag.empty() && pl.tags.count(changeTag);
                        if (cfg.mergers315) Diff315(eff, bashtags::ListEntries(so, field), &d);
                        else EntriesDiff(eff, bashtags::ListEntries(so, field), &d);
                        const bool any = d.v315 ? ((d.useRemoved && !d.removeKeys.empty()) || (d.useAdded && !d.addEntries.empty()) || (d.useChanged && !d.changeEntries.empty()))
                                                : ((d.useRemoved && !d.removed.empty()) || (d.useAdded && !d.added.empty()) || (d.useChanged && !d.changed.empty()));
                        if (any) la.deltas.push_back(std::move(d)), contributed = true;
                        else if (la.deltas.empty()) a.lists.erase(pl.importer + "|" + field);
                    }
                }
                // actor spells and AI packages
                if (r.type == "NPC_" && (pl.spells || pl.ai)) {
                    for (int which = 0; which < 2; ++which) {
                        if (!(which == 0 ? pl.spells : pl.ai)) continue;
                        const std::string field = which == 0 ? "SPLO" : "PKID";
                        const bool force = which == 0 ? pl.forceSpells : pl.forceAi;
                        const std::vector<Value> temp = bashtags::ListEntries(so, field);
                        RecAcc& a = acc[key];
                        a.type = r.type;
                        MergedAcc& m = a.merged[pl.importer];
                        m.importer = pl.importer, m.field = field, m.tag = which == 0 ? "Actors.Spells" : "Actors.AIPackages";
                        bool touched = false;
                        for (size_t c = copies.size(); c-- > 0;) {
                            const std::vector<Value> ml = bashtags::ListEntries(copies[c], field);
                            if (recdiff::SameValues(ml, temp) && !force) break;
                            if (m.exists && recdiff::SameValues(temp, m.merged)) continue;
                            MergeByPosition(&m, temp, ml, force);
                            touched = true;
                        }
                        if (touched) m.sources.push_back(pn), contributed = true;
                        else if (!m.exists) a.merged.erase(pl.importer);
                    }
                }
                // race spells
                if (r.type == "RACE" && (pl.raceAdd || pl.raceChange)) {
                    const std::vector<Value> temp = bashtags::ListEntries(so, "SPLO");
                    RecAcc& a = acc[key];
                    a.type = r.type;
                    bool touched = false;
                    if (pl.raceChange) a.race.hasOverride = true, a.race.override = temp, touched = true;
                    if (pl.raceAdd && !copies.empty()) {
                        const std::vector<Value> ml = bashtags::ListEntries(copies[0], "SPLO");  // the first master that has the race
                        for (const auto& s : temp)
                            if (!ContainsValue(ml, s) && !ContainsValue(a.race.add, s)) a.race.add.push_back(s), touched = true;
                    }
                    if (touched) a.race.sources.push_back(pn), contributed = true;
                }
            }
            if (contributed) ++stats.recordsWithContribution;
            // drop an accumulator that holds nothing
            auto it = acc.find(key);
            if (it != acc.end() && it->second.slots.empty() && it->second.lists.empty() && it->second.merged.empty() && !it->second.race.hasOverride &&
                it->second.race.add.empty())
                acc.erase(it);
        }
    }
    (void)error;
    return true;
}

void Predictor::Impl::FindWinners(const std::set<std::string>& extra) {
    {
        // the active plugins and the importers' sources, in the order of the load order file
        std::set<std::string> isSource;
        for (const auto& e : cfg.sources)
            for (const auto& n : e.second) isSource.insert(Lower(n));
        if (cfg.sources.empty())
            for (const auto& e : cfg.tags) isSource.insert(e.first);
        std::set<std::string> placed;
        cand.clear();
        for (const auto& n : cfg.allOrder.empty() ? cfg.loadOrder : cfg.allOrder) {
            const std::string l = Lower(n);
            if (cfg.excluded.count(l) || !placed.insert(l).second) continue;
            if (lo.count(l) || isSource.count(l)) cand.push_back(l);
        }
        for (const auto& n : cfg.loadOrder) {
            const std::string l = Lower(n);
            if (!cfg.excluded.count(l) && placed.insert(l).second) cand.push_back(l);  // an active plugin the order file does not list
        }
    }
    // the keys to look for
    std::set<std::string> keys = extra;
    for (const auto& e : acc) keys.insert(e.first);
    Interner owners;
    struct Need {
        uint32_t owner, id;
    };
    std::unordered_map<uint64_t, std::string> byKey;  // (owner id << 24 | object id) -> record key
    for (const auto& k : keys) {
        std::string o;
        uint32_t id;
        if (!SplitKey(k, &o, &id)) continue;
        const uint32_t oi = owners.Add(o);
        byKey[(static_cast<uint64_t>(oi) << 24) | id] = k;
        winnerIdx[k] = -1;
    }
    std::atomic<size_t> next{0};
    std::vector<std::pair<std::string, int>> found;
    std::mutex fm;
    const unsigned hw = std::max(1u, std::thread::hardware_concurrency());
    const unsigned nt = cfg.threads ? cfg.threads : std::min(16u, hw);
    auto work = [&] {
        std::vector<std::pair<std::string, int>> local;
        while (true) {
            const size_t i = next.fetch_add(1);
            if (i >= cand.size()) break;
            const std::string name = cand[i];
            if (cfg.excluded.count(name)) continue;
            std::shared_ptr<Plugin> p;
            {
                std::lock_guard<std::mutex> g(mu);
                auto it = cache.find(name);
                if (it != cache.end()) p = it->second;
            }
            if (!p) {
                std::wstring path = cfg.data;
                if (!path.empty() && path.back() != L'\\' && path.back() != L'/') path += platform::kSep;
                std::string err;
                p = Plugin::Open(path + Widen(name), cat, &err);
                if (!p) {
                    std::lock_guard<std::mutex> g(mu);
                    messages.push_back(name + ": " + err);
                    continue;
                }
            }
            const auto mn = p->mastersUtf8();
            std::vector<int> ownerOf(mn.size() + 1);
            for (size_t k = 0; k < mn.size(); ++k) ownerOf[k] = owners.Find(Lower(mn[k]));
            ownerOf[mn.size()] = owners.Find(Lower(p->nameUtf8()));
            for (size_t ri = 1; ri < p->records().size(); ++ri) {
                const Record& r = p->records()[ri];
                const size_t hb = r.formId >> 24;
                if (hb >= ownerOf.size() || ownerOf[hb] < 0) continue;
                auto it = byKey.find((static_cast<uint64_t>(ownerOf[hb]) << 24) | (r.formId & 0xFFFFFF));
                if (it != byKey.end()) local.push_back({it->second, static_cast<int>(i)});
            }
        }
        std::lock_guard<std::mutex> g(fm);
        found.insert(found.end(), local.begin(), local.end());
    };
    std::vector<std::thread> th;
    for (unsigned t = 0; t < nt; ++t) th.emplace_back(work);
    for (auto& t : th) t.join();
    // The last active plugin holding a record. When none does (the record is only in inactive sources), the patch starts from the plugin that
    // defines it: the mergers copy their sources' own records, and a source that is not loaded does not update them.
    std::map<std::string, int> definer;
    for (const auto& f : found) {
        if (lo.count(cand[static_cast<size_t>(f.second)])) {
            int& w = winnerIdx[f.first];
            w = std::max(w, f.second);
        } else {
            std::string o;
            uint32_t id;
            if (SplitKey(f.first, &o, &id) && Lower(cand[static_cast<size_t>(f.second)]) == o) definer[f.first] = f.second;
        }
    }
    for (const auto& e : definer)
        if (winnerIdx[e.first] < 0) winnerIdx[e.first] = e.second;
}

void Predictor::Impl::Build() {
    auto SourceIncomplete = [&](const std::string& srcs) {
        for (const auto& n : recdiff::Split(srcs, ';'))
            if (incomplete.count(n)) return true;
        return false;
    };
    for (auto& e : acc) {
        const std::string& key = e.first;
        RecAcc& a = e.second;
        std::string wp;
        SigMap win;
        // the predictor's own Winner(): cheaper here, the plugin is open
        auto wi = winnerIdx.find(key);
        if (wi == winnerIdx.end() || wi->second < 0) continue;
        const std::string name = cand[static_cast<size_t>(wi->second)];
        std::shared_ptr<Plugin> p = Get(name);
        std::string owner;
        uint32_t id;
        if (!p || !SplitKey(key, &owner, &id)) continue;
        const Record* r = FindByKey(*p, owner, id);
        if (!r || !recdiff::Decode(*p, *r, &win)) continue;
        RecordPrediction rp;
        rp.key = key;
        rp.type = a.type;
        rp.winnerPlugin = cand[static_cast<size_t>(wi->second)];
        for (auto& se : a.slots) {
            SlotAcc& s = se.second;
            Rule rule;
            rule.tag = s.tag, rule.record = a.type, rule.field = s.field, rule.bit = s.bit, rule.mode = s.mode;
            const std::vector<Value> wv = bashtags::SlotValues(table, rule, win);
            std::vector<Value> pv = s.value;
            if (s.field == recdiff::kHeaderFlags32 && !cfg.carryCompression && pv.size() == 1 && wv.size() == 1 && pv[0].kind() == Value::Kind::Int) {
                pv[0] = Value::Int((pv[0].AsInt() & ~static_cast<int64_t>(kCompressed)) | (wv[0].AsInt() & static_cast<int64_t>(kCompressed)));
            }
            if (recdiff::SameValues(wv, pv)) continue;
            FieldPrediction f;
            f.importer = s.importer, f.tag = s.tag, f.field = s.field, f.bit = s.bit, f.mode = s.mode;
            f.source = s.source;
            f.winner = wv, f.value = pv;
            f.incompleteSource = SourceIncomplete(s.source);
            rp.fields.push_back(std::move(f));
        }
        {
            // graphics: the record is written only when a field differs under the importer's own comparison
            bool written = false, any = false;
            for (const auto& f : rp.fields)
                if (f.importer == "Graphics") {
                    any = true;
                    written = written || !GraphicsEqual(f.field, f.winner, f.value);
                }
            if (any && !written)
                rp.fields.erase(std::remove_if(rp.fields.begin(), rp.fields.end(), [](const FieldPrediction& f) { return f.importer == "Graphics"; }), rp.fields.end());
        }
        for (auto& le : a.lists) {
            ListAcc& la = le.second;
            std::vector<Value> entries = bashtags::ListEntries(win, la.field);
            const std::vector<Value> before = entries;
            std::set<std::string> tags;
            std::vector<std::string> srcNames;
            for (const auto& d : la.deltas) {
                entries = d.v315 ? Merge315(d, entries) : MergeDelta(d, entries);
                srcNames.push_back(d.source);
                if (d.useRemoved && !(d.v315 ? d.removeKeys.empty() : d.removed.empty())) tags.insert(la.removeTag);
                if (d.useAdded && !(d.v315 ? d.addEntries.empty() : d.added.empty())) tags.insert(la.addTag);
                if (d.useChanged && !(d.v315 ? d.changeEntries.empty() : d.changed.empty())) tags.insert(la.changeTag);
            }
            if (cfg.mergers315) {
                // version 315 writes the record only when the lists differ once sorted by entry key
                auto byKey = [](std::vector<Value> v) {
                    std::stable_sort(v.begin(), v.end(), [](const Value& a, const Value& b) { return bashtags::EntryKey(a) < bashtags::EntryKey(b); });
                    return v;
                };
                if (recdiff::SameValues(byKey(before), byKey(entries))) continue;
            }
            if (recdiff::SameValues(before, entries)) continue;
            FieldPrediction f;
            f.importer = la.importer, f.field = la.field, f.list = true, f.mode = Mode::EntryAdd;
            f.tag = Join(std::vector<std::string>(tags.begin(), tags.end()), "+");
            f.source = Join(srcNames, ";");
            f.incompleteSource = SourceIncomplete(f.source);
            f.winner = before, f.value = entries;
            rp.fields.push_back(std::move(f));
        }
        for (auto& me : a.merged) {
            MergedAcc& m = me.second;
            std::vector<Value> wl = bashtags::ListEntries(win, m.field);
            std::vector<Value> merged = m.merged;
            if (m.field == "SPLO") {
                auto sortKey = [&](const Value& v) {
                    std::string o;
                    uint32_t i = 0;
                    if (!v.IsString() || !SplitKey(v.AsString(), &o, &i)) return std::make_pair(size_t(1) << 40, uint32_t(0));
                    auto it = lo.find(o);
                    return std::make_pair(it == lo.end() ? size_t(1) << 40 : it->second, i);
                };
                auto cmp = [&](const Value& x, const Value& y) { return sortKey(x) < sortKey(y); };
                std::stable_sort(wl.begin(), wl.end(), cmp);
                std::stable_sort(merged.begin(), merged.end(), cmp);
            }
            if (recdiff::SameValues(wl, merged)) continue;
            FieldPrediction f;
            f.importer = m.importer, f.tag = m.tag, f.field = m.field, f.list = true, f.mode = Mode::Winner;
            f.source = Join(m.sources, ";");
            f.incompleteSource = SourceIncomplete(f.source);
            f.winner = wl, f.value = merged;
            rp.fields.push_back(std::move(f));
        }
        if (a.race.hasOverride || !a.race.add.empty()) {
            std::vector<Value> wl = bashtags::ListEntries(win, "SPLO");
            std::vector<Value> v = a.race.hasOverride ? a.race.override : wl;
            for (const auto& s : a.race.add) v.push_back(s);
            if (!recdiff::SameValues(wl, v)) {
                FieldPrediction f;
                f.importer = "Races.Spells", f.tag = a.race.hasOverride ? "R.ChangeSpells" : "R.AddSpells", f.field = "SPLO", f.list = true, f.mode = Mode::Winner;
                f.source = Join(a.race.sources, ";");
                f.incompleteSource = SourceIncomplete(f.source);
                f.winner = wl, f.value = v;
                rp.fields.push_back(std::move(f));
            }
        }
        if (!lo.count(name)) {
            // a record only inactive plugins hold: only the list mergers (they scan the plugins that are not loaded) write it
            static const std::set<std::string> mergers = {"Inventory", "Actors.Perks", "Relations", "Outfits"};
            rp.fields.erase(std::remove_if(rp.fields.begin(), rp.fields.end(), [&](const FieldPrediction& f) { return !mergers.count(f.importer); }), rp.fields.end());
        }
        if (!rp.fields.empty()) out[key] = std::move(rp);
    }
}

bool ValidateOrder(const Config& cfg, std::string* error) {
    static const char* kBase[] = {"skyrim.esm", "update.esm", "dawnguard.esm", "hearthfires.esm", "dragonborn.esm"};
    auto isBase = [&](const std::string& n) {
        for (const char* b : kBase)
            if (n == b) return true;
        return false;
    };
    std::vector<std::string> lo;
    for (const auto& n : cfg.loadOrder) lo.push_back(Lower(n));
    bool seenOther = false;
    for (const auto& n : lo) {
        if (isBase(n)) {
            if (seenOther) {
                *error = "the load order lists the base master " + n + " after another plugin: not a game order (use LoadOrderFromFiles)";
                return false;
            }
        } else {
            seenOther = true;
        }
    }
    if (!cfg.allOrder.empty()) {
        size_t at = 0;
        std::set<std::string> excluded = cfg.excluded;
        for (const auto& n : cfg.allOrder) {
            if (at < lo.size() && Lower(n) == lo[at]) ++at;
        }
        if (at != lo.size()) {
            *error = "allOrder does not list loadOrder in the same order (first missing or out of order: " + lo[at] + ")";
            return false;
        }
    }
    if (!lo.empty() && !cfg.data.empty() && lo[0] != "skyrim.esm") {
        std::error_code ec;
        std::wstring p = cfg.data;
        if (!p.empty() && p.back() != L'\\' && p.back() != L'/') p += platform::kSep;
        if (skqe::pfs::exists(p + L"Skyrim.esm", ec)) {
            *error = "the load order does not start with Skyrim.esm although the Data folder has it: not a game order (use LoadOrderFromFiles)";
            return false;
        }
    }
    return true;
}

bool LoadOrderFromFiles(const std::wstring& pluginsTxt, Config* cfg, std::string* error) {
    BuildOptions bo;
    bo.data = cfg->data;
    bo.loadOrderFile = pluginsTxt;
    std::string err;
    cfg->loadOrder = LoadOrder(bo, nullptr, &err);
    if (!err.empty()) {
        *error = err;
        return false;
    }
    std::ifstream f(skqe::platform::ResolveCase(pluginsTxt), std::ios::binary);
    if (!f) {
        *error = "cannot read plugins.txt";
        return false;
    }
    cfg->allOrder = cfg->loadOrder;
    std::set<std::string> have;
    for (const auto& n : cfg->allOrder) have.insert(Lower(n));
    std::string line, prev;
    while (std::getline(f, line)) {
        while (!line.empty() && (line.back() == '\r' || line.back() == '\n' || line.back() == ' ')) line.pop_back();
        if (line.empty() || line[0] == '#') continue;
        const bool active = line[0] == '*';
        if (active) line.erase(0, 1);
        const std::string l = Lower(line);
        if (!active && !have.count(l)) {
            size_t at = 0;
            if (!prev.empty())
                for (size_t i = 0; i < cfg->allOrder.size(); ++i)
                    if (Lower(cfg->allOrder[i]) == prev) at = i + 1;
            cfg->allOrder.insert(cfg->allOrder.begin() + static_cast<long>(at), line);
            have.insert(l);
        }
        prev = l;
    }
    return true;
}

bool Predictor::Run(const std::set<std::string>& extraKeys, std::string* error) {
    const auto t0 = std::chrono::steady_clock::now();
    Impl& I = *impl_;
    if (!ValidateOrder(I.cfg, error)) return false;
    if (!I.Scan(error)) return false;
    I.FindWinners(extraKeys);
    I.Build();
    I.stats.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    return true;
}

// ---- the comparison ---------------------------------------------------------------------------------------------------

namespace {

std::string Csv(const std::string& s) {
    bool q = false;
    for (char c : s)
        if (c == ',' || c == '"' || c == '\n' || c == '\r') q = true;
    if (!q) return s;
    std::string o = "\"";
    for (char c : s) {
        if (c == '"') o += "\"\"";
        else if (c == '\n' || c == '\r') o += ' ';
        else o += c;
    }
    return o + "\"";
}

std::string Show(const std::vector<Value>& v, size_t cap = 240) {
    std::string s;
    if (v.empty()) s = "(absent)";
    else if (v.size() == 1) s = recdiff::Dump(v[0]);
    else {
        s = "[";
        for (size_t i = 0; i < v.size(); ++i) s += (i ? "," : "") + recdiff::Dump(v[i]);
        s += "]";
    }
    if (s.size() > cap) s = s.substr(0, cap) + "...";
    return s;
}

// Wrye Bash writes text without its trailing white space: a string compares with the patch's after that is cut.
Value TrimmedValue(const Value& v) {
    switch (v.kind()) {
        case Value::Kind::String: {
            std::string t = v.AsString();
            while (!t.empty() && (t.back() == ' ' || t.back() == '\r' || t.back() == '\n' || t.back() == '\t' || t.back() == '\0')) t.pop_back();
            return Value::Str(t);
        }
        case Value::Kind::List: {
            Value o = Value::List();
            for (const auto& i : v.Items()) o.Items().push_back(TrimmedValue(i));
            return o;
        }
        case Value::Kind::Map: {
            Value o = Value::Map();
            for (const auto& m : v.Members()) o.Set(m.first, TrimmedValue(m.second));
            return o;
        }
        default: return v;
    }
}

std::vector<Value> Trimmed(const std::vector<Value>& v) {
    std::vector<Value> o;
    for (const auto& x : v) o.push_back(TrimmedValue(x));
    return o;
}

bool SameMultiset(const std::vector<Value>& a, const std::vector<Value>& b) {
    if (a.size() != b.size()) return false;
    std::vector<bool> used(b.size(), false);
    for (const auto& x : a) {
        bool f = false;
        for (size_t j = 0; j < b.size() && !f; ++j)
            if (!used[j] && recdiff::SameValue(x, b[j])) used[j] = f = true;
        if (!f) return false;
    }
    return true;
}

// Lists Wrye Bash keeps sorted (it sorts them when it reads a record and again before it writes one): the order of their entries is no difference.
bool WbSorted(const std::string& type, const std::string& field) {
    return field == "CNTO" || (type == "NPC_" && (field == "SNAM" || field == "PRKR")) || (type == "FACT" && field == "XNAM") ||
           (type == "OTFT" && field == "INAM") || (type == "RACE" && field == "SPLO");
}

bool SameList(const std::string& type, const std::string& field, const std::vector<Value>& a, const std::vector<Value>& b) {
    return WbSorted(type, field) ? SameMultiset(a, b) : recdiff::SameValues(a, b);
}

std::vector<Value> SortedSpells(std::vector<Value> v, const std::map<std::string, size_t>& lo) {
    auto sortKey = [&](const Value& x) {
        std::string o;
        uint32_t i = 0;
        if (!x.IsString() || !SplitKey(x.AsString(), &o, &i)) return std::make_pair(size_t(1) << 40, uint32_t(0));
        auto it = lo.find(o);
        return std::make_pair(it == lo.end() ? size_t(1) << 40 : it->second, i);
    };
    std::stable_sort(v.begin(), v.end(), [&](const Value& x, const Value& y) { return sortKey(x) < sortKey(y); });
    return v;
}

}  // namespace

namespace {

// What the rules of one record type compare, by subrecord and member path: whole fields, single bits, list elements, one occurrence.
struct Partials {
    std::set<std::pair<std::string, std::string>> full;
    std::map<std::pair<std::string, std::string>, uint64_t> bits;
    std::map<std::pair<std::string, std::string>, std::set<size_t>> elems;
    std::map<std::string, std::set<size_t>> occ;  // SIZE_MAX: the last occurrence
};

std::pair<std::string, std::string> SigPath(const std::string& c) {
    const size_t e = !c.empty() && c[0] == '<' && c.find('>') != std::string::npos ? c.find('>') + 1 : 4;
    const std::string sig = c.substr(0, std::min(e, c.size()));
    std::string rest = c.size() > e ? c.substr(e) : std::string();
    return {sig, rest};
}

int64_t IntOf(const std::vector<Value>& v) {
    for (const auto& x : v) {
        if (x.kind() == Value::Kind::List && !x.Items().empty()) return x.Items()[0].AsInt();
        if (x.kind() == Value::Kind::Int || x.kind() == Value::Kind::Bool) return x.AsInt();
    }
    return 0;
}

bool UnslottedChange(const Partials& pt, const std::string& c, const SigMap& act, const SigMap& win, std::string* why) {
    auto [sig, rest] = SigPath(c);
    const std::string path = !rest.empty() && rest[0] == '.' ? rest.substr(1) : std::string();
    for (const auto& f : pt.full)
        if (f.first == sig && (f.second.empty() || path == f.second || path.rfind(f.second + ".", 0) == 0 || f.second.rfind(path + ".", 0) == 0)) return false;
    const std::string spec = sig + (path.empty() ? "" : "." + path);
    auto b = pt.bits.find({sig, path});
    if (b != pt.bits.end()) {
        const uint64_t x = static_cast<uint64_t>(IntOf(recdiff::Pick(act, spec)) ^ IntOf(recdiff::Pick(win, spec)));
        if (x & ~b->second) {
            char buf[64];
            snprintf(buf, sizeof(buf), "bits 0x%llx of the flags no rule carries", static_cast<unsigned long long>(x & ~b->second));
            *why = buf;
            return true;
        }
    }
    auto e = pt.elems.find({sig, path});
    if (e != pt.elems.end()) {
        const auto va = recdiff::Pick(act, spec), vw = recdiff::Pick(win, spec);
        if (!va.empty() && !vw.empty() && va[0].kind() == Value::Kind::List && vw[0].kind() == Value::Kind::List) {
            const auto& la = va[0].Items();
            const auto& lw = vw[0].Items();
            if (la.size() != lw.size()) {
                *why = "list length";
                return true;
            }
            for (size_t i = 0; i < la.size(); ++i)
                if (!e->second.count(i) && !recdiff::SameValue(la[i], lw[i])) {
                    *why = "element " + std::to_string(i) + " is carried by no rule";
                    return true;
                }
        }
    }
    auto o = pt.occ.find(sig);
    if (o != pt.occ.end() && path.empty()) {
        auto ia = act.find(sig), iw = win.find(sig);
        static const std::vector<Value> none;
        const auto& oa = ia == act.end() ? none : ia->second;
        const auto& ow = iw == win.end() ? none : iw->second;
        if (oa.size() != ow.size()) {
            *why = "number of occurrences";
            return true;
        }
        for (size_t i = 0; i < oa.size(); ++i) {
            bool selected = false;
            for (size_t k : o->second) selected = selected || k == i || (k == SIZE_MAX && i + 1 == oa.size());
            if (!selected && !recdiff::SameValue(oa[i], ow[i])) {
                *why = "occurrence " + std::to_string(i) + " is carried by no rule";
                return true;
            }
        }
    }
    return false;
}

Partials BuildPartials(const bashtags::Table& table, const std::string& type) {
    Partials pt;
    const auto* idx = table.RulesFor(type);
    if (!idx) return pt;
    for (size_t ri : *idx) {
        const Rule& r = table.rules()[ri];
        for (const auto& a : recdiff::Split(r.field, '|'))
            for (const auto& b2 : recdiff::Split(a, ','))
                for (const auto& p : recdiff::Split(b2, '+')) {
                    if (p.size() < 4) continue;
                    auto [sig, rest] = SigPath(p);
                    if (!rest.empty() && rest[0] == '@') {
                        size_t k = rest.compare(1, 4, "last") == 0 ? SIZE_MAX : static_cast<size_t>(std::strtoul(rest.c_str() + 1, nullptr, 10));
                        pt.occ[sig].insert(k);
                        continue;
                    }
                    std::string path = !rest.empty() && rest[0] == '.' ? rest.substr(1) : std::string();
                    if (!path.empty() && path.back() == ']') {
                        const size_t o = path.rfind('[');
                        if (o != std::string::npos) {
                            pt.elems[{sig, path.substr(0, o)}].insert(static_cast<size_t>(std::strtoul(path.c_str() + o + 1, nullptr, 10)));
                            continue;
                        }
                    }
                    if (r.mode == Mode::FlagBits) pt.bits[{sig, path}] |= 1ull << (r.bit - 1);
                    else pt.full.insert({sig, path});
                }
    }
    return pt;
}

}  // namespace

bool ComparePatch(const PatternCatalog& catalog, const bashtags::Table& table, const Config& cfg, const std::wstring& patchPath, const std::wstring& outDir,
                  CompareResult* res) {
    std::string err;
    std::unique_ptr<Plugin> patch = Plugin::Open(patchPath, catalog, &err);
    if (!patch) {
        res->error = "cannot read the patch: " + err;
        return false;
    }
    const size_t M = patch->masters().size();
    struct PatchRec {
        std::string type;
        SigMap map;
        bool ok = false;
    };
    std::map<std::string, PatchRec> pr;
    std::set<std::string> keys;
    for (size_t ri = 1; ri < patch->records().size(); ++ri) {
        const Record& r = patch->records()[ri];
        if ((r.formId >> 24) >= M) {
            ++res->patchNewRecords;
            continue;
        }
        const std::string key = Lower(patch->FormKey(r.formId));
        PatchRec& p = pr[key];
        p.type = r.type;
        p.ok = recdiff::Decode(*patch, r, &p.map);
        keys.insert(key);
    }
    res->patchRecords = pr.size();
    Predictor pred(catalog, table, cfg);
    if (!pred.Run(keys, &err)) {
        res->error = err;
        return false;
    }
    res->messages = pred.messages();
    res->predictedRecords = pred.records().size();

    std::error_code ec;
    skqe::pfs::create_directories(outDir, ec);
    const std::string slotsHeader = "key,type,edid,importer,tag,field,bit,state,source,winner_plugin,winner_value,predicted_value,patch_value,note";
    const std::string recsHeader = "key,type,edid,in_patch,predicted,winner_plugin,predicted_importers,patch_importers";
    if (std::string why; !MayWriteTable((fs::path(outDir) / L"slots.csv").wstring(), slotsHeader, &why) ||
                         !MayWriteTable((fs::path(outDir) / L"records.csv").wstring(), recsHeader, &why)) {
        res->error = why;
        return false;
    }
    std::ofstream slots(fs::path(outDir) / L"slots.csv", std::ios::binary), recs(fs::path(outDir) / L"records.csv", std::ios::binary);
    if (!slots || !recs) {
        res->error = "cannot write into the output folder";
        return false;
    }
    slots << slotsHeader << "\n";
    recs << recsHeader << "\n";

    std::map<std::string, size_t> lo;
    for (size_t i = 0; i < cfg.loadOrder.size(); ++i) lo[Lower(cfg.loadOrder[i])] = i;

    std::map<std::string, Partials> partialCache;
    auto PartialsOf = [&](const std::string& t) -> const Partials& {
        auto it = partialCache.find(t);
        if (it == partialCache.end()) it = partialCache.emplace(t, BuildPartials(table, t)).first;
        return it->second;
    };
    std::set<std::string> activeSet;
    for (const auto& n : cfg.loadOrder) activeSet.insert(Lower(n));
    std::set<std::string> all = keys;
    for (const auto& e : pred.records()) all.insert(e.first);
    // list groups of the table by record type
    struct ListGroup {
        std::string importer, field, addTag, changeTag, removeTag, tag;
        bool entry = false;
    };
    std::map<std::string, std::vector<ListGroup>> groups;
    for (const auto& r : table.rules()) {
        const std::string imp = ImporterOfTag(r.tag);
        if (IsListMode(r.mode)) {
            auto& g = groups[r.record];
            auto it = std::find_if(g.begin(), g.end(), [&](const ListGroup& x) { return x.entry && x.importer == imp && x.field == r.field; });
            if (it == g.end()) g.push_back({imp, r.field, "", "", "", "", true}), it = g.end() - 1;
            (r.mode == Mode::EntryAdd ? it->addTag : r.mode == Mode::EntryChange ? it->changeTag : it->removeTag) = r.tag;
        } else if (r.mode == Mode::Winner) {
            groups[r.record].push_back({imp, r.field, "", "", "", r.tag, false});
        }
    }

    for (const std::string& key : all) {
        const RecordPrediction* rp = nullptr;
        if (auto it = pred.records().find(key); it != pred.records().end()) rp = &it->second;
        auto pit = pr.find(key);
        const bool inPatch = pit != pr.end() && pit->second.ok;
        std::string winPlugin;
        SigMap win;
        const bool haveWin = pred.Winner(key, &winPlugin, &win);
        const std::string type = rp ? rp->type : inPatch ? pit->second.type : std::string();
        const std::string edid = haveWin ? EdidOf(win) : inPatch ? EdidOf(pit->second.map) : std::string();
        if (inPatch && rp) ++res->both;
        else if (inPatch) ++res->onlyPatch;
        else if (rp) ++res->onlyPredicted;
        std::set<std::string> predImp, patchImp;
        auto row = [&](const std::string& importer, const std::string& tag, const std::string& field, int bit, const std::string& state,
                       const std::string& source, const std::string& wv, const std::string& pv, const std::string& av, const std::string& note) {
            slots << Csv(key) << ',' << type << ',' << Csv(edid) << ',' << Csv(importer) << ',' << Csv(tag) << ',' << Csv(field) << ',' << bit << ',' << state << ','
                  << Csv(source) << ',' << Csv(winPlugin) << ',' << Csv(wv) << ',' << Csv(pv) << ',' << Csv(av) << ',' << Csv(note) << '\n';
        };
        if (!haveWin) {
            row("", "", "", 0, "no_winner", "", "", "", "", inPatch ? "in the patch" : "predicted");
            recs << Csv(key) << ',' << type << ',' << Csv(edid) << ',' << inPatch << ',' << (rp != nullptr) << ",,,\n";
            continue;
        }
        const SigMap* act = inPatch ? &pit->second.map : nullptr;
        // plain rules
        if (const auto* idxs = table.RulesFor(type)) {
            for (size_t ri : *idxs) {
                const Rule& r = table.rules()[ri];
                if (IsListMode(r.mode) || r.mode == Mode::Winner || r.mode == Mode::Delev || r.mode == Mode::ListRelev || r.mode == Mode::PossibleAdd) continue;
                const std::string importer = ImporterOfTag(r.tag);
                const FieldPrediction* pf = nullptr;
                if (rp)
                    for (const auto& f : rp->fields)
                        if (!f.list && f.tag == r.tag && f.field == r.field && f.bit == r.bit) pf = &f;
                std::vector<Value> wv = bashtags::SlotValues(table, r, win);
                if (PatchOmitsField(type, r.field, win)) wv.clear();
                std::vector<Value> av;
                bool ac = false;
                if (act) {
                    av = bashtags::SlotValues(table, r, *act);
                    ac = !recdiff::SameValues(Trimmed(av), Trimmed(wv));
                }
                if (!pf && !ac) continue;
                std::string state, note;
                if (pf) predImp.insert(importer);
                if (ac) patchImp.insert(importer);
                if (pf && !act) state = "record_missing";
                else if (pf && ac) state = recdiff::SameValues(Trimmed(av), Trimmed(pf->value)) ? "match" : "differs";
                else if (pf) state = "not_in_patch";
                else state = "patch_only";
                if (r.field == recdiff::kHeaderFlags32) {
                    const int64_t x = (wv.size() == 1 && av.size() == 1) ? (wv[0].AsInt() ^ av[0].AsInt()) : 0;
                    if (ac && x != 0 && (x & ~static_cast<int64_t>(kCompressed)) == 0) note += (note.empty() ? "" : "; ") + std::string("patch differs from the winner in the compression bit only");
                }
                if (pf) {
                    std::string inactive;
                    for (const auto& n : recdiff::Split(pf->source, ';'))
                        if (!n.empty() && !activeSet.count(n)) inactive += (inactive.empty() ? "" : ";") + n;
                    if (!inactive.empty()) note += (note.empty() ? "" : "; ") + std::string("inactive source: ") + inactive;
                    if (pf->incompleteSource) note += (note.empty() ? "" : "; ") + std::string("source with a master that could not be read");
                }
                row(importer, r.tag, r.field, r.bit, state, pf ? pf->source : "", Show(wv), pf ? Show(pf->value) : "", act ? Show(av) : "", note);
            }
        }
        // lists
        if (auto git = groups.find(type); git != groups.end()) {
            for (const auto& g : git->second) {
                if (cfg.mergers315 && g.importer == "Actors.Factions") continue;  // version 315 has the single tag (a plain rule)
                const FieldPrediction* pf = nullptr;
                if (rp)
                    for (const auto& f : rp->fields)
                        if (f.list && f.field == g.field && f.importer == g.importer) pf = &f;
                std::vector<Value> wl = bashtags::ListEntries(win, g.field), al;
                const bool spells = g.field == "SPLO" && !g.entry;
                if (spells) wl = SortedSpells(wl, lo);
                bool ac = false;
                if (act) {
                    al = bashtags::ListEntries(*act, g.field);
                    if (spells) al = SortedSpells(al, lo);
                    ac = !SameList(type, g.field, al, wl);
                }
                if (!pf && !ac) continue;
                std::string state, note, tag = pf ? pf->tag : g.tag;
                if (pf) predImp.insert(g.importer);
                if (ac) patchImp.insert(g.importer);
                if (!pf && ac && g.entry) {
                    // which kinds of change the patch made
                    const auto d = bashtags::CompareEntries(al, wl);
                    std::vector<std::string> kinds;
                    if (!d.added.empty()) kinds.push_back(g.addTag);
                    if (!d.removed.empty()) kinds.push_back(g.removeTag);
                    if (!d.changed.empty()) kinds.push_back(g.changeTag);
                    tag = Join(kinds, "+");
                }
                std::vector<Value> pv = pf ? pf->value : wl;
                if (spells && pf) pv = SortedSpells(pv, lo);
                if (pf && !act) state = "record_missing";
                else if (pf && ac) state = SameList(type, g.field, al, pv) ? "match" : SameMultiset(al, pv) ? "order_only" : "differs";
                else if (pf) state = "not_in_patch";
                else state = "patch_only";
                if (pf) {
                    std::string inactive;
                    for (const auto& n : recdiff::Split(pf->source, ';'))
                        if (!n.empty() && !activeSet.count(n)) inactive += (inactive.empty() ? "" : ";") + n;
                    if (!inactive.empty()) note = "inactive source: " + inactive;
                    if (pf->incompleteSource) note += (note.empty() ? "" : "; ") + std::string("source with a master that could not be read");
                }
                row(g.importer, tag, g.field, 0, state, pf ? pf->source : "", Show(wl, 6000), pf ? Show(pv, 6000) : "", act ? Show(al, 6000) : "", note);
            }
        }
        // changes no rule covers
        if (act) {
            const Partials& pt = PartialsOf(type);
            for (const auto& c : recdiff::ChangedFields(*act, win)) {
                if (!table.Covers(type, c)) {
                    const auto a = recdiff::Pick(*act, c), w = recdiff::Pick(win, c);
                    row("(none)", "", c, 0, "patch_only_uncovered", "", Show(w), "", Show(a), "");
                    patchImp.insert("(none)");
                    continue;
                }
                // Covered by a rule that names another bit, element or occurrence of the field: only the rule's part is compared by the slots.
                std::string why;
                if (UnslottedChange(pt, c, *act, win, &why)) {
                    const auto a = recdiff::Pick(*act, c), w = recdiff::Pick(win, c);
                    row("(none)", "", c, 0, "patch_only_uncovered", "", Show(w), "", Show(a), "uncovered member: " + why);
                    patchImp.insert("(none)");
                }
            }
        }
        recs << Csv(key) << ',' << type << ',' << Csv(edid) << ',' << inPatch << ',' << (rp != nullptr) << ',' << Csv(winPlugin) << ','
             << Csv(Join(std::vector<std::string>(predImp.begin(), predImp.end()), ";")) << ',' << Csv(Join(std::vector<std::string>(patchImp.begin(), patchImp.end()), ";")) << '\n';
    }
    return true;
}

}  // namespace skqe::bashpatch
