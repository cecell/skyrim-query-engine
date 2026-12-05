// restore: the op the journal's rollback plan is made of (journal.h). It puts records and groups back as their bytes were
// before an op, and nothing but that: no count follows, no header is refreshed, no edit rule is checked, because the plan
// restores a state that was whole once. What it does check is that it is put on the file it was made for:
//   "expect_sha256"  the SHA-256 of the file as it must be when the op starts (the file the ops left); refused otherwise
//   "result_sha256"  the SHA-256 of the file it must make (the input of the first op a plan rolls back); refused otherwise, and
//                    when it holds the count guard stands aside (the state is a whole one, whatever its counts)
//   every action     the record or node it replaces or removes must be the bytes the journal says it left ("expect_sha256")
//   force            makes any of these a warning
// One op restores one journaled op, its actions applied in order:
//   {"do":"replace-record","id":"0A001234" | "TES4","hex":"<the record as the file stores it>","before_id":"0A001234","expect_sha256":".."}
//   {"do":"remove-node","parent":["0:57454150",..],"key":"r:0A001234" | "g:6:0A001234","expect_sha256":".."}
//   {"do":"insert-node","parent":[..],"at":3,"hex":"<the record, or the group with everything below it>"}
//   {"do":"set-order","parent":[..],"keys":["r:..","g:.."],"expect_keys":[..]}      the children of a group in this order
//   {"do":"set-group-header","parent":[..],"key":"g:6:0A001234","hex":"<24 bytes>","expect_hex":".."}
// or, for an op that changed many records, the file as it was: {"snapshot":"<blob>","snapshot_sha256":".."}.
// A parent is the chain of groups from the top: "<group type>:<label, 8 hex digits>". A record is found by its stored FormID
// ("r:"), a group by its type and label ("g:").
    static bool RestoreHex(const std::string& hex, Bytes* out) {
        if (hex.size() % 2) return false;
        out->clear();
        out->reserve(hex.size() / 2);
        auto nib = [](char c) -> int {
            if (c >= '0' && c <= '9') return c - '0';
            if (c >= 'A' && c <= 'F') return c - 'A' + 10;
            if (c >= 'a' && c <= 'f') return c - 'a' + 10;
            return -1;
        };
        for (size_t i = 0; i < hex.size(); i += 2) {
            int a = nib(hex[i]), b = nib(hex[i + 1]);
            if (a < 0 || b < 0) return false;
            out->push_back(static_cast<uint8_t>(a << 4 | b));
        }
        return true;
    }

    static std::string RestoreKeyOf(const Node& n) {
        char b[48];
        if (n.isGroup) snprintf(b, sizeof(b), "g:%u:%08X", n.groupType(), n.groupLabel());
        else snprintf(b, sizeof(b), "r:%08X", n.formId());
        return b;
    }

    static std::string Hex8Of(uint32_t v) {
        char b[16];
        snprintf(b, sizeof(b), "%08X", v);
        return b;
    }

    static std::string RestoreLower(std::string s) {
        for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return s;
    }

    // The path of the group a chain of "<type>:<label>" names (empty chain: the root).
    bool RestoreParent(const Value* chain, Path* out, std::string* why) {
        out->clear();
        if (!chain) return true;
        if (chain->kind() != Value::Kind::List) {
            *why = "parent: a list of \"<group type>:<label>\"";
            return false;
        }
        const Node* at = &doc.root();
        for (const Value& k : chain->Items()) {
            if (!k.IsString()) {
                *why = "parent: a list of strings";
                return false;
            }
            bool found = false;
            for (uint32_t i = 0; i < at->children.size() && !found; ++i) {
                const Node& c = *at->children[i];
                if (c.isGroup && RestoreKeyOf(c) == "g:" + k.AsString()) {
                    out->push_back(i);
                    at = &c;
                    found = true;
                }
            }
            if (!found) {
                *why = "no group " + k.AsString() + " there";
                return false;
            }
        }
        return true;
    }

    // A check that force turns into a warning.
    bool RestoreCheck(bool ok, bool force, const std::string& what) {
        if (ok) return true;
        if (force) {
            Warn(what + " (forced)");
            return true;
        }
        return Fail("restore_mismatch", what + "; nothing was done (force to restore anyway)");
    }

    std::string RestoreFileSha() {
        Bytes bytes;
        std::string err;
        if (!doc.Serialize(&bytes, {}, &err)) return {};
        return JournalSha256(bytes.data(), bytes.size());
    }

    static std::string RestoreNodeSha(const Node& n) {
        Bytes bytes;
        std::string err;
        if (!Document::NodeBytes(n, &bytes, &err)) return {};
        return JournalSha256(bytes.data(), bytes.size());
    }

    // The file as it was, from the snapshot the journal made for an op that changed many records.
    bool RestoreSnapshot(const Value& op, bool force) {
        const std::string blob = StrOr(op, "snapshot", "");
        std::ifstream in(std::filesystem::u8path(blob), std::ios::binary);
        if (!in) return Fail("not_found", "restore: cannot read the snapshot " + blob);
        Bytes raw((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        if (raw.size() < 9) return Fail("bad_op", "restore: the snapshot " + blob + " is damaged");
        uint64_t size = 0;
        for (int i = 0; i < 8; ++i) size |= uint64_t(raw[i]) << (8 * i);
        if (size > (uint64_t(1) << 31)) return Fail("bad_op", "restore: the snapshot " + blob + " is damaged");
        Bytes bytes;
        if (!ZlibInflate(raw.data() + 8, raw.size() - 8, static_cast<size_t>(size), &bytes) || bytes.size() != size) return Fail("bad_op", "restore: the snapshot " + blob + " does not inflate");
        const std::string want = StrOr(op, "snapshot_sha256", "");
        if (!want.empty() && !RestoreCheck(RestoreLower(JournalSha256(bytes.data(), bytes.size())) == RestoreLower(want), force, "the snapshot " + blob + " is not the file the journal made")) return false;
        std::string err;
        std::unique_ptr<Document> snap = Document::FromMemory(bytes.data(), bytes.size(), doc.name(), &err);
        if (!snap) return Fail("bad_op", "restore: the snapshot is not a plugin: " + err);
        doc.SetRoot(snap->rootPtr());
        e.sources_[L"snapshot:" + std::filesystem::u8path(blob).wstring()] = std::move(snap);  // the nodes view its bytes
        return true;
    }

    bool OpRestore(const Value& op) {
        const bool force = BoolOr(op, "force", false);
        if (const std::string want = StrOr(op, "expect_sha256", ""); !want.empty()) {
            if (!RestoreCheck(RestoreLower(RestoreFileSha()) == RestoreLower(want), force,
                              "the file is not as the journal left it (its SHA-256 is not " + want + "): a plan restores the file its ops wrote, and only that")) return false;
        }
        if (op.Find("snapshot")) {
            if (!RestoreSnapshot(op, force)) return false;
        } else {
            const Value* acts = op.Find("actions");
            if (!acts || acts->kind() != Value::Kind::List) return Fail("bad_op", "restore: \"actions\" is a list");
            size_t done = 0;
            for (const Value& a : acts->Items()) {
                ++done;
                const std::string where = "restore action " + std::to_string(done) + ": ";
                const std::string what = StrOr(a, "do", "");
                std::string why;
                if (what == "replace-record") {
                    const std::string id = StrOr(a, "id", "");
                    Bytes bytes;
                    if (!RestoreHex(StrOr(a, "hex", ""), &bytes)) return Fail("bad_op", where + "hex is not hexadecimal");
                    NodePtr node = Document::ParseNode(bytes.data(), bytes.size(), &why);
                    if (!node || node->isGroup) return Fail("bad_op", where + "hex is not one record" + (why.empty() ? std::string() : " (" + why + ")"));
                    Path path;
                    if (id == "TES4") {
                        path = Path{0};
                    } else {
                        char* end = nullptr;
                        const uint32_t stored = static_cast<uint32_t>(strtoul(id.c_str(), &end, 16));
                        if (id.size() != 8 || *end) return Fail("bad_op", where + "id: 8 hex digits, or TES4");
                        const auto* found = doc.Find(stored);
                        if (!found || found->empty()) return Fail("not_found", where + "no record " + id);
                        if (found->size() > 1) return Fail("ambiguous", where + "more than one record " + id);
                        path = found->front();
                    }
                    const Node* cur = doc.At(path);
                    if (!cur || cur->isGroup) return Fail("not_found", where + "no record " + id);
                    // the record put back is of the type of the one it replaces, and is the form the journal says it was
                    if (!RestoreCheck(cur->sig() == node->sig(), force, where + "the record " + id + " is a " + SigText(cur->sig()) + ", the bytes are a " + SigText(node->sig()))) return false;
                    if (const std::string before = StrOr(a, "before_id", ""); !before.empty() && id != "TES4") {
                        if (!RestoreCheck(RestoreLower(Hex8Of(node->formId())) == RestoreLower(before), force, where + "the bytes hold form " + Hex8Of(node->formId()) + ", not " + before)) return false;
                    }
                    if (const std::string want = StrOr(a, "expect_sha256", ""); !want.empty()) {
                        if (!RestoreCheck(RestoreLower(RestoreNodeSha(*cur)) == RestoreLower(want), force, where + "the record " + id + " is not as the journal left it")) return false;
                    }
                    doc.SetRoot(doc.Replaced(path, node));
                } else if (what == "remove-node") {
                    Path parent;
                    if (!RestoreParent(a.Find("parent"), &parent, &why)) return Fail("not_found", where + why);
                    const std::string key = StrOr(a, "key", "");
                    const Node* p = doc.At(parent);
                    bool found = false;
                    for (uint32_t i = 0; p && i < p->children.size() && !found; ++i) {
                        if (RestoreKeyOf(*p->children[i]) == key) {
                            if (const std::string want = StrOr(a, "expect_sha256", ""); !want.empty()) {
                                if (!RestoreCheck(RestoreLower(RestoreNodeSha(*p->children[i])) == RestoreLower(want), force, where + key + " is not as the journal left it")) return false;
                            }
                            Path at = parent;
                            at.push_back(i);
                            doc.SetRoot(doc.Replaced(at, nullptr));
                            found = true;
                            break;  // (the tree p belongs to is gone: the loop condition would read it)
                        }
                    }
                    if (!found) return Fail("not_found", where + "no " + key + " there");
                } else if (what == "insert-node") {
                    Path parent;
                    if (!RestoreParent(a.Find("parent"), &parent, &why)) return Fail("not_found", where + why);
                    Bytes bytes;
                    if (!RestoreHex(StrOr(a, "hex", ""), &bytes)) return Fail("bad_op", where + "hex is not hexadecimal");
                    NodePtr node = Document::ParseNode(bytes.data(), bytes.size(), &why);
                    if (!node) return Fail("bad_op", where + "hex is not a record or a group (" + why + ")");
                    const Node* p = doc.At(parent);
                    int64_t at = 0;
                    const Value* av = a.Find("at");
                    if (!av || !av->ToInt(&at) || at < 0 || !p || static_cast<size_t>(at) > p->children.size())
                        return Fail("bad_op", where + "at: a place among the children of the parent");
                    // what goes where it fits: a top group at the top, a record in the top group of its type
                    if (parent.empty()) {
                        if (!RestoreCheck(node->isGroup && node->groupType() == 0, force, where + "only a top group goes at the top of a plugin")) return false;
                    } else if (!node->isGroup) {
                        const Node& top = *doc.root().children[parent[0]];
                        if (top.groupType() == 0 && parent.size() == 1) {
                            const uint32_t label = top.groupLabel();
                            const bool fits = uint8_t(label) == uint8_t(node->header[0]) && uint8_t(label >> 8) == uint8_t(node->header[1]) &&
                                              uint8_t(label >> 16) == uint8_t(node->header[2]) && uint8_t(label >> 24) == uint8_t(node->header[3]);
                            if (!RestoreCheck(fits, force, where + "a " + SigText(node->sig()) + " does not go into the group of another type")) return false;
                        }
                    }
                    doc.SetRoot(doc.Inserted(parent, static_cast<size_t>(at), node));
                } else if (what == "set-order") {
                    Path parent;
                    if (!RestoreParent(a.Find("parent"), &parent, &why)) return Fail("not_found", where + why);
                    const Value* keys = a.Find("keys");
                    const Node* p = doc.At(parent);
                    if (!keys || keys->kind() != Value::Kind::List || !p) return Fail("bad_op", where + "keys: the children of the parent, in the order they go");
                    if (const Value* expect = a.Find("expect_keys"); expect && expect->kind() == Value::Kind::List) {
                        bool same = expect->Items().size() == p->children.size();
                        for (size_t i = 0; same && i < p->children.size(); ++i) same = expect->Items()[i].IsString() && expect->Items()[i].AsString() == RestoreKeyOf(*p->children[i]);
                        if (!RestoreCheck(same, force, where + "the children are not in the order the journal left them")) return false;
                    }
                    if (keys->Items().size() != p->children.size()) return Fail("restore_mismatch", where + "the group holds " + std::to_string(p->children.size()) + " children, the order names " + std::to_string(keys->Items().size()));
                    std::vector<NodePtr> ordered;
                    std::vector<bool> used(p->children.size(), false);
                    for (const Value& k : keys->Items()) {
                        bool found = false;
                        for (size_t i = 0; i < p->children.size() && !found; ++i) {
                            if (!used[i] && k.IsString() && RestoreKeyOf(*p->children[i]) == k.AsString()) {
                                used[i] = found = true;
                                ordered.push_back(p->children[i]);
                            }
                        }
                        if (!found) return Fail("restore_mismatch", where + "no child " + (k.IsString() ? k.AsString() : std::string("?")) + " to put in order");
                    }
                    auto copy = std::make_shared<Node>(*p);
                    copy->span = nullptr;
                    copy->spanSize = 0;
                    copy->children = ordered;
                    if (parent.empty()) doc.SetRoot(copy);
                    else doc.SetRoot(doc.Replaced(parent, copy));
                } else if (what == "set-group-header") {
                    Path parent;
                    if (!RestoreParent(a.Find("parent"), &parent, &why)) return Fail("not_found", where + why);
                    Bytes bytes;
                    if (!RestoreHex(StrOr(a, "hex", ""), &bytes) || bytes.size() != kHeaderSize) return Fail("bad_op", where + "hex: the 24 bytes of a group header");
                    const std::string key = StrOr(a, "key", "");
                    const Node* p = doc.At(parent);
                    bool found = false;
                    for (uint32_t i = 0; p && i < p->children.size() && !found; ++i) {
                        const Node& g = *p->children[i];
                        if (!g.isGroup || RestoreKeyOf(g) != key) continue;
                        if (const std::string want = StrOr(a, "expect_hex", ""); !want.empty()) {
                            if (!RestoreCheck(RestoreLower(HexOf(g.header.data(), kHeaderSize).substr(16)) == RestoreLower(want.substr(std::min<size_t>(16, want.size()))), force,
                                              where + key + " has another header than the journal left"))
                                return false;
                        }
                        auto copy = std::make_shared<Node>(g);
                        copy->span = nullptr;
                        copy->spanSize = 0;
                        // the size is the writer's; the rest (label, type, stamp, unknown) is put back
                        std::memcpy(copy->header.data() + 8, bytes.data() + 8, kHeaderSize - 8);
                        Path at = parent;
                        at.push_back(i);
                        doc.SetRoot(doc.Replaced(at, copy));
                        found = true;
                        break;  // (the tree p and g belong to is gone: the loop condition would read it)
                    }
                    if (!found) return Fail("not_found", where + "no " + key + " there");
                } else {
                    return Fail("bad_op", where + "do: replace-record, remove-node, insert-node, set-order or set-group-header");
                }
            }
        }
        e.LoadHeaderFacts();
        // the state it made is the one the journal says: a rollback of an op that repaired a count is not a refused edit
        if (const std::string want = StrOr(op, "result_sha256", ""); !want.empty()) {
            const bool same = RestoreLower(RestoreFileSha()) == RestoreLower(want);
            if (!RestoreCheck(same, force, "the file this restore makes is not the one the journal started from (SHA-256 " + want + ")")) return false;
            e.restoreWhole_ = true;
            if (same) e.restoreVouched_ = true;
        } else if (force) {
            e.restoreWhole_ = true;
        }
        Changed(doc.name(), "restore", "journal rollback", {}, "done");
        return true;
    }
