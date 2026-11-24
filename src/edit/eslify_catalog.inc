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

CatalogFit CheckCatalogMap(const CatalogMap& m, const std::wstring& data, const std::wstring& out, const PatternCatalog& catalog) {
    CatalogFit fit;
    const std::wstring path = PluginPathIn(data, out, m.plugin);
    std::error_code ec;
    if (!std::filesystem::exists(LongPathOf(std::filesystem::path(path)), ec)) {
        fit.state = CatalogFit::NotInData;
        fit.reason = "the plugin is not in Data";
        return fit;
    }
    fit.compactedPath = path;
    std::string err;
    auto pl = Plugin::Open(path, catalog, &err);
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
    if (oldOwn > 0 && oldOwn * 2 >= oldTotal) {
        fit.state = CatalogFit::Uncompacted;
        fit.reason = "Data has the original, uncompacted plugin";
    } else {
        fit.state = CatalogFit::DoesNotFit;
        fit.reason = "the map does not fit the plugin: " + std::to_string(newMissing) + " of " + std::to_string(m.oldToNew.size()) + " new ID(s) are not its records, " +
                     std::to_string(oldOwn) + " old ID(s) still are";
    }
    return fit;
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
