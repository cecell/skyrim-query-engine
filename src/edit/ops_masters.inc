    // --- clean-masters: masters a plugin still needs without a FormID pointing at them ------------------------------------------
    // Included inside Editor::Impl (ops.cpp). A master nothing points at (rule 1: a FormID of it) still stays when
    //   rule 2: a record the plugin overrides had, before the plugin, a winning copy held by that master (the plugin has to load
    //           after it to keep winning), unless the plugin's copy is the very same record as that winning copy;
    //   rule 3: a navmesh of the plugin has an edge link, or a path list (NVPP) of its navmesh info map has a step, into a navmesh whose
    //           winning copy before the plugin is that master's: the triangle indexes are that version's.
    // "Before the plugin" is the load order up to it (--load-order with --data; the plugin not being in it: the whole list), else the
    // plugin's own masters in list order (--data only). With no data the masters that could be needed are kept and a warning says so.

    struct MasterKeepNote {
        std::string master;
        int rule = 0;  // 1, 2 or 3
        std::string example;
    };
    // What OpCleanMasters kept, one entry per master that stayed (filled when the op says "report").
    std::vector<MasterKeepNote> masterKeeps_;

    // A dependency of the plugin on the winner of some record held by a master: a record it overrides (rule 2), or a navmesh
    // or path list step it names with triangle indexes (rule 3).
    struct MasterDep {
        int rule = 0;
        std::string key;      // the record whose winner matters (lower-case Owner.esm:XXXXXX)
        std::string example;  // what in the plugin depends on it
        uint32_t stored = 0;  // rule 2: the plugin's own record
        std::string naviKey, sig;  // rule 3 from a path list: the NAVI, and the path (or "M:" + marker) the step is on
    };

    // A path list (NVPP) read as keys: each path as its steps (lower-case Owner.esm:XXXXXX), and the road markers.
    struct MasterNvpp {
        std::vector<std::vector<std::string>> paths;
        std::vector<std::string> markers;
    };
    MasterNvpp MasterNvppOf(const Plugin& pl, const uint8_t* d, size_t n) const {
        MasterNvpp out;
        auto u32 = [&](size_t p) { return static_cast<uint32_t>(d[p] | d[p + 1] << 8 | d[p + 2] << 16 | static_cast<uint32_t>(d[p + 3]) << 24); };
        size_t p = 0;
        if (n < 4) return out;
        const uint32_t paths = u32(p);
        p += 4;
        for (uint32_t i = 0; i < paths; ++i) {
            if (p + 4 > n) return out;
            const uint32_t c = u32(p);
            p += 4;
            if (p + static_cast<uint64_t>(c) * 4 > n) return out;
            std::vector<std::string> path;
            for (uint32_t k = 0; k < c; ++k, p += 4) path.push_back(LowerKey(pl.FormKey(u32(p))));
            out.paths.push_back(std::move(path));
        }
        if (p + 4 > n) return out;
        const uint32_t markers = u32(p);
        p += 4;
        for (uint32_t i = 0; i < markers; ++i, p += 8) {
            if (p + 8 > n) return out;
            out.markers.push_back(LowerKey(pl.FormKey(u32(p))));
        }
        return out;
    }
    static std::string MasterPathSig(const std::vector<std::string>& path) {
        std::string s;
        for (const std::string& k : path) s += k + ">";
        return s;
    }

    // Which of the masters `candidates` (indexes) the plugin still needs by rules 2 and 3. *kept: master index -> note. *unjudged:
    // master index -> why it could not be judged (those stay too). Nothing is read when nothing could depend on a winner.
    bool MasterWinnerNeeds(const Value& op, const std::set<size_t>& candidates, std::map<size_t, MasterKeepNote>* kept,
                           std::map<size_t, std::string>* unjudged) {
        if (candidates.empty()) return true;
        std::string err;
        Bytes selfBytes;
        if (!doc.Serialize(&selfBytes, WriteOptions(), &err)) return Fail("internal", "the plugin does not serialize: " + err);
        std::unique_ptr<Plugin> self = Plugin::FromMemory(selfBytes.data(), selfBytes.size(), doc.name(), cat, &err);
        if (!self) return Fail("internal", "the plugin does not read back: " + err);
        const std::vector<std::string> masters = self->mastersUtf8();
        std::set<std::string> held;  // the keys the plugin holds a record of
        for (const Record& r : self->records())
            if (r.type != "TES4") held.insert(LowerKey(self->FormKey(r.formId)));
        std::vector<MasterDep> deps;
        for (const Record& r : self->records()) {
            if (r.type == "TES4") continue;
            const std::string key = LowerKey(self->FormKey(r.formId));
            if ((r.formId >> 24) < masters.size()) {
                MasterDep d;
                d.rule = 2, d.key = key, d.stored = r.formId;
                d.example = r.type + " " + self->FormKey(r.formId) + " (an override)";
                deps.push_back(std::move(d));
            }
            if ((r.flags & 0x20) != 0) continue;
            std::vector<Plugin::RawSub> subs;
            if (r.type != "NAVM" && r.type != "NAVI") continue;
            if (!self->RawSubrecords(r, &subs)) continue;
            auto addTarget = [&](uint32_t stored, const std::string& what, const std::string& naviKey = {}, const std::string& sig = {}) {
                if (stored == 0) return;
                const std::string tk = LowerKey(self->FormKey(stored));
                if (held.count(tk)) return;  // the plugin holds its own copy: the indexes are its own
                MasterDep d;
                d.rule = 3, d.key = tk, d.naviKey = naviKey, d.sig = sig;
                d.example = what + " " + self->FormKey(stored);
                deps.push_back(std::move(d));
            };
            if (r.type == "NAVM") {
                for (const Plugin::RawSub& sub : subs) {
                    if (sub.sig != "NVNM") continue;
                    std::vector<uint32_t> ids;
                    navfin::Nav nav;
                    std::string why;
                    const bool ok = navfin::ParseNvnm(
                        sub.bytes.data(), sub.bytes.size(),
                        [&ids](uint32_t v) {
                            for (size_t i = 0; i < ids.size(); ++i)
                                if (ids[i] == v) return static_cast<navfin::Handle>(i + 1);
                            ids.push_back(v);
                            return static_cast<navfin::Handle>(ids.size());
                        },
                        &nav, &why);
                    if (!ok) continue;
                    std::set<size_t> seen;
                    for (const navfin::ELink& l : nav.links) {
                        if (l.nav == 0 || l.nav > ids.size() || !seen.insert(l.nav).second) continue;
                        addTarget(ids[l.nav - 1], "NAVM " + self->FormKey(r.formId) + ": edge link (triangle " + std::to_string(l.tri) + ") into");
                    }
                }
            } else {
                for (const Plugin::RawSub& sub : subs) {
                    if (sub.sig != "NVPP") continue;
                    // A step is a dependency of the patch only on a path the patch changed: the paths the winning NAVI before the patch already
                    // has were copied, and their steps depend on nothing the patch added (the filter is below, where the winners are known).
                    const MasterNvpp np = MasterNvppOf(*self, sub.bytes.data(), sub.bytes.size());
                    const std::string nk = LowerKey(self->FormKey(r.formId));
                    auto addKey = [&](const std::string& tk, const std::string& sig) {
                        if (held.count(tk)) return;
                        MasterDep d;
                        d.rule = 3, d.key = tk, d.naviKey = nk, d.sig = sig;
                        d.example = "NAVI " + self->FormKey(r.formId) + ": path step on " + tk;
                        deps.push_back(std::move(d));
                    };
                    for (const auto& path : np.paths) {
                        std::set<std::string> seen;
                        for (const std::string& k : path)
                            if (seen.insert(k).second) addKey(k, MasterPathSig(path));
                    }
                    for (const std::string& k : np.markers) addKey(k, "M:" + k);
                }
            }
        }
        if (deps.empty()) return true;

        const std::wstring dir = DataDir(op);
        auto unjudge = [&](const std::string& why) {
            for (size_t m : candidates) (*unjudged)[m] = why;
            return true;
        };
        if (dir.empty()) return unjudge("it may be where an overridden record or a linked navmesh is won: no data folder was given, so the winners could not be read");
        // The plugins that count as before this one, in order.
        std::vector<std::string> order;
        if (!e.loadOrderPath_.empty()) {
            skqe::BuildOptions bo;
            bo.data = dir;
            bo.loadOrderFile = e.loadOrderPath_;
            std::string lerr;
            std::vector<std::string> missing;
            const std::vector<std::string> all = skqe::LoadOrder(bo, nullptr, &lerr, &missing);
            if (!lerr.empty()) return unjudge("the load order could not be built (" + lerr + ")");
            for (const std::string& n : all) {
                if (Lower(n) == Lower(doc.name())) break;
                order.push_back(n);
            }
        } else {
            order = masters;
        }
        std::map<std::string, std::unique_ptr<Plugin>> local;
        auto open = [&](const std::string& name) -> const Plugin* {
            if (dir == e.dataDir_) {
                NavFile* f = NavOpenFile(NavIndex(), name);
                return f->plugin.get();
            }
            const std::string low = Lower(name);
            auto it = local.find(low);
            if (it != local.end()) return it->second.get();
            std::string oerr;
            std::wstring p = dir;
            if (!p.empty() && p.back() != L'\\' && p.back() != L'/') p += L'\\';
            p += WidenUtf8(name);
            std::unique_ptr<Plugin> pl = GetFileAttributesW(p.c_str()) == INVALID_FILE_ATTRIBUTES ? nullptr : Plugin::Open(p, cat, &oerr);
            return (local[low] = std::move(pl)).get();
        };
        // Every master's own file has to be there and be in the list, or a winner could be misjudged.
        for (const std::string& m : masters) {
            bool inOrder = false;
            for (const std::string& n : order) inOrder = inOrder || Lower(n) == Lower(m);
            if (!inOrder) return unjudge(m + " is not in the load order before this plugin");
            if (!open(m)) return unjudge(m + " could not be read from the data folder");
        }
        std::map<std::string, size_t> masterIdx;
        for (size_t i = 0; i < masters.size(); ++i) masterIdx[Lower(masters[i])] = i;
        std::map<std::string, std::pair<const Plugin*, std::string>> winners;  // key -> the last copy before this plugin
        auto winnerOf = [&](const std::string& key) -> std::pair<const Plugin*, std::string> {
            auto it = winners.find(key);
            if (it != winners.end()) return it->second;
            std::pair<const Plugin*, std::string> w{nullptr, std::string()};
            for (size_t k = order.size(); k-- > 0;) {
                const Plugin* p = open(order[k]);
                if (!p) continue;
                if (NopRecordIn(*p, key)) {
                    w = {p, order[k]};
                    break;
                }
            }
            return winners[key] = w;
        };
        std::map<std::string, std::set<std::string>> naviSigs;  // a NAVI -> the paths (and markers) its winner before this plugin has
        auto sigsOf = [&](const std::string& naviKey) -> const std::set<std::string>& {
            auto it = naviSigs.find(naviKey);
            if (it != naviSigs.end()) return it->second;
            std::set<std::string>& out = naviSigs[naviKey];
            auto nw = winnerOf(naviKey);
            if (!nw.first) return out;
            const Record* nr = NopRecordIn(*nw.first, naviKey);
            std::vector<Plugin::RawSub> subs;
            if (nr && nw.first->RawSubrecords(*nr, &subs))
                for (const Plugin::RawSub& sub : subs) {
                    if (sub.sig != "NVPP") continue;
                    const MasterNvpp np = MasterNvppOf(*nw.first, sub.bytes.data(), sub.bytes.size());
                    for (const auto& path : np.paths) out.insert(MasterPathSig(path));
                    for (const std::string& k : np.markers) out.insert("M:" + k);
                }
            return out;
        };
        for (const MasterDep& d : deps) {
            if (!d.naviKey.empty() && sigsOf(d.naviKey).count(d.sig)) continue;  // a path the patch copied as it was
            auto w = winnerOf(d.key);
            if (!w.first) continue;
            auto mi = masterIdx.find(Lower(w.second));
            if (mi == masterIdx.end() || !candidates.count(mi->second)) continue;
            auto have = kept->find(mi->second);
            if (have != kept->end() && have->second.rule <= d.rule) continue;
            if (d.rule == 2) {
                const Record* mine = self->Find(d.stored);
                const Record* theirs = NopRecordIn(*w.first, d.key);
                if (mine && theirs && NopSameRecord(*self, *mine, *w.first, *theirs)) continue;  // the very copy it wins with already
            }
            MasterKeepNote n;
            n.master = masters[mi->second];
            n.rule = d.rule;
            n.example = d.example + ": its winning copy before this plugin is in " + w.second;
            (*kept)[mi->second] = std::move(n);
        }
        return true;
    }
