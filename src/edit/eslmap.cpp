#include "edit/eslmap.h"
#include "edit/eslify.h"

#include <windows.h>

#include <cctype>
#include <filesystem>
#include <fstream>
#include <iterator>

#include "edit/ops.h"

namespace skqe::edit {
namespace {

std::string Trim(const std::string& s) {
    size_t a = s.find_first_not_of(" \t\r\n");
    if (a == std::string::npos) return {};
    size_t b = s.find_last_not_of(" \t\r\n");
    return s.substr(a, b - a + 1);
}

std::string Upper(std::string s) {
    for (auto& c : s) c = static_cast<char>(toupper(static_cast<unsigned char>(c)));
    return s;
}

std::string Lower(std::string s) {
    for (auto& c : s) c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
    return s;
}

// 1 to 8 hex digits; the low 6 are the object ID.
bool ObjectOf(std::string s, uint32_t* out) {
    s = Trim(s);
    if (s.empty() || s.size() > 8) return false;
    for (char c : s)
        if (!isxdigit(static_cast<unsigned char>(c))) return false;
    if (s.size() > 6) s = s.substr(s.size() - 6);
    *out = static_cast<uint32_t>(std::stoul(s, nullptr, 16));
    return true;
}

std::wstring Wide(const std::string& s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    std::wstring w(static_cast<size_t>(n > 0 ? n - 1 : 0), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, w.data(), n);
    return w;
}

std::string Narrow(const std::wstring& w) {
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<size_t>(n > 0 ? n - 1 : 0), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, s.data(), n, nullptr, nullptr);
    return s;
}

}  // namespace

std::string EslMap::Plugin() const {
    auto it = header.find("PLUGIN");
    return it == header.end() ? std::string() : it->second;
}

std::string EslMap::NewPlugin() const {
    auto it = header.find("NEWPLUGIN");
    return it == header.end() || it->second.empty() ? Plugin() : it->second;
}

std::string EslMap::Kind() const {
    auto it = header.find("KIND");
    return it == header.end() ? std::string() : Upper(it->second);
}

bool ReadEslMap(const std::wstring& path, EslMap* out, std::string* error) {
    std::ifstream in(LongPathOf(std::filesystem::path(path)), std::ios::binary);
    if (!in) {
        *error = "cannot read the map " + Narrow(path);
        return false;
    }
    std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (text.compare(0, 3, "\xEF\xBB\xBF") == 0) text.erase(0, 3);
    *out = EslMap{};
    out->path = path;
    size_t pos = 0;
    size_t lineNo = 0;
    while (pos <= text.size()) {
        ++lineNo;
        size_t e = text.find('\n', pos);
        std::string line = Trim(text.substr(pos, e == std::string::npos ? std::string::npos : e - pos));
        pos = e == std::string::npos ? text.size() + 1 : e + 1;
        if (line.empty() || line[0] == '#') continue;
        if (line[0] == '!') {
            size_t k = line.find('=');
            if (k != std::string::npos && k > 1) {
                std::string key = Upper(Trim(line.substr(1, k - 1)));
                std::string value = Trim(line.substr(k + 1));
                out->header[key] = value;
                out->lines.emplace_back(key, value);
                if (key == "PATCH" || key == "STAGING") out->repeated.emplace_back(key, value);
                continue;
            }
            *error = Narrow(path) + ":" + std::to_string(lineNo) + ": not a header line (!KEY=value): " + line;
            return false;
        }
        std::vector<std::string> f;
        size_t s = 0;
        while (true) {
            size_t k = line.find('|', s);
            f.push_back(line.substr(s, k == std::string::npos ? std::string::npos : k - s));
            if (k == std::string::npos) break;
            s = k + 1;
        }
        EslMapRow r;
        if (f.size() < 2 || f.size() > 5 || !ObjectOf(f[0], &r.oldObj) || !ObjectOf(f[1], &r.newObj)) {
            *error = Narrow(path) + ":" + std::to_string(lineNo) + ": not a map row (OLD|NEW[|flags|signature|editor ID], 1-8 hex digits): " + line;
            return false;
        }
        if (f.size() >= 3) r.flags = Upper(Trim(f[2]));
        if (f.size() >= 4) r.signature = Trim(f[3]);
        if (f.size() >= 5) r.editorId = Trim(f[4]);
        out->rows.push_back(std::move(r));
    }
    if (out->Plugin().empty()) {
        *error = "the map has no !PLUGIN line: " + Narrow(path);
        return false;
    }
    return true;
}

std::wstring FindCatalogMap(const std::wstring& data, const std::string& plugin) {
    std::filesystem::path dir = std::filesystem::path(data) / L"ESLification";
    const size_t dot = plugin.find_last_of('.');
    const std::string base = dot == std::string::npos ? plugin : plugin.substr(0, dot);
    std::error_code ec;
    for (const char* suffix : {"_MergeMap.txt", "_FormIDMap.txt", "_MergeInjMap.txt"}) {
        std::filesystem::path cur = dir / Wide(plugin + suffix);
        if (std::filesystem::exists(cur, ec)) return cur.wstring();
        std::filesystem::path legacy = dir / Wide(base + suffix);
        EslMap m;
        std::string err;
        if (std::filesystem::exists(legacy, ec) && ReadEslMap(legacy.wstring(), &m, &err) && Lower(m.Plugin()) == Lower(plugin)) return legacy.wstring();
    }
    return {};
}

bool EslMapToDocument(const EslMap& m, MapDocument* out, std::string* error) {
    if (!m.IsCompaction()) {
        if (m.Kind() == "VERSION")
            *error = Narrow(m.path) + " is a version map (it maps the FormIDs of one version of a plugin to another's, not a compaction): it is read, not applied by apply-map";
        else
            *error = Narrow(m.path) + " is a " + Lower(m.Kind()) + " map (it changes plugins' masters, not only FormIDs): it is read, not applied by apply-map";
        return false;
    }
    *out = MapDocument{};
    out->plugin = m.Plugin();
    out->mapSource = "ESLification catalog map " + Narrow(std::filesystem::path(m.path).filename().wstring());
    for (const auto& r : m.rows) {
        MapRow row;
        row.oldId = r.oldObj;
        row.newId = r.newObj;
        row.placed = true;
        row.type = r.signature;
        row.editorId = r.editorId;
        row.how = r.oldObj == r.newObj ? "unchanged" : "catalog map";
        out->rows.push_back(std::move(row));
    }
    return true;
}

std::string EslMapText(const MapDocument& doc, uint32_t ownIndex, const std::vector<std::pair<std::string, std::string>>* extraHeader) {
    char buf[64];
    std::string s = "\xEF\xBB\xBF# ESLification FormID Map v1 (skqeedit)\r\n";
    s += "!PLUGIN=" + doc.plugin + "\r\n";
    snprintf(buf, sizeof buf, "!MASTERBYTE=%02X\r\n", ownIndex & 0xFF);
    s += buf;
    s += "!UPDATEDMASTERINDEX=-1\r\n!UPDATEBYTE=0\r\n!CELLMASTER=\r\n";
    if (extraHeader)
        for (const auto& [k, v] : *extraHeader) s += "!" + k + "=" + v + "\r\n";
    for (const auto& r : doc.rows) {
        if (!r.placed || r.oldId == r.newId) continue;
        snprintf(buf, sizeof buf, "%02X%06X|%02X%06X\r\n", ownIndex & 0xFF, r.oldId & 0xFFFFFF, ownIndex & 0xFF, r.newId & 0xFFFFFF);
        s += buf;
    }
    return s;
}

bool WriteEslMap(const std::wstring& path, const MapDocument& doc, uint32_t ownIndex, std::string* error,
                 const std::vector<std::pair<std::string, std::string>>* extraHeader) {
    if (InGameFolder(path)) {
        *error = std::string("refused: ") + kGameFolderRefusal;
        return false;
    }
    std::ofstream out(LongPathOf(std::filesystem::path(path)), std::ios::binary | std::ios::trunc);
    if (!out) {
        *error = "cannot write " + Narrow(path);
        return false;
    }
    const std::string s = EslMapText(doc, ownIndex, extraHeader);
    out.write(s.data(), static_cast<std::streamsize>(s.size()));
    out.close();
    if (!out) {
        *error = "cannot write " + Narrow(path);
        return false;
    }
    return true;
}

}  // namespace skqe::edit
