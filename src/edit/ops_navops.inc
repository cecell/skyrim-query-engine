    // --- drop-navmesh, undelete-navmesh, delete-navmesh ----------------------------------------------------------------
    // Included inside Editor::Impl (ops.cpp); nav_ops.h has the pure parts.
    //
    // drop-navmesh moves every vertex of a navmesh down by one amount so that its lowest vertex sits at z -29999 (the shape
    // is kept), then finalizes the navmesh's cell (finalize-navmesh does the work: portals, door links, grids, the navmesh info
    // map). Without a patch ("patch":"no") the document is the plugin that holds the navmesh. With one ("patch":"yes") the
    // document is a new, empty plugin: it gets the overrides the finalize needs and nothing else (see NopSteps), is cleaned of
    // records identical to the copy its masters give them and of masters nothing needs, and is named by the result ("patch_name").
    // undelete-navmesh first takes the deleted flag off the navmesh and fills it again from the version before it in the
    // plugin's masters, then drops it. delete-navmesh removes a navmesh the plugin made, and every reference to it.

    // The plugin files read, in load order.
    struct NopFile {
        std::string name;  // as the load order spells it
        NavFile* nf = nullptr;
        std::shared_ptr<navfin::FileScan> scan;
    };
    struct NopLo {
        std::vector<NopFile> files;
        std::map<std::string, size_t> rank;  // lower-case name -> index in files
        const NopFile* Find(const std::string& name) const {
            auto it = rank.find(Lower(name));
            return it == rank.end() ? nullptr : &files[it->second];
        }
    };

    // The cells that matter for a navmesh: its own, and for an exterior cell the orthogonal neighbours that exist.
    struct NopArea {
        bool exterior = false;
        std::string cellKey, world;
        int gx = 0, gy = 0;
        std::set<std::pair<int, int>> grid;  // the grid positions of the cells below (exterior)
        std::vector<std::string> cells;      // the CELL keys, the navmesh's own first
    };

    // Files forced as finalize's input (finalize in a patch reads the patch's scope, not the load order up to it).
    std::vector<std::string> finForced_;
    // Navmeshes (lower-case keys) whose island data finalize computes again where the cell's navmeshes overlap: the ops that move one say which.
    std::set<std::string> finIslandKeys_;
    // The navmeshes (proper names) whose island section a finalize run wrote as a box only; the ops that set finIslandKeys_ read it after finalize and report it.
    std::vector<std::string> finBoxOnlyDone_;
    void NopReportBoxOnly(Value* rep) {
        std::vector<std::string> done;
        for (const std::string& n : finBoxOnlyDone_)
            if (std::find(done.begin(), done.end(), n) == done.end()) done.push_back(n);
        finBoxOnlyDone_.clear();
        if (done.empty()) return;
        rep->Set("island_data_box_only_for", NopStrList(done));
        std::string list;
        for (const std::string& n : done) list += (list.empty() ? "" : ", ") + n;
        Warn("the cell's navmeshes overlap: the simplified island outline is not reproduced for " + list + " (box only)");
    }

    static Value NopStrList(const std::vector<std::string>& v) {
        Value l = Value::List();
        for (const std::string& s : v) l.Items().push_back(Value::Str(s));
        return l;
    }

    // What the ops do, step by step, as implemented (the answer to "what is involved?").
    static Value NopSteps(bool undelete) {
        std::vector<std::string> s;
        s.push_back("Ask: create a patch for the load order if one is needed? (patch yes | no | explain)");
        s.push_back("No: the plugin that holds the navmesh (read from the data folder, never written there) gets the drop and a finalize of the navmesh's cell (scope 1: the plugin itself, with the load order before it), which also rebuilds its navmesh info; it is saved with --out.");
        if (undelete) s.push_back("Undelete first: the deleted flag goes and the navmesh is filled again from the last version of it among the plugin's masters (none: refused, delete-navmesh is the way). Then the same as below.");
        s.push_back("Yes, 1: if the navmesh is overridden later in the load order, the Compiled Masters are listed: the five base masters, the plugin that holds the navmesh (Dropped NAVM Plugin) and its masters, the Override Plugin and its masters, in load order.");
        s.push_back("Yes, 2: scope. The patch holds the Necessary Records of the Relevant CELLs (the navmesh's cell and, outdoors, its existing orthogonal neighbours): their winning navmeshes, and the load doors (a door reference with a teleport) found by position, persistent ones stored under the world's persistent cell included. The whole load order is scanned for the plugins that hold winning Necessary Records (LO Winning Plugins). A plugin counts as LO Winning Plugin when it holds a winning navmesh or load door there, or wins a Relevant CELL or the world record. Only the Dropped NAVM Plugin and the Override Plugin (or plugins already among the Compiled Masters): the Compiled Masters are the Scoped Plugins and nothing is asked. Otherwise patch_scope is asked: pair (only the Dropped NAVM Plugin and the Override Plugin) or load-order (every plugin and record found).");
        s.push_back("Yes, 3: masters, in load order: pair: the Compiled Masters; load-order: those plus the LO Winning Plugins and their masters. At the end the masters the patch does not need (see step 11) are taken out.");
        s.push_back("Yes, 4: the name, at most 80 characters with the extension: '<Dropped> LO NAVM patch.esp' (load-order), '<Dropped>-<Override> patch.esp' (pair; '<Dropped> patch.esp' with no override). Too long: camel case without spaces, then every base name cut by the same number of characters. A name that exists (in the data folder or the output folder) is refused (patch_name_exists; name sets one, patch_name_numbered adds a number). The patch is ESL-flagged when it qualifies (esl auto).");
        s.push_back("Yes, 5: the winning versions of the Relevant CELLs, as context, from the Scoped Plugins.");
        s.push_back("Yes, 6: the original navmesh from the Dropped NAVM Plugin (never another plugin's copy), then every other winning navmesh of the Relevant CELLs and the winning load doors in them, from the Scoped Plugins.");
        s.push_back("Yes, 7: for every load door: its winning partner door and the winning cell it leads to (as context).");
        s.push_back("Yes, 8: whatever else the finalize of the cell has to write is copied by it from the Scoped Plugins and listed (step8_added).");
        s.push_back("Yes, 9: the navmesh is dropped (every vertex down so the lowest is at -29999). Door markers: each load door whose teleport marker lay on the navmesh (as the load order's winning copy or the Dropped NAVM Plugin's had it) and now lies on no other live navmesh of the cell gets a new marker in front of it (door-markers fix, the default; door-markers report only lists them): the partner door's XTEL position and heading are written in the patch, up to 300 units from the door; a door with no place is listed in doors_for_manual_handling with the reason. Doors whose XNDP names the dropped navmesh are in the patch. Then the navmesh's cell (and the cell a moved marker lies in) is finalized in the patch, which rebuilds the navmesh info (NAVI); an XNDP that still names the dropped navmesh is taken off.");
        s.push_back("Yes, 10: records identical to the copy their masters give them (the last copy among the patch's masters) are removed, cells that hold changed children stay; then records identical to their defining master (clean-itm).");
        s.push_back("Yes, 11: masters, last, after the cleaning and the navmesh info: a master stays when (1) a record left in the patch has a FormID of it, (2) a record left overrides a record whose winning copy before the patch (the load order up to it) is that master's (unless the patch's copy is the same record), or (3) a navmesh left has edge links, or the navmesh info map path steps, into a navmesh whose winning copy among the patch's masters (through their own; what is present, and where the re-routes were built) is that master's (the triangle indexes are that version's). The others are removed (clean-masters). masters_kept says which rule kept each and an example.");
        Value l = Value::List();
        for (const std::string& x : s) l.Items().push_back(Value::Str(x));
        return l;
    }

    // The load order's plugins, opened and scanned (cells, navmeshes, doors, the navmesh info map).
    bool NopReadLoadOrder(NopLo* lo) {
        if (e.dataDir_.empty() || e.loadOrderPath_.empty()) return Fail("needs_data", "the navmesh ops read the load order's plugins: give --data and --load-order");
        skqe::BuildOptions bo;
        bo.data = e.dataDir_;
        bo.loadOrderFile = e.loadOrderPath_;
        std::string err;
        std::vector<std::string> missing;
        const std::vector<std::string> order = skqe::LoadOrder(bo, nullptr, &err, &missing);
        if (!err.empty()) return Fail("load_order", "the load order could not be built: " + err);
        static const char* const kBase[] = {"Skyrim.esm", "Update.esm", "Dawnguard.esm", "HearthFires.esm", "Dragonborn.esm"};
        for (const std::string& m : missing) {
            bool base = false;
            for (const char* b : kBase) base = base || Lower(b) == Lower(m);
            if (!base && Lower(m) != Lower(doc.name())) Warn(m + " is in the load order but not in the data folder: it was not read");
        }
        Editor::NavCache& cache = NavIndex();
        for (const std::string& name : order) {
            NavFile* f = NavOpenFile(cache, name);
            if (!f->plugin) {
                Warn(name + " " + f->error + ": its cells, navmeshes and doors were not read");
                continue;
            }
            if (!f->scan) f->scan = navfin::ScanFile(*f->plugin, f->name);
            lo->rank[Lower(name)] = lo->files.size();
            lo->files.push_back({FinListedName(e.dataDir_, name), f, f->scan});
        }
        return true;
    }

    // A plugin and its masters, through their own, as the load order spells them.
    void NopClosure(const NopLo& lo, const std::string& name, std::set<std::string>* out) {
        const NopFile* f = lo.Find(name);
        if (!f || !out->insert(Lower(name)).second) return;
        for (const std::string& m : f->nf->plugin->mastersUtf8()) NopClosure(lo, m, out);
    }

    std::vector<std::string> NopSorted(const NopLo& lo, const std::set<std::string>& names) {
        std::vector<std::pair<size_t, std::string>> v;
        for (const std::string& n : names) {
            auto it = lo.rank.find(n);
            if (it != lo.rank.end()) v.push_back({it->second, lo.files[it->second].name});
        }
        std::sort(v.begin(), v.end());
        std::vector<std::string> out;
        for (auto& p : v) out.push_back(p.second);
        return out;
    }

    navfin::View NopViewOf(const NopLo& lo, const std::vector<std::string>& names) {
        std::vector<std::shared_ptr<navfin::FileScan>> scans;
        for (const std::string& n : names)
            if (const NopFile* f = lo.Find(n)) scans.push_back(f->scan);
        return navfin::BuildView(scans);
    }

    // The relevant cells of a navmesh's cell, from a view that has them.
    bool NopAreaOf(const navfin::View& v, const std::string& cellKey, NopArea* a, std::string* why) {
        auto it = v.cells.find(cellKey);
        if (it == v.cells.end()) {
            *why = cellKey + " is not a cell of this load order";
            return false;
        }
        const navfin::ScanCell& c = v.Cell(it->second);
        a->cellKey = cellKey;
        a->exterior = !c.worldKey.empty();
        a->cells.push_back(cellKey);
        if (!a->exterior) return true;
        if (!c.hasGrid || c.persistent) {
            *why = cellKey + " is a persistent cell (no grid position): it has no navmeshes";
            return false;
        }
        a->world = c.worldKey;
        a->gx = c.gx, a->gy = c.gy;
        a->grid.insert({c.gx, c.gy});
        const int dx[4] = {1, -1, 0, 0}, dy[4] = {0, 0, 1, -1};
        for (int s = 0; s < 4; ++s) {
            auto g = v.grid.find(std::make_tuple(c.worldKey, c.gx + dx[s], c.gy + dy[s]));
            if (g == v.grid.end()) continue;
            a->grid.insert({c.gx + dx[s], c.gy + dy[s]});
            a->cells.push_back(g->second);
        }
        return true;
    }

    // Whether a position (the reference's own or a marker's) lies in the area, whichever cell the reference is stored under.
    bool NopPosIn(const navfin::View& v, const NopArea& a, const std::string& parentCell, bool hasPos, const navfin::V3& pos) {
        if (!a.exterior) return parentCell == a.cellKey;
        auto dc = v.cells.find(parentCell);
        if (dc == v.cells.end()) return false;
        const navfin::ScanCell& c = v.Cell(dc->second);
        if (c.worldKey != a.world) return false;
        if (hasPos) return a.grid.count({navops::GridOf(pos.x), navops::GridOf(pos.y)}) != 0;
        return c.hasGrid && !c.persistent && a.grid.count({c.gx, c.gy}) != 0;
    }

    // Whether a base form is a DOOR (read from its own plugin).
    bool NopIsDoor(const NopLo& lo, const std::string& baseKey, std::map<std::string, bool>* cache) {
        auto hit = cache->find(baseKey);
        if (hit != cache->end()) return hit->second;
        bool door = false;
        const size_t colon = baseKey.rfind(':');
        if (colon != std::string::npos) {
            const NopFile* f = lo.Find(baseKey.substr(0, colon));
            if (!f) {
                NavFile* nf = NavOpenFile(NavIndex(), baseKey.substr(0, colon));
                if (nf->plugin) {
                    const uint32_t id = static_cast<uint32_t>(strtoul(baseKey.c_str() + colon + 1, nullptr, 16));
                    const Record* r = nf->plugin->Find((static_cast<uint32_t>(nf->plugin->masters().size()) << 24) | id);
                    door = r && r->type == "DOOR";
                }
            } else {
                const uint32_t id = static_cast<uint32_t>(strtoul(baseKey.c_str() + colon + 1, nullptr, 16));
                const Record* r = f->nf->plugin->Find((static_cast<uint32_t>(f->nf->plugin->masters().size()) << 24) | id);
                door = r && r->type == "DOOR";
            }
        }
        (*cache)[baseKey] = door;
        return door;
    }

    std::wstring NopPathOf(const std::string& file) { return e.dataDir_ + L"\\" + WidenUtf8(file); }

    // Copies a form from a file of the data folder into this plugin as an override (context parents come with it); one that is
    // here already is left.
    bool NopCopyFrom(const std::string& file, const std::string& key) {
        uint32_t s = 0;
        if (ResolveForm(key, &s, true) && doc.Find(s)) return true;
        Value cop = Value::Map();
        cop.Set("op", Value::Str("copy-as-override"));
        cop.Set("from", Value::Str(std::filesystem::path(NopPathOf(file)).u8string()));
        cop.Set("form", Value::Str(key));
        if (OpCopy(cop)) return true;
        // Whoever reads the refusal needs the plugin and the form: the copy op names neither.
        if (!res.code.empty() && res.message.find(key) == std::string::npos) res.message = "copying " + key + " from " + file + ": " + res.message;
        return false;
    }

    // Every record of the document as "TYPE Owner:XXXXXX".
    std::set<std::string> NopDocForms() {
        std::set<std::string> out;
        std::function<void(const Node&)> walk = [&](const Node& n) {
            for (const auto& c : n.children) {
                if (c->isGroup) walk(*c);
                else if (!SigIs(c->sig(), "TES4")) out.insert(TypeOf(*c) + " " + FormKey(c->formId()));
            }
        };
        walk(doc.root());
        return out;
    }

    // --- the road path list (NVPP) after an op -------------------------------------------------------------------------------
    // The paths that run through a navmesh the op made unusable (deleted, dropped to the bottom of the world, emptied) are re-routed in the plugin's
    // NAVI (nav_nvpp.h has the rule). The NVPP that wins is the last one among the plugin itself and its masters (the plugin's own first); when the plugin has
    // no NAVI one is made as every info-map write makes it (a copy of the last master's, cut to its NVER and path list).
    // Questions: a road marker on one of the navmeshes (its paths go with it, as the Creation Kit does when it deletes the navmesh), or a path no
    // usable navmesh bridges, is nvpp_route: confirm it (or force) to write the rest and leave those as they are, said in the warnings.
    // *rep gets nvpp_paths_naming_navmesh and nvpp_road_markers_naming_navmesh (as the list was) and "nvpp" (what was done).
    // `assume`: navmeshes (lower-case keys) to treat as unusable whatever the files say (use Deleted or Dropped).
    // `all`: instead of assuming anything, every navmesh the path list names that is unusable in the files as they are (repair-nvpp); `assume` then names the ones to leave out of
    // the work when `only` is given (keys), or is empty for every one.
    // A re-route never adds a master (user's decision, 2026-11-25: the NAVI of a plugin is built with what is present). The graph the routes are searched in is made of the winning copies
    // among the plugin itself and its masters (through their own), not of the whole load order; a path no navmesh of those bridges is reported (nvpp.unresolved), never mended with another plugin's.
    // Findings and repairs are per plugin: the NAVI that wins among those files, not the runtime merge of the NAVI records of every plugin the game loads.
    // `forced` is not used: the graph is the plugin and its masters (through their own), not only the files a finalize reads.
    bool NopNvppRepair(const std::map<std::string, navnvpp::Use>& assume, Value* rep, bool force, const std::vector<std::string>* forced = nullptr, bool all = false) {
        using namespace navfin;
        (void)forced;
        if (assume.empty() && !all) return true;
        const std::vector<std::string> savedForced = finForced_;
        finForced_.clear();
        struct Restore {
            std::vector<std::string>* f;
            std::vector<std::string> v;
            ~Restore() { *f = v; }
        } restore{&finForced_, savedForced};
        std::vector<std::string> problems;
        const std::vector<std::string> fileNames = FinFileNames(&problems);
        Editor::NavCache& cache = NavIndex();
        // The plugin's masters (through their own): the only files the routes are searched in.
        std::set<std::string> presentFiles;
        {
            std::function<void(const std::string&)> walk = [&](const std::string& name) {
                if (!presentFiles.insert(LowerKey(name)).second) return;
                bool mg = false;
                std::vector<std::string> sub;
                std::string mwhy;
                if (e.MasterFactsOf(name, e.dataDir_, &mg, &sub, &mwhy))
                    for (const std::string& m : sub) walk(m);
            };
            for (const std::string& m : e.masters_) walk(m);
        }
        std::vector<std::shared_ptr<FileScan>> scans;
        for (const std::string& name : fileNames) {
            if (!presentFiles.count(LowerKey(name))) continue;
            NavFile* f = NavOpenFile(cache, name);
            if (!f->plugin) continue;
            if (!f->scan) f->scan = ScanFile(*f->plugin, f->name);
            scans.push_back(f->scan);
        }
        Bytes selfBytes;
        std::string err;
        if (!doc.Serialize(&selfBytes, WriteOptions(), &err)) return Fail("internal", "the plugin does not serialize: " + err);
        std::unique_ptr<Plugin> self = Plugin::FromMemory(selfBytes.data(), selfBytes.size(), doc.name(), cat, &err);
        if (!self) return Fail("internal", "the plugin does not read back: " + err);
        std::shared_ptr<FileScan> selfScan = ScanFile(*self, doc.name());
        const std::vector<std::shared_ptr<FileScan>> before = scans;
        scans.push_back(selfScan);

        // The path list the game uses can be a later plugin's, when the plugin sits inside the load order: that one is not changed here, and is said.
        struct Later {
            std::string name;
            std::shared_ptr<FileScan> scan;
            Bytes bytes;
        };
        Later later;
        if (!e.dataDir_.empty() && !e.loadOrderPath_.empty()) {
            skqe::BuildOptions bo;
            bo.data = e.dataDir_;
            bo.loadOrderFile = e.loadOrderPath_;
            std::string lerr;
            std::vector<std::string> missing;
            const std::vector<std::string> order = skqe::LoadOrder(bo, nullptr, &lerr, &missing);
            if (lerr.empty()) {
                bool after = false;
                bool docInOrder = false;
                for (const std::string& n : order) docInOrder = docInOrder || LowerKey(n) == LowerKey(doc.name());
                // A document that is in plugins.txt but not in the data folder is cut where the file lists it.
                const std::set<std::string> afterDoc = docInOrder ? std::set<std::string>() : FinListedAfterDoc();
                for (const std::string& n : order) {
                    if (after || afterDoc.count(LowerKey(n))) {
                        NavFile* f = NavOpenFile(cache, n);
                        if (!f->plugin) continue;
                        if (!f->scan) f->scan = ScanFile(*f->plugin, f->name);
                        for (const auto& sub : f->scan->naviSubs)
                            if (sub.sig == "NVPP") later = {f->name, f->scan, sub.bytes};
                    }
                    if (LowerKey(n) == LowerKey(doc.name())) after = true;
                }
            }
        }
        // Whether the later plugin's list still names one of these navmeshes: said as a warning (nothing of it is changed).
        auto warnLater = [&](const std::set<std::string>& keys) {
            if (later.name.empty() || keys.empty()) return;
            navnvpp::Nvpp ll;
            std::string lwhy;
            const Plugin* lp = later.scan->plugin;
            if (!navnvpp::Parse(later.bytes.data(), later.bytes.size(), [&](uint32_t st) { return navnvpp::ViewGraph::KeyIn(*lp, st); }, &ll, &lwhy)) {
                Warn("the road path list (NVPP) of " + later.name + " (it loads after " + doc.name() + ", so the game uses it) does not read (" + lwhy + "): it was not looked at");
                return;
            }
            std::set<std::string> named;
            size_t paths = 0, markers = 0;
            for (const auto& path : ll.paths) {
                bool hit = false;
                for (const navnvpp::Step& st : path)
                    if (keys.count(st.key)) hit = true, named.insert(st.key);
                paths += hit;
            }
            for (const navnvpp::Marker& m : ll.markers)
                if (keys.count(m.nav.key)) ++markers, named.insert(m.nav.key);
            if (paths == 0 && markers == 0) return;
            std::string list;
            for (const std::string& k : named) list += (list.empty() ? "" : ", ") + k;
            Warn("the road path list (NVPP) of " + later.name + " loads after " + doc.name() + ", so the game uses it, and it still names " + list + " (" + std::to_string(paths) + " path(s), " +
                 std::to_string(markers) + " road marker(s)): this run did not change it (mend it with repair-nvpp in a plugin that loads after it)");
        };

        // repair-nvpp judges the plugin's path list against the plugin and its masters; navmesh-world judges the last path list of a whole load order against that load order's winners.
        // Said once per run, when a user comparing the two could be surprised (nothing found here, or the game uses a later plugin's list).
        bool viewSaid = false;
        auto warnView = [&](const std::string& why) {
            if (!all || viewSaid) return;
            viewSaid = true;
            Warn("repair-nvpp judged the road path list against the navmeshes of " + doc.name() + " and its masters (through their own), as check and navmesh-report do, " + why +
                 ". navmesh-world judges the runtime view instead: the last path list of the whole load order against that load order's winning navmeshes, so a navmesh a plugin that is not a master of " +
                 doc.name() + " overrides or deletes is seen there and not here (nothing of the kind was judged by this run)");
        };

        // The NVPP that wins among the files up to the plugin: the last file with one.
        const FileScan* srcScan = nullptr;
        Bytes nvppBytes;
        for (size_t i = scans.size(); i-- > 0 && !srcScan;)
            for (const auto& sub : scans[i]->naviSubs)
                if (sub.sig == "NVPP") {
                    srcScan = scans[i].get();
                    nvppBytes = sub.bytes;
                    break;
                }
        std::set<std::string> assumeKeys;
        for (const auto& kv : assume) assumeKeys.insert(kv.first);
        if (!srcScan) {
            warnLater(assumeKeys);
            return true;
        }
        navnvpp::Nvpp list;
        std::string why;
        const Plugin* srcPlugin = srcScan->plugin;
        if (!navnvpp::Parse(nvppBytes.data(), nvppBytes.size(), [&](uint32_t st) { return navnvpp::ViewGraph::KeyIn(*srcPlugin, st); }, &list, &why)) {
            Warn("the road path list (NVPP) of " + srcScan->name + " does not read (" + why + "): it was not looked at");
            return true;
        }
        // A list read from another plugin is copied into this one with the masters it names: a new step may name any of those owners.
        const bool srcIsSelf = srcScan == selfScan.get();
        std::set<std::string> listOwners;
        for (const auto& path : list.paths)
            for (const navnvpp::Step& st : path)
                if (st.key.rfind(':') != std::string::npos) listOwners.insert(st.key.substr(0, st.key.rfind(':')));
        if (!all) {
            // Nothing to do when no path or marker names the navmeshes: no view is built.
            size_t pathsNaming = 0, markersNaming = 0;
            for (const auto& path : list.paths) {
                bool named = false;
                for (const navnvpp::Step& s : path) named = named || assumeKeys.count(s.key);
                pathsNaming += named;
            }
            for (const navnvpp::Marker& m : list.markers) markersNaming += assumeKeys.count(m.nav.key);
            if (pathsNaming == 0 && markersNaming == 0) {
                rep->Set("nvpp_paths_naming_navmesh", Value::Int(0));
                rep->Set("nvpp_road_markers_naming_navmesh", Value::Int(0));
                warnLater(assumeKeys);
                return true;
            }
        }
        std::set<std::string> barredOwners;  // owners a route would have made a master of only through a new step (see the route loop below)
        std::set<std::string> loaded;  // the plugins of the load order up to this one (lower-case names)
        for (const std::shared_ptr<FileScan>& sc : scans) loaded.insert(Lower(sc->name));
        const View viewAfter = BuildView(scans);
        const View viewBefore = BuildView(before);
        navnvpp::ViewGraph graph(viewAfter, scans, &viewBefore, [&](const std::string& key) {
            uint32_t s = 0;
            if (ResolveForm(key, &s, true)) return navnvpp::Graph::Name::Now;
            const size_t colon = key.rfind(':');
            if (colon == std::string::npos) return navnvpp::Graph::Name::No;
            const std::string owner = key.substr(0, colon);
            if (!srcIsSelf && listOwners.count(owner) != 0 && barredOwners.count(owner) == 0) return navnvpp::Graph::Name::Now;
            if (owner != Lower(doc.name()) && loaded.count(owner)) return navnvpp::Graph::Name::Master;
            return navnvpp::Graph::Name::No;
        });
        // The navmeshes to deal with: the ones the op put out of use, or (all) every unusable one the list names, limited to the ones given when there are some.
        std::set<std::string> only;
        if (all) {
            for (const navnvpp::Problem& p : navnvpp::Problems(list, graph))
                if (assume.empty() || assume.count(p.key)) only.insert(p.key);
        } else {
            for (const auto& [k, u] : assume) {
                graph.Assume(k, u);
                only.insert(k);
            }
        }
        // How the list uses them.
        size_t pathsNaming = 0, markersNaming = 0;
        for (const auto& path : list.paths) {
            bool named = false;
            for (const navnvpp::Step& s : path) named = named || only.count(s.key);
            pathsNaming += named;
        }
        for (const navnvpp::Marker& m : list.markers) markersNaming += only.count(m.nav.key);
        rep->Set("nvpp_paths_naming_navmesh", Value::Int(static_cast<int64_t>(pathsNaming)));
        rep->Set("nvpp_road_markers_naming_navmesh", Value::Int(static_cast<int64_t>(markersNaming)));
        // repair-nvpp also mends the hops no edge link joins (rule C-NAVM-054): all of them, or those that touch a navmesh given.
        std::set<std::string> hopKeys;
        bool hops = false;
        if (all) {
            hops = true;
            if (!assume.empty()) hopKeys = assumeKeys;
        }
        size_t unlinked = 0;
        if (hops)
            for (const navnvpp::Hop& h : navnvpp::UnlinkedHops(list, graph))
                if (hopKeys.empty() || hopKeys.count(h.a) || hopKeys.count(h.b)) ++unlinked;
        if (pathsNaming == 0 && markersNaming == 0 && unlinked == 0) {
            warnLater(only);
            if (all) {
                Value nv0 = Value::Map();
                nv0.Set("source", Value::Str(srcScan->name));
                nv0.Set("note", Value::Str("per-plugin NAVI: what the winning NAVI record of " + doc.name() + " and its masters holds, not the runtime merge of the NAVI records of every plugin (navmesh-world judges the last path list of a whole load order against that load order's winners)"));
                rep->Set("nvpp", std::move(nv0));
            }
            warnView(std::string("and found nothing to mend") + (later.name.empty() ? std::string() : "; the game uses the list of " + later.name + ", which loads after " + doc.name()));
            return true;
        }
        // A list that is not the one the game uses (a later plugin's wins) is not made in a plugin that has none: said instead.
        if (!srcIsSelf && !later.name.empty()) {
            warnLater(only);
            warnView("; the game uses the list of " + later.name + ", which loads after " + doc.name());
            Warn("the road path list (NVPP) the game uses is " + later.name + "'s, which loads after " + doc.name() + ": no list was made in " + doc.name() + " (it would not be used)");
            return true;
        }
        // A copied list names its owners, and they become masters (the copy needs them): but only the owners the copy still names once the unusable steps are gone, never one a
        // route step alone would name. Start from the owners of the steps that stay; a route that still ends up naming an owner only through a new step bars that owner and is searched again.
        if (!srcIsSelf) {
            std::set<std::string> stay;
            auto ownerOf = [](const std::string& key) { return key.rfind(':') == std::string::npos ? std::string() : key.substr(0, key.rfind(':')); };
            for (const auto& path : list.paths)
                for (const navnvpp::Step& st : path)
                    if (only.count(st.key) == 0 && !ownerOf(st.key).empty()) stay.insert(ownerOf(st.key));
            for (const navnvpp::Marker& m : list.markers)
                if (!ownerOf(m.nav.key).empty()) stay.insert(ownerOf(m.nav.key));
            listOwners = stay;
        }
        navnvpp::RepairOptions ro;
        ro.only = &only;
        ro.removeMarkers = markersNaming != 0 && (confirmed_.count("nvpp_route") || force);
        ro.fixHops = hops;
        ro.hopsOnly = hopKeys.empty() ? nullptr : &hopKeys;
        navnvpp::Nvpp work;
        navnvpp::RepairResult rr;
        for (int pass = 0;; ++pass) {
            work = list;
            rr = navnvpp::Repair(&work, graph, ro);
            if (srcIsSelf || pass >= 8) break;
            std::set<std::string> oldOwners, newOwners;
            auto note = [&](const std::string& key, bool added) {
                const size_t c = key.rfind(':');
                if (c != std::string::npos) (added ? newOwners : oldOwners).insert(key.substr(0, c));
            };
            for (const auto& path : work.paths)
                for (const navnvpp::Step& st : path) note(st.key, st.added);
            for (const navnvpp::Marker& m : work.markers) note(m.nav.key, m.nav.added);
            bool again = false;
            for (const std::string& o : newOwners) {
                uint32_t probe = 0;
                if (oldOwners.count(o) || ResolveForm(o + ":000000", &probe, true)) continue;
                barredOwners.insert(o);
                again = true;
            }
            if (!again) break;
        }
        auto proper = [&](const std::string& key) {
            const size_t colon = key.rfind(':');
            if (colon == std::string::npos) return key;
            std::string owner = key.substr(0, colon);
            for (const std::string& m : e.masters_)
                if (Lower(m) == owner) owner = m;
            if (Lower(doc.name()) == owner) owner = doc.name();
            for (const std::shared_ptr<FileScan>& sc : scans)
                if (Lower(sc->name) == owner) owner = sc->name;
            std::string id = key.substr(colon + 1);
            for (char& c : id) c = static_cast<char>(toupper(static_cast<unsigned char>(c)));
            return owner + ":" + id;
        };
        auto properList = [&](const std::vector<std::string>& v) {
            std::vector<std::string> o;
            for (const std::string& k : v) o.push_back(proper(k));
            return o;
        };
        auto names = [&](const std::vector<std::string>& v) {
            std::string t;
            for (size_t i = 0; i < v.size(); ++i) t += (i ? " " : "") + proper(v[i]);
            return v.empty() ? std::string("(none)") : t;
        };
        // The report.
        Value nv = Value::Map();
        nv.Set("source", Value::Str(srcScan->name));
        nv.Set("paths", Value::Int(static_cast<int64_t>(list.paths.size())));
        nv.Set("markers", Value::Int(static_cast<int64_t>(list.markers.size())));
        nv.Set("hops_not_linked", Value::Int(static_cast<int64_t>(unlinked)));
        Value chg = Value::List();
        for (const navnvpp::Change& c : rr.changes) {
            Value m = Value::Map();
            m.Set("path", Value::Int(static_cast<int64_t>(c.path)));
            m.Set("from_marker", c.from.empty() ? Value() : Value::Str(proper(c.from)));
            m.Set("to_marker", c.to.empty() ? Value() : Value::Str(proper(c.to)));
            m.Set("at_step", Value::Int(static_cast<int64_t>(c.at)));
            m.Set("how", Value::Str(c.how));
            m.Set("old_steps", NopStrList(properList(c.oldSteps)));
            m.Set("new_steps", NopStrList(properList(c.newSteps)));
            m.Set("why", Value::Str(c.why));
            chg.Items().push_back(std::move(m));
        }
        nv.Set("rerouted", std::move(chg));
        nv.Set("paths_rerouted", Value::Int(static_cast<int64_t>(rr.pathsChanged)));
        Value un = Value::List();
        std::set<size_t> unresolvedPaths;
        for (const navnvpp::Unresolved& u : rr.unresolved) {
            Value m = Value::Map();
            m.Set("path", Value::Int(static_cast<int64_t>(u.path)));
            m.Set("navmesh", Value::Str(proper(u.key)));
            if (!u.key2.empty()) m.Set("next_navmesh", Value::Str(proper(u.key2)));
            m.Set("why", Value::Str(u.why));
            if (u.capped) m.Set("search_limit_reached", Value::Bool(true));
            unresolvedPaths.insert(u.path);
            un.Items().push_back(std::move(m));
        }
        nv.Set("unresolved", std::move(un));
        nv.Set("paths_unresolved", Value::Int(static_cast<int64_t>(unresolvedPaths.size())));
        nv.Set("note", Value::Str("per-plugin NAVI: what the winning NAVI record of " + doc.name() + " and its masters holds, not the runtime merge of the NAVI records of every plugin (navmesh-world judges the last path list of a whole load order against that load order's winners); "
                                  "routes use only navmeshes of the plugin and its masters (no master is added for a route)"));
        nv.Set("markers_removed", NopStrList(properList(rr.markersRemoved)));
        nv.Set("paths_removed_with_markers", Value::Int(static_cast<int64_t>(rr.pathsRemoved)));
        rep->Set("nvpp", std::move(nv));
        rep->Set("nvpp_routes_left", Value::Bool(!rr.unresolved.empty()));
        // The questions.
        if (!rr.unresolved.empty() && !confirmed_.count("nvpp_route") && !force) {
            std::string list2;
            for (size_t i = 0; i < rr.unresolved.size() && i < 3; ++i) list2 += (i ? "; " : "") + std::string("path ") + std::to_string(rr.unresolved[i].path) + ": " + rr.unresolved[i].why;
            Fail("nvpp_route", "the road path list (NVPP) of " + srcScan->name + " has " + std::to_string(rr.unresolved.size()) + " problem(s) on " + std::to_string(unresolvedPaths.size()) +
                                   " path(s) that could not be re-routed (" + list2 + (rr.unresolved.size() > 3 ? "; ..." : "") +
                                   "). Confirm nvpp_route to write the rest and leave those as they are (a confirmation also removes a road marker that sits on the navmesh, with its paths). Nothing was written");
            res.confirm = "nvpp_route";
            return false;
        }
        for (const navnvpp::Unresolved& u : rr.unresolved)
            Warn("NVPP path " + std::to_string(u.path) + (u.from.empty() ? std::string() : " (" + proper(u.from) + " to " + proper(u.to) + ")") +
                 (u.key2.empty() ? " still runs through " + proper(u.key) : " still has the hop " + proper(u.key) + " to " + proper(u.key2) + ", which no edge link joins") + ": " + u.why + " (left as it is: confirmed)");
        if (!rr.Changed()) {
            warnLater(only);
            warnView(std::string("and changed nothing") + (later.name.empty() ? std::string() : "; the game uses the list of " + later.name + ", which loads after " + doc.name()));
            return true;
        }
        // Written into the plugin's NAVI. A list read from another plugin has its FormIDs in that plugin's numbering: every step is named again.
        Path np;
        if (!NpEnsureNavi(&np, srcIsSelf ? nullptr : &srcScan->name)) return false;
        if (!srcIsSelf) {
            for (auto& path : work.paths)
                for (navnvpp::Step& st : path) st.added = true;
            for (navnvpp::Marker& m : work.markers) m.nav.added = true;
        }
        // A list copied from another plugin names its owners: they become masters (a real reference: the copy names them). No master is ever added for a re-route.
        std::set<std::string> owners;
        if (!srcIsSelf)
            for (const auto& path : work.paths)
                for (const navnvpp::Step& st : path)
                    if (st.key.rfind(':') != std::string::npos) owners.insert(st.key.substr(0, st.key.rfind(':')));
        for (const navnvpp::Marker& m : work.markers)
            if (!srcIsSelf && m.nav.key.rfind(':') != std::string::npos) owners.insert(m.nav.key.substr(0, m.nav.key.rfind(':')));
        std::vector<std::string> mastersAdded;
        for (const std::string& o : owners) {
            uint32_t probe = 0;
            if (ResolveForm(o + ":000000", &probe, true)) continue;
            std::string nm = o;
            for (const std::shared_ptr<FileScan>& sc : scans)
                if (Lower(sc->name) == o) nm = sc->name;
            if (!AddMaster(nm, false, e.dataDir_, false)) return false;
            mastersAdded.push_back(nm);
        }
        if (!mastersAdded.empty() && srcIsSelf) {
            // The masters added moved the indices: every step is written again from its key.
            for (auto& path : work.paths)
                for (navnvpp::Step& st : path) st.added = true;
            for (navnvpp::Marker& m : work.markers) m.nav.added = true;
        }
        rep->Set("masters_added_for_copied_list", NopStrList(mastersAdded));
        {
            const Node& node = *doc.At(np);
            OwnedBody b;
            if (!LoadBody(node, &b)) return false;
            Bytes out;
            const std::function<bool(const std::string&, uint32_t*)> storedOf = [&](const std::string& key, uint32_t* st) { return ResolveForm(key, st, true); };
            if (!navnvpp::Serialize(work, storedOf, &out, &why)) return Fail("internal", "the repaired NVPP cannot be written: " + why);
            size_t at = SIZE_MAX, lastNvmi = SIZE_MAX, ver = SIZE_MAX;
            for (size_t i = 0; i < b.subs.size(); ++i) {
                if (SigIs(b.subs[i].sig, "NVPP") && at == SIZE_MAX) at = i;
                else if (SigIs(b.subs[i].sig, "NVMI")) lastNvmi = i;
                else if (SigIs(b.subs[i].sig, "NVER")) ver = i;
            }
            if (at != SIZE_MAX) b.Replace(at, std::move(out));
            else b.Insert(lastNvmi != SIZE_MAX ? lastNvmi + 1 : ver != SIZE_MAX ? ver + 1 : 0, MakeSig("NVPP"), std::move(out));
            PutRecord(np, WithBody(node, b));
        }
        const std::string naviKey = FormKey(doc.At(np)->formId());
        for (const navnvpp::Change& c : rr.changes)
            Changed(naviKey, "nvpp-reroute", "NVPP.paths[" + std::to_string(c.path) + "]" + (c.from.empty() ? std::string() : " " + proper(c.from) + " to " + proper(c.to)), names(c.oldSteps), names(c.newSteps));
        for (const std::string& k : rr.markersRemoved) Changed(naviKey, "nvpp-marker-removed", "NVPP.road_markers", proper(k), "removed");
        Warn(std::to_string(rr.changes.size()) + " change(s) re-routed " + std::to_string(rr.pathsChanged) + " path(s) of the road path list (NVPP) around " + std::to_string(only.size()) + " unusable navmesh(es)" +
             (unlinked ? " and " + std::to_string(unlinked) + " hop(s) no edge link joins" : std::string()) +
             (rr.markersRemoved.empty() ? std::string() : "; " + std::to_string(rr.markersRemoved.size()) + " road marker(s) and " + std::to_string(rr.pathsRemoved) + " path(s) removed (the other markers' indices close up)") +
             (mastersAdded.empty() ? std::string() : "; " + std::to_string(mastersAdded.size()) + " master(s) added because the path list copied from " + srcScan->name + " names their navmeshes") + " (see nvpp.rerouted)");
        warnLater(only);
        if (!later.name.empty()) warnView("; the game uses the list of " + later.name + ", which loads after " + doc.name());
        return true;
    }

    // The option the first version of the re-route had: refused, so a script written for it is told that a route never adds a master.
    bool NopRefuseMasterOption(const Value& op) {
        for (const char* k : {"allow-new-masters", "allow_new_masters", "allowNewMasters"})
            if (op.Find(k)) return Fail("bad_op", std::string(k) + " is not an option: a navmesh re-route never adds a master (the NAVI of a plugin is built with what is present)");
        return true;
    }

    // repair-nvpp: the road path list that wins (the plugin's own, else the last one among its masters) is mended for every unusable navmesh it names (the integrity rules
    // C-NAVM-050 to 053: deleted, dropped to the bottom, no edge links, not a navmesh or not there): the paths through them are re-routed in the plugin's NAVI (nav_nvpp.h).
    // {"op":"repair-nvpp"[,"navmesh":N or [N..]]}: only the navmeshes given. A road marker on one, or a path no usable navmesh bridges, is the question nvpp_route.
    bool OpRepairNvpp(const Value& op) {
        if (!NopRefuseMasterOption(op)) return false;
        NodePtr keepAlive = doc.rootPtr();
        std::map<std::string, navnvpp::Use> only;
        if (const Value* v = op.Find("navmesh")) {
            std::vector<std::string> names;
            if (v->IsString()) names.push_back(v->AsString());
            else if (v->kind() == Value::Kind::List)
                for (const Value& x : v->Items()) {
                    if (!x.IsString()) return Fail("bad_op", "navmesh: a navmesh as Owner.esm:XXXXXX, or a list of them");
                    names.push_back(x.AsString());
                }
            for (const std::string& n : names) {
                const std::string k = navfin::NormalKey(n);
                if (k.empty()) return Fail("bad_op", "navmesh: expected Owner.esm:XXXXXX, got " + n);
                only[k] = navnvpp::Use::Usable;
            }
        }
        if (e.dataDir_.empty()) return Fail("needs_data", "repair-nvpp reads the load order's plugins: give --data (and --load-order)");
        Value rep = Value::Map();
        rep.Set("op", Value::Str("repair-nvpp"));
        if (!NopNvppRepair(only, &rep, BoolOr(op, "force", false), nullptr, true)) return false;
        res.navops = JsonOf(rep);
        return true;
    }


    size_t NopRecordCount() {
        size_t n = 0;
        std::function<void(const Node&)> walk = [&](const Node& c) {
            for (const auto& k : c.children) {
                if (k->isGroup) walk(*k);
                else if (!SigIs(k->sig(), "TES4")) ++n;
            }
        };
        walk(doc.root());
        return n;
    }

    // The document's navmesh as navfin reads it (links named by handle 0: only the geometry and the grid are used).
    bool NopDocNav(const std::string& key, navfin::Nav* out, Bytes* raw = nullptr) {
        uint32_t s = 0;
        if (!ResolveForm(key, &s, true)) return false;
        const auto* paths = doc.Find(s);
        if (!paths || paths->empty()) return false;
        OwnedBody b;
        if (!LoadBody(*doc.At((*paths)[0]), &b)) return false;
        const size_t sub = FindSub(b, "NVNM");
        if (sub == SIZE_MAX) return false;
        if (raw) raw->assign(b.subs[sub].data, b.subs[sub].data + b.subs[sub].size);
        std::string why;
        return navfin::ParseNvnm(b.subs[sub].data, b.subs[sub].size, [](uint32_t) { return navfin::Handle(0); }, out, &why);
    }

    // The drop itself, on the document's record: every vertex down so the lowest is at -29999. *shift is what was added.
    bool NopDropRecord(const std::string& key, float* shift, float* lowestBefore, size_t* vertices) {
        uint32_t s = 0;
        if (!ResolveForm(key, &s, true)) return Fail("not_found", key + " is not in " + doc.name());
        const auto* paths = doc.Find(s);
        if (!paths || paths->empty()) return Fail("not_found", key + " is not in " + doc.name());
        if (paths->size() != 1) return Fail("duplicate_form", key + " occurs several times in " + doc.name());
        const Path p = (*paths)[0];
        const Node& node = *doc.At(p);
        if (TypeOf(node) != "NAVM") return Fail("bad_type", key + " is a " + TypeOf(node) + ", not a navmesh");
        if (node.flags() & 0x20) return Fail("deleted_navmesh", key + " is a deleted record: undelete-navmesh fills it again from its master's version");
        OwnedBody b;
        if (!LoadBody(node, &b)) return false;
        const size_t sub = FindSub(b, "NVNM");
        if (sub == SIZE_MAX) return Fail("not_decodable", key + " has no NVNM");
        Bytes nv(b.subs[sub].data, b.subs[sub].data + b.subs[sub].size);
        if (!navops::DropNvnmBytes(&nv, shift, lowestBefore, vertices)) return Fail("not_decodable", key + ": the NVNM has no vertices to drop");
        if (*shift == 0.0f) return true;
        b.Replace(sub, std::move(nv));
        PutRecord(p, WithBody(node, b));
        Changed(key, "drop-navmesh", "NVNM", "lowest vertex z " + std::to_string(*lowestBefore), "lowest vertex z " + std::to_string(navops::kDropZ));
        return true;
    }

    // What an undelete fills the navmesh from: the last version in the plugin's masters (through their own) that is not deleted.
    bool NopPrecedingVersion(const NopLo& lo, const std::string& pluginName, const std::string& key, std::string* file) {
        std::set<std::string> masters;
        const NopFile* d = lo.Find(pluginName);
        if (d) {
            for (const std::string& m : d->nf->plugin->mastersUtf8()) NopClosure(lo, m, &masters);
        } else {
            for (const std::string& m : e.masters_) NopClosure(lo, m, &masters);
        }
        masters.erase(Lower(pluginName));
        const std::vector<std::string> sorted = NopSorted(lo, masters);
        for (size_t i = sorted.size(); i-- > 0;) {
            const NopFile* f = lo.Find(sorted[i]);
            for (const navfin::ScanNav& n : f->scan->navs)
                if (n.key == key && !n.deleted && n.hasNvnm) {
                    *file = f->name;
                    return true;
                }
        }
        return false;
    }

    // Takes the deleted flag off the navmesh in the document and fills it from `fromFile`'s version of it (replace).
    bool NopUndeleteRecord(const std::string& key, const std::string& fromFile) {
        Value cop = Value::Map();
        cop.Set("op", Value::Str("copy-as-override"));
        cop.Set("from", Value::Str(std::filesystem::path(NopPathOf(fromFile)).u8string()));
        cop.Set("form", Value::Str(key));
        cop.Set("replace", Value::Bool(true));
        if (!OpCopy(cop)) return false;
        Changed(key, "undelete-navmesh", "record", "deleted", "filled from " + fromFile);
        // The plugin's navmesh info may list it among the deleted navmeshes (NVSI): it leaves the list.
        uint32_t stored = 0;
        if (!ResolveForm(key, &stored, true)) return true;
        std::function<bool(const Node&, Path&)> findNavi = [&](const Node& n, Path& at) -> bool {
            for (uint32_t i = 0; i < n.children.size(); ++i) {
                at.push_back(i);
                const Node& c = *n.children[i];
                if (c.isGroup ? findNavi(c, at) : TypeOf(c) == "NAVI") return true;
                at.pop_back();
            }
            return false;
        };
        Path np;
        if (!findNavi(doc.root(), np)) return true;
        const Node& node = *doc.At(np);
        OwnedBody b;
        if (!LoadBody(node, &b)) return false;
        const size_t sub = FindSub(b, "NVSI");
        if (sub == SIZE_MAX) return true;
        Bytes list;
        bool had = false;
        for (size_t p = 0; p + 4 <= b.subs[sub].size; p += 4) {
            if (U32(b.subs[sub].data + p) == stored) {
                had = true;
                continue;
            }
            list.insert(list.end(), b.subs[sub].data + p, b.subs[sub].data + p + 4);
        }
        if (!had) return true;
        if (list.empty()) b.subs.erase(b.subs.begin() + static_cast<std::ptrdiff_t>(sub));
        else b.Replace(sub, std::move(list));
        PutRecord(np, WithBody(node, b));
        Changed(key, "undelete-navmesh", "NAVI.NVSI", "listed", "removed");
        return true;
    }

    // --- helpers on the plugins of the load order ---------------------------------------------------------------------------
    // The stored FormID a plugin gives a key ("owner.esm:xxxxxx", any case): the index of the master, or its own.
    static bool NopStoredIn(const Plugin& p, const std::string& key, uint32_t* out) {
        const size_t colon = key.rfind(':');
        if (colon == std::string::npos) return false;
        const std::string owner = Lower(key.substr(0, colon));
        const uint32_t id = static_cast<uint32_t>(strtoul(key.c_str() + colon + 1, nullptr, 16)) & 0xFFFFFF;
        const std::vector<std::string> masters = p.mastersUtf8();
        for (size_t i = 0; i < masters.size(); ++i)
            if (Lower(masters[i]) == owner) {
                *out = static_cast<uint32_t>(i) << 24 | id;
                return true;
            }
        if (Lower(p.nameUtf8()) != owner) return false;
        *out = static_cast<uint32_t>(masters.size()) << 24 | id;
        return true;
    }
    static const Record* NopRecordIn(const Plugin& p, const std::string& key) {
        uint32_t st = 0;
        return NopStoredIn(p, key, &st) ? p.Find(st) : nullptr;
    }

    // The navmesh a plugin holds under `key`, read for its geometry (links named by handle 0).
    bool NopNavIn(const NopFile& f, const std::string& key, navfin::Nav* out) {
        const Record* rec = NopRecordIn(*f.nf->plugin, key);
        if (!rec || rec->type != "NAVM" || (rec->flags & 0x20)) return false;
        std::vector<Plugin::RawSub> subs;
        if (!f.nf->plugin->RawSubrecords(*rec, &subs)) return false;
        for (const Plugin::RawSub& sub : subs) {
            if (sub.sig != "NVNM") continue;
            std::string why;
            return navfin::ParseNvnm(sub.bytes.data(), sub.bytes.size(), [](uint32_t) { return navfin::Handle(0); }, out, &why);
        }
        return false;
    }

    // Whether two records say the same: the same type, flags (the compression bit aside) and decoded fields. A field the catalog
    // cannot decode compares as the bytes it is, so one with a FormID in it that the two plugins number differently counts as a
    // difference: the record stays.
    static bool NopSameRecord(const Plugin& a, const Record& ra, const Plugin& b, const Record& rb) {
        if (ra.type != rb.type || ((ra.flags ^ rb.flags) & ~0x00040000u) != 0) return false;
        const std::vector<Field> fa = a.Fields(ra), fb = b.Fields(rb);
        if (fa.size() != fb.size()) return false;
        for (size_t i = 0; i < fa.size(); ++i)
            if (fa[i].sig != fb[i].sig || JsonOf(fa[i].value) != JsonOf(fb[i].value)) return false;
        return true;
    }

    // Records of the patch that are the very copy the patch's masters give them (the last copy among `scoped`) go; a record that
    // still has children in the patch stays (a context cell with changed references). Returns false only on a failure.
    bool NopCleanIdentical(const NopLo& lo, const std::vector<std::string>& scoped, std::vector<std::string>* removedList, std::vector<std::string>* keptList) {
        std::string err;
        Bytes selfBytes;
        if (!doc.Serialize(&selfBytes, WriteOptions(), &err)) return Fail("internal", "the plugin does not serialize: " + err);
        std::unique_ptr<Plugin> self = Plugin::FromMemory(selfBytes.data(), selfBytes.size(), doc.name(), cat, &err);
        if (!self) return Fail("internal", "the plugin does not read back: " + err);
        std::vector<const Record*> recs;
        for (const Record& r : self->records())
            if (r.type != "TES4") recs.push_back(&r);
        for (size_t i = recs.size(); i-- > 0;) {  // children before their parents
            const Record& r = *recs[i];
            const std::string key = navfin::LowerKey(self->FormKey(r.formId));
            const Plugin* last = nullptr;
            const Record* lastRec = nullptr;
            for (size_t k = scoped.size(); k-- > 0 && !lastRec;) {
                const NopFile* f = lo.Find(scoped[k]);
                if (!f) continue;
                lastRec = NopRecordIn(*f->nf->plugin, key);
                if (lastRec) last = f->nf->plugin.get();
            }
            if (!lastRec || !NopSameRecord(*self, r, *last, *lastRec)) continue;
            const auto* paths = doc.Find(r.formId);
            if (!paths || paths->size() != 1) continue;
            std::string why;
            if (!RemoveCleaned((*paths)[0], &why)) return false;
            const std::string form = r.type + " " + key;
            if (!why.empty()) {
                keptList->push_back(form + ": " + why);
                continue;
            }
            removedList->push_back(form);
            Changed(self->FormKey(r.formId), "remove-identical", r.type, "", "identical to the last copy among the masters");
        }
        if (!removedList->empty() && !RefreshHedr()) return false;
        return true;
    }

    // The cleaning took navmeshes out of the patch: as the Creation Kit does on a resave, their entries leave the navmesh info map (NAVI)
    // and the lists of the other entries lose them (an entry is never added). Returns how many entries went.
    bool NopDropNaviEntries(const std::set<std::string>& removedKeys, size_t* entriesGone, size_t* listsFixed) {
        using namespace navfin;
        *entriesGone = *listsFixed = 0;
        if (removedKeys.empty()) return true;
        FinIds ids;
        ids.proper[LowerKey(doc.name())] = doc.name();
        for (const std::string& m : e.masters_) ids.proper[LowerKey(m)] = m;
        std::set<Handle> gone;
        for (const std::string& k : removedKeys) gone.insert(ids.Of(k));
        const std::function<Handle(uint32_t)> handleOf = [&](uint32_t st) -> Handle { return st ? ids.Of(FormKey(st)) : 0; };
        const std::function<bool(Handle, uint32_t*)> storedFn = [&](Handle h, uint32_t* st) {
            if (h == 0) {
                *st = 0;
                return true;
            }
            return ResolveForm(ids.Proper(h), st, true);
        };
        std::vector<Path> naviPaths;
        std::function<void(const Node&, Path&)> walk = [&](const Node& n, Path& at) {
            for (uint32_t i = 0; i < n.children.size(); ++i) {
                const Node& c = *n.children[i];
                at.push_back(i);
                if (c.isGroup) walk(c, at);
                else if (!SigIs(c.sig(), "TES4") && TypeOf(c) == "NAVI") naviPaths.push_back(at);
                at.pop_back();
            }
        };
        Path at;
        walk(doc.root(), at);
        for (const Path& np : naviPaths) {
            const Node& node = *doc.At(np);
            OwnedBody b;
            if (!LoadBody(node, &b)) return false;
            bool any = false;
            for (size_t i = b.subs.size(); i-- > 0;) {
                if (!SigIs(b.subs[i].sig, "NVMI") || b.subs[i].size < 4) continue;
                Nvmi en;
                std::string why;
                if (!ParseNvmi(b.subs[i].data, b.subs[i].size, handleOf, &en, &why)) continue;
                if (gone.count(en.nav)) {
                    b.subs.erase(b.subs.begin() + static_cast<std::ptrdiff_t>(i));
                    any = true;
                    ++*entriesGone;
                    Changed(ids.Proper(en.nav), "drop-navmesh", "NAVI.NVMI", "set", "removed (its navmesh left the patch)");
                    continue;
                }
                // The other entries' edge lists are left as they are: the navmesh still exists in the masters, so those links are not stale.
                (void)storedFn;
            }
            if (any) PutRecord(np, WithBody(node, b));
        }
        return true;
    }

    // --- the door-marker step --------------------------------------------------------------------------------------------
    // Door markers that no longer land on a live navmesh once the navmesh is dropped need to be moved in front of their door. A
    // door whose marker has to move is found by navops::MarkersLeftOnNothing; here each one gets a new marker from the door-marker
    // library (navmark::PlaceForDoor, read from the whole load order) written into the PARTNER door's XTEL in the patch (the partner
    // is copied into the patch first when it is not there), before finalize links the door. A door the library finds no place for
    // goes into doors_for_manual_handling with the reason. door-markers report only lists the doors (doors_needing_marker_fix).
    struct NopMarkerWork {
        std::string mode = "fix";
        double ignoreBoxOver = 700.0;
        std::string collision = "auto";               // where placed objects' shapes come from: auto (interiors: the meshes' collision objects; exteriors: OBND), mesh (both) or obnd (neither)
        std::string droppedKey;
        std::vector<std::string> navPlugins;           // the scoped plugins: the navmeshes finalize in the patch can see
        std::set<std::string>* extraCells = nullptr;  // cells a new marker lies in, other than the dropped navmesh's own
    };

    static Value NopV3(const navfin::V3& v) {
        Value l = Value::List();
        l.Items().push_back(Value::Float(v.x));
        l.Items().push_back(Value::Float(v.y));
        l.Items().push_back(Value::Float(v.z));
        return l;
    }

    // Writes a position and heading into the XTEL of the document's door `partnerKey`; *beforePos and *beforeRot get the old ones.
    bool NopWriteMarker(const std::string& partnerKey, const navfin::V3& pos, float rotZ, navfin::V3* beforePos, float* beforeRot) {
        uint32_t st = 0;
        if (!ResolveForm(partnerKey, &st, true) || !doc.Find(st) || doc.Find(st)->empty()) return Fail("not_found", partnerKey + " is not in " + doc.name());
        const Path p = (*doc.Find(st))[0];
        const Node& node = *doc.At(p);
        OwnedBody b;
        if (!LoadBody(node, &b)) return false;
        const size_t sub = FindSub(b, "XTEL");
        if (sub == SIZE_MAX || b.subs[sub].size < 28) return Fail("not_decodable", partnerKey + " has no XTEL (a teleport of 28 bytes or more)");
        Bytes x(b.subs[sub].data, b.subs[sub].data + b.subs[sub].size);
        std::memcpy(&beforePos->x, x.data() + 4, 4);
        std::memcpy(&beforePos->y, x.data() + 8, 4);
        std::memcpy(&beforePos->z, x.data() + 12, 4);
        std::memcpy(beforeRot, x.data() + 24, 4);
        std::memcpy(x.data() + 4, &pos.x, 4);
        std::memcpy(x.data() + 8, &pos.y, 4);
        std::memcpy(x.data() + 12, &pos.z, 4);
        std::memcpy(x.data() + 24, &rotZ, 4);
        b.Replace(sub, std::move(x));
        PutRecord(p, WithBody(node, b));
        return true;
    }

    bool NopFixDoorMarkers(const NopMarkerWork& work, const std::vector<navops::MarkerDoor>& needing, const NopLo& lo, const navfin::View& sv,
                           const NopArea& area, Value* report) {
        Value need = Value::List(), moved = Value::List(), manual = Value::List();
        std::vector<const Plugin*> order;
        for (const NopFile& f : lo.files) order.push_back(f.nf->plugin.get());
        navmark::CollisionProvider collision;
        if (work.mode == "fix" && work.collision != "obnd") {
            collision = navmark::MakeNifCollisionProvider(e.dataDir_, e.loadOrderPath_);
            if (!collision) Warn("this build has no NIF support: the door markers' placed objects use the OBND boxes of their bases");
        }
        for (const navops::MarkerDoor& d : needing) {
            Value m = Value::Map();
            m.Set("door", Value::Str(d.door));
            m.Set("partner", Value::Str(d.partner));
            m.Set("marker", NopV3(d.marker));
            need.Items().push_back(m);
            if (work.mode == "report") {
                Warn("door " + d.door + ": its teleport marker (held by " + d.partner + ") no longer lands on a live navmesh after the drop; it has to be moved in front of the door (door-markers fix does it)");
                continue;
            }
            auto toManual = [&](const std::string& why) {
                Value x = m;
                x.Set("reason", Value::Str(why));
                manual.Items().push_back(std::move(x));
                Warn("door " + d.door + ": its teleport marker (held by " + d.partner + ", at " + std::to_string(d.marker.x) + " " + std::to_string(d.marker.y) + " " + std::to_string(d.marker.z) +
                     ") no longer lands on a live navmesh after the drop and no place for a new one was found: " + why + ". Place it by hand");
            };
            navmark::Params params;
            params.stopIfFine = false;  // the marker is known to be on no live navmesh of the cell
            params.meshCollisionExterior = work.collision == "mesh";
            const navmark::DoorPlacement dp = navmark::PlaceForDoor(order, d.door, {work.droppedKey}, params, work.ignoreBoxOver, work.navPlugins, collision);
            if (!dp.found) {
                toManual(dp.why.empty() ? "the door could not be read" : dp.why);
                continue;
            }
            if (!dp.result.placed && dp.result.reason == "portal_door") {
                // A walk-into (portal-type) load door: never placed by the procedure; the user's rule for these is pending.
                Value x = m;
                x.Set("reason", Value::Str("portal_door"));
                x.Set("detail", Value::Str(dp.result.detail));
                manual.Items().push_back(std::move(x));
                Warn("door " + d.door + ": a portal-type (walk-into) load door; its teleport marker (held by " + d.partner + ") no longer lands on a live navmesh after the drop and was not placed (the rule for these doors is not decided yet): " + dp.result.detail + ". Place it by hand");
                continue;
            }
            if (!dp.result.placed && (dp.result.reason == "no_floor_in_range" || dp.result.reason == "no_live_navmesh_in_range")) {
                // No floor, or no live navmesh over the floor, anywhere in the search's range in front of the door: refused for this door, the range named.
                Value x = m;
                x.Set("reason", Value::Str(dp.result.reason));
                x.Set("detail", Value::Str(dp.result.detail));
                x.Set("range_units", Value::Float(static_cast<float>(params.step * params.maxSteps)));
                manual.Items().push_back(std::move(x));
                Warn("door " + d.door + ": its teleport marker (held by " + d.partner + ") no longer lands on a live navmesh after the drop; no marker was placed: " + dp.result.detail + ". Place it by hand");
                continue;
            }
            if (!dp.result.placed) {
                std::string why = dp.result.reason.empty() ? std::string("no place qualified") : dp.result.reason;
                if (!dp.result.detail.empty()) why += " (" + dp.result.detail + ")";
                std::map<std::string, int> outcomes;
                for (const navmark::StepTrace& t : dp.result.trace) ++outcomes[t.outcome];
                std::string tr;
                for (const auto& [k, n] : outcomes) tr += (tr.empty() ? "" : ", ") + k + " x" + std::to_string(n);
                if (!tr.empty()) why += "; the steps ended as: " + tr;
                why += "; read " + std::to_string(dp.navsConsidered) + " live navmesh(es), " + std::to_string(dp.stats.objects) + " object box(es), " + std::to_string(dp.stats.bigBoxes) + " box(es) over the size limit left out" +
                       (dp.world.empty() ? "; interior: floors by collision, " + std::to_string(dp.stats.nifBoxes) + " box(es) from meshes, " + std::to_string(dp.stats.obndBoxes) + " from OBND, " +
                                               std::to_string(dp.stats.noCollision) + " reference(s) without collision" : std::string());
                toManual(why);
                continue;
            }
            // The partner door is in the patch as an override: the winning one from the scoped plugins when it is not there yet.
            const std::string partnerKey = navfin::LowerKey(d.partner);
            {
                uint32_t st = 0;
                if (!(ResolveForm(partnerKey, &st, true) && doc.Find(st))) {
                    auto pw = sv.refs.find(partnerKey);
                    if (pw == sv.refs.end()) {
                        toManual("the partner door " + d.partner + " is in none of the scoped plugins, so it cannot be changed in the patch");
                        continue;
                    }
                    if (!NopCopyFrom(pw->second.file->name, partnerKey)) return false;
                }
            }
            navfin::V3 beforePos{};
            float beforeRot = 0;
            if (!NopWriteMarker(partnerKey, dp.result.pos, dp.result.rotZ, &beforePos, &beforeRot)) return false;
            const double dx = dp.result.pos.x - beforePos.x, dy = dp.result.pos.y - beforePos.y, dz = dp.result.pos.z - beforePos.z;
            const double dist = std::sqrt(dx * dx + dy * dy + dz * dz);
            Changed(d.partner, "drop-navmesh", "XTEL",
                    "marker " + std::to_string(beforePos.x) + " " + std::to_string(beforePos.y) + " " + std::to_string(beforePos.z) + " heading " + std::to_string(beforeRot),
                    "marker " + std::to_string(dp.result.pos.x) + " " + std::to_string(dp.result.pos.y) + " " + std::to_string(dp.result.pos.z) + " heading " + std::to_string(dp.result.rotZ));
            Value mv = Value::Map();
            mv.Set("door", Value::Str(d.door));
            mv.Set("partner", Value::Str(d.partner));
            Value bf = Value::Map();
            bf.Set("pos", NopV3(beforePos));
            bf.Set("heading", Value::Float(beforeRot));
            Value af = Value::Map();
            af.Set("pos", NopV3(dp.result.pos));
            af.Set("heading", Value::Float(dp.result.rotZ));
            mv.Set("before", std::move(bf));
            mv.Set("after", std::move(af));
            mv.Set("distance", Value::Float(dist));
            mv.Set("steps", Value::Int(dp.result.steps));
            if (dp.world.empty()) {
                mv.Set("floor", Value::Str(dp.result.floorRef));
                mv.Set("floor_source", Value::Str(dp.result.floorSource));  // nif (collision of the mesh), obnd or navmesh (floor and floor reference empty then)
            }
            moved.Items().push_back(std::move(mv));
            if (area.exterior) {
                const int gx = navops::GridOf(dp.result.pos.x), gy = navops::GridOf(dp.result.pos.y);
                if (gx != area.gx || gy != area.gy) {
                    auto g = sv.grid.find(std::make_tuple(area.world, gx, gy));
                    if (g != sv.grid.end()) work.extraCells->insert(g->second);
                    else Warn("the new marker of " + d.door + " lies in grid cell " + std::to_string(gx) + " " + std::to_string(gy) + ", which no scoped plugin has: its door link cannot be made");
                }
            }
        }
        report->Set("doors_needing_marker_fix", std::move(need));
        report->Set("door_markers_moved", std::move(moved));
        report->Set("doors_for_manual_handling", std::move(manual));
        return true;
    }

    // Every door of the document whose XNDP still names the dropped navmesh loses the XNDP (finalize removes it only from the doors a
    // door link of the navmesh named; a door the navmesh's copy never linked, e.g. one the undeleted master copy does not know, keeps it).
    bool NopClearXndpNaming(const std::string& key, Value* rep) {
        std::vector<std::string> cleared;
        std::vector<std::pair<Path, std::string>> naming;
        uint32_t droppedStored = 0;
        if (ResolveForm(key, &droppedStored, true)) {
            std::function<void(const Node&, Path&)> walk = [&](const Node& n, Path& at) {
                for (uint32_t i = 0; i < n.children.size(); ++i) {
                    const Node& c = *n.children[i];
                    at.push_back(i);
                    if (c.isGroup) {
                        walk(c, at);
                    } else if (!SigIs(c.sig(), "TES4") && TypeOf(c) == "REFR") {
                        OwnedBody b;
                        if (LoadBody(c, &b)) {
                            const size_t sub = FindSub(b, "XNDP");
                            if (sub != SIZE_MAX && b.subs[sub].size >= 4 && U32(b.subs[sub].data) == droppedStored) naming.push_back({at, FormKey(c.formId())});
                        }
                    }
                    at.pop_back();
                }
            };
            Path at;
            walk(doc.root(), at);
        }
        for (const auto& [p, form] : naming) {
            const Node& node = *doc.At(p);
            OwnedBody b;
            if (!LoadBody(node, &b)) return false;
            const size_t sub = FindSub(b, "XNDP");
            b.subs.erase(b.subs.begin() + static_cast<std::ptrdiff_t>(sub));
            PutRecord(p, WithBody(node, b));
            Changed(form, "drop-navmesh", "XNDP", key, "removed");
            cleared.push_back(form);
        }
        rep->Set("doors_xndp_cleared", NopStrList(cleared));
        return true;
    }

    // --- the ops -----------------------------------------------------------------------------------------------------------

    bool OpDropNavmesh(const Value& op, bool undelete) {
        NodePtr keepAlive = doc.rootPtr();
        using namespace navfin;
        const char* opName = undelete ? "undelete-navmesh" : "drop-navmesh";
        struct ClearIslandKeys {
            std::set<std::string>* s;
            ~ClearIslandKeys() { s->clear(); }
        } clearIslandKeys{&finIslandKeys_};
        if (!NopRefuseMasterOption(op)) return false;
        std::string text = StrOr(op, "navmesh", "");
        if (text.empty()) text = StrOr(op, "form", "");
        if (text.empty()) return Fail("bad_op", std::string(opName) + " needs navmesh: the NAVM as Owner.esm:XXXXXX");
        const std::string key = NormalKey(text);
        if (key.empty()) return Fail("bad_op", "navmesh: expected Owner.esm:XXXXXX, got " + text);
        const std::string patchMode = StrOr(op, "patch", "ask");
        if (patchMode != "ask" && patchMode != "yes" && patchMode != "no" && patchMode != "explain") return Fail("bad_op", "patch is ask, yes, no or explain");
        std::string scopeMode = StrOr(op, "scope", "ask");
        if (scopeMode != "ask" && scopeMode != "pair" && scopeMode != "load-order") return Fail("bad_op", "scope is ask, pair or load-order");
        std::string eslMode = "auto";
        if (const Value* v = op.Find("esl")) {
            if (v->kind() == Value::Kind::Bool) eslMode = v->AsBool() ? "yes" : "no";
            else if (v->IsString()) eslMode = v->AsString();
        }
        if (eslMode != "auto" && eslMode != "yes" && eslMode != "no") return Fail("bad_op", "esl is auto, yes or no");
        NopMarkerWork markerWork;
        markerWork.mode = StrOr(op, "door-markers", "fix");
        if (markerWork.mode != "fix" && markerWork.mode != "report") return Fail("bad_op", "door-markers is fix or report");
        if (const Value* v = op.Find("door-marker-ignore-box-over")) {
            if (v->kind() == Value::Kind::Int) markerWork.ignoreBoxOver = static_cast<double>(v->AsInt());
            else if (v->kind() == Value::Kind::Float) markerWork.ignoreBoxOver = v->AsFloat();
            else return Fail("bad_op", "door-marker-ignore-box-over is a number (a box whose half extent in x or y is over it is left out; 0 leaves none out)");
            if (!(markerWork.ignoreBoxOver >= 0)) return Fail("bad_op", "door-marker-ignore-box-over is 0 or more");
        }
        if (const Value* v = op.Find("door-marker-collision")) {
            if (!v->IsString() || (v->AsString() != "auto" && v->AsString() != "mesh" && v->AsString() != "obnd")) return Fail("bad_op", "door-marker-collision is auto, mesh or obnd");
            markerWork.collision = v->AsString();
        }
        for (const char* k : {"split-tjunctions", "empty-navmeshes", "clockwise", "grid"}) {
            const Value* v = op.Find(k);
            if (v && !v->IsString()) return Fail("bad_op", std::string(k) + " is text");
        }
        if (patchMode == "explain") {
            Value rep = Value::Map();
            rep.Set("op", Value::Str(opName));
            rep.Set("steps", NopSteps(undelete));
            res.navops = JsonOf(rep);
            return true;
        }
        std::string patch = patchMode;
        if (patch == "ask" && confirmed_.count("navmesh_patch")) patch = "yes";
        if (patch == "ask") {
            Fail("navmesh_patch", "Do you want to create a patch for your load order if one is needed? Answer patch yes (a new plugin that holds the overrides the finalize needs), patch no (the plugin that holds the navmesh is changed: " +
                                      key + " dropped to -29999 and its cell finalized, saved with --out), or patch explain (lists every step; nothing is written)");
            res.confirm = "navmesh_patch";
            return false;
        }
        if (e.dataDir_.empty()) return Fail("needs_data", std::string(opName) + " reads the masters and the load order's plugins: give --data (and --load-order)");
        Value fin = Value::Map();
        fin.Set("op", Value::Str("finalize-navmesh"));
        for (const char* k : {"split-tjunctions", "empty-navmeshes", "clockwise", "grid"})
            if (const Value* v = op.Find(k)) fin.Set(k, *v);

        Value rep = Value::Map();
        rep.Set("op", Value::Str(opName));
        rep.Set("navmesh", Value::Str(key));
        rep.Set("patch", Value::Str(patch));

        // The navmesh in the document, for patch no: the plugin is the Dropped NAVM Plugin.
        NopLo lo;
        const bool wantLo = patch == "yes" || undelete;
        if (wantLo && !NopReadLoadOrder(&lo)) return false;

        if (patch == "no") {
            uint32_t stored = 0;
            if (!ResolveForm(key, &stored, true) || !doc.Find(stored)) return Fail("not_found", key + " is not in " + doc.name() + ": with patch no the document is the plugin that holds the navmesh");
            const Node& node = *doc.At((*doc.Find(stored))[0]);
            // The change only counts in the game when this plugin's copy is the one that wins.
            if (!wantLo && !e.loadOrderPath_.empty() && !e.dataDir_.empty()) {
                NopLo wlo;
                const OpResult keepRes = res;
                if (NopReadLoadOrder(&wlo)) {
                    std::vector<std::string> names;
                    for (const NopFile& f : wlo.files) names.push_back(f.name);
                    const navfin::View wv = NopViewOf(wlo, names);
                    auto w = wv.navs.find(key);
                    if (w != wv.navs.end() && Lower(w->second.file->name) != Lower(doc.name()) && wlo.Find(doc.name()))
                        Warn(w->second.file->name + "'s copy of " + key + " is the one the load order uses, not " + doc.name() + "'s: dropping " + doc.name() + "'s copy changes nothing in the game (use --from " + w->second.file->name + ", or a patch)");
                } else {
                    const std::string why2 = res.message;
                    res = keepRes;
                    Warn("the load order could not be read, so it is not known whether " + doc.name() + "'s copy of " + key + " is the one that wins: " + why2);
                }
            }
            if (undelete) {
                if (!(node.flags() & 0x20)) return Fail("not_deleted", key + " is not a deleted record in " + doc.name());
                std::string from;
                if (!NopPrecedingVersion(lo, doc.name(), key, &from))
                    return Fail("no_master_copy", key + " has no version in the masters of " + doc.name() + " to fill it from (it is new in this plugin): delete-navmesh removes a navmesh the plugin made");
                if (!NopUndeleteRecord(key, from)) return false;
                rep.Set("undeleted_from", Value::Str(from));
            }
            float shift = 0, lowest = 0;
            size_t verts = 0;
            if (!NopDropRecord(key, &shift, &lowest, &verts)) return false;
            Value dr = Value::Map();
            dr.Set("lowest_before", Value::Float(lowest));
            dr.Set("shift", Value::Float(shift));
            dr.Set("vertices", Value::Int(static_cast<int64_t>(verts)));
            rep.Set("drop", std::move(dr));
            // Its cell, from the document.
            std::string err;
            Bytes selfBytes;
            if (!doc.Serialize(&selfBytes, WriteOptions(), &err)) return Fail("internal", "the plugin does not serialize: " + err);
            std::unique_ptr<Plugin> self = Plugin::FromMemory(selfBytes.data(), selfBytes.size(), doc.name(), cat, &err);
            if (!self) return Fail("internal", "the plugin does not read back: " + err);
            const Record* rec = self->Find(stored);
            if (!rec || !rec->parent) return Fail("not_found", key + " sits in no cell");
            const std::string cellKey = LowerKey(self->FormKey(rec->parent));
            fin.Set("cell", Value::Str(cellKey));
            rep.Set("cell", Value::Str(cellKey));
            finForced_.clear();
            // Island data: the dropped navmesh's gets the box of its vertices (box only).
            finIslandKeys_.clear();
            finIslandKeys_.insert(navfin::LowerKey(key));
            finBoxOnlyDone_.clear();
            const bool ok = OpFinalizeNavmesh(fin);
            finIslandKeys_.clear();
            if (ok) NopReportBoxOnly(&rep);
            std::string finRep = res.report;
            res.report.clear();
            if (!ok) return false;
            Value fv;
            std::string perr;
            if (ParseJson(finRep, &fv, &perr)) {
                if (const Value* dc = fv.Find("dropped_navmesh_has_clean_disconnected_parts")) rep.Set("dropped_navmesh_has_clean_disconnected_parts", *dc);
                rep.Set("finalize", std::move(fv));
            }
            // The plugin's own doors whose XNDP still names the dropped navmesh lose it, as in a patch.
            if (!NopClearXndpNaming(key, &rep)) return false;
            if (!NopNvppRepair({{LowerKey(key), navnvpp::Use::Dropped}}, &rep, BoolOr(op, "force", false), nullptr, false)) return false;
            res.navops = JsonOf(rep);
            return true;
        }

        // --- patch yes ----------------------------------------------------------------------------------------------
        if (NopRecordCount() != 0) return Fail("patch_not_empty", "a patch is made in a new, empty plugin: " + doc.name() + " already holds records");
        auto proper = [&](const std::string& k) {
            const size_t colon = k.rfind(':');
            const NopFile* f = colon == std::string::npos ? nullptr : lo.Find(k.substr(0, colon));
            std::string id = k.substr(colon + 1);
            for (char& c : id) c = static_cast<char>(toupper(static_cast<unsigned char>(c)));
            return (f ? f->name : k.substr(0, colon)) + ":" + id;
        };
        // The Dropped NAVM Plugin and the Override Plugin.
        std::string dName = StrOr(op, "from", "");
        navfin::View all = NopViewOf(lo, [&] {
            std::vector<std::string> n;
            for (const NopFile& f : lo.files) n.push_back(f.name);
            return n;
        }());
        if (dName.empty()) {
            if (undelete) {
                auto w = all.navs.find(key);
                if (w == all.navs.end()) return Fail("not_found", key + " is in no plugin of the load order");
                if (!all.Nav(w->second).deleted) return Fail("not_deleted", key + " is not deleted in the load order (its last version is " + w->second.file->name + "'s)");
                dName = w->second.file->name;
            } else {
                dName = key.substr(0, key.rfind(':'));
            }
        }
        const NopFile* dFile = lo.Find(dName);
        if (!dFile) return Fail("not_in_load_order", dName + " is not a plugin of the load order (in the data folder and in plugins.txt)");
        dName = dFile->name;
        const ScanNav* dNav = nullptr;
        for (const ScanNav& n : dFile->scan->navs)
            if (n.key == key) dNav = &n;
        if (!dNav) return Fail("not_found", dName + " holds no record of " + key);
        if (undelete && !dNav->deleted) return Fail("not_deleted", key + " is not deleted in " + dName);
        if (!undelete && dNav->deleted) return Fail("deleted_navmesh", key + " is deleted in " + dName + ": undelete-navmesh fills it again from its master's version");
        std::string oName;
        {
            auto w = all.navs.find(key);
            if (w != all.navs.end() && w->second.file != dFile->scan.get()) oName = w->second.file->name;
        }
        rep.Set("dropped_plugin", Value::Str(dName));
        rep.Set("override_plugin", oName.empty() ? Value() : Value::Str(oName));
        // 1. the Compiled Masters.
        std::set<std::string> compiledSet;
        for (const char* b : {"Skyrim.esm", "Update.esm", "Dawnguard.esm", "HearthFires.esm", "Dragonborn.esm"})
            if (lo.Find(b)) compiledSet.insert(Lower(b));
        NopClosure(lo, dName, &compiledSet);
        if (!oName.empty()) NopClosure(lo, oName, &compiledSet);
        const std::vector<std::string> compiled = NopSorted(lo, compiledSet);
        rep.Set("compiled_masters", NopStrList(compiled));
        // The relevant cells and the Necessary Records, by the whole load order.
        NopArea area;
        std::string why;
        if (!NopAreaOf(all, dNav->cellKey, &area, &why)) return Fail("bad_op", why);
        std::vector<std::string> cellNames;
        for (const std::string& c : area.cells) cellNames.push_back(c);
        std::map<std::string, bool> doorCache;
        // The doors that belong to the area: they stand in it, or their partner's marker lies in it.
        auto doorsOf = [&](const navfin::View& v) {
            std::vector<std::string> keys;
            for (const auto& [dk, dw] : v.doors) {
                const ScanDoor& d = v.Door(dw);
                if (d.baseKey.empty() || !NopIsDoor(lo, d.baseKey, &doorCache)) continue;
                bool in = NopPosIn(v, area, d.cellKey, d.hasPlace, d.refPos);
                if (!in && !d.partnerKey.empty()) {
                    auto pit = v.doors.find(d.partnerKey);
                    if (pit != v.doors.end()) in = NopPosIn(v, area, d.cellKey, true, v.Door(pit->second).pos);
                }
                if (in) keys.push_back(dk);
            }
            return keys;
        };
        std::set<std::string> holders;
        for (const std::string& c : area.cells) {
            auto nl = all.navsOfCell.find(c);
            if (nl != all.navsOfCell.end())
                for (const std::string& nk : nl->second) holders.insert(all.navs.at(nk).file->name);
        }
        for (const std::string& dk : doorsOf(all)) holders.insert(all.doors.at(dk).file->name);
        // The winners of the Relevant CELLs and of the world record count too: they are what the patch's context records stand for.
        for (const std::string& c : area.cells) {
            auto cw = all.cells.find(c);
            if (cw != all.cells.end()) holders.insert(cw->second.file->name);
        }
        if (area.exterior) {
            const NopFile* wf = nullptr;
            for (const NopFile& f : lo.files) {
                const Record* wr = NopRecordIn(*f.nf->plugin, area.world);
                if (wr && wr->type == "WRLD") wf = &f;
            }
            if (wf) holders.insert(wf->name);
        }
        std::vector<std::string> loWinning;
        std::vector<std::string> others;  // LO Winning Plugins that are not Compiled Masters
        for (const std::string& h : holders) {
            if (Lower(h) == Lower(dName) || (!oName.empty() && Lower(h) == Lower(oName))) continue;
            loWinning.push_back(h);
            if (!compiledSet.count(Lower(h))) others.push_back(h);
        }
        rep.Set("lo_winning_plugins", NopStrList(loWinning));
        // 2.4 / 2.5 / 2.6.
        std::string branch, scope;
        if (loWinning.empty()) {
            branch = "2.4";
            scope = "pair";
        } else if (others.empty()) {
            branch = "2.4-compiled";  // other plugins hold records, all of them Compiled Masters already: the same as 2.4
            scope = "pair";
        } else {
            branch = "2.5";
            scope = scopeMode;
            if (scope == "ask" && confirmed_.count("patch_scope")) scope = "load-order";
            if (scope == "ask") {
                std::string list;
                for (const std::string& o : others) list += (list.empty() ? "" : ", ") + o;
                Fail("patch_scope", "Other plugins hold winning navmeshes or load doors of " + std::to_string(area.cells.size()) + " cell(s) around " + key + ": " + list +
                                        ". Choose scope pair (a patch for " + dName + (oName.empty() ? "" : " and " + oName) + " only) or scope load-order (every plugin and record found)");
                res.confirm = "patch_scope";
                return false;
            }
        }
        rep.Set("scope_branch", Value::Str(branch));
        rep.Set("scope", Value::Str(scope));
        // 3. the masters.
        std::set<std::string> scopedSet = compiledSet;
        if (scope == "load-order")
            for (const std::string& h : loWinning) NopClosure(lo, h, &scopedSet);
        const std::vector<std::string> scoped = NopSorted(lo, scopedSet);
        rep.Set("scoped_plugins", NopStrList(scoped));
        // 4. the name.
        std::string patchName;
        {
            std::string given = StrOr(op, "name", "");
            if (!given.empty()) {
                patchName = given;
                if (patchName.find_first_of("\\/:") != std::string::npos) return Fail("bad_op", "name is a plugin's file name, with no folder (" + patchName + "): the folder is --out-dir");
                {
                    const std::string low = Lower(patchName);
                    auto ends = [&](const char* x) { const size_t n = strlen(x); return low.size() >= n && low.compare(low.size() - n, n, x) == 0; };
                    if (!ends(".esp") && !ends(".esm") && !ends(".esl")) patchName += ".esp";
                }
                if (patchName.size() > navops::kMaxPatchName) return Fail("patch_name_too_long", patchName + " is longer than " + std::to_string(navops::kMaxPatchName) + " characters");
            } else {
                const navops::PatchNameResult pn = navops::PatchName(navops::BaseName(dName), navops::BaseName(oName), scope == "load-order");
                if (!pn.ok) return Fail("patch_name_too_long", pn.why);
                patchName = pn.name;
                rep.Set("name_camel_cased", Value::Bool(pn.camelCased));
                rep.Set("name_truncated_by", Value::Int(pn.truncatedBy));
            }
            const std::wstring outDir = WidenUtf8(StrOr(op, "out-dir", ""));
            auto taken = [&](const std::string& n) {
                if (GetFileAttributesW((e.dataDir_ + L"\\" + WidenUtf8(n)).c_str()) != INVALID_FILE_ATTRIBUTES) return true;
                return !outDir.empty() && GetFileAttributesW((outDir + L"\\" + WidenUtf8(n)).c_str()) != INVALID_FILE_ATTRIBUTES;
            };
            if (taken(patchName)) {
                if (!given.empty()) return Fail("patch_name_exists", patchName + " exists already (in the data folder or the output folder): give another name");
                if (!confirmed_.count("patch_name_numbered")) {
                    Fail("patch_name_numbered", "patch_name_exists: " + patchName + " exists already (in the data folder or the output folder): give name, or confirm patch_name_numbered to add a number (\"X patch 2.esp\")");
                    res.confirm = "patch_name_numbered";
                    return false;
                }
                const size_t dot = patchName.rfind('.');
                const std::string stem = patchName.substr(0, dot), ext = patchName.substr(dot);
                std::string n2;
                for (int k = 2; k < 1000; ++k) {
                    n2 = stem + " " + std::to_string(k) + ext;
                    if (!taken(n2)) break;
                }
                if (n2.size() > navops::kMaxPatchName || taken(n2)) return Fail("patch_name_too_long", "no free numbered name of at most " + std::to_string(navops::kMaxPatchName) + " characters");
                patchName = n2;
            }
        }
        rep.Set("patch_name", Value::Str(patchName));
        res.outputName = patchName;

        // The masters, in load order, before any record is copied (so none is placed out of order).
        for (const std::string& m : scoped) {
            if (!AddMaster(m, false, e.dataDir_, true, true)) return false;
        }
        const navfin::View sv = NopViewOf(lo, scoped);
        // The cells the patch carries as context come from the Scoped Plugins: where a plugin outside them wins the cell, the patch's copy
        // is older than the load order's and a patch loaded last would revert that plugin's cell data.
        {
            std::vector<std::string> older;
            for (const std::string& c : area.cells) {
                auto sw = sv.cells.find(c);
                auto aw = all.cells.find(c);
                if (sw != sv.cells.end() && aw != all.cells.end() && sw->second.file != aw->second.file)
                    older.push_back(proper(c) + ": the patch takes " + sw->second.file->name + "'s, the load order uses " + aw->second.file->name + "'s");
            }
            if (!older.empty()) Warn("the patch's context cells are older than the load order's for " + std::to_string(older.size()) + " cell(s) (cells_older_than_load_order): scope load-order takes the winners");
            rep.Set("cells_older_than_load_order", NopStrList(older));
        }
        // 5. the winning cells, as context.
        {
            Value cl = Value::List();
            for (const std::string& c : area.cells) {
                auto w = sv.cells.find(c);
                if (w == sv.cells.end()) continue;
                if (!NopCopyFrom(w->second.file->name, c)) return false;
                cl.Items().push_back(Value::Str(c));
            }
            rep.Set("relevant_cells", std::move(cl));
        }
        // 6. the dropped navmesh from its own plugin, then the rest.
        std::vector<std::string> navCopied, doorCopied, partnerCopied, destCells;
        if (!NopCopyFrom(dName, key)) return false;
        navCopied.push_back(key);
        if (undelete) {
            std::string from;
            if (!NopPrecedingVersion(lo, dName, key, &from))
                return Fail("no_master_copy", key + " has no version in the masters of " + dName + " to fill it from (it is new in that plugin): delete-navmesh removes a navmesh the plugin made");
            if (!NopUndeleteRecord(key, from)) return false;
            rep.Set("undeleted_from", Value::Str(from));
        }
        for (const std::string& c : area.cells) {
            auto nl = sv.navsOfCell.find(c);
            if (nl == sv.navsOfCell.end()) continue;
            for (const std::string& nk : nl->second) {
                if (nk == key) continue;
                if (!NopCopyFrom(sv.navs.at(nk).file->name, nk)) return false;
                navCopied.push_back(nk);
            }
        }
        std::vector<std::string> doorKeys = doorsOf(sv);
        for (const std::string& dk : doorKeys) {
            if (!NopCopyFrom(sv.doors.at(dk).file->name, dk)) return false;
            doorCopied.push_back(dk);
        }
        // 7. partner doors and the cells they lead to.
        for (const std::string& dk : doorKeys) {
            const ScanDoor& d = sv.Door(sv.doors.at(dk));
            if (d.partnerKey.empty()) continue;
            auto pit = sv.doors.find(d.partnerKey);
            if (pit == sv.doors.end()) {
                Warn("door " + dk + "'s partner " + d.partnerKey + " is not among the scoped plugins' live doors: it was not copied");
                continue;
            }
            const ScanDoor& pd = sv.Door(pit->second);
            if (std::find(doorCopied.begin(), doorCopied.end(), d.partnerKey) == doorCopied.end() &&
                std::find(partnerCopied.begin(), partnerCopied.end(), d.partnerKey) == partnerCopied.end()) {
                if (!NopCopyFrom(pit->second.file->name, d.partnerKey)) return false;
                partnerCopied.push_back(d.partnerKey);
            }
            std::string dest;
            auto pc = sv.cells.find(pd.cellKey);
            if (pc != sv.cells.end()) {
                const ScanCell& c = sv.Cell(pc->second);
                if (c.worldKey.empty()) {
                    dest = pd.cellKey;
                } else {
                    const int gx = pd.hasPlace ? navops::GridOf(pd.refPos.x) : c.gx, gy = pd.hasPlace ? navops::GridOf(pd.refPos.y) : c.gy;
                    auto g = sv.grid.find(std::make_tuple(c.worldKey, gx, gy));
                    if (g != sv.grid.end()) dest = g->second;
                }
            }
            if (dest.empty()) {
                Warn("the cell door " + d.partnerKey + " stands in was not found: no destination cell was added");
                continue;
            }
            if (std::find(destCells.begin(), destCells.end(), dest) == destCells.end() && std::find(area.cells.begin(), area.cells.end(), dest) == area.cells.end()) {
                auto w = sv.cells.find(dest);
                if (w != sv.cells.end() && NopCopyFrom(w->second.file->name, dest)) destCells.push_back(dest);
                else if (w == sv.cells.end()) Warn("the destination cell " + dest + " is in none of the scoped plugins");
            }
        }
        {
            Value nr = Value::Map();
            nr.Set("navmeshes", NopStrList(navCopied));
            nr.Set("load_doors", NopStrList(doorCopied));
            nr.Set("partner_doors", NopStrList(partnerCopied));
            rep.Set("necessary_records", std::move(nr));
            rep.Set("destination_cells", NopStrList(destCells));
        }
        // The doors whose XNDP names the dropped navmesh (whichever plugin's copy wins): they are in the patch, so that nothing is left
        // pointing at a triangle of a navmesh that is gone from the cell. Finalize decides their XNDP; what it leaves is taken off below.
        std::vector<std::string> doorsNamingDropped;
        {
            for (const auto& [rk, rw] : sv.refs) {
                const ScanDoor& d = sv.Door(rw);
                if (d.deleted || !d.hasXndp || d.xndpKey != key) continue;
                uint32_t st = 0;
                if (!(ResolveForm(rk, &st, true) && doc.Find(st))) {
                    if (!NopCopyFrom(rw.file->name, rk)) return false;
                }
                doorsNamingDropped.push_back(rk);
            }
            for (const auto& [rk, rw] : all.refs) {
                const ScanDoor& d = all.Door(rw);
                if (d.deleted || !d.hasXndp || d.xndpKey != key) continue;
                auto sw = sv.refs.find(rk);
                if (sw == sv.refs.end() || sw->second.file != rw.file)
                    Warn("door " + proper(rk) + " in " + rw.file->name + " names " + key + " in its XNDP, and " + rw.file->name + " is not among the scoped plugins: the patch cannot fix that XNDP (scope load-order includes it)");
            }
            rep.Set("doors_naming_dropped_navmesh", NopStrList(doorsNamingDropped));
        }
        // 9. the door markers that the drop leaves on no live navmesh. Judged against the navmesh as the game used it before the drop:
        // the winning copy of the load order, and the Dropped NAVM Plugin's copy (the one the patch holds).
        std::vector<navfin::Nav> befores;
        {
            navfin::Nav b;
            auto w = all.navs.find(key);
            if (w != all.navs.end())
                if (const NopFile* wf = lo.Find(w->second.file->name))
                    if (NopNavIn(*wf, key, &b)) befores.push_back(std::move(b));
            navfin::Nav b2;
            if (NopDocNav(key, &b2)) befores.push_back(std::move(b2));
        }
        std::vector<navops::MarkerDoor> markerDoors;
        {
            for (const std::string& dk : doorKeys) {
                const ScanDoor& d = sv.Door(sv.doors.at(dk));
                if (d.partnerKey.empty()) continue;
                auto pit = sv.doors.find(d.partnerKey);
                if (pit == sv.doors.end()) continue;
                const navfin::V3 marker = sv.Door(pit->second).pos;
                // Only the doors whose marker lies in the dropped navmesh's own cell.
                bool inCell;
                if (area.exterior) {
                    auto dc = sv.cells.find(d.cellKey);
                    inCell = dc != sv.cells.end() && sv.Cell(dc->second).worldKey == area.world && navops::GridOf(marker.x) == area.gx && navops::GridOf(marker.y) == area.gy;
                } else {
                    inCell = d.cellKey == area.cellKey;
                }
                if (inCell) markerDoors.push_back({proper(dk), proper(d.partnerKey), marker});
            }
        }
        std::vector<navfin::Nav> liveNavs;
        {
            auto nl = sv.navsOfCell.find(area.cellKey);
            if (nl != sv.navsOfCell.end())
                for (const std::string& nk : nl->second) {
                    if (nk == key) continue;
                    navfin::Nav n;
                    if (NopDocNav(nk, &n)) liveNavs.push_back(std::move(n));
                }
        }
        const std::set<std::string> formsBefore = NopDocForms();
        float shift = 0, lowest = 0;
        size_t verts = 0;
        // Island data: the dropped navmesh's gets the box of its vertices (box only).
        finIslandKeys_.clear();
        finIslandKeys_.insert(navfin::LowerKey(key));
        finBoxOnlyDone_.clear();
        if (!NopDropRecord(key, &shift, &lowest, &verts)) return false;
        {
            Value dr = Value::Map();
            dr.Set("lowest_before", Value::Float(lowest));
            dr.Set("shift", Value::Float(shift));
            dr.Set("vertices", Value::Int(static_cast<int64_t>(verts)));
            rep.Set("drop", std::move(dr));
        }
        std::set<std::string> extraCells;
        {
            std::vector<const navfin::Nav*> live;
            for (const navfin::Nav& n : liveNavs) live.push_back(&n);
            std::vector<navops::MarkerDoor> needing;
            for (const navfin::Nav& b : befores)
                for (const navops::MarkerDoor& d : navops::MarkersLeftOnNothing(markerDoors, b, live))
                    if (std::none_of(needing.begin(), needing.end(), [&](const navops::MarkerDoor& x) { return x.door == d.door; })) needing.push_back(d);
            markerWork.droppedKey = key;
            markerWork.navPlugins = scoped;
            markerWork.extraCells = &extraCells;
            if (!NopFixDoorMarkers(markerWork, needing, lo, sv, area, &rep)) return false;
            rep.Set("door_markers", Value::Str(markerWork.mode));
            rep.Set("door_marker_ignore_box_over", Value::Float(markerWork.ignoreBoxOver));
        }
        // Finalize the cell in the patch (and the cell a moved marker lies in): it reads the scoped plugins and the patch.
        std::vector<std::string> finCells{area.cellKey};
        for (const std::string& c : extraCells) finCells.push_back(c);
        {
            Value fvList = Value::List();
            for (size_t fi = 0; fi < finCells.size(); ++fi) {
                fin.Set("cell", Value::Str(finCells[fi]));
                finForced_ = scoped;
                const bool finOk = OpFinalizeNavmesh(fin);
                finForced_.clear();
                if (fi + 1 == finCells.size()) finIslandKeys_.clear();
                std::string finRep = res.report;
                res.report.clear();
                if (!finOk) return false;
                Value fv;
                std::string perr;
                if (!ParseJson(finRep, &fv, &perr)) continue;
                if (fi == 0) {
                    if (const Value* dc = fv.Find("dropped_navmesh_has_clean_disconnected_parts")) rep.Set("dropped_navmesh_has_clean_disconnected_parts", *dc);
                    rep.Set("finalize", std::move(fv));
                }
                else fvList.Items().push_back(std::move(fv));
            }
            if (!fvList.Items().empty()) rep.Set("finalize_other_cells", std::move(fvList));
            NopReportBoxOnly(&rep);
        }
        {
            std::vector<std::string> added;
            for (const std::string& f : NopDocForms())
                if (!formsBefore.count(f)) added.push_back(f);
            rep.Set("step8_added", NopStrList(added));
        }
        if (!NopNvppRepair({{LowerKey(key), navnvpp::Use::Dropped}}, &rep, BoolOr(op, "force", false), &scoped, false)) return false;
        // A door whose XNDP still names the dropped navmesh (finalize found its marker on no live navmesh and no door link named it):
        // the navmesh is at the bottom of the world, so the XNDP goes.
        if (!NopClearXndpNaming(key, &rep)) return false;
        // 10. cleaning: records identical to the copy the patch's masters give them, then the ITMs (identical to the defining master).
        {
            std::vector<std::string> gone, stays;
            const std::set<std::string> formsBefore2 = NopDocForms();
            if (!NopCleanIdentical(lo, scoped, &gone, &stays)) return false;
            rep.Set("identical_removed", NopStrList(gone));
            rep.Set("identical_kept_with_children", NopStrList(stays));
            Value clean = Value::Map();
            clean.Set("op", Value::Str("clean-itm"));
            if (!OpClean(clean, false, true)) return false;
            rep.Set("itm_removed", Value::Int(static_cast<int64_t>(res.counts["itm_removed"])));
            // Navmeshes the cleaning removed take their info entries with them (the Creation Kit's resave does the same).
            std::set<std::string> removedNavs;
            {
                const std::set<std::string> formsPost = NopDocForms();
                for (const std::string& f : formsBefore2) if (f.rfind("NAVM ", 0) == 0 && !formsPost.count(f)) removedNavs.insert(navfin::LowerKey(f.substr(5)));
            }
            size_t entriesGone = 0, listsFixed = 0;
            if (!NopDropNaviEntries(removedNavs, &entriesGone, &listsFixed)) return false;
            rep.Set("navi_entries_dropped", Value::Int(static_cast<int64_t>(entriesGone)));
            rep.Set("navi_lists_fixed", Value::Int(static_cast<int64_t>(listsFixed)));
        }
        // 11. masters, after the cleaning and the navmesh info are final: a master stays when a record that is left points at it (1), overrides
        // a record it holds a different copy of (2), or has edge links or path steps into a navmesh whose winner is its (3).
        // Records the cleaning removed need nothing. (OpCleanMasters has the rule.)
        {
            const std::vector<std::string> mastersBefore = e.masters_;
            Value cm = Value::Map();
            cm.Set("op", Value::Str("clean-masters"));
            cm.Set("report", Value::Bool(true));
            cm.Set("winners_among_masters", Value::Bool(true));  // what is present: the view the re-routes were built from
            if (!OpCleanMasters(cm)) return false;
            std::vector<std::string> keptOther;
            Value keptList = Value::List();
            for (const MasterKeepNote& k : masterKeeps_) {
                Value kv = Value::Map();
                kv.Set("master", Value::Str(k.master));
                kv.Set("rule", Value::Int(k.rule));
                kv.Set("example", Value::Str(k.example));
                keptList.Items().push_back(std::move(kv));
                if (k.rule != 1) keptOther.push_back(k.master);
            }
            rep.Set("masters_kept", std::move(keptList));
            // Kept by the winner rules only (nothing in the patch points at them).
            rep.Set("masters_kept_for_overrides", NopStrList(keptOther));
            std::vector<std::string> removed;
            for (const std::string& m : mastersBefore)
                if (std::find_if(e.masters_.begin(), e.masters_.end(), [&](const std::string& x) { return Lower(x) == Lower(m); }) == e.masters_.end()) removed.push_back(m);
            rep.Set("masters_removed", NopStrList(removed));
            rep.Set("masters", NopStrList(e.masters_));
        }
        // The ESL flag, when the patch qualifies: it holds overrides only (no new record).
        bool esl = false;
        if (eslMode != "no") {
            bool newRecords = false;
            std::function<void(const Node&)> walk = [&](const Node& n) {
                for (const auto& c : n.children) {
                    if (c->isGroup) walk(*c);
                    else if (!SigIs(c->sig(), "TES4") && (c->formId() >> 24) >= SelfIndex()) newRecords = true;
                }
            };
            walk(doc.root());
            if (!newRecords || eslMode == "yes") {
                Value sh = Value::Map();
                sh.Set("op", Value::Str("set-header"));
                sh.Set("esl", Value::Bool(true));
                const OpResult keep = res;
                if (OpSetHeader(sh)) {
                    esl = true;
                } else {
                    const std::string why2 = res.message;
                    res = keep;
                    Warn("the patch qualifies for the ESL flag but it was not set: " + why2);
                }
            }
        }
        rep.Set("esl_flagged", Value::Bool(esl));
        res.navops = JsonOf(rep);
        return true;
    }

    // delete-navmesh: a navmesh this plugin made goes, with everything in the plugin that points at it, as the Creation Kit
    // does when it does not save an empty new navmesh: no record, no navmesh info entry, the next object ID as it was. The
    // plugin's navmeshes lose their edge links to it, the doors' XNDP that names it go, the navmesh info map loses its entry and
    // every list entry that names it; the paths of the path list (NVPP) that run through it are re-routed (a road marker on it is a question: nvpp_route).
    // What other plugins of the load order hold of it is listed and left. Then the cell is finalized in the plugin.
    bool OpDeleteNavmesh(const Value& op) {
        NodePtr keepAlive = doc.rootPtr();
        using namespace navfin;
        if (!NopRefuseMasterOption(op)) return false;
        std::string text = StrOr(op, "navmesh", "");
        if (text.empty()) text = StrOr(op, "form", "");
        if (text.empty()) return Fail("bad_op", "delete-navmesh needs navmesh: the NAVM as Owner.esm:XXXXXX");
        const std::string key = NormalKey(text);
        if (key.empty()) return Fail("bad_op", "navmesh: expected Owner.esm:XXXXXX, got " + text);
        uint32_t stored = 0;
        if (!ResolveForm(key, &stored, true) || !doc.Find(stored)) return Fail("not_found", key + " is not in " + doc.name());
        if ((stored >> 24) < SelfIndex()) return Fail("not_owned", key + " is an override of a master's navmesh: removing the record only shows the master's copy again. drop-navmesh moves it out of the way instead");
        if (doc.Find(stored)->size() != 1) return Fail("duplicate_form", key + " occurs several times in " + doc.name());
        const Path navPath = (*doc.Find(stored))[0];
        if (TypeOf(*doc.At(navPath)) != "NAVM") return Fail("bad_type", key + " is a " + TypeOf(*doc.At(navPath)) + ", not a navmesh");
        if (e.dataDir_.empty()) return Fail("needs_data", "delete-navmesh finalizes the cell afterwards, which reads the masters: give --data (and --load-order)");

        FinIds ids;
        ids.proper[LowerKey(doc.name())] = doc.name();
        for (const std::string& m : e.masters_) ids.proper[LowerKey(m)] = m;
        const Handle hF = ids.Of(key);
        const std::function<Handle(uint32_t)> handleOf = [&](uint32_t st) -> Handle { return st ? ids.Of(FormKey(st)) : 0; };
        const std::function<bool(Handle, uint32_t*)> storedFn = [&](Handle h, uint32_t* s) {
            if (h == 0) {
                *s = 0;
                return true;
            }
            return ResolveForm(ids.Proper(h), s, true);
        };
        // Its cell.
        std::string cellKey;
        {
            std::string err;
            Bytes selfBytes;
            if (!doc.Serialize(&selfBytes, WriteOptions(), &err)) return Fail("internal", "the plugin does not serialize: " + err);
            std::unique_ptr<Plugin> self = Plugin::FromMemory(selfBytes.data(), selfBytes.size(), doc.name(), cat, &err);
            if (!self) return Fail("internal", "the plugin does not read back: " + err);
            const Record* rec = self->Find(stored);
            if (rec && rec->parent) cellKey = LowerKey(self->FormKey(rec->parent));
        }
        // The road path list: the paths through it are re-routed (a road marker on it is a question), before anything else is touched.
        Value nvppRep = Value::Map();
        if (!NopNvppRepair({{LowerKey(key), navnvpp::Use::Deleted}}, &nvppRep, BoolOr(op, "force", false), nullptr, false)) return false;

        // 1. what in the plugin points at it.
        struct Holder {
            Path path;
            std::string key;
            Nav nav;
            size_t links = 0;
        };
        std::vector<Holder> holders;
        std::vector<std::pair<Path, std::string>> doorsNaming;
        std::vector<Path> naviPaths;
        {
            std::function<void(const Node&, Path&)> walk = [&](const Node& n, Path& at) {
                for (uint32_t i = 0; i < n.children.size(); ++i) {
                    const Node& c = *n.children[i];
                    at.push_back(i);
                    if (c.isGroup) {
                        walk(c, at);
                    } else if (!SigIs(c.sig(), "TES4")) {
                        const std::string rt = TypeOf(c);
                        if (rt == "NAVM" && c.formId() != stored && !(c.flags() & 0x20)) {
                            OwnedBody b;
                            if (LoadBody(c, &b)) {
                                const size_t sub = FindSub(b, "NVNM");
                                Holder h;
                                std::string why;
                                if (sub != SIZE_MAX && ParseNvnm(b.subs[sub].data, b.subs[sub].size, handleOf, &h.nav, &why)) {
                                    for (const ELink& l : h.nav.links) h.links += l.nav == hF;
                                    if (h.links) {
                                        h.path = at;
                                        h.key = LowerKey(FormKey(c.formId()));
                                        holders.push_back(std::move(h));
                                    }
                                } else if (sub != SIZE_MAX) {
                                    Warn(FormKey(c.formId()) + ": the NVNM does not read (" + why + "): links from it to " + key + " were not looked for");
                                }
                            }
                        } else if (rt == "REFR") {
                            OwnedBody b;
                            if (LoadBody(c, &b)) {
                                const size_t sub = FindSub(b, "XNDP");
                                if (sub != SIZE_MAX && b.subs[sub].size >= 4 && U32(b.subs[sub].data) == stored) doorsNaming.push_back({at, FormKey(c.formId())});
                            }
                        } else if (rt == "NAVI") {
                            naviPaths.push_back(at);
                        }
                    }
                    at.pop_back();
                }
            };
            Path at;
            walk(doc.root(), at);
        }
        if (!res.code.empty()) return false;
        // 2. what other plugins of the load order hold of it (listed, not edited).
        std::vector<std::string> external;
        if (!e.loadOrderPath_.empty() && !cellKey.empty()) {
            NopLo lo;
            const OpResult keepRes = res;
            bool readLo = NopReadLoadOrder(&lo);
            if (!readLo) {
                const std::string why2 = res.message;
                res = keepRes;
                Warn("the load order could not be read, so what other plugins hold of " + key + " was not looked for: " + why2);
            }
            if (readLo) {
                const View all = NopViewOf(lo, [&] {
                    std::vector<std::string> n;
                    for (const NopFile& f : lo.files) n.push_back(f.name);
                    return n;
                }());
                NopArea area;
                std::string why;
                const bool haveArea = NopAreaOf(all, cellKey, &area, &why);
                for (const NopFile& f : lo.files) {
                    if (Lower(f.name) == Lower(doc.name())) continue;
                    const Plugin* pl = f.nf->plugin.get();
                    for (const ScanDoor& d : f.scan->doors)
                        if (d.hasXndp && d.xndpKey == key) external.push_back("door " + d.key + " in " + f.name + ": XNDP names it");
                    for (const ScanNvmi& en : f.scan->nvmi) {
                        Nvmi n;
                        std::string w2;
                        const Plugin::RawSub& sub = f.scan->naviSubs[en.sub];
                        if (!ParseNvmi(sub.bytes.data(), sub.bytes.size(), [&](uint32_t st) -> Handle { return st ? ids.Of(pl->FormKey(st)) : 0; }, &n, &w2)) continue;
                        if (n.nav == hF) external.push_back("the navmesh info of " + f.name + " has an entry for it");
                        else if (std::find(n.edge.begin(), n.edge.end(), hF) != n.edge.end() || std::find(n.prefEdge.begin(), n.prefEdge.end(), hF) != n.prefEdge.end())
                            external.push_back("the navmesh info entry of " + ids.Proper(n.nav) + " in " + f.name + " lists it");
                    }
                    if (!haveArea) continue;
                    for (const ScanNav& n : f.scan->navs) {
                        if (n.deleted || !n.hasNvnm || std::find(area.cells.begin(), area.cells.end(), n.cellKey) == area.cells.end()) continue;
                        const Record* rec = pl->Find(n.stored);
                        std::vector<Plugin::RawSub> subs;
                        if (!rec || !pl->RawSubrecords(*rec, &subs)) continue;
                        for (const auto& s : subs) {
                            if (s.sig != "NVNM") continue;
                            Nav nav;
                            std::string w2;
                            if (!ParseNvnm(s.bytes.data(), s.bytes.size(), [&](uint32_t st) -> Handle { return st ? ids.Of(pl->FormKey(st)) : 0; }, &nav, &w2)) continue;
                            size_t k = 0;
                            for (const ELink& l : nav.links) k += l.nav == hF;
                            if (k) external.push_back("navmesh " + n.key + " in " + f.name + ": " + std::to_string(k) + " edge link(s) to it");
                        }
                    }
                }
            }
        } else if (e.loadOrderPath_.empty()) {
            Warn("no load order was given (--load-order): what other plugins hold of " + key + " was not looked for");
        }
        for (const std::string& x : external) Warn(x + " (not edited)");

        // 3. the edits.
        size_t linksRemoved = 0;
        for (Holder& h : holders) {
            const size_t n = navops::RemoveLinksTo(&h.nav, hF);
            linksRemoved += n;
            const Node& node = *doc.At(h.path);
            OwnedBody b;
            if (!LoadBody(node, &b)) return false;
            const size_t sub = FindSub(b, "NVNM");
            uint8_t header[16];
            std::memcpy(header, b.subs[sub].data, 16);
            Bytes bytes;
            std::string why;
            if (!SerializeNvnm(h.nav, header, storedFn, &bytes, &why)) return Fail("internal", h.key + ": " + why);
            b.Replace(sub, std::move(bytes));
            PutRecord(h.path, WithBody(node, b));
            Changed(ids.Proper(ids.Of(h.key)), "delete-navmesh", "NVNM.edge_links", std::to_string(n) + " link(s) to " + key, "removed");
        }
        for (const auto& [p, form] : doorsNaming) {
            const Node& node = *doc.At(p);
            OwnedBody b;
            if (!LoadBody(node, &b)) return false;
            const size_t sub = FindSub(b, "XNDP");
            b.subs.erase(b.subs.begin() + static_cast<std::ptrdiff_t>(sub));
            PutRecord(p, WithBody(node, b));
            Changed(form, "delete-navmesh", "XNDP", key, "removed");
        }
        size_t naviChanged = 0;
        for (const Path& np : naviPaths) {
            const Node& node = *doc.At(np);
            OwnedBody b;
            if (!LoadBody(node, &b)) return false;
            bool any = false;
            for (size_t i = b.subs.size(); i-- > 0;) {
                if (!SigIs(b.subs[i].sig, "NVMI") || b.subs[i].size < 4) continue;
                Nvmi en;
                std::string why;
                if (!ParseNvmi(b.subs[i].data, b.subs[i].size, handleOf, &en, &why)) {
                    Warn(FormKey(U32(b.subs[i].data)) + ": the navmesh info entry does not read (" + why + "): left as it is");
                    continue;
                }
                if (en.nav == hF) {
                    b.subs.erase(b.subs.begin() + static_cast<std::ptrdiff_t>(i));
                    any = true;
                    ++naviChanged;
                    Changed(key, "delete-navmesh", "NAVI.NVMI", "set", "removed");
                    continue;
                }
                const size_t e0 = en.edge.size(), p0 = en.prefEdge.size();
                en.edge.erase(std::remove(en.edge.begin(), en.edge.end(), hF), en.edge.end());
                en.prefEdge.erase(std::remove(en.prefEdge.begin(), en.prefEdge.end(), hF), en.prefEdge.end());
                if (en.edge.size() == e0 && en.prefEdge.size() == p0) continue;
                Bytes bytes;
                if (!SerializeNvmi(en, storedFn, &bytes, &why)) return Fail("internal", ids.Proper(en.nav) + ": the info entry cannot be written (" + why + ")");
                b.Replace(i, std::move(bytes));
                any = true;
                ++naviChanged;
                Changed(ids.Proper(en.nav), "delete-navmesh", "NAVI.NVMI", "lists " + key, "removed");
            }
            if (any) PutRecord(np, WithBody(node, b));
        }
        // 4. the record.
        {
            Value del = Value::Map();
            del.Set("op", Value::Str("delete-record"));
            del.Set("form", Value::Str(key));
            if (!OpDelete(del)) return false;
        }
        // 5. the cell, finalized in the plugin.
        Value rep = Value::Map();
        rep.Set("op", Value::Str("delete-navmesh"));
        rep.Set("navmesh", Value::Str(key));
        rep.Set("cell", cellKey.empty() ? Value() : Value::Str(cellKey));
        rep.Set("links_removed", Value::Int(static_cast<int64_t>(linksRemoved)));
        {
            Value hs = Value::List();
            for (const Holder& h : holders) hs.Items().push_back(Value::Str(ids.Proper(ids.Of(h.key))));
            rep.Set("navmeshes_changed", std::move(hs));
            Value ds = Value::List();
            for (const auto& d : doorsNaming) ds.Items().push_back(Value::Str(d.second));
            rep.Set("doors_xndp_removed", std::move(ds));
        }
        rep.Set("navi_entries_changed", Value::Int(static_cast<int64_t>(naviChanged)));
        for (const auto& m : nvppRep.Members()) rep.Set(m.first, m.second);
        rep.Set("external_references", NopStrList(external));
        if (!cellKey.empty()) {
            Value fin = Value::Map();
            fin.Set("op", Value::Str("finalize-navmesh"));
            fin.Set("cell", Value::Str(cellKey));
            for (const char* k : {"split-tjunctions", "empty-navmeshes", "clockwise", "grid"})
                if (const Value* v = op.Find(k)) fin.Set(k, *v);
            finForced_.clear();
            const bool ok = OpFinalizeNavmesh(fin);
            std::string finRep = res.report;
            res.report.clear();
            if (!ok) return false;
            Value fv;
            std::string perr;
            if (ParseJson(finRep, &fv, &perr)) rep.Set("finalize", std::move(fv));
        }
        res.navops = JsonOf(rep);
        return true;
    }
