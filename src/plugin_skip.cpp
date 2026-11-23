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

bool IsWryeBashSseTag(const std::string& tag) {
    static const std::set<std::string> names = [] {
        std::set<std::string> s;
        std::string text;
        if (ReadDataFile(L"wrye_bash_sse_tags.txt", &text)) {
            size_t at = 0;
            while (at <= text.size()) {
                size_t e = text.find('\n', at);
                if (e == std::string::npos) e = text.size();
                const std::string line = Strip(text.substr(at, e - at));
                at = e + 1;
                if (!line.empty() && line[0] != '#') s.insert(line);
            }
        }
        return s;
    }();
    return names.empty() || names.count(tag) != 0;
}

namespace {

// Wrye Bash's renames of old tag names (the replacements of one name in this order) and the tags it dropped altogether. A description's tags are put
// through them, and then through the list of tags the game knows, as Wrye Bash does when it reads a description.
struct Alias {
    const char* from;
    std::vector<const char*> to;
};
const std::vector<Alias>& Aliases() {
    static const std::vector<Alias> a = {
        {"Actors.Factions", {"Actors.Factions.Add", "Actors.Factions.Change", "Actors.Factions.Remove"}},
        {"Actors.Perks.Add", {"NPC.Perks.Add"}},
        {"Actors.Perks.Change", {"NPC.Perks.Change"}},
        {"Actors.Perks.Remove", {"NPC.Perks.Remove"}},
        {"Body-F", {"R.Body-F"}},
        {"Body-M", {"R.Body-M"}},
        {"Body-Size-F", {"R.Body-Size-F"}},
        {"Body-Size-M", {"R.Body-Size-M"}},
        {"C.GridFlags", {"C.ForceHideLand"}},
        {"Derel", {"Relations.Remove"}},
        {"Eyes", {"R.Eyes"}},
        {"Eyes-D", {"R.Eyes"}},
        {"Eyes-E", {"R.Eyes"}},
        {"Eyes-R", {"R.Eyes"}},
        {"Factions", {"Actors.Factions.Add", "Actors.Factions.Change", "Actors.Factions.Remove"}},
        {"Hair", {"R.Hair"}},
        {"Invent", {"Invent.Add", "Invent.Remove"}},
        {"InventOnly", {"IIM", "Invent.Add", "Invent.Remove"}},
        {"Npc.EyesOnly", {"NPC.Eyes"}},
        {"Npc.HairOnly", {"NPC.Hair"}},
        {"NpcFaces", {"NPC.Eyes", "NPC.Hair", "NPC.FaceGen"}},
        {"R.Relations", {"R.Relations.Add", "R.Relations.Change", "R.Relations.Remove"}},
        {"Relations", {"Relations.Add", "Relations.Change"}},
        {"Voice-F", {"R.Voice-F"}},
        {"Voice-M", {"R.Voice-M"}},
    };
    return a;
}

}  // namespace

ResolvedTags ResolveDescriptionTags(const std::vector<std::string>& written, const std::function<bool(const std::string&)>& known) {
    ResolvedTags out;
    auto have = [&](const std::string& t) {
        for (const auto& k : out.kept)
            if (!k.split && k.tag == t) return true;
        return false;
    };
    auto keep = [&](const std::string& t, const std::string& from) {
        if (!have(t)) out.kept.push_back({t, from, false});
    };
    for (const auto& t : written) {
        if (t == "Merge" || t == "ScriptContents") {
            out.dropped.push_back({t, "removed by Wrye Bash"});
            out.deprecated.push_back(t);
            continue;
        }
        const Alias* alias = nullptr;
        for (const auto& a : Aliases())
            if (t == a.from) alias = &a;
        if (alias && alias->to.size() > 1) {  // split into several tags: scanned for, not carried forward
            bool again = false;
            for (const auto& s : out.splits) again = again || s.from == t;
            if (again) continue;
            SplitTag st;
            st.from = t;
            for (const char* r : alias->to) {
                st.successors.push_back(r);
                if (known(r)) st.known.push_back(r);
                else out.dropped.push_back({std::string(r) + " (from " + t + ")", "unknown tag"});
            }
            out.splits.push_back(st);
            out.kept.push_back({"", t, true});
        } else if (alias) {  // one successor: a rename
            const char* r = alias->to[0];
            if (known(r)) keep(r, t);
            else out.dropped.push_back({std::string(r) + " (from " + t + ")", "unknown tag"});
        } else if (known(t)) {
            keep(t, "");
        } else {
            out.dropped.push_back({t, "unknown tag"});
        }
    }
    return out;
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
                // one or more characters before the first '}', then another '}' (an empty body is no block)
                if (close != std::string::npos && close > p && close + 1 < d.size() && d[close + 1] == '}') {
                    out.present = true;
                    out.block = d.substr(at, close + 2 - at);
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
        at += 1;  // a block may start inside a run of braces: {{{BASH:X}}
    }
    return out;
}

SkipInfo ClassifyHeader(const std::string& fileName, const std::string& author, const std::string& description, bool includeBethesda) {
    SkipInfo info;
    if (!includeBethesda && IsBethesdaPlugin(fileName)) {
        info.reason = "bethesda plugin";
        return info;
    }
    if (author == "BASHED PATCH") {  // exact, as Wrye Bash tests it
        info.reason = "bashed patch";
        return info;
    }
    if (LooksLikeBashedPatchName(fileName)) info.note = "named like a Bashed Patch but its author is \"" + author + "\": scanned";
    const DescriptionTags dt = ParseDescriptionTags(description);
    if (dt.present) {
        info.reason = "tags in description";
        info.tags = dt.tags;
        info.block = dt.block;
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
