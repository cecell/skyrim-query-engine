    // --- cleaning: undelete-refs, clean-itm, clean ---------------------------------------
    // Included inside Editor::Impl (ops.cpp).
    //
    // undelete-refs: every deleted placed reference that overrides a master's reference comes back as that master's
    // reference, initially disabled: its body is the latest version among the masters that is not deleted (FormIDs
    // as this plugin stores them), its form version that version's, and then XTEL goes, any XESP is replaced by
    // {player, opposite}, and a reference that is not persistent (its own flag) sinks to z -30000. Its header keeps
    // its version-control bytes; the record is written uncompressed. Skipped and listed, nothing changed for them:
    // injected references (the defining master does not hold the form), a base form that does not exist, the
    // plugin's own references, references no master version is left for, and the cases this op does not write
    // (no DATA, text fields, a FormID whose plugin is not a master here, Skyrim.esm not a master). Deleted NAVM,
    // LAND and other deleted records are counted and left as they are.
    //
    // clean-itm: removes exactly the records skqe's ITM detection lists for the plugin as it is now, loaded with its
    // masters from the data folder (refused while a master is missing): children before parents, a child group
    // with no record left goes with its parent, empty groups go, HEDR's count, INCC and ONAM follow. Nothing else
    // is rewritten; masters stay. Runs again on its own result until the detection lists nothing (3 passes at most).
    //
    // clean: undelete-refs, then clean-itm on the result (an undeleted reference keeps its cell).

    static size_t RecordsBelow(const Node& n) {
        size_t c = 0;
        for (const auto& k : n.children) c += k->isGroup ? RecordsBelow(*k) : 1;
        return c;
    }

    // Header facts the cleaning ops change, as text: "HEDR count", "ONAM entries", "INCC".
    std::map<std::string, std::string> CleanHeaderFacts() {
        std::map<std::string, std::string> out;
        OwnedBody b;
        if (!LoadBody(*doc.tes4(), &b)) return out;
        size_t i = FindSub(b, "HEDR");
        if (i != SIZE_MAX && b.subs[i].size >= 12) out["HEDR.count"] = std::to_string(U32(b.subs[i].data + 4));
        i = FindSub(b, "ONAM");
        out["ONAM"] = i == SIZE_MAX ? std::string("none") : std::to_string(b.subs[i].size / 4) + " entries";
        // The entries themselves (not reported): one added and one removed leave the count as it was.
        out[" ONAM list"] = i == SIZE_MAX ? std::string() : HexOf(b.subs[i].data, b.subs[i].size);
        i = FindSub(b, "INCC");
        out["INCC"] = i == SIZE_MAX || b.subs[i].size != 4 ? std::string("none") : std::to_string(U32(b.subs[i].data));
        return out;
    }

    void ReportHeaderFacts(const std::map<std::string, std::string>& before) {
        auto after = CleanHeaderFacts();
        auto fact = [](const std::map<std::string, std::string>& m, const std::string& k) {
            auto it = m.find(k);
            return it == m.end() ? std::string("none") : it->second;
        };
        for (const auto& [k, v] : after) {
            if (k[0] == ' ') continue;
            std::string was = fact(before, k);
            if (was != v) Changed(doc.name(), "header", k, was, v);
            else if (k == "ONAM" && fact(before, " ONAM list") != fact(after, " ONAM list")) Changed(doc.name(), "header", k, was, v + " (other entries)");
        }
    }

    // The data folder the cleaning ops read the masters from: the op's "data", else the editor's. Empty: refused.
    bool CleanDataDir(const Value& op, const char* opName, std::wstring* dir) {
        *dir = DataDir(op);
        if (dir->empty()) {
            return Fail("needs_data", std::string(opName) + " reads the masters' records: give the folder that holds them (--data, or \"data\" in the op)");
        }
        return true;
    }

    // Every master of the plugin in the data folder, readable: else refused (master_missing), naming them.
    bool CleanMastersPresent(const char* opName) {
        std::string missing;
        for (uint32_t h = 0; h < SelfIndex(); ++h) {
            if (!MasterDocument(h)) missing += (missing.empty() ? "" : ", ") + e.masters_[h];
        }
        if (!missing.empty()) {
            return Fail("master_missing", std::string(opName) + " needs every master of " + doc.name() + " in the data folder; missing or unreadable: " + missing +
                                              ". Nothing was done");
        }
        return true;
    }

    // --- undelete-refs ---------------------------------------------------------

    struct UdrTally {
        uint64_t undeleted = 0, skipped = 0, navm = 0, land = 0, other = 0;
        std::map<std::string, uint64_t> byBase;  // undeleted, by base record type
    };

    void UdrSkip(UdrTally* t, const std::string& form, const std::string& rt, const std::string& reason) {
        ++t->skipped;
        res.skipped.push_back(form + " " + rt + ": " + reason);
    }

    bool UndeleteRefs(UdrTally* tally) {
        // Every deleted record, in file order.
        std::vector<std::pair<uint32_t, Path>> deleted;
        std::function<void(const Node&, Path&)> walk = [&](const Node& n, Path& p) {
            for (uint32_t i = 0; i < n.children.size(); ++i) {
                const Node& c = *n.children[i];
                p.push_back(i);
                if (c.isGroup) walk(c, p);
                else if (!SigIs(c.sig(), "TES4") && (c.flags() & kFlagDeleted)) deleted.emplace_back(c.formId(), p);
                p.pop_back();
            }
        };
        Path p;
        walk(doc.root(), p);
        int skyrim = -1;
        for (size_t i = 0; i < e.masters_.size(); ++i)
            if (Lower(e.masters_[i]) == "skyrim.esm") skyrim = static_cast<int>(i);
        for (const auto& [stored, path] : deleted) {
            const Node& node = *doc.At(path);
            NodePtr keepAlive = doc.rootPtr();
            std::string rt = TypeOf(node);
            std::string form = FormKey(stored);
            if (!IsPlacedType(rt)) {
                if (rt == "NAVM") {
                    ++tally->navm;
                    res.skipped.push_back(form + " NAVM: deleted navmesh, left as it is");
                } else if (rt == "LAND") {
                    ++tally->land;
                    res.skipped.push_back(form + " LAND: deleted landscape, left as it is");
                } else {
                    ++tally->other;
                }
                continue;
            }
            uint32_t h = stored >> 24;
            if (h >= SelfIndex()) {
                UdrSkip(tally, form, rt, "the plugin's own reference (no master version to restore)");
                continue;
            }
            if (doc.Find(stored)->size() != 1) {
                UdrSkip(tally, form, rt, "the FormID occurs more than once in this file");
                continue;
            }
            // The defining master must hold the form, else it is injected.
            Document* owner = MasterDocument(h);
            if (!owner) return Fail("master_missing", e.masters_[h] + " is not in the data folder or does not read");
            {
                std::vector<std::string> om = MastersOf(*owner);
                const auto* there = owner->Find(static_cast<uint32_t>(om.size()) << 24 | (stored & 0xFFFFFF));
                if (!there || there->empty()) {
                    UdrSkip(tally, form, rt, "injected: " + e.masters_[h] + " does not hold this form");
                    continue;
                }
            }
            // The latest version among the masters that is not deleted.
            Document* src = nullptr;
            std::vector<std::string> srcMasters;
            Path srcPath;
            bool unreadable = false;
            for (uint32_t m = SelfIndex(); m-- > h;) {
                Document* d = MasterDocument(m);
                if (!d) {
                    unreadable = true;
                    break;
                }
                std::vector<std::string> dm = MastersOf(*d);
                uint32_t theirs = TheirsOf(*d, dm, stored);
                if (theirs == UINT32_MAX) continue;
                const auto* f = d->Find(theirs);
                if (!f || f->empty()) continue;
                const Node* v = d->At((*f)[0]);
                if (!v || (v->flags() & kFlagDeleted)) continue;
                src = d;
                srcMasters = std::move(dm);
                srcPath = (*f)[0];
                break;
            }
            if (unreadable) return Fail("master_missing", "a master of " + doc.name() + " is not in the data folder or does not read");
            if (!src) {
                UdrSkip(tally, form, rt, "every master's version is deleted too");
                continue;
            }
            const Node& ver = *src->At(srcPath);
            std::string srcName = src->name();
            if (TypeOf(ver) != rt) {
                UdrSkip(tally, form, rt, srcName + " holds it as a " + TypeOf(ver));
                continue;
            }
            // The master's body with its FormIDs as this plugin stores them.
            std::string unnamed;
            ByteMap map = [&](uint32_t v) {
                if (v == 0) return v;
                uint32_t ours = OursFrom(*src, srcMasters, v);
                if (ours == UINT32_MAX) {
                    uint32_t vh = v >> 24;
                    if (unnamed.empty()) unnamed = vh < srcMasters.size() ? srcMasters[vh] : src->name();
                    return v;
                }
                return ours;
            };
            bool srcLocalized = (src->tes4()->flags() & 0x80) != 0;
            RemapStats stats;
            // (A placed reference has no COED; the rule is applied all the same, as on every copy path.)
            const CoedTypes coed = CoedOwnerTypesOfCopy(ver, *src, map);
            const CoedNameIf nameIf = ChangedBy(map);
            NodePtr remapped = RemapRecord(ver, rt, map, srcLocalized, nullptr, 0, &stats, &coed, &nameIf);
            WarnCoedUnknown(std::move(stats.coedUnknown));
            if (stats.undecodable) {
                UdrSkip(tally, form, rt, srcName + "'s version does not decode");
                continue;
            }
            if (!unnamed.empty()) {
                UdrSkip(tally, form, rt, srcName + "'s version points at " + unnamed + ", which is not a master of " + doc.name());
                continue;
            }
            const Node& body = remapped ? *remapped : ver;
            OwnedBody b;
            if (!LoadBody(body, &b)) return false;
            {
                // Text fields: the master's string IDs mean nothing here (and inline text would be read as an ID in a
                // localized plugin), so a reference with text is left for the user.
                auto traces = TraceSubs(rt, ver.formVersion(), srcLocalized, b.subs, cat);
                bool text = false;
                for (size_t i = 0; i < b.subs.size() && !text; ++i)
                    for (const TraceLeaf& l : traces[i].leaves)
                        if (l.pattern && PatternIsLeaf(*l.pattern) && LeafTypeName(*l.pattern) == "lstring") text = true;
                if (text && (srcLocalized || e.localized_)) {
                    UdrSkip(tally, form, rt, srcName + "'s version holds a text field (a map marker's name): not restored");
                    continue;
                }
            }
            // The base form must exist.
            size_t name = FindSub(b, "NAME");
            if (name == SIZE_MAX || b.subs[name].size != 4) {
                UdrSkip(tally, form, rt, srcName + "'s version has no base form (NAME)");
                continue;
            }
            uint32_t base = U32(b.subs[name].data);
            std::string baseType;
            int found = base ? FormTypeOf(base, &baseType) : 0;
            if (found < 0) return Fail("master_missing", "the base form " + FormKey(base) + " of " + form + " can't be looked up: a master does not read");
            if (found == 0) {
                UdrSkip(tally, form, rt, "its base form " + FormKey(base) + " does not exist");
                continue;
            }
            if (skyrim < 0) {
                UdrSkip(tally, form, rt, "Skyrim.esm is not a master, so the player can't be its enable parent");
                continue;
            }
            uint32_t flags = (node.flags() & ~(kFlagDeleted | kFlagCompressed)) | 0x800;
            bool persistent = (node.flags() & 0x400) != 0;
            size_t data = FindSub(b, "DATA");
            if (data == SIZE_MAX || b.subs[data].size < 12) {
                UdrSkip(tally, form, rt, srcName + "'s version has no position (DATA)");
                continue;
            }
            bool hadTel = false, hadEsp = false;
            for (size_t i = b.subs.size(); i-- > 0;) {
                if (SigIs(b.subs[i].sig, "XTEL")) hadTel = true;
                if (SigIs(b.subs[i].sig, "XESP")) hadEsp = true;
                if (SigIs(b.subs[i].sig, "XTEL") || SigIs(b.subs[i].sig, "XESP")) b.subs.erase(b.subs.begin() + static_cast<std::ptrdiff_t>(i));
            }
            if (!persistent) {
                data = FindSub(b, "DATA");
                Bytes d(b.subs[data].data, b.subs[data].data + b.subs[data].size);
                float z = -30000.0f;
                std::memcpy(d.data() + 8, &z, 4);
                b.Replace(data, std::move(d));
            }
            Bytes esp(8, 0);
            PutU32(esp.data(), static_cast<uint32_t>(skyrim) << 24 | 0x14);
            esp[4] = 1;  // opposite of the parent's state
            size_t at = 0;
            std::string why;
            if (!SlotByOrder(rt, b, MakeSig("XESP"), &at, &why)) return Fail("no_order", why);
            b.Insert(at, MakeSig("XESP"), std::move(esp));
            auto c = std::make_shared<Node>(node);
            c->span = nullptr;
            c->spanSize = 0;
            auto plain = std::make_shared<Bytes>();
            EmitBody(b.subs, plain.get());
            c->plain = plain;
            c->stored = nullptr;
            c->storedSize = 0;
            c->owned.reset();
            SetU32(c.get(), 8, flags);
            c->header[20] = ver.header[20];  // the restored body's form version
            c->header[21] = ver.header[21];
            PutRecord(path, c);
            if (!SyncOnam(rt, flags, stored, true)) return false;
            ++tally->undeleted;
            ++tally->byBase[baseType];
            std::string after = "initially disabled, enable parent player (opposite)";
            if (!persistent) after += ", z -30000";
            after += ", body from " + srcName;
            if (hadTel) after += ", XTEL removed";
            if (hadEsp) after += ", its enable parent replaced";
            Changed(form, "undelete-ref", rt, "deleted", after);
            if (hadTel) Warn(form + ": a door with a teleport (XTEL removed); the door it led to still points back at it");
        }
        return true;
    }

    void UdrCounts(const UdrTally& t) {
        res.counts["udr_undeleted"] += t.undeleted;
        res.counts["udr_skipped"] += t.skipped;
        res.counts["deleted_navm"] += t.navm;
        res.counts["deleted_land"] += t.land;
        res.counts["deleted_other"] += t.other;
        for (const auto& [k, v] : t.byBase) res.counts["udr_base_" + k] += v;
    }

    // --- clean-itm -------------------------------------------------------------

    // skqe's ITM detection over the plugin as it is now: written to a temporary folder under its own name (the
    // detection knows the plugin's own records by its file name), the masters read from `dataDir`.
    bool DetectItms(const std::wstring& dataDir, ItmResult* out) {
        Bytes bytes;
        std::string err;
        if (!doc.Serialize(&bytes, {}, &err)) return Fail("internal", "cannot write the plugin for the ITM detection: " + err);
        const std::wstring tmp = skqe::platform::TempDir();
        if (tmp.empty()) return Fail("internal", "no temporary folder");
        static std::atomic<unsigned> counter{0};
        std::wstring dir = tmp + L"skqeedit_itm_" + std::to_wstring(skqe::platform::ProcessId()) + L"_" + std::to_wstring(skqe::platform::TickMs()) +
                           L"_" + std::to_wstring(counter++);
        if (!skqe::platform::MakeDir(std::filesystem::path(dir))) return Fail("internal", "cannot make a temporary folder for the ITM detection");
        std::wstring file = dir + L"\\" + WidenUtf8(doc.name());
        bool written = false;
        {
            std::ofstream o(skqe::platform::FsPath(file), std::ios::binary);
            o.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
            written = static_cast<bool>(o);
        }
        if (written) {
            SetItmMastersFolder(dataDir);
            *out = FindItms(file, cat);
            SetItmMastersFolder(L"");
        }
        skqe::platform::RemoveFile(std::filesystem::path(file));
        skqe::platform::RemoveDir(std::filesystem::path(dir));
        if (!written) return Fail("internal", "cannot write the plugin for the ITM detection");
        if (!out->ok) return Fail("itm_failed", "the ITM detection failed: " + out->error);
        if (!out->missingMasters.empty()) {
            std::string list;
            for (const auto& m : out->missingMasters) list += (list.empty() ? "" : ", ") + m;
            return Fail("master_missing", "the ITM detection needs every master of " + doc.name() + " in the data folder; missing: " + list + ". Nothing was done");
        }
        return true;
    }

    // Removes the record at `path` (and its child group when no record is left in it), prunes the groups left
    // empty, and keeps INCC and ONAM. False with *why when it would take a record with it.
    bool RemoveCleaned(const Path& path, std::string* why) {
        std::vector<const Node*> chain;
        const Node* np = doc.At(path, &chain);
        NodePtr keepAlive = doc.rootPtr();
        if (!np || np->isGroup) {
            *why = "not found";
            return true;
        }
        const Node& node = *np;
        std::string rt = TypeOf(node);
        uint32_t stored = node.formId(), flags = node.flags();
        const Node& parent = *chain[chain.size() - 2];
        size_t idx = path.back();
        bool hasKids = idx + 1 < parent.children.size() && parent.children[idx + 1]->isGroup &&
                       parent.children[idx + 1]->groupLabel() == stored &&
                       (parent.children[idx + 1]->groupType() == 1 || parent.children[idx + 1]->groupType() == 6 ||
                        parent.children[idx + 1]->groupType() == 7);
        if (hasKids && RecordsBelow(*parent.children[idx + 1])) {
            *why = "its child group still holds records";
            return true;
        }
        bool interior = rt == "CELL" && ParentGroupType(chain) == 3;
        Path up(path.begin(), path.end() - 1);
        if (hasKids) {
            Path kids = up;
            kids.push_back(static_cast<uint32_t>(idx + 1));
            doc.SetRoot(doc.Replaced(kids, nullptr));
        }
        doc.SetRoot(doc.Replaced(path, nullptr));
        PruneEmpty(up);
        if (interior) BumpIncc(-1);
        return SyncOnam(rt, flags, stored, false);
    }

    bool CleanItms(const std::wstring& dataDir) {
        uint64_t removed = 0, kept = 0, detections = 0, infos = 0;
        std::set<uint32_t> reported;  // listed as kept already
        for (int passes = 0; passes < 3; ++passes) {
            ItmResult r;
            if (!DetectItms(dataDir, &r)) return false;
            ++detections;
            if (passes == 0) res.counts["itm_overrides_examined"] += r.overrides;
            if (r.itms.empty()) break;
            // Children before parents: the detection lists in file order, where a parent comes before its children.
            std::map<uint32_t, int> times;
            for (const auto& i : r.itms) ++times[i.formId];
            size_t before = removed;
            for (size_t k = r.itms.size(); k-- > 0;) {
                const ItmRecord& i = r.itms[k];
                std::string form = FormKey(i.formId);
                const auto* paths = doc.Find(i.formId);
                if (times[i.formId] > 1 || !paths || paths->size() != 1) {
                    if (reported.insert(i.formId).second) {
                        ++kept;
                        res.skipped.push_back(form + " " + i.type + (paths ? ": ITM, but the FormID occurs more than once in this file: not removed"
                                                                           : ": ITM, but not found in this file: not removed"));
                    }
                    times[i.formId] = 2;  // once is enough
                    continue;
                }
                std::string why;
                Path at = (*paths)[0];  // the index goes with the first edit
                if (!RemoveCleaned(at, &why)) return false;
                if (!why.empty()) {
                    if (reported.insert(i.formId).second) {
                        ++kept;
                        res.skipped.push_back(form + " " + i.type + ": ITM, not removed: " + why);
                    }
                    continue;
                }
                ++removed;
                infos += i.type == "INFO";
                Changed(form, "remove-itm", i.type);
            }
            if (removed == before) break;  // nothing more can go
        }
        res.counts["itm_removed"] += removed;
        res.counts["itm_kept"] += kept;
        res.counts["itm_detections"] += detections;
        if (infos) Warn(std::to_string(infos) + " INFO removed: their topics' INFO count (TIFC) is left as it was");
        // Nothing removed: nothing else is rewritten either (a wrong HEDR count stays as found).
        if (removed && !RefreshHedr()) return false;
        return true;
    }

    // The data folder an op names is the masters' folder for this op only.
    struct DataDirScope {
        std::wstring& slot;
        std::wstring saved;
        DataDirScope(std::wstring& s, const std::wstring& now) : slot(s), saved(s) { slot = now; }
        ~DataDirScope() { slot = saved; }
    };

    bool OpClean(const Value& op, bool udr, bool itm) {
        const char* name = udr && itm ? "clean" : udr ? "undelete-refs" : "clean-itm";
        std::wstring dir;
        if (!CleanDataDir(op, name, &dir)) return false;
        DataDirScope scope(e.dataDir_, dir);
        if (!CleanMastersPresent(name)) return false;
        auto header = CleanHeaderFacts();
        if (udr) {
            UdrTally t;
            if (!UndeleteRefs(&t)) return false;
            UdrCounts(t);
        }
        if (itm && !CleanItms(dir)) return false;
        ReportHeaderFacts(header);
        return true;
    }
