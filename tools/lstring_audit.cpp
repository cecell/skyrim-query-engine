// lstring_audit: which fields of a set of plugins hold localized strings, and whether every string of their
// .STRINGS / .DLSTRINGS / .ILSTRINGS tables is reached by one of them.
//
//   lstring_audit --data <Data folder> --patterns patterns.json --csv out.csv [--language-all]
//
// The plugins are a game Data folder's five Bethesda masters and the Skyrim.ccc plugins (what skqe corpus build
// --reference indexes). Each is opened with no language, so every localized field keeps its string ID, and the
// IDs are then checked off against the tables of every game language that exists.
#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "corpus.h"
#include "plugin.h"
#include "strings.h"

using namespace skqe;

static std::string U8(const std::wstring& w) {
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<size_t>(n > 0 ? n - 1 : 0), '\0');
    if (n > 1) WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, s.data(), n, nullptr, nullptr);
    return s;
}

static std::wstring W(const std::string& s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    std::wstring w(static_cast<size_t>(n > 0 ? n - 1 : 0), L'\0');
    if (n > 1) MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, w.data(), n);
    return w;
}

struct PathStat {
    std::set<std::string> plugins;
    std::set<std::pair<std::string, uint32_t>> records;  // plugin, formId
    int64_t occurrences = 0;
};

static void CollectIds(const Value& v, std::vector<uint32_t>* out) {
    if (v.IsString()) {
        const std::string& s = v.AsString();
        if (s.size() == 20 && s.rfind("[LSTRING:0x", 0) == 0) {
            out->push_back(static_cast<uint32_t>(strtoul(s.c_str() + 11, nullptr, 16)));
        }
    } else if (v.kind() == Value::Kind::List) {
        for (const auto& it : v.Items()) CollectIds(it, out);
    } else if (v.kind() == Value::Kind::Map) {
        for (const auto& m : v.Members()) CollectIds(m.second, out);
    }
}

int main(int argc, char** argv) {
    std::wstring data, emptyIn;
    std::string patternsPath, csvPath;
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "--data" && i + 1 < argc) data = W(argv[++i]);
        else if (a == "--empty-dir" && i + 1 < argc) emptyIn = W(argv[++i]);
        else if (a == "--patterns" && i + 1 < argc) patternsPath = argv[++i];
        else if (a == "--csv" && i + 1 < argc) csvPath = argv[++i];
    }
    if (data.empty() || patternsPath.empty()) {
        fprintf(stderr, "usage: lstring_audit --data <Data> --patterns patterns.json [--csv out.csv]\n");
        return 2;
    }
    if (data.back() != L'\\' && data.back() != L'/') data += L'\\';
    std::ifstream pf(patternsPath, std::ios::binary);
    std::stringstream ss;
    ss << pf.rdbuf();
    PatternCatalog cat;
    std::string err;
    if (!cat.Load(ss.str(), &err)) {
        fprintf(stderr, "patterns: %s\n", err.c_str());
        return 2;
    }
    std::vector<CorpusFile> files;
    if (!CorpusListFiles(emptyIn, data, true, &files, &err)) {
        fprintf(stderr, "list: %s\n", err.c_str());
        return 2;
    }
    printf("%zu plugins\n", files.size());

    std::map<std::string, PathStat> stats;                 // "RT.FS" -> seen
    std::map<std::string, std::string> pathClass;          // "RT.FS" -> catalog table
    std::map<std::string, int> idClassMismatch;            // "RT.FS" -> IDs found only in another table
    int64_t grandTotal[3] = {0, 0, 0}, grandHit[3] = {0, 0, 0};
    int nonLocalized = 0;
    // plugin, table -> id -> languages whose table holds it though no field reaches it
    std::map<std::pair<std::string, int>, std::map<uint32_t, std::string>> leftAll;
    std::map<std::string, std::string> leftPath;  // plugin -> path, for the raw scan

    for (const auto& f : files) {
        std::string e;
        auto plug = Plugin::Open(f.path, cat, &e, "none-no-such-language");
        if (!plug) {
            printf("%s: cannot open: %s\n", f.relPath.c_str(), e.c_str());
            continue;
        }
        const std::string name = f.relPath;
        std::string base = name.substr(0, name.rfind('.'));
        if (!plug->localized()) {
            ++nonLocalized;
            printf("%s: NOT localized\n", name.c_str());
        }
        // Referenced IDs by field class: id -> set of table classes (0..2) the referencing fields name.
        std::unordered_map<uint32_t, int> ref;  // id -> bit mask of classes of the referencing fields
        for (const auto& r : plug->records()) {
            if (r.type == "TES4") continue;
            auto fields = plug->Fields(r);
            for (const auto& fld : fields) {
                std::vector<uint32_t> ids;
                CollectIds(fld.value, &ids);
                if (ids.empty()) continue;
                std::string key = r.type + "." + fld.sig;
                std::string cls = cat.LstringClass(r.type, fld.sig);
                if (cls.empty()) cls = "?";
                pathClass[key] = cls;
                const int ci = cls == "dlstrings" ? 1 : cls == "ilstrings" ? 2 : 0;
                bool any = false;
                for (uint32_t id : ids) {
                    if (id == 0) continue;
                    any = true;
                    ref[id] |= 1 << ci;
                    ++stats[key].occurrences;
                }
                if (any) {
                    stats[key].plugins.insert(name);
                    stats[key].records.insert({name, r.formId});
                }
            }
        }
        // Check the tables of every language.
        for (const char* lang : kGameLanguages) {
            StringTables st;
            st.Load(f.path.substr(0, f.path.find_last_of(L"\\/") + 1), base, lang);
            if (!st.anyFound()) continue;
            std::string line = name + " [" + lang + "]";
            std::vector<uint32_t> left[3];
            size_t total[3] = {0, 0, 0}, covered[3] = {0, 0, 0}, wrongTable[3] = {0, 0, 0};
            for (int c = 0; c < 3; ++c) {
                for (const auto& [id, text] : st.file(c).raw) {
                    (void)text;
                    ++total[c];
                    auto it = ref.find(id);
                    if (it == ref.end()) left[c].push_back(id);
                    else {
                        ++covered[c];
                        if (!(it->second & (1 << c))) ++wrongTable[c];
                    }
                }
                grandTotal[c] += static_cast<int64_t>(total[c]);
                grandHit[c] += static_cast<int64_t>(covered[c]);
            }
            char buf[400];
            snprintf(buf, sizeof(buf), "  STRINGS %zu/%zu  DLSTRINGS %zu/%zu  ILSTRINGS %zu/%zu  (reached through a field of another table: %zu %zu %zu)",
                     covered[0], total[0], covered[1], total[1], covered[2], total[2], wrongTable[0], wrongTable[1], wrongTable[2]);
            printf("%s%s\n", line.c_str(), buf);
            for (int c = 0; c < 3; ++c)
                if (!left[c].empty()) {
                    std::sort(left[c].begin(), left[c].end());
                    for (uint32_t id : left[c]) leftAll[{name, c}][id] += std::string(lang) + " ";
                    leftPath[name] = U8(f.path);
                    printf("    unreferenced %s: %zu:", StringsExt(c), left[c].size());
                    for (size_t i = 0; i < left[c].size() && i < 12; ++i) printf(" %u", left[c][i]);
                    printf("\n");
                }
        }
    }
    // Where do the unreferenced IDs occur in the plugins' bytes at all?
    for (const auto& [key, ids] : leftAll) {
        std::string e;
        auto plug = Plugin::Open(W(leftPath[key.first]), cat, &e, "none-no-such-language");
        if (!plug) continue;
        std::unordered_map<uint32_t, std::vector<std::string>> hits;
        for (const auto& r : plug->records()) {
            if (r.type == "TES4") continue;
            std::vector<Plugin::RawSub> subs;
            if (!plug->RawSubrecords(r, &subs)) continue;
            for (const auto& sb : subs)
                for (size_t o = 0; o + 4 <= sb.bytes.size(); ++o) {
                    uint32_t v = sb.bytes[o] | sb.bytes[o + 1] << 8 | sb.bytes[o + 2] << 16 | static_cast<uint32_t>(sb.bytes[o + 3]) << 24;
                    if (ids.count(v)) {
                        char b[64];
                        snprintf(b, sizeof(b), "%s.%s+%zu", r.type.c_str(), sb.sig.c_str(), o);
                        auto& h = hits[v];
                        const bool strong = !cat.LstringClass(r.type, sb.sig).empty() || (o == 0 && sb.bytes.size() == 4);
                        if (strong) { auto sb2 = std::string("STRONG:") + b; h.push_back(sb2); } else if (h.size() < 3) h.push_back(b);
                    }
                }
        }
        printf("LEFT %s %s: %zu ids\n", key.first.c_str(), StringsExt(key.second), ids.size());
        StringTables en;
        {
            const std::wstring wp = W(leftPath[key.first]);
            en.Load(wp.substr(0, wp.find_last_of(L"\\/") + 1), key.first.substr(0, key.first.rfind('.')), "english");
        }
        for (const auto& [id, langs] : ids) {
            auto h = hits.find(id);
            std::string where;
            if (h != hits.end()) for (auto& x : h->second) where += x + " ";
            const std::string* txt = en.FindOwn(id, key.second == 1 ? "dlstrings" : key.second == 2 ? "ilstrings" : "strings");
            printf("  id %u langs: %sbytes-at: %s%s%s\n", id, langs.c_str(), where.empty() ? "(nowhere)" : where.c_str(),
                   txt ? " | en: " : "", txt ? txt->substr(0, 70).c_str() : "");
        }
    }
    printf("TOTAL (all languages) STRINGS %lld/%lld  DLSTRINGS %lld/%lld  ILSTRINGS %lld/%lld; non-localized plugins: %d\n",
           static_cast<long long>(grandHit[0]), static_cast<long long>(grandTotal[0]), static_cast<long long>(grandHit[1]),
           static_cast<long long>(grandTotal[1]), static_cast<long long>(grandHit[2]), static_cast<long long>(grandTotal[2]),
           nonLocalized);

    if (!csvPath.empty()) {
        std::ofstream out(csvPath, std::ios::binary);
        out << "path,table,plugins,records,occurrences\n";
        // Every catalog field too (seen in 0 plugins when it never occurs).
        std::set<std::string> keys;
        for (const auto& k : cat.Keys()) {
            size_t dot = k.find('.');
            if (dot != std::string::npos && !cat.LstringClass(k.substr(0, dot), k.substr(dot + 1)).empty()) keys.insert(k);
        }
        for (const auto& s : stats) keys.insert(s.first);
        for (const auto& k : keys) {
            size_t dot = k.find('.');
            std::string cls = cat.LstringClass(k.substr(0, dot), k.substr(dot + 1));
            auto it = stats.find(k);
            out << k << ',' << (cls.empty() ? "?" : cls) << ',' << (it == stats.end() ? 0 : it->second.plugins.size()) << ','
                << (it == stats.end() ? 0 : it->second.records.size()) << ',' << (it == stats.end() ? 0 : it->second.occurrences)
                << "\n";
        }
    }
    return 0;
}
