    // --- navmesh geometry ----------------------------------------------------------------------------------------------
    // Included inside Editor::Impl (ops.cpp). move-vertex, move-edge and snap-edge-to-cell-border change the position
    // of vertices of a NAVM's NVNM, in place: the floats of those vertices are the only bytes that change. Triangles
    // hold vertex indices, so a vertex moves for every triangle that uses it. The generic set of NVNM.vertices[i] (or
    // .x / .y / .z) goes through the same code (OpSetNavVertex). Each op keeps the geometry sound (see NavMove) and
    // reports, as res.stale (JSON), the data derived from the geometry that is now out of date: the grid, the edge links
    // and door links touching the vertices, the portals other navmeshes hold into those triangles, the neighbour cells
    // of a border, and the NAVI entry. It rebuilds none of them.
    //
    // The questions (cell_crossing, degenerate_triangle, folded_triangle, portal_break, too_far) are passed by the op's
    // "confirm" list or by "force" naming them ("force":"too_far", "force":["too_far","portal_break"]): a bare
    // "force":true passes none of them, so forcing one refusal never passes another.

    struct NavTarget {
        Path path;
        uint32_t stored = 0;
        std::string formText;
        OwnedBody b;
        size_t sub = 0;
        SubTrace trace;
        NavMesh mesh;
    };

    std::set<std::string> navForced_;

    static const std::vector<const char*>& NavKinds() {
        static const std::vector<const char*> k = {"cell_crossing", "degenerate_triangle", "folded_triangle", "portal_break", "too_far"};
        return k;
    }

    bool NavReadForce(const Value& op) {
        navForced_.clear();
        const Value* f = op.Find("force");
        if (!f || f->kind() == Value::Kind::Bool) return true;
        std::vector<std::string> names;
        if (f->IsString()) {
            // A comma list, as confirm takes one.
            const std::string& s = f->AsString();
            size_t pos = 0;
            while (pos <= s.size()) {
                size_t q = s.find(',', pos);
                if (q == std::string::npos) q = s.size();
                std::string k = s.substr(pos, q - pos);
                while (!k.empty() && k.front() == ' ') k.erase(0, 1);
                while (!k.empty() && k.back() == ' ') k.pop_back();
                if (!k.empty()) names.push_back(k);
                pos = q + 1;
            }
        } else if (f->kind() == Value::Kind::List) {
            for (const Value& i : f->Items()) {
                if (!i.IsString()) return Fail("bad_op", "force names the questions it passes, as strings");
                names.push_back(i.AsString());
            }
        } else {
            return Fail("bad_op", "force is true, or the name (or list of names) of the questions it passes");
        }
        for (const std::string& n : names) {
            bool known = false;
            std::string all;
            for (const char* k : NavKinds()) {
                known = known || n == k;
                all += (all.empty() ? "" : ", ") + std::string(k);
            }
            if (!known) return Fail("bad_op", "force names " + n + ", which is no question of this op (there are: " + all + ")");
            navForced_.insert(n);
        }
        return true;
    }

    // A question: passed by the op's confirm list or by force naming it.
    bool NavAsk(const char* kind, const std::string& message) {
        if (confirmed_.count(kind)) {
            Warn(message + " (written: confirmed)");
            return true;
        }
        if (navForced_.count(kind)) {
            Warn(message + " (written: force)");
            return true;
        }
        Fail(kind, message + " (confirm " + kind + ", or force " + kind + ", to write it)");
        res.confirm = kind;
        return false;
    }

    bool NavLoad(const Value& op, NavTarget* t) {
        if (!NavReadForce(op)) return false;
        t->formText = StrOr(op, "form", "");
        if (!FindUnique(t->formText, op, &t->path, &t->stored)) return false;
        const Node& node = *doc.At(t->path);
        const std::string rt = TypeOf(node);
        if (rt != "NAVM") return Fail("bad_op", t->formText + " is a " + rt + ", not a NAVM");
        if (node.flags() & 0x20) return Fail("bad_op", t->formText + " is deleted: it has no geometry");
        if (!LoadBody(node, &t->b)) return false;
        t->sub = FindSub(t->b, "NVNM");
        if (t->sub == SIZE_MAX) return Fail("bad_op", t->formText + " has no NVNM (no geometry)");
        std::vector<SubTrace> traces = TraceSubs(rt, node.formVersion(), e.localized_, t->b.subs, cat);
        t->trace = std::move(traces[t->sub]);
        if (!t->trace.hasPattern) return Fail("no_pattern", "NAVM.NVNM has no pattern");
        if (!t->trace.decoded) return Fail("not_decodable", t->formText + ": the NVNM does not fit its pattern (" + t->trace.failure + ")");
        std::string why;
        if (!NavMeshFromValue(t->trace.value, &t->mesh, &why)) return Fail("not_decodable", t->formText + ": " + why);
        NavFixIds(&t->mesh, t->trace, t->b.subs[t->sub]);
        return true;
    }

    // The leaf of one coordinate of one vertex.
    const TraceLeaf* NavLeaf(const NavTarget& t, size_t vertex, char axis) {
        const std::string want = "vertices[" + std::to_string(vertex) + "]." + std::string(1, axis);
        for (const TraceLeaf& l : t.trace.leaves)
            if (l.pattern && l.size == 4 && l.path == want) return &l;
        return nullptr;
    }

    // A coordinate, read as the field model reads a float32 value (set takes the same text, "3.4028235e38" included,
    // and refuses NaN, infinity and what a float32 cannot hold).
    bool NavCoord(const NavTarget& t, const Value* v, const std::string& what, float* out) {
        if (!v) return Fail("bad_op", what + " needs a number");
        if (v->kind() == Value::Kind::Bool) return Fail("bad_value", what + " is not a finite number");
        const TraceLeaf* leaf = NavLeaf(t, 0, 'x');
        if (!leaf) return Fail("bad_geometry", t.formText + " has no vertices");
        const LeafSpec spec = SpecFor("NAVM", t.b.subs, t.sub, *leaf, t.path);
        const uint8_t* cur = t.b.subs[t.sub].data + leaf->offset;
        Value input;
        std::string why;
        if (!ParseLeafInput(spec, *v, cur, leaf->size, &input, &why)) return Fail("bad_value", what + ": " + why);
        std::vector<uint8_t> enc;
        if (!EncodeLeaf(*leaf->pattern, input, cur, leaf->size, false, &enc, &why) || enc.size() != 4) return Fail("bad_value", what + ": " + why);
        std::memcpy(out, enc.data(), 4);
        if (!std::isfinite(*out)) return Fail("bad_value", what + " is not a finite number");
        return true;
    }

    bool NavCoordKey(const NavTarget& t, const Value& from, const char* key, const std::string& what, float* out) {
        const Value* v = from.Find(key);
        if (!v) return Fail("bad_op", what + " needs " + key);
        return NavCoord(t, v, what + ": " + key, out);
    }

    bool NavPoint(const NavTarget& t, const Value& op, const char* key, NavVertex* out) {
        const Value* p = op.Find(key);
        if (!p || p->kind() != Value::Kind::Map) return Fail("bad_op", std::string("needs ") + key + ": {\"x\":..,\"y\":..,\"z\":..}");
        return NavCoordKey(t, *p, "x", key, &out->x) && NavCoordKey(t, *p, "y", key, &out->y) && NavCoordKey(t, *p, "z", key, &out->z);
    }

    bool NavIndex(const Value& op, const char* key, int64_t* out) {
        const Value* v = op.Find(key);
        if (!v) return Fail("bad_op", std::string("needs ") + key);
        if (v->kind() == Value::Kind::Bool || !v->ToInt(out)) return Fail("bad_op", std::string(key) + " is a whole number");
        return true;
    }

    static std::string NavText(const NavVertex& v) {
        char b[128];
        snprintf(b, sizeof(b), "[%g, %g, %g]", v.x, v.y, v.z);
        return b;
    }

    static Value NavVertexValue(const NavVertex& v) {
        Value m = Value::Map();
        m.Set("x", Value::Float(v.x));
        m.Set("y", Value::Float(v.y));
        m.Set("z", Value::Float(v.z));
        return m;
    }

    static Value NavInts(const std::vector<size_t>& items) {
        Value l = Value::List();
        for (size_t i : items) l.Items().push_back(Value::Int(static_cast<int64_t>(i)));
        return l;
    }

    // How far a point lies outside the navmesh's cell (0: inside, the border counting as inside).
    static double NavOutside(const NavMesh& m, const NavVertex& p) {
        double xl, xh, yl, yh;
        if (!NavCellRange(m, &xl, &xh, &yl, &yh)) return 0;
        return std::max({0.0, xl - p.x, p.x - xh, yl - p.y, p.y - yh});
    }

    // The portals other navmeshes hold into triangles of this one.
    struct NavIncoming {
        std::string navmesh, file;
        uint32_t triangle = 0, edge = 0, link = 0, type = 0, target = 0;
    };

    static std::string LowerKey(std::string s) {
        for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return s;
    }

    // The FormIDs the links hold, as this plugin stores them: read from their own four bytes.
    static void NavFixIds(NavMesh* mesh, const SubTrace& trace, const SubView& sv) {
        for (const TraceLeaf& l : trace.leaves) {
            unsigned n = 0;
            if (!l.pattern || l.size != 4 || l.offset + 4 > sv.size) continue;
            if (std::sscanf(l.path.c_str(), "edge_links[%u].navmesh", &n) == 1 && n < mesh->edgeLinks.size() && l.path.find(".navmesh") != std::string::npos)
                mesh->edgeLinks[n].navmesh = U32(sv.data + l.offset);
            else if (std::sscanf(l.path.c_str(), "door_links[%u].door_ref", &n) == 1 && n < mesh->doorLinks.size() && l.path.find(".door_ref") != std::string::npos)
                mesh->doorLinks[n].door = U32(sv.data + l.offset);
        }
    }

    Editor::NavCache& NavIndex() {
        if (!e.navCache_) e.navCache_ = std::make_shared<Editor::NavCache>();
        return *e.navCache_;
    }

    // One navmesh of the edited plugin, read quietly (nothing in res changes), by its node: the node of a navmesh an op
    // changes is a new one, so it is read again; the others keep what was read.
    NavRec& NavOwnRec(Editor::NavCache& cache, const NodePtr& np) {
        auto it = cache.own.find(np.get());
        if (it != cache.own.end()) return it->second.rec;
        Editor::NavCache::Own o;
        o.keep = np;
        const Node& node = *np;
        o.rec.key = LowerKey(FormKey(node.formId()));
        o.rec.deleted = (node.flags() & 0x20) != 0;
        o.rec.decoded = true;
        if (!o.rec.deleted) {
            Bytes scratch;
            const uint8_t* body;
            size_t size;
            if (Document::PlainBody(node, &scratch, &body, &size)) {
                ParsedBody pb = ParseBody(body, size);
                size_t sub = SIZE_MAX;
                for (size_t i = 0; i < pb.subs.size(); ++i)
                    if (SigIs(pb.subs[i].sig, "NVNM")) {
                        sub = i;
                        break;
                    }
                if (pb.issue == BodyIssue::None && sub != SIZE_MAX) {
                    std::vector<SubTrace> traces = TraceSubs("NAVM", node.formVersion(), e.localized_, pb.subs, cat);
                    NavMesh m;
                    if (traces[sub].decoded && NavMeshFromValue(traces[sub].value, &m, nullptr)) {
                        NavFixIds(&m, traces[sub], pb.subs[sub]);
                        o.rec.known = m.exterior;
                        o.rec.gx = m.gridX, o.rec.gy = m.gridY;
                        for (size_t ti = 0; ti < m.triangles.size(); ++ti) {
                            const NavTriangle& tr = m.triangles[ti];
                            for (int k = 0; k < 3; ++k) {
                                if (!tr.EdgeIsLink(k) || tr.slot[k] >= m.edgeLinks.size()) continue;
                                const NavEdgeLink& l = m.edgeLinks[tr.slot[k]];
                                o.rec.rows.push_back({static_cast<uint32_t>(ti), static_cast<uint32_t>(k), tr.slot[k], l.type, l.triangle, LowerKey(FormKey(l.navmesh))});
                            }
                        }
                    }
                }
            }
        }
        return cache.own.emplace(np.get(), std::move(o)).first->second.rec;
    }

    void NavCollectOwn(const Node& n, uint32_t cell, std::vector<std::pair<NodePtr, uint32_t>>* out) {
        for (const auto& c : n.children) {
            if (c->isGroup) {
                const uint32_t gt = c->groupType();
                NavCollectOwn(*c, (gt == 6 || gt == 8 || gt == 9 || gt == 10) ? c->groupLabel() : cell, out);
            } else if (TypeOf(*c) == "NAVM") {
                out->push_back({c, cell});
            }
        }
    }

    // Whether a navmesh in `r`'s place can hold a portal into ours: the same cell or an orthogonal neighbour (a grid
    // not known, or no cell: yes).
    static bool NavNear(const NavMesh& ours, const std::string& ourCell, const NavRec& r) {
        if (ours.exterior) return !r.known || (std::abs(r.gx - ours.gridX) <= 1 && std::abs(r.gy - ours.gridY) <= 1);
        return !r.hasParent || ourCell.empty() || r.parentKey == ourCell;
    }

    static void NavMatch(const NavRec& r, const std::string& fileName, const std::string& display, const std::string& targetKey, const std::set<size_t>& triangles,
                         std::map<std::string, std::vector<NavIncoming>>* found) {
        for (const NavLinkRow& row : r.rows) {
            if (row.target != targetKey || !triangles.count(row.targetTri)) continue;
            NavIncoming in;
            in.navmesh = display, in.file = fileName;
            in.triangle = row.tri, in.edge = row.edge, in.link = row.slot, in.type = row.type, in.target = row.targetTri;
            (*found)[r.key].push_back(in);
        }
    }

    // A master (or load order) file, opened once for the session: its navmeshes' cells, and each navmesh's links read
    // the first time one is a candidate.
    NavFile* NavOpenFile(Editor::NavCache& cache, const std::string& name) {
        const std::string low = LowerKey(name);
        auto it = cache.files.find(low);
        if (it != cache.files.end()) return it->second.get();
        auto f = std::make_shared<NavFile>();
        f->name = name;
        const std::wstring p = e.dataDir_ + L"\\" + WidenUtf8(name);
        if (GetFileAttributesW(p.c_str()) == INVALID_FILE_ATTRIBUTES) {
            f->error = "was not found in the data folder";
        } else {
            std::string err;
            f->plugin = Plugin::Open(p, cat, &err);
            if (!f->plugin) f->error = "could not be read (" + err + ")";
            ++cache.filesOpened;
        }
        if (f->plugin) {
            for (const Record* r : f->plugin->OfType("NAVM")) {
                NavRec rec;
                rec.display = f->plugin->FormKey(r->formId);
                rec.key = LowerKey(rec.display);
                rec.deleted = (r->flags & 0x20) != 0;
                rec.hasParent = r->parent != 0;
                if (r->parent) rec.parentKey = LowerKey(f->plugin->FormKey(r->parent));
                f->recs.push_back(r);
                f->info.push_back(std::move(rec));
            }
        }
        cache.files[low] = f;
        return f.get();
    }

    void NavReadGrid(NavFile& f) {
        if (f.gridRead || !f.plugin) return;
        f.gridRead = true;
        std::map<uint32_t, std::pair<int32_t, int32_t>> grid;
        Plugin::SigFilter wantXclc = [](const std::string& s) { return s == "XCLC"; };
        for (const Record* c : f.plugin->OfType("CELL")) {
            for (const Field& fd : f.plugin->Fields(*c, nullptr, &wantXclc)) {
                int64_t x, y;
                if (fd.sig == "XCLC" && fd.value.Find("x") && fd.value.Find("y") && fd.value.Find("x")->ToInt(&x) && fd.value.Find("y")->ToInt(&y))
                    grid[c->formId] = {static_cast<int32_t>(x), static_cast<int32_t>(y)};
            }
        }
        for (size_t i = 0; i < f.recs.size(); ++i) {
            auto g = grid.find(f.recs[i]->parent);
            if (g == grid.end()) continue;
            f.info[i].known = true;
            f.info[i].gx = g->second.first, f.info[i].gy = g->second.second;
        }
    }

    // The links of one master navmesh, read once.
    void NavReadLinks(Editor::NavCache& cache, NavFile& f, size_t i) {
        NavRec& rec = f.info[i];
        if (rec.decoded) return;
        rec.decoded = true;
        ++cache.recordsRead;
        Plugin::SigFilter wantNvnm = [](const std::string& s) { return s == "NVNM"; };
        for (const Field& fd : f.plugin->Fields(*f.recs[i], nullptr, &wantNvnm)) {
            if (fd.sig != "NVNM" || fd.value.kind() != Value::Kind::Map) continue;
            const Value* tris = fd.value.Find("triangles");
            const Value* links = fd.value.Find("edge_links");
            if (!tris || !links || tris->kind() != Value::Kind::List || links->kind() != Value::Kind::List) continue;
            for (size_t ti = 0; ti < tris->Items().size(); ++ti) {
                const Value& tr = tris->Items()[ti];
                int64_t flags = 0;
                if (const Value* fl = tr.Find("flags")) fl->ToInt(&flags);
                const char* ns[3] = {"n01", "n12", "n20"};
                for (int k = 0; k < 3; ++k) {
                    int64_t slot;
                    if (!((flags >> k) & 1) || !tr.Find(ns[k]) || !tr.Find(ns[k])->ToInt(&slot)) continue;
                    if (slot < 0 || static_cast<size_t>(slot) >= links->Items().size()) continue;
                    const Value& l = links->Items()[static_cast<size_t>(slot)];
                    const Value* nm = l.Find("navmesh");
                    int64_t target = 0, type = 0;
                    if (!nm || !nm->IsString() || !l.Find("triangle") || !l.Find("triangle")->ToInt(&target)) continue;
                    if (const Value* ty = l.Find("type")) ty->ToInt(&type);
                    rec.rows.push_back({static_cast<uint32_t>(ti), static_cast<uint32_t>(k), static_cast<uint32_t>(slot), static_cast<uint32_t>(type), static_cast<uint32_t>(target), LowerKey(nm->AsString())});
                }
            }
        }
    }

    // The plugin's masters (all of them, through their own masters) and, with a load order, the plugins before it.
    std::vector<std::string> NavSearchFiles() {
        std::vector<std::string> out;
        std::set<std::string> seen;
        std::function<void(const std::string&)> add = [&](const std::string& name) {
            if (!seen.insert(LowerKey(name)).second) return;
            std::vector<std::string> sub;
            bool mg;
            std::string why;
            if (e.MasterFactsOf(name, e.dataDir_, &mg, &sub, &why)) {
                for (const std::string& s : sub) add(s);
            }
            out.push_back(name);
        };
        for (const std::string& m : e.masters_) add(m);
        if (!e.loadRank_.empty()) {
            const auto self = e.loadRank_.find(LowerKey(doc.name()));
            std::vector<std::pair<int, std::string>> before;
            for (const auto& [low, rank] : e.loadRank_)
                if (self == e.loadRank_.end() || rank < self->second) before.push_back({rank, low});
            std::sort(before.begin(), before.end());
            for (const auto& [rank, low] : before) {
                if (LowerKey(low) == LowerKey(doc.name())) continue;
                add(low);
            }
        }
        return out;
    }

    // Everything that holds a portal into a triangle of the moved navmesh: the masters (and load order) in order, then
    // this plugin as it stands; a later copy of a navmesh replaces an earlier one, a deleted one clears it. The files
    // and the navmeshes read are kept for the session (the masters do not change under it); the edited plugin's
    // navmeshes are kept by node, so an op that changes one makes the next read that one again.
    std::vector<NavIncoming> NavFindIncoming(const NavTarget& t, const std::vector<size_t>& touched) {
        std::vector<NavIncoming> out;
        Editor::NavCache& cache = NavIndex();
        const uint64_t opened0 = cache.filesOpened, read0 = cache.recordsRead;
        const std::string targetKey = LowerKey(FormKey(t.stored));
        std::set<size_t> tris(touched.begin(), touched.end());
        std::string ourCell;
        if (!t.mesh.exterior) {
            Path cell;
            if (CellOfChild(t.path, &cell)) ourCell = LowerKey(FormKey(doc.At(cell)->formId()));
        }
        std::map<std::string, std::vector<NavIncoming>> found;
        if (!e.masters_.empty() && e.dataDir_.empty()) {
            Warn("the masters' navmeshes were not searched for portals into these triangles (give --data)");
        } else if (!e.masters_.empty() || !e.loadRank_.empty()) {
            for (const std::string& name : NavSearchFiles()) {
                NavFile* f = NavOpenFile(cache, name);
                if (!f->plugin) {
                    Warn("portals into these triangles: " + name + " " + f->error + ", so its navmeshes were not searched");
                    continue;
                }
                if (t.mesh.exterior) NavReadGrid(*f);
                for (size_t i = 0; i < f->recs.size(); ++i) {
                    NavRec& r = f->info[i];
                    found[r.key].clear();  // a later copy replaces an earlier one (a deleted one clears it)
                    if (r.deleted || !NavNear(t.mesh, ourCell, r)) continue;
                    NavReadLinks(cache, *f, i);
                    NavMatch(r, f->name, r.display, targetKey, tris, &found);
                }
            }
        }
        // This plugin last, as it is now.
        std::vector<std::pair<NodePtr, uint32_t>> own;
        NavCollectOwn(doc.root(), 0, &own);
        std::set<const Node*> live;
        for (const auto& [np, cell] : own) {
            live.insert(np.get());
            NavRec& r = NavOwnRec(cache, np);
            found[r.key].clear();
            if (r.deleted) continue;
            r.hasParent = cell != 0;
            r.parentKey = cell ? LowerKey(FormKey(cell)) : std::string();
            if (!NavNear(t.mesh, ourCell, r)) continue;
            NavMatch(r, doc.name(), FormKey(np->formId()), targetKey, tris, &found);
        }
        if (cache.own.size() > live.size() * 2 + 64) {
            for (auto it = cache.own.begin(); it != cache.own.end();) it = live.count(it->first) ? std::next(it) : cache.own.erase(it);
        }
        const std::string own1 = targetKey;
        for (auto& [key, list] : found) {
            if (key == own1) continue;  // the navmesh's own links are in edge_links
            for (NavIncoming& in : list) out.push_back(in);
        }
        if (cache.filesOpened > opened0) res.counts["portal_index_files_opened"] = cache.filesOpened - opened0;
        if (cache.recordsRead > read0) res.counts["portal_index_navmeshes_read"] = cache.recordsRead - read0;
        return out;
    }

    // The rules a change of geometry is judged by. `after` is the navmesh as it will be (t.mesh is as it is);
    // `moved` the vertices whose position changed or that are new; `touched` the triangles to judge (those that use a
    // moved vertex, or that changed):
    //  - no triangle that was sound becomes degenerate (a repeated point, three points on one line, or no area seen
    //    from above): the degenerate_triangle question; none turns over: folded_triangle;
    //  - an exterior navmesh's vertices stay in their cell, the border included, or no farther out than they were:
    //    cell_crossing;
    //  - the end of a portal edge (an edge link of type 0) moves no more than 16 units across, 64 up: portal_break.
    bool NavJudge(NavTarget& t, const NavMesh& after, const std::set<uint32_t>& moved, const std::vector<size_t>& touched) {
        const NavMesh& m = t.mesh;
        const std::string& at = t.formText;
        auto badTri = [](const NavMesh& mm, const NavTriangle& tr) {
            for (uint32_t v : tr.v)
                if (v >= mm.vertices.size()) return false;  // can't be judged
            if (tr.v[0] == tr.v[1] || tr.v[1] == tr.v[2] || tr.v[0] == tr.v[2]) return true;
            const NavVertex& a = mm.vertices[tr.v[0]];
            const NavVertex& b = mm.vertices[tr.v[1]];
            const NavVertex& c = mm.vertices[tr.v[2]];
            return NavFlat(a, b, c) || NavPlanFlat(a, b, c);
        };
        auto windOf = [](const NavMesh& mm, const NavTriangle& tr) {
            for (uint32_t v : tr.v)
                if (v >= mm.vertices.size()) return 0;
            return NavWinding(mm.vertices[tr.v[0]], mm.vertices[tr.v[1]], mm.vertices[tr.v[2]]);
        };
        std::string flat, folded;
        size_t flatCount = 0, foldCount = 0;
        for (size_t ti : touched) {
            const NavTriangle& now = after.triangles[ti];
            const bool had = ti < m.triangles.size();
            const bool badAfter = badTri(after, now), badBefore = had && badTri(m, m.triangles[ti]);
            if (badAfter && !badBefore) {
                if (++flatCount <= 5) flat += (flat.empty() ? "" : ", ") + std::to_string(ti);
            } else if (had && !badAfter && !badBefore) {
                const int w0 = windOf(m, m.triangles[ti]), w1 = windOf(after, now);
                if (w0 != 0 && w1 != 0 && w0 != w1 && ++foldCount <= 5) folded += (folded.empty() ? "" : ", ") + std::to_string(ti);
            }
        }
        if (flatCount &&
            !NavAsk("degenerate_triangle", at + ": " + std::to_string(flatCount) + " triangle(s) would be degenerate (a repeated point, three points on one line, or no area seen from above): " + flat +
                                               (flatCount > 5 ? ", ..." : "")))
            return false;
        if (foldCount &&
            !NavAsk("folded_triangle", at + ": " + std::to_string(foldCount) + " triangle(s) would turn over (their points run the other way round): " + folded + (foldCount > 5 ? ", ..." : "")))
            return false;
        // The cell: out of it, or farther out than before.
        if (m.exterior) {
            double xl, xh, yl, yh;
            NavCellRange(m, &xl, &xh, &yl, &yh);
            for (uint32_t i : moved) {
                const NavVertex& p = after.vertices[i];
                const double now = NavOutside(m, p), was = i < m.vertices.size() ? NavOutside(m, m.vertices[i]) : 0.0;
                if (now == 0 || now <= was) continue;
                char b[256];
                snprintf(b, sizeof(b), "vertex %u moves to %s, outside the navmesh's cell (%d, %d) which covers x %g to %g and y %g to %g", i, NavText(p).c_str(), m.gridX, m.gridY, xl, xh, yl, yh);
                if (!NavAsk("cell_crossing", at + ": " + b)) return false;
            }
        }
        // Portals: the ends of an edge link of type 0 lie where the neighbour's edge meets them, within 16 across and 64 up.
        std::string broken;
        size_t n = 0;
        for (size_t ti : touched) {
            const NavTriangle& tr = after.triangles[ti];
            for (int k = 0; k < 3; ++k) {
                if (!tr.EdgeIsLink(k) || tr.slot[k] >= after.edgeLinks.size() || after.edgeLinks[tr.slot[k]].type != 0) continue;
                for (uint32_t v : {tr.v[k], tr.v[(k + 1) % 3]}) {
                    if (!moved.count(v) || v >= m.vertices.size() || v >= after.vertices.size()) continue;
                    const NavVertex& o = m.vertices[v];
                    const NavVertex& p = after.vertices[v];
                    const double dxy = std::hypot(static_cast<double>(p.x) - o.x, static_cast<double>(p.y) - o.y), dz = std::fabs(static_cast<double>(p.z) - o.z);
                    if (dxy <= 16 && dz <= 64) continue;
                    if (++n <= 5) {
                        char b[200];
                        snprintf(b, sizeof(b), "%striangle %zu edge %d (vertex %u moves %g across, %g up)", broken.empty() ? "" : "; ", ti, k, v, dxy, dz);
                        broken += b;
                    }
                }
            }
        }
        if (n && !NavAsk("portal_break", at + ": the portal(s) on " + broken + (n > 5 ? "; ..." : "") +
                                             " would no longer meet the neighbour's edge (the ends must lie within 16 units across and 64 up)"))
            return false;
        return true;
    }

    // Moves the vertices to the positions in `to` (index -> new position), judged by NavJudge.
    bool NavMove(const std::string& opName, NavTarget& t, const std::map<uint32_t, NavVertex>& to) {
        NavMesh& m = t.mesh;
        const std::string label = opName;
        std::set<uint32_t> moved;
        for (const auto& [i, p] : to) {
            if (i >= m.vertices.size()) return Fail("bad_index", t.formText + ": vertex " + std::to_string(i) + " does not exist (the navmesh has " + std::to_string(m.vertices.size()) + ")");
            const NavVertex& o = m.vertices[i];
            if (std::memcmp(&o, &p, sizeof(NavVertex)) != 0) moved.insert(i);
        }
        if (moved.empty()) {
            Changed(t.formText, "unchanged", "NVNM.vertices");
            return true;
        }
        const std::vector<size_t> touched = NavTrianglesUsing(m, moved);
        for (size_t ti : touched) {
            for (uint32_t v : m.triangles[ti].v) {
                if (v >= m.vertices.size())
                    return Fail("bad_geometry", t.formText + ": triangle " + std::to_string(ti) + " names vertex " + std::to_string(v) + ", past the vertex count " +
                                                    std::to_string(m.vertices.size()) + ": the geometry is broken and a vertex it uses can't be moved safely");
            }
        }
        NavMesh after = m;
        for (uint32_t i : moved) after.vertices[i] = to.at(i);
        if (!NavJudge(t, after, moved, touched)) return false;
        // Soft findings.
        for (uint32_t i : moved) {
            std::string same;
            size_t n = 0;
            for (size_t k = 0; k < m.vertices.size(); ++k) {
                if (k == i || moved.count(static_cast<uint32_t>(k))) continue;
                if (std::memcmp(&m.vertices[k], &m.vertices[i], sizeof(NavVertex)) != 0) continue;
                if (++n <= 5) same += (same.empty() ? "" : ", ") + std::to_string(k);
            }
            if (n) Warn(t.formText + ": " + std::to_string(n) + " other vertex(es) (" + same + (n > 5 ? ", ..." : "") + ") sit at vertex " + std::to_string(i) +
                        "'s old position and stay there: they are not shared with it by index");
        }
        // The write: the floats of the moved vertices, nothing else.
        Bytes data(t.b.subs[t.sub].data, t.b.subs[t.sub].data + t.b.subs[t.sub].size);
        for (uint32_t i : moved) {
            const NavVertex& p = to.at(i);
            const float c[3] = {p.x, p.y, p.z};
            for (int k = 0; k < 3; ++k) {
                const TraceLeaf* leaf = NavLeaf(t, i, "xyz"[k]);
                if (!leaf || leaf->offset + 4 > data.size()) return Fail("internal", "vertex " + std::to_string(i) + " has no value to write");
                std::memcpy(data.data() + leaf->offset, &c[k], 4);
            }
        }
        const Node& node = *doc.At(t.path);
        t.b.Replace(t.sub, std::move(data));
        PutRecord(t.path, WithBody(node, t.b));
        for (uint32_t i : moved) Changed(t.formText, label.c_str(), "NVNM.vertices[" + std::to_string(i) + "]", JsonOf(NavVertexValue(m.vertices[i])), JsonOf(NavVertexValue(to.at(i))));
        res.stale = JsonOf(NavStale(t, after, moved, touched));
        return true;
    }

    // set NVNM --raw <hex>: the whole subrecord. What does not decode (or does not read to its end) is refused
    // (not_decodable); a triangle naming a vertex the new subrecord lacks is bad_geometry; the rest is judged as the ops
    // judge a move: the vertices that differ (or are new) and the triangles that use them or differ.
    bool OpSetNavRaw(const Value& op, const Bytes& bytes) {
        NodePtr keepAlive = doc.rootPtr();
        NavTarget t;
        if (!NavLoad(op, &t)) return false;
        const SubView& old = t.b.subs[t.sub];
        if (bytes.size() == old.size && (bytes.empty() || std::memcmp(bytes.data(), old.data, bytes.size()) == 0)) {
            Changed(t.formText, "unchanged", "NVNM");
            return true;
        }
        std::vector<SubView> subs = t.b.subs;
        subs[t.sub].data = bytes.data();
        subs[t.sub].size = bytes.size();
        std::vector<SubTrace> traces = TraceSubs("NAVM", doc.At(t.path)->formVersion(), e.localized_, subs, cat);
        SubTrace& nt = traces[t.sub];
        if (!nt.decoded) return Fail("not_decodable", t.formText + ": the new NVNM does not decode (" + (nt.failure.empty() ? std::string("it does not fit the catalogue's layout") : nt.failure) + "): nothing was written");
        size_t reach = 0;
        for (const TraceLeaf& l : nt.leaves) reach = std::max(reach, l.offset + l.size);
        if (reach != bytes.size())
            return Fail("not_decodable", t.formText + ": the new NVNM does not read to its end (" + std::to_string(bytes.size() - reach) + " byte(s) trail what decodes): nothing was written");
        NavMesh after;
        std::string why;
        if (!NavMeshFromValue(nt.value, &after, &why)) return Fail("not_decodable", t.formText + ": " + why);
        NavFixIds(&after, nt, subs[t.sub]);
        for (size_t ti = 0; ti < after.triangles.size(); ++ti)
            for (uint32_t v : after.triangles[ti].v)
                if (v >= after.vertices.size())
                    return Fail("bad_geometry", t.formText + ": triangle " + std::to_string(ti) + " of the new NVNM names vertex " + std::to_string(v) + ", past its vertex count " +
                                                    std::to_string(after.vertices.size()));
        const NavMesh& m = t.mesh;
        std::set<uint32_t> moved;
        for (uint32_t i = 0; i < after.vertices.size(); ++i)
            if (i >= m.vertices.size() || std::memcmp(&m.vertices[i], &after.vertices[i], sizeof(NavVertex)) != 0) moved.insert(i);
        std::set<size_t> touchedSet;
        for (size_t ti : NavTrianglesUsing(after, moved)) touchedSet.insert(ti);
        for (size_t ti = 0; ti < after.triangles.size(); ++ti) {
            if (ti >= m.triangles.size()) {
                touchedSet.insert(ti);
                continue;
            }
            const NavTriangle& a = m.triangles[ti];
            const NavTriangle& b = after.triangles[ti];
            if (std::memcmp(a.v, b.v, sizeof(a.v)) != 0 || std::memcmp(a.slot, b.slot, sizeof(a.slot)) != 0 || a.flags != b.flags) touchedSet.insert(ti);
        }
        const std::vector<size_t> touched(touchedSet.begin(), touchedSet.end());
        if (!NavJudge(t, after, moved, touched)) return false;
        const Node& node = *doc.At(t.path);
        t.b.Replace(t.sub, Bytes(bytes));
        PutRecord(t.path, WithBody(node, t.b));
        Changed(t.formText, "set", "NVNM", "raw, " + std::to_string(old.size) + " bytes", "raw, " + std::to_string(bytes.size()) + " bytes");
        if (!moved.empty() || !touched.empty()) res.stale = JsonOf(NavStale(t, after, moved, touched));
        return true;
    }

    // set NVNM.triangles[i].v0 / v1 / v2: the same judgment as a vertex move (a repeated point, a flat triangle, one
    // turned over), and the index must name a vertex the navmesh has (bad_geometry).
    bool OpSetNavTriangle(const Value& op, const std::string& inner) {
        NodePtr keepAlive = doc.rootPtr();
        NavTarget t;
        if (!NavLoad(op, &t)) return false;
        unsigned long index = 0;
        int corner = -1, consumed = 0;
        const bool one = std::sscanf(inner.c_str(), "triangles[%lu].v%d%n", &index, &corner, &consumed) == 2 && static_cast<size_t>(consumed) == inner.size() && corner >= 0 && corner <= 2;
        if (!one)
            return Fail("bad_op", "NVNM." + inner + ": a triangle's vertex indices are set one at a time (NVNM.triangles[i].v0, .v1, .v2)");
        if (op.Find("raw")) return Fail("bad_op", "a triangle's vertex index is set by value, not raw bytes");
        const Value* val = op.Find("value");
        if (!val) return Fail("bad_op", "set needs value");
        if (index >= t.mesh.triangles.size())
            return Fail("bad_index", t.formText + ": triangle " + std::to_string(index) + " does not exist (the navmesh has " + std::to_string(t.mesh.triangles.size()) + ")");
        int64_t v;
        // A whole number, as JSON or as text ("16", "0x10": every integer reads text alike).
        bool number = false;
        if (val->IsString()) {
            number = !val->AsString().empty() && NumberTextOf(val->AsString(), &v);
        } else {
            number = val->kind() != Value::Kind::Bool && val->ToInt(&v);
        }
        if (!number || v < 0 || v > 0xFFFF) return Fail("bad_value", "NVNM." + inner + " is a whole number from 0 to 65535");
        if (static_cast<size_t>(v) >= t.mesh.vertices.size())
            return Fail("bad_geometry", t.formText + ": vertex " + std::to_string(v) + " does not exist (the navmesh has " + std::to_string(t.mesh.vertices.size()) + ")");
        if (t.mesh.triangles[index].v[corner] == static_cast<uint32_t>(v)) {
            Changed(t.formText, "unchanged", "NVNM." + inner);
            return true;
        }
        NavMesh after = t.mesh;
        after.triangles[index].v[corner] = static_cast<uint32_t>(v);
        std::set<uint32_t> verts(after.triangles[index].v, after.triangles[index].v + 3);
        verts.insert(t.mesh.triangles[index].v[corner]);
        const std::vector<size_t> touched = {static_cast<size_t>(index)};
        if (!NavJudge(t, after, std::set<uint32_t>(), touched)) return false;
        const TraceLeaf* leaf = nullptr;
        const std::string want = "triangles[" + std::to_string(index) + "].v" + std::to_string(corner);
        for (const TraceLeaf& l : t.trace.leaves)
            if (l.pattern && l.size == 2 && l.path == want) leaf = &l;
        if (!leaf) return Fail("internal", "triangle " + std::to_string(index) + " has no vertex index to write");
        Bytes data(t.b.subs[t.sub].data, t.b.subs[t.sub].data + t.b.subs[t.sub].size);
        data[leaf->offset] = static_cast<uint8_t>(v & 0xFF);
        data[leaf->offset + 1] = static_cast<uint8_t>(v >> 8);
        const Node& node = *doc.At(t.path);
        t.b.Replace(t.sub, std::move(data));
        PutRecord(t.path, WithBody(node, t.b));
        Changed(t.formText, "set", "NVNM." + inner, std::to_string(t.mesh.triangles[index].v[corner]), std::to_string(v));
        res.stale = JsonOf(NavStale(t, after, verts, touched));
        return true;
    }

    // The neighbour cells of a border a moved vertex lies on (within 8 units, as the portal band is), at its old
    // or new position: orthogonal, as portals only join those.
    Value NavNeighbourCells(const NavMesh& m, const NavMesh& after, const std::set<uint32_t>& moved) {
        Value cells = Value::List();
        double xl, xh, yl, yh;
        if (!NavCellRange(m, &xl, &xh, &yl, &yh)) return cells;
        struct Side {
            const char* name;
            int dx, dy;
        };
        const Side sides[4] = {{"east", 1, 0}, {"west", -1, 0}, {"north", 0, 1}, {"south", 0, -1}};
        bool hit[4] = {false, false, false, false};
        for (uint32_t i : moved) {
            // Each mesh is indexed by its own vertices: a raw set can give the new one more (or fewer) than the old one had, and
            // a vertex that exists in one only is a place in that mesh only.
            for (const NavMesh* mesh : {&m, &after}) {
                if (i >= mesh->vertices.size()) continue;
                const NavVertex* p = &mesh->vertices[i];
                hit[0] = hit[0] || std::fabs(p->x - xh) < 8.0;
                hit[1] = hit[1] || std::fabs(p->x - xl) < 8.0;
                hit[2] = hit[2] || std::fabs(p->y - yh) < 8.0;
                hit[3] = hit[3] || std::fabs(p->y - yl) < 8.0;
            }
        }
        for (int k = 0; k < 4; ++k) {
            if (!hit[k]) continue;
            Value c = Value::Map();
            c.Set("side", Value::Str(sides[k].name));
            Value g = Value::List();
            g.Items().push_back(Value::Int(m.gridX + sides[k].dx));
            g.Items().push_back(Value::Int(m.gridY + sides[k].dy));
            c.Set("grid", std::move(g));
            cells.Items().push_back(std::move(c));
        }
        return cells;
    }

    Value NavStale(const NavTarget& t, const NavMesh& after, const std::set<uint32_t>& moved, const std::vector<size_t>& touched) {
        Value s = Value::Map();
        s.Set("form", Value::Str(FormKey(t.stored)));
        Value mv = Value::List();
        for (uint32_t i : moved) mv.Items().push_back(Value::Int(i));
        s.Set("moved_vertices", std::move(mv));
        s.Set("triangles", NavInts(touched));
        // The triangle grid: its bounds and cells were made from the old positions.
        Value grid = Value::Map();
        grid.Set("stale", Value::Bool(true));
        float lo[3] = {0, 0, 0}, hi[3] = {0, 0, 0};
        bool changed = true;
        if (NavUsedBounds(after, lo, hi)) {
            changed = false;
            for (int k = 0; k < 3; ++k) changed = changed || lo[k] != after.boundsMin[k] || hi[k] != after.boundsMax[k];
        }
        grid.Set("bounds_changed", Value::Bool(changed));
        grid.Set("triangles", NavInts(touched));
        s.Set("grid", std::move(grid));
        // Edge links on edges that touch a moved vertex.
        Value links = Value::List();
        std::set<std::string> neighbours;
        for (size_t ti : touched) {
            const NavTriangle& tr = after.triangles[ti];
            for (int e = 0; e < 3; ++e) {
                if (!tr.EdgeIsLink(e)) continue;
                if (!moved.count(tr.v[e]) && !moved.count(tr.v[(e + 1) % 3])) continue;
                Value l = Value::Map();
                l.Set("triangle", Value::Int(static_cast<int64_t>(ti)));
                l.Set("edge", Value::Int(e));
                l.Set("link", Value::Int(tr.slot[e]));
                if (tr.slot[e] < after.edgeLinks.size()) {
                    const NavEdgeLink& el = after.edgeLinks[tr.slot[e]];
                    l.Set("type", Value::Int(el.type));
                    l.Set("navmesh", Value::Str(FormKey(el.navmesh)));
                    l.Set("target_triangle", Value::Int(el.triangle));
                    neighbours.insert(FormKey(el.navmesh));
                }
                links.Items().push_back(std::move(l));
            }
        }
        s.Set("edge_links", std::move(links));
        // Portals other navmeshes hold into the triangles that use a moved vertex.
        Value incoming = Value::List();
        for (const NavIncoming& in : NavFindIncoming(t, touched)) {
            Value l = Value::Map();
            l.Set("navmesh", Value::Str(in.navmesh));
            l.Set("file", Value::Str(in.file));
            l.Set("triangle", Value::Int(in.triangle));
            l.Set("edge", Value::Int(in.edge));
            l.Set("link", Value::Int(in.link));
            l.Set("type", Value::Int(in.type));
            l.Set("target_triangle", Value::Int(in.target));
            incoming.Items().push_back(std::move(l));
            neighbours.insert(in.navmesh);
        }
        s.Set("incoming_links", std::move(incoming));
        // Door links on a triangle that uses a moved vertex.
        Value doors = Value::List();
        for (size_t k = 0; k < after.doorLinks.size(); ++k) {
            if (!std::binary_search(touched.begin(), touched.end(), static_cast<size_t>(after.doorLinks[k].triangle))) continue;
            Value d = Value::Map();
            d.Set("index", Value::Int(static_cast<int64_t>(k)));
            d.Set("triangle", Value::Int(after.doorLinks[k].triangle));
            d.Set("door", Value::Str(FormKey(after.doorLinks[k].door)));
            doors.Items().push_back(std::move(d));
        }
        s.Set("door_links", std::move(doors));
        // The navmesh's entry in the navmesh info map (NAVI.NVMI): its average position is of every vertex; its edge
        // and door links, and the island bounds, are of the geometry; the neighbours' entries list this navmesh; a
        // border vertex touches the cell across it.
        Value navi = Value::Map();
        navi.Set("navmesh", Value::Str(FormKey(t.stored)));
        navi.Set("entry", Value::Str("NVMI"));
        Value fields = Value::List();
        for (const char* f : {"approx_x", "approx_y", "approx_z", "edge_links", "door_links", "island_data"}) fields.Items().push_back(Value::Str(f));
        navi.Set("fields", std::move(fields));
        Value nb = Value::List();
        for (const std::string& n : neighbours) nb.Items().push_back(Value::Str(n));
        navi.Set("neighbours", std::move(nb));
        navi.Set("neighbour_cells", NavNeighbourCells(t.mesh, after, moved));
        s.Set("navi", std::move(navi));
        return s;
    }

    bool OpMoveVertex(const Value& op) {
        NodePtr keepAlive = doc.rootPtr();
        NavTarget t;
        if (!NavLoad(op, &t)) return false;
        int64_t index;
        if (!NavIndex(op, "index", &index)) return false;
        if (index < 0 || static_cast<size_t>(index) >= t.mesh.vertices.size())
            return Fail("bad_index", t.formText + ": vertex " + std::to_string(index) + " does not exist (the navmesh has " + std::to_string(t.mesh.vertices.size()) + ")");
        NavVertex p;
        if (!NavCoordKey(t, op, "x", "move-vertex", &p.x) || !NavCoordKey(t, op, "y", "move-vertex", &p.y) || !NavCoordKey(t, op, "z", "move-vertex", &p.z)) return false;
        return NavMove("move-vertex", t, {{static_cast<uint32_t>(index), p}});
    }

    // set of NVNM.vertices[i], or its .x / .y / .z: the same guards and report as move-vertex. A value for the whole
    // vertex may name some of x, y, z (the others stay).
    bool OpSetNavVertex(const Value& op, const std::string& inner) {
        NodePtr keepAlive = doc.rootPtr();
        NavTarget t;
        if (!NavLoad(op, &t)) return false;
        unsigned long index = 0;
        char axis = 0;
        int consumed = 0;
        const bool whole = std::sscanf(inner.c_str(), "vertices[%lu]%n", &index, &consumed) == 1 && static_cast<size_t>(consumed) == inner.size();
        const bool one = !whole && std::sscanf(inner.c_str(), "vertices[%lu].%c%n", &index, &axis, &consumed) == 2 && static_cast<size_t>(consumed) == inner.size() &&
                         (axis == 'x' || axis == 'y' || axis == 'z');
        if (!whole && !one)
            return Fail("bad_op", "NVNM." + inner + ": vertices are set one at a time (NVNM.vertices[i], or its .x / .y / .z), or with move-vertex, move-edge, snap-edge-to-cell-border");
        if (op.Find("raw")) return Fail("bad_op", "a vertex is set by value (or move-vertex), not raw bytes");
        const Value* val = op.Find("value");
        if (!val) return Fail("bad_op", "set needs value");
        if (index >= t.mesh.vertices.size())
            return Fail("bad_index", t.formText + ": vertex " + std::to_string(index) + " does not exist (the navmesh has " + std::to_string(t.mesh.vertices.size()) + ")");
        NavVertex p = t.mesh.vertices[index];
        if (one) {
            float* c = axis == 'x' ? &p.x : axis == 'y' ? &p.y : &p.z;
            if (!NavCoord(t, val, std::string("NVNM.") + inner, c)) return false;
        } else {
            if (val->kind() != Value::Kind::Map) return Fail("bad_value", "a vertex is {\"x\":..,\"y\":..,\"z\":..}");
            for (const auto& kv : val->Members()) {
                if (kv.first != "x" && kv.first != "y" && kv.first != "z") return Fail("bad_value", "a vertex has x, y and z, not " + kv.first);
            }
            for (const char* k : {"x", "y", "z"}) {
                if (!val->Find(k)) continue;
                float* c = k[0] == 'x' ? &p.x : k[0] == 'y' ? &p.y : &p.z;
                if (!NavCoordKey(t, *val, k, "NVNM." + inner, c)) return false;
            }
        }
        return NavMove("set", t, {{static_cast<uint32_t>(index), p}});
    }

    // The triangle and edge an op names, and the two vertex indices of the edge (edge e runs from vertex e to e + 1).
    bool NavEdgeOf(const Value& op, const NavTarget& t, size_t* tri, int* edge, uint32_t* a, uint32_t* b) {
        int64_t ti, e;
        if (!NavIndex(op, "triangle", &ti) || !NavIndex(op, "edge", &e)) return false;
        if (ti < 0 || static_cast<size_t>(ti) >= t.mesh.triangles.size())
            return Fail("bad_index", t.formText + ": triangle " + std::to_string(ti) + " does not exist (the navmesh has " + std::to_string(t.mesh.triangles.size()) + ")");
        if (e < 0 || e > 2) return Fail("bad_index", "edge is 0, 1 or 2 (edge e runs from the triangle's vertex e to vertex e + 1)");
        const NavTriangle& tr = t.mesh.triangles[static_cast<size_t>(ti)];
        *tri = static_cast<size_t>(ti), *edge = static_cast<int>(e);
        *a = tr.v[e], *b = tr.v[(e + 1) % 3];
        if (*a >= t.mesh.vertices.size() || *b >= t.mesh.vertices.size())
            return Fail("bad_geometry", t.formText + ": triangle " + std::to_string(ti) + " names a vertex past the vertex count (" + std::to_string(t.mesh.vertices.size()) + ")");
        if (*a == *b) return Fail("bad_geometry", t.formText + ": the two ends of edge " + std::to_string(e) + " of triangle " + std::to_string(ti) + " are one vertex (" + std::to_string(*a) + ")");
        return true;
    }

    bool OpMoveEdge(const Value& op) {
        NodePtr keepAlive = doc.rootPtr();
        NavTarget t;
        if (!NavLoad(op, &t)) return false;
        NavVertex pa, pb;
        if (!NavPoint(t, op, "a", &pa) || !NavPoint(t, op, "b", &pb)) return false;
        size_t tri;
        int edge;
        uint32_t va, vb;
        if (!NavEdgeOf(op, t, &tri, &edge, &va, &vb)) return false;
        return NavMove("move-edge", t, {{va, pa}, {vb, pb}});
    }

    // An open edge that faces a border goes onto it. Faces: of the four cell lines (x and y of the navmesh's cell) take
    // the one both end points are nearest to, by the larger of their two distances (ties: one the edge faces, then
    // east, west, north, south); the edge runs along that line (more along than across), runs the way the cell's
    // interior is on its left (east: northward, west: southward, north: westward, south: eastward), and the third
    // point of its triangle lies strictly on the inner side of the line. Otherwise not_border_edge. Both ends take the
    // line's coordinate, the other two stay.
    bool OpSnapEdge(const Value& op) {
        NodePtr keepAlive = doc.rootPtr();
        NavTarget t;
        if (!NavLoad(op, &t)) return false;
        size_t tri;
        int edge;
        uint32_t va, vb;
        if (!NavEdgeOf(op, t, &tri, &edge, &va, &vb)) return false;
        if (!t.mesh.exterior) return Fail("not_exterior", t.formText + " is an interior navmesh: it has no cell lines (cells are 4096 units wide, exterior only)");
        const NavTriangle& tr = t.mesh.triangles[tri];
        if (!tr.EdgeIsOpen(edge))
            return Fail("edge_not_open", t.formText + ": edge " + std::to_string(edge) + " of triangle " + std::to_string(tri) +
                                             (tr.EdgeIsLink(edge) ? " is an edge link" : " has a neighbour triangle") + ": only an open edge goes to the border");
        const uint32_t vc = tr.v[(edge + 2) % 3];
        if (vc >= t.mesh.vertices.size()) return Fail("bad_geometry", t.formText + ": triangle " + std::to_string(tri) + " names a vertex past the vertex count");
        double xl, xh, yl, yh;
        NavCellRange(t.mesh, &xl, &xh, &yl, &yh);
        const NavVertex& a = t.mesh.vertices[va];
        const NavVertex& b = t.mesh.vertices[vb];
        const NavVertex& c = t.mesh.vertices[vc];
        struct Line {
            int axis;
            double at;
            int inner;  // the inner side is below (-1) or above (+1) the line
            int runs;   // the edge must run toward larger (+1) or smaller (-1) along-coordinates
            const char* name;
        };
        const Line lines[4] = {{0, xh, -1, +1, "east (x)"}, {0, xl, +1, -1, "west (x)"}, {1, yh, -1, -1, "north (y)"}, {1, yl, +1, +1, "south (y)"}};
        int best = -1;
        double bestCost = 0;
        bool bestFaces = false;
        for (int k = 0; k < 4; ++k) {
            const int ax = lines[k].axis, al = 1 - ax;
            auto co = [&](const NavVertex& v, int i) { return i == 0 ? v.x : v.y; };
            const double cost = std::max(std::fabs(co(a, ax) - lines[k].at), std::fabs(co(b, ax) - lines[k].at));
            const double along = static_cast<double>(co(b, al)) - co(a, al), across = static_cast<double>(co(b, ax)) - co(a, ax);
            const bool faces = std::fabs(along) > std::fabs(across) && (along > 0 ? 1 : -1) == lines[k].runs &&
                               (lines[k].inner < 0 ? co(c, ax) < lines[k].at : co(c, ax) > lines[k].at);
            if (best < 0 || cost < bestCost || (cost == bestCost && faces && !bestFaces)) best = k, bestCost = cost, bestFaces = faces;
        }
        if (!bestFaces)
            return Fail("not_border_edge", t.formText + ": edge " + std::to_string(edge) + " of triangle " + std::to_string(tri) + " does not face the " + lines[best].name + " line " +
                                               std::to_string(lines[best].at) + ", the one it is nearest to: it must run along the line, with its triangle on the cell's inner side, " +
                                               "the cell's interior on its left (the way a border edge runs, as portals are matched)");
        if (bestCost > 64 &&
            !NavAsk("too_far", t.formText + ": the nearest cell line (" + std::string(lines[best].name) + " " + std::to_string(lines[best].at) + ") is " + std::to_string(bestCost) +
                                   " units from the edge's farther end: this edge is not near a border (64 is the most)"))
            return false;
        NavVertex na = a, nb = b;
        if (lines[best].axis == 0) na.x = nb.x = static_cast<float>(lines[best].at);
        else na.y = nb.y = static_cast<float>(lines[best].at);
        return NavMove("snap-edge-to-cell-border", t, {{va, na}, {vb, nb}});
    }
