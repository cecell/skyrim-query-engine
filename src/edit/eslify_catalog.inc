// The ESLification catalog as scan and patch read it (included at the end of eslify.cpp, inside skqe::edit).

namespace skqe::edit {

std::vector<CatalogMap> ListCatalogMaps(const std::wstring& data, const std::wstring& out, const std::string& onlyPlugin, std::vector<std::string>* problems) {
    namespace fs = std::filesystem;
    std::map<std::string, CatalogMap> byPlugin;  // lower-case plugin name
    const std::string suffix = "_formidmap.txt";
    for (int pass = 0; pass < 2; ++pass) {  // Data first, then the out folder (it replaces)
        const std::wstring& root = pass == 0 ? data : out;
        if (root.empty()) continue;
        std::error_code ec;
        for (fs::directory_iterator it(LongPathOf(fs::path(root) / L"ESLification"), ec), end; !ec && it != end; it.increment(ec)) {
            std::error_code e2;
            if (!it->is_regular_file(e2)) continue;
            const std::string file = Narrow(it->path().filename().wstring());
            const std::string lowFile = Lower(file);
            if (lowFile.size() <= suffix.size() || lowFile.compare(lowFile.size() - suffix.size(), suffix.size(), suffix) != 0) continue;
            CatalogMap m;
            m.textPath = (fs::path(root) / L"ESLification" / it->path().filename()).wstring();
            std::string err;
            if (!ReadEslMap(m.textPath, &m.text, &err)) {
                if (problems) problems->push_back(file + ": " + err);
                continue;
            }
            if (!m.text.IsCompaction()) continue;
            m.plugin = m.text.Plugin();
            if (!onlyPlugin.empty() && Lower(m.plugin) != Lower(onlyPlugin)) continue;
            m.fromOut = pass == 1;
            {
                // two maps for one plugin in the same folder, or an out map that differs from Data's (it replaces it): said, never silent
                auto prev = byPlugin.find(Lower(m.plugin));
                if (prev != byPlugin.end() && problems) {
                    if (prev->second.fromOut == m.fromOut)
                        problems->push_back(m.plugin + ": two compaction maps in " + Narrow(root) + "\\ESLification (" + Narrow(fs::path(prev->second.textPath).filename().wstring()) + " and " + file + "): the later one is used");
                    else if (m.fromOut) {
                        std::unordered_map<uint32_t, uint32_t> mo;
                        for (const auto& r : m.text.rows)
                            if (r.oldObj != r.newObj) mo[r.oldObj] = r.newObj;
                        if (mo != prev->second.oldToNew) problems->push_back(m.plugin + ": the out folder's map differs from Data's: the out folder's is used");
                    }
                }
            }
            for (const auto& r : m.text.rows)
                if (r.oldObj != r.newObj) m.oldToNew[r.oldObj] = r.newObj;
            const fs::path json = fs::path(root) / L"ESLification" / (Wide(m.plugin) + L".json");
            if (fs::exists(LongPathOf(json), e2)) m.jsonPath = json.wstring();
            byPlugin[Lower(m.plugin)] = std::move(m);
        }
    }
    std::vector<CatalogMap> list;
    for (auto& kv : byPlugin) list.push_back(std::move(kv.second));
    return list;
}

std::string RecordIdentityHash(const Plugin& plugin, const Record& record) {
    std::vector<Plugin::RawSub> subs;
    if (!plugin.RawSubrecords(record, &subs)) return std::string();
    uint32_t crc = 0xFFFFFFFFu;
    auto feed = [&](const void* p, size_t n) { crc = Crc32Update(crc, static_cast<const uint8_t*>(p), n); };
    feed(record.type.data(), record.type.size());
    const std::string& t = record.type;
    const bool placed = t == "REFR" || t == "ACHR" || t == "ACRE" || t == "PGRE" || t == "PMIS" || t == "PHZD" || t == "PARW" || t == "PBAR" || t == "PBEA" ||
                        t == "PCON" || t == "PFLA";
    for (const auto& s : subs) {
        if (placed) {
            if (s.sig != "NAME" && s.sig != "DATA") continue;
            feed(s.sig.data(), s.sig.size());
            feed(s.bytes.data(), s.bytes.size());
        } else if (t == "NAVM") {
            if (s.sig != "NVNM") continue;
            feed(s.sig.data(), s.sig.size());
            feed(s.bytes.data(), std::min<size_t>(s.bytes.size(), 16));
        } else {
            const uint32_t n = static_cast<uint32_t>(s.bytes.size());
            feed(s.sig.data(), s.sig.size());
            feed(&n, sizeof n);
        }
    }
    return Hex8(~crc);
}

namespace {

// One copy of the plugin against the map, by IDs.
CatalogFit CheckCopy(const CatalogMap& m, const std::wstring& path, const PatternCatalog& catalog) {
    CatalogFit fit;
    fit.compactedPath = path;
    std::string err;
    auto pl = Plugin::Open(LongPathOf(std::filesystem::path(path)).wstring(), catalog, &err);
    if (!pl) {
        fit.state = CatalogFit::Unreadable;
        fit.reason = "the plugin cannot be read (" + err + ")";
        return fit;
    }
    const uint32_t self = static_cast<uint32_t>(pl->masters().size());
    for (size_t i = 1; i < pl->records().size(); ++i) {
        const Record& r = pl->records()[i];
        if ((r.formId >> 24) != self) continue;
        fit.own.insert(r.formId & 0xFFFFFF);
        fit.types.emplace(r.formId & 0xFFFFFF, r.type);
    }
    std::unordered_set<uint32_t> newSet;
    for (const auto& [o, n] : m.oldToNew) {
        newSet.insert(n);
        fit.newIds.insert(n);
    }
    size_t oldOwn = 0, oldTotal = 0, newMissing = 0;
    for (const auto& [o, n] : m.oldToNew) {
        if (!newSet.count(o)) {  // not a chain
            ++oldTotal;
            if (fit.own.count(o)) ++oldOwn;
        }
        if (!fit.own.count(n)) ++newMissing;
    }
    fit.targetIds = fit.own;
    for (const auto& [o, n] : m.oldToNew) fit.targetIds.insert(o);
    if (oldOwn == 0 && newMissing == 0) {
        fit.state = CatalogFit::Fits;
        return fit;
    }
    if (oldOwn > 0 && oldOwn == oldTotal) {
        fit.state = CatalogFit::Uncompacted;
        fit.reason = "the plugin is the original, uncompacted one";
    } else if (oldOwn > 0) {
        fit.state = CatalogFit::Partly;
        fit.reason = "the plugin is partly renumbered: " + std::to_string(oldOwn) + " of " + std::to_string(oldTotal) + " old ID(s) of the map are still its records, " + std::to_string(newMissing) +
                     " new ID(s) are not";
    } else {
        fit.state = CatalogFit::DoesNotFit;
        fit.reason = "the map does not fit the plugin: " + std::to_string(newMissing) + " of " + std::to_string(m.oldToNew.size()) + " new ID(s) are not its records, " +
                     std::to_string(oldOwn) + " old ID(s) still are";
    }
    return fit;
}

// The copy of the plugin against the identity the JSON map records: a different file is fine only when the records at the new IDs have the
// type and EDID the map document lists.
void CheckIdentity(const CatalogMap& m, const std::wstring& path, const PatternCatalog& catalog, CatalogFit* fit) {
    if (m.jsonPath.empty() || fit->state != CatalogFit::Fits) return;
    // Whatever cannot be read leaves the state as "not checked", never a silent Fits.
    auto cannot = [&](const std::string& what) {
        fit->state = CatalogFit::Unreadable;
        fit->reason = "identity not checked: " + what;
        fit->note.clear();
    };
    MapDocument j;
    std::string err;
    if (!ReadMapDocument(m.jsonPath, &j, &err)) return cannot("the map document " + Narrow(m.jsonPath) + " cannot be read (" + err + ")");
    if (!j.compacted.known) {
        fit->note = "identity not checked: the map document records no identity of the compacted file";
        return;
    }
    FileIdentity now;
    if (!IdentityOf(path, &now)) return cannot("the plugin " + Narrow(path) + " cannot be read to compare it with the map document");
    if (now.size == j.compacted.size && now.crc32 == j.compacted.crc32) return;
    auto pl = Plugin::Open(LongPathOf(std::filesystem::path(path)).wstring(), catalog, &err);
    if (!pl) return cannot("the plugin cannot be read (" + err + ")");
    const uint32_t self = static_cast<uint32_t>(pl->masters().size());
    size_t strong = 0, weak = 0;  // rows compared by editor ID / content hash, and by type alone
    std::string firstBad;
    for (const auto& r : j.rows) {
        if (!r.placed || r.newId == r.oldId || (r.type.empty() && r.editorId.empty() && r.hash.empty())) continue;
        const Record* rec = pl->Find((self << 24) | (r.newId & 0xFFFFFF));
        std::string edid;
        if (rec) {
            std::vector<Plugin::RawSub> subs;
            if (pl->RawSubrecords(*rec, &subs))
                for (const auto& s : subs)
                    if (s.sig == "EDID") {
                        edid.assign(s.bytes.begin(), s.bytes.end());
                        while (!edid.empty() && edid.back() == '\0') edid.pop_back();
                        break;
                    }
        }
        if (!r.editorId.empty() || !r.hash.empty()) ++strong;
        else ++weak;
        bool bad = !rec || (!r.type.empty() && rec->type != r.type) || (!r.editorId.empty() && edid != r.editorId);
        if (!bad && !r.hash.empty() && RecordIdentityHash(*pl, *rec) != r.hash) bad = true;
        if (bad && firstBad.empty()) firstBad = r.type + " " + Hex6(r.newId) + (r.editorId.empty() ? std::string() : " " + r.editorId) + (r.hash.empty() || !rec ? std::string() : " (content differs)");
    }
    if (firstBad.empty()) {
        const std::string head = "the plugin is not the very file that was eslified (size or CRC32 differ from the map document)";
        if (strong == 0)
            fit->note = head + ", and identity is not checked beyond the record types (" + std::to_string(weak) + " record(s) listed with no editor ID or content hash)";
        else
            fit->note = head + ", but its records at the new IDs have the listed types, EDIDs and content hashes" +
                        (weak ? "; " + std::to_string(weak) + " record(s) with no editor ID or hash were compared by type only" : std::string());
        return;
    }
    fit->state = CatalogFit::Replaced;
    fit->reason = "the plugin was replaced since it was eslified (it is not the file the map document records: size or CRC32 differ) and its records at the new IDs do not match the map's types, EDIDs and content hashes (first: " +
                  firstBad + ")";
}

}  // namespace

CatalogFit CheckCatalogMap(const CatalogMap& m, const std::wstring& data, const std::wstring& out, const PatternCatalog& catalog) {
    namespace fs = std::filesystem;
    std::error_code ec;
    const std::wstring dataPath = (fs::path(data) / Wide(m.plugin)).wstring();
    const std::wstring outPath = out.empty() ? std::wstring() : (fs::path(out) / Wide(m.plugin)).wstring();
    const bool haveData = fs::is_regular_file(LongPathOf(fs::path(dataPath)), ec);
    const bool haveOut = !outPath.empty() && fs::is_regular_file(LongPathOf(fs::path(outPath)), ec);
    if (!haveData && !haveOut) {
        CatalogFit fit;
        fit.state = CatalogFit::NotInData;
        fit.reason = "the plugin is not in Data or the out folder";
        return fit;
    }
    // The game loads Data's copy; the out folder's copy is what a run wrote there, to be deployed.
    auto check = [&](const std::wstring& p) {
        CatalogFit f = CheckCopy(m, p, catalog);
        CheckIdentity(m, p, catalog, &f);
        return f;
    };
    if (haveData && haveOut) {
        std::string a, b;
        if (FileSha256(dataPath, &a) && FileSha256(outPath, &b) && a == b) return check(dataPath);
        CatalogFit fd = check(dataPath);
        if (fd.state == CatalogFit::Fits) {
            fd.note += std::string(fd.note.empty() ? "" : "; ") + "the out folder holds another copy of the plugin than Data: the game loads Data's, which is the one checked";
            return fd;
        }
        CatalogFit fo = check(outPath);
        if (fo.state == CatalogFit::Fits) {
            fd.state = CatalogFit::Overridden;
            fd.reason = "the out folder's copy fits the map, but Data holds another copy that wins in the game and does not (" + fd.reason +
                        "): the out copy is not deployed, or Data's was reinstalled over it";
        }
        return fd;
    }
    return check(haveData ? dataPath : outPath);
}

bool CatalogDocument(const CatalogMap& m, const CatalogFit& fit, MapDocument* doc, std::string* source, std::string* error) {
    if (!m.jsonPath.empty()) {
        MapDocument j;
        std::string err;
        if (ReadMapDocument(m.jsonPath, &j, &err) && Lower(j.plugin) == Lower(m.plugin)) {
            std::unordered_map<uint32_t, uint32_t> moved;
            for (const auto& r : j.rows)
                if (r.placed && r.oldId != r.newId) moved[r.oldId] = r.newId;
            if (moved == m.oldToNew) {
                *doc = std::move(j);
                if (source) *source = "the JSON map document";
                return true;
            }
        }
    }
    if (!EslMapToDocument(m.text, doc, error)) return false;
    doc->plugin = m.plugin;
    std::unordered_set<uint32_t> inRows;
    for (auto& r : doc->rows) {
        inRows.insert(r.oldId);
        if (r.type.empty() && r.placed) {
            auto t = fit.types.find(r.newId);
            if (t != fit.types.end()) r.type = t->second;
        }
    }
    for (const auto& [id, type] : fit.types) {
        if (inRows.count(id) || fit.newIds.count(id)) continue;
        MapRow r;
        r.oldId = r.newId = id;
        r.type = type;
        r.how = "unchanged";
        doc->rows.push_back(std::move(r));
    }
    std::sort(doc->rows.begin(), doc->rows.end(), [](const MapRow& a, const MapRow& b) { return a.oldId < b.oldId; });
    if (source) *source = "the text map and the compacted plugin's own records";
    return true;
}

}  // namespace skqe::edit
