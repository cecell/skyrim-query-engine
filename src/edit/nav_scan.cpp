#include "edit/nav_scan.h"

#include <windows.h>

#include <algorithm>
#include <cctype>
#include <cwctype>
#include <cstdio>
#include <cstring>

namespace skqe::edit::navscan {

using navfin::LowerKey;

namespace {

std::wstring Widen(const std::string& s) {
    if (s.empty()) return std::wstring();
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

std::string Narrow(const std::wstring& w) {
    if (w.empty()) return std::string();
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

uint32_t U32(const uint8_t* p) { return p[0] | p[1] << 8 | p[2] << 16 | static_cast<uint32_t>(p[3]) << 24; }

const char* const kBaseMasters[] = {"skyrim.esm", "update.esm", "dawnguard.esm", "hearthfires.esm", "dragonborn.esm"};

}  // namespace

// --- the cache ------------------------------------------------------------------------------------------------------------

struct NavCache::Impl {
    std::map<std::string, std::unique_ptr<Loaded>> files;  // by path key (see PathKey)
    std::map<std::pair<const FileScan*, uint32_t>, std::pair<std::unique_ptr<Nav>, std::string>> navs;
    std::map<std::pair<const FileScan*, size_t>, std::unique_ptr<Nvmi>> infos;
};

NavCache::NavCache(const PatternCatalog& catalog, std::vector<std::wstring> dirs) : impl_(new Impl), catalog_(catalog), dirs_(std::move(dirs)) {}
NavCache::~NavCache() = default;

Handle NavCache::Of(const std::string& lowerKey) {
    if (lowerKey.empty()) return 0;
    auto it = ids_.find(lowerKey);
    if (it != ids_.end()) return it->second;
    const Handle h = static_cast<Handle>(text_.size());
    ids_[lowerKey] = h;
    text_.push_back(lowerKey);
    return h;
}

const std::string& NavCache::Text(Handle h) const {
    static const std::string kEmpty;
    return h < text_.size() ? text_[h] : kEmpty;
}

std::string NavCache::Proper(const std::string& lowerKey) const {
    if (lowerKey.empty()) return std::string();
    const size_t colon = lowerKey.rfind(':');
    if (colon == std::string::npos) return lowerKey;
    std::string owner = lowerKey.substr(0, colon);
    auto p = proper_.find(owner);
    if (p != proper_.end()) owner = p->second;
    std::string id = lowerKey.substr(colon + 1);
    for (char& c : id) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return owner + ":" + id;
}

namespace {
void Remember(std::map<std::string, std::string>* proper, const std::string& name) { (*proper)[LowerKey(name)] = name; }
}  // namespace

namespace {
// A file identity: its full path, lower case, one kind of separator. A plugin read from bytes is "mem:" and its name.
std::string PathKey(const std::wstring& path) {
    wchar_t full[MAX_PATH * 4];
    const DWORD n = GetFullPathNameW(path.c_str(), static_cast<DWORD>(sizeof(full) / sizeof(full[0])), full, nullptr);
    std::wstring w = n > 0 && n < sizeof(full) / sizeof(full[0]) ? std::wstring(full, n) : path;
    for (wchar_t& c : w) c = c == L'/' ? L'\\' : static_cast<wchar_t>(std::towlower(c));
    return Narrow(w);
}
}  // namespace

NavCache::Loaded* NavCache::Get(const std::string& name, std::string* why) {
    // A master by name: the fixed folders in order, then the own folder of the plugin being scanned. A name found in both places as two
    // different files is ambiguous: the fixed folder is used (the slice rule) and the ambiguity is reported (TakeAmbiguous).
    const std::wstring wn = Widen(name);
    std::wstring fixed;
    for (const std::wstring& d : dirs_) {
        const std::wstring p = d + L"\\" + wn;
        if (GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES) {
            fixed = p;
            break;
        }
    }
    std::wstring local;
    if (!local_.empty()) {
        const std::wstring p = local_ + L"\\" + wn;
        if (GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES) local = p;
    }
    if (!fixed.empty() && !local.empty() && PathKey(fixed) != PathKey(local)) {
        // Two files of one name: ambiguous only when their bytes differ (a copy of the same file is the same plugin).
        Loaded* f = Open(fixed, nullptr);
        const std::string lk = PathKey(local);
        const bool wasThere = impl_->files.count(lk) != 0;
        Loaded* l2 = Open(local, nullptr);
        const bool same = f && l2 && SameContent(f, l2);
        if (!wasThere) ReleaseKey(lk);
        if (!same) ambiguous_.insert(name + ": " + Narrow(fixed) + " (used) and " + Narrow(local));
    }
    const std::wstring& use = !fixed.empty() ? fixed : local;
    if (use.empty()) {
        if (why) *why = name + " is in none of the folders";
        return nullptr;
    }
    const bool wasLoaded = impl_->files.count(PathKey(use)) != 0;
    Loaded* l = Open(use, why);
    if (l && fixed.empty() && !wasLoaded) localLoaded_.push_back(PathKey(use));
    return l;
}

NavCache::Loaded* NavCache::Open(const std::wstring& path, std::string* why) {
    const size_t slash = path.find_last_of(L"\\/");
    const std::string name = Narrow(slash == std::wstring::npos ? path : path.substr(slash + 1));
    const std::string key = PathKey(path);
    auto it = impl_->files.find(key);
    if (it != impl_->files.end()) return it->second.get();
    std::string err;
    auto pl = Plugin::Open(path, catalog_, &err);
    if (!pl) {
        if (why) *why = name + ": " + err;
        return nullptr;
    }
    auto l = std::make_unique<Loaded>();
    l->name = name;
    l->path = key;
    l->plugin = std::move(pl);
    l->scan = navfin::ScanFile(*l->plugin, name);
    Remember(&proper_, name);
    for (const std::string& m : l->plugin->mastersUtf8()) Remember(&proper_, m);
    Loaded* raw = l.get();
    impl_->files[key] = std::move(l);
    return raw;
}

NavCache::Loaded* NavCache::OpenBytes(const uint8_t* bytes, size_t size, const std::string& name, std::string* why) {
    const std::string key = "mem:" + LowerKey(name);
    auto it = impl_->files.find(key);
    if (it != impl_->files.end()) return it->second.get();
    std::string err;
    auto pl = Plugin::FromMemory(bytes, size, name, catalog_, &err);
    if (!pl) {
        if (why) *why = name + ": " + err;
        return nullptr;
    }
    auto l = std::make_unique<Loaded>();
    l->name = name;
    l->path = key;
    l->plugin = std::move(pl);
    l->scan = navfin::ScanFile(*l->plugin, name);
    Remember(&proper_, name);
    for (const std::string& m : l->plugin->mastersUtf8()) Remember(&proper_, m);
    Loaded* raw = l.get();
    impl_->files[key] = std::move(l);
    return raw;
}

bool NavCache::SameContent(const Loaded* a, const Loaded* b) const {
    if (a == b) return true;
    if (!a || !b || a->plugin->size() != b->plugin->size()) return false;
    return std::memcmp(a->plugin->bytes(), b->plugin->bytes(), a->plugin->size()) == 0;
}

void NavCache::ClearLocal() {
    for (const std::string& k : localLoaded_) ReleaseKey(k);
    localLoaded_.clear();
}

std::vector<std::string> NavCache::TakeAmbiguous() {
    std::vector<std::string> out(ambiguous_.begin(), ambiguous_.end());
    ambiguous_.clear();
    return out;
}

void NavCache::Release(Loaded* l) {
    if (l) ReleaseKey(l->path);
}

void NavCache::ReleaseKey(const std::string& key) {
    auto it = impl_->files.find(key);
    if (it == impl_->files.end()) return;
    const FileScan* fs = it->second->scan.get();
    for (auto n = impl_->navs.begin(); n != impl_->navs.end();) n = n->first.first == fs ? impl_->navs.erase(n) : std::next(n);
    for (auto n = impl_->infos.begin(); n != impl_->infos.end();) n = n->first.first == fs ? impl_->infos.erase(n) : std::next(n);
    impl_->files.erase(it);
}

std::vector<NavCache::Loaded*> NavCache::Chain(Loaded* plugin, std::vector<std::string>* missing) {
    std::vector<Loaded*> post;     // dependency order
    std::set<std::string> walked;  // by file name: the game names masters by name
    std::function<void(Loaded*)> walk = [&](Loaded* l) {
        if (!walked.insert(LowerKey(l->name)).second) return;
        for (const std::string& m : l->plugin->mastersUtf8()) {
            if (LowerKey(m) == LowerKey(plugin->name) && l != plugin) {
                std::string w2;
                Loaded* same = Get(m, &w2);
                if (!same || (same != plugin && !SameContent(same, plugin))) ambiguous_.insert(plugin->name + ": a master of " + l->name + " has the file name of the plugin itself");
                continue;
            }
            if (walked.count(LowerKey(m))) continue;
            std::string why;
            Loaded* ml = Get(m, &why);
            if (!ml) {
                if (missing && std::find(missing->begin(), missing->end(), m) == missing->end()) missing->push_back(m);
                walked.insert(LowerKey(m));
                continue;
            }
            if (ml == plugin) continue;
            walk(ml);
        }
        post.push_back(l);
    };
    walk(plugin);
    std::vector<Loaded*> out;
    for (const char* b : kBaseMasters)
        for (Loaded* l : post)
            if (LowerKey(l->name) == b && l != plugin) out.push_back(l);
    for (Loaded* l : post) {
        if (l == plugin) continue;
        if (std::find(out.begin(), out.end(), l) == out.end()) out.push_back(l);
    }
    out.push_back(plugin);
    return out;
}

const Nav* NavCache::NavOf(Loaded* file, uint32_t stored, std::string* why) {
    const auto key = std::make_pair(static_cast<const FileScan*>(file->scan.get()), stored);
    auto it = impl_->navs.find(key);
    if (it == impl_->navs.end()) {
        std::unique_ptr<Nav> nav;
        std::string err;
        const Record* rec = file->plugin->Find(stored);
        std::vector<Plugin::RawSub> subs;
        if (!rec || !file->plugin->RawSubrecords(*rec, &subs)) {
            err = "the record cannot be read";
        } else {
            err = "no NVNM";
            const Plugin* pl = file->plugin.get();
            for (const auto& s : subs) {
                if (s.sig != "NVNM") continue;
                auto n = std::make_unique<Nav>();
                if (navfin::ParseNvnm(s.bytes.data(), s.bytes.size(), [&](uint32_t st) -> Handle { return st ? Of(LowerKey(pl->FormKey(st))) : 0; }, n.get(), &err)) {
                    n->cells.clear();
                    n->cells.shrink_to_fit();
                    nav = std::move(n);
                    err.clear();
                }
                break;
            }
        }
        it = impl_->navs.emplace(key, std::make_pair(std::move(nav), err)).first;
    }
    if (!it->second.first && why) *why = it->second.second;
    return it->second.first.get();
}

const Nvmi* NavCache::NvmiOf(Loaded* file, size_t sub) {
    const auto key = std::make_pair(static_cast<const FileScan*>(file->scan.get()), sub);
    auto it = impl_->infos.find(key);
    if (it == impl_->infos.end()) {
        std::unique_ptr<Nvmi> e;
        if (sub < file->scan->naviSubs.size()) {
            auto n = std::make_unique<Nvmi>();
            const Plugin* pl = file->plugin.get();
            const auto& b = file->scan->naviSubs[sub].bytes;
            std::string err;
            if (navfin::ParseNvmi(b.data(), b.size(), [&](uint32_t st) -> Handle { return st ? Of(LowerKey(pl->FormKey(st))) : 0; }, n.get(), &err)) e = std::move(n);
        }
        it = impl_->infos.emplace(key, std::move(e)).first;
    }
    return it->second.get();
}

// --- the world ------------------------------------------------------------------------------------------------------------

NavWorld::NavWorld(NavCache& cache, std::vector<NavCache::Loaded*> members) : cache_(cache), members_(std::move(members)) {
    std::vector<std::shared_ptr<FileScan>> scans;
    for (NavCache::Loaded* m : members_) scans.push_back(m->scan);
    view_ = navfin::BuildView(scans);
    std::map<std::string, NavCache::Loaded*> names;
    for (NavCache::Loaded* m : members_) {
        auto ins = names.emplace(LowerKey(m->name), m);
        if (!ins.second && ambiguity_.empty() && ins.first->second != m && !cache_.SameContent(ins.first->second, m))
            ambiguity_ = m->name + " is in the world twice (" + ins.first->second->path + " and " + m->path + "), as two different files: FormIDs name their owner by file name";
    }
}

size_t NavWorld::IndexOf(const NavCache::Loaded* f) const {
    for (size_t i = 0; i < members_.size(); ++i)
        if (members_[i] == f) return i;
    return members_.size();
}

const NavWorld::NavRef* NavWorld::Ref(const std::string& key) {
    auto it = refs_.find(key);
    if (it != refs_.end()) return &it->second;
    auto w = view_.navs.find(key);
    if (w == view_.navs.end()) return nullptr;
    NavRef r;
    r.key = key;
    const navfin::ScanNav& sn = view_.Nav(w->second);
    r.deleted = sn.deleted;
    r.hasNvnm = sn.hasNvnm;
    r.live = !sn.deleted && sn.hasNvnm;
    for (size_t i = 0; i < members_.size(); ++i)
        if (members_[i]->scan.get() == w->second.file) r.file = members_[i], r.fileIdx = i;
    r.cellKey = sn.cellKey;
    r.scratch = sn.cellKey.empty() || (sn.flags & 0x80000000u) != 0;
    r.flag80 = (sn.flags & 0x80000000u) != 0;
    auto c = view_.cells.find(sn.cellKey);
    if (c != view_.cells.end()) {
        const navfin::ScanCell& sc = view_.Cell(c->second);
        r.cellKnown = true;
        r.worldKey = sc.worldKey;
        r.exterior = !sc.worldKey.empty();
        if (r.exterior) r.gridKnown = CellGrid(sn.cellKey, &r.gx, &r.gy);
    }
    return &refs_.emplace(key, std::move(r)).first->second;
}

const Nav* NavWorld::NavOf(const std::string& key) {
    const NavRef* r = Ref(key);
    if (!r || !r->live || !r->file) return nullptr;
    const navfin::ScanNav& sn = view_.Nav(view_.navs.at(key));
    return cache_.NavOf(r->file, sn.stored, nullptr);
}

bool NavWorld::CellGrid(const std::string& cellKey, int* gx, int* gy) {
    if (!cellGridsDone_) {
        cellGridsDone_ = true;
        for (NavCache::Loaded* m : members_)
            for (const navfin::ScanCell& c : m->scan->cells)
                if (c.hasGrid && !c.deleted) cellGrids_[c.key] = {c.gx, c.gy};
    }
    auto it = cellGrids_.find(cellKey);
    if (it == cellGrids_.end()) return false;
    *gx = it->second.first, *gy = it->second.second;
    return true;
}

std::string NavWorld::CellText(const std::string& cellKey) {
    if (cellKey.empty()) return "unknown cell";
    auto c = view_.cells.find(cellKey);
    std::string t = cache_.Proper(cellKey);
    if (c == view_.cells.end()) return t + " (not in the world)";
    const navfin::ScanCell& sc = view_.Cell(c->second);
    if (sc.worldKey.empty()) return t + " (interior)";
    char b[64];
    int gx = 0, gy = 0;
    if (!CellGrid(cellKey, &gx, &gy)) return t + " (world " + cache_.Proper(sc.worldKey) + " grid unknown)";
    std::snprintf(b, sizeof(b), " grid %d,%d", gx, gy);
    return t + " (world " + cache_.Proper(sc.worldKey) + b + ")";
}

const std::vector<std::string>& NavWorld::NavsOfCell(const std::string& cellKey) const {
    auto it = view_.navsOfCell.find(cellKey);
    return it == view_.navsOfCell.end() ? noNavs_ : it->second;
}

const Nvmi* NavWorld::InfoOf(const std::string& key) {
    auto it = view_.nvmi.find(key);
    if (it == view_.nvmi.end()) return nullptr;
    NavCache::Loaded* f = InfoFile(key);
    return f ? cache_.NvmiOf(f, it->second.sub) : nullptr;
}

NavCache::Loaded* NavWorld::InfoFile(const std::string& key) {
    auto it = view_.nvmi.find(key);
    if (it == view_.nvmi.end()) return nullptr;
    for (NavCache::Loaded* m : members_)
        if (m->scan.get() == it->second.file) return m;
    return nullptr;
}

const std::vector<std::string>& NavWorld::DeletedList(size_t idx) {
    if (nvsiDone_.insert(idx).second) {
        NavCache::Loaded* m = members_[idx];
        std::vector<std::string>& list = nvsi_[idx];
        for (const auto& s : m->scan->naviSubs) {
            if (s.sig != "NVSI") continue;
            for (size_t p = 0; p + 4 <= s.bytes.size(); p += 4) {
                const uint32_t st = U32(s.bytes.data() + p);
                if (st) list.push_back(LowerKey(m->plugin->FormKey(st)));
            }
        }
    }
    return nvsi_[idx];
}

Finding NavWorld::Base(const char* rule, size_t idx, const std::string& navKey) {
    Finding f;
    f.rule = rule;
    f.plugin = members_[idx]->name;
    f.nav = cache_.Proper(navKey);
    return f;
}

void NavWorld::CheckMember(size_t idx, const Options& opt, std::vector<Finding>* out) {
    CheckNavs(idx, opt, out);
    CheckInfos(idx, opt, out);
    CheckDoors(idx, opt, out);
    CheckNonParent(idx, opt, out);
    CheckPaths(idx, opt, out);
}

namespace {
bool HasLinkTo(const Nav& n, Handle id) {
    for (const navfin::Tri& t : n.tris)
        for (int e = 0; e < 3; ++e)
            if (t.Link(e) && t.slot[e] < n.links.size() && n.links[t.slot[e]].nav == id) return true;
    return false;
}
}  // namespace

bool NavWorld::DoorIsDeleted(const std::string& key) {
    if (!doorsDone_) {
        doorsDone_ = true;
        for (NavCache::Loaded* m : members_)
            for (const navfin::ScanDoor& d : m->scan->doors) doorDeleted_[d.key] = d.deleted;
    }
    auto it = doorDeleted_.find(key);
    return it != doorDeleted_.end() && it->second;
}

void NavWorld::CheckNavs(size_t idx, const Options& opt, std::vector<Finding>* out) {
    NavCache::Loaded* me = members_[idx];
    std::map<std::string, std::unique_ptr<navint::TriGrid>> grids;
    for (const navfin::ScanNav& sn : me->scan->navs) {
        if (sn.deleted || !sn.hasNvnm) continue;
        const Nav* nav = cache_.NavOf(me, sn.stored, nullptr);
        if (!nav) continue;
        const std::string cellText = CellText(sn.cellKey);
        auto fin = [&](const char* rule) {
            Finding f = Base(rule, idx, sn.key);
            f.cell = cellText;
            return f;
        };
        // Inside the navmesh.
        {
            std::vector<navint::Issue> is;
            navint::CheckMesh(*nav, &is);
            if (opt.simulateSaveFlip) {
                Nav flipped = *nav;
                if (!navint::FlipDownfacing(&flipped).empty()) {
                    std::vector<navint::Issue> after;
                    navint::CheckMesh(flipped, &after);
                    std::vector<navint::Issue> merged;
                    for (navint::Issue& i : is)
                        if (std::string(i.rule) == navint::kDownfacing) merged.push_back(std::move(i));
                    for (navint::Issue& i : after)
                        if (std::string(i.rule) != navint::kDownfacing) merged.push_back(std::move(i));
                    is = std::move(merged);
                }
            }
            for (const navint::Issue& i : is) {
                if (!opt.Want(i.rule) || (i.mirror && !opt.keepMirrors)) continue;
                Finding f = fin(i.rule);
                f.tri = i.tri, f.edge = i.edge, f.tri2 = i.tri2, f.edge2 = i.edge2;
                f.what = i.what;
                if (i.omitted) f.count = i.omitted;
                out->push_back(std::move(f));
            }
        }
        // Disconnected parts the Creation Kit would split at its next save (every edge consistent): information only (the navmesh ops write such a navmesh like any other).
        if (opt.Want("C-NAVM-055") && nav->tris.size() >= 2) {
            const std::vector<std::vector<uint32_t>> parts = navfin::DisconnectedParts(*nav);
            if (parts.size() >= 2 && navfin::CheckSplitGate(*nav).wouldSplit) {
                Finding f = fin("C-NAVM-055");
                f.what = "this navmesh has " + std::to_string(parts.size()) + " disconnected parts whose edges are all consistent: the Creation Kit would split it into separate navmeshes with new FormIDs on its next save (information only: skqeedit does not split, and its navmesh ops write it like any other)";
                out->push_back(std::move(f));
            }
        }
        // Portals.
        const bool portals = opt.Want("C-NAVM-024") || opt.Want("C-NAVM-025") || opt.Want("C-NAVM-026") || opt.Want("C-NAVM-027") || opt.Want("C-NAVM-028");
        if (portals) {
            const NavRef* mine = nullptr;
            (void)mine;
            BuildInfoCells();
            // The world a navmesh is filed under: its cell's; none for a navmesh with no parent cell or flag 0x80000000 (the Creation Kit files both under its
            // scratch cell, observed in its logs), the same rule for the source and the target.
            std::string myWorld;
            bool myCellKnown = false;
            if (sn.cellKey.empty() || (sn.flags & 0x80000000u)) myCellKnown = true;
            else if (auto c = view_.cells.find(sn.cellKey); c != view_.cells.end()) myCellKnown = true, myWorld = view_.Cell(c->second).worldKey;
            for (size_t t = 0; t < nav->tris.size(); ++t)
                for (int e = 0; e < 3; ++e) {
                    const navfin::Tri& tr = nav->tris[t];
                    if (!tr.Link(e) || tr.slot[e] >= nav->links.size()) continue;
                    const navfin::ELink& L = nav->links[tr.slot[e]];
                    const std::string target = L.nav ? cache_.Text(L.nav) : std::string();
                    auto portal = [&](const char* rule, const std::string& what) {
                        if (!opt.Want(rule)) return;
                        Finding f = fin(rule);
                        f.tri = static_cast<int64_t>(t), f.edge = e;
                        f.other = target.empty() ? "0" : cache_.Proper(target);
                        f.what = "triangle " + std::to_string(t) + " edge " + std::to_string(e) + " has a portal (type " + std::to_string(L.type) + ") to " + (target.empty() ? std::string("navmesh 0") : f.other) +
                                 " triangle " + std::to_string(L.tri) + ": " + what;
                        out->push_back(std::move(f));
                    };
                    if (!L.nav || !view_.nvmi.count(target) || leftOut_.count(target)) {
                        portal("C-NAVM-024", L.nav ? "no navmesh info entry names that navmesh" : "the target navmesh is 0");
                        continue;
                    }
                    if (L.tri == 0xFFFF) {
                        portal("C-NAVM-025", "the target triangle is 0xFFFF");
                        continue;
                    }
                    const NavRef* tr2 = Ref(target);
                    if (!tr2 || !tr2->live) {
                        portal("C-NAVM-026", !tr2 ? "no plugin of the world holds that navmesh" : tr2->deleted ? "that navmesh is deleted" : "that navmesh has no geometry");
                        continue;
                    }
                    const Nav* tn = cache_.NavOf(tr2->file, view_.Nav(view_.navs.at(target)).stored, nullptr);
                    if (tn && L.tri >= tn->tris.size()) {
                        portal("C-NAVM-027", "that navmesh has " + std::to_string(tn->tris.size()) + " triangles");
                        continue;
                    }
                    const bool targetKnown = tr2->scratch || tr2->cellKnown;
                    const std::string targetWorld = tr2->scratch ? std::string() : tr2->worldKey;
                    if (myCellKnown && targetKnown && myWorld != targetWorld)
                        portal("C-NAVM-028", "that navmesh is in " + (targetWorld.empty() ? std::string("an interior cell") : "world " + cache_.Proper(targetWorld)) +
                                                 ", this one in " + (myWorld.empty() ? std::string("an interior cell") : "world " + cache_.Proper(myWorld)));
                }
        }
        // Door links to a door reference that is deleted.
        if (opt.Want("C-NAVM-039")) {
            std::set<navfin::Handle> said;
            for (const navfin::DLink& d : nav->doors) {
                if (!d.door || !said.insert(d.door).second || !DoorIsDeleted(cache_.Text(d.door))) continue;
                Finding f = fin("C-NAVM-039");
                f.other = cache_.Proper(d.door);
                f.what = "the navmesh has a door link to " + f.other + ", but that door reference is deleted (an invalid door portal)";
                out->push_back(std::move(f));
            }
        }
        // Against the other navmeshes of the cell.
        const bool between = opt.Want(navint::kCoincidentTight) || opt.Want(navint::kCoincidentLoose) || opt.Want(navint::kCollinearOverlap);
        const bool overlap = opt.Want("C-NAVM-035");
        // A navmesh flagged 0x80000000 is filed under the scratch cell: neither a subject nor a partner of these tests.
        if ((between || overlap) && !(sn.flags & 0x80000000u) && !sn.cellKey.empty() && sn.cellKey != "skyrim.esm:000025") {  // the generation scratch cell holds hundreds of unrelated navmeshes
            for (const std::string& ok : NavsOfCell(sn.cellKey)) {
                if (ok == sn.key) continue;
                const NavRef* oref = Ref(ok);
                if (!oref || !oref->live || oref->flag80) continue;
                const Nav* other = NavOf(ok);
                if (!other) continue;
                const bool bothOwn = oref->file == me;
                if (between && (!bothOwn || sn.key < ok)) {
                    std::vector<navint::Issue> is;
                    navint::CheckBetween(*nav, *other, &is);
                    for (const navint::Issue& i : is) {
                        if (!opt.Want(i.rule)) continue;
                        Finding f = fin(i.rule);
                        f.tri = i.tri, f.edge = i.edge, f.tri2 = i.tri2, f.edge2 = i.edge2;
                        f.other = cache_.Proper(ok);
                        f.what = i.what + " (other navmesh " + f.other + ")";
                        if (i.omitted) f.count = i.omitted;
                        out->push_back(std::move(f));
                    }
                }
                if (overlap) {
                    auto g = grids.find(ok);
                    if (g == grids.end()) g = grids.emplace(ok, std::make_unique<navint::TriGrid>(*other, true)).first;
                    const double share = navint::CentroidShare(*nav, *g->second);
                    if (share > opt.overlapShare) {
                        Finding f = fin("C-NAVM-035");
                        f.other = cache_.Proper(ok);
                        char b[64];
                        std::snprintf(b, sizeof(b), "%.0f%%", share * 100);
                        f.what = std::string(b) + " of this navmesh's triangles have their centre inside a triangle of " + f.other + " seen from above (" +
                                 (share >= 0.5 ? "the Creation Kit is likely to warn about this when the navmesh is saved" : "the Creation Kit warns only when a sample hits it") + ")";
                        out->push_back(std::move(f));
                    }
                }
            }
        }
    }
}

std::string NavWorld::InfoCellKey(const Nvmi& e) {
    char b[64];
    if (e.world == 0) return "i:" + cache_.Text(e.cell);
    std::snprintf(b, sizeof(b), ":%d,%d", e.gx, e.gy);
    return "w:" + cache_.Text(e.world) + b;
}

void NavWorld::BuildInfoCells() {
    if (dropsDone_) return;
    dropsDone_ = true;
    std::set<std::string> listed;
    for (size_t i = 0; i < members_.size(); ++i)
        for (const std::string& k : DeletedList(i)) listed.insert(k);
    for (const auto& [key, w] : view_.nvmi) {
        const NavRef* r = Ref(key);
        if (!r || !r->live || listed.count(key)) {
            dropped_.insert(key);
            if (listed.count(key)) leftOut_.insert(key);
            continue;
        }
        NavCache::Loaded* f = InfoFile(key);
        const Nvmi* e = f ? cache_.NvmiOf(f, w.sub) : nullptr;
        if (e && (e->flags & 0x08)) {  // flagged as having no triangles: left out of the map
            dropped_.insert(key);
            leftOut_.insert(key);
            continue;
        }
        if (e) infosOfCell_[InfoCellKey(*e)].push_back(key);
    }
}

void NavWorld::CheckInfos(size_t idx, const Options& opt, std::vector<Finding>* out) {
    NavCache::Loaded* me = members_[idx];
    if (!me->scan->hasNavi) return;
    const bool wantAny = opt.Want("C-NAVM-029") || opt.Want("C-NAVM-030") || opt.Want("C-NAVM-031") || opt.Want("C-NAVM-032") || opt.Want("C-NAVM-034") || opt.Want("C-NAVM-039") || opt.Want("C-NAVM-040");
    if (!wantAny) return;
    // Navmeshes deleted by a NAVI listed in more than one plugin.
    if (opt.Want("C-NAVM-034")) {
        std::set<std::string> earlier;
        std::map<std::string, std::string> by;
        for (size_t j = 0; j < idx; ++j)
            for (const std::string& k : DeletedList(j)) earlier.insert(k), by[k] = members_[j]->name;
        std::set<std::string> own;
        for (const std::string& k : DeletedList(idx)) {
            const bool again = earlier.count(k) || own.count(k);
            own.insert(k);
            if (!again) continue;
            Finding f = Base("C-NAVM-034", idx, k);
            f.other = by.count(k) ? by[k] : me->name;
            f.what = cache_.Proper(k) + " is in the deleted-navmesh list of " + me->name + " and of " + f.other;
            out->push_back(std::move(f));
        }
    }
    std::set<std::string> boundsCells;
    BuildInfoCells();
    for (const navfin::ScanNvmi& se : me->scan->nvmi) {
        const Nvmi* e = cache_.NvmiOf(me, se.sub);
        if (!e) continue;
        const std::string& key = se.key;
        const std::string cellText = e->world == 0 ? (e->cell ? cache_.Proper(cache_.Text(e->cell)) + " (interior)" : std::string("unknown cell"))
                                                   : "world " + cache_.Proper(cache_.Text(e->world)) + " grid " + std::to_string(e->gx) + "," + std::to_string(e->gy);
        auto fin = [&](const char* rule) {
            Finding f = Base(rule, idx, key);
            f.cell = cellText;
            return f;
        };
        boundsCells.insert(InfoCellKey(*e));
        const NavRef* r = Ref(key);
        if (!r || !r->live) {
            if (opt.Want("C-NAVM-040")) {
                Finding f = fin("C-NAVM-040");
                f.what = !r ? "the info entry has no navmesh record in the world" : r->deleted ? "the info entry's navmesh is deleted" : "the info entry's navmesh has no geometry";
                out->push_back(std::move(f));
            }
            continue;
        }
        if (leftOut_.count(key)) continue;  // the map leaves this entry out: the Creation Kit judges nothing about it
        const Nav* nav = NavOf(key);
        if (nav && nav->tris.empty()) {  // no triangles: the Creation Kit drops the entry when it saves, and judges nothing about it
            if (opt.Want("C-NAVM-040")) {
                Finding f = fin("C-NAVM-040");
                f.what = "the info entry's navmesh has no triangles";
                out->push_back(std::move(f));
            }
            continue;
        }
        // The model, from the black-box runs of the Creation Kit (the edge list and the preferred list of an entry, a real navmesh and an id with no entry):
        //  - the "no triangle portal between the two" check (030) walks BOTH lists, and gives the same line for an id with no info entry;
        //  - the "does not have a portal ... but the navmesh does" check (031) takes a target in either list as listed;
        //  - "a portal with no navmesh" (029) is not the line for an id with no entry. What is left for it: id 0, and an id whose info entry the map leaves out
        //    (deleted or empty navmesh, flag 0x08, listed as deleted): 63 of 63 in the zero-triangle and flags runs. Nothing else is known to trigger it.
        std::set<Handle> listed, said;
        for (int which = 0; which < 2; ++which) {
            for (Handle id : which == 0 ? e->edge : e->prefEdge) {
                listed.insert(id);
                if (!said.insert(id).second) continue;
                const std::string idKey = id ? cache_.Text(id) : std::string();
                if (!id || dropped_.count(idKey)) {
                    if (opt.Want("C-NAVM-029")) {
                        Finding f = fin("C-NAVM-029");
                        f.other = id ? cache_.Proper(idKey) : "0";
                        f.what = "the info entry lists a connection to " + (id ? f.other : std::string("navmesh 0")) + (id ? ", which the map leaves out (no navmesh)" : "");
                        out->push_back(std::move(f));
                    }
                    continue;
                }
                if (nav && opt.Want("C-NAVM-030") && !HasLinkTo(*nav, id)) {
                    Finding f = fin("C-NAVM-030");
                    f.other = cache_.Proper(idKey);
                    f.what = "the info entry lists a connection to " + f.other + (view_.nvmi.count(idKey) ? "" : " (which has no info entry)") + ", but no triangle edge of the navmesh has a portal to it";
                    out->push_back(std::move(f));
                }
            }
        }
        if (nav && opt.Want("C-NAVM-031")) {
            std::set<Handle> said;
            for (const navfin::ELink& L : nav->links) {
                if (!L.nav || L.tri == 0xFFFF || listed.count(L.nav) || cache_.Text(L.nav) == key || !said.insert(L.nav).second) continue;  // a portal to itself is not a connection
                const Nvmi* t = InfoOf(cache_.Text(L.nav));
                if (!t) continue;
                const bool adjoining = (e->world == 0 && t->world == 0 && e->cell == t->cell) ||
                                  (e->world != 0 && t->world == e->world && std::abs(t->gx - e->gx) <= 1 && std::abs(t->gy - e->gy) <= 1);
                if (!adjoining) continue;
                Finding f = fin("C-NAVM-031");
                f.other = cache_.Proper(L.nav);
                f.what = "the navmesh has a portal to " + f.other + ", which the info entry does not list";
                out->push_back(std::move(f));
            }
        }
        if (nav && opt.Want("C-NAVM-039")) {
            std::set<std::pair<uint32_t, Handle>> inInfo(e->doors.begin(), e->doors.end()), inNav;
            for (const navfin::DLink& d : nav->doors) inNav.insert({d.crc, d.door});
            for (const auto& d : inNav)
                if (!inInfo.count(d)) {
                    Finding f = fin("C-NAVM-039");
                    f.other = cache_.Proper(cache_.Text(d.second));
                    f.what = "the navmesh has a door link to " + f.other + " that the info entry does not list";
                    out->push_back(std::move(f));
                }
            for (const auto& d : inInfo)
                if (!inNav.count(d)) {
                    Finding f = fin("C-NAVM-039");
                    f.other = cache_.Proper(cache_.Text(d.second));
                    f.what = "the info entry lists a door link to " + f.other + " that the navmesh does not have";
                    out->push_back(std::move(f));
                }
        }
    }
    // A cell with several navmeshes of which fewer than all but one carry bounds.
    if (opt.Want("C-NAVM-032")) {
        BuildInfoCells();
        for (const std::string& ck : boundsCells) {
            auto it = infosOfCell_.find(ck);
            if (it == infosOfCell_.end() || it->second.size() < 2) continue;
            size_t withBounds = 0;
            for (const std::string& k : it->second) {
                const Nvmi* e = InfoOf(k);
                withBounds += e && e->hasIsland;
            }
            if (withBounds + 1 >= it->second.size()) continue;
            Finding f;
            f.rule = "C-NAVM-032";
            f.plugin = me->name;
            f.cell = ck.rfind("i:", 0) == 0 ? cache_.Proper(ck.substr(2)) + " (interior)" : "world " + cache_.Proper(ck.substr(2, ck.rfind(':') - 2)) + " grid " + ck.substr(ck.rfind(':') + 1);
            f.what = "the cell has " + std::to_string(it->second.size()) + " navmesh info entries and only " + std::to_string(withBounds) + " carry bounds: the Creation Kit says the cell should be refinalized";
            out->push_back(std::move(f));
        }
    }
}

void NavWorld::CheckDoors(size_t idx, const Options& opt, std::vector<Finding>* out) {
    if (!opt.Want("C-NAVM-033")) return;
    NavCache::Loaded* me = members_[idx];
    for (const navfin::ScanDoor& d : me->scan->doors) {
        if (d.deleted || !d.hasXndp || d.xndpKey.empty()) continue;
        const NavRef* r = Ref(d.xndpKey);
        if (!r || !r->live) continue;
        const Nav* nav = NavOf(d.xndpKey);
        if (!nav) continue;
        bool found = false;
        for (const navfin::DLink& dl : nav->doors) found = found || dl.tri == d.xndpTri;
        if (found) continue;
        Finding f = Base("C-NAVM-033", idx, d.xndpKey);
        f.cell = CellText(r->cellKey);
        f.tri = d.xndpTri;
        f.other = cache_.Proper(d.key);
        f.what = "door " + f.other + " names triangle " + std::to_string(d.xndpTri) + " of " + f.nav + " (XNDP), but the navmesh has no door link on that triangle";
        out->push_back(std::move(f));
    }
}

void NavWorld::CheckNonParent(size_t idx, const Options& opt, std::vector<Finding>* out) {
    if (!opt.Want("C-NAVM-036")) return;
    NavCache::Loaded* me = members_[idx];
    if (!me->plugin->info().esm) return;
    std::set<std::string> myMasters;
    for (const std::string& m : me->plugin->mastersUtf8()) myMasters.insert(LowerKey(m));
    for (const navfin::ScanNav& sn : me->scan->navs) {
        std::vector<size_t> held;
        for (size_t j = 0; j < idx; ++j)
            for (const navfin::ScanNav& o : members_[j]->scan->navs)
                if (o.key == sn.key) {
                    held.push_back(j);
                    break;
                }
        if (held.empty()) continue;
        const size_t f2 = held.size() >= 2 ? held[1] : held[0];
        NavCache::Loaded* other = members_[f2];
        if (!other->plugin->info().esm || myMasters.count(LowerKey(other->name))) continue;
        Finding f = Base("C-NAVM-036", idx, sn.key);
        f.cell = CellText(sn.cellKey);
        f.other = other->name;
        f.what = "this navmesh is held by " + me->name + " and " + other->name + ", two master files that do not depend on each other";
        out->push_back(std::move(f));
    }
}

std::set<size_t> NavWorld::PathScope(size_t idx, std::string* missing) const {
    std::set<size_t> in{idx};
    std::function<void(size_t)> walk = [&](size_t i) {
        for (const std::string& m : members_[i]->plugin->mastersUtf8()) {
            bool found = false;
            for (size_t j = 0; j < i; ++j)
                if (LowerKey(members_[j]->name) == LowerKey(m)) {
                    found = true;
                    if (in.insert(j).second) walk(j);
                }
            if (!found && missing && missing->empty()) *missing = m;
        }
    };
    walk(idx);
    return in;
}

std::string NavWorld::PathsNotJudged(size_t idx) const {
    // Only a member the rules could apply to: it has a NAVI or holds a navmesh.
    if (!members_[idx]->scan->hasNavi && members_[idx]->scan->navs.empty()) return std::string();
    std::string missing;
    PathScope(idx, &missing);
    return missing.empty() ? std::string() : missing + " is not in the list before " + members_[idx]->name;
}

// The graph the path list is judged in: the winners among the members `in` (the member and its masters, through their own), in load order.
NavWorld::PathWorld NavWorld::PathGraphOf(const std::set<size_t>& in) {
    PathWorld pw;
    std::vector<std::shared_ptr<FileScan>> scans;
    for (size_t j : in) scans.push_back(members_[j]->scan);
    const View* view = &view_;
    if (in.size() != members_.size()) {
        pw.view = std::make_unique<View>(navfin::BuildView(scans));
        view = pw.view.get();
    }
    pw.graph = std::make_unique<navnvpp::ViewGraph>(*view, std::move(scans));
    return pw;
}

// The road paths (NVPP) the active plugin's NAVI has: each navmesh a path or marker names that no path can use (one finding per navmesh and rule). NAVI is judged on the
// member itself (user's decision, 2026-11-30): its own path list against the navmeshes of the member and its masters (through their own), never against a later plugin's
// records or NAVI. A full load-order NAVI is not supported. A member with no path list of its own is judged as repair-nvpp acts on it: the list that wins among it and its
// masters, for the navmeshes the member itself holds a record of (it deletes or drops one the list names, or leaves it with no links). A member whose masters are not all
// among the members before it is not judged (PathsNotJudged).
void NavWorld::CheckPaths(size_t idx, const Options& opt, std::vector<Finding>* out) {
    if (!opt.Want("C-NAVM-050") && !opt.Want("C-NAVM-051") && !opt.Want("C-NAVM-052") && !opt.Want("C-NAVM-053") && !opt.Want("C-NAVM-054")) return;
    NavCache::Loaded* me = members_[idx];
    std::string missing;
    const std::set<size_t> in = PathScope(idx, &missing);
    if (!missing.empty()) return;
    // The path list: the member's own, else the one that wins among it and its masters (the last member of the scope that has one).
    size_t src = SIZE_MAX;
    for (size_t j : in)
        for (const auto& s : members_[j]->scan->naviSubs)
            if (s.sig == "NVPP") src = j;
    if (src == SIZE_MAX) return;
    const bool own = src == idx;
    std::set<std::string> mine;  // not the member's own list: the navmeshes the member holds a record of
    if (!own) {
        for (const navfin::ScanNav& sn : me->scan->navs) mine.insert(sn.key);
        if (mine.empty()) return;
    }
    const PathWorld pw = PathGraphOf(in);
    navnvpp::ViewGraph* graph = pw.graph.get();
    const std::string srcNote = own ? std::string() : " (the path list of " + members_[src]->name + ", which wins among " + me->name + " and its masters: " + me->name + " has none of its own)";
    for (const auto& sub : members_[src]->scan->naviSubs) {
        if (sub.sig != "NVPP") continue;
        navnvpp::Nvpp list;
        std::string why;
        const Plugin* pl = members_[src]->plugin.get();
        if (!navnvpp::Parse(sub.bytes.data(), sub.bytes.size(), [&](uint32_t st) { return navnvpp::ViewGraph::KeyIn(*pl, st); }, &list, &why)) {
            // A list that does not read is said, not skipped (it is under the rule that says a path names nothing the game can follow). Another plugin's list is its own finding.
            if (own && opt.Want("C-NAVM-053")) {
                Finding f = Base("C-NAVM-053", idx, std::string());
                f.what = "the navmesh path list (NVPP) does not read (" + why + "): none of its paths could be judged";
                out->push_back(std::move(f));
            }
            continue;
        }
        for (const navnvpp::Problem& p : navnvpp::Problems(list, *graph)) {
            if (!own && (p.key.empty() || !mine.count(p.key))) continue;
            const char* rule = p.use == navnvpp::Use::Deleted ? "C-NAVM-050"
                               : p.use == navnvpp::Use::Dropped ? "C-NAVM-051"
                               : (p.use == navnvpp::Use::NoLinks || p.use == navnvpp::Use::NoGeometry) ? "C-NAVM-052"
                                                                                                       : "C-NAVM-053";
            if (!opt.Want(rule)) continue;
            Finding f = Base(rule, idx, p.key);
            if (const NavRef* r = p.key.empty() ? nullptr : Ref(p.key)) f.cell = CellText(r->cellKey);
            const std::string name = p.key.empty() ? std::string("the null reference") : cache_.Proper(p.key);
            std::string what = std::string("the navmesh path list names ") + name + ", which is " + navnvpp::UseText(p.use);
            if (!p.paths.empty()) {
                std::string from, to;
                navnvpp::PathEnds(list, p.paths[0], &from, &to);
                what += ": path " + std::to_string(p.paths[0]) + (from.empty() ? std::string() : " (" + cache_.Proper(from) + " to " + cache_.Proper(to) + ")");
                if (p.paths.size() > 1) what += " and " + std::to_string(p.paths.size() - 1) + " more path(s)";
            }
            if (p.marker) what += p.paths.empty() ? " (it is a road marker)" : ", and it is a road marker";
            f.what = what + srcNote;
            f.other = p.paths.empty() ? std::string() : std::to_string(p.paths.size()) + " path(s)";
            out->push_back(std::move(f));
        }
        if (opt.Want("C-NAVM-054")) {
            for (const navnvpp::Hop& h : navnvpp::UnlinkedHops(list, *graph)) {
                if (!own && !mine.count(h.a) && !mine.count(h.b)) continue;
                Finding f = Base("C-NAVM-054", idx, h.a);
                if (const NavRef* r = Ref(h.a)) f.cell = CellText(r->cellKey);
                std::string from, to;
                navnvpp::PathEnds(list, h.paths[0], &from, &to);
                std::string what = "the navmesh path list goes from " + cache_.Proper(h.a) + " to " + cache_.Proper(h.b) + ", but no edge link of the first leads to the second: path " + std::to_string(h.paths[0]) +
                                   (from.empty() ? std::string() : " (" + cache_.Proper(from) + " to " + cache_.Proper(to) + ")");
                if (h.paths.size() > 1) what += " and " + std::to_string(h.paths.size() - 1) + " more path(s)";
                f.what = what + srcNote;
                f.other = std::to_string(h.paths.size()) + " path(s)";
                out->push_back(std::move(f));
            }
        }
    }
}

std::vector<std::string> NavIntegrityRuleIds() {
    std::vector<std::string> ids;
    for (int i = 18; i <= 55; ++i) {
        char b[16];
        std::snprintf(b, sizeof(b), "C-NAVM-%03d", i);
        ids.push_back(b);
    }
    return ids;
}

}  // namespace skqe::edit::navscan
