    // --- scripts (VMAD) -----------------------------------------------------------------
    // Included inside Editor::Impl (ops.cpp). Every op reads the VMAD into a structure that writes back to the same
    // bytes (refused when it doesn't: vmad_opaque), changes what it was asked to, and checks the catalog still reads it.
    // Nothing is ever sorted: new scripts, properties, elements and fragments go where the op says, else last.

    struct VmadEdit {
        std::string formText;
        Path path;
        uint32_t stored = 0;
        std::string rt;
        const Node* node = nullptr;
        OwnedBody b;
        size_t at = SIZE_MAX;  // the VMAD subrecord; SIZE_MAX: none yet
        vmad::Vmad v;
        Bytes before;
    };

    bool LoadVmad(const Value& op, VmadEdit* x, bool create) {
        x->formText = StrOr(op, "form", "");
        if (!FindUnique(x->formText, op, &x->path, &x->stored)) return false;
        x->node = doc.At(x->path);
        x->rt = TypeOf(*x->node);
        if (!cat.Find(x->rt, "VMAD")) return Fail("bad_op", x->rt + " has no scripts (VMAD)");
        if (!LoadBody(*x->node, &x->b)) return false;
        for (size_t i = 0; i < x->b.subs.size(); ++i) {
            if (!SigIs(x->b.subs[i].sig, "VMAD")) continue;
            if (x->at != SIZE_MAX) return Fail("ambiguous_field", x->formText + " has several VMAD subrecords");
            x->at = i;
        }
        if (x->at == SIZE_MAX) {
            if (!create) return Fail("not_found", x->formText + " has no VMAD (vmad-add-script makes one)");
            x->v.rt = x->rt;
            return true;  // version 5, object format 2, as the Creation Kit writes a new one
        }
        const SubView& s = x->b.subs[x->at];
        x->before.assign(s.data, s.data + s.size);
        std::string why;
        if (!vmad::Parse(x->rt, s.data, s.size, &x->v, &why)) return Fail("vmad_opaque", x->formText + " VMAD: " + why + "; use raw");
        if (vmad::Write(x->v) != x->before) return Fail("vmad_opaque", x->formText + " VMAD: does not write back to the same bytes; use raw");
        if (x->v.version != 4 && x->v.version != 5) {
            return Fail("vmad_version", x->formText + " VMAD version " + std::to_string(x->v.version) + ": only versions 4 and 5 are edited");
        }
        if (x->v.format != 1 && x->v.format != 2) {
            return Fail("vmad_format", x->formText + " VMAD object format " + std::to_string(x->v.format) + ": only 1 and 2 are edited");
        }
        return true;
    }

    bool SaveVmad(VmadEdit& x, const char* what, const std::string& field, bool force) {
        Bytes bytes = vmad::Write(x.v);
        if (bytes.size() > 0xFFFFFFFFull) return Fail("bad_value", "VMAD too large");
        std::vector<SubView> oldSubs = x.b.subs;
        if (x.at == SIZE_MAX) {
            size_t at = 0;
            Value place = Value::Map();
            if (!PlaceNew(x.rt, x.b, MakeSig("VMAD"), place, &at)) return false;
            x.b.Insert(at, MakeSig("VMAD"), bytes);
            x.at = at;
            if (!CheckNeighbours(x.rt, *x.node, oldSubs, x.b, force)) return false;
        } else {
            x.b.Replace(x.at, bytes);
        }
        auto tr = TraceSubs(x.rt, x.node->formVersion(), e.localized_, x.b.subs, cat);
        if (!tr[x.at].decoded) return Fail("readback", x.formText + " VMAD: the catalog no longer reads it (" + tr[x.at].failure + ")");
        PutRecord(x.path, WithBody(*x.node, x.b));
        Changed(x.formText, what, field, x.before.empty() ? "" : JsonText(HexOf(x.before.data(), x.before.size())),
                JsonText(HexOf(bytes.data(), bytes.size())));
        return true;
    }

    // A script or property name: letters, digits and _ (a Papyrus identifier), unique in its list (case does not
    // count, as in Papyrus). force accepts any text with a Windows-1252 code but never an empty one.
    bool VmadName(const Value* v, const std::string& what, bool force, const std::vector<std::string>& others, std::string* out) {
        if (!v || !v->IsString()) return Fail("bad_op", what + ": a name (text)");
        const std::string& s = v->AsString();
        if (s.empty()) return Fail("bad_value", what + ": empty");
        bool ident = std::all_of(s.begin(), s.end(), [](char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; }) &&
                     static_cast<unsigned char>(s[0]) < 0x80;
        if (!ident) {
            if (!force) return Fail("bad_value", what + ": " + s + " is not a Papyrus name (letters, digits, _); force to write it");
            Warn(what + ": " + s + " is not a Papyrus name (force)");
        }
        if (!ToCp1252(s, what, out)) return false;
        if (out->size() > 0xFFFF) return Fail("bad_value", what + ": longer than 65,535 bytes");
        for (const auto& o : others) {
            if (Lower(TextToUtf8(reinterpret_cast<const uint8_t*>(o.data()), o.size())) != Lower(TextToUtf8(reinterpret_cast<const uint8_t*>(out->data()), out->size()))) continue;
            if (!force) return Fail("duplicate_name", what + ": " + s + " is already in this list; force to write a second one");
            Warn(what + ": a second " + s + " in this list (force)");
        }
        return true;
    }

    // An index from a name (exact, else the one case-insensitive match) or a number.
    template <class T, class NameOf>
    bool PickByName(const std::vector<T>& list, const Value* key, const std::string& what, NameOf nameOf, size_t* out) {
        if (!key) return Fail("bad_op", "give " + what);
        int64_t n;
        if (!key->IsString()) {
            if (!OpInt(*key, &n) || n < 0 || static_cast<size_t>(n) >= list.size()) {
                return Fail("not_found", what + " " + JsonOf(*key) + ": " + std::to_string(list.size()) + " here");
            }
            *out = static_cast<size_t>(n);
            return true;
        }
        std::vector<size_t> exact, loose;
        for (size_t i = 0; i < list.size(); ++i) {
            if (nameOf(list[i]) == key->AsString()) exact.push_back(i);
            if (Lower(nameOf(list[i])) == Lower(key->AsString())) loose.push_back(i);
        }
        const auto& hit = exact.empty() ? loose : exact;
        if (hit.empty()) return Fail("not_found", "no " + what + " named " + key->AsString());
        if (hit.size() > 1) return Fail("ambiguous_field", key->AsString() + ": " + std::to_string(hit.size()) + " of that name; give its index");
        *out = hit[0];
        return true;
    }

    // Where "to" / "at" puts an item in a list of n: an index, "up" / "down" (moves), absent: last.
    static bool IndexIn(const Value* v, size_t n, size_t from, bool move, size_t* out) {
        if (!v) {
            *out = move ? SIZE_MAX : n;
            return !move;
        }
        if (move && v->IsString() && (v->AsString() == "up" || v->AsString() == "down")) {
            bool up = v->AsString() == "up";
            if (up ? from == 0 : from + 1 >= n) return false;
            *out = up ? from - 1 : from + 1;
            return true;
        }
        int64_t i;
        if (!OpInt(*v, &i) || i < 0 || static_cast<size_t>(i) > (move ? n - 1 : n)) return false;
        *out = static_cast<size_t>(i);
        return true;
    }

    template <class T>
    static void MoveItem(std::vector<T>& list, size_t from, size_t to) {
        T item = std::move(list[from]);
        list.erase(list.begin() + static_cast<std::ptrdiff_t>(from));
        list.insert(list.begin() + static_cast<std::ptrdiff_t>(to), std::move(item));
    }

    // The script list an op works on: the VMAD's, or with "alias": the QUST alias entry of that alias ID.
    bool ScriptsOf(VmadEdit& x, const Value& op, std::vector<vmad::Script>** list, uint16_t* version, uint16_t* format, std::string* where) {
        const Value* a = op.Find("alias");
        if (!a) {
            *list = &x.v.scripts;
            *version = x.v.version;
            *format = x.v.format;
            *where = "VMAD";
            return true;
        }
        if (x.rt != "QUST") return Fail("bad_op", "alias: only a QUST's VMAD has alias entries");
        vmad::Alias* hit;
        if (!AliasEntry(x, *a, &hit)) return false;
        if (hit->version < 2) return Fail("vmad_version", "alias entry version " + std::to_string(hit->version) + " holds no scripts");
        if (hit->version != 4 && hit->version != 5) return Fail("vmad_version", "alias entry version " + std::to_string(hit->version) + ": only 4 and 5 are edited");
        if (hit->format != 1 && hit->format != 2) return Fail("vmad_format", "alias entry object format " + std::to_string(hit->format) + ": only 1 and 2");
        *list = &hit->scripts;
        *version = hit->version;
        *format = hit->format;
        *where = "VMAD alias " + JsonOf(*a);
        return true;
    }

    bool AliasEntry(VmadEdit& x, const Value& a, vmad::Alias** out) {
        int64_t id;
        if (!OpInt(a, &id) || a.kind() == Value::Kind::Float || id < 0 || id > 0xFFFE) return Fail("bad_op", "alias: an alias ID, 0 to 65534");
        if (!x.v.frag.present || x.v.frag.unknown < 2) return Fail("not_found", x.formText + " VMAD has no alias entries");
        std::vector<vmad::Alias*> hits;
        for (auto& al : x.v.frag.aliases) {
            uint32_t f;
            uint16_t ai, un;
            if (vmad::ObjectOf(al.object, x.v.format, &f, &ai, &un) && ai == id) hits.push_back(&al);
        }
        if (hits.empty()) return Fail("not_found", x.formText + " VMAD has no entry for alias " + std::to_string(id));
        if (hits.size() > 1) return Fail("ambiguous_field", x.formText + " VMAD has " + std::to_string(hits.size()) + " entries for alias " + std::to_string(id));
        *out = hits[0];
        return true;
    }

    // The alias IDs a QUST record defines (ALID after ALST / ALLS).
    static std::set<uint32_t> AliasIdsOf(const OwnedBody& b) {
        std::set<uint32_t> ids;
        for (size_t i = 0; i < b.subs.size(); ++i)
            if ((SigIs(b.subs[i].sig, "ALST") || SigIs(b.subs[i].sig, "ALLS")) && b.subs[i].size >= 4) ids.insert(U32(b.subs[i].data));
        return ids;
    }

    // A quest's alias IDs, from this plugin's record or the master's file. False: the quest can't be read.
    bool QuestAliasIds(uint32_t quest, std::set<uint32_t>* ids) {
        const Node* n = nullptr;
        if (const auto* found = doc.Find(quest); found && !found->empty()) n = doc.At((*found)[0]);
        Document* d = nullptr;
        if (!n && (quest >> 24) < SelfIndex()) {
            d = MasterDocument(quest >> 24);
            if (d) {
                std::vector<std::string> masters = MastersOf(*d);
                uint32_t local = static_cast<uint32_t>(masters.size()) << 24 | (quest & 0xFFFFFF);
                if (const auto* f2 = d->Find(local); f2 && !f2->empty()) n = d->At((*f2)[0]);
            }
        }
        if (!n || TypeOf(*n) != "QUST") return false;
        OwnedBody qb;
        const uint8_t* body;
        size_t size;
        Bytes scratch;
        if (!Document::PlainBody(*n, &scratch, &body, &size)) return false;
        qb.storage.assign(body, body + size);
        ParsedBody parsed = ParseBody(qb.storage.data(), qb.storage.size());
        if (parsed.issue != BodyIssue::None) return false;
        qb.subs = std::move(parsed.subs);
        *ids = AliasIdsOf(qb);
        return true;
    }

    // One value's bytes for a property element of type t: Object "Owner.esm:XXXXXX" ("" NULL) or
    // {"form":..,"alias":n}; String text; Int32 a whole number; Float a number or "raw:XXXXXXXX" (the bits); Bool
    // true / false.
    bool VmadValue(uint8_t t, const Value& v, uint16_t format, bool force, const std::string& name, Bytes* out) {
        switch (t) {
            case vmad::kObject: {
                const Value* form = &v;
                uint16_t alias = 0xFFFF;
                if (v.kind() == Value::Kind::Map) {
                    form = v.Find("form");
                    if (!form) return Fail("bad_value", name + ": an Object needs form");
                    if (const Value* a = v.Find("alias")) {
                        int64_t id;
                        if (a->IsString() && Lower(a->AsString()) == "none") {
                            id = 0xFFFF;
                        } else if (!OpInt(*a, &id) || a->kind() == Value::Kind::Float || id < 0 || id > 0xFFFE) {
                            return Fail("bad_value", name + ".alias: 0 to 65534, or \"None\"");
                        }
                        alias = static_cast<uint16_t>(id);
                    }
                }
                uint32_t id = 0;
                if (form->IsString()) {
                    if (!form->AsString().empty() && !ResolveForm(form->AsString(), &id)) return false;
                } else {
                    return Fail("bad_value", name + ": an Object is Owner.esm:XXXXXX (or \"\" for NULL)");
                }
                if (id) {
                    if (!CheckReference(id)) return false;
                    if (!CheckFormExists(id, alias != 0xFFFF ? &kQuestOnly() : nullptr, name, form->AsString())) return false;
                    if (alias != 0xFFFF) {
                        std::set<uint32_t> ids;
                        if (!QuestAliasIds(id, &ids)) {
                            Warn(name + ": not checked that " + form->AsString() + " has alias " + std::to_string(alias) + " (the quest can't be read; give --data)");
                        } else if (!ids.count(alias)) {
                            if (!force) return Fail("not_found", name + ": " + form->AsString() + " has no alias " + std::to_string(alias) + "; force");
                            Warn(name + ": " + form->AsString() + " has no alias " + std::to_string(alias) + " (force)");
                        }
                    }
                } else if (alias != 0xFFFF) {
                    return Fail("bad_value", name + ": an alias needs its quest");
                }
                *out = vmad::ObjectBytes(id, alias, 0, format);
                return true;
            }
            case vmad::kString: {
                if (!v.IsString()) return Fail("bad_value", name + ": text");
                std::string s;
                if (!ToUtf8Text(v.AsString(), name, &s)) return false;
                if (s.size() > 0xFFFF) return Fail("bad_value", name + ": longer than 65,535 bytes (its length prefix is 16 bits)");
                *out = vmad::Str16(s);
                return true;
            }
            case vmad::kInt32: {
                int64_t n;
                if (v.kind() != Value::Kind::Int || !v.ToInt(&n)) return Fail("bad_value", name + ": a whole number");
                if (n < INT32_MIN || n > INT32_MAX) return Fail("bad_value", name + ": " + std::to_string(n) + " is not an Int32");
                out->assign(4, 0);
                PutU32(out->data(), static_cast<uint32_t>(static_cast<int32_t>(n)));
                return true;
            }
            case vmad::kFloat: {
                uint32_t bits;
                if (v.IsString() && v.AsString().rfind("raw:", 0) == 0 && v.AsString().size() == 12) {
                    char* end = nullptr;
                    bits = static_cast<uint32_t>(strtoul(v.AsString().c_str() + 4, &end, 16));
                    if (*end || !isxdigit(static_cast<unsigned char>(v.AsString()[4]))) return Fail("bad_value", name + ": raw:XXXXXXXX, eight hex digits");
                } else if (IsNum(v)) {
                    float f = static_cast<float>(Num(v));
                    if (std::isinf(f) && !std::isinf(Num(v))) return Fail("bad_value", name + ": too large for a float");
                    std::memcpy(&bits, &f, 4);
                } else {
                    return Fail("bad_value", name + ": a number (or raw:XXXXXXXX)");
                }
                out->assign(4, 0);
                PutU32(out->data(), bits);
                return true;
            }
            case vmad::kBool:
                if (v.kind() != Value::Kind::Bool) return Fail("bad_value", name + ": true or false");
                *out = Bytes{static_cast<uint8_t>(v.AsBool() ? 1 : 0)};
                return true;
        }
        return Fail("bad_value", name + ": no such type");
    }
    static const std::vector<std::string>& kQuestOnly() {
        static const std::vector<std::string> k = {"QUST"};
        return k;
    }

    // A whole property value: one element, or a list for an array.
    bool VmadPropertyValue(vmad::Property* p, const Value& v, uint16_t format, bool force, const std::string& name) {
        std::vector<Bytes> items;
        if (vmad::IsArray(p->type)) {
            if (v.kind() != Value::Kind::List) return Fail("bad_value", name + ": an array's value is a list");
            for (size_t i = 0; i < v.Items().size(); ++i) {
                Bytes b;
                if (!VmadValue(vmad::ElementType(p->type), v.Items()[i], format, force, name + "[" + std::to_string(i) + "]", &b)) return false;
                items.push_back(std::move(b));
            }
        } else {
            Bytes b;
            if (!VmadValue(p->type, v, format, force, name, &b)) return false;
            items.push_back(std::move(b));
        }
        // A string that reads as the text it already holds keeps its stored bytes (Windows-1252 or UTF-8).
        const uint8_t et = vmad::IsArray(p->type) ? vmad::ElementType(p->type) : p->type;
        if (et == vmad::kString) {
            auto text = [](const Bytes& b, std::string* t) {
                if (b.size() < 2 || static_cast<size_t>(b[0] | b[1] << 8) != b.size() - 2) return false;
                *t = TextToUtf8(b.data() + 2, b.size() - 2);
                return true;
            };
            for (size_t i = 0; i < items.size() && i < p->items.size(); ++i) {
                std::string oldText, newText;
                if (text(p->items[i], &oldText) && text(items[i], &newText) && oldText == newText) items[i] = p->items[i];
            }
        }
        p->items = std::move(items);
        p->hasValue = true;
        return true;
    }

    static bool ParseStatus(const Value* v, uint8_t* out) {
        if (!v) return false;
        if (v->IsString()) {  // the earlier names "Edited" and "Removed" are still taken
            const std::string s = Lower(v->AsString());
            if (s == "edited locally" || s == "edited") *out = 1;
            else if (s == "inherited and cleared locally" || s == "removed") *out = 3;
            else return false;
            return true;
        }
        int64_t n;
        if (!OpInt(*v, &n) || (n != 1 && n != 3)) return false;
        *out = static_cast<uint8_t>(n);
        return true;
    }

    static bool ParseScriptFlags(const Value* v, uint8_t* out) {
        static const char* const kNames[] = {"added locally", "inherited and edited locally", "inherited from parent",
                                             "inherited and deleted locally"};
        static const char* const kOld[] = {"local", "inherited", "removed", "inherited and removed"};  // still taken
        if (v->IsString()) {
            for (uint8_t i = 0; i < 4; ++i)
                if (Lower(v->AsString()) == kNames[i] || Lower(v->AsString()) == kOld[i]) {
                    *out = i;
                    return true;
                }
            return false;
        }
        int64_t n;
        if (!OpInt(*v, &n) || n < 0 || n > 3) return false;
        *out = static_cast<uint8_t>(n);
        return true;
    }

    bool PickScript(std::vector<vmad::Script>& list, const Value& op, size_t* out) {
        return PickByName(list, op.Find("script"), "script", [](const vmad::Script& s) { return s.name; }, out);
    }
    bool PickProperty(vmad::Script& s, const Value& op, size_t* out) {
        return PickByName(s.props, op.Find("property"), "property", [](const vmad::Property& p) { return p.name; }, out);
    }

    // Counts a record's stages (INDX stage numbers with their QSDT log entries), perk entries (PRKE) and scene
    // phases (HNAM pairs), for the fragment checks.
    static std::map<uint32_t, uint32_t> StagesOf(const OwnedBody& b) {
        std::map<uint32_t, uint32_t> logs;
        bool in = false;
        uint32_t cur = 0;
        for (const SubView& s : b.subs) {
            if (SigIs(s.sig, "INDX") && s.size >= 2) {
                cur = static_cast<uint32_t>(s.data[0] | s.data[1] << 8);
                logs[cur] += 0;
                in = true;
            } else if (SigIs(s.sig, "QSDT") && in) {
                ++logs[cur];
            } else if (SigIs(s.sig, "QOBJ") || SigIs(s.sig, "ANAM")) {
                in = false;
            }
        }
        return logs;
    }
    static size_t CountSig(const OwnedBody& b, const char* sig) {
        size_t n = 0;
        for (const SubView& s : b.subs) n += SigIs(s.sig, sig);
        return n;
    }

    // vmad-add-fragment / vmad-remove-fragment, by record type.
    bool VmadFragment(VmadEdit& x, const Value& op, bool add, bool force, std::string* field) {
        vmad::Fragments& f = x.v.frag;
        const std::string& rt = x.rt;
        if (!vmad::HasFragmentLayout(rt)) return Fail("bad_op", rt + " has no script fragments (INFO, PACK, PERK, QUST and SCEN do)");
        if (add && !f.present) {
            if (x.v.version < 3) return Fail("vmad_version", "VMAD version " + std::to_string(x.v.version) + " has no fragment section");
            f = vmad::Fragments();
            f.present = true;  // first byte 2, as every one in Bethesda's records
        }
        if (!add && !f.present) return Fail("not_found", x.formText + " VMAD has no fragment section");
        std::string fragment, script;
        if (add) {
            if (!VmadName(op.Find("fragment"), "fragment", force, {}, &fragment)) return false;
            if (const Value* file = op.Find("file")) {
                std::string fn;
                if (!VmadName(file, "file", force, {}, &fn)) return false;
                if (!f.file.empty() && fn != f.file) {
                    return Fail("bad_op", "the fragments' file is " + f.file + ": change it with set (every entry names it)");
                }
                f.file = fn;
            }
            if (f.file.empty()) return Fail("needs_value", "the fragment section has no file name: give file");
            script = f.file;  // every entry of Bethesda's records names the section's file
            if (const Value* s = op.Find("script")) {
                if (!VmadName(s, "script", force, {}, &script)) return false;
                if (script != f.file) Warn("script " + script + " differs from the fragments' file " + f.file + " (no Bethesda record has that)");
            }
        }
        if (rt == "INFO" || rt == "PACK" || rt == "SCEN") {
            const Value* ev = op.Find("event");
            if (rt == "SCEN" && op.Find("phase")) {
                int64_t phase;
                if (!op.Find("phase")->ToInt(&phase) || phase < 0 || phase > 0xFFFFFFFFLL) return Fail("bad_op", "phase: an index");
                uint8_t kind;
                std::string evn = ev && ev->IsString() ? Lower(ev->AsString()) : "";
                if (evn == "onstart") kind = 1;
                else if (evn == "oncompletion") kind = 2;
                else if (evn == "action") kind = 0;
                else return Fail("bad_op", "event: OnStart, OnCompletion (a phase) or Action");
                auto same = [&](const vmad::PhaseEntry& p) { return p.kind == kind && p.index == static_cast<uint32_t>(phase); };
                auto it = std::find_if(f.phases.begin(), f.phases.end(), same);
                *field = "phase " + std::to_string(phase) + " " + ev->AsString();
                if (!add) {
                    if (it == f.phases.end()) return Fail("not_found", "no " + *field + " fragment");
                    f.phases.erase(it);
                    return true;
                }
                if (it != f.phases.end()) return Fail("duplicate", "a " + *field + " fragment is there already");
                if (kind != 0) {
                    size_t phases = CountSig(x.b, "HNAM") / 2;
                    if (static_cast<size_t>(phase) >= phases) {
                        if (!force) return Fail("not_found", "phase " + std::to_string(phase) + ": the scene has " + std::to_string(phases) + "; force");
                        Warn("phase " + std::to_string(phase) + ": the scene has " + std::to_string(phases) + " (force)");
                    }
                } else {
                    Warn("action " + std::to_string(phase) + ": not checked against the scene's actions");
                }
                vmad::PhaseEntry p;
                p.kind = kind;
                p.index = static_cast<uint32_t>(phase);
                p.script = script;
                p.fragment = fragment;
                f.phases.push_back(p);
                return true;
            }
            uint8_t bit = 0;
            std::string evn = ev && ev->IsString() ? Lower(ev->AsString()) : "";
            if (evn == "onbegin") bit = 1;
            else if (evn == "onend") bit = 2;
            else if (evn == "onchange" && rt == "PACK") bit = 4;
            else return Fail("bad_op", std::string("event: OnBegin or OnEnd") + (rt == "PACK" ? " or OnChange" : "") + (rt == "SCEN" ? " (or phase with OnStart / OnCompletion)" : ""));
            *field = ev->AsString();
            size_t rank = 0;
            for (uint8_t k = 1; k < bit; k <<= 1) rank += (f.flags & k) != 0;
            if (f.flags & ~0x07) return Fail("bad_value", "the fragment flags hold bits past OnChange; use raw");
            if (!add) {
                if (!(f.flags & bit)) return Fail("not_found", "no " + *field + " fragment");
                f.flags = static_cast<uint8_t>(f.flags & ~bit);
                f.entries.erase(f.entries.begin() + static_cast<std::ptrdiff_t>(rank));
                return true;
            }
            if (f.flags & bit) return Fail("duplicate", "an " + *field + " fragment is there already");
            f.flags = static_cast<uint8_t>(f.flags | bit);
            vmad::Entry en;
            en.script = script;
            en.fragment = fragment;
            f.entries.insert(f.entries.begin() + static_cast<std::ptrdiff_t>(rank), en);
            return true;
        }
        if (rt == "PERK") {
            int64_t index;
            // A perk fragment is named by an entry's EPF3.fragment_index, not by the entry's place (25 of 25
            // fragments of the Bethesda perks; only 13 of them at the entry's place).
            if (!op.Find("index") || !op.Find("index")->ToInt(&index) || index < 0 || index > 0xFFFF) {
                return Fail("bad_op", "index: the fragment index an entry's EPF3 names (0 to 65535)");
            }
            auto it = std::find_if(f.perk.begin(), f.perk.end(), [&](const vmad::PerkEntry& p) { return p.index == static_cast<uint32_t>(index); });
            *field = "perk fragment " + std::to_string(index);
            std::vector<uint32_t> epf3;
            for (const SubView& s : x.b.subs)
                if (SigIs(s.sig, "EPF3") && s.size >= 4) epf3.push_back(static_cast<uint32_t>(s.data[2] | s.data[3] << 8));
            bool named = std::find(epf3.begin(), epf3.end(), static_cast<uint32_t>(index)) != epf3.end();
            if (!add) {
                if (it == f.perk.end()) return Fail("not_found", "no " + *field);
                f.perk.erase(it);
                if (named) Warn(*field + ": an entry's EPF3 still names it (left as it is)");
                return true;
            }
            if (it != f.perk.end()) return Fail("duplicate", "a " + *field + " is there already");
            if (!named) {
                std::string have;
                for (uint32_t k : epf3) have += (have.empty() ? "" : " ") + std::to_string(k);
                std::string why = *field + ": no entry's EPF3 names fragment " + std::to_string(index) + " (EPF3 indexes: " + (have.empty() ? "none" : have) + ")";
                if (!force) return Fail("not_found", why + "; force");
                Warn(why + " (force)");
            }
            if (f.perk.size() >= 0xFFFF) return Fail("count_overflow", "65,535 perk fragments");
            vmad::PerkEntry p;
            p.index = static_cast<uint32_t>(index);
            p.script = script;
            p.fragment = fragment;
            f.perk.push_back(p);
            return true;
        }
        // QUST
        int64_t stage, log = 0;
        if (!op.Find("stage") || !op.Find("stage")->ToInt(&stage) || stage < 0 || stage > 0xFFFF) return Fail("bad_op", "stage: 0 to 65535");
        if (const Value* l = op.Find("log"); l && (!l->ToInt(&log) || log < 0 || log > 0xFFFFFFFFLL)) return Fail("bad_op", "log: the log entry's index");
        auto it = std::find_if(f.quest.begin(), f.quest.end(), [&](const vmad::QuestEntry& q) {
            return (q.stageWord & 0xFFFF) == static_cast<uint32_t>(stage) && q.log == static_cast<uint32_t>(log);
        });
        *field = "stage " + std::to_string(stage) + " log " + std::to_string(log);
        if (!add) {
            if (it == f.quest.end()) return Fail("not_found", "no fragment for " + *field);
            f.quest.erase(it);
            return true;
        }
        if (it != f.quest.end()) return Fail("duplicate", "a fragment for " + *field + " is there already");
        auto stages = StagesOf(x.b);
        auto st = stages.find(static_cast<uint32_t>(stage));
        if (st == stages.end() || static_cast<uint32_t>(log) >= st->second) {
            std::string why = st == stages.end() ? "the quest has no stage " + std::to_string(stage)
                                                 : "stage " + std::to_string(stage) + " has " + std::to_string(st->second) + " log entries";
            if (!force) return Fail("not_found", why + "; force");
            Warn(why + " (force)");
        }
        if (f.quest.size() >= 0xFFFF) return Fail("count_overflow", "65,535 stage fragments");
        vmad::QuestEntry q;
        q.stageWord = static_cast<uint32_t>(stage);
        q.log = static_cast<uint32_t>(log);
        q.script = script;
        q.fragment = fragment;
        f.quest.push_back(q);
        return true;
    }

    bool OpVmad(const std::string& name, const Value& op) {
        bool force = BoolOr(op, "force", false);
        VmadEdit x;
        const bool create = name == "vmad-add-script" || name == "vmad-add-fragment" || name == "vmad-add-alias";
        if (!LoadVmad(op, &x, create)) return false;
        std::string field;
        if (name == "vmad-add-fragment" || name == "vmad-remove-fragment") {
            bool add = name == "vmad-add-fragment";
            if (!VmadFragment(x, op, add, force, &field)) return false;
            const vmad::Fragments& f = x.v.frag;
            bool empty = f.entries.empty() && f.perk.empty() && f.quest.empty() && f.phases.empty() && f.aliases.empty();
            if (!add && empty) {
                if (BoolOr(op, "dropEmpty", false)) {
                    x.v.frag = vmad::Fragments();
                } else {
                    Warn("the fragment section is empty now and kept (Bethesda's records hold none empty: dropEmpty removes it)");
                }
            }
            return SaveVmad(x, name.c_str(), "VMAD fragment " + field, force);
        }
        if (name == "vmad-set-object-format") {
            // The byte order of every Object value (1: FormID first, 2: FormID last): the VMAD's own (its scripts'
            // values and its alias entries' objects), or with alias, that alias entry's own (its scripts' values).
            int64_t want;
            const Value* fv = op.Find("format");
            if (!fv || !fv->ToInt(&want) || (want != 1 && want != 2)) return Fail("bad_op", "format: 1 (FormID first) or 2 (FormID last)");
            const uint16_t to = static_cast<uint16_t>(want);
            auto convert = [&](std::vector<vmad::Script>& list, uint16_t from) {
                for (auto& s : list)
                    for (auto& p : s.props) {
                        if (!p.hasValue || vmad::ElementType(p.type) != vmad::kObject) continue;
                        for (Bytes& item : p.items) {
                            uint32_t f;
                            uint16_t al, un;
                            if (!vmad::ObjectOf(item, from, &f, &al, &un)) {
                                return Fail("bad_value", s.name + "." + p.name + ": an Object value that is not 8 bytes");
                            }
                            item = vmad::ObjectBytes(f, al, un, to);
                        }
                    }
                return true;
            };
            if (const Value* a = op.Find("alias")) {
                if (x.rt != "QUST") return Fail("bad_op", "alias: only a QUST's VMAD has alias entries");
                vmad::Alias* hit;
                if (!AliasEntry(x, *a, &hit)) return false;
                if (hit->version < 2) return Fail("vmad_version", "alias entry version " + std::to_string(hit->version) + " holds no object format");
                if (hit->format != 1 && hit->format != 2) return Fail("vmad_format", "alias entry object format " + std::to_string(hit->format) + ": only 1 and 2");
                field = "alias " + JsonOf(*a) + " object format";
                if (hit->format == to) {
                    Changed(x.formText, "unchanged", "VMAD " + field);
                    return true;
                }
                if (!convert(hit->scripts, hit->format)) return false;
                hit->format = to;
                return SaveVmad(x, "vmad-set-object-format", "VMAD " + field, force);
            }
            if (x.v.format != 1 && x.v.format != 2) return Fail("vmad_format", "VMAD object format " + std::to_string(x.v.format) + ": only 1 and 2");
            if (x.v.format == to) {
                Changed(x.formText, "unchanged", "VMAD object format");
                return true;
            }
            if (!convert(x.v.scripts, x.v.format)) return false;
            for (auto& al : x.v.frag.aliases) {
                uint32_t f;
                uint16_t ai, un;
                if (!vmad::ObjectOf(al.object, x.v.format, &f, &ai, &un)) return Fail("bad_value", "an alias entry's object is not 8 bytes");
                al.object = vmad::ObjectBytes(f, ai, un, to);
            }
            x.v.format = to;
            return SaveVmad(x, "vmad-set-object-format", "VMAD object format", force);
        }
        if (name == "vmad-set-fragment-file") {
            // The section's file name only: the entries keep the script names they hold.
            if (!x.v.frag.present) return Fail("not_found", x.formText + " VMAD has no fragment section");
            std::string fn;
            if (!VmadName(op.Find("file"), "file", force, {}, &fn)) return false;
            if (fn == x.v.frag.file) {
                Changed(x.formText, "unchanged", "VMAD fragment file");
                return true;
            }
            x.v.frag.file = fn;
            return SaveVmad(x, "vmad-set-fragment-file", "VMAD fragment file", force);
        }
        if (name == "vmad-add-alias" || name == "vmad-remove-alias") {
            if (x.rt != "QUST") return Fail("bad_op", "alias entries belong to a QUST's VMAD");
            const Value* a = op.Find("alias");
            if (!a) return Fail("bad_op", "give alias (the alias ID)");
            if (name == "vmad-remove-alias") {
                vmad::Alias* hit;
                if (!AliasEntry(x, *a, &hit)) return false;
                x.v.frag.aliases.erase(x.v.frag.aliases.begin() + (hit - x.v.frag.aliases.data()));
                return SaveVmad(x, "vmad-remove-alias", "VMAD alias " + JsonOf(*a), force);
            }
            int64_t id;
            if (!OpInt(*a, &id) || a->kind() == Value::Kind::Float || id < 0 || id > 0xFFFE) return Fail("bad_op", "alias: an alias ID, 0 to 65534");
            vmad::Fragments& f = x.v.frag;
            if (!f.present) {
                f = vmad::Fragments();
                f.present = true;
            } else if (f.unknown < 2) {
                return Fail("vmad_version", "fragment version " + std::to_string(f.unknown) + " has no alias entries");
            }
            for (const auto& al : f.aliases) {
                uint32_t fid;
                uint16_t ai, un;
                if (vmad::ObjectOf(al.object, x.v.format, &fid, &ai, &un) && ai == id) return Fail("duplicate", "alias " + std::to_string(id) + " has an entry already");
            }
            std::set<uint32_t> ids = AliasIdsOf(x.b);
            if (!ids.count(static_cast<uint32_t>(id))) {
                if (!force) return Fail("not_found", x.formText + " has no alias " + std::to_string(id) + "; force");
                Warn(x.formText + " has no alias " + std::to_string(id) + " (force)");
            }
            if (f.aliases.size() >= 0xFFFF) return Fail("count_overflow", "65,535 alias entries");
            vmad::Alias al;
            al.object = vmad::ObjectBytes(x.stored, static_cast<uint16_t>(id), 0, x.v.format);
            al.version = x.v.version;
            al.format = x.v.format;
            size_t at;
            if (!IndexIn(op.Find("at"), f.aliases.size(), 0, false, &at)) return Fail("bad_op", "at: 0 to " + std::to_string(f.aliases.size()));
            f.aliases.insert(f.aliases.begin() + static_cast<std::ptrdiff_t>(at), al);
            return SaveVmad(x, "vmad-add-alias", "VMAD alias " + std::to_string(id), force);
        }

        std::vector<vmad::Script>* scripts;
        uint16_t version, format;
        std::string where;
        if (!ScriptsOf(x, op, &scripts, &version, &format, &where)) return false;
        auto names = [](const std::vector<vmad::Script>& l, size_t except) {
            std::vector<std::string> out;
            for (size_t i = 0; i < l.size(); ++i)
                if (i != except) out.push_back(l[i].name);
            return out;
        };
        if (name == "vmad-add-script") {
            vmad::Script s;
            if (!VmadName(op.Find("script"), "script", force, names(*scripts, SIZE_MAX), &s.name)) return false;
            s.hasFlags = version >= 4;
            if (const Value* fl = op.Find("flags")) {
                if (!s.hasFlags) return Fail("vmad_version", "version " + std::to_string(version) + " scripts have no flags");
                if (!ParseScriptFlags(fl, &s.flags)) return Fail("bad_value", "flags: Added locally, Inherited and edited locally, Inherited from parent or Inherited and deleted locally (0 to 3)");
            }
            if (scripts->size() >= 0xFFFF) return Fail("count_overflow", "65,535 scripts");
            size_t at;
            if (!IndexIn(op.Find("at"), scripts->size(), 0, false, &at)) return Fail("bad_op", "at: 0 to " + std::to_string(scripts->size()));
            scripts->insert(scripts->begin() + static_cast<std::ptrdiff_t>(at), s);
            return SaveVmad(x, "vmad-add-script", where + " script " + std::to_string(at), force);
        }
        size_t si;
        if (!PickScript(*scripts, op, &si)) return false;
        vmad::Script& s = (*scripts)[si];
        std::string sfield = where + " script " + std::to_string(si);
        if (name == "vmad-remove-script") {
            scripts->erase(scripts->begin() + static_cast<std::ptrdiff_t>(si));
            return SaveVmad(x, "vmad-remove-script", sfield, force);
        }
        if (name == "vmad-set-script") {
            bool any = false;
            if (const Value* nn = op.Find("name")) {
                if (!VmadName(nn, "name", force, names(*scripts, si), &s.name)) return false;
                any = true;
            }
            if (const Value* fl = op.Find("flags")) {
                if (!s.hasFlags) return Fail("vmad_version", "version " + std::to_string(version) + " scripts have no flags");
                if (!ParseScriptFlags(fl, &s.flags)) return Fail("bad_value", "flags: Added locally, Inherited and edited locally, Inherited from parent or Inherited and deleted locally (0 to 3)");
                any = true;
            }
            if (!any) return Fail("bad_op", "vmad-set-script: give name or flags");
            return SaveVmad(x, "vmad-set-script", sfield, force);
        }
        if (name == "vmad-move-script") {
            size_t to;
            if (!IndexIn(op.Find("to"), scripts->size(), si, true, &to)) return Fail("bad_op", "to: up, down or 0 to " + std::to_string(scripts->size() - 1));
            if (to == si) {
                Changed(x.formText, "unchanged", sfield);
                return true;
            }
            MoveItem(*scripts, si, to);
            return SaveVmad(x, "vmad-move-script", sfield + " -> " + std::to_string(to), force);
        }
        auto pnames = [](const vmad::Script& sc, size_t except) {
            std::vector<std::string> out;
            for (size_t i = 0; i < sc.props.size(); ++i)
                if (i != except) out.push_back(sc.props[i].name);
            return out;
        };
        if (name == "vmad-add-property") {
            vmad::Property p;
            if (!VmadName(op.Find("property"), "property", force, pnames(s, SIZE_MAX), &p.name)) return false;
            const Value* t = op.Find("type");
            if (!t || !t->IsString() || !vmad::TypeFromName(t->AsString(), &p.type)) {
                return Fail("bad_value", "type: Object, String, Int, Float, Bool, or an array of one of them: Object[] .. Bool[] (Skyrim has no struct properties)");
            }
            if (vmad::IsArray(p.type) && version < 5) return Fail("vmad_version", "version " + std::to_string(version) + " has no array properties");
            p.hasStatus = version >= 4;
            if (const Value* st = op.Find("status")) {
                if (!p.hasStatus) return Fail("vmad_version", "version " + std::to_string(version) + " properties have no status");
                if (!ParseStatus(st, &p.status)) return Fail("bad_value", "status: Edited locally (1) or Inherited and cleared locally (3); Inherited from parent (2) is the Creation Kit's in-memory state, not a file value");
            }
            const Value* val = op.Find("value");
            if (!val) return Fail("needs_value", "a new property needs its value");
            if (!VmadPropertyValue(&p, *val, format, force, "value")) return false;
            if (s.props.size() >= 0xFFFF) return Fail("count_overflow", "65,535 properties");
            size_t at;
            if (!IndexIn(op.Find("at"), s.props.size(), 0, false, &at)) return Fail("bad_op", "at: 0 to " + std::to_string(s.props.size()));
            s.props.insert(s.props.begin() + static_cast<std::ptrdiff_t>(at), std::move(p));
            return SaveVmad(x, "vmad-add-property", sfield + " property " + std::to_string(at), force);
        }
        size_t pi;
        if (!PickProperty(s, op, &pi)) return false;
        vmad::Property& p = s.props[pi];
        std::string pfield = sfield + " property " + std::to_string(pi);
        if (name == "vmad-remove-property") {
            s.props.erase(s.props.begin() + static_cast<std::ptrdiff_t>(pi));
            return SaveVmad(x, "vmad-remove-property", pfield, force);
        }
        if (name == "vmad-move-property") {
            size_t to;
            if (!IndexIn(op.Find("to"), s.props.size(), pi, true, &to)) return Fail("bad_op", "to: up, down or 0 to " + std::to_string(s.props.size() - 1));
            if (to == pi) {
                Changed(x.formText, "unchanged", pfield);
                return true;
            }
            MoveItem(s.props, pi, to);
            return SaveVmad(x, "vmad-move-property", pfield + " -> " + std::to_string(to), force);
        }
        if (name == "vmad-set-property") {
            bool any = false;
            if (const Value* nn = op.Find("name")) {
                if (!VmadName(nn, "name", force, pnames(s, pi), &p.name)) return false;
                any = true;
            }
            if (const Value* st = op.Find("status")) {
                if (!p.hasStatus) return Fail("vmad_version", "version " + std::to_string(version) + " properties have no status");
                if (!ParseStatus(st, &p.status)) return Fail("bad_value", "status: Edited locally (1) or Inherited and cleared locally (3); Inherited from parent (2) is the Creation Kit's in-memory state, not a file value");
                any = true;
            }
            const Value* t = op.Find("type");
            const Value* val = op.Find("value");
            if (t) {
                uint8_t nt;
                if (!t->IsString() || !vmad::TypeFromName(t->AsString(), &nt)) return Fail("bad_value", "type: Object, String, Int, Float, Bool, or an array of one (Int[] ..)");
                if (vmad::IsArray(nt) && version < 5) return Fail("vmad_version", "version " + std::to_string(version) + " has no array properties");
                if (nt != p.type && !val) return Fail("needs_value", "a new type needs its value in the same op (the old one doesn't carry over)");
                p.type = nt;
                any = true;
            }
            if (val) {
                if (!p.hasValue && p.type != vmad::kNone && !vmad::TypeName(p.type)) return Fail("bad_value", "this property's type byte is unknown");
                if (p.type == vmad::kNone) return Fail("bad_value", "this property has no type (None): give type");
                if (!VmadPropertyValue(&p, *val, format, force, "value")) return false;
                any = true;
            }
            if (!any) return Fail("bad_op", "vmad-set-property: give name, type, value or status");
            return SaveVmad(x, "vmad-set-property", pfield, force);
        }
        // Array elements.
        if (name.rfind("vmad-array-", 0) == 0) {
            if (!vmad::IsArray(p.type)) return Fail("bad_op", "property " + p.name + " is no array");
            if (!p.hasValue) return Fail("vmad_version", "this array holds no elements in version " + std::to_string(version));
            uint8_t et = vmad::ElementType(p.type);
            size_t n = p.items.size(), idx = 0;
            const Value* iv = op.Find(name == "vmad-array-add" ? "at" : "index");
            if (name != "vmad-array-add") {
                int64_t i;
                if (!iv || !iv->ToInt(&i) || i < 0 || static_cast<size_t>(i) >= n) return Fail("not_found", "index: the array has " + std::to_string(n));
                idx = static_cast<size_t>(i);
            }
            if (name == "vmad-array-add") {
                if (!IndexIn(iv, n, 0, false, &idx)) return Fail("bad_op", "at: 0 to " + std::to_string(n));
                const Value* val = op.Find("value");
                if (!val) return Fail("needs_value", "give value");
                Bytes b;
                if (!VmadValue(et, *val, format, force, "value", &b)) return false;
                p.items.insert(p.items.begin() + static_cast<std::ptrdiff_t>(idx), b);
            } else if (name == "vmad-array-remove") {
                p.items.erase(p.items.begin() + static_cast<std::ptrdiff_t>(idx));
            } else if (name == "vmad-array-move") {
                size_t to;
                if (!IndexIn(op.Find("to"), n, idx, true, &to)) return Fail("bad_op", "to: up, down or 0 to " + std::to_string(n - 1));
                if (to == idx) {
                    Changed(x.formText, "unchanged", pfield);
                    return true;
                }
                MoveItem(p.items, idx, to);
            } else if (name == "vmad-array-set") {
                const Value* val = op.Find("value");
                if (!val) return Fail("needs_value", "give value");
                Bytes b;
                if (!VmadValue(et, *val, format, force, "value", &b)) return false;
                if (b == p.items[idx]) {
                    Changed(x.formText, "unchanged", pfield + " [" + std::to_string(idx) + "]");
                    return true;
                }
                p.items[idx] = b;
            } else {
                return Fail("unknown_op", "no op named " + name);
            }
            return SaveVmad(x, name.c_str(), pfield + " [" + std::to_string(idx) + "]", force);
        }
        return Fail("unknown_op", "no op named " + name);
    }
