    // --- navmesh geometry ----------------------------------------------------------------------------------------------
    // Included inside Editor::Impl (ops.cpp). move-vertex, move-edge and snap-edge-to-cell-border change the position
    // of vertices of a NAVM's NVNM, in place: the floats of those vertices are the only bytes that change. Triangles
    // hold vertex indices, so a vertex moves for every triangle that uses it. Each op keeps the geometry sound (see
    // NavMove) and reports, as res.stale (JSON), the data derived from the geometry that is now out of date: the grid,
    // the edge links and door links touching the vertices, and the NAVI entry. It rebuilds none of them.

    struct NavTarget {
        Path path;
        uint32_t stored = 0;
        std::string formText;
        OwnedBody b;
        size_t sub = 0;
        SubTrace trace;
        NavMesh mesh;
    };

    bool NavLoad(const Value& op, NavTarget* t) {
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

    // A coordinate: a number that a float32 holds.
    bool NavCoord(const Value& from, const char* key, const std::string& what, float* out) {
        const Value* v = from.Find(key);
        if (!v) return Fail("bad_op", what + " needs " + key);
        double d;
        int64_t i;
        if (v->kind() == Value::Kind::Float) d = v->AsFloat();
        else if (v->kind() != Value::Kind::Bool && v->ToInt(&i)) d = static_cast<double>(i);
        else return Fail("bad_value", what + ": " + key + " is not a finite number");
        if (!std::isfinite(d) || std::fabs(d) > 3.4028234663852886e38)
            return Fail("bad_value", what + ": " + key + " is not a finite number a float32 holds (no NaN, no infinity)");
        *out = static_cast<float>(d);
        return true;
    }

    bool NavPoint(const Value& op, const char* key, NavVertex* out) {
        const Value* p = op.Find(key);
        if (!p || p->kind() != Value::Kind::Map) return Fail("bad_op", std::string("needs ") + key + ": {\"x\":..,\"y\":..,\"z\":..}");
        return NavCoord(*p, "x", key, &out->x) && NavCoord(*p, "y", key, &out->y) && NavCoord(*p, "z", key, &out->z);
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

    // The leaf of one coordinate of one vertex.
    const TraceLeaf* NavLeaf(const NavTarget& t, size_t vertex, char axis) {
        const std::string want = "vertices[" + std::to_string(vertex) + "]." + std::string(1, axis);
        for (const TraceLeaf& l : t.trace.leaves)
            if (l.pattern && l.size == 4 && l.path == want) return &l;
        return nullptr;
    }

    // Moves the vertices to the positions in `to` (index -> new position). The rules, in this order:
    //  - every triangle that uses a moved vertex names vertices the navmesh has (bad_geometry);
    //  - no triangle that was sound becomes degenerate (repeats a point, or is flat): degenerate_triangle, force writes
    //    it with a warning;
    //  - an exterior navmesh's vertices stay in its cell, the border included: else the cell_crossing question
    //    (confirm it, or force).
    // Winding flips, and vertices of this navmesh left at a moved vertex's old position, are warnings.
    bool NavMove(const std::string& opName, NavTarget& t, const std::map<uint32_t, NavVertex>& to, bool force) {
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
            if (after) {
                auto it = to.find(i);
                if (it != to.end() && moved.count(i)) return it->second;
            }
            return m.vertices[i];
        };
        // Degenerate triangles that were not before.
        std::string flat;
        size_t flatCount = 0;
        for (size_t ti : touched) {
            const NavTriangle& tr = m.triangles[ti];
            auto bad = [&](bool after) {
                return tr.v[0] == tr.v[1] || tr.v[1] == tr.v[2] || tr.v[0] == tr.v[2] ||
                       NavFlat(at(tr.v[0], after), at(tr.v[1], after), at(tr.v[2], after));
            };
            if (bad(true) && !bad(false)) {
                ++flatCount;
                if (flatCount <= 5) flat += (flat.empty() ? "" : ", ") + std::to_string(ti);
            }
        }
        if (flatCount) {
            std::string msg = std::to_string(flatCount) + " triangle(s) would be degenerate (a repeated point, or three points on one line): " + flat +
                              (flatCount > 5 ? ", ..." : "");
            if (!force) return Fail("degenerate_triangle", t.formText + ": " + msg + " (force writes it)");
            Warn(t.formText + ": " + msg + " (written: force)");
        }
        // The cell.
        if (m.exterior) {
            double xl, xh, yl, yh;
            NavCellRange(m, &xl, &xh, &yl, &yh);
            for (uint32_t i : moved) {
                const NavVertex& p = to.at(i);
                if (NavInCell(m, p)) continue;
                char b[256];
                snprintf(b, sizeof(b), "vertex %u moves to %s, outside the navmesh's cell (%d, %d) which covers x %g to %g and y %g to %g", i, NavText(p).c_str(),
                         m.gridX, m.gridY, xl, xh, yl, yh);
                if (!Confirm("cell_crossing", t.formText + ": " + b, force)) return false;
            }
        }
        // Soft findings, from the geometry as it will be.
        for (size_t ti : touched) {
            const NavTriangle& tr = m.triangles[ti];
            int w0 = NavWinding(at(tr.v[0], false), at(tr.v[1], false), at(tr.v[2], false));
            int w1 = NavWinding(at(tr.v[0], true), at(tr.v[1], true), at(tr.v[2], true));
            if (w0 != 0 && w1 != 0 && w0 != w1) Warn(t.formText + ": triangle " + std::to_string(ti) + " now winds the other way (its points run clockwise where they ran counter-clockwise, or the reverse)");
        }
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
        // and door links, and the island bounds, are of the geometry; the neighbours' entries list this navmesh.
        Value navi = Value::Map();
        navi.Set("navmesh", Value::Str(FormKey(t.stored)));
        navi.Set("entry", Value::Str("NVMI"));
        Value fields = Value::List();
        for (const char* f : {"approx_x", "approx_y", "approx_z", "edge_links", "door_links", "island_data"}) fields.Items().push_back(Value::Str(f));
        navi.Set("fields", std::move(fields));
        Value nb = Value::List();
        for (const std::string& n : neighbours) nb.Items().push_back(Value::Str(n));
        navi.Set("neighbours", std::move(nb));
        s.Set("navi", std::move(navi));
        return s;
    }

    bool OpMoveVertex(const Value& op) {
        const bool force = BoolOr(op, "force", false);
        NodePtr keepAlive = doc.rootPtr();
        NavTarget t;
        if (!NavLoad(op, &t)) return false;
        int64_t index;
        if (!NavIndex(op, "index", &index)) return false;
        if (index < 0 || static_cast<size_t>(index) >= t.mesh.vertices.size())
            return Fail("bad_index", t.formText + ": vertex " + std::to_string(index) + " does not exist (the navmesh has " + std::to_string(t.mesh.vertices.size()) + ")");
        NavVertex p;
        if (!NavCoord(op, "x", "move-vertex", &p.x) || !NavCoord(op, "y", "move-vertex", &p.y) || !NavCoord(op, "z", "move-vertex", &p.z)) return false;
        return NavMove("move-vertex", t, {{static_cast<uint32_t>(index), p}}, force);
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
        const bool force = BoolOr(op, "force", false);
        NodePtr keepAlive = doc.rootPtr();
        NavTarget t;
        if (!NavLoad(op, &t)) return false;
        NavVertex pa, pb;
        if (!NavPoint(op, "a", &pa) || !NavPoint(op, "b", &pb)) return false;
        size_t tri;
        int edge;
        uint32_t va, vb;
        if (!NavEdgeOf(op, t, &tri, &edge, &va, &vb)) return false;
        return NavMove("move-edge", t, {{va, pa}, {vb, pb}}, force);
    }

    // An open edge near a cell line goes onto it: the line of the four (x and y of the navmesh's cell) that both end
    // points are nearest to, by the larger of their two distances. Only the coordinate across the line changes.
    bool OpSnapEdge(const Value& op) {
        const bool force = BoolOr(op, "force", false);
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
        double xl, xh, yl, yh;
        NavCellRange(t.mesh, &xl, &xh, &yl, &yh);
        const NavVertex& a = t.mesh.vertices[va];
        const NavVertex& b = t.mesh.vertices[vb];
        struct Line {
            int axis;
            double at;
            const char* name;
        };
        const Line lines[4] = {{0, xh, "east (x)"}, {0, xl, "west (x)"}, {1, yh, "north (y)"}, {1, yl, "south (y)"}};
        size_t best = 0;
        double bestCost = 0;
        for (size_t k = 0; k < 4; ++k) {
            const double pa = lines[k].axis ? a.y : a.x, pb = lines[k].axis ? b.y : b.x;
            const double cost = std::max(std::fabs(pa - lines[k].at), std::fabs(pb - lines[k].at));
            if (k == 0 || cost < bestCost) best = k, bestCost = cost;
        }
        if (bestCost > 64) {
            std::string msg = "the nearest cell line (" + std::string(lines[best].name) + " " + std::to_string(lines[best].at) + ") is " + std::to_string(bestCost) +
                              " units from the edge's farther end: this edge is not near a border (64 is the most)";
            if (!force) return Fail("too_far", t.formText + ": " + msg + "; force snaps it anyway");
            Warn(t.formText + ": " + msg + " (written: force)");
        }
        NavVertex na = a, nb = b;
        if (lines[best].axis == 0) na.x = nb.x = static_cast<float>(lines[best].at);
        else na.y = nb.y = static_cast<float>(lines[best].at);
        return NavMove("snap-edge-to-cell-border", t, {{va, na}, {vb, nb}}, force);
    }
