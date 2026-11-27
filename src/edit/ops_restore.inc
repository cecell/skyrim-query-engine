// restore: the op the journal's rollback plan is made of (journal.h). It puts records and groups back as their bytes were
// before an op, and nothing else: no count follows, no header is refreshed, no check of an edit's rules is made, because
// the plan restores a state that was whole once. One op restores one journaled op, its actions applied in order:
//   {"do":"replace-record","id":"0A001234" | "TES4","hex":"<the record as the file stores it>"}
//   {"do":"remove-node","parent":["0:57454150",..],"key":"r:0A001234" | "g:6:0A001234"}
//   {"do":"insert-node","parent":[..],"at":3,"hex":"<the record, or the group with everything below it>"}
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

    bool OpRestore(const Value& op) {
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
                doc.SetRoot(doc.Replaced(path, node));
            } else if (what == "remove-node") {
                Path parent;
                if (!RestoreParent(a.Find("parent"), &parent, &why)) return Fail("not_found", where + why);
                const std::string key = StrOr(a, "key", "");
                const Node* p = doc.At(parent);
                bool found = false;
                for (uint32_t i = 0; p && i < p->children.size() && !found; ++i) {
                    if (RestoreKeyOf(*p->children[i]) == key) {
                        Path at = parent;
                        at.push_back(i);
                        doc.SetRoot(doc.Replaced(at, nullptr));
                        found = true;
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
                doc.SetRoot(doc.Inserted(parent, static_cast<size_t>(at), node));
            } else {
                return Fail("bad_op", where + "do: replace-record, remove-node or insert-node");
            }
        }
        e.LoadHeaderFacts();
        Changed(doc.name(), "restore", "journal rollback", {}, std::to_string(done) + " action(s)");
        return true;
    }
