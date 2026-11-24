    // --- drop-navmesh, undelete-navmesh, delete-navmesh ----------------------------------------------------------------
    // Included inside Editor::Impl (ops.cpp); nav_ops.h has the pure parts.
    //
    // drop-navmesh moves every vertex of a navmesh down by one amount so that its lowest vertex sits at z -29999 (the shape
    // is kept), then finalizes the navmesh's cell (finalize-navmesh does the work: portals, door links, grids, the navmesh info
    // map). Without a patch ("patch":"no") the document is the plugin that holds the navmesh. With one ("patch":"yes") the
    // document is a new, empty plugin: it gets the overrides the finalize needs and nothing else (see NopSteps), is cleaned of
    // records that match the load order's and of masters nothing points at, and is named by the result ("patch_name").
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
        s.push_back("Yes, 2: scope. The patch holds the Necessary Records of the Relevant CELLs (the navmesh's cell and, outdoors, its existing orthogonal neighbours): their winning navmeshes, and the load doors (a door reference with a teleport) found by position, persistent ones stored under the world's persistent cell included. The whole load order is scanned for the plugins that hold winning Necessary Records (LO Winning Plugins). Only the Dropped NAVM Plugin and the Override Plugin (or plugins already among the Compiled Masters): the Compiled Masters are the Scoped Plugins and nothing is asked. Otherwise patch_scope is asked: pair (only the Dropped NAVM Plugin and the Override Plugin) or load-order (every plugin and record found).");
        s.push_back("Yes, 3: masters, in load order: pair: the Compiled Masters; load-order: those plus the LO Winning Plugins and their masters. Masters nothing points at are taken out at the end.");
        s.push_back("Yes, 4: the name, at most 80 characters with the extension: '<Dropped> LO NAVM patch.esp' (load-order), '<Dropped>-<Override> patch.esp' (pair; '<Dropped> patch.esp' with no override). Too long: camel case without spaces, then every base name cut by the same number of characters. A name that exists (in the data folder or the output folder) is refused (patch_name_exists; name sets one, patch_name_numbered adds a number). The patch is ESL-flagged when it qualifies (esl auto).");
        s.push_back("Yes, 5: the winning versions of the Relevant CELLs, as context, from the Scoped Plugins.");
        s.push_back("Yes, 6: the original navmesh from the Dropped NAVM Plugin (never another plugin's copy), then every other winning navmesh of the Relevant CELLs and the winning load doors in them, from the Scoped Plugins.");
        s.push_back("Yes, 7: for every load door: its winning partner door and the winning cell it leads to (as context).");
        s.push_back("Yes, 8: whatever else the finalize of the cell has to write is copied by it from the Scoped Plugins and listed (step8_added).");
        s.push_back("Yes, 9: the navmesh is dropped (every vertex down so the lowest is at -29999); the door markers that no longer land on a live navmesh are found (doors_needing_marker_fix; moving them is not done here); the navmesh's cell is finalized in the patch, which rebuilds the navmesh info (NAVI).");
        s.push_back("Yes, 10: records equal to the load order's are removed (clean-itm), except cells that hold changed children.");
        s.push_back("Yes, 11: masters nothing points at are removed (clean-masters), last, after the navmesh info.");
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
            if (!base) Warn(m + " is in the load order but not in the data folder: it was not read");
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
            lo->files.push_back({FinProperName(e.dataDir_, name), f, f->scan});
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
        return OpCopy(cop);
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

    // --- the door-marker step --------------------------------------------------------------------------------------------
    // The one place that moves door markers. Door markers that no longer land on a live navmesh once the navmesh is dropped need
    // to be moved in front of their door (see the door-marker procedure); that library is not here yet, so this reports the
    // doors that need it and moves nothing: `needing` is the result's doors_needing_marker_fix.
    void NopFixDoorMarkers(const std::vector<navops::MarkerDoor>& needing, Value* report) {
        Value list = Value::List();
        for (const navops::MarkerDoor& d : needing) {
            Value m = Value::Map();
            m.Set("door", Value::Str(d.door));
            m.Set("partner", Value::Str(d.partner));
            Value pos = Value::List();
            pos.Items().push_back(Value::Float(d.marker.x));
            pos.Items().push_back(Value::Float(d.marker.y));
            pos.Items().push_back(Value::Float(d.marker.z));
            m.Set("marker", std::move(pos));
            list.Items().push_back(std::move(m));
            Warn("door " + d.door + ": its teleport marker (held by " + d.partner + ") no longer lands on a live navmesh after the drop; it has to be moved in front of the door by hand (moving markers is not done yet)");
        }
        report->Set("doors_needing_marker_fix", std::move(list));
    }

    // --- the ops -----------------------------------------------------------------------------------------------------------

    bool OpDropNavmesh(const Value& op, bool undelete) {
        NodePtr keepAlive = doc.rootPtr();
        using namespace navfin;
        const char* opName = undelete ? "undelete-navmesh" : "drop-navmesh";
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
            const bool ok = OpFinalizeNavmesh(fin);
            std::string finRep = res.report;
            res.report.clear();
            if (!ok) return false;
            Value fv;
            std::string perr;
            if (ParseJson(finRep, &fv, &perr)) rep.Set("finalize", std::move(fv));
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
            branch = "2.6";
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
                if (patchName.find('.') == std::string::npos) patchName += ".esp";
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
        // The area again by the scoped view (it is what is copied).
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
        // 9. the door markers that the drop leaves on no live navmesh (before the drop is written: the dropped navmesh as it was).
        navfin::Nav before;
        const bool haveBefore = NopDocNav(key, &before);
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
        if (!NopDropRecord(key, &shift, &lowest, &verts)) return false;
        {
            Value dr = Value::Map();
            dr.Set("lowest_before", Value::Float(lowest));
            dr.Set("shift", Value::Float(shift));
            dr.Set("vertices", Value::Int(static_cast<int64_t>(verts)));
            rep.Set("drop", std::move(dr));
        }
        {
            std::vector<const navfin::Nav*> live;
            for (const navfin::Nav& n : liveNavs) live.push_back(&n);
            const std::vector<navops::MarkerDoor> needing = haveBefore ? navops::MarkersLeftOnNothing(markerDoors, before, live) : std::vector<navops::MarkerDoor>();
            NopFixDoorMarkers(needing, &rep);
        }
        // Finalize the cell in the patch: it reads the scoped plugins and the patch.
        fin.Set("cell", Value::Str(area.cellKey));
        finForced_ = scoped;
        const bool finOk = OpFinalizeNavmesh(fin);
        finForced_.clear();
        std::string finRep = res.report;
        res.report.clear();
        if (!finOk) return false;
        {
            Value fv;
            std::string perr;
            if (ParseJson(finRep, &fv, &perr)) rep.Set("finalize", std::move(fv));
        }
        {
            std::vector<std::string> added;
            for (const std::string& f : NopDocForms())
                if (!formsBefore.count(f)) added.push_back(f);
            rep.Set("step8_added", NopStrList(added));
        }
        // 10. ITMs, 11. masters.
        {
            const size_t skippedBefore = res.skipped.size();
            Value clean = Value::Map();
            clean.Set("op", Value::Str("clean-itm"));
            if (!OpClean(clean, false, true)) return false;
            rep.Set("itm_removed", Value::Int(static_cast<int64_t>(res.counts["itm_removed"])));
            (void)skippedBefore;
        }
        {
            const std::vector<std::string> mastersBefore = e.masters_;
            Value cm = Value::Map();
            cm.Set("op", Value::Str("clean-masters"));
            if (!OpCleanMasters(cm)) return false;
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
    // every list entry that names it; a path list (NVPP) that names it is a question (nvpp_route: it is not re-routed here).
    // What other plugins of the load order hold of it is listed and left. Then the cell is finalized in the plugin.
    bool OpDeleteNavmesh(const Value& op) {
        NodePtr keepAlive = doc.rootPtr();
        using namespace navfin;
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
        // The path list.
        std::vector<std::string> nvppNaming;
        for (const Path& np : naviPaths) {
            OwnedBody b;
            if (!LoadBody(*doc.At(np), &b)) return false;
            for (const SubView& s : b.subs)
                if (SigIs(s.sig, "NVPP") && navops::NvppNames(s.data, s.size, stored)) nvppNaming.push_back(FormKey(doc.At(np)->formId()));
        }
        if (!nvppNaming.empty() && !confirmed_.count("nvpp_route")) {
            Fail("nvpp_route", "the navmesh path list (NVPP) of " + nvppNaming[0] + " has routes through " + key +
                                   ". They are not re-routed here (the Creation Kit recomputes them when it saves): the routes through it would name a record that is gone (confirm nvpp_route to go on and leave them). Nothing was written");
            res.confirm = "nvpp_route";
            return false;
        }
        if (!nvppNaming.empty()) Warn("routes in the path list (NVPP) of " + nvppNaming[0] + " still name " + key + " (confirmed: they are not re-routed)");

        // 2. what other plugins of the load order hold of it (listed, not edited).
        std::vector<std::string> external;
        if (!e.loadOrderPath_.empty() && !cellKey.empty()) {
            NopLo lo;
            if (NopReadLoadOrder(&lo)) {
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
        rep.Set("nvpp_routes_left", Value::Bool(!nvppNaming.empty()));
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
