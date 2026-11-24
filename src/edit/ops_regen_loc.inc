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

    enum LocKind { kLocPr, kLocUn, kLocSr, kLocRc, kLocEc, kLocEp, kLocId, kLocNone };

    static LocKind LocKindOf(const std::string& sig) {
        if (sig == "LCPR" || sig == "ACPR") return kLocPr;
        if (sig == "LCUN" || sig == "ACUN") return kLocUn;
        if (sig == "LCSR" || sig == "ACSR") return kLocSr;
        if (sig == "RCPR" || sig == "RCUN" || sig == "RCSR") return kLocRc;
        if (sig == "LCEC" || sig == "ACEC" || sig == "RCEC") return kLocEc;
        if (sig == "LCEP" || sig == "ACEP") return kLocEp;
        if (sig == "LCID" || sig == "ACID" || sig == "RCID") return kLocId;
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
            case kLocId: return {0};
            default: return {};
        }
    }

    // A subrecord's entries, IDs converted by conv (UINT32_MAX: no owner: the entry is dropped, counted in *dropped).
    // False when the size is not a whole number of entries (the rest is not read).
    static bool LocParse(const std::string& sig, const uint8_t* d, size_t n, const std::function<uint32_t(uint32_t)>& conv, LocList* out,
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
            if (n < 4) return n == 0;
            const uint32_t world = U32(d);
            for (size_t p = 4; p + 4 <= n; p += 4) put({world, U32(d + p), 0, 0});
            return n % 4 == 0;
        }
        const size_t sz = k == kLocSr ? 16 : (k == kLocRc || k == kLocId) ? 4 : 12;
        for (size_t p = 0; p + sz <= n; p += sz) {
            switch (k) {
                case kLocPr: put({U32(d + p), U32(d + p + 4), U32(d + p + 8), 0}); break;
                case kLocUn: put({U32(d + p), U32(d + p + 4), U32(d + p + 8), 0}); break;
                case kLocSr: put({U32(d + p), U32(d + p + 4), U32(d + p + 8), U32(d + p + 12)}); break;
                case kLocRc:
                case kLocId: put({U32(d + p), 0, 0, 0}); break;
                // The flag byte only: the three bytes after it are unused (the Creation Kit writes whatever is in memory).
                case kLocEp: put({U32(d + p), U32(d + p + 4), U32(d + p + 8) & 0xFF, 0}); break;
                default: break;
            }
        }
        return n % sz == 0;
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
                case kLocRc:
                case kLocId: u32(&b, e[0]); break;
                default: break;
            }
        }
        out.push_back(std::move(b));
        return out;
    }

    static const std::vector<std::string>& LocAllSigs() {
        static const std::vector<std::string> s = {"LCPR", "ACPR", "RCPR", "LCUN", "ACUN", "RCUN", "LCSR", "ACSR",
                                                   "RCSR", "ACEC", "RCEC", "LCEC", "LCEP", "ACEP", "LCID", "ACID", "RCID"};
        return s;
    }

    // The lists a location record holds, as numbers. conv maps the file's FormIDs to this plugin's.
    // *bad (when given) collects the signatures with a subrecord whose size is not a whole number of entries.
    LocLists LocListsOf(const Node& rec, const std::function<uint32_t(uint32_t)>& conv, size_t* dropped, std::set<std::string>* bad = nullptr) {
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
            if (!LocParse(sig, s.data, s.size, conv, &out[sig], dropped) && bad) bad->insert(sig);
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
    // As multisets: the enable parent and initially disabled lists hold an entry per list entry of a reference, equal ones too.
    static bool LocSameMulti(LocList a, LocList b) {
        std::sort(a.begin(), a.end());
        std::sort(b.begin(), b.end());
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
        std::vector<uint32_t> xlrt;  // as the record holds them; only the last counts
        bool hasPos = false;
        float pos[3] = {0, 0, 0};
        bool disabled = false;  // record flag 0x800 (Initially Disabled)
        bool hasXesp = false;
        uint32_t xespRef = 0, xespFlags = 0;  // the enable parent and its flag byte
        uint32_t LastXlrt() const { return xlrt.empty() ? 0 : xlrt.back(); }
    };
    // conv (when given) turns the file's FormIDs into this plugin's (a master's reference); UINT32_MAX: no owner.
    void LocReadRef(const Node& n, LocRefFacts* f, const std::function<uint32_t(uint32_t)>* conv = nullptr) {
        auto cv = [&](uint32_t v) { return conv && v ? (*conv)(v) : v; };
        f->disabled = (n.flags() & 0x800) != 0;
        Bytes scratch;
        const uint8_t* body;
        size_t size;
        if (!Document::PlainBody(n, &scratch, &body, &size)) throw LocFail{"opaque_record", FormKey(n.formId()) + ": the compressed body will not inflate"};
        ParsedBody p = ParseBody(body, size);
        if (p.issue != BodyIssue::None) throw LocFail{"opaque_record", FormKey(n.formId()) + ": the body cannot be split exactly"};
        for (const SubView& s : p.subs) {
            if (SigIs(s.sig, "NAME") && s.size >= 4) f->base = cv(U32(s.data));
            else if (SigIs(s.sig, "XLCN") && s.size >= 4) f->xlcn = cv(U32(s.data));
            else if (SigIs(s.sig, "XLRL") && s.size >= 4) f->xlrl = cv(U32(s.data));
            else if (SigIs(s.sig, "XLRT") && s.size >= 4) f->xlrt.push_back(cv(U32(s.data)));
            else if (SigIs(s.sig, "XESP") && s.size >= 8 && !f->hasXesp) {
                f->hasXesp = true;
                f->xespRef = cv(U32(s.data));
                f->xespFlags = s.data[4];
            } else if (SigIs(s.sig, "DATA") && s.size >= 12) {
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

    // A cell's grid (XCLC); a body that will not inflate is never read as "no XCLC".
    bool LocGridOf(const Node& cell, int32_t* x, int32_t* y) {
        Bytes xclc;
        if (!LocSub(cell, "XCLC", &xclc) || xclc.size() < 8) return false;
        *x = static_cast<int32_t>(U32(xclc.data()));
        *y = static_cast<int32_t>(U32(xclc.data() + 4));
        return true;
    }
    // The world's cell at a grid in d (as GridCellIn, but a cell body that will not inflate is an error).
    bool LocGridCellIn(const Document& d, uint32_t world, int32_t x, int32_t y, Path* cell) {
        Path kids;
        if (!WorldKidsIn(d, world, &kids)) return false;
        const Node& g = *d.At(kids);
        for (uint32_t i = 0; i < g.children.size(); ++i) {
            const Node& b = *g.children[i];
            if (!b.isGroup || b.groupType() != 4 || b.groupLabel() != PackedGrid(x, y, 5)) continue;
            for (uint32_t j = 0; j < b.children.size(); ++j) {
                const Node& sb = *b.children[j];
                if (!sb.isGroup || sb.groupType() != 5 || sb.groupLabel() != PackedGrid(x, y, 3)) continue;
                for (uint32_t k = 0; k < sb.children.size(); ++k) {
                    const Node& c = *sb.children[k];
                    int32_t cx, cy;
                    if (c.isGroup || !SigIs(c.sig(), "CELL") || !LocGridOf(c, &cx, &cy) || cx != x || cy != y) continue;
                    *cell = kids;
                    cell->insert(cell->end(), {i, j, k});
                    return true;
                }
            }
        }
        return false;
    }
    // GridCellInMasters with the same rule: 1 found, 0 none, -1 a file could not be read.
    int LocGridCellInMasters(uint32_t world, int32_t x, int32_t y, uint32_t* cell) {
        bool found = false;
        bool all = EachMasterFile(world >> 24, [&](Document& d, const std::vector<std::string>& dm) {
            uint32_t local = TheirsOf(d, dm, world);
            Path p;
            if (local == UINT32_MAX || !LocGridCellIn(d, local, x, y, &p)) return false;
            uint32_t ours = OursFrom(d, dm, d.At(p)->formId());
            if (ours == UINT32_MAX) return false;
            *cell = ours;
            return found = true;
        });
        return found ? 1 : all ? 0 : -1;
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
        bool fromMaster = false;  // a master's reference the plugin does not hold (listed, never written)
        uint32_t cell = 0;
        LocRefFacts f;
    };
    struct LocScan {
        std::vector<LocRef> refs;
        std::map<uint32_t, LocCell> cells;
        std::vector<std::pair<uint32_t, Path>> lctns;
        std::map<uint32_t, size_t> byId;  // reference -> index in refs (filled once the master references are added)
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
                if (known && lc.kind == 1) {
                    lc.hasGrid = LocGridOf(c, &lc.gx, &lc.gy);
                    // A grid the two int16 of a list entry cannot hold is not listed.
                    if (lc.hasGrid && (lc.gx < -32768 || lc.gx > 32767 || lc.gy < -32768 || lc.gy > 32767)) lc.hasGrid = false;
                }
                if (known) s->cells[lc.id] = lc;
            } else if (SigIs(c.sig(), "REFR") || SigIs(c.sig(), "ACHR")) {
                if ((gtype == 8 || gtype == 9) && cell) {
                    LocRef r;
                    r.id = c.formId();
                    r.path = path;
                    r.actor = SigIs(c.sig(), "ACHR");
                    r.deleted = (c.flags() & kFlagDeleted) != 0;
                    // A reference of a deleted cell is gone with it.
                    if (auto ci = s->cells.find(cell); ci != s->cells.end() && ci->second.deleted) r.deleted = true;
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
        std::map<uint32_t, std::pair<bool, LocRefFacts>> refFacts;                   // references the plugin does not hold
        std::map<uint32_t, std::map<std::pair<int32_t, int32_t>, std::vector<size_t>>> persistent;  // world -> grid -> index in persistentRefs
        std::vector<struct LocRef> persistentRefs;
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
        if (LocGridCellIn(doc, world, gx, gy, &p)) {
            found = true;
            id = doc.At(p)->formId();
        } else if (world >> 24 < SelfIndex()) {
            uint32_t c = 0;
            int r = LocGridCellInMasters(world, gx, gy, &c);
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


    // A reference's record as the plugin leaves it, else as the last master holding it (null: none holds it).
    const LocRefFacts* LocFactsOf(const LocScan& s, uint32_t id) {
        if (auto it = s.byId.find(id); it != s.byId.end()) return &s.refs[it->second].f;
        if (auto it = locCache_.refFacts.find(id); it != locCache_.refFacts.end()) return it->second.first ? &it->second.second : nullptr;
        bool found = false;
        LocRefFacts f;
        if (id >> 24 < SelfIndex()) {
            MasterHit hit;
            int r = FindInMasters(id, &hit);
            if (r < 0) LocNeedsData("the reference " + FormKey(id));
            if (r == 1) {
                const std::function<uint32_t(uint32_t)> conv = [&](uint32_t v) { return OursFrom(*hit.d, hit.masters, v); };
                LocReadRef(*hit.d->At(hit.path), &f, &conv);
                found = true;
            }
        }
        auto& slot = locCache_.refFacts[id];
        slot = {found, f};
        return found ? &slot.second : nullptr;
    }

    // The initially disabled and enable parent lists the entries of the other lists bring: one entry for every entry a
    // reference has in the persistent, unique actor and reference type lists. A reference with an enable parent (XESP)
    // gets {ref, parent, flag byte} in the enable parent list; one that is Initially Disabled (0x800) and has no XESP gets
    // its ID in the initially disabled list.
    void LocDerive(const LocScan& s, const LocList& pr, const LocList& un, const LocList& sr, LocList* ep, LocList* idl, size_t* dropped) {
        auto one = [&](uint32_t ref) {
            const LocRefFacts* f = LocFactsOf(s, ref);
            if (!f) return;
            if (f->hasXesp) {
                if (f->xespRef == UINT32_MAX) ++*dropped;
                else ep->push_back({ref, f->xespRef, f->xespFlags, 0});
            } else if (f->disabled) {
                idl->push_back({ref, 0, 0, 0});
            }
        };
        for (const LocEnt& e : pr) one(e[0]);
        for (const LocEnt& e : un) one(e[1]);
        for (const LocEnt& e : sr) one(e[1]);
    }

    // The placed references (REFR, ACHR) in the persistent and temporary child groups of a cell record of d.
    static void LocEachCellRef(const Document& d, const Path& cellPath, const std::function<void(const Node&)>& fn) {
        if (cellPath.empty()) return;
        const uint32_t local = d.At(cellPath)->formId();
        Path up(cellPath.begin(), cellPath.end() - 1);
        const Node& parent = *d.At(up);
        const size_t k = cellPath.back() + 1;
        if (k >= parent.children.size()) return;
        const Node& g = *parent.children[k];
        if (!g.isGroup || g.groupType() != 6 || g.groupLabel() != local) return;
        for (const NodePtr& sub : g.children) {
            if (!sub->isGroup || (sub->groupType() != 8 && sub->groupType() != 9)) continue;
            for (const NodePtr& r : sub->children)
                if (!r->isGroup && (SigIs(r->sig(), "REFR") || SigIs(r->sig(), "ACHR"))) fn(*r);
        }
    }

    // The references a cell holds after the masters in load order, from master `from` on. `where` finds the cell record
    // in a master's file. Every reference any master's copy of the cell lists is a candidate; each is decided by its last
    // master copy: kept only when that copy is not deleted and stands in this cell's child group (a reference a later
    // master moved to another cell is dropped; one it moved in is read from the later copy). Fills *out by reference ID
    // (this plugin's FormIDs). The cost is one lookup per candidate, not per location.
    void LocMasterRefsOf(uint32_t from, const std::function<bool(Document&, const std::vector<std::string>&, Path*)>& where, std::map<uint32_t, LocRef>* out) {
        std::set<uint32_t> cand;
        uint32_t cellOurs = UINT32_MAX;
        for (uint32_t m = from; m < SelfIndex(); ++m) {
            Document* d = MasterDocument(m);
            if (!d) LocNeedsData("a master's cells");
            const std::vector<std::string> dm = MastersOf(*d);
            Path cp;
            if (!where(*d, dm, &cp)) continue;
            if (cellOurs == UINT32_MAX) cellOurs = OursFrom(*d, dm, d->At(cp)->formId());
            LocEachCellRef(*d, cp, [&](const Node& n) {
                const uint32_t id = OursFrom(*d, dm, n.formId());
                if (id != UINT32_MAX) cand.insert(id);
            });
        }
        if (cellOurs == UINT32_MAX) return;
        for (uint32_t id : cand) {
            MasterHit hit;
            const int fr = FindInMasters(id, &hit);
            if (fr < 0) LocNeedsData("the reference " + FormKey(id));
            if (fr != 1 || hit.path.size() < 3) continue;
            const Node& n = *hit.d->At(hit.path);
            if ((n.flags() & kFlagDeleted) || !(SigIs(n.sig(), "REFR") || SigIs(n.sig(), "ACHR"))) continue;
            const Node& sub = *hit.d->At(Path(hit.path.begin(), hit.path.end() - 1));
            const Node& kids = *hit.d->At(Path(hit.path.begin(), hit.path.end() - 2));
            if (!sub.isGroup || (sub.groupType() != 8 && sub.groupType() != 9) || !kids.isGroup || kids.groupType() != 6) continue;
            if (OursFrom(*hit.d, hit.masters, kids.groupLabel()) != cellOurs) continue;
            const std::function<uint32_t(uint32_t)> conv = [&](uint32_t v) { return OursFrom(*hit.d, hit.masters, v); };
            LocRef r;
            r.id = id;
            r.fromMaster = true;
            r.actor = SigIs(n.sig(), "ACHR");
            LocReadRef(n, &r.f, &conv);
            (*out)[id] = std::move(r);
        }
    }

    // A world's persistent references the masters leave that have a location field, by the grid cell they stand in
    // (indexes into locCache_.persistentRefs). Read once for the run.
    const std::map<std::pair<int32_t, int32_t>, std::vector<size_t>>& LocPersistentOf(uint32_t world) {
        if (auto it = locCache_.persistent.find(world); it != locCache_.persistent.end()) return it->second;
        std::map<uint32_t, LocRef> state;
        LocMasterRefsOf(world >> 24, [&](Document& d, const std::vector<std::string>& dm, Path* cp) {
            const uint32_t local = TheirsOf(d, dm, world);
            return local != UINT32_MAX && PersistentCellIn(d, local, cp);
        }, &state);
        auto& grids = locCache_.persistent[world];
        for (auto& [id, r] : state) {
            if ((!r.f.xlcn && !r.f.LastXlrt()) || !r.f.hasPos) continue;
            grids[{GridAt(r.f.pos[0]), GridAt(r.f.pos[1])}].push_back(locCache_.persistentRefs.size());
            locCache_.persistentRefs.push_back(r);
        }
        return grids;
    }

    // The Creation Kit lists a master's references too when this plugin gives the master's cell a (new) location L: the
    // cell's temporary references and, for an exterior cell, the persistent references of its world that lie in the cell.
    // They join the scan (flagged fromMaster: listed, never written) unless the plugin holds the reference itself.
    // Only cells whose location the plugin changed count: a cell it overrides with the location it already had adds nothing.
    void LocAddMasterRefs(LocScan* s, const std::set<uint32_t>& targets) {
        std::set<uint32_t> held;
        for (const LocRef& r : s->refs) held.insert(r.id);
        std::vector<LocRef> extra;
        for (const auto& [cid, c] : s->cells) {
            if (c.deleted || c.kind == 2 || !c.xlcn || !targets.count(c.xlcn) || cid >> 24 >= SelfIndex()) continue;
            if (c.kind == 1 && !c.hasGrid) continue;
            MasterHit hit;
            const int fr = FindInMasters(cid, &hit);
            if (fr < 0) LocNeedsData("the cell " + FormKey(cid));
            if (fr != 1) continue;
            uint32_t mx = LocReadCellXlcn(*hit.d->At(hit.path));
            if (mx) {
                mx = OursFrom(*hit.d, hit.masters, mx);
                if (mx == UINT32_MAX) mx = 0;
            }
            if (mx == c.xlcn) continue;
            std::map<uint32_t, LocRef> st;
            LocMasterRefsOf(cid >> 24, [&](Document& d, const std::vector<std::string>& dm, Path* cp) {
                const uint32_t local = TheirsOf(d, dm, cid);
                const auto* f = local == UINT32_MAX ? nullptr : d.Find(local);
                if (!f || f->empty()) return false;
                *cp = (*f)[0];
                return true;
            }, &st);
            if (c.kind == 1) {
                const auto& grids = LocPersistentOf(c.world);
                if (auto it = grids.find({c.gx, c.gy}); it != grids.end())
                    for (size_t i : it->second) st[locCache_.persistentRefs[i].id] = locCache_.persistentRefs[i];
            }
            for (auto& [id, r] : st) {
                if (held.count(id) || (!r.f.xlcn && !r.f.LastXlrt())) continue;
                r.cell = cid;
                held.insert(id);
                extra.push_back(r);
            }
        }
        for (LocRef& r : extra) s->refs.push_back(std::move(r));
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
            const bool sr = r.f.LastXlrt() != 0 && r.f.LastXlrt() != UINT32_MAX;
            if (!own && !sr) continue;
            const uint32_t loc = LocCellLocationOf(s, r);
            const bool inSr = sr && loc == L;
            if (!own && !inSr) continue;
            const LocKey k = LocKeyOf(s, r);
            if (own) {
                LocAddUnique(&m.pr, {r.id, k.wc, k.grid, 0});
                if (r.actor && r.f.base != UINT32_MAX && LocUnique(r.f.base)) LocAddUnique(&m.un, {r.f.base, r.id, loc, 0});
            }
            if (inSr) {
                LocAddUnique(&m.sr, {r.f.LastXlrt(), r.id, k.wc, k.grid});  // several XLRT: the last one counts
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
        locCache_ = LocCache{};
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

        // A reference with several XLRT keeps the last one: the Creation Kit reads the field as one value and writes
        // that back. For one location (form) only the references whose cell has that location (those feed its LCSR), not
        // those that merely have it as their XLCN.
        size_t xlrtCut = 0;
        {
            const uint32_t only = !inRegenerate && targets.size() == 1 && op.Find("form") ? targets[0].first : 0;
            for (LocRef& r : scan.refs) {
                if (r.deleted || r.f.xlrt.size() < 2) continue;
                if (only && !(scan.cells.count(r.cell) && LocCellLocationOf(scan, r) == only)) continue;
                const Node& node = *doc.At(r.path);
                OwnedBody b;
                if (!LoadBody(node, &b)) return false;
                std::vector<size_t> at;
                for (size_t i = 0; i < b.subs.size(); ++i)
                    if (SigText(b.subs[i].sig) == "XLRT") at.push_back(i);
                if (at.size() < 2) continue;
                for (size_t k = at.size() - 1; k-- > 0;) b.subs.erase(b.subs.begin() + at[k]);
                Changed(FormKey(r.id), "regenerate-locations", "XLRT", std::to_string(at.size()) + " entries", "1 (the last)");
                PutRecord(r.path, WithBody(node, b));
                r.f.xlrt = {r.f.xlrt.back()};
                ++xlrtCut;
            }
        }
        res.counts["xlrt_cut"] = xlrtCut;

        // No location: nothing to rebuild (and the masters are not looked at).
        if (targets.empty()) {
            res.counts["locations"] = 0;
            res.counts["locations_changed"] = 0;
            res.counts["lists_written"] = 0;
            res.counts["xlrl_set"] = 0;
            if (!inRegenerate && !xlrtCut) Changed(doc.name(), "unchanged", "location-lists", "", "");
            return true;
        }

        // A master's cell given a location of this plugin: the master's references in it are listed too.
        {
            std::set<uint32_t> ids;
            for (const auto& t : targets) ids.insert(t.first);
            LocAddMasterRefs(&scan, ids);
            for (size_t i = 0; i < scan.refs.size(); ++i) scan.byId[scan.refs[i].id] = i;
        }

        // The references that can be in a list (an XLCN or an XLRT), in the order of their cells, file order inside a cell.
        std::vector<size_t> order;
        {
            std::vector<size_t> ord(scan.refs.size(), SIZE_MAX);
            for (size_t i = 0; i < ord.size(); ++i) {
                const LocRef& r = scan.refs[i];
                if (!r.f.xlcn && r.f.xlrt.empty()) continue;
                if (!scan.cells.count(r.cell)) continue;
                ord[i] = LocKeyOf(scan, r).ord;
                order.push_back(i);
            }
            std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) { return ord[a] < ord[b]; });
        }

        std::map<uint32_t, std::vector<uint32_t>> xlrlCand;  // reference -> the locations whose reference type list holds it
        std::set<uint32_t> regenerated;                      // the locations done
        LocMasterRead masterRead;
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
                LocDerive(scan, made.pr, made.un, made.sr, &want["LCEP"], &want["LCID"], &dropped);
                managed = {"LCPR", "ACPR", "RCPR", "LCUN", "ACUN", "RCUN", "LCSR", "ACSR", "RCSR", "ACEC", "RCEC", "LCEC", "LCEP", "ACEP", "LCID", "ACID", "RCID"};
            } else {
                made.xlrlRefs.clear();
                if (!LocOverrideLists(scan, order, lid, &masterRead, &want, &dropped, &made.xlrlRefs)) {
                    Warn("the location " + FormKey(lid) + " is defined in no master's file (a FormID this plugin takes, or the owner's copy is missing): left untouched");
                    continue;
                }
                managed = {"LCPR", "ACPR", "RCPR", "LCUN", "ACUN", "RCUN", "LCSR", "ACSR", "RCSR", "ACEC", "RCEC", "LCEC", "LCEP", "ACEP", "LCID", "ACID", "RCID"};
            }
            for (uint32_t r : made.xlrlRefs) xlrlCand[r].push_back(lid);
            regenerated.insert(lid);

            OwnedBody b;
            if (!LoadBody(lrec, &b)) return false;
            size_t unusedDropped = 0;
            std::set<std::string> badSize;
            LocLists have = LocListsOf(lrec, [](uint32_t v) { return v; }, &unusedDropped, &badSize);
            bool any = false;
            for (const std::string& sig : managed) {
                const LocList empty;
                const LocList& w = want.count(sig) ? want[sig] : empty;
                const LocList& h = have.count(sig) ? have[sig] : empty;
                const LocKind kind = LocKindOf(sig);
                if ((kind == kLocEp || kind == kLocId ? LocSameMulti(w, h) : LocSameSet(w, h)) && !badSize.count(sig)) continue;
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

        // A reference in the reference type lists of two locations takes the location of its cell; none of them: the
        // lowest FormID, with a warning.
        std::map<uint32_t, uint32_t> xlrlWanted;  // reference -> its location
        {
            std::map<uint32_t, size_t> refAt;
            for (size_t i = 0; i < scan.refs.size(); ++i) refAt[scan.refs[i].id] = i;
            for (const auto& [rid, locs] : xlrlCand) {
                uint32_t pick = locs[0];
                if (locs.size() > 1) {
                    const uint32_t cl = LocCellLocationOf(scan, scan.refs[refAt.at(rid)]);
                    if (std::find(locs.begin(), locs.end(), cl) != locs.end()) {
                        pick = cl;
                    } else {
                        pick = *std::min_element(locs.begin(), locs.end());
                        Warn("the reference " + FormKey(rid) + " is in the reference type lists of " + std::to_string(locs.size()) +
                             " locations and its cell is in none of them: XLRL is " + FormKey(pick));
                    }
                }
                xlrlWanted[rid] = pick;
            }
        }

        // XLRL on the references the reference-type lists name.
        size_t xlrlSet = 0;
        for (const LocRef& r : scan.refs) {
            auto it = xlrlWanted.find(r.id);
            if (r.deleted || r.fromMaster) continue;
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
        if (!changedLists && !xlrlSet && !xlrtCut && !inRegenerate) Changed(doc.name(), "unchanged", "location-lists", "", "");
        return true;
    }

    // What the masters say about the references and cells this plugin overrides: read once for the run.
    struct LocMasterFacts {
        bool deleted = false;
        uint32_t xlcn = 0;  // as this plugin stores it
    };
    struct LocMasterRead {
        bool ready = false;
        std::map<uint32_t, LocMasterFacts> refs, cells;  // overridden forms the masters hold
    };
    void LocReadMasterFacts(const LocScan& s, LocMasterRead* m) {
        if (m->ready) return;
        for (const LocRef& r : s.refs) {
            if (r.id >> 24 >= SelfIndex() || r.fromMaster) continue;
            MasterHit hit;
            int fr = FindInMasters(r.id, &hit);
            if (fr < 0) LocNeedsData("the reference " + FormKey(r.id));
            if (fr != 1) continue;
            LocRefFacts mf;
            LocReadRef(*hit.d->At(hit.path), &mf);
            LocMasterFacts f;
            f.deleted = (hit.d->At(hit.path)->flags() & kFlagDeleted) != 0;
            f.xlcn = mf.xlcn ? OursFrom(*hit.d, hit.masters, mf.xlcn) : 0;
            m->refs[r.id] = f;
        }
        for (const auto& [cid, c] : s.cells) {
            if (c.kind != 1 || !c.hasGrid || cid >> 24 >= SelfIndex()) continue;
            MasterHit hit;
            int fr = FindInMasters(cid, &hit);
            if (fr < 0) LocNeedsData("the cell " + FormKey(cid));
            if (fr != 1) continue;
            uint32_t mx = LocReadCellXlcn(*hit.d->At(hit.path));
            LocMasterFacts f;
            f.xlcn = mx ? OursFrom(*hit.d, hit.masters, mx) : 0;
            m->cells[cid] = f;
        }
        m->ready = true;
    }

    // The ACxx / RCxx lists of an override of a master's location, in *want. False: no master's file holds the defining
    // record of the location (nothing to compare with): nothing is set.
    bool LocOverrideLists(const LocScan& s, const std::vector<size_t>& order, uint32_t L, LocMasterRead* mr, LocLists* want, size_t* dropped,
                          std::vector<uint32_t>* xlrlRefs) {
        xlrlRefs->clear();
        const uint32_t owner = L >> 24;
        LocList basePr, baseUn, baseSr, baseEc;  // the defining master's LC lists
        LocList pr, un, sr, ec;                  // the location as the masters leave it
        bool defined = false;
        // A later master's entry replaces the one with the same key (the same entry stays where it is).
        auto putBy = [](LocList* l, const LocEnt& x, const std::function<bool(const LocEnt&, const LocEnt&)>& same) {
            if (LocHas(*l, x)) return;
            l->erase(std::remove_if(l->begin(), l->end(), [&](const LocEnt& y) { return same(y, x); }), l->end());
            l->push_back(x);
        };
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
                continue;
            }
            for (const LocEnt& x : ls["ACPR"]) putBy(&pr, x, [](const LocEnt& y, const LocEnt& z) { return y[0] == z[0]; });
            for (const LocEnt& x : ls["ACUN"]) putBy(&un, x, [](const LocEnt& y, const LocEnt& z) { return y[1] == z[1]; });
            for (const LocEnt& x : ls["ACSR"]) putBy(&sr, x, [](const LocEnt& y, const LocEnt& z) { return y[0] == z[0] && y[1] == z[1]; });
            for (const LocEnt& x : ls["ACEC"]) LocAddUnique(&ec, x);
            for (const LocEnt& x : ls["RCPR"]) pr.erase(std::remove_if(pr.begin(), pr.end(), [&](const LocEnt& y) { return y[0] == x[0]; }), pr.end());
            for (const LocEnt& x : ls["RCUN"]) un.erase(std::remove_if(un.begin(), un.end(), [&](const LocEnt& y) { return y[0] == x[0]; }), un.end());
            for (const LocEnt& x : ls["RCSR"]) sr.erase(std::remove_if(sr.begin(), sr.end(), [&](const LocEnt& y) { return y[1] == x[0]; }), sr.end());
            for (const LocEnt& x : ls["RCEC"]) ec.erase(std::remove(ec.begin(), ec.end(), x), ec.end());
        }
        if (!defined) return false;

        LocReadMasterFacts(s, mr);

        // The plugin's references: what its override of a reference took out of the location (deleted, or no longer its own).
        {
            std::set<uint32_t> gone;
            for (const LocRef& r : s.refs) {
                if (r.fromMaster) continue;
                auto it = mr->refs.find(r.id);
                if (it == mr->refs.end()) continue;
                const bool wasHere = !it->second.deleted && it->second.xlcn == L;
                if (wasHere && (r.deleted || r.f.xlcn != L)) gone.insert(r.id);
            }
            if (!gone.empty()) {
                pr.erase(std::remove_if(pr.begin(), pr.end(), [&](const LocEnt& y) { return gone.count(y[0]) != 0; }), pr.end());
                un.erase(std::remove_if(un.begin(), un.end(), [&](const LocEnt& y) { return gone.count(y[1]) != 0; }), un.end());
                sr.erase(std::remove_if(sr.begin(), sr.end(), [&](const LocEnt& y) { return gone.count(y[1]) != 0; }), sr.end());
            }
        }
        // (Re)added: the entries this plugin's references make.
        const LocMade mine = LocMakeFor(s, order, L);
        {
            std::set<uint32_t> ids;
            for (const LocEnt& x : mine.pr) ids.insert(x[0]);
            pr.erase(std::remove_if(pr.begin(), pr.end(), [&](const LocEnt& y) { return ids.count(y[0]) != 0; }), pr.end());
            pr.insert(pr.end(), mine.pr.begin(), mine.pr.end());
        }
        {
            std::set<uint32_t> ids;
            for (const LocEnt& x : mine.un) ids.insert(x[1]);
            un.erase(std::remove_if(un.begin(), un.end(), [&](const LocEnt& y) { return ids.count(y[1]) != 0; }), un.end());
            un.insert(un.end(), mine.un.begin(), mine.un.end());
        }
        {
            std::set<std::pair<uint32_t, uint32_t>> keys;
            for (const LocEnt& x : mine.sr) keys.insert({x[0], x[1]});
            sr.erase(std::remove_if(sr.begin(), sr.end(), [&](const LocEnt& y) { return keys.count({y[0], y[1]}) != 0; }), sr.end());
            sr.insert(sr.end(), mine.sr.begin(), mine.sr.end());
        }
        // Cells: this plugin's override of a cell the master had in the location, now out of it or deleted.
        for (const auto& [cid, c] : s.cells) {
            auto it = mr->cells.find(cid);
            if (it == mr->cells.end()) continue;
            if (it->second.xlcn == L && (c.deleted || c.xlcn != L)) ec.erase(std::remove(ec.begin(), ec.end(), LocEnt{c.world, LocGrid(c.gx, c.gy), 0, 0}), ec.end());
        }
        for (const LocEnt& x : mine.ec) LocAddUnique(&ec, x);

        // The difference with the defining master's own lists.
        (*want)["ACPR"] = LocMinus(pr, basePr);
        (*want)["ACUN"] = LocMinus(un, baseUn);
        (*want)["ACSR"] = LocMinus(sr, baseSr);
        (*want)["ACEC"] = LocMinus(ec, baseEc);
        // Enable parents and initially disabled references: one entry per entry the added lists give a reference.
        LocDerive(s, (*want)["ACPR"], (*want)["ACUN"], (*want)["ACSR"], &(*want)["ACEP"], &(*want)["ACID"], dropped);
        // What the final lists still name, by the key an RCxx entry removes by: the reference (RCPR, RCSR), the NPC (RCUN).
        std::set<uint32_t> prRefs, unNpcs, srRefs;
        for (const LocEnt& y : pr) prRefs.insert(y[0]);
        for (const LocEnt& y : un) unNpcs.insert(y[0]);
        for (const LocEnt& y : sr) srRefs.insert(y[1]);
        // XLRL: every reference of this plugin the final reference type list holds.
        for (const LocRef& r : s.refs)
            if (!r.deleted && srRefs.count(r.id)) xlrlRefs->push_back(r.id);
        for (const LocEnt& x : LocMinus(basePr, pr))
            if (!prRefs.count(x[0])) LocAddUnique(&(*want)["RCPR"], {x[0], 0, 0, 0});
        for (const LocEnt& x : LocMinus(baseUn, un))
            if (!unNpcs.count(x[0])) LocAddUnique(&(*want)["RCUN"], {x[0], 0, 0, 0});
        for (const LocEnt& x : LocMinus(baseSr, sr))
            if (!srRefs.count(x[1])) LocAddUnique(&(*want)["RCSR"], {x[1], 0, 0, 0});
        (*want)["RCEC"] = LocMinus(baseEc, ec);
        return true;
    }

