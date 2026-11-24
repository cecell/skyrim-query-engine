    // --- finalize-navmesh ----------------------------------------------------------------------------------------------
    // Included inside Editor::Impl (ops.cpp). finalize-navmesh runs what the Creation Kit's Finalize Cell does to a
    // cell's navmeshes, from plugin data alone (nav_finalize.h has the rules): the stale portals and door links are
    // stripped, the cell-border portals are made again (T-junctions split first, after the finalize_split question),
    // the triangle grids are rebuilt, the doors whose teleport marker lies in the cell are linked (XNDP), a changed
    // navmesh gets the save-time rules (cover list, grid, door XNDP), and the navmesh info map entries of the cell and
    // of the navmeshes that changed, with the bounds of the cell and its neighbours, are rebuilt in NAVI (its path
    // list, NVPP, is copied as it is). The plugin is the output: only records whose bytes change are written into it,
    // as overrides of the load order's winners. The load order is read from --data and --load-order: the masters, the
    // plugins before this one in the load order (all of them when this plugin is not in it), then this plugin.

    struct FinIds {
        std::map<std::string, navfin::Handle> ids;  // lower-case key -> handle
        std::vector<std::string> text{std::string()};
        std::map<std::string, std::string> proper;  // lower-case owner -> the owner as its own file is named
        navfin::Handle Of(const std::string& key) {
            if (key.empty()) return 0;
            const std::string low = navfin::LowerKey(key);
            auto it = ids.find(low);
            if (it != ids.end()) return it->second;
            const navfin::Handle h = static_cast<navfin::Handle>(text.size());
            ids[low] = h;
            text.push_back(low);
            return h;
        }
        // "Owner.esm:XXXXXX" with the owner in its proper spelling.
        std::string Proper(navfin::Handle h) const {
            if (h == 0 || h >= text.size()) return std::string();
            const std::string& low = text[h];
            const size_t colon = low.rfind(':');
            std::string owner = low.substr(0, colon);
            auto p = proper.find(owner);
            if (p != proper.end()) owner = p->second;
            std::string id = low.substr(colon + 1);
            for (char& c : id) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
            return owner + ":" + id;
        }
        std::string Owner(navfin::Handle h) const {
            const std::string p = Proper(h);
            return p.substr(0, p.rfind(':'));
        }
    };

    // A file name as the file system spells it (the load order may have it in lower case).
    static std::string FinProperName(const std::wstring& dir, const std::string& name) {
        const std::wstring p = dir + L"\\" + WidenUtf8(name);
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileW(p.c_str(), &fd);
        if (h == INVALID_HANDLE_VALUE) return name;
        FindClose(h);
        const std::wstring w = fd.cFileName;
        int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, nullptr, 0, nullptr, nullptr);
        std::string s(static_cast<size_t>(std::max(n - 1, 0)), '\0');
        WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, s.data(), n, nullptr, nullptr);
        return s;
    }

    // A plugin's name as it is written into a master list or a report: as the load order's own files spell it (Skyrim.ccc beside the Data folder's parent,
    // then plugins.txt, the starred or not lines), because that is the spelling the Creation Kit and new-plugin write: the loader returns the file system's
    // spelling, and a Creation Club file may be in lower case on disk while Skyrim.ccc has it in mixed case. A name neither file lists keeps its own spelling when it
    // has a capital letter, otherwise the file system's.
    std::map<std::string, std::string> finSpelling_;
    bool finSpellingRead_ = false;
    void FinReadSpelling() {
        if (finSpellingRead_) return;
        finSpellingRead_ = true;
        auto readFile = [&](const std::wstring& path) {
            std::ifstream in(path.c_str(), std::ios::binary);
            std::string line;
            while (in && std::getline(in, line)) {
                while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t')) line.pop_back();
                size_t b = 0;
                while (b < line.size() && (line[b] == ' ' || line[b] == '\t')) ++b;
                line.erase(0, b);
                if (line.size() >= 3 && static_cast<unsigned char>(line[0]) == 0xEF && static_cast<unsigned char>(line[1]) == 0xBB && static_cast<unsigned char>(line[2]) == 0xBF) line.erase(0, 3);
                if (line.empty() || line[0] == '#') continue;
                if (line[0] == '*') line.erase(0, 1);
                if (!line.empty()) finSpelling_.insert({LowerKey(line), line});  // the first listing of a name decides
            }
        };
        if (!e.dataDir_.empty()) readFile(e.dataDir_ + L"\\..\\Skyrim.ccc");
        if (!e.loadOrderPath_.empty()) readFile(e.loadOrderPath_);
    }
    std::string FinListedName(const std::wstring& dir, const std::string& name) {
        FinReadSpelling();
        auto it = finSpelling_.find(LowerKey(name));
        if (it != finSpelling_.end()) return it->second;
        for (char c : name)
            if (c >= 'A' && c <= 'Z') return name;
        return FinProperName(dir, name);
    }

    // The names plugins.txt lists after this plugin's own line (starred or not), lower case; empty when it does not list it.
    std::set<std::string> FinListedAfterDoc() const {
        std::set<std::string> after;
        std::ifstream in(e.loadOrderPath_.c_str(), std::ios::binary);
        if (!in) return after;
        std::string line;
        bool seen = false;
        while (std::getline(in, line)) {
            while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t')) line.pop_back();
            size_t b = 0;
            while (b < line.size() && (line[b] == ' ' || line[b] == '\t')) ++b;
            line.erase(0, b);
            if (line.size() >= 3 && static_cast<unsigned char>(line[0]) == 0xEF && static_cast<unsigned char>(line[1]) == 0xBB && static_cast<unsigned char>(line[2]) == 0xBF) line.erase(0, 3);
            if (line.empty() || line[0] == '#') continue;
            if (line[0] == '*') line.erase(0, 1);
            const std::string k = LowerKey(line);
            if (seen) after.insert(k);
            else if (k == LowerKey(doc.name())) seen = true;
        }
        if (!seen) after.clear();
        return after;
    }

    // Whether a plugin of the data folder sits in the masters group (.esm, .esl or the ESM flag): such a plugin loads before the others.
    bool FinIsMasterGroup(const std::string& name) {
        bool mg = false;
        std::vector<std::string> sub;
        std::string why;
        return e.MasterFactsOf(name, e.dataDir_, &mg, &sub, &why) && mg;
    }

    // The plugins to read, in load order: the five base masters, this plugin's masters (through their own), and with a plugins.txt
    // (SetLoadOrderPath) the game's load order as skqe::LoadOrder builds it (the base masters, Skyrim.ccc, the starred lines,
    // masters before the rest), cut at this plugin. Without one: the masters only. *problems: what could not be settled.
    std::vector<std::string> FinFileNames(std::vector<std::string>* problems) {
        // The navmesh ops that build a patch read the patch's scope (the plugins they copied from), not the load order.
        if (!finForced_.empty()) return finForced_;
        std::vector<std::string> names;
        std::set<std::string> seen;
        auto add = [&](const std::string& n) {
            if (seen.insert(LowerKey(n)).second) names.push_back(n);
        };
        static const char* const kBase[] = {"Skyrim.esm", "Update.esm", "Dawnguard.esm", "HearthFires.esm", "Dragonborn.esm"};
        for (const char* b : kBase) {
            if (LowerKey(b) == LowerKey(doc.name())) break;  // a base master is read after the ones before it only
            if (GetFileAttributesW((e.dataDir_ + L"\\" + WidenUtf8(b)).c_str()) != INVALID_FILE_ATTRIBUTES) add(b);
        }
        std::vector<std::string> masters;
        {
            std::set<std::string> walked;
            std::function<void(const std::string&)> walk = [&](const std::string& name) {
                if (!walked.insert(LowerKey(name)).second) return;
                std::vector<std::string> sub;
                bool mg;
                std::string why;
                if (e.MasterFactsOf(name, e.dataDir_, &mg, &sub, &why))
                    for (const std::string& m : sub) walk(m);
                masters.push_back(name);
            };
            for (const std::string& m : e.masters_) walk(m);
        }
        if (!e.loadOrderPath_.empty()) {
            skqe::BuildOptions bo;
            bo.data = e.dataDir_;
            bo.loadOrderFile = e.loadOrderPath_;
            std::string err;
            std::vector<std::string> missing;
            const std::vector<std::string> order = skqe::LoadOrder(bo, nullptr, &err, &missing);
            if (!err.empty()) {
                problems->push_back("the load order could not be built (" + err + "): only the masters were read");
            } else {
                for (const std::string& m : missing) {
                    bool base = false;
                    for (const char* b : kBase) base = base || LowerKey(b) == LowerKey(m);
                    if (!base && LowerKey(m) != LowerKey(doc.name())) problems->push_back(m + " is in the load order but not in the data folder: its navmeshes and doors were not read");
                }
                std::set<std::string> inOrder;
                for (const std::string& n : order) inOrder.insert(LowerKey(n));
                for (const std::string& m : masters)
                    if (!inOrder.count(LowerKey(m))) add(m);
                // This plugin may be in plugins.txt but not in the data folder (a file being edited elsewhere): the order does not hold it,
                // so it is cut where the file lists it: what the file lists after it, and is not a master, is not read.
                const std::set<std::string> afterDoc = inOrder.count(LowerKey(doc.name())) ? std::set<std::string>() : FinListedAfterDoc();
                // What loads after it is not read, except its own masters (a mis-ordered plugins.txt can list them after it).
                auto isMaster = [&](const std::string& n) {
                    for (const std::string& m : masters)
                        if (LowerKey(m) == LowerKey(n)) return true;
                    return false;
                };
                bool pastDoc = false;
                for (const std::string& n : order) {
                    if (LowerKey(n) == LowerKey(doc.name())) {
                        pastDoc = true;
                        continue;
                    }
                    if (pastDoc || (afterDoc.count(LowerKey(n)) && !FinIsMasterGroup(n))) {
                        if (isMaster(n)) add(n);
                        continue;
                    }
                    add(n);
                }
                return names;
            }
        }
        for (const std::string& m : masters) add(m);
        return names;
    }

    // The plugins after this one in the load order (SetLoadOrderPath); empty without one, or when this plugin is not in it.
    std::vector<std::string> FinLaterNames() {
        std::vector<std::string> later;
        if (e.loadOrderPath_.empty()) return later;
        skqe::BuildOptions bo;
        bo.data = e.dataDir_;
        bo.loadOrderFile = e.loadOrderPath_;
        std::string err;
        std::vector<std::string> missing;
        const std::vector<std::string> order = skqe::LoadOrder(bo, nullptr, &err, &missing);
        if (!err.empty()) return later;
        bool after = false;
        std::set<std::string> inOrder;
        for (const std::string& n : order) inOrder.insert(LowerKey(n));
        // A plugin that is in plugins.txt but not in the data folder is not in the order: what the file lists after it counts as later.
        const std::set<std::string> afterDoc = inOrder.count(LowerKey(doc.name())) ? std::set<std::string>() : FinListedAfterDoc();
        for (const std::string& n : order) {
            if (after) later.push_back(n);
            else if (LowerKey(n) == LowerKey(doc.name())) after = true;
            else if (afterDoc.count(LowerKey(n)) && !FinIsMasterGroup(n)) later.push_back(n);
        }
        return later;
    }

    // Records of `pl` that hold the form `id` (a FormID of the plugin named `owner`) as a 32-bit word: its own record (an override), or a field naming it.
    // A raw word search: a float that happens to equal the FormID would count too, so callers word the finding as "names".
    static std::vector<std::string> FinNamesOf(const Plugin& pl, const std::string& owner, uint32_t id) {
        std::vector<std::string> hits;
        const std::vector<std::string> ms = pl.mastersUtf8();
        uint32_t idx = UINT32_MAX;
        for (size_t i = 0; i < ms.size(); ++i)
            if (LowerKey(ms[i]) == LowerKey(owner)) idx = static_cast<uint32_t>(i);
        if (idx == UINT32_MAX) return hits;  // this plugin does not have the owner as a master: it cannot name the form
        const uint32_t want = idx << 24 | id;
        for (const Record& r : pl.records()) {
            if (r.type == "TES4") continue;
            bool hit = r.formId == want;
            std::vector<Plugin::RawSub> subs;
            if (!hit && pl.RawSubrecords(r, &subs))
                for (const auto& s : subs) {
                    for (size_t o = 0; !hit && o + 4 <= s.bytes.size(); o += 4)
                        hit = (static_cast<uint32_t>(s.bytes[o]) | static_cast<uint32_t>(s.bytes[o + 1]) << 8 | static_cast<uint32_t>(s.bytes[o + 2]) << 16 | static_cast<uint32_t>(s.bytes[o + 3]) << 24) == want;
                    if (hit) break;
                }
            if (hit) hits.push_back(r.type + " " + pl.FormKey(r.formId));
            if (hits.size() >= 5) break;
        }
        return hits;
    }

    static Value FinV3(const navfin::V3& v) {
        Value l = Value::List();
        l.Items().push_back(Value::Float(v.x));
        l.Items().push_back(Value::Float(v.y));
        l.Items().push_back(Value::Float(v.z));
        return l;
    }

    // One navmesh's links as "triangle:edge" -> "type,target,target triangle", for the report.
    static std::map<std::pair<uint32_t, int>, navfin::ELink> FinEdgeLinks(const navfin::Nav& n) {
        std::map<std::pair<uint32_t, int>, navfin::ELink> m;
        for (size_t ti = 0; ti < n.tris.size(); ++ti)
            for (int k = 0; k < 3; ++k)
                if (n.tris[ti].Link(k) && n.tris[ti].slot[k] < n.links.size()) m[{static_cast<uint32_t>(ti), k}] = n.links[n.tris[ti].slot[k]];
        return m;
    }

    bool OpFinalizeNavmesh(const Value& op) {
        NodePtr keepAlive = doc.rootPtr();
        using namespace navfin;
        // split-only: the navmesh split-disconnected-parts names: the cell is its own, and nothing but the split is done.
        const std::string splitOnly = StrOr(op, "split-only", "");
        std::string cellText = StrOr(op, "cell", "");
        if (cellText.empty() && splitOnly.empty()) return Fail("bad_op", "finalize-navmesh needs cell: the CELL as Owner.esm:XXXXXX");
        std::string cellKey = NormalKey(cellText);
        if (cellKey.empty() && splitOnly.empty()) return Fail("bad_op", "cell: expected Owner.esm:XXXXXX, got " + cellText);
        const std::string splitParts = StrOr(op, "split-disconnected-parts", "no");
        if (splitParts != "no" && splitParts != "yes" && splitParts != "ask") return Fail("bad_op", "split-disconnected-parts is no, yes or ask");
        const std::string splitIdMode = StrOr(op, "split-formids", "next");
        if (splitIdMode != "next" && splitIdMode != "ck") return Fail("bad_op", "split-formids is next (the plugin's next object ID, then one more for each) or ck (the next object ID + 0x5100, as the Creation Kit gives them)");
        // split-neighbours: what happens to the navmeshes of the load order the plugin does not hold when a portal of theirs points at a triangle that moved or
        // got another index. keep (the default of the op split-disconnected-parts: a plain save of the Creation Kit writes only the navmeshes the plugin has) leaves
        // them as they are and reports the stale portals; write overrides them in the plugin and removes the portals (what finalize-navmesh does).
        const std::string splitNeighbours = StrOr(op, "split-neighbours", splitOnly.empty() ? "write" : "keep");
        if (splitNeighbours != "keep" && splitNeighbours != "write") return Fail("bad_op", "split-neighbours is keep (leave the navmeshes the plugin does not hold) or write (override them and remove the stale portals)");
        std::string splitMode = StrOr(op, "split-tjunctions", "");
        if (splitMode.empty()) splitMode = StrOr(op, "splitTjunctions", "ask");
        if (splitMode != "ask" && splitMode != "yes" && splitMode != "no") return Fail("bad_op", "split-tjunctions is ask, yes or no");
        const std::string gridMode = StrOr(op, "grid", "ck");
        if (gridMode != "ck" && gridMode != "safe") return Fail("bad_op", "grid is ck or safe");
        std::string emptyMode = StrOr(op, "empty-navmeshes", "");
        if (emptyMode.empty()) emptyMode = StrOr(op, "emptyNavmeshes", "ask");
        if (emptyMode != "ask" && emptyMode != "delete" && emptyMode != "keep") return Fail("bad_op", "empty-navmeshes is ask, delete or keep");
        const std::string cwMode = StrOr(op, "clockwise", "report");
        if (cwMode != "report" && cwMode != "rewind") return Fail("bad_op", "clockwise is report or rewind");
        const bool plan = BoolOr(op, "plan", false);
        if (e.dataDir_.empty()) return Fail("needs_data", "finalize-navmesh reads the masters and the load order's plugins: give --data (and --load-order)");

        // --- the plugins ---------------------------------------------------------------------------------------------
        FinIds ids;
        Editor::NavCache& cache = NavIndex();
        std::vector<std::shared_ptr<FileScan>> scans;
        std::vector<std::string> orderProblems;
        const std::vector<std::string> fileNames = FinFileNames(&orderProblems);
        for (const std::string& pr : orderProblems) Warn(pr);
        for (const std::string& name : fileNames) {
            NavFile* f = NavOpenFile(cache, name);
            if (!f->plugin) {
                Warn(name + " " + f->error + ": its cells, navmeshes and doors were not read");
                continue;
            }
            if (!f->scan) f->scan = ScanFile(*f->plugin, f->name);
            ids.proper[LowerKey(f->name)] = FinListedName(e.dataDir_, f->name);
            scans.push_back(f->scan);
        }
        ids.proper[LowerKey(doc.name())] = doc.name();
        Bytes selfBytes;
        {
            std::string err;
            if (!doc.Serialize(&selfBytes, WriteOptions(), &err)) return Fail("internal", "the plugin does not serialize: " + err);
        }
        std::string err;
        std::unique_ptr<Plugin> self = Plugin::FromMemory(selfBytes.data(), selfBytes.size(), doc.name(), cat, &err);
        if (!self) return Fail("internal", "the plugin does not read back: " + err);
        std::shared_ptr<FileScan> selfScan = ScanFile(*self, doc.name());
        scans.push_back(selfScan);
        for (const std::string& m : e.masters_) {
            const std::string low = LowerKey(m);
            if (!ids.proper.count(low)) ids.proper[low] = m;
        }
        View view = BuildView(scans);
        std::string splitOnlyKey;
        if (!splitOnly.empty()) {
            splitOnlyKey = NormalKey(splitOnly);
            if (splitOnlyKey.empty()) return Fail("bad_op", "form: expected Owner.esm:XXXXXX, got " + splitOnly);
            auto nv = view.navs.find(splitOnlyKey);
            if (nv == view.navs.end() || view.Nav(nv->second).deleted || !view.Nav(nv->second).hasNvnm)
                return Fail("not_found", splitOnly + " is not a navmesh of this load order (the masters, the plugins before " + doc.name() + ", and " + doc.name() + ")");
            cellKey = view.Nav(nv->second).cellKey;
            cellText = cellKey;
        }

        auto cellIt = view.cells.find(cellKey);
        if (cellIt == view.cells.end() || view.Cell(cellIt->second).deleted)
            return Fail("not_found", cellText + " is not a cell of this load order (the masters, the plugins before " + doc.name() + ", and " + doc.name() + ")");
        const ScanCell& cellRec = view.Cell(cellIt->second);
        const bool exterior = !cellRec.worldKey.empty();
        if (exterior && (!cellRec.hasGrid || cellRec.persistent)) return Fail("bad_op", cellText + " is a persistent cell (no grid position): it has no navmeshes to finalize");

        // --- the world -----------------------------------------------------------------------------------------------
        World world;
        std::set<std::string> loadedNavs;
        auto handleOfIn = [&](const Plugin* pl) {
            return [&ids, pl](uint32_t st) -> Handle { return st ? ids.Of(pl->FormKey(st)) : 0; };
        };
        // navKey is taken by value: a caller may hand it an element of ids.text, and parsing the navmesh names forms (ids.Of), which can reallocate that vector
        // under a reference (an intermittent bad allocation, with a heap that reuses the freed block).
        auto loadNav = [&](const std::string navKey, std::string* why) -> bool {
            if (loadedNavs.count(navKey)) return true;
            const View::NavW& w = view.navs.at(navKey);
            const ScanNav& sn = view.Nav(w);
            const Plugin* pl = w.file->plugin;
            const Record* rec = pl->Find(sn.stored);
            std::vector<Plugin::RawSub> subs;
            if (!rec || !pl->RawSubrecords(*rec, &subs)) {
                *why = "the record cannot be read";
                return false;
            }
            for (const auto& s : subs) {
                if (s.sig != "NVNM") continue;
                Nav nav;
                if (!ParseNvnm(s.bytes.data(), s.bytes.size(), handleOfIn(pl), &nav, why)) return false;
                world.navs[ids.Of(navKey)] = std::move(nav);
                loadedNavs.insert(navKey);
                return true;
            }
            *why = "no NVNM";
            return false;
        };
        // A cell and its navmeshes (live ones with a readable NVNM, in array order).
        auto addCell = [&](const std::string& ckey, bool must) -> Handle {
            auto it = view.cells.find(ckey);
            if (it == view.cells.end()) return 0;
            const ScanCell& sc = view.Cell(it->second);
            CellInfo ci;
            ci.id = ids.Of(ckey);
            ci.exterior = !sc.worldKey.empty();
            ci.world = ids.Of(sc.worldKey);
            ci.gx = sc.gx, ci.gy = sc.gy;
            auto nl = view.navsOfCell.find(ckey);
            if (nl != view.navsOfCell.end()) {
                for (const std::string& nk : nl->second) {
                    std::string why;
                    if (!loadNav(nk, &why)) {
                        if (must) {
                            Fail("not_decodable", ids.Proper(ids.Of(nk)) + ": the NVNM does not read (" + why + "): nothing was done");
                            return ~0u;
                        }
                        Warn(ids.Proper(ids.Of(nk)) + ": the NVNM does not read (" + why + "): it is left out");
                        continue;
                    }
                    ci.navs.push_back(ids.Of(nk));
                }
            }
            world.cells[ci.id] = ci;
            return ci.id;
        };
        const Handle cellH = addCell(cellKey, true);
        if (cellH == ~0u) return false;
        if (exterior) {
            const int dx[4] = {1, -1, 0, 0}, dy[4] = {0, 0, 1, -1};
            for (int s = 0; s < 4; ++s) {
                auto g = view.grid.find(std::make_tuple(cellRec.worldKey, cellRec.gx + dx[s], cellRec.gy + dy[s]));
                if (g == view.grid.end()) continue;
                if (addCell(g->second, false) == ~0u) return false;
            }
        }
        const CellInfo& cellInfo = world.cells.at(cellH);
        if (cellInfo.navs.empty()) {
            res.report = "{\"cell\":\"" + ids.Proper(cellH) + "\",\"navmeshes\":0,\"note\":\"the cell has no navmeshes: nothing to finalize\"}";
            Warn(ids.Proper(cellH) + " has no navmeshes: nothing was done");
            return true;
        }
        // Navmeshes that hold a portal into the cell's navmeshes by their info entries but are not in the cells above.
        auto baselineOf = [&](const std::string navKey, Nvmi* out) -> bool {
            auto it = view.nvmi.find(navKey);
            if (it == view.nvmi.end()) return false;
            const Plugin* pl = it->second.file->plugin;
            std::string why;
            return ParseNvmi(it->second.file->naviSubs[it->second.sub].bytes.data(), it->second.file->naviSubs[it->second.sub].bytes.size(), handleOfIn(pl), out, &why);
        };
        {
            // The navmeshes the info entries of the cell's navmeshes and of its neighbours' name: they may hold a portal into them (or
            // into a neighbour's triangle a split moves).
            std::vector<Handle> from;
            for (const auto& kv : world.cells)
                for (Handle h : kv.second.navs) from.push_back(h);
            for (Handle h : from) {
                Nvmi b;
                if (!baselineOf(ids.text[h], &b)) continue;
                for (const auto* list : {&b.edge, &b.prefEdge}) {
                    for (Handle t : *list) {
                        if (world.navs.count(t)) continue;
                        auto vn = view.navs.find(ids.text[t]);
                        if (vn == view.navs.end()) {
                            Warn(ids.Proper(h) + "'s info entry names " + ids.Proper(t) + ", which no plugin read has: it was not searched for portals");
                            continue;
                        }
                        if (view.Nav(vn->second).deleted || !view.Nav(vn->second).hasNvnm) continue;
                        std::string why;
                        if (loadNav(ids.text[t], &why)) world.extraHolders.push_back(t);
                    }
                }
            }
        }
        // A portal to a navmesh no plugin read has stays as it is (it cannot be made again); the markers of the doors the door links name.
        {
            std::set<std::string> said;
            for (const auto& kv : world.navs) {
                for (const ELink& l : kv.second.links) {
                    if (l.type != 0 || !l.nav || view.navs.count(ids.text[l.nav])) continue;
                    world.unread.insert(l.nav);
                    if (said.insert(ids.text[kv.first] + ">" + ids.text[l.nav]).second)
                        Warn(ids.Proper(kv.first) + " holds a portal to " + ids.Proper(l.nav) + ", which no plugin read has: the portal is kept as it is (read the plugin that has it: --load-order)");
                }
                for (const DLink& d : kv.second.doors) {
                    auto dk = view.doors.find(ids.text[d.door]);
                    if (dk == view.doors.end()) continue;
                    auto pk = view.doors.find(view.Door(dk->second).partnerKey);
                    if (pk != view.doors.end()) world.markers[d.door] = view.Door(pk->second).pos;
                }
            }
        }
        // The doors whose marker lies in the cell (the marker is the partner's XTEL position).
        for (const auto& [dk, dw] : view.doors) {
            const ScanDoor& d = view.Door(dw);
            auto pit = view.doors.find(d.partnerKey);
            if (d.partnerKey.empty() || pit == view.doors.end()) continue;
            const V3 marker = view.Door(pit->second).pos;
            bool in = false;
            auto dc = view.cells.find(d.cellKey);
            if (dc == view.cells.end()) continue;
            if (exterior) {
                const ScanCell& c = view.Cell(dc->second);
                in = c.worldKey == cellRec.worldKey && static_cast<int32_t>(std::floor(marker.x / 4096.0f)) == cellRec.gx && static_cast<int32_t>(std::floor(marker.y / 4096.0f)) == cellRec.gy;
            } else {
                in = d.cellKey == cellKey;
            }
            if (!in) continue;
            DoorInfo di;
            di.id = ids.Of(dk);
            di.cell = ids.Of(d.cellKey);
            di.hasMarker = true;
            di.marker = marker;
            di.hasXndp = d.hasXndp;
            di.xndpNav = ids.Of(d.xndpKey);
            di.xndpTri = d.xndpTri;
            di.order = static_cast<uint32_t>(dw.firstFile) << 24 | (dw.firstOrder & 0xFFFFFF);
            world.doors[di.id] = di;
            if (!world.cells.count(di.cell)) {
                const ScanCell& c = view.Cell(dc->second);
                CellInfo ci;
                ci.id = di.cell;
                ci.exterior = !c.worldKey.empty();
                ci.world = ids.Of(c.worldKey);
                ci.gx = c.gx, ci.gy = c.gy;
                world.cells[ci.id] = ci;
            }
        }

        // --- run -----------------------------------------------------------------------------------------------------
        Options fo;
        fo.split = splitMode == "no" ? 0 : splitMode == "yes" ? 1 : 2;
        fo.safeGrid = gridMode == "safe";
        fo.clockwise = cwMode == "rewind" ? 1 : 0;
        fo.emptyNavs = emptyMode == "keep" ? 0 : emptyMode == "delete" ? 1 : 2;
        // The navmeshes an empty-navmesh delete may touch: the ones this plugin holds (the Creation Kit saves the plugin it works on). An override of a master's
        // navmesh becomes a deleted record; one the plugin made is not saved at all. A new one in a neighbour cell is only dropped when delete is asked for.
        for (const auto& kv : world.navs) {
            auto vn = view.navs.find(ids.text[kv.first]);
            if (vn == view.navs.end() || vn->second.file != selfScan.get()) continue;
            const bool own = LowerKey(ids.Owner(kv.first)) == LowerKey(doc.name());
            const bool inCell = std::find(cellInfo.navs.begin(), cellInfo.navs.end(), kv.first) != cellInfo.navs.end();
            if (!own || inCell || fo.emptyNavs == 1) world.deletable.insert(kv.first);
        }
        Outcome out;
        if (splitOnlyKey.empty()) {
            out = FinalizeCell(world, cellH, fo);
        } else {
            // Only the split: no strip, no portals, no grids. The cell's navmeshes are in play; the one named is looked at.
            const Handle target = ids.Of(splitOnlyKey);
            if (std::find(cellInfo.navs.begin(), cellInfo.navs.end(), target) == cellInfo.navs.end()) return Fail("not_found", splitOnly + " is not one of the live navmeshes of its cell");
            for (Handle h : cellInfo.navs) out.cellNavs.insert(h);
            PartsReport pr;
            if (MakePartsReport(target, world.navs.at(target), &pr)) out.parts.push_back(std::move(pr));
        }
        {
            std::set<Handle> said;
            for (Handle h : out.emptyElsewhere) {
                if (!said.insert(h).second || fo.emptyNavs == 0) continue;
                if (LowerKey(ids.Owner(h)) == LowerKey(doc.name())) {
                    Warn(ids.Proper(h) + " has no triangles and is new in " + doc.name() + " (in a neighbour cell): it is left as it is; empty-navmeshes delete would drop it (the Creation Kit does not save an empty new navmesh)");
                } else {
                    auto vn = view.navs.find(ids.text[h]);
                    Warn(ids.Proper(h) + " has no triangles and is held by " + (vn != view.navs.end() ? vn->second.file->name : std::string("another plugin")) + ", not by " + doc.name() + ": it is left alone (the Creation Kit saves only the plugin it works on), and its links stay");
                }
            }
        }
        const std::set<Handle> gone = fo.emptyNavs != 0 ? std::set<Handle>(out.emptied.begin(), out.emptied.end()) : std::set<Handle>();
        if (!gone.empty() && fo.emptyNavs == 2 && !confirmed_.count("empty_navmesh")) {
            std::string list;
            for (Handle h : out.emptied) list += (list.empty() ? "" : ", ") + ids.Proper(h) + (LowerKey(ids.Owner(h)) == LowerKey(doc.name()) ? " (new in " + doc.name() + ": not saved at all)" : " (an override in " + doc.name() + ": saved as a deleted record)");
            Fail("empty_navmesh", std::to_string(out.emptied.size()) + " navmesh(es) have no triangles: " + list +
                                      ". The Creation Kit saves such a navmesh as a deleted record and removes every navmesh link to it (confirm empty_navmesh, or empty-navmeshes delete, to do the same; "
                                      "empty-navmeshes keep leaves them). Nothing was written");
            res.confirm = "empty_navmesh";
            return false;
        }

        auto navName = [&](Handle h) { return ids.Proper(h); };
        for (Handle h : out.cellNavs)
            for (const std::string& pr : IndexProblems(world.navs.at(h))) Warn(navName(h) + ": " + pr + " (out of range: the geometry is broken)");
        auto vtext = [](const V3& v) {
            char b[96];
            snprintf(b, sizeof(b), "(%g, %g, %g)", v.x, v.y, v.z);
            return std::string(b);
        };
        if (!out.splits.empty() && fo.split == 2 && !confirmed_.count("split_tjunction")) {
            std::string list;
            size_t shown = 0;
            for (const SplitPoint& sp : out.splits) {
                if (++shown > 8) break;
                list += (list.empty() ? "" : "; ") + std::string(1, sp.side) + " border, " + navName(sp.nav) + " triangle " + std::to_string(sp.tri) + " edge " + std::to_string(sp.edge) + " from " + vtext(sp.a) + " to " + vtext(sp.b) +
                        ": at";
                for (const V3& p : sp.points) list += " " + vtext(p);
            }
            Fail("split_tjunction", std::to_string(out.splits.size()) + " edge(s) of " + ids.Proper(cellH) + " would be split where a neighbour's vertex lies along them (T-junctions): " + list +
                                        (out.splits.size() > 8 ? "; ..." : "") + " (confirm split_tjunction, or split-tjunctions yes, to split them; split-tjunctions no leaves them: those edges then get no portal). Nothing was written");
            res.confirm = "split_tjunction";
            return false;
        }
        for (const SplitPoint& sp : out.splits) Warn(std::string(1, sp.side) + " border: " + navName(sp.nav) + " triangle " + std::to_string(sp.tri) + " edge " + std::to_string(sp.edge) + " " + (fo.split == 0 ? "has" : "split at") + " " +
                                                      std::to_string(sp.points.size()) + " point(s) where a neighbour's vertex lies along it" + (fo.split == 0 ? " (not split: split-tjunctions no)" : ""));

        // --- splitting the disconnected parts ---------------------------------------------------------------------------
        // What the Creation Kit does when it saves a navmesh with several disconnected parts, behind split-disconnected-parts (and as the op
        // of that name): the part that holds triangle 0 stays, every other part becomes a new navmesh of the same cell (the order of its lowest
        // triangle), the neighbours' portals into the triangles that moved are removed, the door links move with their triangles. Only a navmesh
        // whose every edge is consistent (the gate: PartsReport::gate) is split. The new navmeshes are made at write time; here the outcome is
        // changed so the rest of the run (info entries, doors, the report) sees them.
        struct SplitDone {
            Handle nav = 0;
            PartsReport report;
            std::vector<navprims::SplitPart> parts;
            std::vector<Handle> newNavs;
            std::vector<uint32_t> newIds;  // object ids (24 bits)
            struct PortalsOut {
                Handle nav = 0;
                size_t removed = 0, renumbered = 0;
            };
            std::vector<PortalsOut> portalsRemoved;  // in navmeshes the plugin holds (or writes: split-neighbours write)
            std::vector<PortalsOut> portalsLeft;     // stale portals left in navmeshes the plugin does not hold (split-neighbours keep)
            std::vector<DoorWanted> doorsMoved;
            std::vector<std::string> doorsStale;     // doors whose link stays in the navmesh that stays and whose XNDP names another place (not touched by the op split-disconnected-parts)
            Handle cell = 0;
        };
        std::vector<SplitDone> splitDone;
        std::vector<std::string> splitBlocked;
        std::set<Handle> splitNew;
        const bool splitWanted = splitParts != "no" || !splitOnlyKey.empty();
        if (splitWanted && !out.parts.empty()) {
            std::vector<size_t> cand;
            for (size_t i = 0; i < out.parts.size(); ++i) {
                if (out.parts[i].gate.wouldSplit) {
                    cand.push_back(i);
                    continue;
                }
                std::string why;
                for (const SplitBlocker& b : out.parts[i].gate.first) {
                    if (why.size() > 160) break;
                    why += (why.empty() ? "" : "; ") + std::string(b.kind) + " at triangle " + std::to_string(b.tri) + " edge " + std::to_string(b.edge);
                }
                splitBlocked.push_back(navName(out.parts[i].nav) + " (" + why + ")");
            }
            if (cand.empty() && !splitOnlyKey.empty())
                return Fail("split_blocked", splitOnly + " has " + std::to_string(out.parts[0].pieces.size()) + " disconnected parts, and the Creation Kit splits a navmesh only when every edge of it is consistent: " + splitBlocked[0] +
                                                 ". Repair those edges (see the blocking edges of the report of finalize-navmesh) and split again. Nothing was written");
            if (!cand.empty() && splitParts == "ask" && splitOnlyKey.empty() && !plan && !confirmed_.count("split_disconnected_parts")) {
                std::string list;
                for (size_t i : cand) list += (list.empty() ? "" : ", ") + navName(out.parts[i].nav) + " (" + std::to_string(out.parts[i].pieces.size()) + " parts)";
                Fail("split_disconnected_parts", std::to_string(cand.size()) + " navmesh(es) of " + ids.Proper(cellH) + " have more than one disconnected part and the Creation Kit would split them into new navmeshes when it saves: " + list +
                                                    ". The part with triangle 0 stays, every other part becomes a new navmesh of the same cell; the neighbours' portals into the moved triangles are removed (confirm split_disconnected_parts, or split-disconnected-parts yes, to do the same; "
                                                    "split-disconnected-parts no leaves them as they are). Nothing was written");
                res.confirm = "split_disconnected_parts";
                return false;
            }
            size_t newTotal = 0;
            for (size_t i : cand) newTotal += out.parts[i].pieces.size() - 1;
            std::vector<uint32_t> newIds;
            for (size_t k = 0; k < newTotal; ++k) {
                Value q = Value::Map();
                // The jump of 0x5100 is made once for the plugin in this run: a second split (another op, another finalize) goes on from where the first stopped.
                if (splitIdMode == "ck" && k == 0 && !e.splitCkJumped_) q.Set("objectId", Value::Int((NextObjectId() & 0xFFFFFF) + 0x5100));
                else if (k > 0) q.Set("objectId", Value::Int(newIds.back() + 1));
                uint32_t id = 0;
                std::optional<uint32_t> nn;
                if (!AllocateId(q, &id, &nn)) return false;
                newIds.push_back(id);
            }
            if (splitIdMode == "ck" && newTotal > 0 && !plan) e.splitCkJumped_ = true;
            size_t nextId = 0;
            // Which cell a navmesh is in (the cells in play).
            auto cellOf = [&](Handle h) -> Handle {
                for (const auto& kv : world.cells)
                    if (std::find(kv.second.navs.begin(), kv.second.navs.end(), h) != kv.second.navs.end()) return kv.first;
                return 0;
            };
            for (size_t i : cand) {
                SplitDone sd;
                sd.nav = out.parts[i].nav;
                sd.report = out.parts[i];
                const Nav& src = out.navs.count(sd.nav) ? out.navs.at(sd.nav) : world.navs.at(sd.nav);
                std::string why;
                if (!navprims::SplitParts(src, sd.report, &sd.parts, &why)) return Fail("internal", navName(sd.nav) + ": " + why);
                sd.cell = cellOf(sd.nav);
                if (!sd.cell) return Fail("internal", navName(sd.nav) + " is in no cell in play");
                for (size_t k = 1; k < sd.parts.size(); ++k) {
                    const uint32_t id = newIds[nextId++];
                    sd.newIds.push_back(id);
                    sd.newNavs.push_back(ids.Of(FormKey(SelfIndex() << 24 | id)));
                }
                splitDone.push_back(std::move(sd));
            }
            for (SplitDone& sd : splitDone) {
                const Handle h = sd.nav;
                out.navs[h] = sd.parts[0].nav;
                out.changed.insert(h);
                out.infoRebuild.insert(h);
                for (size_t k = 1; k < sd.parts.size(); ++k) {
                    const Handle nh = sd.newNavs[k - 1];
                    out.navs[nh] = sd.parts[k].nav;
                    out.changed.insert(nh);
                    out.infoRebuild.insert(nh);
                    if (out.cellNavs.count(h)) out.cellNavs.insert(nh);
                    world.navs[nh] = Nav();
                    world.cells.at(sd.cell).navs.push_back(nh);
                    splitNew.insert(nh);
                    // The scan of this plugin and the view learn the new navmesh (its cell is the original's).
                    ScanNav sn;
                    sn.key = ids.text[nh];
                    sn.cellKey = view.Nav(view.navs.at(ids.text[h])).cellKey;
                    sn.hasNvnm = true;
                    sn.stored = SelfIndex() << 24 | sd.newIds[k - 1];
                    sn.order = static_cast<uint32_t>(selfScan->navs.size());
                    selfScan->navs.push_back(sn);
                    View::NavW w;
                    w.file = selfScan.get();
                    w.idx = selfScan->navs.size() - 1;
                    w.firstFile = scans.size() - 1;
                    w.firstOrder = sn.order;
                    view.navs[sn.key] = w;
                    view.navsOfCell[sn.cellKey].push_back(sn.key);
                }
            }
            // Every split is in out.navs before any neighbour is fixed: the fixes of the navmeshes split in this run are cumulative (a navmesh that is itself
            // split, or one of its new parts, keeps the portals removed for the splits of the others).
            for (SplitDone& sd : splitDone) {
                const Handle h = sd.nav;
                // Neighbours' portals into the triangles that moved, and into the ones that stay under another index, are removed (none is retargeted: the
                // Creation Kit removes them, and the triangles' own links the other way stay one-way). A navmesh the plugin does not hold is left as it is
                // with split-neighbours keep (the plain save of the Creation Kit does not write it): the stale portals are reported.
                std::vector<Handle> others;
                for (const auto& kv : world.navs)
                    if (kv.first != h && std::find(sd.newNavs.begin(), sd.newNavs.end(), kv.first) == sd.newNavs.end()) others.push_back(kv.first);
                for (Handle o : others) {
                    auto vo = view.navs.find(ids.text[o]);
                    bool held = (vo != view.navs.end() && vo->second.file == selfScan.get()) || splitNew.count(o) > 0;
                    for (const SplitDone& other : splitDone) held = held || other.nav == o;  // written anyway: split in this run
                    Nav cur = out.navs.count(o) ? out.navs.at(o) : world.navs.at(o);
                    const navprims::PortalFix fx = navprims::FixPortalsAfterSplit(&cur, h, sd.parts[0].triMap);
                    if (!fx.removed) continue;
                    if (!held && splitNeighbours == "keep") {
                        sd.portalsLeft.push_back({o, fx.removed, fx.renumbered});
                        continue;
                    }
                    out.navs[o] = std::move(cur);
                    out.changed.insert(o);
                    out.infoRebuild.insert(o);
                    sd.portalsRemoved.push_back({o, fx.removed, fx.renumbered});
                }
                // The doors whose link moved name the new place in their XNDP. The ones whose link stays in the navmesh that stays: finalize-navmesh writes them
                // (it makes every XNDP match); the op split-disconnected-parts leaves them as they are, as the Creation Kit does, and says which are stale.
                for (size_t k = 0; k < sd.parts.size(); ++k) {
                    const Handle at = k == 0 ? h : sd.newNavs[k - 1];
                    for (const DLink& d : sd.parts[k].nav.doors) {
                        if (!d.door) continue;
                        DoorWanted dw;
                        dw.door = d.door, dw.has = true, dw.nav = at, dw.tri = d.tri, dw.zeroPad = k == 0;
                        if (k == 0 && !splitOnlyKey.empty()) {
                            auto vr = view.refs.find(ids.text[d.door]);
                            if (vr != view.refs.end()) {
                                const ScanDoor& base = view.Door(vr->second);
                                if (base.hasXndp && ids.Of(base.xndpKey) == at && base.xndpTri == d.tri) {
                                    // Names the place already: the Creation Kit writes the door again, its unused bytes zeroed.
                                    dw.zeroPad = true;
                                    bool done = false;
                                    for (DoorWanted& x : out.doors)
                                        if (x.door == d.door) x = dw, done = true;
                                    if (!done) out.doors.push_back(dw);
                                } else
                                    sd.doorsStale.push_back(navName(d.door) + ": XNDP " + (base.hasXndp ? navName(ids.Of(base.xndpKey)) + " triangle " + std::to_string(base.xndpTri) : std::string("none")) + ", its link is at " + navName(at) + " triangle " + std::to_string(d.tri));
                            }
                            continue;
                        }
                        bool done = false;
                        for (DoorWanted& x : out.doors)
                            if (x.door == d.door) x = dw, done = true;
                        if (!done) out.doors.push_back(dw);
                        if (k > 0) sd.doorsMoved.push_back(dw);
                    }
                }
            }
            {
                size_t stale = 0;
                std::set<Handle> navsStale;
                for (const SplitDone& sd : splitDone)
                    for (const auto& r : sd.portalsLeft) stale += r.removed, navsStale.insert(r.nav);
                if (stale) Warn(std::to_string(stale) + " portal(s) of " + std::to_string(navsStale.size()) + " navmesh(es) that " + doc.name() + " does not hold point at triangles that moved or have another index now: left as they are, as a plain save of the Creation Kit leaves them (split-neighbours write overrides those navmeshes and removes the portals; see neighbours_stale_portals_left)");
                size_t sdoors = 0;
                for (const SplitDone& sd : splitDone) sdoors += sd.doorsStale.size();
                if (sdoors) Warn(std::to_string(sdoors) + " door(s) whose link stays in the navmesh that stays have an XNDP that names another place: left as they are, as the Creation Kit does (finalize-navmesh makes them match; see doors_xndp_left)");
            }
        }
        if (!splitOnlyKey.empty() && out.parts.empty()) {
            res.report = "{\"navmesh\":" + JsonText(splitOnly) + ",\"disconnected_parts\":1,\"note\":\"the navmesh has one disconnected part: nothing to split\"}";
            Warn(splitOnly + " has one disconnected part: nothing was done");
            return true;
        }

        // --- what to write -------------------------------------------------------------------------------------------
        NviContext nctx;
        nctx.hasInfo = [&](Handle h) {
            auto it = view.navs.find(ids.text[h]);
            if (it == view.navs.end()) return false;
            const ScanNav& sn = view.Nav(it->second);
            return !sn.deleted && sn.hasNvnm && sn.cellKey != "skyrim.esm:000025";
        };
        auto finalNav = [&](Handle h) -> const Nav& {
            auto it = out.navs.find(h);
            return it != out.navs.end() ? it->second : world.navs.at(h);
        };
        // Whether this plugin's copy of a navmesh has an NVNM other than the copy right before it in the load order (an own navmesh has none before it: it differs).
        // Only then is the entry the masters have for it stale; a copy with the same navmesh keeps its entry and is not rewritten.
        // The nearest earlier copy decides: one that is deleted or has no NVNM counts as different (the entry is made again). The two are
        // compared as parsed navmeshes with their links resolved to forms, because stored bytes name forms by each file's own master list.
        auto navOf = [&](const FileScan& f, const std::string& key, Nav* out, bool* present) {
            *present = false;
            for (const ScanNav& sn : f.navs) {
                if (sn.key != key) continue;
                *present = true;
                if (sn.deleted) return false;
                const Record* rec = f.plugin->Find(sn.stored);
                std::vector<Plugin::RawSub> subs;
                if (!rec || !f.plugin->RawSubrecords(*rec, &subs)) return false;
                for (const auto& sub : subs) {
                    if (sub.sig != "NVNM") continue;
                    std::string why;
                    return ParseNvnm(sub.bytes.data(), sub.bytes.size(), handleOfIn(f.plugin), out, &why);
                }
                return false;
            }
            return false;
        };
        auto ownNvnmDiffers = [&](const std::string key) {
            Nav mine, before;
            bool present = false;
            if (!navOf(*selfScan, key, &mine, &present)) return true;
            for (size_t i = scans.size(); i-- > 0;) {
                if (scans[i].get() == selfScan.get()) continue;
                bool had = false;
                const bool ok = navOf(*scans[i], key, &before, &had);
                if (!had) continue;  // this plugin does not hold the navmesh: look at the one before
                return !ok || !SameIgnoringTableOrder(before, mine);
            }
            return true;
        };
        // The info entries to write: those of the cell's navmeshes and of the changed ones, then the entries whose bounds change.
        struct NviWrite {
            Handle nav;
            Nvmi entry;
            bool isNew;
            std::vector<std::string> differs;  // what differs from the entry the load order has
        };
        std::vector<NviWrite> naviWrites;
        std::set<Handle> naviSeen;
        std::vector<std::string> boundsCells;
        std::vector<Handle> boundsNotRecomputed;
        {
            std::set<Handle> s8(out.infoRebuild.begin(), out.infoRebuild.end());
            std::set<Handle> cellsForBounds = {cellH};
            if (exterior) {
                const int dx[4] = {1, -1, 0, 0}, dy[4] = {0, 0, 1, -1};
                for (int s = 0; s < 4; ++s) {
                    const Handle nc = world.CellAt(cellInfo.world, cellInfo.gx + dx[s], cellInfo.gy + dy[s]);
                    if (nc && !world.cells.at(nc).navs.empty()) cellsForBounds.insert(nc);
                }
            }
            // Bounds per cell.
            std::map<Handle, BoundsResult> bounds;
            std::set<Handle> overlapKept;
            // Island data after a drop (finIslandKeys_): where the cell's navmeshes overlap, the navmeshes the caller names (their stored
            // island is stale) get the box of their triangle vertices only; the simplified outline is not reproduced.
            std::map<Handle, Bytes> boxOnly;
            for (Handle ch : cellsForBounds) {
                const CellInfo& ci = world.cells.at(ch);
                std::vector<const Nav*> ns;
                std::vector<Handle> live;
                for (Handle h : ci.navs)
                    if (!gone.count(h)) live.push_back(h), ns.push_back(&finalNav(h));
                const std::vector<BoundsResult> br = ComputeBounds(ns);
                boundsCells.push_back(ids.Proper(ch));
                for (size_t i = 0; i < live.size(); ++i) bounds[live[i]] = br[i];
                if (finIslandKeys_.empty()) continue;
                for (size_t i = 0; i < live.size(); ++i) {
                    if (br[i].kind != BoundsResult::Overlap || !finIslandKeys_.count(ids.text[live[i]])) continue;
                    V3 lo, hi;
                    if (navops::TriangleBox(*ns[i], &lo, &hi)) boxOnly[live[i]] = BoxIsland(lo, hi);
                }
            }
            auto entryFor = [&](Handle h, bool inSet, Nvmi* result, bool* hadBase) {
                Nvmi base;
                const bool have = baselineOf(ids.text[h], &base);
                *hadBase = have;
                Nvmi e2;
                // A navmesh this plugin already holds may differ from the load order's earlier copy (its links, its shape): the entry the
                // masters have for it is then stale, and it is made again.
                auto vn = view.navs.find(ids.text[h]);
                const bool ownCopy = vn != view.navs.end() && vn->second.file == selfScan.get() && ownNvnmDiffers(ids.text[h]);
                if (inSet || !have || ownCopy) e2 = BuildNvmi(h, finalNav(h), have ? base.flags : 0, have ? base.pct : 0.0f, nctx);
                else e2 = base;
                // Where it lives: from its cell.
                {
                    const ScanNav& sn = view.Nav(view.navs.at(ids.text[h]));
                    auto cc = view.cells.find(sn.cellKey);
                    if (cc != view.cells.end()) {
                        const ScanCell& c = view.Cell(cc->second);
                        if (!c.worldKey.empty() && c.hasGrid) {
                            e2.world = ids.Of(c.worldKey);
                            e2.cell = 0;
                            e2.gx = static_cast<int16_t>(c.gx), e2.gy = static_cast<int16_t>(c.gy);
                        } else if (c.worldKey.empty()) {
                            e2.world = 0;
                            e2.cell = ids.Of(sn.cellKey);
                        } else if (have) {
                            e2.world = base.world, e2.cell = base.cell, e2.gx = base.gx, e2.gy = base.gy;  // a cell with no grid: the key it had
                        }
                    } else if (have) {
                        e2.world = base.world, e2.cell = base.cell, e2.gx = base.gx, e2.gy = base.gy;
                    }
                }
                // Bounds.
                auto b = bounds.find(h);
                if (b != bounds.end()) {
                    const BoundsResult& r = b->second;
                    if (r.kind == BoundsResult::Box) {
                        e2.hasIsland = true;
                        e2.island = BoxIsland(r.lo, r.hi);
                        e2.flags |= 0x20u;
                    } else if (r.kind == BoundsResult::None) {
                        e2.hasIsland = false;
                        e2.island.clear();
                        e2.flags &= ~0x20u;
                    } else if (boxOnly.count(h)) {
                        e2.hasIsland = true;
                        e2.island = boxOnly.at(h);
                        e2.flags |= 0x20u;
                    } else if (have) {
                        // The navmeshes of the cell overlap: the outline is not computed. What the info held stays
                        // when the cell's geometry did not change.
                        e2.hasIsland = base.hasIsland;
                        e2.island = base.island;
                        e2.flags = (e2.flags & ~0x20u) | (base.flags & 0x20u);
                        overlapKept.insert(h);
                    } else {
                        e2.hasIsland = false;
                        e2.island.clear();
                        e2.flags &= ~0x20u;
                        overlapKept.insert(h);
                    }
                } else if (have) {
                    e2.hasIsland = base.hasIsland;
                    e2.island = base.island;
                    e2.flags = (e2.flags & ~0x20u) | (base.flags & 0x20u);
                }
                *result = e2;
                return have && base == e2;
            };
            std::vector<Handle> order;
            for (Handle ch : cellsForBounds)
                if (splitOnlyKey.empty())
                    for (Handle h : world.cells.at(ch).navs) order.push_back(h);
            for (Handle h : s8)
                if (std::find(order.begin(), order.end(), h) == order.end()) order.push_back(h);
            for (Handle h : order) {
                if (gone.count(h) || !naviSeen.insert(h).second) continue;
                if (ids.text[h].empty() || view.navs.find(ids.text[h]) == view.navs.end()) continue;
                const ScanNav& sn = view.Nav(view.navs.at(ids.text[h]));
                if (sn.cellKey == "skyrim.esm:000025") continue;
                Nvmi entry;
                bool had = false;
                const bool same = entryFor(h, s8.count(h) != 0, &entry, &had);
                if (!same) {
                    NviWrite nw{h, entry, !had, {}};
                    if (had) {
                        Nvmi base;
                        baselineOf(ids.text[h], &base);
                        if (std::memcmp(base.approx, entry.approx, sizeof(base.approx)) != 0) nw.differs.push_back("position");
                        if (std::memcmp(&base.pct, &entry.pct, 4) != 0) nw.differs.push_back("preferred_pct");
                        if (base.flags != entry.flags) nw.differs.push_back("flags");
                        if (base.edge != entry.edge) nw.differs.push_back("edge_links");
                        if (base.prefEdge != entry.prefEdge) nw.differs.push_back("pref_edge_links");
                        if (base.doors != entry.doors) nw.differs.push_back("door_links");
                        if (base.hasIsland != entry.hasIsland || base.island != entry.island) nw.differs.push_back("island");
                        if (base.crc != entry.crc || base.world != entry.world || base.cell != entry.cell || base.gx != entry.gx || base.gy != entry.gy) nw.differs.push_back("cell_key");
                    }
                    naviWrites.push_back(std::move(nw));
                }
            }
            // The navmeshes of a cell that overlap: their island outline is not computed here. When the cell holds a navmesh with no info entry, or one whose geometry
            // changed, every entry of the cell is out of date: each is named, in a warning and in navi.bounds_not_recomputed.
            for (Handle ch : cellsForBounds) {
                const CellInfo& ci = world.cells.at(ch);
                bool overlap = false;
                for (Handle h : ci.navs) {
                    auto bi = bounds.find(h);
                    overlap = overlap || (bi != bounds.end() && bi->second.kind == BoundsResult::Overlap);
                }
                if (!overlap) continue;
                std::string why;
                for (Handle h : ci.navs) {
                    Nvmi probe;
                    auto fn = out.navs.find(h);
                    const Nav& was = world.navs.at(h);
                    const bool geometry = fn != out.navs.end() && (fn->second.verts.size() != was.verts.size() || fn->second.tris.size() != was.tris.size() ||
                                                                   (was.verts.size() && std::memcmp(fn->second.verts.data(), was.verts.data(), was.verts.size() * sizeof(V3)) != 0));
                    if (!baselineOf(ids.text[h], &probe)) why = ids.Proper(h) + " has no info entry";
                    else if (geometry) why = ids.Proper(h) + "'s geometry changed";
                    if (!why.empty()) break;
                }
                if (why.empty()) continue;
                for (Handle h : ci.navs) {
                    if (boxOnly.count(h)) continue;
                    boundsNotRecomputed.push_back(h);
                    Warn(ids.Proper(h) + ": the navmeshes of " + ids.Proper(ch) + " overlap and the island outline is not computed (" + why +
                         "): its info entry keeps the bounds it had, or has none; the Creation Kit makes them when it saves the cell");
                }
            }
        }

        // Doors: the XNDP each should end with, against what it has.
        struct DoorWrite {
            Handle door;
            DoorWanted want;
            const ScanDoor* base;
        };
        std::vector<DoorWrite> doorWrites;
        for (const DoorWanted& dw : out.doors) {
            auto it = view.refs.find(ids.text[dw.door]);
            if (it == view.refs.end()) {
                Warn("door " + ids.Proper(dw.door) + " is in no plugin read (or is deleted): its XNDP was not written");
                continue;
            }
            const ScanDoor& base = view.Door(it->second);
            const bool same = base.hasXndp == dw.has && (!dw.has || (ids.Of(base.xndpKey) == dw.nav && base.xndpTri == dw.tri));
            if (!same || (dw.zeroPad && base.xndpPadSet)) doorWrites.push_back({dw.door, dw, &base});
        }

        // --- the report ----------------------------------------------------------------------------------------------
        Value rep = Value::Map();
        rep.Set("cell", Value::Str(ids.Proper(cellH)));
        rep.Set("exterior", Value::Bool(exterior));
        rep.Set("grid", Value::Str(gridMode));
        rep.Set("plan", Value::Bool(plan));
        {
            Value navs = Value::List();
            for (Handle h : out.changed) {
                const Nav& was = world.navs.at(h);
                const Nav& now = out.navs.at(h);
                Value m = Value::Map();
                m.Set("form", Value::Str(navName(h)));
                m.Set("in_cell", Value::Bool(out.cellNavs.count(h) != 0));
                const auto lw = FinEdgeLinks(was), ln = FinEdgeLinks(now);
                Value added = Value::List(), removed = Value::List();
                auto linkValue = [&](const std::pair<std::pair<uint32_t, int>, ELink>& kv) {
                    Value l = Value::Map();
                    l.Set("triangle", Value::Int(kv.first.first));
                    l.Set("edge", Value::Int(kv.first.second));
                    l.Set("type", Value::Int(kv.second.type));
                    l.Set("target", Value::Str(navName(kv.second.nav)));
                    l.Set("target_triangle", Value::Int(kv.second.tri));
                    return l;
                };
                for (const auto& kv : ln) {
                    auto o = lw.find(kv.first);
                    if (o == lw.end() || !(o->second == kv.second)) added.Items().push_back(linkValue(kv));
                }
                for (const auto& kv : lw) {
                    auto o = ln.find(kv.first);
                    if (o == ln.end() || !(o->second == kv.second)) removed.Items().push_back(linkValue(kv));
                }
                m.Set("links_added", std::move(added));
                m.Set("links_removed", std::move(removed));
                Value da = Value::List(), dr = Value::List();
                for (const DLink& d : now.doors)
                    if (std::find(was.doors.begin(), was.doors.end(), d) == was.doors.end()) {
                        Value l = Value::Map();
                        l.Set("triangle", Value::Int(d.tri));
                        l.Set("door", Value::Str(navName(d.door)));
                        da.Items().push_back(std::move(l));
                    }
                for (const DLink& d : was.doors)
                    if (std::find(now.doors.begin(), now.doors.end(), d) == now.doors.end()) {
                        Value l = Value::Map();
                        l.Set("triangle", Value::Int(d.tri));
                        l.Set("door", Value::Str(navName(d.door)));
                        dr.Items().push_back(std::move(l));
                    }
                m.Set("door_links_added", std::move(da));
                m.Set("door_links_removed", std::move(dr));
                m.Set("vertices", Value::Str(std::to_string(was.verts.size()) + " -> " + std::to_string(now.verts.size())));
                m.Set("triangles", Value::Str(std::to_string(was.tris.size()) + " -> " + std::to_string(now.tris.size())));
                m.Set("grid_changed", Value::Bool(was.divisor != now.divisor || was.cells != now.cells || std::memcmp(&was.bmin, &now.bmin, sizeof(V3)) != 0 || std::memcmp(&was.bmax, &now.bmax, sizeof(V3)) != 0));
                m.Set("cover_changed", Value::Bool(was.cover != now.cover));
                {
                    // Triangles whose flag word or neighbour slots differ (a stray door flag cleared, a link bit, a split).
                    size_t flagDiff = 0;
                    for (size_t ti = 0; ti < std::min(was.tris.size(), now.tris.size()); ++ti) flagDiff += was.tris[ti].word != now.tris[ti].word;
                    m.Set("flags_changed", Value::Int(static_cast<int64_t>(flagDiff)));
                }
                {
                    // Which parts of the navmesh differ from the input.
                    Value parts = Value::List();
                    auto part = [&](bool differs, const char* name) {
                        if (differs) parts.Items().push_back(Value::Str(name));
                    };
                    bool tv = was.tris.size() != now.tris.size(), tf = false, ts = false;
                    for (size_t ti = 0; ti < std::min(was.tris.size(), now.tris.size()); ++ti) {
                        tv = tv || std::memcmp(was.tris[ti].v, now.tris[ti].v, sizeof(was.tris[ti].v)) != 0;
                        tf = tf || was.tris[ti].word != now.tris[ti].word;
                        for (int k = 0; k < 3; ++k) ts = ts || (!now.tris[ti].Link(k) && was.tris[ti].slot[k] != now.tris[ti].slot[k]);
                    }
                    part(was.verts.size() != now.verts.size() || (was.verts.size() && std::memcmp(was.verts.data(), now.verts.data(), was.verts.size() * sizeof(V3)) != 0), "vertices");
                    part(tv, "triangle_vertices");
                    part(tf, "triangle_flags");
                    part(ts, "triangle_neighbours");
                    part(!(was.links == now.links), "edge_links");
                    part(!(was.doors == now.doors), "door_links");
                    part(was.cover != now.cover, "cover");
                    part(was.divisor != now.divisor || was.cells != now.cells || std::memcmp(&was.bmin, &now.bmin, sizeof(V3)) != 0 || std::memcmp(&was.bmax, &now.bmax, sizeof(V3)) != 0 || was.gsx != now.gsx || was.gsy != now.gsy, "grid");
                    m.Set("differs", std::move(parts));
                }
                navs.Items().push_back(std::move(m));
            }
            rep.Set("navmeshes_changed", std::move(navs));
            Value nav0 = Value::List();
            for (Handle h : out.cellNavs)
                if (!out.changed.count(h)) nav0.Items().push_back(Value::Str(navName(h)));
            rep.Set("navmeshes_unchanged", std::move(nav0));
            Value ds = Value::List();
            for (const DoorWrite& d : doorWrites) {
                Value m = Value::Map();
                m.Set("door", Value::Str(navName(d.door)));
                m.Set("xndp_before", d.base->hasXndp ? Value::Str(ids.Proper(ids.Of(d.base->xndpKey)) + " triangle " + std::to_string(d.base->xndpTri)) : Value::Str("none"));
                m.Set("xndp_after", d.want.has ? Value::Str(navName(d.want.nav) + " triangle " + std::to_string(d.want.tri)) : Value::Str("none"));
                ds.Items().push_back(std::move(m));
            }
            rep.Set("doors_changed", std::move(ds));
            // Every door the run placed (its marker lies in the cell), where it ended: changed or not.
            Value dl = Value::List();
            for (const DoorWanted& dw : out.doors) {
                if (!dw.has) continue;
                Value m = Value::Map();
                m.Set("door", Value::Str(navName(dw.door)));
                m.Set("navmesh", Value::Str(navName(dw.nav)));
                m.Set("triangle", Value::Int(dw.tri));
                dl.Items().push_back(std::move(m));
            }
            rep.Set("doors_linked", std::move(dl));
            Value sp = Value::List();
            for (const SplitPoint& s : out.splits) {
                Value m = Value::Map();
                m.Set("border", Value::Str(std::string(1, s.side)));
                m.Set("navmesh", Value::Str(navName(s.nav)));
                m.Set("triangle", Value::Int(s.tri));
                m.Set("edge", Value::Int(s.edge));
                m.Set("from", FinV3(s.a));
                m.Set("to", FinV3(s.b));
                Value pts = Value::List();
                for (const V3& p : s.points) pts.Items().push_back(FinV3(p));
                m.Set("points", std::move(pts));
                m.Set("done", Value::Bool(fo.split != 0));
                sp.Items().push_back(std::move(m));
            }
            rep.Set("splits", std::move(sp));
            Value isl = Value::List();
            // What the Creation Kit makes of each navmesh with several disconnected parts when it saves (it does so at every save of a plugin that
            // holds the navmesh, finalize or not): the disconnected part with triangle 0 stays; each other disconnected part becomes a new navmesh, in the
            // order of its lowest triangle, with its triangles in the order of a depth-first walk over their neighbour slots and the
            // vertices they use renumbered in order of first use (the navmesh that stays loses the vertices no triangle uses). The new navmeshes' object ids are the plugin's next object id (HEDR) plus 0x5100, then +1 each (0x5100 is the
            // Creation Kit's jump over the base masters it loads: it depends on the loaded masters); the neighbours' portals into the
            // moved triangles are removed, not moved. Nothing of this is done here.
            uint32_t newCount = 0;
            auto idList = [](const std::vector<uint32_t>& v) {
                Value l = Value::List();
                for (uint32_t i : v) l.Items().push_back(Value::Int(i));
                return l;
            };
            for (const PartsReport& ir : out.parts) {
                Value m = Value::Map();
                m.Set("navmesh", Value::Str(navName(ir.nav)));
                m.Set("pieces", Value::Int(static_cast<int64_t>(ir.pieces.size())));
                // The Creation Kit splits only a navmesh whose every edge is consistent; one inconsistent edge and it writes the navmesh back as it is.
                m.Set("ck_would_split", Value::Bool(ir.gate.wouldSplit));
                if (!ir.gate.wouldSplit) {
                    Value bc = Value::Map();
                    bc.Set("open_slot_shared_pair", Value::Int(static_cast<int64_t>(ir.gate.openSlotSharedPair)));
                    bc.Set("slot_without_pair", Value::Int(static_cast<int64_t>(ir.gate.slotWithoutPair)));
                    bc.Set("same_direction", Value::Int(static_cast<int64_t>(ir.gate.sameDirection)));
                    m.Set("blocking_counts", std::move(bc));
                    Value be = Value::List();
                    for (const SplitBlocker& b : ir.gate.first) {
                        Value x = Value::Map();
                        x.Set("kind", Value::Str(b.kind));
                        x.Set("rule", Value::Str(b.rule));
                        x.Set("triangle", Value::Int(b.tri));
                        x.Set("edge", Value::Int(b.edge));
                        be.Items().push_back(std::move(x));
                    }
                    m.Set("blocking_edges", std::move(be));
                    m.Set("note", Value::Str("the Creation Kit writes this navmesh back as it is, disconnected parts kept, while any of these edges stays; repairing them turns the split on"));
                }
                Value stay = Value::Map();
                stay.Set("triangles", idList(ir.pieces[0]));
                stay.Set("vertices", idList(ir.vertices[0]));
                m.Set("stays", std::move(stay));
                Value nn = Value::List();
                for (size_t k = 1; k < ir.pieces.size(); ++k) {
                    Value x = Value::Map();
                    x.Set("triangles", idList(ir.pieces[k]));
                    x.Set("vertices", idList(ir.vertices[k]));
                    const SplitDone* sdone = nullptr;
                    for (const SplitDone& sd : splitDone)
                        if (sd.nav == ir.nav) sdone = &sd;
                    if (sdone) x.Set("new_object_id", Value::Str(ids.Proper(sdone->newNavs[k - 1])));
                    else x.Set("new_object_id", Value::Str("HEDR next object id + 0x5100 + " + std::to_string(newCount++)));
                    nn.Items().push_back(std::move(x));
                }
                m.Set("new_navmeshes", std::move(nn));
                isl.Items().push_back(std::move(m));
            }
            if (!out.parts.empty()) {
                Value un = Value::List();
                un.Items().push_back(Value::Str("triangles joined only by a neighbour slot, with no shared vertex pair, count as separate disconnected parts: not observed"));
                un.Items().push_back(Value::Str("the disconnected part split and a clockwise triangle's turning over are not observed together: the vertex order of a new navmesh holding one is not known"));
                un.Items().push_back(Value::Str("which of two single-triangle parts that coincide gets the lower FormID is not settled: one observed case numbers them the other way round from the rule here (lowest triangle first)"));
                un.Items().push_back(Value::Str("whether a master's navmesh with a portal into a moved triangle is written by the Creation Kit (split-neighbours write) or left stale (keep) is an open point: a plain save leaves it"));
                rep.Set("disconnected_parts_unverified", std::move(un));
            }
            rep.Set("disconnected_parts", std::move(isl));
            {
                // What was split (or would be, in a plan): the new navmeshes, the portals taken out of the neighbours, the doors that moved.
                Value sp = Value::Map();
                sp.Set("mode", Value::Str(splitOnlyKey.empty() ? splitParts : std::string("split-disconnected-parts")));
                sp.Set("formids", Value::Str(splitIdMode));
                sp.Set("neighbours", Value::Str(splitNeighbours));
                Value done = Value::List();
                for (const SplitDone& sd : splitDone) {
                    Value m = Value::Map();
                    m.Set("navmesh", Value::Str(navName(sd.nav)));
                    Value st = Value::Map();
                    st.Set("triangles", Value::Int(static_cast<int64_t>(sd.parts[0].nav.tris.size())));
                    st.Set("vertices", Value::Int(static_cast<int64_t>(sd.parts[0].nav.verts.size())));
                    st.Set("edge_links", Value::Int(static_cast<int64_t>(sd.parts[0].nav.links.size())));
                    st.Set("door_links", Value::Int(static_cast<int64_t>(sd.parts[0].nav.doors.size())));
                    m.Set("stays", std::move(st));
                    Value nn = Value::List();
                    for (size_t k = 1; k < sd.parts.size(); ++k) {
                        Value x = Value::Map();
                        x.Set("navmesh", Value::Str(navName(sd.newNavs[k - 1])));
                        x.Set("triangles", Value::Int(static_cast<int64_t>(sd.parts[k].nav.tris.size())));
                        x.Set("vertices", Value::Int(static_cast<int64_t>(sd.parts[k].nav.verts.size())));
                        x.Set("edge_links", Value::Int(static_cast<int64_t>(sd.parts[k].nav.links.size())));
                        x.Set("door_links", Value::Int(static_cast<int64_t>(sd.parts[k].nav.doors.size())));
                        nn.Items().push_back(std::move(x));
                    }
                    m.Set("new_navmeshes", std::move(nn));
                    Value pr = Value::List();
                    for (const auto& r : sd.portalsRemoved) {
                        Value x = Value::Map();
                        x.Set("navmesh", Value::Str(navName(r.nav)));
                        x.Set("portals_removed", Value::Int(static_cast<int64_t>(r.removed)));
                        x.Set("of_which_into_renumbered_triangles", Value::Int(static_cast<int64_t>(r.renumbered)));
                        pr.Items().push_back(std::move(x));
                    }
                    m.Set("neighbours", std::move(pr));
                    Value pl = Value::List();
                    for (const auto& r : sd.portalsLeft) {
                        Value x = Value::Map();
                        x.Set("navmesh", Value::Str(navName(r.nav)));
                        x.Set("stale_portals", Value::Int(static_cast<int64_t>(r.removed)));
                        x.Set("of_which_into_renumbered_triangles", Value::Int(static_cast<int64_t>(r.renumbered)));
                        pl.Items().push_back(std::move(x));
                    }
                    m.Set("neighbours_stale_portals_left", std::move(pl));
                    Value ds = Value::List();
                    for (const std::string& t : sd.doorsStale) ds.Items().push_back(Value::Str(t));
                    m.Set("doors_xndp_left", std::move(ds));
                    Value dm = Value::List();
                    for (const DoorWanted& d : sd.doorsMoved) {
                        Value x = Value::Map();
                        x.Set("door", Value::Str(navName(d.door)));
                        x.Set("navmesh", Value::Str(navName(d.nav)));
                        x.Set("triangle", Value::Int(d.tri));
                        dm.Items().push_back(std::move(x));
                    }
                    m.Set("doors_moved", std::move(dm));
                    done.Items().push_back(std::move(m));
                }
                sp.Set("split", std::move(done));
                Value bl = Value::List();
                for (const std::string& b : splitBlocked) bl.Items().push_back(Value::Str(b));
                sp.Set("not_split_gate", std::move(bl));
                rep.Set("split_disconnected_parts", std::move(sp));
            }
            Value cw = Value::List();
            for (const auto& [h, ti] : out.clockwise) {
                Value m = Value::Map();
                m.Set("navmesh", Value::Str(navName(h)));
                m.Set("triangle", Value::Int(ti));
                const bool turned = std::find(out.clockwiseTurned.begin(), out.clockwiseTurned.end(), std::make_pair(h, ti)) != out.clockwiseTurned.end();
                m.Set("turned_over", Value::Bool(turned));
                cw.Items().push_back(std::move(m));
            }
            rep.Set("clockwise_triangles", std::move(cw));
            Value ow = Value::List();
            for (const OneWayLink& l : out.oneWay) {
                Value m = Value::Map();
                m.Set("holder", Value::Str(navName(l.holder)));
                m.Set("triangle", l.hasTri ? Value::Int(l.tri) : Value());  // null: no triangle edge used the entry
                m.Set("edge", l.hasTri ? Value::Int(l.edge) : Value());
                m.Set("target", Value::Str(navName(l.target)));
                m.Set("target_triangle", Value::Int(l.targetTri));
                ow.Items().push_back(std::move(m));
            }
            rep.Set("one_way_links_cleaned", std::move(ow));
            Value mk = Value::List();
            for (Handle d : out.markerOnNoNav) mk.Items().push_back(Value::Str(navName(d)));
            rep.Set("markers_on_no_navmesh", std::move(mk));
            Value nopart = Value::List();
            for (const auto& [dk, dw] : view.doors) {
                const ScanDoor& d = view.Door(dw);
                if (d.cellKey != cellKey) continue;
                if (d.partnerKey.empty() || !view.doors.count(d.partnerKey)) nopart.Items().push_back(Value::Str(ids.Proper(ids.Of(dk))));
            }
            rep.Set("doors_without_partner", std::move(nopart));
            Value kept = Value::List();
            for (Handle h : out.restoredOrder) kept.Items().push_back(Value::Str(navName(h)));
            rep.Set("link_order_only_kept_as_was", std::move(kept));
            Value ni = Value::Map();
            Value ent = Value::List();
            for (const NviWrite& w : naviWrites) {
                Value m = Value::Map();
                m.Set("navmesh", Value::Str(navName(w.nav)));
                m.Set("new", Value::Bool(w.isNew));
                Value df = Value::List();
                for (const std::string& d : w.differs) df.Items().push_back(Value::Str(d));
                m.Set("differs", std::move(df));
                ent.Items().push_back(std::move(m));
            }
            ni.Set("entries", std::move(ent));
            Value bc = Value::List();
            for (const std::string& c : boundsCells) bc.Items().push_back(Value::Str(c));
            Value bn = Value::List();
            for (Handle h : boundsNotRecomputed) bn.Items().push_back(Value::Str(navName(h)));
            ni.Set("bounds_not_recomputed", std::move(bn));
            ni.Set("bounds_cells", std::move(bc));
            ni.Set("nvpp", Value::Str(view.lastNavi ? "copied from " + view.lastNavi->name + " (not recomputed)" : std::string("no NAVI in the load order")));
            rep.Set("navi", std::move(ni));
        }
        res.counts["navmeshes_changed"] = out.changed.size();
        res.counts["doors_changed"] = doorWrites.size();
        res.counts["navi_entries"] = naviWrites.size();
        res.counts["splits"] = out.splits.size();
        if (!out.parts.empty() && splitDone.empty()) Warn(std::to_string(out.parts.size()) + " navmesh(es) have more than one disconnected part: the Creation Kit splits them into new navmeshes when it saves, but only a navmesh with no inconsistent edge (see disconnected_parts: ck_would_split, blocking_edges); " +
                                                          (splitWanted ? "none of them could be split" : "nothing is split here (split-disconnected-parts yes does it)"));
        if (!splitDone.empty()) {
            size_t made = 0;
            for (const SplitDone& sd : splitDone) made += sd.newNavs.size();
            res.counts["navmeshes_split"] = splitDone.size();
            res.counts["navmeshes_made"] = made;
            Warn(std::to_string(splitDone.size()) + " navmesh(es) split into " + std::to_string(splitDone.size() + made) + (plan ? " (plan: nothing written)" : "") + ": the part with triangle 0 stays, the others are new navmeshes; the neighbours' portals into the triangles that moved were removed");
        }
        for (const std::string& b : splitBlocked) Warn(b + " has several disconnected parts and an inconsistent edge: the Creation Kit does not split it, nor does this");
        for (Handle d : out.markerOnNoNav) Warn("the teleport marker of door " + navName(d) + " is not on a navmesh of " + ids.Proper(cellH) + ": it gets no door link (its XNDP goes only when a door link in the cell's navmeshes named the door)");
        for (const std::string& note : out.notes) Warn(note);
        if (!out.clockwise.empty()) {
            const size_t turned = out.clockwiseTurned.size();
            Warn(std::to_string(out.clockwise.size()) + " clockwise triangle(s) in the navmeshes written (see clockwise_triangles): the Creation Kit turns them over when it saves, swapping vertices 0 and 1, slots 0 and 1 and the edge 0 and 1 cover fields, "
                 "so that the neighbours no longer sit on the edges they belong to; " + std::to_string(turned) + " turned over here (clockwise rewind does what the Creation Kit does; the default only lists them: write counter-clockwise triangles instead)");
        }
        if (!out.oneWay.empty()) Warn(std::to_string(out.oneWay.size()) + " one-way portal(s) into the cell's navmeshes (no portal back) were removed");
        if (view.lastNavi && !naviWrites.empty()) Warn("NVPP (the road path list) is copied as the last NAVI has it, not recomputed");
        if (!view.lastNavi && !naviWrites.empty()) Warn("no plugin of the load order has a NAVI record: the navmesh info entries were not written");

        {
            Value em = Value::List();
            for (Handle h : out.emptied) em.Items().push_back(Value::Str(navName(h)));
            rep.Set("empty_navmeshes", std::move(em));
            rep.Set("empty_navmeshes_deleted", Value::Bool(!gone.empty()));
        }
        if (plan || (out.changed.empty() && doorWrites.empty() && naviWrites.empty() && gone.empty())) {
            res.report = JsonOf(rep);
            if (!plan) Changed(ids.Proper(cellH), "unchanged", "finalize-navmesh");
            return true;
        }

        // --- write ---------------------------------------------------------------------------------------------------
        std::set<std::string> mastersBefore;
        for (const std::string& m : e.masters_) mastersBefore.insert(Lower(m));
        // Masters first: every plugin the written data names, so no FormID is renumbered afterwards.
        {
            std::set<Handle> named;
            for (Handle h : out.changed) {
                if (gone.count(h)) continue;
                named.insert(h);
                for (const ELink& l : out.navs.at(h).links) named.insert(l.nav);
                for (const DLink& l : out.navs.at(h).doors) named.insert(l.door);
            }
            for (const DoorWrite& d : doorWrites) {
                named.insert(d.door);
                if (d.want.has) named.insert(d.want.nav);
            }
            for (const NviWrite& w : naviWrites) {
                named.insert(w.nav);
                for (Handle h : w.entry.edge) named.insert(h);
                for (Handle h : w.entry.prefEdge) named.insert(h);
                for (const auto& d : w.entry.doors) named.insert(d.second);
                named.insert(w.entry.world);
                named.insert(w.entry.cell);
            }
            std::set<std::string> owners;
            for (Handle h : named)
                if (h) owners.insert(ids.Owner(h));
            for (const std::string& o : owners) {
                if (Lower(o) == Lower(doc.name())) continue;
                bool have = false;
                for (const std::string& m : e.masters_) have = have || Lower(m) == Lower(o);
                if (!have && !AddMaster(o, false, e.dataDir_, false)) return false;
            }
        }
        auto stored = [&](Handle h, uint32_t* s) {
            if (h == 0) {
                *s = 0;
                return true;
            }
            return ResolveForm(ids.Proper(h), s, true);
        };
        const std::function<bool(Handle, uint32_t*)> storedFn = stored;
        // An override of a record in this plugin: its path (copied from the load order's winner when it is not here yet).
        auto ensure = [&](Handle h, const std::string& rtype, Path* path) -> bool {
            uint32_t s = 0;
            if (ResolveForm(ids.Proper(h), &s, true))
                if (const auto* f = doc.Find(s)) {
                    *path = (*f)[0];
                    return true;
                }
            const std::string key = ids.text[h];
            const FileScan* file = nullptr;
            if (rtype == "NAVM") file = view.navs.at(key).file;
            else if (rtype == "REFR") file = view.refs.at(key).file;
            if (!file || file == selfScan.get()) return Fail("internal", ids.Proper(h) + " is not in " + doc.name() + " and has no other file to copy it from");
            Value cop = Value::Map();
            cop.Set("op", Value::Str("copy-as-override"));
            cop.Set("from", Value::Str(std::filesystem::path(e.dataDir_ + L"\\" + WidenUtf8(file->name)).u8string()));
            cop.Set("form", Value::Str(ids.Proper(h)));
            if (!OpCopy(cop)) return false;
            if (!ResolveForm(ids.Proper(h), &s, true)) return Fail("internal", ids.Proper(h) + " was copied but cannot be found");
            const auto* f = doc.Find(s);
            if (!f || f->empty()) return Fail("internal", ids.Proper(h) + " was copied but cannot be found");
            *path = (*f)[0];
            return true;
        };
        // 1. The overrides (a navmesh the split makes comes after the one it is made from).
        for (Handle h : out.changed) {
            if (gone.count(h) || splitNew.count(h)) continue;
            Path p;
            if (!ensure(h, "NAVM", &p)) return false;
        }
        // 1b. The new navmeshes of a split: records of the same cell, with the header of the navmesh they come from (the geometry is written below).
        for (const SplitDone& sd : splitDone) {
            uint32_t os = 0;
            if (!ResolveForm(ids.Proper(sd.nav), &os, true) || !doc.Find(os)) return Fail("internal", ids.Proper(sd.nav) + " is not in " + doc.name());
            const Path op0 = (*doc.Find(os))[0];
            OwnedBody ob;
            if (!LoadBody(*doc.At(op0), &ob)) return false;
            const size_t osub = FindSub(ob, "NVNM");
            if (osub == SIZE_MAX || ob.subs[osub].size < 16) return Fail("internal", ids.Proper(sd.nav) + " has no NVNM header to copy");
            uint8_t header[16];
            std::memcpy(header, ob.subs[osub].data, 16);
            const uint32_t origFlags = doc.At(op0)->flags();
            uint32_t cs = 0;
            if (!ResolveForm(ids.Proper(sd.cell), &cs, true)) return Fail("internal", ids.Proper(sd.cell) + " cannot be named in " + doc.name());
            if (!doc.Find(cs)) {
                auto vc = view.cells.find(ids.text[sd.cell]);
                if (vc == view.cells.end()) return Fail("internal", ids.Proper(sd.cell) + " is in no plugin read");
                Value cop = Value::Map();
                cop.Set("op", Value::Str("copy-as-override"));
                cop.Set("from", Value::Str(std::filesystem::path(e.dataDir_ + L"\\" + WidenUtf8(vc->second.file->name)).u8string()));
                cop.Set("form", Value::Str(ids.Proper(sd.cell)));
                if (!OpCopy(cop)) return false;
            }
            for (size_t k = 1; k < sd.parts.size(); ++k) {
                Bytes nvnm;
                std::string why;
                if (!SerializeNvnm(Nav(), header, storedFn, &nvnm, &why)) return Fail("internal", why);
                std::string hex;
                const char* const digits = "0123456789ABCDEF";
                for (uint8_t c : nvnm) hex += digits[c >> 4], hex += digits[c & 15];
                Value sub = Value::Map();
                sub.Set("sig", Value::Str("NVNM"));
                sub.Set("raw", Value::Str(hex));
                Value subs = Value::List();
                subs.Items().push_back(std::move(sub));
                Value add = Value::Map();
                add.Set("op", Value::Str("add-record"));
                add.Set("type", Value::Str("NAVM"));
                add.Set("parent", Value::Str(FormKey(cs)));
                add.Set("subs", std::move(subs));
                add.Set("objectId", Value::Int(sd.newIds[k - 1]));
                if (!OpAddRecord(add)) return false;
                uint32_t ns = 0;
                if (!ResolveForm(res.newForm, &ns, true) || !doc.Find(ns)) return Fail("internal", res.newForm + " was added but cannot be found");
                if (origFlags & kFlagCompressed) {
                    const Path np = (*doc.Find(ns))[0];
                    auto c = std::make_shared<Node>(*doc.At(np));
                    SetU32(c.get(), 8, c->flags() | kFlagCompressed);
                    PutRecord(np, c);
                }
                Changed(res.newForm, "finalize-navmesh", "NAVM", "", "new: disconnected part " + std::to_string(k) + " of " + navName(sd.nav));
            }
        }
        for (const DoorWrite& d : doorWrites) {
            Path p;
            if (!ensure(d.door, "REFR", &p)) return false;
        }
        // 2. The navmeshes.
        for (Handle h : out.changed) {
            if (gone.count(h)) continue;
            Path p;
            if (!ensure(h, "NAVM", &p)) return false;
            const Node& node = *doc.At(p);
            OwnedBody b;
            if (!LoadBody(node, &b)) return false;
            const size_t sub = FindSub(b, "NVNM");
            if (sub == SIZE_MAX || b.subs[sub].size < 16) return Fail("internal", navName(h) + " has no NVNM to write");
            uint8_t header[16];
            std::memcpy(header, b.subs[sub].data, 16);
            Bytes bytes;
            std::string why;
            if (!SerializeNvnm(out.navs.at(h), header, storedFn, &bytes, &why)) return Fail("internal", navName(h) + ": " + why);
            const size_t was = b.subs[sub].size;
            b.Replace(sub, std::move(bytes));
            PutRecord(p, WithBody(node, b));
            Changed(navName(h), "finalize-navmesh", "NVNM", std::to_string(was) + " bytes", std::to_string(b.subs[sub].size) + " bytes");
        }
        // 2b. Navmeshes with no triangles are saved as deleted records (what the Creation Kit does), and the links to them are gone (above).
        for (Handle h : out.emptied) {
            if (!gone.count(h)) continue;
            Path p;
            if (LowerKey(ids.Owner(h)) != LowerKey(doc.name()) && !ensure(h, "NAVM", &p)) return false;
            // Doors whose XNDP names it keep pointing at nothing: said.
            for (const auto& [rk, rw] : view.refs) {
                const ScanDoor& d = view.Door(rw);
                if (d.hasXndp && d.xndpKey == ids.text[h]) Warn("door " + ids.Proper(ids.Of(rk)) + "'s XNDP names " + ids.Proper(h) + ", which is deleted: the XNDP is left as it is");
            }
            // A navmesh this plugin made and no longer saves: what else may still name it.
            if (LowerKey(ids.Owner(h)) == LowerKey(doc.name())) {
                const uint32_t objId = static_cast<uint32_t>(std::strtoul(ids.text[h].substr(ids.text[h].rfind(':') + 1).c_str(), nullptr, 16)) & 0xFFFFFF;
                const uint32_t selfWord = SelfIndex() << 24 | objId;
                for (const auto& s : selfScan->naviSubs) {
                    if (s.sig != "NVPP") continue;
                    bool hit = false;
                    for (size_t o = 0; !hit && o + 4 <= s.bytes.size(); o += 4)
                        hit = (static_cast<uint32_t>(s.bytes[o]) | static_cast<uint32_t>(s.bytes[o + 1]) << 8 | static_cast<uint32_t>(s.bytes[o + 2]) << 16 | static_cast<uint32_t>(s.bytes[o + 3]) << 24) == selfWord;
                    if (hit) {
                        Warn(navName(h) + " is named by the NVPP (preferred path list) of " + doc.name() + "'s NAVI: the entry is left as it is");
                        break;
                    }
                }
                for (const std::string& lname : FinLaterNames()) {
                    NavFile* lf = NavOpenFile(cache, lname);
                    if (!lf->plugin) continue;
                    const std::vector<std::string> names = FinNamesOf(*lf->plugin, doc.name(), objId);
                    if (names.empty()) continue;
                    std::string list;
                    for (const std::string& n : names) list += (list.empty() ? "" : ", ") + n;
                    Warn(lname + " comes later in the load order and names " + navName(h) + " (" + list + "): the navmesh is no longer saved, so those records lose their base record");
                }
            }
            Value del = Value::Map();
            del.Set("op", Value::Str("delete-record"));
            del.Set("form", Value::Str(navName(h)));
            if (!OpDelete(del)) return false;
        }
        // 3. The doors' XNDP.
        for (const DoorWrite& d : doorWrites) {
            Path p;
            if (!ensure(d.door, "REFR", &p)) return false;
            const Node& node = *doc.At(p);
            OwnedBody b;
            if (!LoadBody(node, &b)) return false;
            const size_t sub = FindSub(b, "XNDP");
            if (!d.want.has) {
                if (sub != SIZE_MAX) {
                    b.subs.erase(b.subs.begin() + static_cast<std::ptrdiff_t>(sub));
                    PutRecord(p, WithBody(node, b));
                }
                Changed(navName(d.door), "finalize-navmesh", "XNDP", "set", "removed");
                continue;
            }
            uint32_t nv = 0;
            if (!stored(d.want.nav, &nv)) return Fail("internal", "the navmesh " + navName(d.want.nav) + " cannot be named in " + doc.name());
            Bytes x(8, 0);
            PutU32(x.data(), nv);
            x[4] = static_cast<uint8_t>(d.want.tri & 0xFF);
            x[5] = static_cast<uint8_t>(d.want.tri >> 8);
            if (sub != SIZE_MAX) {
                b.Replace(sub, std::move(x));
                PutRecord(p, WithBody(node, b));
            } else {
                static const char* const hexd = "0123456789ABCDEF";
                std::string hex;
                for (uint8_t c : x) hex += hexd[c >> 4], hex += hexd[c & 15];
                uint32_t s = 0;
                ResolveForm(ids.Proper(d.door), &s, true);
                Value add = Value::Map();
                add.Set("op", Value::Str("add-sub"));
                add.Set("form", Value::Str(FormKey(s)));
                add.Set("sig", Value::Str("XNDP"));
                add.Set("raw", Value::Str(hex));
                if (!OpAddSub(add)) return false;
            }
            Changed(navName(d.door), "finalize-navmesh", "XNDP", d.base->hasXndp ? "set" : "none", navName(d.want.nav) + " triangle " + std::to_string(d.want.tri));
        }
        // 4. The navmesh info map.
        if (!naviWrites.empty() && view.lastNavi) {
            const FileScan* src = view.lastNavi;
            Path np;
            bool fresh = false;
            {
                uint32_t s = 0;
                bool found = false;
                if (ResolveForm(ids.Proper(ids.Of(src->plugin->FormKey(src->naviStored))), &s, true))
                    if (const auto* f = doc.Find(s)) {
                        np = (*f)[0];
                        found = true;
                    }
                if (!found) {
                    Value cop = Value::Map();
                    cop.Set("op", Value::Str("copy-as-override"));
                    cop.Set("from", Value::Str(std::filesystem::path(e.dataDir_ + L"\\" + WidenUtf8(src->name)).u8string()));
                    cop.Set("form", Value::Str(src->plugin->FormKey(src->naviStored)));
                    if (!OpCopy(cop)) return false;
                    if (!ResolveForm(src->plugin->FormKey(src->naviStored), &s, true)) return Fail("internal", "the NAVI was copied but cannot be found");
                    const auto* f = doc.Find(s);
                    if (!f || f->empty()) return Fail("internal", "the NAVI was copied but cannot be found");
                    np = (*f)[0];
                    fresh = true;
                }
            }
            const Node& node = *doc.At(np);
            OwnedBody b;
            if (!LoadBody(node, &b)) return false;
            if (fresh) {
                // This plugin's NAVI holds only the entries it changes (the game merges them by navmesh): the copy's entries go.
                // A normal plugin has no NVSI (the game would drop the infos it lists): none is carried over.
                for (size_t i = b.subs.size(); i-- > 0;)
                    if (SigIs(b.subs[i].sig, "NVMI") || SigIs(b.subs[i].sig, "NVSI")) b.subs.erase(b.subs.begin() + static_cast<std::ptrdiff_t>(i));
            }
            auto keyOfSub = [&](const SubView& s) -> std::string { return s.size >= 4 ? LowerKey(FormKey(U32(s.data))) : std::string(); };
            for (const NviWrite& w : naviWrites) {
                Bytes bytes;
                std::string why;
                if (!SerializeNvmi(w.entry, storedFn, &bytes, &why)) return Fail("internal", navName(w.nav) + ": the info entry cannot be written (" + why + ")");
                size_t at = SIZE_MAX, lastNvmi = SIZE_MAX, nvpp = SIZE_MAX;
                for (size_t i = 0; i < b.subs.size(); ++i) {
                    if (SigIs(b.subs[i].sig, "NVMI")) {
                        lastNvmi = i;
                        if (keyOfSub(b.subs[i]) == ids.text[w.nav]) at = i;
                    } else if (SigIs(b.subs[i].sig, "NVPP") && nvpp == SIZE_MAX) {
                        nvpp = i;
                    }
                }
                if (at != SIZE_MAX) {
                    b.Replace(at, std::move(bytes));
                } else {
                    size_t pos = lastNvmi != SIZE_MAX ? lastNvmi + 1 : nvpp != SIZE_MAX ? nvpp : b.subs.size();
                    b.Insert(pos, MakeSig("NVMI"), std::move(bytes));
                }
                Changed(navName(w.nav), "finalize-navmesh", "NAVI.NVMI", w.isNew ? "none" : "set", "rebuilt");
            }
            PutRecord(np, WithBody(node, b));
        }
        // The plugin's own info entry of a navmesh that was deleted goes (a deleted navmesh has none; the Creation Kit's NAVI of the empty-navmesh runs has none).
        if (!gone.empty() && selfScan->hasNavi) {
            if (const auto* f = doc.Find(selfScan->naviStored)) {
                const Path np = (*f)[0];
                const Node& node = *doc.At(np);
                OwnedBody b;
                if (!LoadBody(node, &b)) return false;
                bool any = false;
                for (size_t i = b.subs.size(); i-- > 0;) {
                    if (!SigIs(b.subs[i].sig, "NVMI") || b.subs[i].size < 4) continue;
                    const std::string key = LowerKey(FormKey(U32(b.subs[i].data)));
                    for (Handle h : gone)
                        if (key == ids.text[h]) {
                            b.subs.erase(b.subs.begin() + static_cast<std::ptrdiff_t>(i));
                            Changed(navName(h), "finalize-navmesh", "NAVI.NVMI", "set", "removed");
                            any = true;
                            break;
                        }
                }
                if (any) PutRecord(np, WithBody(node, b));
            }
        }
        // The copy of the NAVI brought the masters its whole list named; the entries it does not keep leave some of them unused.
        for (size_t k = e.masters_.size(); k-- > 0;) {
            if (mastersBefore.count(Lower(e.masters_[k]))) continue;
            std::vector<std::string> uses;
            if (UsesOf(static_cast<uint32_t>(k), &uses, 1) != 0) continue;
            const OpResult keep = res;
            const std::string name = e.masters_[k];
            if (RemoveMasterAt(static_cast<uint32_t>(k), false)) Changed(doc.name(), "remove-master", name, std::to_string(k), "");
            else res = keep;
        }
        if (!RefreshHedr()) return false;
        res.report = JsonOf(rep);
        return true;
    }

