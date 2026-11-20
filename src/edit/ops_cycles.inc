    // --- cycles ------------------------------------------------------------------------------------------------------
    // Included inside Editor::Impl (ops.cpp). Judged on what the op changed: a record of a cycle kind (cycles.h) whose
    // edges changed, or one the op made. An edge is new when the record's old copy (its copy in the tree before the op,
    // else the master's copy as this plugin saw it) did not hold it. The op is refused (code "cycle") when a new edge
    // lies on a cycle of the graph the plugin and its masters make now, the cycle named; force writes it, with a
    // warning. Renumbering ops and ops that rewrite the master list move no edge and are passed by.
    bool CheckCycles(const NodePtr& before, const std::string& opName, bool force) {
        const Node* oldRoot = before.get();
        if (!oldRoot || oldRoot == &doc.root()) return true;
        if (opName == "renumber" || opName == "compact-light" || opName == "change-formid" || opName == "apply-map") return true;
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
        // The records of a cycle kind the op wrote.
        std::vector<const Node*> changed;
        std::function<void(const Node&, const Node*)> walk = [&](const Node& n, const Node* o) {
            for (uint32_t i = 0; i < n.children.size(); ++i) {
                const Node* c = n.children[i].get();
                const Node* oc = o && i < o->children.size() ? o->children[i].get() : nullptr;
                if (c == oc) continue;
                if (c->isGroup) walk(*c, oc && oc->isGroup ? oc : nullptr);
                else if (CycleKindOf(SigText(c->sig()))) changed.push_back(c);
            }
        };
        walk(doc.root(), oldRoot);
        if (changed.empty()) return true;
        // Their copies in the old tree.
        std::unordered_map<uint32_t, const Node*> olds;
        for (const Node* c : changed) olds[c->formId()] = nullptr;
        std::function<void(const Node&)> findOld = [&](const Node& n) {
            for (const auto& ch : n.children) {
                if (ch->isGroup) {
                    findOld(*ch);
                } else if (auto it = olds.find(ch->formId()); it != olds.end() && !it->second) {
                    it->second = ch.get();
                }
            }
        };
        findOld(*oldRoot);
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
        for (const Node* c : changed) {
            const CycleKind* kind = CycleKindOf(SigText(c->sig()));
            CycleFields now;
            if (!ReadCycleFields(*c, &now)) continue;
            const auto newEdges = edgesOf(*kind, now.targets, now.useParent, (c->flags() & kFlagDeleted) != 0);
            if (newEdges.empty()) continue;
            std::set<std::pair<uint32_t, uint16_t>> oldEdges;
            if (const Node* o = olds[c->formId()]; o && o->sig() == c->sig()) {
                CycleFields was;
                if (ReadCycleFields(*o, &was)) oldEdges = edgesOf(*kind, was.targets, was.useParent, (o->flags() & kFlagDeleted) != 0);
            } else {
                // New to this plugin: what it was before is the master's copy, if one holds the form.
                Editor::SeenList was;
                if (e.SeenListOf(c->formId(), &was, true) == 1 && was.type == kind->type)
                    oldEdges = edgesOf(*kind, was.entries, was.useParent, (was.flags & kFlagDeleted) != 0);
            }
            const uint32_t from = walker.Norm(c->formId());
            for (const auto& edge : newEdges)
                if (!oldEdges.count(edge)) added.push_back({kind, edge.second, from, edge.first});
        }
        if (added.empty()) return true;
        // Which new edges lie on a cycle: both ends in one strongly connected group, in the graph as it stands.
        uint64_t closing = 0;
        std::string first;
        for (const CycleKind& kind : CycleKinds()) {
            std::set<uint16_t> masks;
            for (const Added& a : added)
                if (a.kind->type == std::string(kind.type)) masks.insert(a.mask);
            for (uint16_t mask : masks) {
                std::vector<uint32_t> starts;
                for (const Added& a : added)
                    if (a.kind->type == std::string(kind.type) && a.mask == mask) starts.push_back(a.from);
                const CycleSuccessors edges = walker.Edges(kind, mask);
                const auto cyclic = CyclicNodes(starts, edges);
                if (cyclic.empty()) continue;
                for (const Added& a : added) {
                    if (a.kind->type != std::string(kind.type) || a.mask != mask) continue;
                    auto u = cyclic.find(a.from), v = cyclic.find(a.to);
                    if (u == cyclic.end() || v == cyclic.end() || u->second != v->second) continue;
                    ++closing;
                    if (!first.empty()) continue;
                    std::vector<uint32_t> path = ShortestPath(a.to, a.from, edges);
                    std::vector<uint32_t> cycle{a.from};
                    if (path.size() > 1) cycle.insert(cycle.end(), path.begin(), path.end() - 1);
                    first = std::string(kind.what) + " cycle: " + walker.Chain(cycle) + " (" + kind.rule + "); " +
                            CycleGameText(kind, walker.Certain(kind, cycle), mask);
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

