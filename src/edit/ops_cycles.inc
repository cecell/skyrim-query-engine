    // --- cycles ------------------------------------------------------------------------------------------------------
    // Included inside Editor::Impl (ops.cpp). Judged on what the op changed: a record of a cycle kind (cycles.h) the op
    // wrote or removed. What a form holds after the op is the copy that now wins (its own record, else the last master's:
    // a removed override uncovers the master's). An edge is new when the form's copy before the op did not hold it (its
    // copy in the tree before the op, else the master's copy as this plugin saw it). The op is refused (code "cycle")
    // when a new edge lies on a cycle of the graph the plugin and its masters make now, the cycle named; force writes
    // it, with a warning. Renumbering ops move no edge and are passed by (change-formid warns when the form it renumbered
    // lies on a cycle: a dangling reference now names it); ops that rewrite the master list move indexes, not edges.
    bool CheckCycles(const NodePtr& before, const std::string& opName, bool force) {
        const Node* oldRoot = before.get();
        if (!oldRoot || oldRoot == &doc.root()) return true;
        if (opName == "change-formid") return WarnRenumberedCycle();
        if (opName == "renumber" || opName == "compact-light" || opName == "apply-map") return true;
        auto masterNames = [](const Node& root) {
            std::vector<std::string> out;
            Bytes scratch;
            const uint8_t* body;
            size_t size;
            if (root.children.empty() || root.children.front()->isGroup || !Document::PlainBody(*root.children.front(), &scratch, &body, &size)) return out;
            for (const SubView& sv : ParseBody(body, size).subs)
                if (SigIs(sv.sig, "MAST")) out.push_back(Lower(std::string(reinterpret_cast<const char*>(sv.data), strnlen(reinterpret_cast<const char*>(sv.data), sv.size))));
            return out;
        };
        if (oldRoot->children.empty() || doc.root().children.empty() || oldRoot->children.front() != doc.root().children.front()) {
            if (masterNames(*oldRoot) != masterNames(doc.root())) return true;
        }
        // The records of a cycle kind the op wrote (new tree), and the old copies of those it wrote or removed.
        std::set<uint32_t> ids;
        std::unordered_map<uint32_t, const Node*> olds;
        std::function<void(const Node&)> collectOld = [&](const Node& n) {
            for (const auto& ch : n.children) {
                if (ch->isGroup) collectOld(*ch);
                else if (CycleKindOf(SigText(ch->sig()))) {
                    ids.insert(ch->formId());
                    olds.emplace(ch->formId(), ch.get());
                }
            }
        };
        std::function<void(const Node&, const Node*)> walk = [&](const Node& n, const Node* o) {
            for (uint32_t i = 0; i < n.children.size(); ++i) {
                const Node* c = n.children[i].get();
                const Node* oc = o && i < o->children.size() ? o->children[i].get() : nullptr;
                if (c == oc) continue;
                if (c->isGroup && oc && oc->isGroup) {
                    walk(*c, oc);
                    continue;
                }
                if (oc) {  // what the old tree held here and the new one has no match for
                    if (oc->isGroup) {
                        collectOld(*oc);
                    } else if (CycleKindOf(SigText(oc->sig()))) {
                        ids.insert(oc->formId());
                        olds.emplace(oc->formId(), oc);
                    }
                }
                if (c->isGroup) walk(*c, nullptr);
                else if (CycleKindOf(SigText(c->sig()))) ids.insert(c->formId());
            }
            if (o)
                for (size_t i = n.children.size(); i < o->children.size(); ++i) {
                    const Node& oc = *o->children[i];
                    if (oc.isGroup) {
                        collectOld(oc);
                    } else if (CycleKindOf(SigText(oc.sig()))) {
                        ids.insert(oc.formId());
                        olds.emplace(oc.formId(), &oc);
                    }
                }
        };
        walk(doc.root(), oldRoot);
        if (ids.empty()) return true;
        // Old copies of ids the old-side walk did not reach (a record the op wrote at a new place).
        {
            std::function<void(const Node&)> findOld = [&](const Node& n) {
                for (const auto& ch : n.children) {
                    if (ch->isGroup) findOld(*ch);
                    else if (CycleKindOf(SigText(ch->sig())) && ids.count(ch->formId())) olds.emplace(ch->formId(), ch.get());
                }
            };
            bool all = true;
            for (uint32_t id : ids) all = all && olds.count(id);
            if (!all) findOld(*oldRoot);
        }
        CycleWalker walker(e);
        struct Added {
            const CycleKind* kind;
            uint16_t mask;
            uint32_t from, to;
        };
        std::vector<Added> added;
        auto edgesOf = [&](const CycleKind& kind, const std::vector<uint32_t>& targets, uint16_t useParent, bool deleted) {
            std::set<std::pair<uint32_t, uint16_t>> out;
            if (deleted) return out;
            const bool world = std::strcmp(kind.type, "WRLD") == 0;
            for (uint32_t t : targets) {
                if (!world) {
                    out.insert({walker.Norm(t), 0});
                } else {
                    for (uint16_t bit : kWorldWalkBits)
                        if (useParent & bit) out.insert({walker.Norm(t), bit});
                }
            }
            return out;
        };
        for (uint32_t id : ids) {
            Editor::SeenList now;
            if (e.SeenListOf(id, &now) != 1) continue;
            const CycleKind* kind = CycleKindOf(now.type);
            if (!kind) continue;
            const auto newEdges = edgesOf(*kind, now.entries, now.useParent, (now.flags & kFlagDeleted) != 0);
            if (newEdges.empty()) continue;
            std::set<std::pair<uint32_t, uint16_t>> oldEdges;
            auto it = olds.find(id);
            if (it != olds.end() && SigText(it->second->sig()) == kind->type) {
                CycleFields was;
                if (ReadCycleFields(*it->second, &was)) oldEdges = edgesOf(*kind, was.targets, was.useParent, (it->second->flags() & kFlagDeleted) != 0);
            } else {
                // New to this plugin: what it was before is the master's copy, if one holds the form.
                Editor::SeenList was;
                if (e.SeenListOf(id, &was, true) == 1 && was.type == kind->type)
                    oldEdges = edgesOf(*kind, was.entries, was.useParent, (was.flags & kFlagDeleted) != 0);
            }
            const uint32_t from = walker.Norm(id);
            for (const auto& edge : newEdges)
                if (!oldEdges.count(edge)) added.push_back({kind, edge.second, from, edge.first});
        }
        if (added.empty()) return true;
        // Which new edges lie on a cycle: both ends in one strongly connected group, in the graph as it stands.
        uint64_t closing = 0;
        std::string first;
        for (const CycleKind* fam : CycleFamilies()) {
            const CycleKind& kind = *fam;
            std::set<uint16_t> masks;
            for (const Added& a : added)
                if (std::strcmp(a.kind->family, kind.family) == 0) masks.insert(a.mask);
            for (uint16_t mask : masks) {
                std::vector<uint32_t> starts;
                for (const Added& a : added)
                    if (std::strcmp(a.kind->family, kind.family) == 0 && a.mask == mask) starts.push_back(a.from);
                const CycleSuccessors edges = walker.Edges(kind, mask);
                const auto comps = CyclicComponents(starts, edges);
                if (comps.empty()) continue;
                std::unordered_map<uint32_t, uint32_t> where;
                for (uint32_t g = 0; g < comps.size(); ++g)
                    for (uint32_t n : comps[g]) where[n] = g;
                for (const Added& a : added) {
                    if (std::strcmp(a.kind->family, kind.family) != 0 || a.mask != mask) continue;
                    auto u = where.find(a.from), v = where.find(a.to);
                    if (u == where.end() || v == where.end() || u->second != v->second) continue;
                    ++closing;
                    if (!first.empty()) continue;
                    std::vector<uint32_t> path = ShortestPath(a.to, a.from, edges);
                    std::vector<uint32_t> cycle{a.from};
                    if (path.size() > 1) cycle.insert(cycle.end(), path.begin(), path.end() - 1);
                    const CycleKind& shown = walker.ReportKind(comps[u->second]);
                    first = std::string(shown.what) + " cycle: " + walker.Chain(cycle) + " (" + shown.rule + "); " +
                            CycleGameText(shown, walker.Certain(kind, comps[u->second]), mask);
                }
            }
        }
        if (closing) {
            std::string message = first;
            if (closing > 1) message += " (and " + std::to_string(closing - 1) + " more new entr" + (closing == 2 ? "y" : "ies") + " that close a cycle)";
            if (!force) return Fail("cycle", message + " (force to write it anyway)");
            Warn(message + " (written: force)");
            return true;
        }
        if (walker.notFollowed()) {
            res.notes.push_back("a new entry leads to " + std::to_string(walker.notFollowed()) +
                                " form(s) of a master whose file can't be read (--data): a cycle through them is not checked");
        }
        return true;
    }

    // change-formid: the form now at its new ID may be one that references already named (they were dangling). It is not
    // refused (renumbering is not an edit of an entry); a cycle through it is a warning.
    bool WarnRenumberedCycle() {
        uint32_t stored = 0;
        if (res.newForm.empty() || !ResolveForm(res.newForm, &stored, true)) return true;
        Editor::SeenList now;
        if (e.SeenListOf(stored, &now) != 1) return true;
        const CycleKind* kind = CycleKindOf(now.type);
        if (!kind) return true;
        CycleWalker walker(e);
        const uint32_t id = walker.Norm(stored);
        std::vector<uint16_t> masks = {0};
        if (std::strcmp(kind->type, "WRLD") == 0) masks.assign(std::begin(kWorldWalkBits), std::end(kWorldWalkBits));
        for (uint16_t mask : masks) {
            const CycleSuccessors edges = walker.Edges(*kind, mask);
            auto comps = CyclicComponents({id}, edges);
            for (const auto& comp : comps) {
                if (std::find(comp.begin(), comp.end(), id) == comp.end()) continue;
                auto cycle = ShortestCycle(id, [&](uint32_t n, std::vector<uint32_t>* o) {
                    std::vector<uint32_t> succ;
                    edges(n, &succ);
                    for (uint32_t s : succ)
                        if (std::find(comp.begin(), comp.end(), s) != comp.end()) o->push_back(s);
                });
                if (cycle.empty()) cycle = {id};
                Warn(std::string(kind->what) + " cycle: " + walker.Chain(cycle) + " (" + kind->rule + "); " +
                     CycleGameText(*kind, walker.Certain(*kind, comp), mask) + " (written: the renumbered form lies on it)");
                return true;
            }
        }
        return true;
    }

