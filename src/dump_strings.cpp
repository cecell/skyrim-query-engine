#include "dump_strings.h"
#include "side_files.h"

#include "platform/platform.h"
#include "platform/fs.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <thread>
#include <unordered_map>

#include "pattern_value.h"
#include "plugin.h"
#include "string_tables.h"

namespace skqe {

namespace {

std::string Utf8Of(const std::wstring& w) {
    return platform::ToUtf8(w);
}

// UTF-8 -> code points; a byte that is not part of a valid sequence counts as one character.
std::vector<uint32_t> Decode(const std::string& s) {
    std::vector<uint32_t> out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size();) {
        const uint8_t c = static_cast<uint8_t>(s[i]);
        size_t len = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 1;
        if (i + len > s.size()) len = 1;
        uint32_t cp = len == 1 ? c : len == 2 ? c & 0x1F : len == 3 ? c & 0x0F : c & 0x07;
        bool ok = true;
        for (size_t k = 1; k < len; ++k) {
            const uint8_t cc = static_cast<uint8_t>(s[i + k]);
            if ((cc & 0xC0) != 0x80) {
                ok = false;
                break;
            }
            cp = cp << 6 | (cc & 0x3F);
        }
        if (!ok) {
            len = 1;
            cp = c;
        }
        out.push_back(cp);
        i += len;
    }
    return out;
}

// Whether the edit distance of a and b is at most k; the distance when it is (else k + 1). Banded.
int BoundedDistance(const std::vector<uint32_t>& a, const std::vector<uint32_t>& b, int k) {
    const int la = static_cast<int>(a.size()), lb = static_cast<int>(b.size());
    if (std::abs(la - lb) > k) return k + 1;
    thread_local std::vector<int> prev, cur;
    const int big = k + 1;
    prev.assign(static_cast<size_t>(lb) + 1, big);
    cur.assign(static_cast<size_t>(lb) + 1, big);
    for (int j = 0; j <= std::min(lb, k); ++j) prev[static_cast<size_t>(j)] = j;
    for (int i = 1; i <= la; ++i) {
        const int lo = std::max(1, i - k), hi = std::min(lb, i + k);
        std::fill(cur.begin(), cur.end(), big);
        if (i - k <= 0) cur[0] = i;
        int rowMin = i - k <= 0 ? cur[0] : big;
        for (int j = lo; j <= hi; ++j) {
            int v = prev[static_cast<size_t>(j - 1)] + (a[static_cast<size_t>(i - 1)] == b[static_cast<size_t>(j - 1)] ? 0 : 1);
            v = std::min(v, prev[static_cast<size_t>(j)] + 1);
            v = std::min(v, cur[static_cast<size_t>(j - 1)] + 1);
            v = std::min(v, big);
            cur[static_cast<size_t>(j)] = v;
            rowMin = std::min(rowMin, v);
        }
        if (rowMin > k) return k + 1;
        std::swap(prev, cur);
    }
    return std::min(prev[static_cast<size_t>(lb)], k + 1);
}

// The most edits two texts may be apart (the longer one has `longer` characters) and still have the ratio.
int MaxDistance(double threshold, size_t longer) {
    return static_cast<int>(std::floor((1.0 - threshold) * static_cast<double>(longer) + 1e-9));
}

constexpr int kHist = 64;

void Histogram(const std::vector<uint32_t>& cp, uint8_t* out) {
    int counts[kHist] = {0};
    for (uint32_t c : cp) ++counts[(c * 2654435761u >> 7) % kHist];
    for (int i = 0; i < kHist; ++i) out[i] = static_cast<uint8_t>(std::min(counts[i], 255));
}

bool ParseLString(const std::string& s, uint32_t* id) {
    if (s.size() != 20 || s.rfind("[LSTRING:0x", 0) != 0 || s[19] != ']') return false;
    uint32_t v = 0;
    for (size_t i = 11; i < 19; ++i) {
        const char c = s[i];
        const int d = c >= '0' && c <= '9' ? c - '0' : c >= 'A' && c <= 'F' ? c - 'A' + 10 : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
        if (d < 0) return false;
        v = v << 4 | static_cast<uint32_t>(d);
    }
    *id = v;
    return true;
}

std::string QuotedKey(const std::string& s) {
    std::string out;
    WriteJson(Value::Str(s), &out);
    return out;
}

struct Occurrence {
    std::string form, field;
    uint32_t plugin;
};

struct FormEntry {
    std::string key, type, edid;
    std::vector<std::pair<std::string, std::string>> fields;  // field path -> text, in record order
};

bool WriteFile(const std::filesystem::path& path, const std::string& bytes, std::string* error) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out || !out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()))) {
        *error = "cannot write " + Utf8Of(path.wstring());
        return false;
    }
    return true;
}

}  // namespace

std::vector<std::pair<std::string, std::string>> LocalizedFields(const PatternCatalog& catalog) {
    std::vector<std::pair<std::string, std::string>> out;
    for (const std::string& key : catalog.Keys()) {
        const size_t dot = key.find('.');
        if (dot == std::string::npos) continue;
        const std::string cls = catalog.LstringClass(key.substr(0, dot), key.substr(dot + 1));
        if (!cls.empty()) out.emplace_back(key, cls);
    }
    return out;
}

LocalizedFieldReader::LocalizedFieldReader(const PatternCatalog& catalog) : sigs_{"EDID", "EPFT"} {
    for (const auto& [key, cls] : LocalizedFields(catalog)) {
        const size_t dot = key.find('.');
        byType_[key.substr(0, dot)][key.substr(dot + 1)] = cls;
        sigs_.insert(key.substr(dot + 1));
    }
}

void LocalizedFieldReader::Read(const Plugin& plug, const Record& r, std::vector<LocalizedFieldText>* out,
                                std::string* edid) const {
    out->clear();
    edid->clear();
    auto ty = byType_.find(r.type);
    if (ty == byType_.end()) return;
    const auto& mine = ty->second;
    const Plugin::SigFilter wanted = [&](const std::string& s) { return sigs_.count(s) != 0; };
    const std::vector<Field> fields = plug.Fields(r, nullptr, &wanted);
    std::map<std::string, int> total, seen;
    for (const Field& f : fields)
        if (mine.count(f.sig)) ++total[f.sig];
    int64_t epft = -1;
    for (const Field& f : fields) {
        if (f.sig == "EDID") {
            if (f.value.IsString()) *edid = f.value.AsString();
            continue;
        }
        if (f.sig == "EPFT") {
            if (const Value* t = f.value.Find("type")) epft = t->AsInt();
            if (!mine.count("EPFT")) continue;
        }
        auto cls = mine.find(f.sig);
        if (cls == mine.end()) continue;
        const int index = seen[f.sig]++;
        if (!f.decoded || !f.value.IsString()) continue;
        LocalizedFieldText t;
        t.type = r.type;
        t.sig = f.sig;
        t.cls = cls->second;
        t.index = index;
        t.total = total[f.sig];
        const std::string& s = f.value.AsString();
        if (plug.localized()) {
            if (!ParseLString(s, &t.id)) continue;  // text of a union arm that is not a localized string
            if (t.id == 0) continue;
            t.lstring = true;
        } else {
            // A union that holds a localized string in one arm only: the arm is the entry's function type.
            if (r.type == "PERK" && f.sig == "EPF2" && epft == 6) continue;
            if (r.type == "PERK" && f.sig == "EPFD" && epft != 7) continue;
            t.text = s;
        }
        out->push_back(std::move(t));
    }
}

bool CheckDumpStringsFlags(const DumpStringsOptions& opt, const std::string& flagsUsed, std::string* message,
                           std::string* note) {
    note->clear();
    message->clear();
    if (!opt.byForm && !opt.byString) {
        *message = "nothing to write with " + flagsUsed +
                   ".\n  --no-by-form   leaves out <name>.strings_by_form.json (each form's texts)\n"
                   "  --no-by-string leaves out <name>.strings.json (each distinct text once, numbered), whatever else is asked of it\n"
                   "Drop one of them. (--no-forms and --no-similar only thin out <name>.strings.json; they never remove it.)";
        return false;
    }
    if (opt.byString && !opt.forms && !opt.similar)
        *note = "note: with --no-forms and --no-similar the by-string file (<name>.strings.json) holds only the numbered texts; "
                "--no-by-string leaves it out entirely.";
    return true;
}

double TextSimilarity(const std::string& a, const std::string& b) {
    const auto ca = Decode(a), cb = Decode(b);
    const size_t longer = std::max(ca.size(), cb.size());
    if (longer == 0) return 1.0;
    const int d = BoundedDistance(ca, cb, static_cast<int>(longer));
    return 1.0 - static_cast<double>(d) / static_cast<double>(longer);
}

std::vector<std::vector<uint32_t>> SimilarTexts(const std::vector<std::string>& texts, double threshold, int threads,
                                                int64_t* pairsOut) {
    const size_t n = texts.size();
    std::vector<std::vector<uint32_t>> result(n);
    if (pairsOut) *pairsOut = 0;
    if (n < 2) return result;
    std::vector<std::vector<uint32_t>> cps(n);
    std::vector<uint8_t> hist(n * kHist);
    for (size_t i = 0; i < n; ++i) {
        cps[i] = Decode(texts[i]);
        Histogram(cps[i], &hist[i * kHist]);
    }
    std::vector<uint32_t> order(n);
    for (size_t i = 0; i < n; ++i) order[i] = static_cast<uint32_t>(i);
    std::stable_sort(order.begin(), order.end(), [&](uint32_t x, uint32_t y) { return cps[x].size() < cps[y].size(); });
    int nt = threads > 0 ? threads : static_cast<int>(std::thread::hardware_concurrency());
    nt = std::max(1, std::min(nt, 16));
    std::atomic<size_t> next{0};
    std::vector<std::vector<std::pair<uint32_t, uint32_t>>> found(static_cast<size_t>(nt));
    auto work = [&](int t) {
        auto& mine = found[static_cast<size_t>(t)];
        for (;;) {
            const size_t p = next.fetch_add(1);
            if (p >= n) break;
            const uint32_t i = order[p];
            const size_t la = cps[i].size();
            for (size_t q = p + 1; q < n; ++q) {
                const uint32_t j = order[q];
                const size_t lb = cps[j].size();  // >= la
                const int k = MaxDistance(threshold, lb);
                if (static_cast<int>(lb - la) > k) break;  // the gap grows at least as fast as the allowance
                if (k <= 0) continue;  // distinct texts are at distance >= 1
                const uint8_t* ha = &hist[static_cast<size_t>(i) * kHist];
                const uint8_t* hb = &hist[static_cast<size_t>(j) * kHist];
                int l1 = 0;
                for (int c = 0; c < kHist; ++c) l1 += std::abs(static_cast<int>(ha[c]) - static_cast<int>(hb[c]));
                if (l1 > 2 * k) continue;
                if (BoundedDistance(cps[i], cps[j], k) <= k) mine.emplace_back(i, j);
            }
        }
    };
    std::vector<std::thread> pool;
    for (int t = 1; t < nt; ++t) pool.emplace_back(work, t);
    work(0);
    for (auto& th : pool) th.join();
    int64_t pairs = 0;
    for (const auto& v : found)
        for (const auto& pr : v) {
            result[pr.first].push_back(pr.second);
            result[pr.second].push_back(pr.first);
            ++pairs;
        }
    for (auto& r : result) std::sort(r.begin(), r.end());
    if (pairsOut) *pairsOut = pairs;
    return result;
}

DumpStringsResult DumpStrings(const DumpStringsOptions& opt, const PatternCatalog& catalog) {
    using Clock = std::chrono::steady_clock;
    DumpStringsResult res;
    if (opt.plugins.empty()) {
        res.error = "no plugin given";
        return res;
    }
    if (!(opt.similarity > 0.0 && opt.similarity <= 1.0)) {
        res.error = "--similarity must be above 0 and at most 1";
        return res;
    }
    const LocalizedFieldReader reader(catalog);
    std::vector<LocalizedFieldText> found;

    std::vector<FormEntry> formEntries;
    std::unordered_map<std::string, size_t> formIndex;
    std::vector<std::string> texts;
    std::unordered_map<std::string, uint32_t> textIndex;
    std::vector<std::vector<Occurrence>> occurrences;
    const bool several = opt.plugins.size() > 1;

    const auto t0 = Clock::now();
    for (uint32_t pi = 0; pi < opt.plugins.size(); ++pi) {
        const std::wstring& path = opt.plugins[pi];
        std::string err;
        auto plug = Plugin::Open(path, catalog, &err, "none-no-such-language");  // leaves each string ID as it is
        if (!plug) {
            res.error = Utf8Of(path) + ": " + err;
            return res;
        }
        ++res.plugins;
        StringTables st;
        if (plug->localized()) {
            std::filesystem::path abs = skqe::pfs::absolute(path);
            std::wstring dir = abs.parent_path().wstring();
            if (!dir.empty() && dir.back() != L'\\') dir += platform::kSep;
            st.Load(dir, plug->name().substr(0, plug->name().find_last_of('.')), opt.language);
            if (!st.anyFound())
                res.notes.push_back("note: " + plug->name() + " is localized but has no " + opt.language +
                                    " string tables beside it or in its archive; its texts cannot be read");
        }
        for (const Record& r : plug->records()) {
            if (!reader.Handles(r.type)) continue;
            std::string edid;
            reader.Read(*plug, r, &found, &edid);
            FormEntry entry;
            for (const LocalizedFieldText& lf : found) {
                std::string text;
                if (lf.lstring) {
                    const std::string* t = st.Find(lf.id, lf.cls);
                    if (!t) {
                        ++res.unresolved;
                        continue;
                    }
                    text = *t;
                } else {
                    text = lf.text;
                }
                if (text.empty()) continue;
                std::string field = r.type + "." + lf.sig;
                if (lf.total > 1) field += "[" + std::to_string(lf.index) + "]";
                ++res.fields;
                const std::string form = plug->FormKey(r.formId);
                entry.fields.emplace_back(field, text);
                if (opt.byString) {
                    auto it = textIndex.find(text);
                    uint32_t n;
                    if (it == textIndex.end()) {
                        n = static_cast<uint32_t>(texts.size());
                        textIndex.emplace(text, n);
                        texts.push_back(text);
                        occurrences.emplace_back();
                    } else {
                        n = it->second;
                    }
                    if (opt.forms) occurrences[n].push_back({form, field, pi});
                }
            }
            if (entry.fields.empty()) continue;
            entry.key = plug->FormKey(r.formId);
            entry.type = r.type;
            entry.edid = edid;
            auto it = formIndex.find(entry.key);
            if (it == formIndex.end()) {
                formIndex.emplace(entry.key, formEntries.size());
                formEntries.push_back(std::move(entry));
            } else {  // the same form in a later plugin: its fields replace this one's
                FormEntry& old = formEntries[it->second];
                if (!entry.edid.empty()) old.edid = entry.edid;
                for (auto& fv : entry.fields) {
                    bool replaced = false;
                    for (auto& o : old.fields)
                        if (o.first == fv.first) {
                            o.second = fv.second;
                            replaced = true;
                            break;
                        }
                    if (!replaced) old.fields.push_back(std::move(fv));
                }
            }
        }
    }
    res.forms = static_cast<int64_t>(formEntries.size());
    res.distinct = static_cast<int64_t>(texts.size());
    res.readSeconds = std::chrono::duration<double>(Clock::now() - t0).count();
    if (res.unresolved)
        res.notes.push_back("note: " + std::to_string(res.unresolved) +
                            " localized fields name a string ID that no table holds; they are left out");

    std::vector<std::vector<uint32_t>> similar;
    if (opt.byString && opt.similar) {
        const auto t1 = Clock::now();
        similar = SimilarTexts(texts, opt.similarity, opt.threads, &res.similarPairs);
        res.similarSeconds = std::chrono::duration<double>(Clock::now() - t1).count();
    }

    // Output.
    const auto t2 = Clock::now();
    std::filesystem::path dir = opt.outDir.empty() ? skqe::pfs::absolute(opt.plugins[0]).parent_path() : std::filesystem::path(opt.outDir);
    std::error_code ec;
    skqe::pfs::create_directories(dir, ec);
    std::string base = opt.name;
    if (base.empty()) {
        base = Utf8Of(std::filesystem::path(opt.plugins[0]).stem().wstring());
        if (several) base += "_and_" + std::to_string(opt.plugins.size() - 1) + "_more";
    }
    const std::wstring wbase = platform::FromUtf8(base.c_str());
    // Both files are named after the plugin: an existing one is replaced only when it is an earlier dump.
    {
        std::vector<std::wstring> inputs(opt.plugins.begin(), opt.plugins.end());
        // What this command writes: an empty object, or a first entry in its own shape on the second line.
        const auto none = [](const std::string& head) { return head.empty() || head == "{\n}\n" || head == "{\n\n}\n"; };
        const auto second = [](const std::string& head) {
            return head.compare(0, 2, "{\n") == 0 ? head.substr(2, 512) : std::string();
        };
        std::string why;
        if (opt.byForm && !MayWriteSideFile((dir / (wbase + L".strings_by_form.json")).wstring(), inputs, [&](const std::string& head) {
                const std::string l = second(head);
                return none(head) || (l.compare(0, 1, "\"") == 0 && l.find(":{\"type\":") != std::string::npos);
            }, &why, "give another --name or --out-dir, or move it away")) {
            res.error = why + ". Nothing was written";
            return res;
        }
        if (opt.byString && !MayWriteSideFile((dir / (wbase + L".strings.json")).wstring(), inputs, [&](const std::string& head) {
                const std::string l = second(head);
                return none(head) || l.compare(0, 12, "\"1\":{\"text\":") == 0;
            }, &why, "give another --name or --out-dir, or move it away")) {
            res.error = why + ". Nothing was written";
            return res;
        }
    }
    if (opt.byForm) {
        std::string out = "{\n";
        bool first = true;
        for (const FormEntry& e : formEntries) {
            Value v = Value::Map();
            v.Set("type", Value::Str(e.type));
            v.Set("edid", Value::Str(e.edid));
            Value f = Value::Map();
            for (const auto& fv : e.fields) f.Set(fv.first, Value::Str(fv.second));
            v.Set("fields", std::move(f));
            if (!first) out += ",\n";
            first = false;
            out += QuotedKey(e.key) + ":";
            WriteJson(v, &out);
        }
        out += "\n}\n";
        const auto p = dir / (wbase + L".strings_by_form.json");
        if (!WriteFile(p, out, &res.error)) return res;
        res.written.push_back(p.wstring());
        res.byFormBytes = static_cast<int64_t>(out.size());
    }
    if (opt.byString) {
        std::string out = "{\n";
        for (size_t i = 0; i < texts.size(); ++i) {
            Value v = Value::Map();
            v.Set("text", Value::Str(texts[i]));
            if (opt.forms) {
                Value fl = Value::List();
                for (const Occurrence& o : occurrences[i]) {
                    Value e = Value::Map();
                    e.Set("form", Value::Str(o.form));
                    e.Set("field", Value::Str(o.field));
                    if (several) e.Set("plugin", Value::Str(Utf8Of(std::filesystem::path(opt.plugins[o.plugin]).filename().wstring())));
                    fl.Items().push_back(std::move(e));
                }
                v.Set("forms", std::move(fl));
            }
            if (opt.similar) {
                Value sl = Value::List();
                for (uint32_t j : similar[i]) sl.Items().push_back(Value::Int(static_cast<int64_t>(j) + 1));
                v.Set("similar", std::move(sl));
            }
            if (i) out += ",\n";
            out += "\"" + std::to_string(i + 1) + "\":";
            WriteJson(v, &out);
        }
        out += texts.empty() ? "}\n" : "\n}\n";
        const auto p = dir / (wbase + L".strings.json");
        if (!WriteFile(p, out, &res.error)) return res;
        res.written.push_back(p.wstring());
        res.byStringBytes = static_cast<int64_t>(out.size());
    }
    res.writeSeconds = std::chrono::duration<double>(Clock::now() - t2).count();
    return res;
}

}  // namespace skqe
