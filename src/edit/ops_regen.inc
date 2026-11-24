    // --- regenerate: data the Creation Kit rewrites on every save ------------------------
    // Included inside Editor::Impl (ops.cpp).
    //
    //   {"op":"regenerate","what":["world-bounds","cell-fields","info-chain"]}   (or "what":"all", or a comma string)
    //
    // world-bounds: a world's NAM0 / NAM9 are the smallest cell (x, y) and the largest (x + 1, y + 1) of its exterior
    // cells, x 4096, as floats. The cells are the masters' and the plugin's merged, in load order (a deleted override
    // takes its cell out); the world's persistent cell does not count. A world with no exterior cell gets NAM0
    // (+FLT_MAX, +FLT_MAX) and NAM9 (-FLT_MAX, -FLT_MAX). Needs the masters (data folder) for a world a master owns.
    //
    // cell-fields: an exterior cell (and a world's persistent cell), the plugin's own or an override, gets 0x02 in its
    // DATA flags (a DATA is added when missing: the Creation Kit stops on saving such a cell without one). A cell the
    // plugin OWNS (a new record, not an override) also gets an XCLW of FLT_MAX ("no water") and an LTMP of none when it
    // has none, and a persistent one an XCLC of (0, 0) when it has none; an override gets none of those three. A world
    // the plugin owns gets the fields a new world is saved with when it lacks them. Every world the plugin holds (its own
    // and overrides) loses its RNAM (all of them) and OFST: the Creation Kit writes neither, with or without its
    // extension, whatever the input had. "keep_rnam_ofst": true leaves them. The old key "drop_rnam_ofst": true is
    // accepted and changes nothing (dropping is the default now); "drop_rnam_ofst": false is refused (say keep_rnam_ofst).
    //
    // info-chain: a topic's INFOs form one chain, the masters' (in load order) and then the plugin's; PNAM names the
    // INFO before it and the DIAL's TIFC counts the chain. For every topic the plugin has INFOs of, the plugin's INFOs
    // are written in chain order with their PNAM and the topic's TIFC is set. How the chain is built: each file in
    // turn puts its INFOs of the topic in the chain, in file order: a PNAM of 0 puts it first, a PNAM naming an INFO
    // of the chain puts it right after that one, none at all puts it at the end; a PNAM naming an INFO that is not in
    // the chain (yet: a later INFO of the plugin, an INFO of another topic, a form that does not exist, the INFO
    // itself) puts it FIRST, like a PNAM of 0; an INFO the chain holds already moves. A deleted INFO the chain holds stays where it is and keeps no PNAM; the plugin's own new INFO that is
    // deleted is dropped from the file. A topic the plugin only overrides and holds no INFO of keeps its TIFC.
    //
    // Refused with master_missing / needs_data when a master the chain or the world's cells need can't be read;
    // with opaque_record when a record read for it will not inflate; info-chain with unnamed_form when an INFO of the
    // chain belongs to a file this plugin has no master for (its PNAM could not be written), and with split_info_group
    // when a topic's INFOs are in more than one group or in a group that does not follow the topic's DIAL.
    //
    // location-lists: ops_regen_loc.inc (also its own op, regenerate-locations, which can do one location).

    static constexpr float kRegenFltMax = std::numeric_limits<float>::max();

    static Bytes RegenFloats(std::initializer_list<float> fs) {
        Bytes out;
        for (float f : fs) {
            uint32_t bits;
            std::memcpy(&bits, &f, 4);
            for (int i = 0; i < 4; ++i) out.push_back(static_cast<uint8_t>(bits >> (8 * i)));
        }
        return out;
    }
    static float RegenFloatAt(const uint8_t* p) {
        uint32_t bits = U32(p);
        float f;
        std::memcpy(&f, &bits, 4);
        return f;
    }

    // The top group of a type, or null.
    static const Node* RegenTopGroup(const Document& d, const char* type) {
        for (size_t i = 1; i < d.root().children.size(); ++i) {
            const Node& c = *d.root().children[i];
            if (c.isGroup && c.groupType() == 0 && std::memcmp(c.header.data() + 8, type, 4) == 0) return &c;
        }
        return nullptr;
    }

    // Every exterior cell of a document, with its world's label as the file stores it: the persistent cell (directly in
    // the world's children group) and the cells of the blocks. fn(world label, cell, path, persistent).
    static void RegenEachWorldCell(const Document& d, const std::function<void(uint32_t, const Node&, const Path&, bool)>& fn) {
        std::function<void(const Node&, uint32_t, Path&)> walk = [&](const Node& g, uint32_t world, Path& p) {
            for (uint32_t k = 0; k < g.children.size(); ++k) {
                const Node& c = *g.children[k];
                p.push_back(k);
                if (c.isGroup) {
                    if (c.groupType() == 4 || c.groupType() == 5) walk(c, world, p);
                } else if (SigIs(c.sig(), "CELL")) {
                    fn(world, c, p, g.groupType() == 1);
                }
                p.pop_back();
            }
        };
        for (uint32_t i = 1; i < d.root().children.size(); ++i) {
            const Node& top = *d.root().children[i];
            if (!top.isGroup || top.groupType() != 0 || std::memcmp(top.header.data() + 8, "WRLD", 4) != 0) continue;
            for (uint32_t j = 0; j < top.children.size(); ++j) {
                const Node& c = *top.children[j];
                if (!c.isGroup || c.groupType() != 1) continue;
                Path p{i, j};
                walk(c, c.groupLabel(), p);
            }
        }
    }

    // A subrecord's bytes (the first of its signature); true when found. *opaque is set (and false returned) when the
    // record's compressed body will not inflate: never read as empty.
    static bool RegenSub(const Node& n, const char* sig, Bytes* out, bool* opaque) {
        Bytes scratch;
        const uint8_t* body;
        size_t size;
        if (n.isGroup) return false;
        if (!Document::PlainBody(n, &scratch, &body, &size)) {
            *opaque = true;
            return false;
        }
        ParsedBody p = ParseBody(body, size);
        for (const SubView& s : p.subs) {
            if (SigIs(s.sig, sig)) {
                out->assign(s.data, s.data + s.size);
                return true;
            }
        }
        return false;
    }

    // Worlds that got a change from this run (each counted once, whichever part changed it).
    std::set<uint32_t> regenWorldsChanged_;

    // A new subrecord at the Creation Kit's place for it.
    bool RegenAddSub(const std::string& rt, OwnedBody& b, const char* sig, Bytes bytes) {
        size_t at = b.subs.size();
        if (e.data_->order.Of(rt) && !PlaceNew(rt, b, MakeSig(sig), Value::Map(), &at)) return false;
        b.Insert(at, MakeSig(sig), std::move(bytes));
        return true;
    }

    // Edits the record at `path` in place (paths stay valid). fn sets *changed when it changed the body.
    bool RegenEditRecord(const Path& path, const std::function<bool(OwnedBody&, bool*)>& fn) {
        NodePtr keep = doc.rootPtr();
        const Node& node = *doc.At(path);
        OwnedBody b;
        if (!LoadBody(node, &b)) return false;
        bool changed = false;
        if (!fn(b, &changed)) return false;
        if (changed) PutRecord(path, WithBody(node, b));
        return true;
    }

    // The data folder of the op, and the masters from index `from` up readable.
    bool RegenMastersFrom(uint32_t from, const char* what) {
        if (e.dataDir_.empty()) {
            return Fail("needs_data", std::string("regenerate ") + what + " reads the masters' records: give the folder that holds them (--data, or \"data\" in the op)");
        }
        std::string missing;
        for (uint32_t h = from; h < SelfIndex(); ++h)
            if (!MasterDocument(h)) missing += (missing.empty() ? "" : ", ") + e.masters_[h];
        if (!missing.empty()) {
            return Fail("master_missing", std::string("regenerate ") + what + " needs the masters' files in the data folder; missing or unreadable: " + missing +
                                              ". Nothing was done");
        }
        return true;
    }

    // The plugin's WRLD records that are not deleted: path and stored FormID.
    std::vector<std::pair<Path, uint32_t>> RegenWorlds() {
        std::vector<std::pair<Path, uint32_t>> out;
        const Node* top = RegenTopGroup(doc, "WRLD");
        if (!top) return out;
        uint32_t i = 0;
        for (; i < doc.root().children.size(); ++i)
            if (doc.root().children[i].get() == top) break;
        for (uint32_t j = 0; j < top->children.size(); ++j) {
            const Node& c = *top->children[j];
            if (c.isGroup || !SigIs(c.sig(), "WRLD") || (c.flags() & kFlagDeleted)) continue;
            out.push_back({Path{i, j}, c.formId()});
        }
        return out;
    }

    static std::string RegenCellText(float x, float y) {
        char buf[64];
        snprintf(buf, sizeof buf, "[%g, %g]", x, y);
        return buf;
    }

    // --- world-bounds --------------------------------------------------------------------

    bool RegenWorldBounds() {
        std::vector<std::pair<Path, uint32_t>> worlds = RegenWorlds();
        if (worlds.empty()) return true;
        std::set<uint32_t> ids;
        uint32_t minOwner = UINT32_MAX;
        for (const auto& w : worlds) {
            ids.insert(w.second);
            if ((w.second >> 24) < SelfIndex()) minOwner = std::min(minOwner, w.second >> 24);
        }
        if (minOwner != UINT32_MAX && !RegenMastersFrom(minOwner, "world-bounds")) return false;
        // The cells that are there, by world (this plugin's FormIDs), merged file by file in load order.
        std::map<uint32_t, std::map<uint32_t, std::pair<int32_t, int32_t>>> live;
        std::map<uint32_t, std::pair<int32_t, int32_t>> grids;
        std::string opaque;  // the first record that will not inflate
        auto scan = [&](const Document& d, const std::vector<std::string>& dm) {
            RegenEachWorldCell(d, [&](uint32_t label, const Node& c, const Path&, bool persistent) {
                if (persistent) return;
                const uint32_t world = OursFrom(d, dm, label);
                if (!ids.count(world)) return;
                const uint32_t cell = OursFrom(d, dm, c.formId());
                if (cell == UINT32_MAX) return;
                auto& cells = live[world];
                if (c.flags() & kFlagDeleted) {
                    cells.erase(cell);
                    return;
                }
                Bytes x;
                bool bad = false;
                const bool found = RegenSub(c, "XCLC", &x, &bad);
                if (bad && opaque.empty()) opaque = FormKeyIn(d, dm, c.formId());
                if (found && x.size() >= 8) grids[cell] = {static_cast<int32_t>(U32(x.data())), static_cast<int32_t>(U32(x.data() + 4))};
                auto g = grids.find(cell);
                if (g != grids.end()) cells[cell] = g->second;
            });
        };
        if (minOwner != UINT32_MAX) {
            for (uint32_t h = minOwner; h < SelfIndex(); ++h) {
                Document* m = MasterDocument(h);
                scan(*m, MastersOf(*m));
            }
        }
        scan(doc, e.masters_);
        if (!opaque.empty()) return Fail("opaque_record", opaque + ": the compressed body will not inflate; the world's bounds can't be worked out");
        for (const auto& [path, id] : worlds) {
            int64_t minX = INT64_MAX, minY = INT64_MAX, maxX = INT64_MIN, maxY = INT64_MIN;
            for (const auto& [cell, g] : live[id]) {
                minX = std::min<int64_t>(minX, g.first);
                minY = std::min<int64_t>(minY, g.second);
                maxX = std::max<int64_t>(maxX, g.first);
                maxY = std::max<int64_t>(maxY, g.second);
            }
            const bool none = live[id].empty();
            const Bytes nam0 = none ? RegenFloats({kRegenFltMax, kRegenFltMax}) : RegenFloats({minX * 4096.0f, minY * 4096.0f});
            const Bytes nam9 = none ? RegenFloats({-kRegenFltMax, -kRegenFltMax}) : RegenFloats({(maxX + 1) * 4096.0f, (maxY + 1) * 4096.0f});
            const std::string form = FormKey(id);
            ++res.counts["worlds"];
            bool any = false;
            auto shown = [&](const Bytes& v) {
                if (v.size() < 8) return std::string("none");
                const float x = RegenFloatAt(v.data()), y = RegenFloatAt(v.data() + 4);
                if (std::fabs(x) >= kRegenFltMax / 2) return std::string(x > 0 ? "no cells (+max)" : "no cells (-max)");
                return RegenCellText(x / 4096.0f, y / 4096.0f);
            };
            if (!RegenEditRecord(path, [&](OwnedBody& b, bool* changed) {
                    for (const auto& [sig, want] : {std::make_pair("NAM0", nam0), std::make_pair("NAM9", nam9)}) {
                        size_t i = FindSub(b, sig);
                        if (i == SIZE_MAX) {
                            if (!RegenAddSub("WRLD", b, sig, want)) return false;
                            Changed(form, "regenerate", sig, "", shown(want));
                            *changed = true;
                        } else if (b.subs[i].size != want.size() || !std::equal(want.begin(), want.end(), b.subs[i].data)) {
                            const Bytes old(b.subs[i].data, b.subs[i].data + b.subs[i].size);
                            b.Replace(i, want);
                            Changed(form, "regenerate", sig, shown(old), shown(want));
                            *changed = true;
                        }
                    }
                    any = *changed;
                    return true;
                }))
                return false;
            if (any) regenWorldsChanged_.insert(id);
        }
        return true;
    }

    // --- cell-fields ---------------------------------------------------------------------

    bool RegenWorldDefaults(const Path& path, uint32_t id, bool keepRnamOfst) {
        const std::string form = FormKey(id);
        int skyrim = -1;
        for (size_t i = 0; i < e.masters_.size(); ++i)
            if (Lower(e.masters_[i]) == "skyrim.esm") skyrim = static_cast<int>(i);
        const bool own = (id >> 24) >= SelfIndex();
        bool any = false;
        if (!RegenEditRecord(path, [&](OwnedBody& b, bool* changed) {
                if (own) {
                    // What the Creation Kit saves a new world with, for the fields it lacks.
                    Bytes ref(4, 0);
                    if (skyrim >= 0) PutU32(ref.data(), 0x18u | static_cast<uint32_t>(skyrim) << 24);
                    struct Field {
                        const char* sig;
                        Bytes bytes;
                    };
                    Bytes mnam = RegenFloats({0, 0, 0, 0, 50000.0f, 80000.0f, 50.0f});  // sizes and cells are zero
                    std::vector<Field> fields;
                    if (skyrim >= 0) {
                        fields.push_back({"NAM2", ref});
                        fields.push_back({"NAM3", ref});
                    } else if (FindSub(b, "NAM2") == SIZE_MAX || FindSub(b, "NAM3") == SIZE_MAX) {
                        Warn(form + ": Skyrim.esm is not a master, so NAM2 / NAM3 (default water and LOD water, Skyrim.esm:000018) are not added");
                    }
                    fields.push_back({"NAM4", RegenFloats({0.0f})});
                    fields.push_back({"DNAM", RegenFloats({-2048.0f, 0.0f})});
                    fields.push_back({"MNAM", mnam});
                    fields.push_back({"ONAM", RegenFloats({1.0f, 0.0f, 0.0f, 0.0f})});
                    fields.push_back({"NAMA", RegenFloats({1.0f})});
                    fields.push_back({"DATA", Bytes{0x01}});  // Small World
                    // A child world (WNAM) that takes its parent's data (the PNAM use bits) is not given that data: Use Land Data
                    // leaves out DNAM (seen on its own); with the land, LOD, map and water bits all set the Creation Kit wrote
                    // none of DNAM, NAM4, MNAM, NAM2 and NAM3 (seen); the split of the other three bits over those fields
                    // (0x02 NAM4, 0x04 MNAM, 0x08 NAM2 and NAM3) is read from the field names.
                    uint32_t use = 0;
                    {
                        Bytes wn, pn;
                        if (FindSub(b, "WNAM") != SIZE_MAX) {
                            const size_t w = FindSub(b, "WNAM"), pi = FindSub(b, "PNAM");
                            wn.assign(b.subs[w].data, b.subs[w].data + b.subs[w].size);
                            if (pi != SIZE_MAX && b.subs[pi].size >= 1) use = b.subs[pi].data[0] | (b.subs[pi].size >= 2 ? b.subs[pi].data[1] << 8 : 0);
                            if (wn.size() < 4 || U32(wn.data()) == 0) use = 0;
                        }
                    }
                    auto taken = [&](const std::string& sig) {
                        return ((use & 0x01) && sig == "DNAM") || ((use & 0x02) && sig == "NAM4") || ((use & 0x04) && sig == "MNAM") ||
                               ((use & 0x08) && (sig == "NAM2" || sig == "NAM3"));
                    };
                    for (Field& f : fields) {
                        if (taken(f.sig)) continue;
                        if (FindSub(b, f.sig) != SIZE_MAX) continue;
                        if (!RegenAddSub("WRLD", b, f.sig, std::move(f.bytes))) return false;
                        Changed(form, "regenerate", f.sig, "", "added");
                        *changed = true;
                    }
                }
                if (!keepRnamOfst) {
                    for (const char* sig : {"RNAM", "OFST"}) {  // RNAM repeats, one per cell: every one goes
                        size_t n = 0;
                        for (size_t i; (i = FindSub(b, sig)) != SIZE_MAX; ++n) b.subs.erase(b.subs.begin() + i);
                        if (!n) continue;
                        Changed(form, "regenerate", sig, std::to_string(n) + " dropped", "");
                        *changed = true;
                    }
                }
                any = *changed;
                return true;
            }))
            return false;
        if (any) regenWorldsChanged_.insert(id);
        return true;
    }

    bool RegenCellFields(const Value& op) {
        const bool keepRnamOfst = BoolOr(op, "keep_rnam_ofst", false);
        for (const auto& [path, id] : RegenWorlds())
            if (!RegenWorldDefaults(path, id, keepRnamOfst)) return false;
        std::vector<std::pair<Path, bool>> cells;
        RegenEachWorldCell(doc, [&](uint32_t, const Node& c, const Path& p, bool persistent) {
            if (!(c.flags() & kFlagDeleted)) cells.push_back({p, persistent});
        });
        for (const auto& [path, persistent] : cells) {
            const uint32_t id = doc.At(path)->formId();
            const std::string form = FormKey(id);
            const bool own = (id >> 24) >= SelfIndex();
            ++res.counts["cells"];
            bool any = false;
            if (!RegenEditRecord(path, [&](OwnedBody& b, bool* changed) {
                    size_t d = FindSub(b, "DATA");
                    if (d == SIZE_MAX) {
                        if (!RegenAddSub("CELL", b, "DATA", Bytes{0x02, 0x00})) return false;
                        Changed(form, "regenerate", "DATA", "", "flags 0x02");
                        *changed = true;
                    } else if (b.subs[d].size >= 1) {
                        const uint8_t first = b.subs[d].data[0];
                        if (first & 0x01) {
                            Warn(form + ": DATA has the interior bit on a cell that sits in a world; the Creation Kit takes such a cell out of the world (left as it is)");
                        }
                        if (!(first & 0x02)) {
                            Bytes v(b.subs[d].data, b.subs[d].data + b.subs[d].size);
                            v[0] = static_cast<uint8_t>(first | 0x02);
                            b.Replace(d, std::move(v));
                            Changed(form, "regenerate", "DATA", "flags " + Hex2(first), "flags " + Hex2(first | 0x02));
                            *changed = true;
                        }
                    }
                    // An override keeps what the master has: only the plugin's own cells get the three fields below.
                    if (!own) {
                        any = *changed;
                        return true;
                    }
                    if (persistent && FindSub(b, "XCLC") == SIZE_MAX) {
                        if (!RegenAddSub("CELL", b, "XCLC", Bytes(12, 0))) return false;
                        Changed(form, "regenerate", "XCLC", "", "[0, 0]");
                        *changed = true;
                    }
                    if (FindSub(b, "LTMP") == SIZE_MAX) {
                        if (!RegenAddSub("CELL", b, "LTMP", Bytes(4, 0))) return false;
                        Changed(form, "regenerate", "LTMP", "", "none");
                        *changed = true;
                    }
                    if (FindSub(b, "XCLW") == SIZE_MAX) {
                        if (!RegenAddSub("CELL", b, "XCLW", RegenFloats({kRegenFltMax}))) return false;
                        Changed(form, "regenerate", "XCLW", "", "no water (max)");
                        *changed = true;
                    }
                    any = *changed;
                    return true;
                }))
                return false;
            if (any) ++res.counts["cells_changed"];
        }
        return true;
    }

    static std::string Hex2(unsigned v) {
        char buf[16];
        snprintf(buf, sizeof buf, "0x%02X", v & 0xFF);
        return buf;
    }

    // --- info-chain ----------------------------------------------------------------------

    struct RegenInfo {
        uint32_t id = 0;
        bool hasPnam = false;
        uint32_t pnam = 0;  // UINT32_MAX: names a form this plugin can't name
        bool deleted = false;
        bool isNew = false;  // defined by the file it is read from
        std::string unnamed;  // the file that owns the INFO or its PNAM's form, when this plugin can't name it
    };

    // A file's INFOs of the topics asked for (this plugin's FormIDs), in file order.
    bool RegenInfosOf(const Document& d, const std::vector<std::string>& dm, const std::set<uint32_t>& topics,
                      std::map<uint32_t, std::vector<RegenInfo>>* out) {
        const Node* top = RegenTopGroup(d, "DIAL");
        if (!top) return true;
        auto ownerOf = [&](uint32_t v) { return (v >> 24) < dm.size() ? dm[v >> 24] : d.name(); };
        for (const NodePtr& g : top->children) {
            if (!g->isGroup || g->groupType() != 7) continue;
            const uint32_t topic = OursFrom(d, dm, g->groupLabel());
            if (!topics.count(topic)) continue;
            auto& list = (*out)[topic];
            for (const NodePtr& r : g->children) {
                if (r->isGroup || !SigIs(r->sig(), "INFO")) continue;
                RegenInfo in;
                in.id = OursFrom(d, dm, r->formId());
                in.deleted = (r->flags() & kFlagDeleted) != 0;
                in.isNew = (r->formId() >> 24) >= dm.size();
                if (in.id == UINT32_MAX) in.unnamed = ownerOf(r->formId());
                Bytes p;
                bool bad = false;
                const bool found = RegenSub(*r, "PNAM", &p, &bad);
                if (bad) return Fail("opaque_record", FormKeyIn(d, dm, r->formId()) + ": the compressed body will not inflate; the topic's chain can't be worked out");
                if (found && p.size() >= 4) {
                    in.hasPnam = true;
                    in.pnam = U32(p.data()) == 0 ? 0 : OursFrom(d, dm, U32(p.data()));
                    if (in.pnam == UINT32_MAX && in.unnamed.empty()) in.unnamed = ownerOf(U32(p.data()));
                }
                list.push_back(in);
            }
        }
        return true;
    }

    // One INFO of a file into the topic's chain (see the top of this file).
    static void RegenChainPut(std::vector<uint32_t>* chain, const RegenInfo& in) {
        auto at = std::find(chain->begin(), chain->end(), in.id);
        if (in.deleted) return;  // stays where it is, or never enters
        if (at != chain->end()) chain->erase(at);
        if (in.hasPnam && in.pnam == 0) {
            chain->insert(chain->begin(), in.id);
            return;
        }
        if (in.hasPnam) {
            auto after = std::find(chain->begin(), chain->end(), in.pnam);
            // A PNAM naming nothing the chain holds (yet) counts as "no previous": the INFO goes first.
            chain->insert(after == chain->end() ? chain->begin() : after + 1, in.id);
            return;
        }
        chain->push_back(in.id);
    }

    bool RegenInfoChain(const Value& op) {
        const Node* top = RegenTopGroup(doc, "DIAL");
        if (!top) return true;
        uint32_t topIndex = 0;
        for (; topIndex < doc.root().children.size(); ++topIndex)
            if (doc.root().children[topIndex].get() == top) break;
        // The plugin's topics (not deleted), each with its INFO group, if it has one.
        struct Topic {
            uint32_t record = 0;  // child index of the DIAL
            uint32_t group = UINT32_MAX;  // child index of its INFO group
            uint32_t id = 0;
        };
        std::vector<Topic> topics;
        std::set<uint32_t> ids;
        uint32_t minOwner = UINT32_MAX;
        for (uint32_t j = 0; j < top->children.size(); ++j) {
            const Node& c = *top->children[j];
            if (c.isGroup || !SigIs(c.sig(), "DIAL") || (c.flags() & kFlagDeleted)) continue;
            Topic t;
            t.record = j;
            t.id = c.formId();
            if (j + 1 < top->children.size()) {
                const Node& g = *top->children[j + 1];
                if (g.isGroup && g.groupType() == 7 && g.groupLabel() == t.id) t.group = j + 1;
            }
            topics.push_back(t);
            ids.insert(t.id);
            if (t.group != UINT32_MAX && (t.id >> 24) < SelfIndex()) {
                // An override of a master's topic with INFOs: the masters from its owner on hold its chain.
                bool anyInfo = false;
                for (const NodePtr& r : top->children[t.group]->children) anyInfo = anyInfo || (!r->isGroup && SigIs(r->sig(), "INFO"));
                if (anyInfo) minOwner = std::min(minOwner, t.id >> 24);
            }
        }
        if (topics.empty()) return true;
        // The INFOs of a topic of the plugin must be in the one group right after its DIAL: the chain is written back
        // into that group.
        auto infosIn = [](const Node& g) {
            return std::any_of(g.children.begin(), g.children.end(), [](const NodePtr& r) { return !r->isGroup && SigIs(r->sig(), "INFO"); });
        };
        for (uint32_t j = 0; j < top->children.size(); ++j) {
            const Node& g = *top->children[j];
            if (!g.isGroup || g.groupType() != 7 || !ids.count(g.groupLabel()) || !infosIn(g)) continue;
            const bool right = j > 0 && !top->children[j - 1]->isGroup && top->children[j - 1]->formId() == g.groupLabel();
            bool first = true;
            for (uint32_t k = 0; k < j; ++k) {
                const Node& o = *top->children[k];
                if (o.isGroup && o.groupType() == 7 && o.groupLabel() == g.groupLabel() && infosIn(o)) first = false;
            }
            if (!right || !first) {
                return Fail("split_info_group", FormKey(g.groupLabel()) + ": the topic's INFOs are in more than one group, or in a group that does not follow the topic's DIAL; "
                                                    "the chain can't be written back safely. Nothing was done");
            }
        }
        if (minOwner != UINT32_MAX && !RegenMastersFrom(minOwner, "info-chain")) return false;
        std::map<uint32_t, std::vector<uint32_t>> chains;
        std::map<uint32_t, std::string> unnamed;  // topic -> a file of its chain this plugin can't name
        if (minOwner != UINT32_MAX) {
            for (uint32_t h = minOwner; h < SelfIndex(); ++h) {
                Document* m = MasterDocument(h);
                std::map<uint32_t, std::vector<RegenInfo>> theirs;
                if (!RegenInfosOf(*m, MastersOf(*m), ids, &theirs)) return false;
                for (const auto& [topic, infos] : theirs)
                    for (const RegenInfo& in : infos) {
                        if (!in.unnamed.empty() && !in.deleted) unnamed[topic] = in.unnamed;
                        RegenChainPut(&chains[topic], in);
                    }
            }
        }
        std::map<uint32_t, std::vector<RegenInfo>> own;
        if (!RegenInfosOf(doc, e.masters_, ids, &own)) return false;
        for (const auto& [topic, infos] : own)
            for (const RegenInfo& in : infos) {
                // The plugin's own new INFO that is deleted never enters the chain (and leaves the file).
                if (in.deleted && in.isNew) continue;
                if (!in.unnamed.empty() && !in.deleted) unnamed[topic] = in.unnamed;
                RegenChainPut(&chains[topic], in);
            }
        // A chain this plugin writes must be nameable: a PNAM is never written as FFFFFFFF, nor INFOs of a file the
        // plugin can't name folded into one entry.
        for (const auto& [topic, file] : unnamed) {
            if (own.count(topic) && !own[topic].empty()) {
                return Fail("unnamed_form", FormKey(topic) + ": an INFO of the chain belongs to " + file + ", which this plugin does not name (it is not among its masters); "
                                                "its PNAM can't be written. Add " + file + " as a master. Nothing was done");
            }
        }
        // Written from the last topic to the first: a group that empties leaves its place without moving the others.
        bool droppedAny = false;
        for (size_t ti = topics.size(); ti-- > 0;) {
            const Topic& t = topics[ti];
            const std::vector<uint32_t>& chain = chains[t.id];
            const bool ownTopic = (t.id >> 24) >= SelfIndex();
            const std::string topicForm = FormKey(t.id);
            std::vector<NodePtr> kids;
            bool hasInfos = false;
            if (t.group != UINT32_MAX) {
                NodePtr keep = doc.rootPtr();
                const Node& g = *doc.At(Path{topIndex, t.group});
                bool onlyInfos = true;
                for (const NodePtr& r : g.children) {
                    if (r->isGroup || !SigIs(r->sig(), "INFO")) onlyInfos = false;
                    else hasInfos = true;
                }
                if (!onlyInfos) {
                    Warn(topicForm + ": the INFO group holds something other than INFO records; the topic is left as it is");
                    continue;
                }
                if (hasInfos) {
                    struct Row {
                        NodePtr node;
                        size_t pos;
                        bool drop;
                    };
                    std::vector<Row> rows;
                    for (const NodePtr& r : g.children) {
                        const bool drop = (r->flags() & kFlagDeleted) && (r->formId() >> 24) >= SelfIndex();
                        auto at = std::find(chain.begin(), chain.end(), r->formId());
                        rows.push_back({r, at == chain.end() ? SIZE_MAX : static_cast<size_t>(at - chain.begin()), drop});
                    }
                    std::vector<Row> order = rows;
                    std::stable_sort(order.begin(), order.end(), [](const Row& a, const Row& b) { return a.pos < b.pos; });
                    for (size_t k = 0; k < order.size(); ++k)
                        if (order[k].node != rows[k].node) {
                            ++res.counts["infos_moved"];
                            Changed(FormKey(rows[k].node->formId()), "regenerate", "order", "", "moved within " + topicForm);
                        }
                    for (const Row& r : order) {
                        if (r.drop) {
                            ++res.counts["infos_dropped"];
                            droppedAny = true;
                            Changed(FormKey(r.node->formId()), "regenerate", "INFO", "deleted, own", "dropped from " + topicForm);
                            continue;
                        }
                        const bool deleted = (r.node->flags() & kFlagDeleted) != 0;
                        uint32_t want = 0;
                        if (!deleted && r.pos != SIZE_MAX && r.pos > 0) want = chain[r.pos - 1];
                        NodePtr node = r.node;
                        OwnedBody b;
                        if (!LoadBody(*node, &b)) return false;
                        size_t pi = FindSub(b, "PNAM");
                        const bool has = pi != SIZE_MAX && b.subs[pi].size >= 4;
                        const uint32_t have = has ? U32(b.subs[pi].data) : 0;
                        bool edited = false;
                        const std::string form = FormKey(r.node->formId());
                        if (deleted) {
                            if (pi != SIZE_MAX) {
                                b.subs.erase(b.subs.begin() + pi);
                                Changed(form, "regenerate", "PNAM", FormKey(have), "none (deleted)");
                                edited = true;
                            }
                        } else if (!has || have != want) {
                            Bytes v(4, 0);
                            PutU32(v.data(), want);
                            if (pi != SIZE_MAX) b.Replace(pi, std::move(v));
                            else if (!RegenAddSub("INFO", b, "PNAM", std::move(v))) return false;
                            Changed(form, "regenerate", "PNAM", has ? Hex6(have) == "000000" && have == 0 ? "0" : FormKey(have) : "none", want ? FormKey(want) : "0");
                            edited = true;
                        }
                        if (edited) {
                            ++res.counts["pnam_changed"];
                            node = WithBody(*node, b);
                        }
                        kids.push_back(node);
                    }
                }
            }
            // TIFC: the chain's length. A topic of the master's that the plugin holds no INFO of keeps its count.
            if (ownTopic || hasInfos) {
                const uint32_t want = static_cast<uint32_t>(chain.size());
                Path dialPath{topIndex, t.record};
                bool tifcChanged = false;
                if (!RegenEditRecord(dialPath, [&](OwnedBody& b, bool* changed) {
                        size_t i = FindSub(b, "TIFC");
                        Bytes v(4, 0);
                        PutU32(v.data(), want);
                        if (i == SIZE_MAX) {
                            if (!RegenAddSub("DIAL", b, "TIFC", std::move(v))) return false;
                            Changed(topicForm, "regenerate", "TIFC", "none", std::to_string(want));
                            *changed = true;
                        } else if (b.subs[i].size != 4 || U32(b.subs[i].data) != want) {
                            const std::string was = b.subs[i].size >= 4 ? std::to_string(U32(b.subs[i].data)) : "?";
                            b.Replace(i, std::move(v));
                            Changed(topicForm, "regenerate", "TIFC", was, std::to_string(want));
                            *changed = true;
                        }
                        tifcChanged = *changed;
                        return true;
                    }))
                    return false;
                if (tifcChanged) ++res.counts["tifc_changed"];
            }
            ++res.counts["topics"];
            if (t.group == UINT32_MAX || !hasInfos) continue;
            // The group again, with the INFOs in chain order (the group goes when none is left).
            Path groupPath{topIndex, t.group};
            bool same = true;
            {
                NodePtr keep = doc.rootPtr();
                const Node& g = *doc.At(groupPath);
                same = g.children.size() == kids.size();
                for (size_t k = 0; same && k < kids.size(); ++k) same = g.children[k] == kids[k];
            }
            if (same) continue;
            if (kids.empty()) {
                doc.SetRoot(doc.Replaced(groupPath, nullptr));
            } else {
                auto ng = std::make_shared<Node>(*doc.At(groupPath));
                ng->span = nullptr;
                ng->spanSize = 0;
                ng->children = kids;
                doc.SetRoot(doc.Replaced(groupPath, ng));
            }
        }
        if (droppedAny && !RefreshHedr()) return false;
        (void)op;
        return true;
    }

    // --- the op --------------------------------------------------------------------------

    bool OpRegenerate(const Value& op) {
        static const char* const kKeys[] = {"op", "what", "keep_rnam_ofst", "drop_rnam_ofst", "data", "force", "confirm"};
        for (const auto& kv : op.Members()) {
            const std::string& k = kv.first;
            if (!std::any_of(std::begin(kKeys), std::end(kKeys), [&](const char* x) { return k == x; })) {
                return Fail("bad_op", "regenerate: no key called " + k + " (what, keep_rnam_ofst, data)");
            }
        }
        if (const Value* kv = op.Find("keep_rnam_ofst"); kv && kv->kind() != Value::Kind::Bool)
            return Fail("bad_op", "regenerate: keep_rnam_ofst is true or false");
        if (const Value* old = op.Find("drop_rnam_ofst")) {
            // The old key: dropping is the default now, so true is a no-op alias; false would mean "keep".
            if (old->kind() != Value::Kind::Bool || !old->AsBool() || BoolOr(op, "keep_rnam_ofst", false))
                return Fail("bad_op", "regenerate: drop_rnam_ofst is gone (RNAM and OFST are always dropped); use keep_rnam_ofst: true to keep them");
        }
        const Value* w = op.Find("what");
        if (!w) return Fail("bad_op", "regenerate needs what: world-bounds, cell-fields, info-chain (a list, a comma string, or \"all\")");
        std::vector<std::string> names;
        auto split = [&](const std::string& text) {
            size_t p = 0;
            while (p <= text.size()) {
                size_t q = text.find(',', p);
                if (q == std::string::npos) q = text.size();
                std::string k = text.substr(p, q - p);
                while (!k.empty() && k.front() == ' ') k.erase(0, 1);
                while (!k.empty() && k.back() == ' ') k.pop_back();
                if (!k.empty()) names.push_back(Lower(k));
                p = q + 1;
            }
        };
        if (w->IsString()) {
            split(w->AsString());
        } else if (w->kind() == Value::Kind::List) {
            for (const Value& k : w->Items()) {
                if (!k.IsString()) return Fail("bad_op", "regenerate: what is a list of names");
                split(k.AsString());
            }
        } else {
            return Fail("bad_op", "regenerate: what is a list of names, a comma string or \"all\"");
        }
        if (names.empty()) return Fail("bad_op", "regenerate: what names nothing");
        std::set<std::string> what;
        for (const std::string& n : names) {
            if (n == "all") {
                what.insert({"world-bounds", "cell-fields", "info-chain", "location-lists"});
            } else if (n == "world-bounds" || n == "cell-fields" || n == "info-chain" || n == "location-lists") {
                what.insert(n);
            } else {
                return Fail("bad_op", "regenerate: no such thing to regenerate: " + n + " (world-bounds, cell-fields, info-chain, location-lists)");
            }
        }
        std::wstring dir = DataDir(op);
        DataDirScope scope(e.dataDir_, dir);
        const size_t before = res.changes.size();
        regenWorldsChanged_.clear();
        if (what.count("cell-fields") && !RegenCellFields(op)) return false;
        if (what.count("world-bounds") && !RegenWorldBounds()) return false;
        if (what.count("info-chain") && !RegenInfoChain(op)) return false;
        if (!regenWorldsChanged_.empty()) res.counts["worlds_changed"] += regenWorldsChanged_.size();
        // location-lists last: it reads the cells' fields as they are saved.
        if (what.count("location-lists")) {
            try {
                if (!RegenLocationLists(op, true)) return false;
            } catch (const LocFail& f) {
                return Fail(f.code.c_str(), f.message);
            }
        }
        if (res.changes.size() == before) Changed(doc.name(), "unchanged", "regenerate", "", "");
        return true;
    }
