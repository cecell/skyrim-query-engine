    // --- primitive navmesh ops -----------------------------------------------------------------------------------------
    // Included inside Editor::Impl (ops.cpp); nav_prims.h has the pure parts. add-triangles, remove-triangles, flip-triangle,
    // set-navmesh-geometry, add-navmesh, trim-navi, remove-navi and move-record are the small pieces a test input or a
    // repair is built from. They change one record (or the NAVI), read the NVNM into navfin::Nav and write it back, and say in
    // `stale` what is left for finalize-navmesh: the grid, the cover list, the portals other navmeshes hold into triangles
    // that have another index now, the doors' XNDP, the navmesh info entry. They rebuild none of it (set-navmesh-geometry and
    // add-navmesh rebuild the grid and the cover list of the navmesh they write: the whole geometry is theirs).
    //
    // In this plugin's own bytes a navmesh and a door are named by the FormID the plugin stores: the Handle of a navmesh read
    // here is that number.

    struct NpTarget {
        NavTarget t;
        navfin::Nav nav;
        uint8_t header[16] = {0};
    };

    static navfin::Handle NpHandle(uint32_t v) { return v; }

    bool NpLoad(const Value& op, NpTarget* x) {
        if (!NavLoad(op, &x->t)) return false;
        const SubView& sv = x->t.b.subs[x->t.sub];
        std::string why;
        if (!navfin::ParseNvnm(sv.data, sv.size, NpHandle, &x->nav, &why)) return Fail("not_decodable", x->t.formText + ": the NVNM does not read (" + why + ")");
        std::memcpy(x->header, sv.data, 16);
        return true;
    }

    bool NpSerialize(const navfin::Nav& nav, const uint8_t header[16], Bytes* out, const std::string& what) {
        std::string why;
        const std::function<bool(navfin::Handle, uint32_t*)> stored = [](navfin::Handle h, uint32_t* s) {
            *s = h;
            return true;
        };
        if (!navfin::SerializeNvnm(nav, header, stored, out, &why)) return Fail("bad_geometry", what + ": " + why);
        return true;
    }

    bool NpStore(NpTarget& x, const navfin::Nav& nav, const char* opName) {
        Bytes bytes;
        if (!NpSerialize(nav, x.header, &bytes, x.t.formText)) return false;
        const size_t was = x.t.b.subs[x.t.sub].size;
        const Node& node = *doc.At(x.t.path);
        x.t.b.Replace(x.t.sub, std::move(bytes));
        PutRecord(x.t.path, WithBody(node, x.t.b));
        Changed(x.t.formText, opName, "NVNM", std::to_string(was) + " bytes", std::to_string(x.t.b.subs[x.t.sub].size) + " bytes");
        return true;
    }

    // --- reading the op's JSON ---

    bool NpNumber(const Value& v, double* out) {
        if (v.kind() == Value::Kind::Float) {
            *out = v.AsFloat();
            return std::isfinite(*out);
        }
        if (v.kind() == Value::Kind::Int) {
            *out = static_cast<double>(v.AsInt());
            return true;
        }
        return false;
    }

    bool NpWhole(const Value& v, int64_t* out) { return v.kind() != Value::Kind::Bool && v.kind() != Value::Kind::Float && v.ToInt(out); }

    // A vertex: {"x":..,"y":..,"z":..} or [x, y, z]. A float32 as a float32 (the value is rounded to one).
    bool NpVertex(const Value& v, const std::string& at, navfin::V3* out) {
        double c[3];
        if (v.kind() == Value::Kind::Map) {
            const char* k[3] = {"x", "y", "z"};
            for (int i = 0; i < 3; ++i) {
                const Value* f = v.Find(k[i]);
                if (!f || !NpNumber(*f, &c[i])) return Fail("bad_op", at + ": needs a finite number " + k[i]);
            }
        } else if (v.kind() == Value::Kind::List && v.Items().size() == 3) {
            for (int i = 0; i < 3; ++i)
                if (!NpNumber(v.Items()[static_cast<size_t>(i)], &c[i])) return Fail("bad_op", at + ": three finite numbers");
        } else {
            return Fail("bad_op", at + ": {\"x\":..,\"y\":..,\"z\":..} or [x, y, z]");
        }
        const float f[3] = {static_cast<float>(c[0]), static_cast<float>(c[1]), static_cast<float>(c[2])};
        for (float q : f)
            if (!std::isfinite(q)) return Fail("bad_value", at + ": a coordinate does not fit a float32");
        out->x = f[0], out->y = f[1], out->z = f[2];
        return true;
    }

    // A triangle: {"v":[a,b,c], "slots":[s0,s1,s2] (null or 65535: open), "flags":N, "cover":N}.
    bool NpTriangle(const Value& v, size_t index, navprims::NewTriangle* out) {
        const std::string at = "triangles[" + std::to_string(index) + "]";
        if (v.kind() != Value::Kind::Map) return Fail("bad_op", at + ": {\"v\":[a,b,c], \"slots\":[..], \"flags\":N, \"cover\":N}");
        const Value* vs = v.Find("v");
        if (!vs || vs->kind() != Value::Kind::List || vs->Items().size() != 3) return Fail("bad_op", at + ": needs v, three vertex indices");
        for (int k = 0; k < 3; ++k) {
            int64_t n;
            if (!NpWhole(vs->Items()[static_cast<size_t>(k)], &n) || n < 0 || n > 0xFFFF) return Fail("bad_op", at + ": v[" + std::to_string(k) + "] is a vertex index (0 to 65535)");
            out->v[k] = static_cast<uint32_t>(n);
        }
        if (const Value* sl = v.Find("slots")) {
            if (sl->kind() != Value::Kind::List || sl->Items().size() != 3) return Fail("bad_op", at + ": slots is three entries (a triangle index, or null for an open edge)");
            for (int k = 0; k < 3; ++k) {
                const Value& s = sl->Items()[static_cast<size_t>(k)];
                int64_t n;
                if (s.IsNull() || (NpWhole(s, &n) && n == -1)) {
                    out->slot[k] = navprims::kOpen;
                } else if (NpWhole(s, &n) && n >= 0 && n <= 0xFFFF) {
                    out->slot[k] = static_cast<uint32_t>(n);
                } else {
                    return Fail("bad_op", at + ": slots[" + std::to_string(k) + "] is a triangle index, null or 65535 for open");
                }
            }
        }
        for (const char* key : {"flags", "cover"}) {
            const Value* f = v.Find(key);
            if (!f) continue;
            int64_t n;
            if (!NpWhole(*f, &n) || n < 0 || n > 0xFFFF) return Fail("bad_op", at + ": " + key + " is a 16-bit number");
            (std::string(key) == "flags" ? out->flags : out->cover) = static_cast<uint32_t>(n);
        }
        return true;
    }

    bool NpVertices(const Value* list, const char* key, std::vector<navfin::V3>* out) {
        if (!list) return true;
        if (list->kind() != Value::Kind::List) return Fail("bad_op", std::string(key) + " is a list of vertices");
        for (size_t i = 0; i < list->Items().size(); ++i) {
            navfin::V3 v;
            if (!NpVertex(list->Items()[i], std::string(key) + "[" + std::to_string(i) + "]", &v)) return false;
            out->push_back(v);
        }
        return true;
    }

    bool NpTriangles(const Value* list, const char* key, std::vector<navprims::NewTriangle>* out) {
        if (!list) return true;
        if (list->kind() != Value::Kind::List) return Fail("bad_op", std::string(key) + " is a list of triangles");
        for (size_t i = 0; i < list->Items().size(); ++i) {
            navprims::NewTriangle t;
            if (!NpTriangle(list->Items()[i], i, &t)) return false;
            out->push_back(t);
        }
        return true;
    }

    // A FormID the op names: Owner.esm:XXXXXX (the owner must be this plugin or a master of it) or the stored number.
    bool NpForm(const Value& v, const std::string& at, uint32_t* stored) {
        if (v.IsString()) return ResolveForm(v.AsString(), stored);
        int64_t n;
        if (NpWhole(v, &n) && n >= 0 && n <= 0xFFFFFFFFll) {
            *stored = static_cast<uint32_t>(n);
            return true;
        }
        return Fail("bad_op", at + ": a FormID, Owner.esm:XXXXXX");
    }

    // vertices, triangles, edge-links ({"type":0,"navmesh":F,"triangle":N}), door-links ({"triangle":N,"door":F,"crc":N}), cover.
    bool NpGeometry(const Value& op, navprims::GeometrySpec* g) {
        if (!NpVertices(op.Find("vertices"), "vertices", &g->vertices) || !NpTriangles(op.Find("triangles"), "triangles", &g->triangles)) return false;
        const Value* el = op.Find("edge-links");
        if (!el) el = op.Find("edge_links");
        if (el) {
            if (el->kind() != Value::Kind::List) return Fail("bad_op", "edge-links is a list of {\"type\":N,\"navmesh\":F,\"triangle\":N}");
            for (size_t i = 0; i < el->Items().size(); ++i) {
                const Value& l = el->Items()[i];
                const std::string at = "edge-links[" + std::to_string(i) + "]";
                navfin::ELink x;
                const Value* nm = l.kind() == Value::Kind::Map ? l.Find("navmesh") : nullptr;
                int64_t type = 0, tri = 0;
                const Value* ty = l.kind() == Value::Kind::Map ? l.Find("type") : nullptr;
                const Value* tr = l.kind() == Value::Kind::Map ? l.Find("triangle") : nullptr;
                if (!nm || !tr || !NpWhole(*tr, &tri) || tri < 0 || tri > 0xFFFF || (ty && (!NpWhole(*ty, &type) || type < 0))) return Fail("bad_op", at + ": {\"type\":N,\"navmesh\":F,\"triangle\":N}");
                uint32_t s;
                if (!NpForm(*nm, at + ".navmesh", &s)) return false;
                x.type = static_cast<uint32_t>(type), x.nav = s, x.tri = static_cast<uint16_t>(tri);
                g->edgeLinks.push_back(x);
            }
        }
        const Value* dl = op.Find("door-links");
        if (!dl) dl = op.Find("door_links");
        if (dl) {
            if (dl->kind() != Value::Kind::List) return Fail("bad_op", "door-links is a list of {\"triangle\":N,\"door\":F,\"crc\":N}");
            for (size_t i = 0; i < dl->Items().size(); ++i) {
                const Value& l = dl->Items()[i];
                const std::string at = "door-links[" + std::to_string(i) + "]";
                navfin::DLink x;
                const Value* dr = l.kind() == Value::Kind::Map ? l.Find("door") : nullptr;
                const Value* tr = l.kind() == Value::Kind::Map ? l.Find("triangle") : nullptr;
                const Value* cr = l.kind() == Value::Kind::Map ? l.Find("crc") : nullptr;
                int64_t tri = 0, crc = navfin::kDoorCrc;
                if (!dr || !tr || !NpWhole(*tr, &tri) || tri < 0 || tri > 0xFFFF || (cr && (!NpWhole(*cr, &crc) || crc < 0 || crc > 0xFFFFFFFFll))) return Fail("bad_op", at + ": {\"triangle\":N,\"door\":F,\"crc\":N}");
                uint32_t s;
                if (!NpForm(*dr, at + ".door", &s)) return false;
                x.tri = static_cast<uint16_t>(tri), x.crc = static_cast<uint32_t>(crc), x.door = s;
                g->doorLinks.push_back(x);
            }
        }
        if (const Value* cv = op.Find("cover")) {
            if (cv->kind() != Value::Kind::List) return Fail("bad_op", "cover is a list of triangle indices");
            g->hasCover = true;
            for (const Value& c : cv->Items()) {
                int64_t n;
                if (!NpWhole(c, &n) || n < 0 || n > 0xFFFF) return Fail("bad_op", "cover: triangle indices");
                g->cover.push_back(static_cast<uint16_t>(n));
            }
        }
        if (const Value* gm = op.Find("grid")) {
            const std::string m = gm->IsString() ? gm->AsString() : "";
            if (m == "build") g->grid = navprims::GridMode::Build;
            else if (m == "empty") g->grid = navprims::GridMode::Empty;
            else if (m == "keep") g->grid = navprims::GridMode::Keep;
            else return Fail("bad_op", "grid is build (the Creation Kit's rule, the default), empty (an empty 12 x 12 grid) or keep (the grid the navmesh has: set-navmesh-geometry)");
        }
        return true;
    }

    // --- what a change leaves stale ---

    Value NpInts(const std::vector<uint32_t>& v) {
        Value l = Value::List();
        for (uint32_t i : v) l.Items().push_back(Value::Int(i));
        return l;
    }

    // The portals other navmeshes hold into triangles of this one (see NavFindIncoming), for the triangles given.
    Value NpIncoming(NpTarget& x, const std::vector<size_t>& triangles) {
        Value incoming = Value::List();
        if (triangles.empty()) return incoming;
        for (const NavIncoming& in : NavFindIncoming(x.t, triangles)) {
            Value l = Value::Map();
            l.Set("navmesh", Value::Str(in.navmesh));
            l.Set("file", Value::Str(in.file));
            l.Set("triangle", Value::Int(in.triangle));
            l.Set("edge", Value::Int(in.edge));
            l.Set("link", Value::Int(in.link));
            l.Set("type", Value::Int(in.type));
            l.Set("target_triangle", Value::Int(in.target));
            incoming.Items().push_back(std::move(l));
        }
        return incoming;
    }

    Value NpNaviStale(const NpTarget& x) {
        Value navi = Value::Map();
        navi.Set("navmesh", Value::Str(x.t.formText));
        navi.Set("entry", Value::Str("NVMI"));
        return navi;
    }

    // --- add-triangles -------------------------------------------------------------------------------------------------
    // {"op":"add-triangles","form":N,"vertices":[{x,y,z}..],"triangles":[{"v":[a,b,c],"slots":[..],"flags":N,"cover":N}..]}

    bool OpAddTriangles(const Value& op) {
        NodePtr keepAlive = doc.rootPtr();
        NpTarget x;
        if (!NpLoad(op, &x)) return false;
        std::vector<navfin::V3> verts;
        std::vector<navprims::NewTriangle> tris;
        if (!NpVertices(op.Find("vertices"), "vertices", &verts) || !NpTriangles(op.Find("triangles"), "triangles", &tris)) return false;
        if (verts.empty() && tris.empty()) return Fail("bad_op", "add-triangles needs vertices and/or triangles");
        navfin::Nav after = x.nav;
        size_t first = 0;
        std::string why;
        if (!navprims::AddTriangles(&after, verts, tris, &first, &why)) return Fail("bad_geometry", x.t.formText + ": " + why);
        if (!NpStore(x, after, "add-triangles")) return false;
        Value stale = Value::Map();
        stale.Set("navmesh", Value::Str(x.t.formText));
        stale.Set("grid", Value::Str("the new triangles are in no grid cell: finalize-navmesh rebuilds the grid"));
        stale.Set("cover_list", Value::Bool(true));
        stale.Set("navi", NpNaviStale(x));
        res.stale = JsonOf(stale);
        Value rep = Value::Map();
        rep.Set("op", Value::Str("add-triangles"));
        rep.Set("navmesh", Value::Str(x.t.formText));
        rep.Set("vertices_added", Value::Int(static_cast<int64_t>(verts.size())));
        rep.Set("first_new_vertex", Value::Int(static_cast<int64_t>(x.nav.verts.size())));
        rep.Set("triangles_added", Value::Int(static_cast<int64_t>(tris.size())));
        rep.Set("first_new_triangle", Value::Int(static_cast<int64_t>(first)));
        rep.Set("vertices", Value::Int(static_cast<int64_t>(after.verts.size())));
        rep.Set("triangles", Value::Int(static_cast<int64_t>(after.tris.size())));
        res.navops = JsonOf(rep);
        return true;
    }

    // --- remove-triangles ----------------------------------------------------------------------------------------------
    // {"op":"remove-triangles","form":N,"triangles":[i..],"prune-vertices":true}

    bool OpRemoveTriangles(const Value& op) {
        NodePtr keepAlive = doc.rootPtr();
        NpTarget x;
        if (!NpLoad(op, &x)) return false;
        const Value* tl = op.Find("triangles");
        if (!tl || tl->kind() != Value::Kind::List || tl->Items().empty()) return Fail("bad_op", "remove-triangles needs triangles: a list of triangle indices");
        std::vector<uint32_t> which;
        for (const Value& i : tl->Items()) {
            int64_t n;
            if (!NpWhole(i, &n) || n < 0 || n > 0xFFFF) return Fail("bad_op", "triangles: whole numbers (triangle indices)");
            which.push_back(static_cast<uint32_t>(n));
        }
        const bool prune = BoolOr(op, "prune-vertices", BoolOr(op, "prune_vertices", false));
        navfin::Nav after = x.nav;
        navprims::RemoveReport rr;
        std::string why;
        if (!navprims::RemoveTriangles(&after, which, prune, &rr, &why)) return Fail("bad_index", x.t.formText + ": " + why);
        // The portals other navmeshes hold into triangles that are gone or have another index now, read before the write.
        std::vector<size_t> touched;
        for (size_t i = 0; i < rr.triMap.size(); ++i)
            if (rr.triMap[i] != static_cast<int64_t>(i)) touched.push_back(i);
        Value incoming = NpIncoming(x, touched);
        if (!NpStore(x, after, "remove-triangles")) return false;
        Value stale = Value::Map();
        stale.Set("navmesh", Value::Str(x.t.formText));
        stale.Set("triangles_removed", NpInts(rr.removed));
        stale.Set("triangles_renumbered", Value::Int(static_cast<int64_t>(rr.renumberedTriangles)));
        stale.Set("incoming_links", std::move(incoming));
        stale.Set("grid", Value::Str(rr.gridChanged || rr.renumberedTriangles ? "the cells name the triangles that are left, renumbered; bounds and divisor are as they were: finalize-navmesh rebuilds the grid" : "unchanged"));
        stale.Set("cover_list", Value::Str(rr.coverChanged ? "the entries of removed triangles are out and the others renumbered: finalize-navmesh rebuilds the list" : "unchanged"));
        {
            Value doors = Value::List();
            for (const navfin::DLink& d : rr.doors) {
                Value l = Value::Map();
                l.Set("triangle", Value::Int(d.tri));
                l.Set("door", Value::Str(FormKey(d.door)));
                l.Set("what", Value::Str("door link removed with its triangle: the door's XNDP names a triangle that is gone"));
                doors.Items().push_back(std::move(l));
            }
            for (size_t i = 0; i < x.nav.doors.size(); ++i) {
                const navfin::DLink& d = x.nav.doors[i];
                if (d.tri >= rr.triMap.size() || rr.triMap[d.tri] < 0 || rr.triMap[d.tri] == d.tri) continue;
                Value l = Value::Map();
                l.Set("triangle", Value::Int(d.tri));
                l.Set("now", Value::Int(rr.triMap[d.tri]));
                l.Set("door", Value::Str(FormKey(d.door)));
                l.Set("what", Value::Str("door link renumbered: the door's XNDP names the old triangle"));
                doors.Items().push_back(std::move(l));
            }
            stale.Set("door_links", std::move(doors));
        }
        {
            Value kl = Value::List();
            for (const auto& kv : rr.keptLinksOpened) {
                Value l = Value::Map();
                l.Set("triangle", Value::Int(kv.first));
                l.Set("edge", Value::Int(kv.second));
                l.Set("what", Value::Str("this kept triangle named an edge link entry a removed triangle also named: the entry is gone, and the edge is open"));
                kl.Items().push_back(std::move(l));
            }
            stale.Set("kept_edges_that_lost_their_link", std::move(kl));
            if (!rr.keptLinksOpened.empty()) Warn(std::to_string(rr.keptLinksOpened.size()) + " edge(s) of kept triangles shared an edge link entry with a removed triangle and lost their link (kept_edges_that_lost_their_link)");
        }
        stale.Set("navi", NpNaviStale(x));
        res.stale = JsonOf(stale);
        Value rep = Value::Map();
        rep.Set("op", Value::Str("remove-triangles"));
        rep.Set("navmesh", Value::Str(x.t.formText));
        rep.Set("triangles_removed", NpInts(rr.removed));
        rep.Set("triangles", Value::Str(std::to_string(x.nav.tris.size()) + " -> " + std::to_string(after.tris.size())));
        rep.Set("vertices", Value::Str(std::to_string(x.nav.verts.size()) + " -> " + std::to_string(after.verts.size())));
        rep.Set("vertices_removed", Value::Int(static_cast<int64_t>(rr.verticesRemoved)));
        rep.Set("neighbour_slots_opened", Value::Int(static_cast<int64_t>(rr.slotsOpened)));
        rep.Set("edge_links_removed", Value::Int(static_cast<int64_t>(rr.links.size())));
        rep.Set("door_links_removed", Value::Int(static_cast<int64_t>(rr.doors.size())));
        {
            Value tm = Value::List();
            for (size_t i = 0; i < rr.triMap.size(); ++i)
                if (rr.triMap[i] != static_cast<int64_t>(i)) {
                    Value m = Value::Map();
                    m.Set("was", Value::Int(static_cast<int64_t>(i)));
                    m.Set("now", rr.triMap[i] < 0 ? Value() : Value::Int(rr.triMap[i]));
                    tm.Items().push_back(std::move(m));
                }
            rep.Set("triangle_map", std::move(tm));
        }
        if (prune) {
            Value vm = Value::List();
            for (size_t i = 0; i < rr.vertMap.size(); ++i)
                if (rr.vertMap[i] != static_cast<int64_t>(i)) {
                    Value m = Value::Map();
                    m.Set("was", Value::Int(static_cast<int64_t>(i)));
                    m.Set("now", rr.vertMap[i] < 0 ? Value() : Value::Int(rr.vertMap[i]));
                    vm.Items().push_back(std::move(m));
                }
            rep.Set("vertex_map", std::move(vm));
        }
        res.navops = JsonOf(rep);
        return true;
    }

    // --- flip-triangle -------------------------------------------------------------------------------------------------
    // {"op":"flip-triangle","form":N,"triangle":i,"mode":"ck|full"}

    bool OpFlipTriangle(const Value& op) {
        NodePtr keepAlive = doc.rootPtr();
        NpTarget x;
        if (!NpLoad(op, &x)) return false;
        int64_t ti;
        if (!NavIndex(op, "triangle", &ti)) return false;
        const std::string mode = StrOr(op, "mode", "ck");
        if (mode != "ck" && mode != "full") return Fail("bad_op", "mode is ck (what the Creation Kit does to a clockwise triangle) or full (every slot stays on its edge)");
        if (ti < 0 || static_cast<size_t>(ti) >= x.nav.tris.size()) return Fail("bad_index", x.t.formText + ": triangle " + std::to_string(ti) + " does not exist (the navmesh has " + std::to_string(x.nav.tris.size()) + ")");
        navfin::Nav after = x.nav;
        navprims::FlipReport fr;
        std::string why;
        if (!navprims::FlipTriangle(&after, static_cast<size_t>(ti), mode == "full", &fr, &why)) return Fail("bad_geometry", x.t.formText + ": " + why);
        if (!NpStore(x, after, "flip-triangle")) return false;
        Value stale = Value::Map();
        stale.Set("navmesh", Value::Str(x.t.formText));
        const bool coverChanged = after.tris[static_cast<size_t>(ti)].word >> 16 != x.nav.tris[static_cast<size_t>(ti)].word >> 16;
        stale.Set("cover_list", Value::Bool(coverChanged));
        if (mode == "ck") stale.Set("neighbour_slots", Value::Str("slots 0 and 1 changed places with the vertices, so the neighbours no longer sit on the edges they belong to (as after a Creation Kit save); full keeps them on their edges"));
        res.stale = JsonOf(stale);
        Value rep = Value::Map();
        rep.Set("op", Value::Str("flip-triangle"));
        rep.Set("navmesh", Value::Str(x.t.formText));
        rep.Set("triangle", Value::Int(ti));
        rep.Set("mode", Value::Str(mode));
        rep.Set("was_clockwise", Value::Bool(fr.wasClockwise));
        rep.Set("cover_lost", Value::Bool(fr.coverLost));
        {
            const navfin::Tri& a = x.nav.tris[static_cast<size_t>(ti)];
            const navfin::Tri& b = after.tris[static_cast<size_t>(ti)];
            auto tri = [&](const navfin::Tri& t) {
                Value m = Value::Map();
                Value v = Value::List(), s = Value::List();
                for (int k = 0; k < 3; ++k) v.Items().push_back(Value::Int(t.v[k])), s.Items().push_back(Value::Int(t.slot[k]));
                m.Set("v", std::move(v));
                m.Set("slots", std::move(s));
                m.Set("flags", Value::Int(t.word & 0xFFFF));
                m.Set("cover", Value::Int(t.word >> 16));
                return m;
            };
            rep.Set("before", tri(a));
            rep.Set("after", tri(b));
        }
        res.navops = JsonOf(rep);
        return true;
    }

    // --- set-navmesh-geometry ------------------------------------------------------------------------------------------
    // {"op":"set-navmesh-geometry","form":N,"vertices":[..],"triangles":[..],"edge-links":[..],"door-links":[..],"cover":[..],"grid":"build|empty|keep"}
    // grid: build (default) makes the grid the way the Creation Kit does and, unless cover is given, the cover list; empty writes an empty 12 x 12 grid
    // (the cell's bounds for an exterior navmesh; the navmesh's own for an interior one) and, unless cover is given, an empty cover list; keep leaves the
    // grid bytes the navmesh has (they may then name triangles that are not there: for building such inputs).

    bool OpSetNavGeometry(const Value& op) {
        NodePtr keepAlive = doc.rootPtr();
        NpTarget x;
        if (!NpLoad(op, &x)) return false;
        navprims::GeometrySpec g;
        if (!NpGeometry(op, &g)) return false;
        navfin::Nav after = x.nav;
        std::string why;
        if (!navprims::SetGeometry(&after, g, BoolOr(op, "safe-grid", false), &why)) return Fail("bad_geometry", x.t.formText + ": " + why);
        std::vector<size_t> all;
        for (size_t i = 0; i < x.nav.tris.size(); ++i) all.push_back(i);
        Value incoming = NpIncoming(x, all);
        if (!NpStore(x, after, "set-navmesh-geometry")) return false;
        Value stale = Value::Map();
        stale.Set("navmesh", Value::Str(x.t.formText));
        stale.Set("incoming_links", std::move(incoming));
        stale.Set("door_xndp", Value::Str("the doors' XNDP name triangles of the old geometry: finalize-navmesh rewrites them"));
        stale.Set("navi", NpNaviStale(x));
        res.stale = JsonOf(stale);
        Value rep = Value::Map();
        rep.Set("op", Value::Str("set-navmesh-geometry"));
        rep.Set("navmesh", Value::Str(x.t.formText));
        rep.Set("vertices", Value::Str(std::to_string(x.nav.verts.size()) + " -> " + std::to_string(after.verts.size())));
        rep.Set("triangles", Value::Str(std::to_string(x.nav.tris.size()) + " -> " + std::to_string(after.tris.size())));
        rep.Set("edge_links", Value::Str(std::to_string(x.nav.links.size()) + " -> " + std::to_string(after.links.size())));
        rep.Set("door_links", Value::Str(std::to_string(x.nav.doors.size()) + " -> " + std::to_string(after.doors.size())));
        rep.Set("cover_triangles", Value::Int(static_cast<int64_t>(after.cover.size())));
        rep.Set("grid_divisor", Value::Int(after.divisor));
        rep.Set("grid", Value::Str(g.grid == navprims::GridMode::Build ? "build" : g.grid == navprims::GridMode::Empty ? "empty" : "keep"));
        res.navops = JsonOf(rep);
        return true;
    }

    // --- the NAVI record -----------------------------------------------------------------------------------------------

    bool NpFindNavi(Path* out) {
        const Node& root = doc.root();
        for (uint32_t i = 1; i < root.children.size(); ++i) {
            const Node& g = *root.children[i];
            if (!g.isGroup || g.groupType() != 0 || g.groupLabel() != SigLabel(MakeSig("NAVI"))) continue;
            for (uint32_t k = 0; k < g.children.size(); ++k)
                if (!g.children[k]->isGroup && SigIs(g.children[k]->sig(), "NAVI")) {
                    *out = Path{i, k};
                    return true;
                }
        }
        return false;
    }

    // --- trim-navi, remove-navi ----------------------------------------------------------------------------------------
    // {"op":"trim-navi","keep":[N..],"nvpp":"drop|keep"}: the plugin's NAVI is cut to its NVER and the info entries of the navmeshes named (NVPP
    // kept only when asked, NVSI never). {"op":"remove-navi"}: the plugin's NAVI record is removed.

    bool OpTrimNavi(const Value& op) {
        NodePtr keepAlive = doc.rootPtr();
        const Value* keep = op.Find("keep");
        if (!keep || keep->kind() != Value::Kind::List) return Fail("bad_op", "trim-navi needs keep: a list of the navmeshes (Owner.esm:XXXXXX) whose info entries stay (an empty list keeps none)");
        const std::string nvpp = StrOr(op, "nvpp", "drop");
        if (nvpp != "drop" && nvpp != "keep") return Fail("bad_op", "nvpp is drop (the default) or keep");
        std::set<uint32_t> want;
        std::vector<std::string> names;
        for (const Value& k : keep->Items()) {
            if (!k.IsString()) return Fail("bad_op", "keep: navmeshes as Owner.esm:XXXXXX");
            uint32_t s;
            if (!ResolveForm(k.AsString(), &s, true)) {
                Warn(k.AsString() + " is not this plugin or one of its masters: it cannot name an info entry here, and is not kept");
                continue;
            }
            want.insert(s);
            names.push_back(k.AsString());
        }
        Path np;
        if (!NpFindNavi(&np)) return Fail("not_found", doc.name() + " has no NAVI record");
        const Node& node = *doc.At(np);
        OwnedBody b;
        if (!LoadBody(node, &b)) return false;
        size_t kept = 0, dropped = 0, nvppDropped = 0, other = 0, nvsi = 0;
        std::set<uint32_t> present;
        for (size_t i = b.subs.size(); i-- > 0;) {
            const SubView& s = b.subs[i];
            if (SigIs(s.sig, "NVMI")) {
                const uint32_t nav = s.size >= 4 ? U32(s.data) : 0;
                if (want.count(nav)) {
                    ++kept;
                    present.insert(nav);
                } else {
                    ++dropped;
                    b.subs.erase(b.subs.begin() + static_cast<std::ptrdiff_t>(i));
                }
            } else if (SigIs(s.sig, "NVPP")) {
                if (nvpp == "drop") {
                    ++nvppDropped;
                    b.subs.erase(b.subs.begin() + static_cast<std::ptrdiff_t>(i));
                }
            } else if (SigIs(s.sig, "NVSI")) {
                ++nvsi;
                b.subs.erase(b.subs.begin() + static_cast<std::ptrdiff_t>(i));
            } else if (!SigIs(s.sig, "NVER")) {
                ++other;
                b.subs.erase(b.subs.begin() + static_cast<std::ptrdiff_t>(i));
            }
        }
        Value missing = Value::List();
        for (size_t i = 0; i < names.size(); ++i) {
            uint32_t s;
            if (ResolveForm(names[i], &s, true) && !present.count(s)) {
                missing.Items().push_back(Value::Str(names[i]));
                Warn(names[i] + " has no info entry in " + doc.name() + "'s NAVI");
            }
        }
        if (kept + dropped + nvppDropped + nvsi + other > 0 && (dropped || nvppDropped || nvsi || other)) {
            PutRecord(np, WithBody(node, b));
            Changed(FormKey(node.formId()), "trim-navi", "NAVI", "", std::to_string(kept) + " info entries kept");
        }
        Value rep = Value::Map();
        rep.Set("op", Value::Str("trim-navi"));
        rep.Set("navi", Value::Str(FormKey(node.formId())));
        rep.Set("info_entries_kept", Value::Int(static_cast<int64_t>(kept)));
        rep.Set("info_entries_dropped", Value::Int(static_cast<int64_t>(dropped)));
        rep.Set("nvpp", Value::Str(nvpp == "keep" ? "kept" : nvppDropped ? "dropped" : "none there"));
        rep.Set("nvsi_dropped", Value::Int(static_cast<int64_t>(nvsi)));
        rep.Set("kept_not_found", std::move(missing));
        res.navops = JsonOf(rep);
        return true;
    }

    bool OpRemoveNavi(const Value& op) {
        NodePtr keepAlive = doc.rootPtr();
        (void)op;
        Path np;
        if (!NpFindNavi(&np)) return Fail("not_found", doc.name() + " has no NAVI record");
        Value rm = Value::Map();
        rm.Set("op", Value::Str("remove-override"));
        rm.Set("form", Value::Str(FormKey(doc.At(np)->formId())));
        const std::string key = FormKey(doc.At(np)->formId());
        if (!OpRemoveOverride(rm)) return false;
        Value rep = Value::Map();
        rep.Set("op", Value::Str("remove-navi"));
        rep.Set("navi", Value::Str(key));
        res.navops = JsonOf(rep);
        return true;
    }

    // --- move-record ---------------------------------------------------------------------------------------------------
    // {"op":"move-record","form":F,"before":G | "after":G | "to":"first|last"}: the record changes its place within its group (the group
    // that holds it: a top group, a block, a cell's temporary children...). A cell, world or dialogue topic takes the group of its children
    // with it. G must be in the same group (not_same_group).

    bool OpMoveRecord(const Value& op) {
        NodePtr keepAlive = doc.rootPtr();
        Path path;
        uint32_t stored = 0;
        const std::string formText = StrOr(op, "form", "");
        if (!FindUnique(formText, op, &path, &stored)) return false;
        const Value* before = op.Find("before");
        const Value* after = op.Find("after");
        const Value* to = op.Find("to");
        const int given = (before != nullptr) + (after != nullptr) + (to != nullptr);
        if (given != 1) return Fail("bad_op", "move-record needs one of before (a form in the same group), after (a form in the same group) or to (first or last)");
        if (to && (!to->IsString() || (to->AsString() != "first" && to->AsString() != "last"))) return Fail("bad_op", "to is first or last");
        if (path.size() < 2) return Fail("bad_op", formText + " is not in a group");
        const Path parentPath(path.begin(), path.end() - 1);
        const Node& parent = *doc.At(parentPath);
        // A world's persistent cell (with its children) is the first thing in its world's children group; the Creation Kit never writes it elsewhere.
        if (parent.isGroup && parent.groupType() == 1 && SigIs(parent.children[path.back()]->sig(), "CELL"))
            return Fail("bad_op", formText + " is the persistent cell of its world: it stays the first thing in the world's children (move-record changes the order of other records)");

        const auto isKids = [&](size_t i, uint32_t label) {
            return i < parent.children.size() && parent.children[i]->isGroup && parent.children[i]->groupLabel() == label &&
                   (parent.children[i]->groupType() == 1 || parent.children[i]->groupType() == 6 || parent.children[i]->groupType() == 7);
        };
        // The record and what follows it.
        auto blockOf = [&](size_t idx) {
            const uint32_t id = parent.children[idx]->formId();
            return std::make_pair(idx, isKids(idx + 1, id) ? idx + 2 : idx + 1);
        };
        const auto me = blockOf(path.back());
        size_t at = 0;  // the place in the list of children without the block
        std::vector<NodePtr> rest;
        for (size_t i = 0; i < parent.children.size(); ++i)
            if (i < me.first || i >= me.second) rest.push_back(parent.children[i]);
        if (to) {
            at = to->AsString() == "first" ? 0 : rest.size();
        } else {
            const Value& g = before ? *before : *after;
            if (!g.IsString()) return Fail("bad_op", std::string(before ? "before" : "after") + " is a form: Owner.esm:XXXXXX");
            Path other;
            uint32_t os = 0;
            if (!FindUnique(g.AsString(), op, &other, &os)) return false;
            if (os == stored) return Fail("bad_op", formText + " cannot be moved before or after itself");
            if (other.size() != path.size() || !std::equal(other.begin(), other.end() - 1, path.begin()))
                return Fail("not_same_group", g.AsString() + " is not in the group that holds " + formText + ": move-record changes a record's place within its group only");
            const auto ob = blockOf(other.back());
            // Where that block sits in `rest`.
            const size_t sizeBlock = me.second - me.first;
            const size_t restStart = ob.first > me.first ? ob.first - sizeBlock : ob.first;
            at = before ? restStart : restStart + (ob.second - ob.first);
        }
        std::vector<NodePtr> order;
        order.insert(order.end(), rest.begin(), rest.begin() + static_cast<std::ptrdiff_t>(at));
        for (size_t i = me.first; i < me.second; ++i) order.push_back(parent.children[i]);
        order.insert(order.end(), rest.begin() + static_cast<std::ptrdiff_t>(at), rest.end());
        if (order == parent.children) {
            Changed(formText, "move-record", "position", "", "unchanged");
            res.navops = "{\"op\":\"move-record\",\"form\":" + JsonText(formText) + ",\"moved\":false}";
            return true;
        }
        size_t was = 0, now = 0;
        {
            // The place among the records of the group (their own groups not counted).
            auto place = [&](const std::vector<NodePtr>& list) {
                size_t k = 0;
                for (const auto& c : list) {
                    if (c->isGroup) continue;
                    if (c->formId() == stored) return k;
                    ++k;
                }
                return k;
            };
            was = place(parent.children);
            now = place(order);
        }
        auto g = std::make_shared<Node>(parent);
        g->span = nullptr;
        g->spanSize = 0;
        g->children = std::move(order);
        doc.SetRoot(doc.Replaced(parentPath, g));
        Changed(formText, "move-record", "position", std::to_string(was), std::to_string(now));
        Value rep = Value::Map();
        rep.Set("op", Value::Str("move-record"));
        rep.Set("form", Value::Str(formText));
        rep.Set("moved", Value::Bool(true));
        rep.Set("position_was", Value::Int(static_cast<int64_t>(was)));
        rep.Set("position_now", Value::Int(static_cast<int64_t>(now)));
        res.navops = JsonOf(rep);
        return true;
    }

    // --- add-navmesh ---------------------------------------------------------------------------------------------------
    // {"op":"add-navmesh","cell":C,"vertices":[..],"triangles":[..],"edge-links":[..],"door-links":[..],"cover":[..],"grid":"build|empty","navi":true,"objectId":..}:
    // a new NAVM in the temporary children of the cell C (an interior cell, or an exterior cell with a grid position; a master's cell is copied
    // into the plugin first), with the geometry given (the grid and, unless given, the cover list built), version 12, the key crc every
    // Bethesda navmesh holds, the parent world and grid position, or the parent cell, as the header of a navmesh of that cell holds
    // them. The object ID, the header counts and the record's place are add-record's. With navi, the navmesh's info entry goes into the plugin's NAVI
    // (when the plugin has none, an override of the NAVI the last of its masters that has one holds, cut to its NVER, its path list and this entry: no master is added for
    // it that nothing in the written NAVI points at). grid empty: an empty grid and cover list, as a navmesh the Creation Kit has not saved looks.

    // The NAVI record of this plugin, or (when it has none) an override of the NAVI the last of its masters that has one holds, cut to its NVER and path list (NVPP): the entries
    // (NVMI, NVSI) of that master's NAVI are not this plugin's, its NVPP is kept as finalize-navmesh keeps it (copied, not recomputed). No master is added
    // for the copy except what the record itself needs (its own FormID's file, the forms its NVPP names): the masters the copy brought in only because of
    // the entries it carried are taken out again.
    // fromFile: take it from that plugin of the load order instead of the last master that has one (the plugin has no master with a NAVI yet).
    bool NpEnsureNavi(Path* np, const std::string* fromFile = nullptr) {
        if (NpFindNavi(np)) return true;
        if (e.dataDir_.empty() || e.loadOrderPath_.empty()) return Fail("needs_data", doc.name() + " has no NAVI record: copy one from the load order (give --data and --load-order), or add the entry another way");
        NopLo lo;
        if (!NopReadLoadOrder(&lo)) return false;
        const NopFile* last = nullptr;
        if (fromFile) {
            last = lo.Find(*fromFile);
            if (last && !last->scan->hasNavi) last = nullptr;
        } else {
            for (const NopFile& f : lo.files) {
                if (!f.scan->hasNavi) continue;
                bool isMaster = false;
                for (const std::string& m : e.masters_) isMaster = isMaster || Lower(m) == Lower(f.name);
                if (isMaster) last = &f;
            }
        }
        if (!last) return Fail("not_found", doc.name() + " has no NAVI record, and none of its masters has one to take it from (a master is not added just for that)");
        const std::vector<std::string> mastersBefore = e.masters_;
        Value cop = Value::Map();
        cop.Set("op", Value::Str("copy-as-override"));
        cop.Set("from", Value::Str(std::filesystem::path(e.dataDir_ + L"\\" + WidenUtf8(last->name)).u8string()));
        cop.Set("form", Value::Str(last->nf->plugin->FormKey(last->scan->naviStored)));
        if (!OpCopy(cop)) return false;
        if (!NpFindNavi(np)) return Fail("internal", "the NAVI was copied but cannot be found");
        const Node& node = *doc.At(*np);
        OwnedBody b;
        if (!LoadBody(node, &b)) return false;
        for (size_t i = b.subs.size(); i-- > 0;)
            if (SigIs(b.subs[i].sig, "NVMI") || SigIs(b.subs[i].sig, "NVSI")) b.subs.erase(b.subs.begin() + static_cast<std::ptrdiff_t>(i));
        PutRecord(*np, WithBody(node, b));
        // The masters the copy added that nothing points at now.
        for (size_t m = e.masters_.size(); m-- > 0;) {
            bool had = false;
            for (const std::string& o : mastersBefore) had = had || Lower(o) == Lower(e.masters_[m]);
            if (had || MasterUsed(static_cast<uint32_t>(m))) continue;
            const std::string name = e.masters_[m];
            if (!RemoveMasterAt(static_cast<uint32_t>(m), false)) return false;
            Changed(doc.name(), "remove-master", name, std::to_string(m), "unused after the NAVI was cut to its NVER");
        }
        return true;
    }

    // One info entry into the NAVI at np: replaced when the navmesh has one, else after the last entry (before the path list).
    bool NpPutNvmi(const Path& np, uint32_t nav, const navfin::Nvmi& entry, bool* replaced) {
        const std::function<bool(navfin::Handle, uint32_t*)> stored = [](navfin::Handle h, uint32_t* s) {
            *s = h;
            return true;
        };
        Bytes bytes;
        std::string why;
        if (!navfin::SerializeNvmi(entry, stored, &bytes, &why)) return Fail("internal", "the info entry cannot be written (" + why + ")");
        const Node& node = *doc.At(np);
        OwnedBody b;
        if (!LoadBody(node, &b)) return false;
        size_t at = SIZE_MAX, lastNvmi = SIZE_MAX, nvpp = SIZE_MAX;
        for (size_t i = 0; i < b.subs.size(); ++i) {
            if (SigIs(b.subs[i].sig, "NVMI")) {
                lastNvmi = i;
                if (b.subs[i].size >= 4 && U32(b.subs[i].data) == nav) at = i;
            } else if (SigIs(b.subs[i].sig, "NVPP") && nvpp == SIZE_MAX) {
                nvpp = i;
            }
        }
        if (at != SIZE_MAX) {
            b.Replace(at, std::move(bytes));
        } else {
            b.Insert(lastNvmi != SIZE_MAX ? lastNvmi + 1 : nvpp != SIZE_MAX ? nvpp : b.subs.size(), MakeSig("NVMI"), std::move(bytes));
        }
        *replaced = at != SIZE_MAX;
        PutRecord(np, WithBody(node, b));
        return true;
    }

    bool OpAddNavmesh(const Value& op) {
        NodePtr keepAlive = doc.rootPtr();
        const std::string cellText = StrOr(op, "cell", "");
        if (cellText.empty()) return Fail("bad_op", "add-navmesh needs cell: the CELL as Owner.esm:XXXXXX");
        uint32_t cs = 0;
        if (!ResolveForm(cellText, &cs)) return false;
        navprims::GeometrySpec g;
        if (!NpGeometry(op, &g)) return false;
        if (g.grid == navprims::GridMode::Keep) return Fail("bad_op", "add-navmesh: grid keep has no grid to keep in a new navmesh (build or empty)");
        const bool wantNavi = BoolOr(op, "navi", false);
        int64_t crc = 0xA5E9A03Cll;
        if (const Value* c = op.Find("crc"))
            if (!NpWhole(*c, &crc) || crc < 0 || crc > 0xFFFFFFFFll) return Fail("bad_op", "crc is a 32-bit number");
        // The cell, in this plugin.
        if (!doc.Find(cs)) {
            if (e.dataDir_.empty() || (cs >> 24) >= e.masters_.size()) return Fail("not_found", cellText + " is not in " + doc.name() + ": copy it as an override first (copy-as-override), or give --data so it is copied from its master");
            Value cop = Value::Map();
            cop.Set("op", Value::Str("copy-as-override"));
            cop.Set("from", Value::Str(std::filesystem::path(e.dataDir_ + L"\\" + WidenUtf8(e.masters_[cs >> 24])).u8string()));
            cop.Set("form", Value::Str(cellText));
            if (!OpCopy(cop)) return false;
            if (!doc.Find(cs)) return Fail("not_found", cellText + " was copied but cannot be found");
        }
        Path cellPath;
        uint32_t cstored = 0;
        if (!FindUnique(cellText, op, &cellPath, &cstored)) return false;
        if (TypeOf(*doc.At(cellPath)) != "CELL") return Fail("bad_parent", cellText + " is a " + TypeOf(*doc.At(cellPath)) + ", not a CELL");
        uint32_t world = 0;
        const CellKind kind = KindOfCell(cellPath, &world);
        if (kind == CellKind::Persistent) return Fail("bad_parent", cellText + " is its world's persistent cell: it has no grid position and no navmeshes");
        if (kind == CellKind::Unknown) return Fail("bad_parent", cellText + ": the cell's place in the plugin could not be told");
        int32_t gx = 0, gy = 0;
        if (kind == CellKind::Grid) {
            OwnedBody cb;
            if (!LoadBody(*doc.At(cellPath), &cb)) return false;
            const size_t xi = FindSub(cb, "XCLC");
            if (xi == SIZE_MAX || cb.subs[xi].size < 8) return Fail("bad_parent", cellText + " has no XCLC: its grid position is not known");
            gx = static_cast<int32_t>(U32(cb.subs[xi].data)), gy = static_cast<int32_t>(U32(cb.subs[xi].data + 4));
            if (gx < -32768 || gx > 32767 || gy < -32768 || gy > 32767) return Fail("bad_parent", cellText + ": the grid position does not fit the navmesh header (16 bits)");
        }
        uint8_t header[16];
        navprims::NvnmHeader(static_cast<uint32_t>(crc), kind == CellKind::Grid ? world : 0, static_cast<int16_t>(gx), static_cast<int16_t>(gy), cstored, header);
        navfin::Nav nav;
        nav.exterior = kind == CellKind::Grid, nav.gx = gx, nav.gy = gy, nav.crc = static_cast<uint32_t>(crc);
        std::string why;
        if (!navprims::SetGeometry(&nav, g, false, &why)) return Fail("bad_geometry", "the geometry: " + why);
        Bytes nvnm;
        if (!NpSerialize(nav, header, &nvnm, "the new navmesh")) return false;
        std::string hex;
        {
            static const char* const d = "0123456789ABCDEF";
            for (uint8_t c : nvnm) hex += d[c >> 4], hex += d[c & 15];
        }
        Value sub = Value::Map();
        sub.Set("sig", Value::Str("NVNM"));
        sub.Set("raw", Value::Str(hex));
        Value subs = Value::List();
        subs.Items().push_back(std::move(sub));
        Value add = Value::Map();
        add.Set("op", Value::Str("add-record"));
        add.Set("type", Value::Str("NAVM"));
        add.Set("parent", Value::Str(FormKey(cstored)));
        add.Set("subs", std::move(subs));
        if (const Value* id = op.Find("objectId")) add.Set("objectId", *id);
        else if (const Value* id2 = op.Find("object-id")) add.Set("objectId", *id2);
        if (!OpAddRecord(add)) return false;
        const std::string newForm = res.newForm;
        uint32_t ns = 0;
        if (!ResolveForm(newForm, &ns, true) || !doc.Find(ns)) return Fail("internal", newForm + " was added but cannot be found");
        if (BoolOr(op, "compressed", true)) {
            const Path np = (*doc.Find(ns))[0];
            auto c = std::make_shared<Node>(*doc.At(np));
            SetU32(c.get(), 8, c->flags() | kFlagCompressed);
            PutRecord(np, c);
        }
        Value rep = Value::Map();
        rep.Set("op", Value::Str("add-navmesh"));
        rep.Set("navmesh", Value::Str(newForm));
        rep.Set("cell", Value::Str(FormKey(cstored)));
        rep.Set("exterior", Value::Bool(kind == CellKind::Grid));
        if (kind == CellKind::Grid) {
            Value gp = Value::List();
            gp.Items().push_back(Value::Int(gx)), gp.Items().push_back(Value::Int(gy));
            rep.Set("grid", std::move(gp));
        }
        rep.Set("vertices", Value::Int(static_cast<int64_t>(nav.verts.size())));
        rep.Set("triangles", Value::Int(static_cast<int64_t>(nav.tris.size())));
        rep.Set("grid_divisor", Value::Int(nav.divisor));
        rep.Set("cover_triangles", Value::Int(static_cast<int64_t>(nav.cover.size())));
        rep.Set("grid_mode", Value::Str(g.grid == navprims::GridMode::Empty ? "empty" : "build"));
        if (wantNavi) {
            Path np;
            if (!NpEnsureNavi(&np)) return false;
            navfin::NviContext ctx;
            ctx.hasInfo = [](navfin::Handle) { return true; };
            navfin::Nvmi en = navfin::BuildNvmi(ns, nav, 0, 0.0f, ctx);
            en.crc = static_cast<uint32_t>(crc);
            if (kind == CellKind::Grid) en.world = world, en.cell = 0, en.gx = static_cast<int16_t>(gx), en.gy = static_cast<int16_t>(gy);
            else en.world = 0, en.cell = cstored;
            bool replaced = false;
            if (!NpPutNvmi(np, ns, en, &replaced)) return false;
            Changed(newForm, "add-navmesh", "NAVI.NVMI", "none", "added");
            rep.Set("navi", Value::Str(FormKey(doc.At(np)->formId())));
            Warn("the info entry has no island bounds and the cell's other entries were not touched: finalize-navmesh makes the bounds of the cell");
        }
        if (!RefreshHedr()) return false;
        res.navops = JsonOf(rep);
        return true;
    }

    // --- split-disconnected-parts --------------------------------------------------------------------------------------
    // {"op":"split-disconnected-parts","form":N,"split-formids":"next|ck"}: what the Creation Kit does to a navmesh with several disconnected parts when it
    // saves, and nothing else (finalize-navmesh does it too, with split-disconnected-parts yes). The part with triangle 0 stays; each other part
    // becomes a new navmesh in the same cell, in the order of its lowest triangle, with its triangles and vertices in the order the report of
    // finalize-navmesh gives (disconnected_parts). New FormIDs: the plugin's next object ID and one more for each (split-formids next), or the next object ID +
    // 0x5100 and one more for each, as the Creation Kit gives them (ck). The neighbours' portals into triangles that moved are removed (the new
    // navmeshes keep theirs: one-way portals until the cell is finalized); a portal into a triangle that stays but has another index follows it. The door
    // links move with their triangles and the doors' XNDP follow. The new navmeshes get info entries, and the entries of the navmeshes changed are made
    // again. Only when every edge of the navmesh is consistent (split_blocked otherwise). The navmesh is looked for in the plugin and the load order
    // (--data, --load-order); a master's navmesh becomes an override.

    bool OpSplitDisconnectedParts(const Value& op) {
        std::string form = StrOr(op, "form", "");
        if (form.empty()) form = StrOr(op, "navmesh", "");
        if (form.empty()) return Fail("bad_op", "split-disconnected-parts needs form: the NAVM as Owner.esm:XXXXXX");
        Value fin = Value::Map();
        fin.Set("op", Value::Str("finalize-navmesh"));
        fin.Set("split-only", Value::Str(form));
        fin.Set("split-disconnected-parts", Value::Str("yes"));
        for (const char* k : {"split-formids", "split-neighbours", "plan"})
            if (const Value* v = op.Find(k)) fin.Set(k, *v);
        if (!OpFinalizeNavmesh(fin)) return false;
        Value rep = Value::Map();
        rep.Set("op", Value::Str("split-disconnected-parts"));
        rep.Set("navmesh", Value::Str(form));
        Value fv;
        std::string perr;
        if (!res.report.empty() && ParseJson(res.report, &fv, &perr))
            if (const Value* sp = fv.Find("split_disconnected_parts")) rep.Set("split", *sp);
        res.navops = JsonOf(rep);
        return true;
    }
