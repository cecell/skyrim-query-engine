    // --- what names a list item, kept true when remove-sub takes the item ----------------------
    // Included inside Editor::Impl (ops.cpp). Checked on every record of the 80 Bethesda plugins:
    //   QUST: a stage fragment names its stage by number (INDX) and its log entry by place in the stage (9,171 of
    //         9,171); an alias entry names its alias by ID (ALST / ALLS; 3,745 of 3,745; IDs are no places in 1,017
    //         quests). Removing a stage drops its fragments; a log entry drops its fragment and the later log
    //         entries of the stage move up; an alias drops its alias entry.
    //   PERK: a fragment is named by the entry's EPF3.fragment_index (25 of 25; 12 of them not the entry's place),
    //         and those indexes run 0..n-1, one per fragment (18 of 18 perks). Removing an entry drops its fragment
    //         and the higher indexes move down by one, in the fragments and in the other entries' EPF3.
    //   SCEN: OnStart / OnCompletion fragments name a phase by place (801 of 801), Action fragments an action by its
    //         INAM (7 of 7); every action's start and end phase is a place (16,561 of 16,561). Removing a phase that
    //         an action starts or ends in is refused; otherwise its fragments go and later phases move down, in the
    //         fragments and in the actions. Removing an action drops its Action fragments; an actor that an action
    //         names is refused.
    //   PACK: data input k is the k-th ANAM before XNAM, its ID the k-th UNAM there, PKCU.data_input_count counts
    //         them (7,988 of 7,988); procedures name inputs by ID (PKC2); the procedure tree after XNAM is in
    //         pre-order, a branch's PRCB counting its children (246 of 246). Removing an input takes its ID, its name
    //         entry (UNAM BNAM PNAM) and one off the count; refused while a procedure (PKC2) or a condition names it
    //         or the package fills a template's inputs. A quest alias is refused while an objective target (QSTA),
    //         another alias (ALCA / ALFA / ALNA) or a condition of the quest names it. Removing a branch takes its subtree and one off its parent's count; the root is
    //         refused.
    // Refused with force: the edit is made as asked, the rest left as it is, with a warning.

    struct ItemEdit {
        std::string rt, formText;
        uint32_t self = 0;  // the record's FormID as stored
        bool force = false;
        std::vector<size_t> alsoRemove;  // more subrecords that go with the item
    };

    // A refusal that force turns into a warning: false (refused), or true with the warning given and *forced set.
    bool LinkRefused(const ItemEdit& x, const std::string& why, bool* forced) {
        if (!x.force) return Fail("linked_subrecord", x.formText + ": " + why + "; force removes it anyway");
        Warn(x.formText + ": " + why + " (forced; left as it is)");
        *forced = true;
        return true;
    }

    // The record's VMAD for an item removal. *at SIZE_MAX: none, or one that doesn't read and force (warned).
    bool ItemVmad(const ItemEdit& x, const OwnedBody& b, size_t* at, vmad::Vmad* v) {
        *at = SIZE_MAX;
        size_t i = FindSub(b, "VMAD");
        if (i == SIZE_MAX) return true;
        const SubView& s = b.subs[i];
        std::string why;
        if (!vmad::Parse(x.rt, s.data, s.size, v, &why) || vmad::Write(*v) != Bytes(s.data, s.data + s.size)) {
            if (why.empty()) why = "does not write back to the same bytes";
            if (!x.force) return Fail("vmad_opaque", x.formText + " VMAD: " + why + "; its fragments may name what goes: force removes it anyway");
            Warn(x.formText + " VMAD: " + why + "; its fragments were not looked at (forced)");
            return true;
        }
        *at = i;
        return true;
    }

    void PutVmad(OwnedBody& b, size_t at, const vmad::Vmad& v) {
        Bytes now = vmad::Write(v);
        const SubView& s = b.subs[at];
        if (now != Bytes(s.data, s.data + s.size)) b.Replace(at, std::move(now));
    }

    void Renumber(OwnedBody& b, size_t i, size_t offset, int width, uint32_t value) {
        Bytes raw(b.subs[i].data, b.subs[i].data + b.subs[i].size);
        for (int k = 0; k < width; ++k) raw[offset + static_cast<size_t>(k)] = static_cast<uint8_t>(value >> (8 * k));
        b.Replace(i, std::move(raw));
    }

    static uint32_t StageOf(const SubView& s) { return s.size == 2 ? s.data[0] : s.size >= 2 ? static_cast<uint32_t>(s.data[0] | s.data[1] << 8) : 0; }

    // QUST: a stage (INDX) or one of its log entries (QSDT, log < 0: the whole stage).
    bool QuestStageLinks(ItemEdit& x, OwnedBody& b, size_t stageAt, int64_t log) {
        size_t at;
        vmad::Vmad v;
        if (!ItemVmad(x, b, &at, &v)) return false;
        if (at == SIZE_MAX || !v.frag.present) return true;
        uint32_t stage = StageOf(b.subs[stageAt]);
        auto& q = v.frag.quest;
        bool named = std::any_of(q.begin(), q.end(), [&](const vmad::QuestEntry& e) {
            return (e.stageWord & 0xFFFF) == stage && (log < 0 || e.log >= static_cast<uint32_t>(log));
        });
        if (!named) return true;
        for (size_t i = 0; i < b.subs.size(); ++i) {
            if (i != stageAt && SigIs(b.subs[i].sig, "INDX") && StageOf(b.subs[i]) == stage) {
                bool forced = false;
                if (!LinkRefused(x, "two stages hold number " + std::to_string(stage) + ", so which one its VMAD fragments mean can't be told", &forced)) return false;
                return true;
            }
        }
        std::string gone;
        for (size_t i = q.size(); i-- > 0;) {
            if ((q[i].stageWord & 0xFFFF) != stage) continue;
            if (log < 0 || q[i].log == static_cast<uint32_t>(log)) {
                gone = q[i].fragment + (gone.empty() ? "" : " ") + gone;
                q.erase(q.begin() + static_cast<std::ptrdiff_t>(i));
            } else if (q[i].log > static_cast<uint32_t>(log)) {
                --q[i].log;
            }
        }
        PutVmad(b, at, v);
        std::string field = "VMAD fragments of stage " + std::to_string(stage) + (log < 0 ? "" : " log " + std::to_string(log));
        Changed(x.formText, "remove-sub", field, gone, log < 0 ? "" : "later log entries of the stage moved up");
        return true;
    }

    // Functions with a second parameter (the reference database's function table, plus every function whose second
    // parameter is a FormID or text): a parameter 2 of 0 names nothing for the others.
    static bool TakesSecondParam(uint16_t func) {
        static const std::set<uint16_t> kSecond = {59, 79, 180, 181, 258, 407, 448, 550, 576, 584, 592, 596, 601, 604, 605, 606, 610, 629, 630, 639, 650};
        if (kSecond.count(func)) return true;
        const ConditionParamRow* row = ConditionRow(func);
        return row && (row->text2 || (row->p2 && row->p2[0]));
    }

    // Where the conditions of a record name a quest alias (`alias`) or a package data input (otherwise) by its ID:
    // run on quest alias (5) / package data (6) holds it in parameter 3; type flag 0x02 (parameters are aliases) /
    // 0x08 (parameters are package data) makes parameters 1 and 2 IDs; and the functions whose first parameter is an
    // alias (GetIsAliasRef, HasSameEditorLocAsRefAlias, GetLocAliasRefTypeAliveCount, IsInSameCurrentLocAsRefAlias,
    // LocAliasIsLocation, LocAliasHasKeyword). Checked on the 80 Bethesda plugins: run on 5 / 6 with parameter 3 an
    // ID in every case (QUST 283, PACK 246); Skyrim.esm 01C338 names inputs 28 and 30 with 0x08 and input 4 with run
    // on 6. Subrecords in [skipFirst, skipLast) are not looked at (they go with the item).
    std::string ConditionsNaming(const OwnedBody& b, int64_t id, bool alias, size_t skipFirst, size_t skipLast) {
        static const std::set<uint16_t> kAliasFirst = {566, 181, 601, 604, 605, 610};
        std::string out;
        size_t n = 0;
        for (size_t i = 0; i < b.subs.size(); ++i) {
            if (!SigIs(b.subs[i].sig, "CTDA")) continue;
            size_t me = n++;
            if (i >= skipFirst && i < skipLast) continue;
            const SubView& c = b.subs[i];
            if (c.size < 32) continue;
            uint8_t flags = c.data[0];
            uint16_t func = static_cast<uint16_t>(c.data[8] | c.data[9] << 8);
            int32_t p1 = static_cast<int32_t>(U32(c.data + 12)), p2 = static_cast<int32_t>(U32(c.data + 16)), p3 = static_cast<int32_t>(U32(c.data + 28));
            uint32_t runOn = U32(c.data + 20);
            bool params = (flags & (alias ? 0x02 : 0x08)) != 0 || (alias && kAliasFirst.count(func));
            bool named = (runOn == (alias ? 5u : 6u) && p3 == id) || (params && p1 == id) ||
                         ((flags & (alias ? 0x02 : 0x08)) && p2 == id && (id != 0 || TakesSecondParam(func)));
            if (named) out += (out.empty() ? "CTDA[" : ", CTDA[") + std::to_string(me) + "]";
        }
        return out;
    }

    // QUST: an alias (ALST / ALLS): refused while the quest names it elsewhere (an objective target's QSTA, another
    // alias's ALCA / ALFA / ALNA, a condition: see ConditionsNaming); its VMAD alias entry goes; properties that name
    // it are listed.
    bool QuestAliasLinks(ItemEdit& x, OwnedBody& b, size_t first, size_t last) {
        if (b.subs[first].size < 4) return true;
        uint32_t id = U32(b.subs[first].data);
        std::string namers;
        size_t qsta = 0;
        for (size_t i = 0; i < b.subs.size(); ++i) {
            if (i >= first && i < last) continue;
            const SubView& s = b.subs[i];
            bool hit = false;
            if ((SigIs(s.sig, "QSTA") || SigIs(s.sig, "ALFA") || SigIs(s.sig, "ALNA")) && s.size >= 4) hit = U32(s.data) == id;
            if (SigIs(s.sig, "ALCA") && s.size >= 2) hit = static_cast<uint32_t>(s.data[0] | s.data[1] << 8) == (id & 0xFFFF);
            if (hit) {
                std::string what = SigIs(s.sig, "QSTA") ? "QSTA[" + std::to_string(qsta) + "] (an objective target)" : SigText(s.sig) + " (another alias)";
                namers += (namers.empty() ? "" : ", ") + what;
            }
            if (SigIs(s.sig, "QSTA")) ++qsta;
        }
        std::string conds = ConditionsNaming(b, static_cast<int32_t>(id), true, first, last);
        if (!conds.empty()) namers += (namers.empty() ? "" : ", ") + conds;
        if (!namers.empty()) {
            bool forced = false;
            if (!LinkRefused(x, namers + " name(s) alias " + std::to_string(id), &forced)) return false;
        }
        size_t at;
        vmad::Vmad v;
        if (!ItemVmad(x, b, &at, &v)) return false;
        if (at == SIZE_MAX) return true;
        auto names = [&](const Bytes& obj) {
            uint32_t fid;
            uint16_t alias, unused;
            return vmad::ObjectOf(obj, v.format, &fid, &alias, &unused) && fid == x.self && alias == id;
        };
        size_t props = 0;
        auto scan = [&](const std::vector<vmad::Script>& list) {
            for (const auto& s : list)
                for (const auto& p : s.props)
                    if (vmad::ElementType(p.type) == vmad::kObject)
                        for (const auto& item : p.items) props += names(item);
        };
        scan(v.scripts);
        auto& al = v.frag.aliases;
        size_t before = al.size();
        al.erase(std::remove_if(al.begin(), al.end(), [&](const vmad::Alias& a) { return names(a.object); }), al.end());
        for (const auto& a : al) scan(a.scripts);
        if (al.size() != before) {
            PutVmad(b, at, v);
            Changed(x.formText, "remove-sub", "VMAD alias " + std::to_string(id), "its scripts", "");
        }
        if (props) {
            Warn(x.formText + ": " + std::to_string(props) + (props == 1 ? " script property in its VMAD still names alias " : " script properties in its VMAD still name alias ") +
                 std::to_string(id));
        }
        return true;
    }

    // PERK: an entry with a fragment (EPF3.fragment_index).
    bool PerkEntryLinks(ItemEdit& x, OwnedBody& b, size_t first, size_t last) {
        size_t own = SIZE_MAX;
        for (size_t i = first; i < last; ++i)
            if (SigIs(b.subs[i].sig, "EPF3") && b.subs[i].size >= 4) own = i;
        if (own == SIZE_MAX) return true;
        size_t at;
        vmad::Vmad v;
        if (!ItemVmad(x, b, &at, &v)) return false;
        if (at == SIZE_MAX || !v.frag.present) return true;
        uint32_t j = static_cast<uint32_t>(b.subs[own].data[2] | b.subs[own].data[3] << 8);
        std::vector<size_t> others;
        for (size_t i = 0; i < b.subs.size(); ++i) {
            if ((i >= first && i < last) || !SigIs(b.subs[i].sig, "EPF3") || b.subs[i].size < 4) continue;
            uint32_t k = static_cast<uint32_t>(b.subs[i].data[2] | b.subs[i].data[3] << 8);
            if (k == j) {
                bool forced = false;
                return LinkRefused(x, "another entry names fragment " + std::to_string(j) + " too", &forced);
            }
            if (k > j) others.push_back(i);
        }
        auto& p = v.frag.perk;
        std::string gone;
        for (size_t i = p.size(); i-- > 0;) {
            if (p[i].index == j) {
                gone = p[i].fragment;
                p.erase(p.begin() + static_cast<std::ptrdiff_t>(i));
            } else if (p[i].index > j) {
                --p[i].index;
            }
        }
        for (size_t i : others) Renumber(b, i, 2, 2, static_cast<uint32_t>(b.subs[i].data[2] | b.subs[i].data[3] << 8) - 1);
        PutVmad(b, at, v);
        Changed(x.formText, "remove-sub", "VMAD perk fragment " + std::to_string(j), gone,
                others.empty() ? "" : "higher fragment indexes moved down, in the fragments and the entries' EPF3");
        return true;
    }

    // SCEN: the runs of a marker pair (HNAM .. HNAM, ANAM .. ANAM), [start, end).
    static std::vector<std::pair<size_t, size_t>> PairRuns(const std::vector<SubView>& subs, const char* marker) {
        std::vector<std::pair<size_t, size_t>> out;
        size_t open = SIZE_MAX;
        for (size_t i = 0; i < subs.size(); ++i) {
            if (!SigIs(subs[i].sig, marker)) continue;
            if (open == SIZE_MAX) {
                open = i;
            } else {
                out.emplace_back(open, i + 1);
                open = SIZE_MAX;
            }
        }
        return out;
    }
    // An action's first subrecord `sig` in its run (SNAM: the start phase; ENAM: the end phase; INAM; ALID).
    static size_t InAction(const std::vector<SubView>& subs, std::pair<size_t, size_t> run, const char* sig) {
        for (size_t i = run.first + 1; i + 1 < run.second; ++i)
            if (SigIs(subs[i].sig, sig) && subs[i].size >= 4) return i;
        return SIZE_MAX;
    }

    bool ScenePhaseLinks(ItemEdit& x, OwnedBody& b, size_t first) {
        uint32_t phase = 0;
        for (size_t i = 0; i < first; ++i) phase += SigIs(b.subs[i].sig, "HNAM");
        phase /= 2;
        bool forced = false;
        std::vector<size_t> later;
        for (const auto& run : PairRuns(b.subs, "ANAM")) {
            for (const char* sig : {"SNAM", "ENAM"}) {
                size_t i = InAction(b.subs, run, sig);
                if (i == SIZE_MAX) continue;
                uint32_t p = U32(b.subs[i].data);
                if (p == phase && !forced) {
                    if (!LinkRefused(x, "an action starts or ends in phase " + std::to_string(phase), &forced)) return false;
                }
                if (p > phase) later.push_back(i);
            }
        }
        size_t at;
        vmad::Vmad v;
        if (!ItemVmad(x, b, &at, &v)) return false;
        for (size_t i : later) Renumber(b, i, 0, 4, U32(b.subs[i].data) - 1);
        std::string gone;
        if (at != SIZE_MAX && v.frag.present) {
            auto& ph = v.frag.phases;
            for (size_t i = ph.size(); i-- > 0;) {
                if (ph[i].kind == 0) continue;  // an action's, by INAM
                if (ph[i].index == phase) {
                    gone = ph[i].fragment + (gone.empty() ? "" : " ") + gone;
                    ph.erase(ph.begin() + static_cast<std::ptrdiff_t>(i));
                } else if (ph[i].index > phase) {
                    --ph[i].index;
                }
            }
            PutVmad(b, at, v);
        }
        if (!later.empty() || !gone.empty()) {
            Changed(x.formText, "remove-sub", "phase " + std::to_string(phase) + " links", gone, "later phases moved down in the actions and the VMAD fragments");
        }
        return true;
    }

    bool SceneActionLinks(ItemEdit& x, OwnedBody& b, size_t first, size_t last) {
        size_t inam = InAction(b.subs, {first, last}, "INAM");
        if (inam == SIZE_MAX) return true;
        uint32_t index = U32(b.subs[inam].data);
        size_t at;
        vmad::Vmad v;
        if (!ItemVmad(x, b, &at, &v)) return false;
        if (at == SIZE_MAX || !v.frag.present) return true;
        auto& ph = v.frag.phases;
        std::string gone;
        for (size_t i = ph.size(); i-- > 0;) {
            if (ph[i].kind == 0 && ph[i].index == index) {
                gone = ph[i].fragment + (gone.empty() ? "" : " ") + gone;
                ph.erase(ph.begin() + static_cast<std::ptrdiff_t>(i));
            }
        }
        if (gone.empty()) return true;
        PutVmad(b, at, v);
        Changed(x.formText, "remove-sub", "VMAD fragments of action " + std::to_string(index), gone, "");
        return true;
    }

    bool SceneActorLinks(ItemEdit& x, OwnedBody& b, size_t first) {
        auto runs = PairRuns(b.subs, "ANAM");
        for (const auto& run : runs)
            if (first > run.first && first < run.second) return true;  // an action's actor, not the scene's
        if (b.subs[first].size < 4) return true;
        uint32_t id = U32(b.subs[first].data);
        for (const auto& run : runs) {
            size_t i = InAction(b.subs, run, "ALID");
            if (i != SIZE_MAX && U32(b.subs[i].data) == id) {
                bool forced = false;
                return LinkRefused(x, "an action names actor " + std::to_string(id), &forced);
            }
        }
        return true;
    }

    // PACK: a data input (ANAM before XNAM), an input's ID alone (UNAM before XNAM), or a branch of the tree.
    bool PackageLinks(ItemEdit& x, OwnedBody& b, size_t first, size_t last) {
        size_t xnam = FindSub(b, "XNAM");
        if (xnam == SIZE_MAX) return true;
        bool forced = false;
        if (first < xnam && SigIs(b.subs[first].sig, "UNAM")) {
            return LinkRefused(x, "a UNAM before XNAM is a data input's ID: remove the input (its ANAM)", &forced);
        }
        if (!SigIs(b.subs[first].sig, "ANAM")) return true;
        if (first < xnam) {
            std::vector<size_t> inputs, ids;
            for (size_t i = 0; i < xnam; ++i) {
                if (SigIs(b.subs[i].sig, "ANAM")) inputs.push_back(i);
                if (SigIs(b.subs[i].sig, "UNAM")) ids.push_back(i);
            }
            size_t k = static_cast<size_t>(std::find(inputs.begin(), inputs.end(), first) - inputs.begin());
            size_t pkcu = FindSub(b, "PKCU");
            if (ids.size() != inputs.size() || pkcu == SIZE_MAX || b.subs[pkcu].size != 12 || U32(b.subs[pkcu].data) != inputs.size() ||
                b.subs[ids[k]].size != 1) {
                return LinkRefused(x, "the data inputs, their IDs (UNAM) and PKCU's count don't agree here", &forced);
            }
            if (U32(b.subs[pkcu].data + 4) != 0) {
                if (!LinkRefused(x, "the package fills its template's data inputs (PKCU)", &forced)) return false;
            }
            int8_t id = static_cast<int8_t>(b.subs[ids[k]].data[0]);
            for (size_t i = xnam + 1; i < b.subs.size(); ++i) {
                if (!SigIs(b.subs[i].sig, "PKC2")) continue;
                for (size_t c = 0; c < b.subs[i].size; ++c) {
                    if (static_cast<int8_t>(b.subs[i].data[c]) == id && !forced) {
                        if (!LinkRefused(x, "a procedure uses data input " + std::to_string(id) + " (PKC2)", &forced)) return false;
                    }
                }
            }
            std::string conds = ConditionsNaming(b, id, false, first, last);
            if (!conds.empty() && !forced) {
                if (!LinkRefused(x, conds + " name(s) data input " + std::to_string(id) + " (package data)", &forced)) return false;
            }
            x.alsoRemove.push_back(ids[k]);
            for (size_t i = xnam + 1; i < b.subs.size(); ++i) {
                if (SigIs(b.subs[i].sig, "UNAM") && b.subs[i].size == 1 && static_cast<int8_t>(b.subs[i].data[0]) == id) {
                    for (size_t j = i, end = BlockEnd(x.rt, b.subs, i); j < end; ++j) x.alsoRemove.push_back(j);
                    break;
                }
            }
            Renumber(b, pkcu, 0, 4, static_cast<uint32_t>(inputs.size() - 1));
            Changed(x.formText, "remove-sub", "data input " + std::to_string(id), "", "its UNAM and name entry removed, PKCU count " + std::to_string(inputs.size() - 1));
            return true;
        }
        // The procedure tree: branches in pre-order from XNAM on.
        struct Branch {
            size_t start, end, prcb;
        };
        std::vector<Branch> tree;
        for (size_t j = xnam + 1; j < b.subs.size() && SigIs(b.subs[j].sig, "ANAM");) {
            Branch br{j, BlockEnd(x.rt, b.subs, j), SIZE_MAX};
            for (size_t i = br.start; i < br.end; ++i)
                if (SigIs(b.subs[i].sig, "PRCB") && b.subs[i].size >= 4) br.prcb = i;
            tree.push_back(br);
            j = br.end;
        }
        std::vector<size_t> parent(tree.size(), SIZE_MAX), size(tree.size(), 1);
        size_t pos = 0;
        bool ok = true;
        std::function<void(size_t)> walk = [&](size_t up) {
            if (!ok || pos >= tree.size()) {
                ok = false;
                return;
            }
            size_t me = pos++;
            parent[me] = up;
            if (tree[me].prcb != SIZE_MAX) {
                for (uint32_t c = U32(b.subs[tree[me].prcb].data); c-- > 0 && ok;) walk(me);
            }
            size[me] = pos - me;
        };
        walk(SIZE_MAX);
        if (!ok || pos != tree.size()) return LinkRefused(x, "its procedure tree does not follow the branch counts (PRCB)", &forced);
        size_t t = 0;
        while (t < tree.size() && tree[t].start != first) ++t;
        if (t == tree.size()) return true;
        if (parent[t] == SIZE_MAX) {
            if (!LinkRefused(x, "this is the procedure tree's root: the whole tree would go", &forced)) return false;
        }
        for (size_t n = t + 1; n < t + size[t]; ++n)
            for (size_t i = tree[n].start; i < tree[n].end; ++i) x.alsoRemove.push_back(i);
        if (parent[t] != SIZE_MAX) {
            size_t pr = tree[parent[t]].prcb;
            Renumber(b, pr, 0, 4, U32(b.subs[pr].data) - 1);
        }
        Changed(x.formText, "remove-sub", "procedure branch", std::to_string(size[t]) + " branch(es)", parent[t] == SIZE_MAX ? "" : "parent's PRCB count one less");
        (void)last;
        return true;
    }

    // Keeps what names the item at [first, last) of a record true, or refuses. May change other subrecords of b in
    // place and adds subrecords that go with the item to x.alsoRemove.
    bool ItemLinks(ItemEdit& x, OwnedBody& b, size_t first, size_t last) {
        const Sig& s = b.subs[first].sig;
        const std::string& rt = x.rt;
        if (rt == "QUST") {
            if (SigIs(s, "INDX")) return QuestStageLinks(x, b, first, -1);
            if (SigIs(s, "QSDT")) {
                size_t stage = SIZE_MAX;
                int64_t log = 0;
                for (size_t i = first; i-- > 0;) {
                    if (SigIs(b.subs[i].sig, "INDX")) {
                        stage = i;
                        break;
                    }
                    if (SigIs(b.subs[i].sig, "QSDT")) ++log;
                    if (SigIs(b.subs[i].sig, "QOBJ") || SigIs(b.subs[i].sig, "ANAM") || SigIs(b.subs[i].sig, "ALST") || SigIs(b.subs[i].sig, "ALLS")) break;
                }
                return stage == SIZE_MAX ? true : QuestStageLinks(x, b, stage, log);
            }
            if (SigIs(s, "ALST") || SigIs(s, "ALLS")) return QuestAliasLinks(x, b, first, last);
        }
        if (rt == "PERK" && SigIs(s, "PRKE")) return PerkEntryLinks(x, b, first, last);
        if (rt == "SCEN") {
            if (SigIs(s, "HNAM")) return ScenePhaseLinks(x, b, first);
            if (SigIs(s, "ANAM")) return SceneActionLinks(x, b, first, last);
            if (SigIs(s, "ALID")) return SceneActorLinks(x, b, first);
        }
        if (rt == "PACK") return PackageLinks(x, b, first, last);
        return true;
    }

    // A closing marker of a pair (SCEN HNAM .. HNAM, ANAM .. ANAM): an odd occurrence.
    static bool IsPairCloser(const std::string& rt, const std::vector<SubView>& subs, size_t i) {
        for (const GroupItem& g : kGroupItems) {
            if (!AppliesTo(g.rt, rt) || !SigIs(subs[i].sig, g.leader) || !g.end || std::strcmp(g.end, g.leader) != 0) continue;
            size_t before = 0;
            for (size_t k = 0; k < i; ++k) before += subs[k].sig == subs[i].sig;
            return before % 2 == 1;
        }
        return false;
    }

    // --- move-sub ------------------------------------------------------------------------
    // The n-th item of a run of repeated subrecords (with its followers / its whole item) to another place in the
    // same run. Free where the order means nothing: the repeated lists the game reads as a set (inventory, spells,
    // factions, perks, head parts, leveled entries (within one level), linked references, race models). Elsewhere the
    // catalog can't tell what the order means: refused (order_semantic) unless force. Items other data names by
    // their place (quest log entries, scene phases, package data inputs and their IDs) are refused even with force;
    // conditions have move-condition.

    static bool OrderIsFree(const std::string& rt, const Sig& sig) {
        static const char* const kSets[][2] = {{nullptr, "XLKR"}, {nullptr, "SPLO"}, {nullptr, "CNTO"}, {"NPC_", "SNAM"}, {"NPC_", "PRKR"},
                                               {"NPC_", "PNAM"}, {"LVLI", "LVLO"}, {"LVLN", "LVLO"}, {"LVSP", "LVLO"},
                                               {"ARMA", "MODL"}, {"LTEX", "GNAM"}};
        for (const auto& s : kSets)
            if (AppliesTo(s[0], rt) && SigIs(sig, s[1])) return true;
        return false;
    }
    static bool OrderIsPlace(const std::string& rt, const Sig& sig) {
        return (rt == "QUST" && SigIs(sig, "QSDT")) || (rt == "SCEN" && SigIs(sig, "HNAM")) || (rt == "PACK" && (SigIs(sig, "ANAM") || SigIs(sig, "UNAM")));
    }

    bool OpMoveSub(const Value& op) {
        const std::string& formText = StrOr(op, "form", "");
        Sig sig;
        if (!SigFrom(op.Find("sig"), &sig)) return Fail("bad_op", "move-sub needs sig, four characters");
        int64_t from, to;
        if (!op.Find("occurrence") || !op.Find("occurrence")->ToInt(&from) || from < 0) return Fail("bad_op", "move-sub needs occurrence, the item to move (from 0)");
        if (!op.Find("to") || !op.Find("to")->ToInt(&to) || to < 0) return Fail("bad_op", "move-sub needs to, the occurrence it becomes (from 0)");
        bool force = BoolOr(op, "force", false);
        Path path;
        uint32_t stored;
        if (!FindUnique(formText, op, &path, &stored)) return false;
        const Node& node = *doc.At(path);
        std::string rt = TypeOf(node);
        OwnedBody b;
        if (!LoadBody(node, &b)) return false;
        std::string what = SigText(sig);
        if (SigIs(sig, "CTDA")) return Fail("bad_op", "conditions move with move-condition (it keeps each condition's CIS1 / CIS2 with it and the list's count)");
        // The items: every occurrence that opens one (a closing marker of a pair is part of the item before it).
        std::vector<size_t> occ;
        for (size_t i = 0; i < b.subs.size(); ++i)
            if (b.subs[i].sig == sig) occ.push_back(i);
        if (static_cast<size_t>(from) >= occ.size()) return Fail("not_found", formText + " has " + std::to_string(occ.size()) + " " + what + ": no occurrence " + std::to_string(from));
        if (static_cast<size_t>(to) >= occ.size()) return Fail("bad_op", "to: " + formText + " has " + std::to_string(occ.size()) + " " + what);
        if (IsPairCloser(rt, b.subs, occ[from]) || IsPairCloser(rt, b.subs, occ[to])) {
            return Fail("bad_op", what + " closes an item here: give the occurrence that opens it");
        }
        // The run the item is in: items that follow one another directly.
        size_t at = occ[static_cast<size_t>(from)];
        std::vector<std::pair<size_t, size_t>> run;
        size_t start = at;
        for (;;) {  // back to the run's first item
            size_t prev = SIZE_MAX;
            for (size_t i : occ) {
                if (i >= start) break;
                if (!IsPairCloser(rt, b.subs, i) && BlockEnd(rt, b.subs, i) == start) prev = i;
            }
            if (prev == SIZE_MAX) break;
            start = prev;
        }
        for (size_t i = start; i < b.subs.size() && b.subs[i].sig == sig;) {
            size_t end = BlockEnd(rt, b.subs, i);
            run.emplace_back(i, end);
            i = end;
        }
        // Occurrence numbers of the run's items.
        size_t base = static_cast<size_t>(std::find(occ.begin(), occ.end(), start) - occ.begin());
        std::vector<size_t> itemOcc;
        for (const auto& r : run) itemOcc.push_back(static_cast<size_t>(std::find(occ.begin(), occ.end(), r.first) - occ.begin()));
        auto local = [&](int64_t o) -> size_t {
            for (size_t k = 0; k < itemOcc.size(); ++k)
                if (itemOcc[k] == static_cast<size_t>(o)) return k;
            return SIZE_MAX;
        };
        size_t a = local(from), z = local(to);
        if (z == SIZE_MAX) {
            return Fail("bad_op", what + " occurrence " + std::to_string(to) + " is not in the run of occurrence " + std::to_string(from) + " (occurrences " +
                                      std::to_string(base) + " to " + std::to_string(itemOcc.back()) + " follow one another)");
        }
        if (a == z) {
            Changed(formText, "unchanged", what + " occurrence " + std::to_string(from));
            return true;
        }
        if (OrderIsPlace(rt, sig)) {
            return Fail("order_semantic", rt + " " + what + ": other data names these by their place (fragments, phases, data input IDs); not moved");
        }
        if (!OrderIsFree(rt, sig)) {
            if (!force) return Fail("order_semantic", rt + " " + what + ": the order of these may mean something the catalog can't tell; force moves it");
            Warn(rt + " " + what + ": moved although the order may mean something (forced)");
        }
        std::vector<std::vector<SubView>> items;
        for (const auto& r : run) items.emplace_back(b.subs.begin() + static_cast<std::ptrdiff_t>(r.first), b.subs.begin() + static_cast<std::ptrdiff_t>(r.second));
        std::vector<SubView> moved = items[a];
        items.erase(items.begin() + static_cast<std::ptrdiff_t>(a));
        items.insert(items.begin() + static_cast<std::ptrdiff_t>(z), moved);
        // Leveled lists are sorted by level (every LVLI, LVLN and LVSP of the 80 Bethesda plugins: 0 of 4,169 LVLI and
        // 0 of 735 LVLN unsorted): an entry moves freely among entries of its own level only.
        if (SigIs(sig, "LVLO") && (rt == "LVLI" || rt == "LVLN" || rt == "LVSP")) {
            auto level = [](const std::vector<SubView>& it) { return it[0].size >= 2 ? static_cast<uint16_t>(it[0].data[0] | it[0].data[1] << 8) : 0; };
            bool sorted = true;
            for (size_t k = 1; k < items.size(); ++k) sorted = sorted && level(items[k - 1]) <= level(items[k]);
            if (!sorted) {
                std::string why = rt + " LVLO: the list would no longer be sorted by level (entry level " + std::to_string(level(moved)) + ")";
                if (!force) return Fail("order_semantic", why + "; leveled lists are sorted by level, entries move within their level; force moves it");
                Warn(why + " (forced)");
            }
        }
        size_t w = start;
        for (const auto& it : items)
            for (const SubView& s : it) b.subs[w++] = s;
        PutRecord(path, WithBody(node, b));
        Changed(formText, "move-sub", what, std::to_string(from), std::to_string(to));
        return true;
    }

    // --- leveled lists stay sorted by level ---------------------------------
    // Every LVLI, LVLN and LVSP of the 80 Bethesda plugins lists its LVLO by level, lowest first (4,169 LVLI, 735
    // LVLN, 35 LVSP; 0 unsorted). Within one level there is no order (1,632 runs of one level are not by reference),
    // so a new entry goes after the entries of its level, where appending and sorting by level puts it.
    static bool IsLeveledList(const std::string& rt) { return rt == "LVLI" || rt == "LVLN" || rt == "LVSP"; }
    static int LvloLevel(const SubView& s) { return s.size >= 2 ? static_cast<uint16_t>(s.data[0] | s.data[1] << 8) : 0; }  // unsigned, as the Creation Kit compares them
    static bool LvloSorted(const std::vector<SubView>& subs) {
        int last = -1;  // below every level
        for (const SubView& s : subs) {
            if (!SigIs(s.sig, "LVLO")) continue;
            if (LvloLevel(s) < last) return false;
            last = LvloLevel(s);
        }
        return true;
    }
    int lvloInternal_ = 0;  // add-sub's own steps (a zero entry, then its values): judged once, at the end
    // add-sub's own inner add-sub (the bytes it settled on): the load-only check was made by the outer call. A member,
    // not an op key, so an op can't skip the check (only force does, with a warning).
    int loadOnlyChecked_ = 0;
    struct InnerStep {
        int& n;
        explicit InnerStep(int& c) : n(c) { ++n; }
        ~InnerStep() { --n; }
        InnerStep(const InnerStep&) = delete;
        InnerStep& operator=(const InnerStep&) = delete;
    };

    // A new leveled list's entries (add-record's subs) put in level order, each with its COED, entries of one level
    // in the order given. False when the entries are not one run (left as they are). *moved: the order changed.
    static bool SortLvloItems(const std::string& rt, OwnedBody& b, bool* moved) {
        *moved = false;
        if (!IsLeveledList(rt) || LvloSorted(b.subs)) return true;
        std::vector<std::pair<size_t, size_t>> items;
        for (size_t i = 0; i < b.subs.size(); ++i) {
            if (!SigIs(b.subs[i].sig, "LVLO")) continue;
            size_t end = BlockEnd(rt, b.subs, i);
            if (!items.empty() && items.back().second != i) return false;
            items.emplace_back(i, end);
            i = end - 1;
        }
        std::vector<std::vector<SubView>> parts;
        for (const auto& [s, e2] : items) parts.emplace_back(b.subs.begin() + static_cast<std::ptrdiff_t>(s), b.subs.begin() + static_cast<std::ptrdiff_t>(e2));
        std::stable_sort(parts.begin(), parts.end(), [](const std::vector<SubView>& x, const std::vector<SubView>& y) { return LvloLevel(x[0]) < LvloLevel(y[0]); });
        size_t w = items.front().first;
        for (const auto& p : parts)
            for (const SubView& s : p) b.subs[w++] = s;
        *moved = true;
        return true;
    }

    // set of an LVLO (its level, or the whole entry): a list that was sorted by level must stay so. Refused
    // (order_semantic) unless force, which writes it with a warning.
    bool LvloStaysSorted(const std::string& rt, const Sig& sig, const std::vector<SubView>& before, const std::vector<SubView>& after, bool force) {
        if (lvloInternal_ || !SigIs(sig, "LVLO") || !IsLeveledList(rt) || !LvloSorted(before) || LvloSorted(after)) return true;
        std::string why = rt + " LVLO: the list would no longer be sorted by level (leveled lists are sorted by level; move the entry with move-sub, or "
                               "remove it and add it with its new level)";
        if (!force) return Fail("order_semantic", why + "; force writes it");
        Warn(why + " (forced)");
        return true;
    }

    // add-sub of an LVLO: with no place given, the new entry (occurrence `k`) goes after the last entry of its
    // level; a place given ("after" / "before") that leaves a sorted list unsorted is refused (order_semantic)
    // unless force (a warning). `wasSorted`: the list before the add.
    bool LvloPlaceNew(const Path& path, const std::string& rt, size_t k, bool placeGiven, bool wasSorted, bool force, const std::string& formText) {
        if (lvloInternal_ || !IsLeveledList(rt)) return true;
        if (!wasSorted) {
            // A list that is not in level order takes the entry where it is put (the end of the run): it is below the highest level before
            // it unless its level is the highest, and grows the loader's array by one then. Said, so that a place is asked for.
            if (!placeGiven) {
                bool highest = false;
                {
                    OwnedBody now;
                    if (LoadBody(*doc.At(path), &now)) {
                        int mine = -1, others = -1;
                        size_t n = 0;
                        for (const SubView& s : now.subs) {
                            if (!SigIs(s.sig, "LVLO")) continue;
                            if (n++ == k) mine = LvloLevel(s);
                            else others = std::max(others, LvloLevel(s));
                        }
                        highest = mine >= others;
                    }
                }
                Warn(rt + " LVLO: " + formText + " is not sorted by level, so the new entry went to the end of the list (entries are placed by level only in a sorted list); " +
                     (highest ? std::string("its level is not below any before it, so it does not grow the loader's array")
                              : std::string("its level is below one before it, so it grows the loader's array by one (R-SHARED-002 counts that)")) +
                     ": give after / before with occurrence to place it");
            }
            return true;
        }
        const Node& node = *doc.At(path);
        OwnedBody b;
        if (!LoadBody(node, &b)) return false;
        if (LvloSorted(b.subs)) return true;
        if (placeGiven) {
            std::string why = rt + " LVLO: placed there, the list would no longer be sorted by level";
            if (!force) return Fail("order_semantic", why + "; leave out after / before (it goes after the entries of its level), or force");
            Warn(why + " (forced)");
            return true;
        }
        // The entries as items (an LVLO with its COED), in order; they follow one another.
        std::vector<std::pair<size_t, size_t>> items;
        for (size_t i = 0; i < b.subs.size(); ++i) {
            if (!SigIs(b.subs[i].sig, "LVLO")) continue;
            size_t end = BlockEnd(rt, b.subs, i);
            if (!items.empty() && items.back().second != i) return true;  // not one run: left where it is
            items.emplace_back(i, end);
            i = end - 1;
        }
        if (k >= items.size()) return true;
        const int level = LvloLevel(b.subs[items[k].first]);
        std::vector<std::vector<SubView>> parts;
        for (const auto& [s, e2] : items) parts.emplace_back(b.subs.begin() + static_cast<std::ptrdiff_t>(s), b.subs.begin() + static_cast<std::ptrdiff_t>(e2));
        std::vector<SubView> moved = parts[k];
        parts.erase(parts.begin() + static_cast<std::ptrdiff_t>(k));
        size_t to = 0;
        for (size_t j = 0; j < parts.size(); ++j)
            if (LvloLevel(parts[j][0]) <= level) to = j + 1;
        parts.insert(parts.begin() + static_cast<std::ptrdiff_t>(to), moved);
        size_t w = items.front().first;
        for (const auto& p : parts)
            for (const SubView& s : p) b.subs[w++] = s;
        PutRecord(path, WithBody(node, b));
        Changed(formText, "add-sub", "LVLO", "", "placed as entry " + std::to_string(to) + ", after the entries of level " + std::to_string(level) +
                                                    " and below (the list is sorted by level)");
        return true;
    }
