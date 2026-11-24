#include "bash_tags_run.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <thread>

#include "bash_tags.h"
#include "db_build.h"
#include "plugin_skip.h"
#include "profile.h"
#include "staging_find.h"

namespace skqe::profile {

namespace fs = std::filesystem;

namespace {

std::wstring Widen(const std::string& s) {
    if (s.empty()) return {};
    for (UINT cp : {static_cast<UINT>(CP_UTF8), static_cast<UINT>(CP_ACP)}) {
        const DWORD flags = cp == CP_UTF8 ? MB_ERR_INVALID_CHARS : 0;
        const int n = MultiByteToWideChar(cp, flags, s.data(), static_cast<int>(s.size()), nullptr, 0);
        if (n <= 0) continue;
        std::wstring w(static_cast<size_t>(n), L'\0');
        MultiByteToWideChar(cp, flags, s.data(), static_cast<int>(s.size()), w.data(), n);
        return w;
    }
    return {};
}

std::string Narrow(const std::wstring& w) {
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

std::wstring LowerW(std::wstring s) {
    for (auto& c : s) c = static_cast<wchar_t>(towlower(c));
    return s;
}

std::wstring Trim(const std::wstring& s) {
    size_t a = 0, b = s.size();
    while (a < b && iswspace(s[a])) ++a;
    while (b > a && iswspace(s[b - 1])) --b;
    return s.substr(a, b - a);
}

bool IsPathItem(const std::wstring& s) { return s.find_first_of(L"\\/:") != std::wstring::npos; }

bool ExistsFile(const std::wstring& p) {
    std::error_code ec;
    return fs::is_regular_file(p, ec);
}

// The lines of a text file: a UTF-8 BOM skipped, CR LF dropped. False when it cannot be read.
bool ReadAllLines(const std::wstring& path, std::vector<std::wstring>* lines) {
    std::ifstream f(fs::path(path), std::ios::binary);
    if (!f) return false;
    std::string line;
    bool first = true;
    while (std::getline(f, line)) {
        if (first && line.size() >= 3 && static_cast<uint8_t>(line[0]) == 0xEF && static_cast<uint8_t>(line[1]) == 0xBB &&
            static_cast<uint8_t>(line[2]) == 0xBF)
            line.erase(0, 3);
        first = false;
        while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.pop_back();
        lines->push_back(Widen(line));
    }
    return true;
}

struct Item {
    std::wstring text;  // as written (without the star)
    bool active = true;
};

// The plugin items of a plugins.txt layout file, in file order.
bool ReadTxtItems(const std::wstring& path, std::vector<Item>* items, std::string* error) {
    std::vector<std::wstring> lines;
    if (!ReadAllLines(path, &lines)) {
        *error = "cannot read " + Narrow(path);
        return false;
    }
    for (auto l : lines) {
        l = Trim(l);
        if (l.empty() || l[0] == L'#') continue;
        Item it;
        if (l[0] == L'*') {
            l = Trim(l.substr(1));
            it.active = true;
        } else {
            it.active = false;
        }
        if (l.empty()) continue;
        it.text = l;
        items->push_back(it);
    }
    return true;
}

bool SameContent(const std::wstring& a, const std::wstring& b) {
    std::error_code ec;
    if (fs::equivalent(a, b, ec)) return true;
    if (fs::file_size(a, ec) != fs::file_size(b, ec)) return false;
    std::ifstream fa(fs::path(a), std::ios::binary), fb(fs::path(b), std::ios::binary);
    static thread_local char x[65536], y[65536];
    while (fa && fb) {
        fa.read(x, sizeof(x));
        fb.read(y, sizeof(y));
        if (fa.gcount() != fb.gcount() || memcmp(x, y, static_cast<size_t>(fa.gcount())) != 0) return false;
    }
    return true;
}

// Scans a plugin for only some tags (the successors of the split old names of a description): fills *found with the tag rows (evidence kept, rule pointers
// cleared). False with *err when it cannot be done (no tag table, the plugin could not be read).
using SplitScan = std::function<bool(const std::wstring& path, const std::set<std::string>& tags, std::vector<TagRow>* found, std::string* err)>;

// The profile of a plugin that is not scanned: its name, path and size, the reason, and for "tags in description" the author's tags as Wrye
// Bash resolves them (one-to-one renames applied, removed and unknown names left out) and, for the names Wrye Bash split into several tags, the
// successors that a scan of the plugin finds (`scan`; those names are not carried forward and the author's description does not decide them).
// The evidence of a kept tag says what it was written as and shows the block; a dropped name is evidence only (Profile::possible, never a tag).
void FillSkipped(const std::wstring& path, const SkipInfo& si, const Options& opt, Profile* p, const SplitScan& scan) {
    *p = Profile();
    p->path = path;
    p->name = Narrow(fs::path(path).filename().wstring());
    std::error_code ec;
    const auto size = fs::file_size(path, ec);
    p->size = ec ? 0 : static_cast<uint64_t>(size);
    p->skipReason = si.reason;
    p->note = si.note;
    if (si.reason != "tags in description") return;
    p->tagSource = "description";
    // Judged by Wrye Bash's tag list for SSE, not by the table the run uses (an analyzer-mode or missing table changes nothing here).
    const ResolvedTags rt = ResolveDescriptionTags(si.tags, [](const std::string& t) { return IsWryeBashSseTag(t); });
    // What the scan looks for: the SSE successors of the split names that the author did not write himself (a current name written explicitly stays his).
    std::set<std::string> authors;
    for (const auto& k : rt.kept)
        if (!k.split) authors.insert(k.tag);
    std::set<std::string> want;
    for (const auto& st : rt.splits)
        for (const auto& t : st.known)
            if (!authors.count(t)) want.insert(t);
    std::vector<TagRow> foundRows;
    std::string scanError;
    bool scanned = true;
    if (!want.empty()) scanned = scan && scan(path, want, &foundRows, &scanError);
    if (!want.empty() && !scanned && scanError.empty()) scanError = "no bash tag table";
    std::map<std::string, const TagRow*> foundBy;
    for (const auto& r : foundRows) foundBy[r.tag] = &r;

    p->deprecatedTags = rt.deprecated;
    uint32_t order = 0;
    std::string renamed;
    std::set<std::string> emitted;
    for (const auto& k : rt.kept) {
        if (!k.split) {
            TagRow row;
            row.tag = k.tag;
            row.order = ++order;
            row.source = "description";
            row.evidence.push_back({"TES4 description", bashtags::Evidence{k.tag, "SNAM", k.from.empty() ? "author's tag" : "renamed from " + k.from, si.block, k.tag, false, nullptr}});
            p->tags.push_back(std::move(row));
            emitted.insert(k.tag);
            if (!k.from.empty()) {
                renamed += (renamed.empty() ? "" : "; ") + k.from + " -> " + k.tag;
                p->renamedTags.push_back({k.from, k.tag});
            }
            continue;
        }
        // A split name: the successors the scan found, in Wrye Bash's order, each once. Another split name that lists the same successor shares the row.
        const SplitTag* st = nullptr;
        for (const auto& x : rt.splits)
            if (x.from == k.from) st = &x;
        SplitRow sr;
        sr.from = st->from;
        sr.scanned = scanned;
        for (const auto& t : st->known) {
            if (authors.count(t)) continue;
            sr.successors.push_back(t);
            auto f = foundBy.find(t);
            if (f == foundBy.end()) continue;
            sr.found.push_back(t);
            if (emitted.count(t)) continue;
            std::string from = st->from;
            for (const auto& other : rt.splits)  // every split name that lists this tag
                if (other.from != st->from && std::find(other.known.begin(), other.known.end(), t) != other.known.end()) from += ", " + other.from;
            TagRow row = *f->second;
            row.order = ++order;
            row.source = "detected (split from " + from + ")";
            p->tags.push_back(std::move(row));
            emitted.insert(t);
        }
        if (sr.successors.empty()) sr.scanned = true;
        p->splits.push_back(std::move(sr));
    }
    std::string dropped;
    for (const auto& d : rt.dropped) {
        TagRow row;
        row.tag = d.name;
        row.evidence.push_back({"TES4 description", bashtags::Evidence{d.name, "SNAM", "dropped: " + d.why, si.block, "", true, nullptr}});
        p->possible.push_back(std::move(row));
        dropped += (dropped.empty() ? "" : ", ") + d.name + " (" + d.why + ")";
    }
    std::string splitText;
    for (const auto& sr : p->splits) {
        std::string list, found;
        for (const auto& t : sr.successors) list += (list.empty() ? "" : ", ") + t;
        for (const auto& t : sr.found) found += (found.empty() ? "" : ", ") + t;
        const std::string what = sr.successors.empty() ? "nothing to scan" : !sr.scanned ? "not scanned (" + scanError + ")" : (found.empty() ? "scanned, none found" : "scanned, found " + found);
        splitText += (splitText.empty() ? "" : "; ") + sr.from + " -> " + (list.empty() ? "no SSE tag left to scan" : list) + ": " + what;
        TagRow row;
        row.tag = sr.from;
        row.evidence.push_back({"TES4 description", bashtags::Evidence{sr.from, "SNAM", "split: not carried forward; " + what, si.block, list, true, nullptr}});
        p->possible.push_back(std::move(row));
    }
    std::string remark;
    auto add = [&](const std::string& t) { remark += (remark.empty() ? "" : "; ") + t; };
    if (!rt.deprecated.empty()) {
        std::string d;
        for (const auto& x : rt.deprecated) d += (d.empty() ? "" : ", ") + x;
        add("deprecated by Wrye Bash, not carried forward: " + d);
    }
    if (!splitText.empty()) add("split by Wrye Bash, not carried forward, the plugin is scanned for the successors: " + splitText);
    if (!renamed.empty()) add("renamed as Wrye Bash does: " + renamed);
    if (!dropped.empty()) add("dropped as Wrye Bash does: " + dropped);
    if (!remark.empty()) p->note += std::string(p->note.empty() ? "" : "; ") + "description " + si.block + ": " + remark;
}

}  // namespace

bool ResolveBashTagsInput(const BashTagsRun& run, const std::wstring& data, std::vector<std::wstring>* files, std::wstring* txtLoadOrder,
                          std::string* error) {
    files->clear();
    txtLoadOrder->clear();
    const std::wstring input = Trim(run.input);
    if (input.empty()) {
        *error = "no input: a plugin, a plugins.txt layout .txt, or a ;-separated list of plugins";
        return false;
    }
    std::vector<Item> items;
    const bool list = input.find(L';') != std::wstring::npos;
    const bool txt = !list && LowerW(fs::path(input).extension().wstring()) == L".txt";
    if (list) {
        size_t p = 0;
        while (p <= input.size()) {
            size_t s = input.find(L';', p);
            if (s == std::wstring::npos) s = input.size();
            const std::wstring t = Trim(input.substr(p, s - p));
            if (!t.empty()) items.push_back({t, true});
            p = s + 1;
        }
    } else if (txt) {
        if (!ExistsFile(input)) {
            *error = "cannot read " + Narrow(input);
            return false;
        }
        if (!ReadTxtItems(input, &items, error)) return false;
        if (!run.allPlugins) items.erase(std::remove_if(items.begin(), items.end(), [](const Item& i) { return !i.active; }), items.end());
        *txtLoadOrder = input;
    } else {
        items.push_back({input, true});
    }
    if (items.empty()) {
        *error = txt ? Narrow(input) + " lists no plugins" + (run.allPlugins ? "" : " (none is active; --all-plugins takes the unstarred ones too)")
                     : "no plugin in the input";
        return false;
    }
    // Paths as given; names in the Data folder.
    std::vector<std::wstring> byPath, byName;
    for (const auto& it : items) {
        std::wstring file;
        if (IsPathItem(it.text)) {
            if (!ExistsFile(it.text)) {
                *error = "no such plugin file: " + Narrow(it.text);
                return false;
            }
            file = it.text;
            byPath.push_back(file);
        } else {
            if (data.empty()) {
                *error = "plugin name " + Narrow(it.text) + ": no Data folder to look in (use --data, or give a path)";
                return false;
            }
            file = (fs::path(data) / it.text).wstring();
            if (!ExistsFile(file)) {
                *error = "plugin " + Narrow(it.text) + " is not in the Data folder " + Narrow(data) + " (give a path)";
                return false;
            }
            byName.push_back(file);
        }
        files->push_back(file);
    }
    // A name that the same input also lists by path as another file is ambiguous.
    for (const auto& n : byName)
        for (const auto& p : byPath) {
            if (LowerW(fs::path(n).filename().wstring()) != LowerW(fs::path(p).filename().wstring())) continue;
            if (SameContent(n, p)) continue;
            *error = "ambiguous: " + Narrow(fs::path(n).filename().wstring()) + " is named in the Data folder (" + Narrow(n) +
                     ") and as another file by path (" + Narrow(p) + "); give a path for both";
            return false;
        }
    // The same file twice is read once.
    std::set<std::wstring> seen;
    std::vector<std::wstring> unique;
    for (const auto& f : *files) {
        std::error_code ec;
        std::wstring key = LowerW(fs::weakly_canonical(f, ec).wstring());
        if (ec) key = LowerW(f);
        if (seen.insert(key).second) unique.push_back(f);
    }
    *files = unique;
    return true;
}

bool ReadPluginList(const std::wstring& listFile, std::vector<std::wstring>* files, std::string* error) {
    std::vector<std::wstring> lines;
    if (!ReadAllLines(listFile, &lines)) {
        *error = "cannot read " + Narrow(listFile);
        return false;
    }
    for (const auto& l : lines) {
        std::wstring t = l;
        while (!t.empty() && (t.back() == L' ' || t.back() == L'	')) t.pop_back();
        if (!t.empty()) files->push_back(t);
    }
    return true;
}

std::vector<std::string> RunProfiles(const PatternCatalog& catalog, const Options& opt, const std::vector<std::wstring>& files, unsigned threads,
                                     const ProfileSink& sink, std::string* sinkError, RunStats* stats) {
    if (files.empty()) return {};
    if (opt.itm) threads = 1;
    if (!threads) threads = std::min(16u, std::max(1u, std::thread::hardware_concurrency()));
    threads = std::max(1u, std::min<unsigned>(threads, static_cast<unsigned>(files.size())));
    const size_t n = files.size();
    // One master cache for every worker: a master is opened and indexed once (master_cache.h), not once per thread.
    Options shared = opt;
    if (!shared.masterCache) shared.masterCache = std::make_shared<MasterCache>(catalog, opt.masterCacheBytes);
    // The biggest files are started first (they are the long poles of the run); the sink still gets the results in input order.
    std::vector<size_t> schedule(n);
    {
        std::vector<uint64_t> sizes(n, 0);
        for (size_t i = 0; i < n; ++i) {
            std::error_code ec;
            const auto sz = fs::file_size(files[i], ec);
            if (!ec) sizes[i] = static_cast<uint64_t>(sz);
            schedule[i] = i;
        }
        std::stable_sort(schedule.begin(), schedule.end(), [&](size_t a, size_t b) { return sizes[a] > sizes[b]; });
    }
    std::vector<std::unique_ptr<Profile>> slot(n);
    std::vector<char> done(n, 0), ok(n, 0), started(n, 0);
    std::vector<std::string> errs(n);
    size_t emitted = 0, pending = 0, maxPending = 0, cursor = 0, lowest = 0;
    uint64_t pendingBytes = 0, maxPendingBytes = 0, maxProfileBytes = 0;
    std::vector<uint64_t> bytes(n, 0);
    std::vector<size_t> startOrder;
    startOrder.reserve(n);
    std::mutex mu;
    std::condition_variable room;
    // Finished profiles wait for the ones before them in input order. The bound is bytes: Options::maxPendingBytes, counting EstimateBytes of the
    // finished profiles not yet handed to the sink (`pendingBytes`):
    //   - below it a worker takes the next biggest file;
    //   - at it, if the file the sink needs next (the head, index `emitted`) is not started a worker takes that one (with the biggest first it can be the
    //     last file the schedule would reach), else the head is running (a running file always finishes) and the worker waits for it to be handed
    //     over. No worker waits on a file nobody is running: no deadlock.
    // Held bytes never exceed maxPendingBytes plus what the files already running when it is reached produce. Profiles are small (kilobytes), so the
    // bound is reached only when a slow file holds up thousands of finished ones, and the cores are not held back by a count.
    enum class Take { Got, Done, Wait };
    auto take = [&](size_t* out) {  // under mu
        while (cursor < n && started[schedule[cursor]]) ++cursor;
        while (lowest < n && started[lowest]) ++lowest;
        if (lowest >= n) return Take::Done;
        size_t i;
        if (pendingBytes < opt.maxPendingBytes) i = schedule[cursor];
        else if (!started[emitted]) i = emitted;
        else return Take::Wait;
        started[i] = 1;
        startOrder.push_back(i);
        *out = i;
        return Take::Got;
    };
    std::set<std::string> ambiguous;
    // Tables with only the rules of some tags, for the scans of described plugins (shared by the workers, never freed before the run ends).
    std::mutex subsetMu;
    std::map<std::string, std::unique_ptr<bashtags::Table>> subsets;
    auto subsetFor = [&](const std::set<std::string>& tags) -> const bashtags::Table* {
        std::string k;
        for (const auto& t : tags) k += t + ";";
        std::lock_guard<std::mutex> lock(subsetMu);
        auto it = subsets.find(k);
        if (it == subsets.end()) it = subsets.emplace(k, std::make_unique<bashtags::Table>(opt.tags->Subset(tags))).first;
        return it->second.get();
    };
    auto work = [&]() {
        Profiler profiler(catalog, shared);
        std::map<const bashtags::Table*, std::unique_ptr<Profiler>> scanners;  // this worker's, one per subset table
        const SplitScan scan = [&](const std::wstring& path, const std::set<std::string>& tags, std::vector<TagRow>* found, std::string* err) {
            if (!opt.tags) return false;
            const bashtags::Table* t = subsetFor(tags);
            auto& sp = scanners[t];
            if (!sp) {
                Options so = shared;
                so.tags = t;
                so.itm = false;
                sp = std::make_unique<Profiler>(catalog, so);
            }
            Profile sub;
            std::string e;
            if (!sp->Run(path, &sub, &e)) {
                *err = e.empty() ? "the plugin could not be scanned" : e;
                return false;
            }
            *found = sub.tags;
            for (auto& row : *found)
                for (auto& ev : row.evidence) ev.ev.rule = nullptr;  // the subset table is the run's: its rules must not be referenced afterwards
            return true;
        };
        for (;;) {
            size_t i = 0;
            bool finished = false;
            {
                std::unique_lock<std::mutex> lock(mu);
                for (;;) {
                    const Take t = take(&i);
                    if (t == Take::Got) break;
                    if (t == Take::Done) {
                        finished = true;
                        break;
                    }
                    if (opt.testOnWait) opt.testOnWait();
                    room.wait(lock);
                }
            }
            if (finished) break;
            if (opt.testBeforeFile) opt.testBeforeFile(i);
            auto p = std::make_unique<Profile>();
            std::string e;
            bool good = false;
            try {
                const SkipInfo si = ClassifyPlugin(files[i], catalog, opt.includeBethesda);
                if (!si.reason.empty()) {
                    FillSkipped(files[i], si, opt, p.get(), scan);
                    good = true;
                } else {
                    good = profiler.Run(files[i], p.get(), &e);
                    if (good) p->note = si.note;
                }
            } catch (...) {
                good = false;
                try {
                    throw;
                } catch (const std::exception& ex) {
                    e = ex.what();
                } catch (...) {
                    e = "unknown error";
                }
                p->path = files[i];
                p->name = Narrow(fs::path(files[i]).filename().wstring());
                p->error = e;
            }
            const uint64_t mine = EstimateBytes(*p);
            std::lock_guard<std::mutex> lock(mu);
            slot[i] = std::move(p);
            ok[i] = good, errs[i] = e, done[i] = 1;
            bytes[i] = mine;
            ++pending;
            pendingBytes += mine;
            maxPending = std::max(maxPending, pending);
            maxPendingBytes = std::max(maxPendingBytes, pendingBytes);
            maxProfileBytes = std::max(maxProfileBytes, mine);
            while (emitted < n && done[emitted]) {
                try {
                    sink(emitted, *slot[emitted], ok[emitted] != 0, errs[emitted]);
                } catch (const std::exception& ex) {
                    if (sinkError && sinkError->empty()) *sinkError = Narrow(files[emitted]) + ": " + ex.what();
                } catch (...) {
                    if (sinkError && sinkError->empty()) *sinkError = Narrow(files[emitted]) + ": unknown error";
                }
                slot[emitted].reset();
                pendingBytes -= bytes[emitted];
                ++emitted;
                --pending;
            }
            room.notify_all();
        }
        std::lock_guard<std::mutex> lock(mu);
        for (const auto& a : profiler.TakeAmbiguous()) ambiguous.insert(a);
        for (auto& sc : scanners)
            for (const auto& a : sc.second->TakeAmbiguous()) ambiguous.insert(a);
    };
    std::vector<std::thread> pool;
    for (unsigned t = 1; t < threads; ++t) pool.emplace_back(work);
    work();
    for (auto& t : pool) t.join();
    if (stats) {
        stats->threads = threads;
        stats->masters = shared.masterCache->stats();
        stats->startOrder = std::move(startOrder);
        stats->maxPending = maxPending;
        stats->maxPendingBytes = maxPendingBytes;
        stats->maxProfileBytes = maxProfileBytes;
    }
    return {ambiguous.begin(), ambiguous.end()};
}

bool RunBashTags(const PatternCatalog& catalog, const BashTagsRun& run, BashTagsResult* result) {
    const auto t0 = std::chrono::steady_clock::now();
    std::wstring data = run.data;
    bool dataKnown = !data.empty();
    if (!dataKnown) {
        std::string ignored;
        if (ResolveDataFolder(L"", CurrentStagingEnv(), &data, &ignored) && !data.empty()) dataKnown = true;
        else data.clear();
    }
    std::vector<std::wstring> files;
    std::wstring txtOrder;
    if (!ResolveBashTagsInput(run, data, &files, &txtOrder, &result->error)) return false;

    bashtags::Table table;
    std::string err;
    if (!(run.analyzer ? table.LoadAnalyzerData(&err) : table.LoadData(&err))) {
        result->error = err;
        return false;
    }
    table.SetUnorderedLists(true);

    Options opt;
    opt.tags = &table;
    opt.itm = false;
    opt.includeBethesda = run.includeBethesda;
    if (run.pendingMb) opt.maxPendingBytes = static_cast<uint64_t>(run.pendingMb) << 20;
    if (!dataKnown) data = fs::path(files[0]).parent_path().wstring();
    opt.dataDirs = {data};

    // The load order for the master resolution: --load-order, else the input .txt, else the game's own plugins.txt.
    std::wstring orderFile = !run.loadOrderFile.empty() ? run.loadOrderFile : txtOrder;
    if (orderFile.empty() && dataKnown) {
        const StagingEnv env = CurrentStagingEnv();
        const std::wstring own = env.localAppData + L"\\Skyrim Special Edition\\plugins.txt";
        std::error_code ec;
        if (!env.localAppData.empty() && fs::is_regular_file(own, ec)) orderFile = own;
    }
    if (!orderFile.empty()) {
        BuildOptions bo;
        bo.data = data;
        bo.loadOrderFile = orderFile;
        if (run.loadOrderFile.empty() && orderFile == txtOrder) {
            // A .txt that lists paths: its load order is the file names (the base masters first), not looked up in the Data folder.
            std::vector<Item> items;
            if (!ReadTxtItems(orderFile, &items, &err)) {
                result->error = err;
                return false;
            }
            bool anyPath = false;
            for (const auto& i : items) anyPath = anyPath || IsPathItem(i.text);
            if (anyPath) {
                bo.loadOrderFile.clear();
                for (const char* n : {"Skyrim.esm", "Update.esm", "Dawnguard.esm", "HearthFires.esm", "Dragonborn.esm"}) bo.plugins.push_back(n);
                for (const auto& i : items)
                    if (i.active) bo.plugins.push_back(Narrow(fs::path(i.text).filename().wstring()));
            }
        }
        err.clear();
        const std::vector<std::string> ordered = LoadOrder(bo, nullptr, &err);
        if (!err.empty()) {
            result->error = err;
            return false;
        }
        opt.loadOrder = ordered;
    }
    if (dataKnown) {
        const fs::path guess = fs::path(data).parent_path() / L"Skyrim.ccc";
        std::error_code ec;
        if (fs::exists(guess, ec)) opt.cccPath = guess.wstring();
    }

    std::vector<std::string> rows(files.size()), problems(files.size());
    std::vector<char> failed(files.size(), 0);
    std::vector<std::string> skipLine(files.size()), notes(files.size());
    std::map<std::string, size_t> byReason;
    const std::vector<std::string> amb = RunProfiles(catalog, opt, files, run.threads, [&](size_t i, Profile& p, bool ok, const std::string& e) {
        if (ok) {
            result->descTags.Add(p);
            rows[i] = BashTagsCsvRow(p);
            if (!p.skipReason.empty()) {
                skipLine[i] = p.name + ": " + p.skipReason;
                ++byReason[p.skipReason];
            }
            if (!p.note.empty()) notes[i] = p.name + ": " + p.note;
        } else {
            failed[i] = 1;
            problems[i] = Narrow(files[i]) + ": " + e;
        }
    });
    std::set<std::string> ambiguous(amb.begin(), amb.end());

    result->csv = BashTagsCsvHeader();
    for (size_t i = 0; i < files.size(); ++i) {
        result->csv += rows[i];
        if (failed[i]) {
            ++result->failed;
            result->messages.push_back(problems[i]);
        } else if (!skipLine[i].empty()) {
            ++result->skipped;
            result->skippedLines.push_back(skipLine[i]);
            if (skipLine[i].find(": bethesda plugin") == std::string::npos) result->messages.push_back("skipped " + skipLine[i]);
        } else {
            ++result->read;
        }
        if (!notes[i].empty()) result->messages.push_back(notes[i]);
    }
    result->skippedByReason.assign(byReason.begin(), byReason.end());
    for (const auto& a : ambiguous) result->messages.push_back("ambiguous master: " + a);
    result->seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    return true;
}

}  // namespace skqe::profile
