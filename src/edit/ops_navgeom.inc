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
            names.push_back(f->AsString());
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
        // The FormIDs the links hold, as this plugin stores them: read from their own four bytes.
        const SubView& sv = t->b.subs[t->sub];
        for (const TraceLeaf& l : t->trace.leaves) {
            unsigned n = 0;
            if (!l.pattern || l.size != 4 || l.offset + 4 > sv.size) continue;
            if (std::sscanf(l.path.c_str(), "edge_links[%u].navmesh", &n) == 1 && n < t->mesh.edgeLinks.size() && l.path.find(".navmesh") != std::string::npos)
                t->mesh.edgeLinks[n].navmesh = U32(sv.data + l.offset);
            else if (std::sscanf(l.path.c_str(), "door_links[%u].door_ref", &n) == 1 && n < t->mesh.doorLinks.size() && l.path.find(".door_ref") != std::string::npos)
                t->mesh.doorLinks[n].door = U32(sv.data + l.offset);
        }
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

    // Every navmesh of `p` (a plugin as a Plugin reads it) with an edge link whose target is `targetKey` at one of
    // `triangles`, by link order. Only navmeshes in the cell or an orthogonal neighbour are read (an interior one: the
    // same cell); `ours` is the cell of the moved navmesh (exterior grid, or the parent cell's key; unknown: all).
    void NavScanFile(const Plugin& p, const std::string& targetKey, const std::set<size_t>& triangles, const NavMesh& mesh, const std::string& ourCell,
                     std::map<std::string, std::vector<NavIncoming>>* found) {
        std::map<uint32_t, std::pair<int32_t, int32_t>> grid;
        if (mesh.exterior) {
            Plugin::SigFilter wantXclc = [](const std::string& s) { return s == "XCLC"; };
            for (const Record* c : p.OfType("CELL")) {
                for (const Field& f : p.Fields(*c, nullptr, &wantXclc)) {
                    int64_t x, y;
                    if (f.sig == "XCLC" && f.value.Find("x") && f.value.Find("y") && f.value.Find("x")->ToInt(&x) && f.value.Find("y")->ToInt(&y))
                        grid[c->formId] = {static_cast<int32_t>(x), static_cast<int32_t>(y)};
                }
            }
        }
        Plugin::SigFilter wantNvnm = [](const std::string& s) { return s == "NVNM"; };
        for (const Record* r : p.OfType("NAVM")) {
            if (r->flags & 0x20) continue;
            const std::string key = p.FormKey(r->formId);
            // Replaces what an earlier file said of this navmesh (a later copy wins).
            (*found)[LowerKey(key)].clear();
            if (r->parent) {
                if (mesh.exterior) {
                    auto g = grid.find(r->parent);
                    if (g != grid.end() && (std::abs(g->second.first - mesh.gridX) > 1 || std::abs(g->second.second - mesh.gridY) > 1)) continue;
                } else if (!ourCell.empty() && LowerKey(p.FormKey(r->parent)) != ourCell) {
                    continue;
                }
            }
            for (const Field& f : p.Fields(*r, nullptr, &wantNvnm)) {
                if (f.sig != "NVNM" || f.value.kind() != Value::Kind::Map) continue;
                const Value* tris = f.value.Find("triangles");
                const Value* links = f.value.Find("edge_links");
                if (!tris || !links || tris->kind() != Value::Kind::List || links->kind() != Value::Kind::List) continue;
                for (size_t ti = 0; ti < tris->Items().size(); ++ti) {
                    const Value& tr = tris->Items()[ti];
                    int64_t flags = 0;
                    if (const Value* fl = tr.Find("flags")) fl->ToInt(&flags);
                    const char* ns[3] = {"n01", "n12", "n20"};
                    for (int e = 0; e < 3; ++e) {
                        int64_t slot;
                        if (!((flags >> e) & 1) || !tr.Find(ns[e]) || !tr.Find(ns[e])->ToInt(&slot)) continue;
                        if (slot < 0 || static_cast<size_t>(slot) >= links->Items().size()) continue;
                        const Value& l = links->Items()[static_cast<size_t>(slot)];
                        const Value* nm = l.Find("navmesh");
                        int64_t target = 0, type = 0;
                        if (!nm || !nm->IsString() || LowerKey(nm->AsString()) != targetKey) continue;
                        if (!l.Find("triangle") || !l.Find("triangle")->ToInt(&target) || !triangles.count(static_cast<size_t>(target))) continue;
                        if (const Value* ty = l.Find("type")) ty->ToInt(&type);
                        NavIncoming in;
                        in.navmesh = key, in.file = p.name();
                        in.triangle = static_cast<uint32_t>(ti), in.edge = static_cast<uint32_t>(e), in.link = static_cast<uint32_t>(slot);
                        in.type = static_cast<uint32_t>(type), in.target = static_cast<uint32_t>(target);
                        (*found)[LowerKey(key)].push_back(in);
                    }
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

    // Everything that holds a portal into a triangle of the moved navmesh: this plugin as it stands, then the masters
    // (and load order) in order, a later copy of a navmesh replacing an earlier one.
    std::vector<NavIncoming> NavFindIncoming(const NavTarget& t, const std::vector<size_t>& touched) {
        std::vector<NavIncoming> out;
        const std::string targetKey = LowerKey(FormKey(t.stored));
        std::set<size_t> tris(touched.begin(), touched.end());
        std::string ourCell;
        if (!t.mesh.exterior) {
            Path cell;
            if (CellOfChild(t.path, &cell)) ourCell = LowerKey(FormKey(doc.At(cell)->formId()));
        }
        std::map<std::string, std::vector<NavIncoming>> found;
        const std::string own = LowerKey(FormKey(t.stored));
        std::string err;
        bool searchedMasters = true;
        if (!e.masters_.empty() && e.dataDir_.empty()) searchedMasters = false;
        if (searchedMasters) {
            for (const std::string& name : NavSearchFiles()) {
                const std::wstring p = e.dataDir_ + L"\\" + WidenUtf8(name);
                if (GetFileAttributesW(p.c_str()) == INVALID_FILE_ATTRIBUTES) {
                    Warn("portals into these triangles: " + name + " was not found in the data folder, so its navmeshes were not searched");
                    continue;
                }
                auto plugin = Plugin::Open(p, cat, &err);
                if (!plugin) {
                    Warn("portals into these triangles: " + name + " could not be read (" + err + ")");
                    continue;
                }
                NavScanFile(*plugin, targetKey, tris, t.mesh, ourCell, &found);
            }
        } else {
            Warn("the masters' navmeshes were not searched for portals into these triangles (give --data)");
        }
        // This plugin last, as it is now.
        Bytes bytes;
        if (doc.Serialize(&bytes)) {
            auto plugin = Plugin::FromMemory(bytes.data(), bytes.size(), doc.name(), cat, &err);
            if (plugin) NavScanFile(*plugin, targetKey, tris, t.mesh, ourCell, &found);
        }
        for (auto& [key, list] : found) {
            if (key == own) continue;  // the navmesh's own links are in edge_links
            for (NavIncoming& in : list) out.push_back(in);
        }
        return out;
    }

    // Moves the vertices to the positions in `to` (index -> new position). The rules, in this order:
    //  - every triangle that uses a moved vertex names vertices the navmesh has (bad_geometry);
    //  - no triangle that was sound becomes degenerate (a repeated point, three points on one line, or no area seen
    //    from above): the degenerate_triangle question; none turns over: folded_triangle;
    //  - an exterior navmesh's vertices stay in their cell, the border included, or no farther out than they were:
    //    cell_crossing;
    //  - the end of a portal edge (an edge link of type 0) moves no more than 16 units across, 64 up: portal_break.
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
        auto at = [&](uint32_t i, bool after) -> NavVertex {
            if (after && moved.count(i)) return to.at(i);
            return m.vertices[i];
        };
        // Degenerate and folded triangles that were not before.
        std::string flat, folded;
        size_t flatCount = 0, foldCount = 0;
        for (size_t ti : touched) {
            const NavTriangle& tr = m.triangles[ti];
            auto bad = [&](bool after) {
                const NavVertex a = at(tr.v[0], after), b = at(tr.v[1], after), c = at(tr.v[2], after);
                return tr.v[0] == tr.v[1] || tr.v[1] == tr.v[2] || tr.v[0] == tr.v[2] || NavFlat(a, b, c) || NavPlanFlat(a, b, c);
            };
            const bool badAfter = bad(true), badBefore = bad(false);
            if (badAfter && !badBefore) {
                if (++flatCount <= 5) flat += (flat.empty() ? "" : ", ") + std::to_string(ti);
            } else if (!badAfter && !badBefore) {
                const int w0 = NavWinding(at(tr.v[0], false), at(tr.v[1], false), at(tr.v[2], false));
                const int w1 = NavWinding(at(tr.v[0], true), at(tr.v[1], true), at(tr.v[2], true));
                if (w0 != 0 && w1 != 0 && w0 != w1 && ++foldCount <= 5) folded += (folded.empty() ? "" : ", ") + std::to_string(ti);
            }
        }
        if (flatCount &&
            !NavAsk("degenerate_triangle", t.formText + ": " + std::to_string(flatCount) + " triangle(s) would be degenerate (a repeated point, three points on one line, or no area seen from above): " + flat +
                                               (flatCount > 5 ? ", ..." : "")))
            return false;
        if (foldCount &&
            !NavAsk("folded_triangle", t.formText + ": " + std::to_string(foldCount) + " triangle(s) would turn over (their points run the other way round): " + folded +
                                           (foldCount > 5 ? ", ..." : "")))
            return false;
        // The cell: out of it, or farther out than before.
        if (m.exterior) {
            double xl, xh, yl, yh;
            NavCellRange(m, &xl, &xh, &yl, &yh);
            for (uint32_t i : moved) {
                const NavVertex& p = to.at(i);
                const double now = NavOutside(m, p), was = NavOutside(m, m.vertices[i]);
                if (now == 0 || now <= was) continue;
                char b[256];
                snprintf(b, sizeof(b), "vertex %u moves to %s, outside the navmesh's cell (%d, %d) which covers x %g to %g and y %g to %g", i, NavText(p).c_str(),
                         m.gridX, m.gridY, xl, xh, yl, yh);
                if (!NavAsk("cell_crossing", t.formText + ": " + b)) return false;
            }
        }
        // Portals: the ends of an edge link of type 0 lie where the neighbour's edge meets them, within 16 across and 64 up.
        {
            std::string broken;
            size_t n = 0;
            for (size_t ti : touched) {
                const NavTriangle& tr = m.triangles[ti];
                for (int e = 0; e < 3; ++e) {
                    if (!tr.EdgeIsLink(e) || tr.slot[e] >= m.edgeLinks.size() || m.edgeLinks[tr.slot[e]].type != 0) continue;
                    for (uint32_t v : {tr.v[e], tr.v[(e + 1) % 3]}) {
                        if (!moved.count(v)) continue;
                        const NavVertex& o = m.vertices[v];
                        const NavVertex& p = to.at(v);
                        const double dxy = std::hypot(static_cast<double>(p.x) - o.x, static_cast<double>(p.y) - o.y), dz = std::fabs(static_cast<double>(p.z) - o.z);
                        if (dxy <= 16 && dz <= 64) continue;
                        if (++n <= 5) {
                            char b[200];
                            snprintf(b, sizeof(b), "%striangle %zu edge %d (vertex %u moves %g across, %g up)", broken.empty() ? "" : "; ", ti, e, v, dxy, dz);
                            broken += b;
                        }
                    }
                }
            }
            if (n && !NavAsk("portal_break", t.formText + ": the portal(s) on " + broken + (n > 5 ? "; ..." : "") +
                                                 " would no longer meet the neighbour's edge (the ends must lie within 16 units across and 64 up)"))
                return false;
        }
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
        // What is stale now.
        NavMesh after = m;
        for (uint32_t i : moved) after.vertices[i] = to.at(i);
        res.stale = JsonOf(NavStale(t, after, moved, touched));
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
            for (const NavVertex* p : {&m.vertices[i], &after.vertices[i]}) {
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
