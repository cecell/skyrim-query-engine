    // --- clean-masters: masters a plugin still needs without a FormID pointing at them ------------------------------------------
    // Included inside Editor::Impl (ops.cpp). A master nothing points at (rule 1: a FormID of it) still stays when
    //   rule 2: the plugin overrides a record that master also holds a copy of, and the plugin's copy differs from that master's
    //           (the plugin carries that master's changes and has to load after it, whether or not that copy is the one winning before the
    //           plugin: a patch between two mods that only touches vanilla records keeps both; this is the rule, accepted by the user);
    //           a copy identical to the master's adds no dependency;
    //   rule 3: a navmesh of the plugin has an edge link, or a path list (NVPP) of its navmesh info map has a step, into a navmesh whose
    //           winning copy before the plugin is that master's: the triangle indexes are that version's.
    // Rule 2 reads the masters' files only. "Before the plugin" (rule 3) is the load order up to it (--load-order with --data; the plugin
    // not being in it: the whole list), else the plugin's own masters in list order (--data only). Rules 2 and 3 need the data folder:
    // a plugin where they could matter and no data folder is refused (needs_data); "winners":false judges by FormIDs only.
// Rule 3 also keeps a master whose copy wins among the plugin's own masters (through theirs): that is the view a navmesh re-route is built
// from. "winners_among_masters":true (the navmesh ops' master step) judges by that view alone.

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
        std::string owner;    // its owner (lower case) and object ID, split once
        uint32_t id = 0;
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

    // Whether two decoded values say the same for the master rules: unused and padding members and the OFST field are left out, a FormID
    // text ("Owner.esm:XXXXXX") compares without regard to the case of the owner's name, and where one plugin is localized a text against
    // its string ID (the other form of the same string) counts as equal.
    static bool MasterSameValue(const Value& a, const Value& b, bool localized) {
        auto isFormText = [](const std::string& s) {
            const size_t c = s.rfind(':');
            return c != std::string::npos && c > 4 && s.size() - c - 1 == 6;
        };
        if (a.kind() != b.kind()) {
            if (localized && (a.IsString() || b.IsString())) return true;
            int64_t x, y;
            return a.ToInt(&x) && b.ToInt(&y) && x == y;
        }
        switch (a.kind()) {
            case Value::Kind::Map: {
                auto skip = [](const std::string& k) { return k == "unused" || k == "padding" || k == "pad" || k.rfind("unused_", 0) == 0; };
                size_t na = 0, nb = 0;
                for (const auto& [k, v] : a.Members()) {
                    if (skip(k)) continue;
                    ++na;
                    const Value* o = b.Find(k);
                    if (!o || !MasterSameValue(v, *o, localized)) return false;
                }
                for (const auto& [k, v] : b.Members())
                    if (!skip(k)) ++nb;
                return na == nb;
            }
            case Value::Kind::List: {
                if (a.Items().size() != b.Items().size()) return false;
                for (size_t i = 0; i < a.Items().size(); ++i)
                    if (!MasterSameValue(a.Items()[i], b.Items()[i], localized)) return false;
                return true;
            }
            case Value::Kind::String:
                if (a.AsString() == b.AsString()) return true;
                return isFormText(a.AsString()) && isFormText(b.AsString()) && Lower(a.AsString()) == Lower(b.AsString());
            default:
                return JsonOf(a) == JsonOf(b);
        }
    }
    // Two records for rule 2: the same type, flags (the compression bit aside) and decoded fields, without the noise a rewrite adds (see
    // MasterSameValue; a missing or different OFST, the world's cell offset table, is left out).
    static bool MasterSameRecord(const Plugin& a, const Record& ra, const Plugin& b, const Record& rb) {
        if (ra.type != rb.type || ((ra.flags ^ rb.flags) & ~0x00040000u) != 0) return false;
        const bool localized = a.localized() != b.localized();
        auto strip = [](const std::vector<Field>& in) {
            std::vector<const Field*> out;
            for (const Field& f : in)
                if (f.sig != "OFST") out.push_back(&f);
            return out;
        };
        const std::vector<Field> fa = a.Fields(ra), fb = b.Fields(rb);
        const std::vector<const Field*> sa = strip(fa), sb = strip(fb);
        if (sa.size() != sb.size()) return false;
        for (size_t i = 0; i < sa.size(); ++i)
            if (sa[i]->sig != sb[i]->sig || !MasterSameValue(sa[i]->value, sb[i]->value, localized)) return false;
        return true;
    }

    // Which of the masters `candidates` (indexes) the plugin still needs by rules 2 and 3. *kept: master index -> note. *unjudged:
    // master index -> why it could not be judged (those stay too). Nothing is read when nothing could depend on a master's copy.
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
            if ((r.formId >> 24) < masters.size() && r.type != "NAVI") {  // the navmesh info map is one record every navmesh plugin overrides: its dependencies are rule 3's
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
        if (dir.empty())
            return Fail("needs_data", doc.name() + " overrides records of its masters or has navmesh links, and which masters it still needs depends on what those masters hold: give --data (and --load-order), or \"winners\":false to judge by FormIDs only");
        auto unjudgeAll = [&](const std::string& why) {
            for (size_t m : candidates) (*unjudged)[m] = why;
        };
        auto splitKey = [](const std::string& key, std::string* owner, uint32_t* id) {
            const size_t colon = key.rfind(':');
            *owner = key.substr(0, colon);
            *id = static_cast<uint32_t>(strtoul(key.c_str() + colon + 1, nullptr, 16)) & 0xFFFFFF;
        };
        for (MasterDep& d : deps) splitKey(d.key, &d.owner, &d.id);

        // Every plugin opened once, with its masters as a lookup (a record is found by its owner's name, not by walking the master list).
        struct Opened {
            const Plugin* p = nullptr;
            std::string name;
            std::unordered_map<std::string, uint32_t> ownerIndex;  // lower-case master name (and its own) -> index
        };
        std::map<std::string, std::unique_ptr<Plugin>> local;
        std::map<const Plugin*, Opened> infos;
        auto openPlugin = [&](const std::string& name) -> const Plugin* {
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
        auto infoOf = [&](const Plugin* p) -> const Opened& {
            auto it = infos.find(p);
            if (it != infos.end()) return it->second;
            Opened o;
            o.p = p;
            o.name = p->nameUtf8();
            const std::vector<std::string> pm = p->mastersUtf8();
            for (size_t i = 0; i < pm.size(); ++i) o.ownerIndex.emplace(Lower(pm[i]), static_cast<uint32_t>(i));
            o.ownerIndex.emplace(Lower(p->nameUtf8()), static_cast<uint32_t>(pm.size()));
            return infos.emplace(p, std::move(o)).first->second;
        };
        auto recordOf = [&](const Opened& o, const std::string& owner, uint32_t id) -> const Record* {
            auto it = o.ownerIndex.find(owner);
            return it == o.ownerIndex.end() ? nullptr : o.p->Find((it->second << 24) | id);
        };

        // The masters that could be kept, as opened plugins. One whose file cannot be read stays with a warning.
        std::map<size_t, const Opened*> cand;
        for (size_t m : candidates) {
            const Plugin* p = openPlugin(masters[m]);
            if (!p) (*unjudged)[m] = masters[m] + " could not be read from the data folder";
            else cand[m] = &infoOf(p);
        }
        // Masters whose order the engine forces for rule 2: the five base masters, and an ESM-flagged master of a plugin that is not ESM-flagged.
        const bool selfEsm = (self->header().flags & 1) != 0;
        auto forcedFirst = [&](size_t m) {
            const std::string low = Lower(masters[m]);
            if (low == "skyrim.esm" || low == "update.esm" || low == "dawnguard.esm" || low == "hearthfires.esm" || low == "dragonborn.esm") return true;
            auto c = cand.find(m);
            return !selfEsm && c != cand.end() && (c->second->p->header().flags & 1) != 0;
        };
        // Whether master K loads after the master named `low` (lower case): it is one of K's masters, directly or through theirs.
        std::map<const Plugin*, std::set<std::string>> closures;
        auto loadsAfter = [&](const Opened* k, const std::string& low) {
            auto it = closures.find(k->p);
            if (it == closures.end()) {
                std::set<std::string>& out = closures[k->p];
                std::vector<std::string> todo = k->p->mastersUtf8();
                while (!todo.empty()) {
                    const std::string n = Lower(todo.back());
                    todo.pop_back();
                    if (!out.insert(n).second) continue;
                    if (const Plugin* p = openPlugin(n))
                        for (const std::string& mm : p->mastersUtf8()) todo.push_back(mm);
                }
                it = closures.find(k->p);
            }
            return it->second.count(low) != 0;
        };
        auto keepNote = [&](size_t m, int rule, const MasterDep& d, const std::string& how) {
            MasterKeepNote n;
            n.master = masters[m];
            n.rule = rule;
            n.example = d.example + ": " + how;
            (*kept)[m] = std::move(n);
        };

        // Rule 2: a record the plugin overrides that a candidate master also holds a copy of, differing from the plugin's. A copy that is
        // the very copy of some master (any of them) is context taken from it and adds no dependency on the others. Only the candidates
        // are asked first, and the load order plays no part. Rule 3 keys no candidate holds are dropped here.
        std::vector<const MasterDep*> toWalk;
        std::vector<const Opened*> everyMaster;  // read lazily, only when a candidate's copy differs
        bool everyRead = false;
        for (const MasterDep& d : deps) {
            if (d.rule == 2) {
                const Record* mine = nullptr;
                std::vector<size_t> differing;
                for (const auto& [m, o] : cand) {
                    if (kept->count(m)) continue;
                    if (forcedFirst(m)) continue;  // loads first whatever the list says: keeping it would only be for sorting
                    const Record* theirs = recordOf(*o, d.owner, d.id);
                    if (!theirs) continue;
                    if (!mine) mine = self->Find(d.stored);
                    if (mine && MasterSameRecord(*self, *mine, *o->p, *theirs)) continue;  // the very copy it has already: no dependency
                    differing.push_back(m);
                }
                if (differing.empty() || !mine) continue;
                if (!everyRead) {
                    everyRead = true;
                    for (const std::string& mn : masters)
                        if (const Plugin* p = openPlugin(mn)) everyMaster.push_back(&infoOf(p));
                }
                // The plugin's copy equal to master K's copy is context taken from K (or a revert to K's version): the differing masters K
                // itself loads after (its masters, transitively) are covered; any other differing master changed the record and the plugin
                // has to load after it.
                std::vector<const Opened*> equalTo;
                for (const Opened* o : everyMaster) {
                    const Record* theirs = recordOf(*o, d.owner, d.id);
                    if (theirs && MasterSameRecord(*self, *mine, *o->p, *theirs)) equalTo.push_back(o);
                }
                for (size_t m : differing) {
                    bool covered = false;
                    for (const Opened* k : equalTo) covered = covered || loadsAfter(k, Lower(masters[m]));
                    if (!covered) keepNote(m, 2, d, equalTo.empty() ? "differs from its copy in " + masters[m] + " and from every other master's"
                                                                    : "differs from its copy in " + masters[m] + ", which " + equalTo.front()->name + " (whose copy it equals) does not load after");
                }
            } else {
                for (const auto& [m, o] : cand)
                    if (recordOf(*o, d.owner, d.id)) {
                        toWalk.push_back(&d);
                        break;
                    }
            }
        }
        bool open3 = false;  // a candidate rule 3 could still keep
        for (const auto& [m, o] : cand) open3 = open3 || !kept->count(m);
        if (!open3 || toWalk.empty()) return true;

        // Rule 3: the plugins that count as before this one, in order.
        std::vector<std::string> order;
        if (!e.loadOrderPath_.empty()) {
            skqe::BuildOptions bo;
            bo.data = dir;
            bo.loadOrderFile = e.loadOrderPath_;
            std::string lerr;
            std::vector<std::string> missing;
            const std::vector<std::string> all = skqe::LoadOrder(bo, nullptr, &lerr, &missing);
            if (!lerr.empty()) {
                unjudgeAll("the load order could not be built (" + lerr + ")");
                return true;
            }
            bool found = false;
            for (const std::string& n : all) {
                if (Lower(n) == Lower(doc.name())) {
                    found = true;
                    break;
                }
                order.push_back(n);
            }
            if (!found) res.notes.push_back(doc.name() + " is not in the load order: every plugin of the list counts as before it");
        } else {
            order = masters;
        }
        // Every master's own file has to be there and be in the list, or a winner could be misjudged.
        for (const std::string& m : masters) {
            bool inOrder = false;
            for (const std::string& n : order) inOrder = inOrder || Lower(n) == Lower(m);
            if (!inOrder) {
                unjudgeAll(m + " is not in the load order before this plugin");
                return true;
            }
            if (!openPlugin(m)) {
                unjudgeAll(m + " could not be read from the data folder");
                return true;
            }
        }
        std::map<std::string, size_t> masterIdx;
        for (size_t i = 0; i < masters.size(); ++i) masterIdx[Lower(masters[i])] = i;
        std::set<std::string> unreadable;  // plugins of the order that cannot be opened: a winner may be misjudged
        // Two views of "before this plugin": the load order up to it, and the plugin's masters (through their own) only, which is where a navmesh
        // re-route is searched (the NAVI of a plugin is built with what is present). The navmesh ops judge by the second alone: a master a route
        // step was built on is never dropped because a plugin the patch does not have as a master overrides the same navmesh. clean-masters
        // keeps both: a master is also kept when its copy is the winner among the plugin's masters.
        const bool mastersOnly = BoolOr(op, "winners_among_masters", false);
        struct Judge {
            std::vector<std::string> ord;
            std::map<std::string, std::pair<const Opened*, std::string>> winners;  // key -> the last copy before this plugin
            std::map<std::string, std::set<std::string>> naviSigs;  // a NAVI -> the paths (and markers) its winner before this plugin has
        };
        Judge jAll, jM;
        jAll.ord = order;
        {
            std::set<std::string> present;
            std::function<void(const std::string&)> walkM = [&](const std::string& name) {
                if (!present.insert(Lower(name)).second) return;
                if (const Plugin* p = openPlugin(name))
                    for (const std::string& mm : p->mastersUtf8()) walkM(mm);
            };
            for (const std::string& m : masters) walkM(m);
            for (const std::string& n : order)
                if (present.count(Lower(n))) jM.ord.push_back(n);
        }
        auto winnerOf = [&](Judge& j, const std::string& key) -> std::pair<const Opened*, std::string> {
            auto it = j.winners.find(key);
            if (it != j.winners.end()) return it->second;
            std::string owner;
            uint32_t id = 0;
            splitKey(key, &owner, &id);
            std::pair<const Opened*, std::string> w{nullptr, std::string()};
            for (size_t k = j.ord.size(); k-- > 0;) {
                const Plugin* p = openPlugin(j.ord[k]);
                if (!p) {
                    unreadable.insert(j.ord[k]);
                    continue;
                }
                const Opened& o = infoOf(p);
                if (recordOf(o, owner, id)) {
                    w = {&o, j.ord[k]};
                    break;
                }
            }
            return j.winners[key] = w;
        };
        auto sigsOf = [&](Judge& j, const std::string& naviKey) -> const std::set<std::string>& {
            auto it = j.naviSigs.find(naviKey);
            if (it != j.naviSigs.end()) return it->second;
            std::set<std::string>& out = j.naviSigs[naviKey];
            auto nw = winnerOf(j, naviKey);
            if (!nw.first) return out;
            std::string owner;
            uint32_t id = 0;
            splitKey(naviKey, &owner, &id);
            const Record* nr = recordOf(*nw.first, owner, id);
            std::vector<Plugin::RawSub> subs;
            if (nr && nw.first->p->RawSubrecords(*nr, &subs))
                for (const Plugin::RawSub& sub : subs) {
                    if (sub.sig != "NVPP") continue;
                    const MasterNvpp np = MasterNvppOf(*nw.first->p, sub.bytes.data(), sub.bytes.size());
                    for (const auto& path : np.paths) out.insert(MasterPathSig(path));
                    for (const std::string& k : np.markers) out.insert("M:" + k);
                }
            return out;
        };
        for (const MasterDep* dp : toWalk) {
            const MasterDep& d = *dp;
            auto judge = [&](Judge& j, const char* view) {
                if (!d.naviKey.empty() && sigsOf(j, d.naviKey).count(d.sig)) return;  // a path the patch copied as it was
                auto w = winnerOf(j, d.key);
                if (!w.first) return;
                auto mi = masterIdx.find(Lower(w.second));
                if (mi == masterIdx.end() || !candidates.count(mi->second)) return;
                auto have = kept->find(mi->second);
                if (have != kept->end() && have->second.rule <= d.rule) return;
                keepNote(mi->second, 3, d, std::string("its winning copy ") + view + " is in " + w.second);
            };
            if (!mastersOnly) judge(jAll, "before this plugin");
            if (mastersOnly || !e.loadOrderPath_.empty()) judge(jM, "among this plugin's masters");
        }
        if (!unreadable.empty())
            unjudgeAll(std::to_string(unreadable.size()) + " plugin(s) of the load order could not be read (" + *unreadable.begin() + (unreadable.size() > 1 ? ", ..." : "") +
                       "), so a winner may be misjudged");
        return true;
    }
