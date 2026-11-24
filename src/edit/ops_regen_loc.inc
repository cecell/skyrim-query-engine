    // --- regenerate-locations ------------------------------------------------------------------------------------------
    // Included inside Editor::Impl (ops.cpp). The Creation Kit rebuilds the lists of a location (LCTN) on every save from
    // the placed references and cells; this op does the same (see OpHelp: "regenerate-locations"). All of it follows the
    // behaviour seen in saved plugins: lists are kept as sets, the order of the entries is the cell order of the file.
    //
    //   a location this plugin defines: LCPR / LCUN / LCSR / LCEC, from this plugin's references and cells alone;
    //   an override of a master's location: ACxx / RCxx, the difference between the location as the masters leave it
    //   (the defining master's lists, plus what later masters add and remove) and as this plugin's references and cells
    //   then make it.

    struct LocFail {
        std::string code, message;
    };

    // One list entry: the fields of a row as numbers. PR (LCPR, ACPR): ref, world or cell, grid. UN: npc, actor ref,
    // location. SR: reference type, ref, world or cell, grid. RC (RCPR, RCUN, RCSR): the ID. EC: world, grid.
    // EP: ref, enable parent, the flag word. The grid is the two int16 as they lie in the file (y, then x).
    using LocEnt = std::array<uint32_t, 4>;
    using LocList = std::vector<LocEnt>;
    using LocLists = std::map<std::string, LocList>;

    enum LocKind { kLocPr, kLocUn, kLocSr, kLocRc, kLocEc, kLocEp, kLocNone };

    static LocKind LocKindOf(const std::string& sig) {
        if (sig == "LCPR" || sig == "ACPR") return kLocPr;
        if (sig == "LCUN" || sig == "ACUN") return kLocUn;
        if (sig == "LCSR" || sig == "ACSR") return kLocSr;
        if (sig == "RCPR" || sig == "RCUN" || sig == "RCSR") return kLocRc;
        if (sig == "LCEC" || sig == "ACEC" || sig == "RCEC") return kLocEc;
        if (sig == "LCEP" || sig == "ACEP") return kLocEp;
        return kLocNone;
    }

    static uint32_t LocGrid(int32_t gx, int32_t gy) { return uint32_t(uint16_t(int16_t(gy))) | uint32_t(uint16_t(int16_t(gx))) << 16; }
    static constexpr uint32_t kLocNoGrid = 32767u | 32767u << 16;

    // The ID fields of an entry that name forms (converted from another file's master list).
    static std::vector<int> LocIdFields(LocKind k) {
        switch (k) {
            case kLocPr: return {0, 1};
            case kLocUn: return {0, 1, 2};
            case kLocSr: return {0, 1, 2};
            case kLocRc: return {0};
            case kLocEc: return {0};
            case kLocEp: return {0, 1};
            default: return {};
        }
    }

    // A subrecord's entries, IDs converted by conv (UINT32_MAX: no owner: the entry is dropped, counted in *dropped).
    static void LocParse(const std::string& sig, const uint8_t* d, size_t n, const std::function<uint32_t(uint32_t)>& conv, LocList* out,
                         size_t* dropped) {
        const LocKind k = LocKindOf(sig);
        auto put = [&](LocEnt e) {
            for (int f : LocIdFields(k)) {
                if (e[f] == 0) continue;
                e[f] = conv(e[f]);
                if (e[f] == UINT32_MAX) {
                    ++*dropped;
                    return;
                }
            }
            out->push_back(e);
        };
        if (k == kLocEc) {
            if (n < 4) return;
            const uint32_t world = U32(d);
            for (size_t p = 4; p + 4 <= n; p += 4) put({world, U32(d + p), 0, 0});
            return;
        }
        const size_t sz = k == kLocSr ? 16 : k == kLocRc ? 4 : 12;
        for (size_t p = 0; p + sz <= n; p += sz) {
            switch (k) {
                case kLocPr: put({U32(d + p), U32(d + p + 4), U32(d + p + 8), 0}); break;
                case kLocUn: put({U32(d + p), U32(d + p + 4), U32(d + p + 8), 0}); break;
                case kLocSr: put({U32(d + p), U32(d + p + 4), U32(d + p + 8), U32(d + p + 12)}); break;
                case kLocRc: put({U32(d + p), 0, 0, 0}); break;
                case kLocEp: put({U32(d + p), U32(d + p + 4), U32(d + p + 8), 0}); break;
                default: break;
            }
        }
    }

    // The subrecord bytes of a list: one subrecord, or one a world for cells.
    static std::vector<Bytes> LocEncode(const std::string& sig, const LocList& l) {
        const LocKind k = LocKindOf(sig);
        std::vector<Bytes> out;
        auto u32 = [](Bytes* b, uint32_t v) {
            for (int i = 0; i < 4; ++i) b->push_back(static_cast<uint8_t>(v >> (8 * i)));
        };
        if (l.empty()) return out;
        if (k == kLocEc) {
            std::vector<uint32_t> worlds;
            for (const LocEnt& e : l)
                if (std::find(worlds.begin(), worlds.end(), e[0]) == worlds.end()) worlds.push_back(e[0]);
            for (uint32_t w : worlds) {
                Bytes b;
                u32(&b, w);
                for (const LocEnt& e : l)
                    if (e[0] == w) u32(&b, e[1]);
                out.push_back(std::move(b));
            }
            return out;
        }
        Bytes b;
        for (const LocEnt& e : l) {
            switch (k) {
                case kLocPr:
                case kLocUn:
                case kLocEp: u32(&b, e[0]), u32(&b, e[1]), u32(&b, e[2]); break;
                case kLocSr: u32(&b, e[0]), u32(&b, e[1]), u32(&b, e[2]), u32(&b, e[3]); break;
                case kLocRc: u32(&b, e[0]); break;
                default: break;
            }
        }
        out.push_back(std::move(b));
        return out;
    }

    static const std::vector<std::string>& LocAllSigs() {
        static const std::vector<std::string> s = {"LCPR", "ACPR", "RCPR", "LCUN", "ACUN", "RCUN", "LCSR", "ACSR",
                                                   "RCSR", "ACEC", "RCEC", "LCEC", "LCEP", "ACEP"};
        return s;
    }

    // The lists a location record holds, as numbers. conv maps the file's FormIDs to this plugin's.
    LocLists LocListsOf(const Node& rec, const std::function<uint32_t(uint32_t)>& conv, size_t* dropped) {
        Bytes scratch;
        const uint8_t* body;
        size_t size;
        if (!Document::PlainBody(rec, &scratch, &body, &size)) throw LocFail{"opaque_record", "the compressed body of a location will not inflate"};
        ParsedBody p = ParseBody(body, size);
        if (p.issue != BodyIssue::None) throw LocFail{"opaque_record", "a location's body cannot be split exactly"};
        LocLists out;
        for (const SubView& s : p.subs) {
            const std::string sig = SigText(s.sig);
            if (LocKindOf(sig) == kLocNone) continue;
            LocParse(sig, s.data, s.size, conv, &out[sig], dropped);
        }
        return out;
    }

    static void LocAddUnique(LocList* l, const LocEnt& e) {
        if (std::find(l->begin(), l->end(), e) == l->end()) l->push_back(e);
    }
    static bool LocSameSet(LocList a, LocList b) {
        std::sort(a.begin(), a.end());
        a.erase(std::unique(a.begin(), a.end()), a.end());
        std::sort(b.begin(), b.end());
        b.erase(std::unique(b.begin(), b.end()), b.end());
        return a == b;
    }
    static bool LocHas(const LocList& l, const LocEnt& e) { return std::find(l.begin(), l.end(), e) != l.end(); }
    // Entries of l not in other, in l's order.
    static LocList LocMinus(const LocList& l, const LocList& other) {
        LocList out;
        for (const LocEnt& e : l)
            if (!LocHas(other, e)) LocAddUnique(&out, e);
        return out;
    }

    // What a placed reference holds that the lists are made from.
    struct LocRefFacts {
        uint32_t base = 0, xlcn = 0, xlrl = 0;
        std::vector<uint32_t> xlrt;
        bool hasPos = false;
        float pos[3] = {0, 0, 0};
    };
    void LocReadRef(const Node& n, LocRefFacts* f) {
        Bytes scratch;
        const uint8_t* body;
        size_t size;
        if (!Document::PlainBody(n, &scratch, &body, &size)) throw LocFail{"opaque_record", FormKey(n.formId()) + ": the compressed body will not inflate"};
        ParsedBody p = ParseBody(body, size);
        if (p.issue != BodyIssue::None) throw LocFail{"opaque_record", FormKey(n.formId()) + ": the body cannot be split exactly"};
        for (const SubView& s : p.subs) {
            if (SigIs(s.sig, "NAME") && s.size >= 4) f->base = U32(s.data);
            else if (SigIs(s.sig, "XLCN") && s.size >= 4) f->xlcn = U32(s.data);
            else if (SigIs(s.sig, "XLRL") && s.size >= 4) f->xlrl = U32(s.data);
            else if (SigIs(s.sig, "XLRT") && s.size >= 4) f->xlrt.push_back(U32(s.data));
            else if (SigIs(s.sig, "DATA") && s.size >= 12) {
                f->hasPos = true;
                std::memcpy(f->pos, s.data, 12);
            }
        }
    }
    // A subrecord of a record, or false; a body that will not inflate is never read as empty.
    bool LocSub(const Node& n, const char* sig, Bytes* out) {
        bool opaque = false;
        const bool found = RegenSub(n, sig, out, &opaque);
        if (opaque) throw LocFail{"opaque_record", FormKey(n.formId()) + ": the compressed body will not inflate"};
        return found;
    }
    // A cell's XLCN (0: none), as its file stores it.
    uint32_t LocReadCellXlcn(const Node& n) {
        if (n.flags() & kFlagDeleted) return 0;
        Bytes x;
        if (LocSub(n, "XLCN", &x) && x.size() >= 4) return U32(x.data());
        return 0;
    }

    struct LocCell {
        uint32_t id = 0;
        int kind = 0;  // 0 interior, 1 grid cell, 2 the world's persistent cell
        uint32_t world = 0;
        int32_t gx = 0, gy = 0;
        bool hasGrid = false, deleted = false;
        uint32_t xlcn = 0;
        size_t ord = 0;  // position among the plugin's cells
        Path path;
    };
    struct LocRef {
        uint32_t id = 0;
        Path path;
        bool actor = false, deleted = false;
        uint32_t cell = 0;
        LocRefFacts f;
    };
    struct LocScan {
        std::vector<LocRef> refs;
        std::map<uint32_t, LocCell> cells;
        std::vector<std::pair<uint32_t, Path>> lctns;
    };

    void LocWalk(const Node& g, Path& path, uint32_t world, int gtype, uint32_t cell, LocScan* s) {
        for (uint32_t i = 0; i < g.children.size(); ++i) {
            const Node& c = *g.children[i];
            path.push_back(i);
            if (c.isGroup) {
                const int t = static_cast<int>(c.groupType());
                LocWalk(c, path, t == 1 ? c.groupLabel() : world, t, t == 6 ? c.groupLabel() : cell, s);
            } else if (SigIs(c.sig(), "CELL")) {
                LocCell lc;
                lc.id = c.formId();
                lc.path = path;
                lc.deleted = (c.flags() & kFlagDeleted) != 0;
                lc.xlcn = LocReadCellXlcn(c);
                lc.ord = s->cells.size();
                bool known = true;
                if (gtype == 2 || gtype == 3) lc.kind = 0;
                else if (gtype == 5) lc.kind = 1, lc.world = world;
                else if (gtype == 1) lc.kind = 2, lc.world = world;
                else known = false;
                if (known && lc.kind == 1) lc.hasGrid = GridOf(c, &lc.gx, &lc.gy);
                if (known) s->cells[lc.id] = lc;
            } else if (SigIs(c.sig(), "REFR") || SigIs(c.sig(), "ACHR")) {
                if ((gtype == 8 || gtype == 9) && cell) {
                    LocRef r;
                    r.id = c.formId();
                    r.path = path;
                    r.actor = SigIs(c.sig(), "ACHR");
                    r.deleted = (c.flags() & kFlagDeleted) != 0;
                    r.cell = cell;
                    LocReadRef(c, &r.f);
                    s->refs.push_back(std::move(r));
                }
            } else if (SigIs(c.sig(), "LCTN")) {
                s->lctns.push_back({c.formId(), path});
            }
            path.pop_back();
        }
    }

    // What the regeneration reads from the masters, kept for the run.
    struct LocCache {
        std::map<std::tuple<uint32_t, int32_t, int32_t>, std::pair<bool, uint32_t>> grid;
        std::map<uint32_t, uint32_t> cellXlcn;  // master cells
        std::map<uint32_t, bool> unique;
    };
    LocCache locCache_;

    [[noreturn]] void LocNeedsData(const std::string& what) {
        throw LocFail{"needs_data", what + ": the masters' files were not found or could not be read; give --data"};
    }

    // The world's cell at a grid: here or in the masters. *cell: its FormID as this plugin stores it.
    bool LocGridCell(uint32_t world, int32_t gx, int32_t gy, uint32_t* cell) {
        if (gx < -32768 || gx > 32767 || gy < -32768 || gy > 32767) return false;
        auto key = std::make_tuple(world, gx, gy);
        if (auto it = locCache_.grid.find(key); it != locCache_.grid.end()) {
            *cell = it->second.second;
            return it->second.first;
        }
        bool found = false;
        uint32_t id = 0;
        Path p;
        if (GridCellIn(doc, world, gx, gy, &p)) {
            found = true;
            id = doc.At(p)->formId();
        } else if (world >> 24 < SelfIndex()) {
            MasterHit hit;
            uint32_t c = 0;
            int r = GridCellInMasters(world, gx, gy, &hit, &c);
            if (r < 0) LocNeedsData("the cells of " + FormKey(world));
            if (r == 1) found = true, id = c;
        }
        locCache_.grid[key] = {found, id};
        *cell = id;
        return found;
    }

    // A cell's location as this plugin sees the cell: its own record, else the last master's. 0: none.
    uint32_t LocCellXlcn(const LocScan& s, uint32_t cell) {
        if (auto it = s.cells.find(cell); it != s.cells.end()) return it->second.deleted ? 0 : it->second.xlcn;
        if (auto it = locCache_.cellXlcn.find(cell); it != locCache_.cellXlcn.end()) return it->second;
        uint32_t out = 0;
        if (cell >> 24 < SelfIndex()) {
            MasterHit hit;
            int r = FindInMasters(cell, &hit);
            if (r < 0) LocNeedsData("the cell " + FormKey(cell));
            if (r == 1) {
                uint32_t v = LocReadCellXlcn(*hit.d->At(hit.path));
                if (v) {
                    v = OursFrom(*hit.d, hit.masters, v);
                    out = v == UINT32_MAX ? 0 : v;
                }
            }
        }
        locCache_.cellXlcn[cell] = out;
        return out;
    }

    // Whether the actor's base NPC_ has the Unique flag (its own record, else the last master's).
    bool LocUnique(uint32_t npc) {
        if (!npc) return false;
        if (auto it = locCache_.unique.find(npc); it != locCache_.unique.end()) return it->second;
        bool u = false;
        auto flagsOf = [&](const Node& n) {
            Bytes acbs;
            return LocSub(n, "ACBS", &acbs) && acbs.size() >= 4 && (U32(acbs.data()) & 0x20) != 0;
        };
        if (const auto* f = doc.Find(npc); f && !f->empty()) {
            u = flagsOf(*doc.At((*f)[0]));
        } else if (npc >> 24 < SelfIndex()) {
            MasterHit hit;
            int r = FindInMasters(npc, &hit);
            if (r < 0) LocNeedsData("the NPC " + FormKey(npc));
            if (r == 1) u = flagsOf(*hit.d->At(hit.path));
        }
        locCache_.unique[npc] = u;
        return u;
    }

    // The cell key of a reference's entries: world or cell, grid, and the cell's place in the file (for the order).
    struct LocKey {
        uint32_t wc = 0, grid = kLocNoGrid;
        size_t ord = 0;
    };
    LocKey LocKeyOf(const LocScan& s, const LocRef& r) {
        const LocCell& c = s.cells.at(r.cell);
        LocKey k;
        k.ord = c.ord;
        if (c.kind == 0) {
            k.wc = c.id;
            return k;
        }
        k.wc = c.world;
        uint32_t gc = 0;
        if (r.f.hasPos) {
            const int32_t gx = GridAt(r.f.pos[0]), gy = GridAt(r.f.pos[1]);
            if (LocGridCell(c.world, gx, gy, &gc)) {
                k.grid = LocGrid(gx, gy);
                auto it = s.cells.find(gc);
                k.ord = it != s.cells.end() ? it->second.ord : s.cells.size() + 1;
            }
        }
        return k;
    }

    // The location of the cell a reference stands in. A persistent reference of a world stands in the grid cell at its
    // position (none: the world has no cell there).
    uint32_t LocCellLocationOf(const LocScan& s, const LocRef& r) {
        const LocCell& c = s.cells.at(r.cell);
        if (c.kind != 2) return LocCellXlcn(s, c.id);
        if (!r.f.hasPos) return 0;
        uint32_t gc = 0;
        if (!LocGridCell(c.world, GridAt(r.f.pos[0]), GridAt(r.f.pos[1]), &gc)) return 0;
        return LocCellXlcn(s, gc);
    }

    // The entries the plugin's references make for location L.
    struct LocMade {
        LocList pr, un, sr, ec;
        std::vector<uint32_t> xlrlRefs;  // listed in the reference-type list
    };

    LocMade LocMakeFor(const LocScan& s, const std::vector<size_t>& order, uint32_t L) {
        LocMade m;
        for (size_t ix : order) {
            const LocRef& r = s.refs[ix];
            if (r.deleted) continue;
            const bool own = r.f.xlcn == L;
            const bool sr = !r.f.xlrt.empty();
            if (!own && !sr) continue;
            const uint32_t loc = LocCellLocationOf(s, r);
            const bool inSr = sr && loc == L;
            if (!own && !inSr) continue;
            const LocKey k = LocKeyOf(s, r);
            if (own) {
                LocAddUnique(&m.pr, {r.id, k.wc, k.grid, 0});
                if (r.actor && LocUnique(r.f.base)) LocAddUnique(&m.un, {r.f.base, r.id, loc, 0});
            }
            if (inSr) {
                for (uint32_t t : r.f.xlrt) LocAddUnique(&m.sr, {t, r.id, k.wc, k.grid});
                m.xlrlRefs.push_back(r.id);
            }
        }
        for (const auto& [id, c] : s.cells)
            if (c.kind == 1 && !c.deleted && c.xlcn == L && c.hasGrid) LocAddUnique(&m.ec, {c.world, LocGrid(c.gx, c.gy), 0, 0});
        return m;
    }

    // Where a new list subrecord goes in a location: after the last subrecord whose place in the Creation Kit's order is
    // at or before its own.
    int LocRank(const std::string& sig) {
        const auto* order = e.data_->order.Of("LCTN");
        if (order) {
            for (const auto& en : *order)
                if (SigText(en.sig) == sig) return en.position;
            return 100000;
        }
        static const char* const kOrder[] = {"EDID", "VMAD", "LCPR", "ACPR", "RCPR", "LCUN", "ACUN", "RCUN", "LCSR", "ACSR",
                                             "RCSR", "ACEC", "RCEC", "LCEC", "LCID", "ACID", "LCEP", "ACEP"};
        int i = 0;
        for (const char* k : kOrder) {
            if (sig == k) return i;
            ++i;
        }
        return 100000;
    }

    bool OpRegenerateLocations(const Value& op) {
        try {
            return RegenLocationLists(op);
        } catch (const LocFail& f) {
            return Fail(f.code.c_str(), f.message);
        }
    }

    // inRegenerate: called by regenerate (what "location-lists"): its keys were checked there, it does every
    // location, and it reports "unchanged" itself.
    bool RegenLocationLists(const Value& op, bool inRegenerate = false) {
        for (const auto& kv : op.Members()) {
            if (inRegenerate) break;
            const std::string& k = kv.first;
            if (k == "op" || k == "form" || k == "confirm" || k == "force") continue;
            return Fail("bad_op", "regenerate-locations has no key " + k + " (it takes form, to do one location)");
        }
        LocScan scan;
        {
            Path path;
            LocWalk(doc.root(), path, 0, -1, 0, &scan);
        }
        std::vector<std::pair<uint32_t, Path>> targets = scan.lctns;
        if (const Value* fv = inRegenerate ? nullptr : op.Find("form"); fv && fv->IsString()) {
            Path p;
            uint32_t stored;
            if (!FindUnique(fv->AsString(), op, &p, &stored)) return false;
            if (TypeOf(*doc.At(p)) != "LCTN") return Fail("bad_form", fv->AsString() + " is a " + TypeOf(*doc.At(p)) + ", not an LCTN");
            targets = {{stored, p}};
        } else if (op.Find("form")) {
            return Fail("bad_op", "form: Owner.esm:XXXXXX");
        }

        // The references in the order of their cells, file order inside a cell.
        std::vector<size_t> order(scan.refs.size());
        for (size_t i = 0; i < order.size(); ++i) order[i] = i;
        {
            std::vector<size_t> ord(scan.refs.size());
            for (size_t i = 0; i < ord.size(); ++i) {
                auto it = scan.cells.find(scan.refs[i].cell);
                ord[i] = it == scan.cells.end() ? SIZE_MAX : LocKeyOf(scan, scan.refs[i]).ord;
            }
            std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) { return ord[a] < ord[b]; });
            order.erase(std::remove_if(order.begin(), order.end(), [&](size_t i) { return ord[i] == SIZE_MAX; }), order.end());
        }

        std::map<uint32_t, uint32_t> xlrlWanted;  // reference -> its location
        std::set<uint32_t> regenerated;           // the locations done
        size_t changedLists = 0, changedLocations = 0, dropped = 0;

        for (const auto& [lid, lpath] : targets) {
            const Node& lrec = *doc.At(lpath);
            if (lrec.flags() & kFlagDeleted) continue;
            const bool isNew = lid >> 24 >= SelfIndex();
            LocMade made = LocMakeFor(scan, order, lid);
            LocLists want;  // by signature; absent: none
            std::vector<std::string> managed;
            if (isNew) {
                want["LCPR"] = made.pr;
                want["LCUN"] = made.un;
                want["LCSR"] = made.sr;
                want["LCEC"] = made.ec;
                managed = {"LCPR", "ACPR", "RCPR", "LCUN", "ACUN", "RCUN", "LCSR", "ACSR", "RCSR", "ACEC", "RCEC", "LCEC"};
            } else {
                LocOverrideLists(scan, order, lid, &want, &dropped, &made.xlrlRefs);
                managed = {"LCPR", "ACPR", "RCPR", "LCUN", "ACUN", "RCUN", "LCSR", "ACSR", "RCSR", "ACEC", "RCEC", "LCEC", "LCEP", "ACEP"};
            }
            for (uint32_t r : made.xlrlRefs) xlrlWanted[r] = lid;
            regenerated.insert(lid);

            OwnedBody b;
            if (!LoadBody(lrec, &b)) return false;
            size_t unusedDropped = 0;
            LocLists have = LocListsOf(lrec, [](uint32_t v) { return v; }, &unusedDropped);
            bool any = false;
            for (const std::string& sig : managed) {
                const LocList empty;
                const LocList& w = want.count(sig) ? want[sig] : empty;
                const LocList& h = have.count(sig) ? have[sig] : empty;
                if (LocSameSet(w, h)) continue;
                // Remove what is there, write the new list in the Creation Kit's place for it.
                for (size_t i = b.subs.size(); i-- > 0;)
                    if (SigText(b.subs[i].sig) == sig) b.subs.erase(b.subs.begin() + i);
                const int rank = LocRank(sig);
                for (Bytes& bytes : LocEncode(sig, w)) {
                    size_t at = 0;
                    for (size_t i = 0; i < b.subs.size(); ++i)
                        if (LocRank(SigText(b.subs[i].sig)) <= rank) at = i + 1;
                    b.Insert(at, MakeSig(sig.c_str()), std::move(bytes));
                }
                Changed(FormKey(lid), "regenerate-locations", sig, std::to_string(h.size()) + " entries", std::to_string(w.size()) + " entries");
                ++changedLists;
                any = true;
            }
            if (any) {
                PutRecord(lpath, WithBody(lrec, b));
                ++changedLocations;
            }
        }

        // XLRL on the references the reference-type lists name.
        size_t xlrlSet = 0;
        for (const LocRef& r : scan.refs) {
            auto it = xlrlWanted.find(r.id);
            if (r.deleted) continue;
            if (it == xlrlWanted.end()) {
                // Not in any list now: an XLRL naming a location this run made the lists of goes.
                if (!r.f.xlrl || !regenerated.count(r.f.xlrl)) continue;
                const Node& node = *doc.At(r.path);
                OwnedBody b;
                if (!LoadBody(node, &b)) return false;
                const size_t at = FindSub(b, "XLRL");
                if (at == SIZE_MAX) continue;
                b.subs.erase(b.subs.begin() + at);
                Changed(FormKey(r.id), "regenerate-locations", "XLRL", JsonText(FormKey(r.f.xlrl)), "null");
                PutRecord(r.path, WithBody(node, b));
                ++xlrlSet;
                continue;
            }
            if (r.f.xlrl == it->second) continue;
            const Node& node = *doc.At(r.path);
            OwnedBody b;
            if (!LoadBody(node, &b)) return false;
            Bytes v(4);
            PutU32(v.data(), it->second);
            const size_t at = FindSub(b, "XLRL");
            if (at != SIZE_MAX) {
                b.Replace(at, std::move(v));
            } else {
                size_t where = 0;
                std::string why;
                if (!SlotByOrder(TypeOf(node), b, MakeSig("XLRL"), &where, &why)) return Fail("internal", "XLRL of " + FormKey(r.id) + ": " + why);
                b.Insert(where, MakeSig("XLRL"), std::move(v));
            }
            Changed(FormKey(r.id), "regenerate-locations", "XLRL", r.f.xlrl ? JsonText(FormKey(r.f.xlrl)) : "null", JsonText(FormKey(it->second)));
            PutRecord(r.path, WithBody(node, b));
            ++xlrlSet;
        }
        if (dropped) Warn(std::to_string(dropped) + " list entries of the masters name a form this plugin has no master for; left out");
        res.counts["locations"] = targets.size();
        res.counts["locations_changed"] = changedLocations;
        res.counts["lists_written"] = changedLists;
        res.counts["xlrl_set"] = xlrlSet;
        if (!changedLists && !xlrlSet && !inRegenerate) Changed(doc.name(), "unchanged", "location-lists", "", "");
        return true;
    }

    // The ACxx / RCxx lists of an override of a master's location, in *want.
    void LocOverrideLists(const LocScan& s, const std::vector<size_t>& order, uint32_t L, LocLists* want, size_t* dropped, std::vector<uint32_t>* xlrlRefs) {
        const uint32_t owner = L >> 24;
        LocLists base;  // the defining master's LC lists
        LocList basePr, baseUn, baseSr, baseEc, baseEp;
        LocList pr, un, sr, ec, ep;  // the location as the masters leave it
        bool defined = false;
        for (uint32_t m = owner; m < SelfIndex(); ++m) {
            Document* d = MasterDocument(m);
            if (!d) LocNeedsData("the location " + FormKey(L) + " (defined in " + e.masters_[owner] + ")");
            const std::vector<std::string> dm = MastersOf(*d);
            const uint32_t local = TheirsOf(*d, dm, L);
            if (local == UINT32_MAX) continue;
            const auto* f = d->Find(local);
            if (!f || f->empty()) continue;
            const Node& rec = *d->At((*f)[0]);
            if (rec.flags() & kFlagDeleted) continue;
            LocLists ls = LocListsOf(rec, [&](uint32_t v) { return v == 0 ? 0 : OursFrom(*d, dm, v); }, dropped);
            if (m == owner) {
                defined = true;
                basePr = pr = ls["LCPR"];
                baseUn = un = ls["LCUN"];
                baseSr = sr = ls["LCSR"];
                baseEc = ec = ls["LCEC"];
                baseEp = ep = ls["LCEP"];
                continue;
            }
            for (const LocEnt& x : ls["ACPR"]) LocAddUnique(&pr, x);
            for (const LocEnt& x : ls["ACUN"]) LocAddUnique(&un, x);
            for (const LocEnt& x : ls["ACSR"]) LocAddUnique(&sr, x);
            for (const LocEnt& x : ls["ACEC"]) LocAddUnique(&ec, x);
            for (const LocEnt& x : ls["ACEP"]) {
                bool have = false;
                for (const LocEnt& y : ep) have = have || y[0] == x[0];
                if (!have) ep.push_back(x);
            }
            for (const LocEnt& x : ls["RCPR"]) pr.erase(std::remove_if(pr.begin(), pr.end(), [&](const LocEnt& y) { return y[0] == x[0]; }), pr.end());
            for (const LocEnt& x : ls["RCUN"]) un.erase(std::remove_if(un.begin(), un.end(), [&](const LocEnt& y) { return y[0] == x[0]; }), un.end());
            for (const LocEnt& x : ls["RCSR"]) sr.erase(std::remove_if(sr.begin(), sr.end(), [&](const LocEnt& y) { return y[1] == x[0]; }), sr.end());
            for (const LocEnt& x : ls["RCEC"]) ec.erase(std::remove(ec.begin(), ec.end(), x), ec.end());
        }
        if (!defined) return;  // the location is in no master's file: nothing to compare with

        // The plugin's references, in file order: what its override of a reference took out of the location, then what it puts in.
        for (const LocRef& r : s.refs) {
            if (r.id >> 24 < SelfIndex()) {
                MasterHit hit;
                int fr = FindInMasters(r.id, &hit);
                if (fr < 0) LocNeedsData("the reference " + FormKey(r.id));
                if (fr == 1) {
                    LocRefFacts mf;
                    LocReadRef(*hit.d->At(hit.path), &mf);
                    const uint32_t mx = mf.xlcn ? OursFrom(*hit.d, hit.masters, mf.xlcn) : 0;
                    const bool wasHere = !(hit.d->At(hit.path)->flags() & kFlagDeleted) && mx == L;
                    if (wasHere && (r.deleted || r.f.xlcn != L)) {
                        pr.erase(std::remove_if(pr.begin(), pr.end(), [&](const LocEnt& y) { return y[0] == r.id; }), pr.end());
                        un.erase(std::remove_if(un.begin(), un.end(), [&](const LocEnt& y) { return y[1] == r.id; }), un.end());
                        sr.erase(std::remove_if(sr.begin(), sr.end(), [&](const LocEnt& y) { return y[1] == r.id; }), sr.end());
                    }
                }
            }
        }
        // (Re)added: the entries this plugin's references make.
        const LocMade mine = LocMakeFor(s, order, L);
        for (const LocEnt& x : mine.pr) {
            pr.erase(std::remove_if(pr.begin(), pr.end(), [&](const LocEnt& y) { return y[0] == x[0]; }), pr.end());
            pr.push_back(x);
        }
        for (const LocEnt& x : mine.un) {
            un.erase(std::remove_if(un.begin(), un.end(), [&](const LocEnt& y) { return y[1] == x[1]; }), un.end());
            un.push_back(x);
        }
        for (const LocEnt& x : mine.sr) {
            sr.erase(std::remove_if(sr.begin(), sr.end(), [&](const LocEnt& y) { return y[0] == x[0] && y[1] == x[1]; }), sr.end());
            sr.push_back(x);
        }
        // Cells: this plugin's override of a cell the master had in the location, now out of it or deleted.
        for (const auto& [cid, c] : s.cells) {
            if (c.kind != 1 || !c.hasGrid || cid >> 24 >= SelfIndex()) continue;
            MasterHit hit;
            int fr = FindInMasters(cid, &hit);
            if (fr < 0) LocNeedsData("the cell " + FormKey(cid));
            if (fr != 1) continue;
            uint32_t mx = LocReadCellXlcn(*hit.d->At(hit.path));
            mx = mx ? OursFrom(*hit.d, hit.masters, mx) : 0;
            if (mx == L && (c.deleted || c.xlcn != L)) ec.erase(std::remove(ec.begin(), ec.end(), LocEnt{c.world, LocGrid(c.gx, c.gy), 0, 0}), ec.end());
        }
        for (const LocEnt& x : mine.ec) LocAddUnique(&ec, x);

        // The difference with the defining master's own lists.
        (*want)["ACPR"] = LocMinus(pr, basePr);
        (*want)["ACUN"] = LocMinus(un, baseUn);
        (*want)["ACSR"] = LocMinus(sr, baseSr);
        (*want)["ACEC"] = LocMinus(ec, baseEc);
        {
            // Enable parents come through for the references that belong to the location through a later master;
            // those the defining master's lists already hold are not repeated.
            LocList inBase;
            for (const LocEnt& x : basePr) inBase.push_back({x[0], 0, 0, 0});
            for (const LocEnt& x : baseUn) inBase.push_back({x[1], 0, 0, 0});
            for (const LocEnt& x : baseSr) inBase.push_back({x[1], 0, 0, 0});
            for (const LocEnt& x : LocMinus(ep, baseEp))
                if (!LocHas(inBase, {x[0], 0, 0, 0})) (*want)["ACEP"].push_back(x);
        }
        // XLRL: every reference of this plugin the final reference type list holds.
        xlrlRefs->clear();
        for (const LocRef& r : s.refs) {
            if (r.deleted) continue;
            for (const LocEnt& x : sr)
                if (x[1] == r.id) {
                    xlrlRefs->push_back(r.id);
                    break;
                }
        }
        for (const LocEnt& x : LocMinus(basePr, pr)) LocAddUnique(&(*want)["RCPR"], {x[0], 0, 0, 0});
        for (const LocEnt& x : LocMinus(baseUn, un)) {
            bool still = false;
            for (const LocEnt& y : un) still = still || y[0] == x[0];
            if (!still) LocAddUnique(&(*want)["RCUN"], {x[0], 0, 0, 0});
        }
        for (const LocEnt& x : LocMinus(baseSr, sr)) {
            bool still = false;
            for (const LocEnt& y : sr) still = still || y[1] == x[1];
            if (!still) LocAddUnique(&(*want)["RCSR"], {x[1], 0, 0, 0});
        }
        (*want)["RCEC"] = LocMinus(baseEc, ec);
    }

