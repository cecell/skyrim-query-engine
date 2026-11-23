#include "plugin_skip.h"

#include <windows.h>

#include <cctype>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>

#include "data_files.h"
#include "plugin.h"

namespace skqe::profile {

namespace {

std::string LowerA(std::string s) {
    for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string Strip(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}

std::string NarrowName(const std::wstring& w) {
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

}  // namespace

const std::set<std::string>& BethesdaPluginNames() {
    static const std::set<std::string> names = [] {
        std::set<std::string> s;
        std::string text;
        if (ReadDataFile(L"bethesda_plugins.txt", &text)) {
            size_t at = 0;
            while (at <= text.size()) {
                size_t e = text.find('\n', at);
                if (e == std::string::npos) e = text.size();
                std::string line = Strip(text.substr(at, e - at));
                at = e + 1;
                if (line.empty() || line[0] == '#') continue;
                s.insert(LowerA(line));
            }
        }
        if (s.empty())
            for (const char* n : {"skyrim.esm", "update.esm", "dawnguard.esm", "hearthfires.esm", "dragonborn.esm"}) s.insert(n);
        return s;
    }();
    return names;
}

bool IsBethesdaPlugin(const std::string& fileName) { return BethesdaPluginNames().count(LowerA(fileName)) != 0; }

bool IsSpecialTag(const std::string& tag) {
    for (const char* t : {"Deactivate", "Filter", "IIM", "MustBeActiveIfImported", "NoMerge"})
        if (tag == t) return true;
    return false;
}

bool LooksLikeBashedPatchName(const std::string& fileName) {
    const std::string l = LowerA(fileName);
    const std::string head = "bashed patch, ", tail = ".esp";
    if (l.size() <= head.size() + tail.size() || l.compare(0, head.size(), head) != 0 || l.compare(l.size() - tail.size(), tail.size(), tail) != 0)
        return false;
    for (size_t i = head.size(); i + tail.size() < l.size(); ++i)
        if (!std::isdigit(static_cast<unsigned char>(l[i]))) return false;
    return true;
}

DescriptionTags ParseDescriptionTags(const std::string& d) {
    DescriptionTags out;
    size_t at = 0;
    while ((at = d.find("{{", at)) != std::string::npos) {
        size_t p = at + 2;
        auto blanks = [&] {
            while (p < d.size() && d[p] == ' ') ++p;
        };
        blanks();
        if (d.size() - p >= 4 && LowerA(d.substr(p, 4)) == "bash") {
            p += 4;
            blanks();
            if (p < d.size() && d[p] == ':') {
                ++p;
                const size_t close = d.find('}', p);
                if (close != std::string::npos && close + 1 < d.size() && d[close + 1] == '}') {
                    out.present = true;
                    const std::string body = d.substr(p, close - p);
                    size_t s = 0;
                    while (s <= body.size()) {
                        size_t e = body.find(',', s);
                        if (e == std::string::npos) e = body.size();
                        const std::string tag = Strip(body.substr(s, e - s));
                        s = e + 1;
                        if (tag.empty()) continue;
                        bool dup = false;
                        for (const auto& t : out.tags) dup = dup || t == tag;
                        if (!dup) out.tags.push_back(tag);
                    }
                    return out;
                }
            }
        }
        at += 2;
    }
    return out;
}

SkipInfo ClassifyHeader(const std::string& fileName, const std::string& author, const std::string& description, bool includeBethesda) {
    SkipInfo info;
    if (!includeBethesda && IsBethesdaPlugin(fileName)) {
        info.reason = "bethesda plugin";
        return info;
    }
    if (LowerA(Strip(author)) == "bashed patch") {
        info.reason = "bashed patch";
        return info;
    }
    if (LooksLikeBashedPatchName(fileName)) info.note = "named like a Bashed Patch but its author is \"" + author + "\": scanned";
    const DescriptionTags dt = ParseDescriptionTags(description);
    if (dt.present) {
        info.reason = "tags in description";
        info.tags = dt.tags;
    }
    return info;
}

SkipInfo ClassifyPlugin(const std::wstring& path, const PatternCatalog& catalog, bool includeBethesda) {
    const size_t slash = path.find_last_of(L"\\/");
    const std::string name = NarrowName(path.substr(slash == std::wstring::npos ? 0 : slash + 1));
    SkipInfo none;
    if (!includeBethesda && IsBethesdaPlugin(name)) return ClassifyHeader(name, "", "", false);
    std::ifstream f(std::filesystem::path(path), std::ios::binary);
    if (!f) return none;
    uint8_t h[24];
    f.read(reinterpret_cast<char*>(h), sizeof(h));
    if (f.gcount() != static_cast<std::streamsize>(sizeof(h)) || std::memcmp(h, "TES4", 4) != 0) return none;
    uint32_t dataSize;
    std::memcpy(&dataSize, h + 4, 4);
    if (dataSize > (16u << 20)) return none;
    std::vector<uint8_t> bytes(sizeof(h) + dataSize);
    std::memcpy(bytes.data(), h, sizeof(h));
    f.read(reinterpret_cast<char*>(bytes.data() + sizeof(h)), static_cast<std::streamsize>(dataSize));
    if (f.gcount() != static_cast<std::streamsize>(dataSize)) return none;
    std::string err;
    std::unique_ptr<Plugin> p = Plugin::FromMemory(bytes.data(), bytes.size(), name, catalog, &err);
    if (!p) return none;
    return ClassifyHeader(name, p->info().author, p->info().description, includeBethesda);
}

}  // namespace skqe::profile
