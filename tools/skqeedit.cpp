// skqe-w: writes and edits Skyrim SE plugins. `skqe-w help` lists the commands.
#include "platform/platform.h"

#include <algorithm>
#include <cstring>
#include <atomic>
#include <cstdarg>
#include <chrono>
#include <cinttypes>
#include <climits>
#include <ctime>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "db_build.h"
#include "edit/check.h"
#include "edit/cycles.h"
#include "edit/env_names.h"
#include "edit/pw.h"
#include "edit/eslify.h"
#include "edit/eslify_files.h"
#include "edit/esmify.h"
#include "edit/eslmap.h"
#include "edit/journal.h"
#include "edit/nav_report.h"
#include "edit/nav_scan.h"
#include "edit/ops.h"
#include "edit/persistence.h"
#include "profile.h"
#include "patch_decisions.h"
#include "bashed_patch.h"
#include "side_files.h"
#include "bash_tags_run.h"
#include "asset_check.h"
#include "asset_build.h"
#include "asset_loaded.h"
#include "settings.h"
#include "snapshot.h"
#include "edit/rebuild.h"
#include "edit/roundtrip.h"
#include "edit/seq.h"
#include "edit/strings_json.h"
#include "edit_menu.h"
#include "nif/nif_lib.h"
#include "nif/nif_source.h"
#include "plugin.h"

using namespace skqe::edit;
namespace fs = std::filesystem;

namespace {

std::string Narrow(const std::wstring& w) {
    return skqe::platform::ToUtf8(w);
}

std::string CsvField(const std::string& s) {
    if (s.find_first_of(",\"\n") == std::string::npos) return s;
    std::string q = "\"";
    for (char c : s) {
        if (c == '"') q += '"';
        q += c;
    }
    return q + "\"";
}

bool IsPlugin(const fs::path& p) {
    std::wstring e = p.extension().wstring();
    std::transform(e.begin(), e.end(), e.begin(), towlower);
    return e == L".esm" || e == L".esp" || e == L".esl";
}

void Collect(const std::wstring& arg, std::vector<std::wstring>* files) {
    std::error_code ec;
    if (fs::is_directory(arg, ec)) {
        for (fs::recursive_directory_iterator it(arg, fs::directory_options::skip_permission_denied, ec), end;
             it != end; it.increment(ec)) {
            if (ec) break;
            if (it->is_regular_file(ec) && IsPlugin(it->path())) files->push_back(it->path().wstring());
        }
    } else {
        files->push_back(arg);
    }
}

// The engine's save guard for a file a command writes (a report, an output folder): false, said, in the game's folder
// or a game Data folder.
bool GuardedOutput(const char* what, const std::wstring& path) {
    if (path.empty() || !InGameFolder(path)) return true;
    fprintf(stderr, "%s %ls: refused: %s\n", what, PW(path), kGameFolderRefusal);
    return false;
}

// A FOLDER a command writes into (--out, --csv-dir, ...): guarded as a file name inside it, because the guard looks at a path's parent (a game Data
// folder named by the option itself would otherwise pass: only its parent, the game folder or a Skyrim Special Edition folder, is looked at).
bool GuardedOutputFolder(const char* what, const std::wstring& folder) {
    if (folder.empty()) return true;
    return GuardedOutput(what, (fs::path(folder) / L"x").wstring());
}

std::vector<std::wstring> g_args;  // the command's arguments: what a report is checked against (GuardedReport)

// A report named on the command line (--csv, --report): GuardedOutput, and never over an input of the run, a plugin, an
// archive or a load order file (src/side_files.h).
bool GuardedReport(const char* what, const std::wstring& path) {
    if (path.empty()) return true;
    if (!GuardedOutput(what, path)) return false;
    size_t at = g_args.size();
    for (size_t i = 1; i < g_args.size(); ++i)
        if (g_args[i] == path && g_args[i - 1].compare(0, 2, L"--") == 0) at = i;
    std::string why;
    if (skqe::MayWriteReport(path, skqe::OtherArgs(g_args, at), &why)) return true;
    fprintf(stderr, "%s: refused: %s; nothing was written\n", what, why.c_str());
    return false;
}

int CmdRoundTrip(const std::vector<std::wstring>& args) {
    std::vector<std::wstring> files;
    std::wstring csvPath;
    RoundTripOptions opt;
    unsigned threads = std::thread::hardware_concurrency();
    for (size_t i = 0; i < args.size(); ++i) {
        if (args[i] == L"--csv" && i + 1 < args.size()) csvPath = args[++i];
        else if (args[i] == L"--threads" && i + 1 < args.size()) threads = static_cast<unsigned>(skqe::platform::WToI(args[++i].c_str()));
        else if (args[i] == L"--recompress") opt.recompress = true;
        else Collect(args[i], &files);
    }
    if (files.empty()) {
        fprintf(stderr, "roundtrip: no plugins given\n");
        return 2;
    }
    if (!GuardedReport("roundtrip --csv", csvPath)) return 2;
    uint64_t start, stop;  // milliseconds
    start = skqe::platform::TickMs();
    std::vector<RoundTripResult> results(files.size());
    std::atomic<size_t> next{0};
    auto work = [&]() {
        for (size_t i; (i = next++) < files.size();) results[i] = RoundTrip(files[i], opt);
    };
    std::vector<std::thread> pool;
    for (unsigned t = 1; t < threads; ++t) pool.emplace_back(work);
    work();
    for (auto& t : pool) t.join();
    stop = skqe::platform::TickMs();
    double seconds = double(stop - start) / 1000.0;

    if (!csvPath.empty()) {
        std::ofstream csv(skqe::platform::FsPath(csvPath), std::ios::binary);
        csv << "path,size,status,failure,ms,records,groups,compressed,subrecords,xxxx,xxxx_odd,opaque,opaque_reasons,"
               "first_opaque,inflate_failures,trailing_bytes,duplicate_formids,hedr_count,computed_count,"
               "recompress_same,recompress_different,recompress_not_smaller\n";
        for (const auto& r : results) {
            std::string status = !r.opened ? "refused" : r.l0 && r.l1 && r.l2 ? "ok" : "FAILED";
            std::string reasons;
            for (const auto& e : r.opaqueBy) reasons += (reasons.empty() ? "" : ";") + e.first + "=" + std::to_string(e.second);
            csv << CsvField(Narrow(r.path)) << ',' << r.size << ',' << status << ','
                << CsvField(r.opened ? r.failure : r.refused) << ',' << r.ms << ',' << r.records << ',' << r.groups << ','
                << r.compressed << ',' << r.subrecords << ',' << r.xxxx << ',' << r.xxxxOddSize << ',' << r.opaque << ','
                << CsvField(reasons) << ',' << CsvField(r.firstOpaque) << ',' << r.inflateFailures << ','
                << r.trailingBytes << ',' << r.duplicateFormIds << ',' << r.hedrCount << ',' << r.computedCount << ','
                << r.recompressSame << ',' << r.recompressDifferent << ',' << r.recompressNotSmaller << '\n';
        }
    }

    uint64_t ok = 0, refused = 0, failed = 0, bytes = 0, records = 0, groups = 0, compressed = 0, subs = 0, opaque = 0,
             opaquePlugins = 0, trailing = 0, dups = 0, hedrOff = 0, same = 0, diff = 0, notSmaller = 0, xxxx = 0, odd = 0;
    std::map<std::string, uint64_t> reasons;
    for (const auto& r : results) {
        if (!r.opened) {
            ++refused;
            printf("REFUSED  %s: %s\n", Narrow(r.path).c_str(), r.refused.c_str());
            continue;
        }
        if (r.l0 && r.l1 && r.l2) {
            ++ok;
        } else {
            ++failed;
            printf("FAILED   %s: %s\n", Narrow(r.path).c_str(), r.failure.c_str());
        }
        bytes += r.size;
        records += r.records;
        groups += r.groups;
        compressed += r.compressed;
        subs += r.subrecords;
        opaque += r.opaque;
        opaquePlugins += r.opaque != 0;
        trailing += r.trailingBytes != 0;
        dups += r.duplicateFormIds != 0;
        hedrOff += !r.hedrCountMatches;
        same += r.recompressSame;
        diff += r.recompressDifferent;
        notSmaller += r.recompressNotSmaller;
        xxxx += r.xxxx;
        odd += r.xxxxOddSize;
        for (const auto& e : r.opaqueBy) reasons[e.first] += e.second;
    }
    printf("plugins %zu: ok %" PRIu64 ", refused %" PRIu64 ", failed %" PRIu64 "\n", files.size(), ok, refused, failed);
    printf("bytes %" PRIu64 ", records %" PRIu64 ", groups %" PRIu64 ", compressed %" PRIu64 ", subrecords %" PRIu64 ", xxxx %" PRIu64 " (odd %" PRIu64 ")\n", bytes, records,
           groups, compressed, subs, xxxx, odd);
    printf("opaque records %" PRIu64 " in %" PRIu64 " plugins", opaque, opaquePlugins);
    for (const auto& e : reasons) printf(", %s %" PRIu64 "", e.first.c_str(), e.second);
    printf("\nplugins with trailing bytes %" PRIu64 ", with duplicate FormIDs %" PRIu64 ", HEDR count differs %" PRIu64 "\n", trailing, dups, hedrOff);
    if (opt.recompress) printf("recompress level 9: same %" PRIu64 ", different %" PRIu64 ", not smaller %" PRIu64 "\n", same, diff, notSmaller);
    printf("%.2f s on %u threads\n", seconds, threads);
    return failed ? 1 : 0;
}

// Forward: defined below.
std::wstring ExeFolder();
bool ReadFileText(const std::wstring& path, std::string* out);

// The tracer against the decoder, every leaf encoded back, group placement
// against the writer's rules, across whole plugins.
int CmdSelfCheck(const std::vector<std::wstring>& args) {
    std::vector<std::wstring> files;
    unsigned threads = std::thread::hardware_concurrency();
    for (size_t i = 0; i < args.size(); ++i) {
        if (args[i] == L"--threads" && i + 1 < args.size()) threads = static_cast<unsigned>(skqe::platform::WToI(args[++i].c_str()));
        else Collect(args[i], &files);
    }
    skqe::PatternCatalog cat;
    std::string text, err;
    if (!ReadFileText(ExeFolder() + L"patterns.json", &text) || !cat.Load(text, &err)) {
        fprintf(stderr, "patterns.json: %s\n", err.c_str());
        return 2;
    }
    uint64_t start, stop;  // milliseconds
    start = skqe::platform::TickMs();
    std::vector<SelfCheck> results(files.size());
    std::atomic<size_t> next{0};
    auto work = [&]() {
        for (size_t i; (i = next++) < files.size();) results[i] = RunSelfCheck(files[i], cat);
    };
    std::vector<std::thread> pool;
    for (unsigned t = 1; t < threads; ++t) pool.emplace_back(work);
    work();
    for (auto& t : pool) t.join();
    stop = skqe::platform::TickMs();
    SelfCheck sum;
    uint64_t refused = 0, localizedPlugins = 0;
    std::vector<std::string> tableProblems;
    for (size_t i = 0; i < results.size(); ++i) {
        const SelfCheck& r = results[i];
        if (!r.refused.empty()) {
            ++refused;
            continue;
        }
        sum.records += r.records;
        sum.subs += r.subs;
        sum.leaves += r.leaves;
        sum.undecoded += r.undecoded;
        sum.traceDiffers += r.traceDiffers;
        sum.leafOutOfRange += r.leafOutOfRange;
        sum.leafPathWrong += r.leafPathWrong;
        sum.topOutOfOrder += r.topOutOfOrder;
        sum.cellsChecked += r.cellsChecked;
        sum.cellGroupWrong += r.cellGroupWrong;
        sum.childGroupWrong += r.childGroupWrong;
        sum.orphanGroups += r.orphanGroups;
        if (r.localized) {
            ++localizedPlugins;
            sum.lstrings += r.lstrings;
            sum.lstringWrongSize += r.lstringWrongSize;
            sum.lstringDangling += r.lstringDangling;
            sum.lstringLooksText += r.lstringLooksText;
            if (!r.firstLstring.empty() && sum.firstLstring.empty()) sum.firstLstring = Narrow(files[i]) + ": " + r.firstLstring;
            if (!r.tableProblem.empty()) tableProblems.push_back(Narrow(files[i]) + ": " + r.tableProblem);
        }
        if (sum.firstProblem.empty() && !r.firstProblem.empty()) sum.firstProblem = Narrow(files[i]) + ": " + r.firstProblem;
        if (sum.firstPlacement.empty() && !r.firstPlacement.empty()) sum.firstPlacement = Narrow(files[i]) + ": " + r.firstPlacement;
        for (const auto& e : r.encode) {
            auto& s = sum.encode[e.first];
            s.total += e.second.total;
            s.identical += e.second.identical;
            s.sameDisplay += e.second.sameDisplay;
            s.differs += e.second.differs;
            s.refused += e.second.refused;
            if (s.example.empty()) s.example = e.second.example;
        }
    }
    printf("plugins %zu (refused %" PRIu64 "), records %" PRIu64 ", subrecords %" PRIu64 ", values %" PRIu64 ", subrecords not decoded %" PRIu64 "\n", files.size(), refused,
           sum.records, sum.subs, sum.leaves, sum.undecoded);
    printf("trace differs from decode %" PRIu64 ", leaf out of range %" PRIu64 ", leaf path wrong %" PRIu64 "\n", sum.traceDiffers, sum.leafOutOfRange, sum.leafPathWrong);
    if (!sum.firstProblem.empty()) printf("  first: %s\n", sum.firstProblem.c_str());
    printf("top groups out of order %" PRIu64 ", cells checked %" PRIu64 ", cell group wrong %" PRIu64 ", child group wrong %" PRIu64 ", owned group misplaced %" PRIu64 "\n",
           sum.topOutOfOrder, sum.cellsChecked, sum.cellGroupWrong, sum.childGroupWrong, sum.orphanGroups);
    if (!sum.firstPlacement.empty()) printf("  first: %s\n", sum.firstPlacement.c_str());
    if (localizedPlugins) {
        printf("localized plugins %" PRIu64 ", text fields %" PRIu64 ", not a 4-byte ID %" PRIu64 ", ID not in its english table %" PRIu64 " (of those, bytes that are text %" PRIu64 ")\n",
               localizedPlugins, sum.lstrings, sum.lstringWrongSize, sum.lstringDangling, sum.lstringLooksText);
        if (!sum.firstLstring.empty()) printf("  first: %s\n", sum.firstLstring.c_str());
        if (sum.lstringWrongSize || sum.lstringLooksText) {
            printf("  DAMAGED: text written inline under the localized flag (what a Creation Kit save of a localized plugin does); edits refuse\n");
        }
        for (const auto& t : tableProblems) printf("  tables: %s\n", t.c_str());
    }
    printf("%-22s %12s %12s %10s %10s %8s\n", "leaf type", "values", "identical", "same show", "differs", "refused");
    for (const auto& e : sum.encode) {
        printf("%-22s %12" PRIu64 " %12" PRIu64 " %10" PRIu64 " %10" PRIu64 " %8" PRIu64 "  %s\n", e.first.c_str(), e.second.total, e.second.identical, e.second.sameDisplay,
               e.second.differs, e.second.refused, e.second.differs || e.second.refused ? e.second.example.c_str() : "");
    }
    printf("%.2f s on %u threads\n", double(stop - start) / 1000.0, threads);
    return sum.traceDiffers || sum.leafOutOfRange || sum.leafPathWrong || sum.lstringWrongSize || sum.lstringLooksText ? 1 : 0;
}

// add-master on every plugin, in memory: afterwards every record must decode to
// the same values, FormIDs compared by what they point at. Writes nothing.
int CmdMasterCheck(const std::vector<std::wstring>& args) {
    std::vector<std::wstring> files;
    std::wstring csvPath;
    for (size_t i = 0; i < args.size(); ++i) {
        if (args[i] == L"--csv" && i + 1 < args.size()) csvPath = args[++i];
        else Collect(args[i], &files);
    }
    if (!GuardedReport("mastercheck --csv", csvPath)) return 2;
    skqe::PatternCatalog cat;
    EditData data;
    std::string text, err;
    if (!ReadFileText(ExeFolder() + L"patterns.json", &text) || !cat.Load(text, &err) || !LoadEditData(ExeFolder(), &cat, &data, &err)) {
        fprintf(stderr, "data files: %s\n", err.c_str());
        return 2;
    }
    struct Row {
        std::string refused, firstDiff, firstMiss;
        uint64_t records = 0, differs = 0, misses = 0;
        bool remapped = false;
    };
    std::vector<Row> rows(files.size());
    std::atomic<size_t> next{0};
    std::atomic<size_t> finished{0};
    auto work = [&]() {
        for (size_t i; (i = next++) < files.size();) {
            Row& row = rows[i];
            std::string why;
            auto doc = Document::Open(files[i], &why);
            if (!doc) {
                row.refused = why;
                continue;
            }
            std::string name = doc->name();
            auto before = skqe::Plugin::FromMemory(doc->input(), doc->inputSize(), name, cat, &why);
            if (!before) {
                row.refused = why;
                continue;
            }
            Editor ed(doc.get(), &data);
            skqe::Value op = skqe::Value::Map();
            op.Set("op", skqe::Value::Str("add-master"));
            op.Set("name", skqe::Value::Str("SkqeEditCheckMaster.esm"));
            op.Set("force", skqe::Value::Bool(true));
            op.Set("at", skqe::Value::Str("end"));  // an imaginary master: only the renumbering is checked
            OpResult r = ed.Apply(op);
            row.misses = r.possibleMisses.size();
            if (!r.possibleMisses.empty()) row.firstMiss = r.possibleMisses[0];
            if (!r.ok) {
                row.refused = r.message;
                continue;
            }
            Bytes out;
            doc->Serialize(&out);
            auto after = skqe::Plugin::FromMemory(out.data(), out.size(), name, cat, &why);
            if (!after) {
                row.refused = "output does not read: " + why;
                continue;
            }
            row.remapped = true;
            const auto& a = before->records();
            const auto& b = after->records();
            if (a.size() != b.size()) {
                row.firstDiff = "record count changed";
                ++row.differs;
                continue;
            }
            // Bytes below 0x800 under index 00 are the engine's own forms in any
            // plugin (the Creation Kit: IsHardcoded). skqe would name their owner
            // differently before and after, for the same form.
            skqe::Plugin::FormIdMap beforeIds = [&](uint32_t v, const std::string&) {
                return skqe::Value::Str(v < 0x800 ? "engine:" + std::to_string(v) : before->FormKey(v));
            };
            skqe::Plugin::FormIdMap afterIds = [&](uint32_t v, const std::string&) {
                return skqe::Value::Str(v < 0x800 ? "engine:" + std::to_string(v) : after->FormKey(v));
            };
            auto json = [](const std::vector<skqe::Field>& fields) {
                std::string s;
                for (const auto& f : fields) {
                    s += f.sig;
                    skqe::WriteJson(f.value, &s);
                }
                return s;
            };
            for (size_t k = 1; k < a.size(); ++k) {
                ++row.records;
                auto key = [](const skqe::Plugin& p, uint32_t v) { return v < 0x800 ? "engine:" + std::to_string(v) : p.FormKey(v); };
                bool same = a[k].type == b[k].type && key(*before, a[k].formId) == key(*after, b[k].formId) && a[k].formVersion == b[k].formVersion &&
                            (a[k].parent == 0) == (b[k].parent == 0) && (a[k].parent == 0 || key(*before, a[k].parent) == key(*after, b[k].parent));
                if (same) same = json(before->Fields(a[k], &beforeIds)) == json(after->Fields(b[k], &afterIds));
                if (!same) {
                    ++row.differs;
                    if (row.firstDiff.empty()) row.firstDiff = a[k].type + " " + before->FormKey(a[k].formId);
                }
            }
            ++finished;
        }
    };
    uint64_t start, stop;  // milliseconds
    start = skqe::platform::TickMs();
    std::vector<std::thread> pool;
    for (unsigned t = 1; t < std::thread::hardware_concurrency(); ++t) pool.emplace_back(work);
    work();
    for (auto& t : pool) t.join();
    stop = skqe::platform::TickMs();
    uint64_t refused = 0, records = 0, differs = 0, withDiffs = 0, misses = 0, withMisses = 0;
    std::ofstream csv;
    if (!csvPath.empty()) {
        csv.open(skqe::platform::FsPath(csvPath), std::ios::binary);
        csv << "path,records,differs,first_diff,possible_misses,first_miss,refused\n";
    }
    for (size_t i = 0; i < rows.size(); ++i) {
        const Row& r = rows[i];
        refused += !r.refused.empty();
        records += r.records;
        differs += r.differs;
        withDiffs += r.differs != 0;
        misses += r.misses;
        withMisses += r.misses != 0;
        if (r.differs) printf("DIFFERS  %s: %" PRIu64 ", first %s\n", Narrow(files[i]).c_str(), r.differs, r.firstDiff.c_str());
        if (!r.refused.empty()) printf("REFUSED  %s: %s\n", Narrow(files[i]).c_str(), r.refused.c_str());
        if (csv) csv << CsvField(Narrow(files[i])) << ',' << r.records << ',' << r.differs << ',' << CsvField(r.firstDiff) << ',' << r.misses << ',' << CsvField(r.firstMiss) << ',' << CsvField(r.refused) << '\n';
    }
    printf("plugins %zu, refused %" PRIu64 ", records compared %" PRIu64 ", records that read differently %" PRIu64 " in %" PRIu64 " plugins\n", files.size(), refused, records, differs, withDiffs);
    printf("possible FormIDs flagged %" PRIu64 " in %" PRIu64 " plugins\n", misses, withMisses);
    printf("%.2f s\n", double(stop - start) / 1000.0);
    return differs ? 1 : 0;
}

std::wstring ExeFolder() {
    std::wstring p = skqe::platform::ExePath();
    return p.substr(0, p.find_last_of(L"\\/") + 1);
}

std::wstring Widen(const std::string& s) {
    return skqe::platform::FromUtf8(s);
}

bool ReadFileText(const std::wstring& path, std::string* out) {
    std::ifstream f(skqe::edit::LongPathOf(fs::path(path)), std::ios::binary);
    if (!f) return false;
    out->assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    return true;
}

struct Session {
    skqe::PatternCatalog catalog;
    EditData data;
    std::unique_ptr<Document> doc;
    std::unique_ptr<Editor> editor;
};

bool OpenSession(const std::wstring& plugin, Session* s) {
    std::string text, err;
    if (!ReadFileText(ExeFolder() + L"patterns.json", &text) || !s->catalog.Load(text, &err)) {
        fprintf(stderr, "patterns.json: %s\n", err.empty() ? "cannot read it next to skqe-w.exe" : err.c_str());
        return false;
    }
    if (!LoadEditData(ExeFolder(), &s->catalog, &s->data, &err)) {
        fprintf(stderr, "%s\n", err.c_str());
        return false;
    }
    s->doc = Document::Open(plugin, &err);
    if (!s->doc) {
        fprintf(stderr, "%s: %s\n", Narrow(plugin).c_str(), err.c_str());
        return false;
    }
    s->editor = std::make_unique<Editor>(s->doc.get(), &s->data);
    return true;
}

struct OutputArgs {
    std::wstring out;
    std::wstring data;  // the masters' folder, for placing a new master by the load order rules
    std::wstring loadOrder;  // a plugins.txt: masters that don't depend on one another follow it
    std::vector<std::wstring> overlays;  // folders read before `data` for the masters' files
    bool overwrite = false;
    bool dryRun = false;
    std::wstring mapDoc;  // apply-map: write the FormID map document here instead of the default place
    bool noMapDoc = false;    // apply-map: don't write it (the default writes it)
    bool dependents = false;  // apply-map on the target: also update every plugin of --load-order that has it as a master
    std::vector<std::string> acceptInjections;  // --dependents: patches whose injected records the user accepts
    bool allowMissing = false;  // --dependents: go ahead when plugins of the load order are missing from --data or don't read
    std::wstring targetFile;    // apply-map on a dependent: the user's copy of the map's plugin, checked against the map
    std::wstring outDir;        // drop-navmesh, undelete-navmesh with a patch: the folder the new plugin goes to, under the name the op gives it
    std::string how = "apply";  // for the journal: how this run was started (apply, flag, new-plugin, eslify run, ...)
    bool journalRefusals = true;  // a refused op or save goes into the journal (off for the probes a command makes for itself)
    std::vector<skqe::edit::JournalGroup>* journalDefer = nullptr;  // a save into a staging folder: the journal groups wait here until the files are in place
};

// Where the map document goes by default: skqe-ESLification beside the output plugin, named after the map's plugin.
std::wstring DefaultMapDoc(const std::wstring& out, const std::string& target) {
    std::filesystem::path dir = std::filesystem::path(out).parent_path() / L"skqe-ESLification";
    std::wstring w = skqe::platform::FromUtf8(target);
    return (dir / w).wstring();
}

static std::string Lower(std::string s) {
    for (auto& c : s) c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
    return s;
}

// The JSON file of a map document path (given with either extension, or none).
std::filesystem::path MapDocJson(const std::wstring& docPath) {
    std::filesystem::path p(docPath);
    std::wstring ext = p.extension().wstring();
    for (auto& c : ext) c = static_cast<wchar_t>(towlower(c));
    if (ext == L".csv") p.replace_extension(L".json");
    else if (ext != L".json") p += L".json";
    return p;
}

// Where a map document goes: --map-doc, else the default. A change-formid map with the default path keeps an
// earlier map of the plugin (a compaction, an earlier change): it gets the next free name instead.
std::wstring MapDocPathOf(const OutputArgs& o, const MapApplied& a) {
    if (!o.mapDoc.empty()) return o.mapDoc;
    std::wstring docPath = DefaultMapDoc(o.out, a.source.plugin);
    if (a.renumbering == "change-formid") {
        for (int n = 2; std::filesystem::exists(docPath + L".json") || std::filesystem::exists(docPath + L".csv"); ++n)
            docPath = DefaultMapDoc(o.out, a.source.plugin) + L".change-formid-" + std::to_wstring(n);
    }
    return docPath;
}

// An existing map document is reused (a dependent's section added, or the plugin's own part replaced) only when it
// names the same plugin and renumbers the same records to the same IDs; else the published document would
// contradict itself (its rows from one map, a dependent's section from another). True, with why, when one is in
// the way. An unreadable one is replaced.
bool MapDocConflict(const std::vector<OpResult>& results, const OutputArgs& o, std::string* why) {
    for (const auto& r : results) {
        if (!r.mapApplied) continue;
        const MapApplied& a = *r.mapApplied;
        std::filesystem::path existing = MapDocJson(MapDocPathOf(o, a));
        std::filesystem::path table = existing;
        table.replace_extension(L".csv");
        for (const auto& file : {existing, table}) {
            std::string cannot;
            if (!skqe::edit::MayWriteMapFile(file.wstring(), &cannot)) {
                *why = "refused: " + cannot + ". Nothing was written.";
                return true;
            }
        }
        std::error_code ec;
        if (!std::filesystem::exists(existing, ec)) continue;
        MapDocument old;
        std::string e;
        if (!ReadMapDocument(existing.wstring(), &old, &e)) continue;
        if (Lower(old.plugin) != Lower(a.source.plugin)) {
            *why = "refused: " + Narrow(existing.wstring()) + " is the map document of " + old.plugin + ", not " + a.source.plugin +
                   ": move it away or give --map-doc <file>. Nothing was written.";
            return true;
        }
        if (!SameRenumbering(old, a.source)) {
            *why = "refused: " + Narrow(existing.wstring()) + " is the map document of another map of " + a.source.plugin +
                   " (it renumbers other records, or to other IDs, than this map): adding to it would make it contradict itself. Move it away or "
                   "give --map-doc <file>. Nothing was written.";
            return true;
        }
    }
    return false;
}

// Makes `dir` with its missing parents; the folders it made are added to *made, outermost first.
void MakeFolders(const std::filesystem::path& dir, std::vector<std::filesystem::path>* made) {
    std::error_code ec;
    std::vector<std::filesystem::path> missing;
    for (std::filesystem::path p = dir; !p.empty() && !std::filesystem::exists(p, ec); p = p.parent_path()) {
        missing.push_back(p);
        if (p == p.parent_path()) break;
    }
    std::filesystem::create_directories(dir, ec);
    for (auto it = missing.rbegin(); it != missing.rend(); ++it)
        if (std::filesystem::is_directory(*it, ec)) made->push_back(*it);
}

// A failed save leaves no folder it made: each goes again, innermost first, while it is empty.
void RemoveMadeFolders(const std::vector<std::filesystem::path>& made) {
    for (auto it = made.rbegin(); it != made.rend(); ++it) skqe::platform::RemoveDir(*it);
}

// How many map documents a run writes: one per renumbered plugin (its renumberings in one run are joined), one per
// map this plugin was updated against as a dependent.
size_t MapDocCount(const std::vector<OpResult>& results) {
    std::set<std::string> targets;
    size_t n = 0;
    for (const auto& r : results) {
        if (!r.mapApplied) continue;
        if (!r.mapApplied->asTarget || targets.insert(Lower(r.mapApplied->source.plugin)).second) ++n;
    }
    return n;
}

// After apply-map and the save: the map's plugin gets a full document (its map, the file before and after);
// a dependent gets its section added to the document (replacing an older section for the same plugin). The
// document is read from mapDoc when that exists (and is of the same map: MapDocConflict), else from the map the op
// read. `saved`: the file that holds the output's bytes now (it is moved to o.out after the map is written).
// With `moves`, every document is written to temp files, listed in *moves (temp, final) for the caller to move into
// place with the plugin (CommitFiles); without, straight to its place.
bool WriteMapDocs(const std::vector<OpResult>& results, const std::wstring& input, const std::wstring& saved, const OutputArgs& o,
                  std::string* error, std::wstring* written, std::vector<std::pair<std::wstring, std::wstring>>* moves = nullptr,
                  std::vector<std::filesystem::path>* madeFolders = nullptr) {
    // The map's own plugin: one document for every renumbering of it in this run.
    std::vector<OpResult> merged;
    for (const auto& r : results) {
        if (!r.mapApplied) continue;
        if (r.mapApplied->asTarget) {
            bool joined = false;
            for (auto& m : merged) {
                if (m.mapApplied->asTarget && Lower(m.mapApplied->source.plugin) == Lower(r.mapApplied->source.plugin)) {
                    auto copy = std::make_shared<MapApplied>(*m.mapApplied);
                    ComposeMapRows(&copy->source, r.mapApplied->source);
                    if (copy->renumbering != r.mapApplied->renumbering) copy->renumbering.clear();
                    m.mapApplied = copy;
                    joined = true;
                }
            }
            if (joined) continue;
        }
        merged.push_back(r);
    }
    for (const auto& r : merged) {
        const MapApplied& a = *r.mapApplied;
        const std::wstring docPath = MapDocPathOf(o, a);
        std::vector<std::filesystem::path> ignored;
        MakeFolders(std::filesystem::path(docPath).parent_path(), madeFolders ? madeFolders : &ignored);
        FileIdentity before, after;
        if (!IdentityOf(input, &before) || !IdentityOf(saved, &after)) {
            *error = "cannot read the plugin files for the map document";
            return false;
        }
        MapDocument docOut;
        std::filesystem::path existing(docPath);
        std::wstring ext = existing.extension().wstring();
        for (auto& c : ext) c = static_cast<wchar_t>(towlower(c));
        if (ext != L".json" && ext != L".csv") existing += L".json";
        else if (ext == L".csv") existing.replace_extension(L".json");
        std::string why;
        if (!std::filesystem::exists(existing) || !ReadMapDocument(existing.wstring(), &docOut, &why) || Lower(docOut.plugin) != Lower(a.source.plugin) ||
            !SameRenumbering(docOut, a.source))
            docOut = a.source;
        if (a.asTarget) {
            docOut.plugin = a.source.plugin;
            docOut.rows = a.source.rows;
            // A new compacted file: dependent sections made against another one no longer describe it.
            docOut.dependents.clear();
            docOut.anomalous.clear();
            docOut.original = before;
            docOut.compacted = after;
            docOut.nextObjectId = a.source.nextObjectId;
            docOut.mapSource = a.source.mapSource.empty() ? "skqe-w apply-map" : a.source.mapSource;
        } else {
            std::string name = Narrow(std::filesystem::path(o.out).filename().wstring());
            std::string inName = Narrow(std::filesystem::path(input).filename().wstring());
            auto& deps = docOut.dependents;
            deps.erase(std::remove_if(deps.begin(), deps.end(), [&](const DependentSection& d) { return Lower(d.plugin) == Lower(inName); }), deps.end());
            DependentSection d;
            d.plugin = inName.empty() ? name : inName;
            d.original = before;
            d.updated = after;
            d.usesRecords = a.usesRecords;
            d.map = a.used;
            deps.push_back(std::move(d));
            std::sort(deps.begin(), deps.end(), [](const DependentSection& x, const DependentSection& y) { return Lower(x.plugin) < Lower(y.plugin); });
        }
        if (moves) {
            std::filesystem::path base(docPath);
            std::wstring bext = base.extension().wstring();
            for (auto& c : bext) c = static_cast<wchar_t>(towlower(c));
            if (bext == L".json" || bext == L".csv") base.replace_extension();
            std::filesystem::path temp = base;
            temp += L".skqeedit-tmp" + std::to_wstring(skqe::platform::ProcessId());  // per process: runs may share a map document
            if (!WriteMapDocument(temp.wstring(), docOut, error)) return false;
            for (const wchar_t* e : {L".json", L".csv"}) {
                std::filesystem::path t = temp, f = base;
                t += e;
                f += e;
                moves->emplace_back(t.wstring(), f.wstring());
            }
        } else if (!WriteMapDocument(docPath, docOut, error)) {
            return false;
        }
        std::filesystem::path shown(docPath);
        std::wstring shownExt = shown.extension().wstring();
        for (auto& c : shownExt) c = static_cast<wchar_t>(towlower(c));
        if (shownExt == L".csv") shown.replace_extension(L".json");
        else if (shownExt != L".json") shown += L".json";
        *written = shown.wstring();
    }
    return true;
}

std::string StrOf(const skqe::Value& v, const char* key) {
    const skqe::Value* x = v.Find(key);
    return x && x->kind() == skqe::Value::Kind::String ? x->AsString() : std::string();
}

struct RunResult {
    std::string json;  // {"results":[...],"ok":..,...} for one plugin
    bool ok = false;
    int status = 0;    // exit code
    std::wstring mapDoc;  // the map document written, if any
    std::vector<std::string> journalOps;  // the op ids the journal got for this save
    std::vector<OpResult> results;
    float hedrVersion = 0;  // the plugin's header version (HEDR), once it opened
};

// Opens `plugin`, applies the ops in order (the first failure stops it and nothing is saved), saves, writes the map
// document. JSON for this plugin into r->json.
bool RunOne(const std::wstring& plugin, const std::vector<skqe::Value>& ops, const OutputArgs& oIn, RunResult* r) {
    OutputArgs o = oIn;
    Session s;
    if (!OpenSession(plugin, &s)) {
        r->status = 2;
        return false;
    }
    r->hedrVersion = s.editor->version();
    if (!o.data.empty()) s.editor->SetDataFolder(o.data);
    if (!o.overlays.empty()) s.editor->SetOverlayFolders(o.overlays);
    if (!o.loadOrder.empty()) {
        std::vector<std::string> names;
        std::string why;
        if (!skqe::edit::ReadLoadOrder(o.loadOrder, &names, &why)) {
            fprintf(stderr, "%ls: %s\n", PW(o.loadOrder), PW(why));
            r->status = 2;
            return false;
        }
        s.editor->SetLoadOrder(names);
        s.editor->SetLoadOrderPath(o.loadOrder);
    }
    std::string json = "{\"plugin\":";
    {
        std::string quoted;
        skqe::WriteJson(skqe::Value::Str(Narrow(plugin)), &quoted);
        json += quoted;
    }
    json += ",\"results\":[";
    const size_t resultsAt = json.size();  // the results are written here once the save and the journal have had their say
    bool ok = true;
    for (size_t i = 0; i < ops.size(); ++i) {
        skqe::Value op = ops[i];
        if (!o.targetFile.empty() && StrOf(op, "op") == "apply-map" && !op.Find("target_file")) op.Set("target_file", skqe::Value::Str(Narrow(o.targetFile)));
        OpResult res = s.editor->Apply(op);
        r->results.push_back(res);
        if (!res.ok) {
            ok = false;
            break;
        }
    }
    json += "]";
    // A refused op goes into the journal: the op, the refusal, and the earlier ops of the call that were not saved with it.
    if (!ok && o.journalRefusals && !r->results.empty()) {
        skqe::edit::JournalRefusal jr;
        jr.status = "refused";
        jr.code = r->results.back().code;
        jr.message = r->results.back().message;
        jr.op = ops[r->results.size() - 1];
        jr.seq = r->results.size();
        jr.batchSize = ops.size();
        for (size_t k = 0; k + 1 < r->results.size(); ++k) jr.notSaved.push_back(ops[k]);
        jr.dryRun = o.dryRun;
        jr.how = o.how;
        jr.input = plugin;
        jr.editor = s.editor.get();
        const std::string jw = skqe::edit::JournalRefused(jr);
        if (!jw.empty()) {
            fprintf(stderr, "warning: %s\n", jw.c_str());
            r->results.back().warnings.push_back(jw);
        }
    }
    // A new plugin an op names (a patch): it is saved in --out-dir under that name.
    if (ok && o.out.empty() && !o.outDir.empty()) {
        for (const auto& res : r->results)
            if (!res.outputName.empty()) o.out = (std::filesystem::path(o.outDir) / std::filesystem::u8path(res.outputName)).wstring();
        if (o.out.empty()) o.dryRun = true;  // an answer or an explanation: nothing was made
    }
    // A list left over its count's limit is said once per record and list for the whole run, as the plugin ends: the last op's warning
    // that says what the list ends as (an earlier one says a length it had, and none is said for a list that ends at or under the limit),
    // and the records no op's warning covers (one a FormID change or a restore left over-long, a record the run did not touch) under
    // plugin_warnings. The text is the key (the form, the type, the list and its length): no part of a file name is parsed.
    std::vector<std::string> pluginWarnings;
    if (ok) {
        auto core = [](const std::string& w) {
            const size_t at = w.rfind(" (R-SHARED-002");
            return at == std::string::npos ? w : w.substr(0, at);
        };
        const std::vector<std::string> finals = s.editor->WideListWarnings(true);
        std::set<std::string> finalCores, covered;
        for (const std::string& f : finals) finalCores.insert(core(f));
        for (size_t k = r->results.size(); k-- > 0;) {
            std::vector<std::string> kept;
            for (size_t m = r->results[k].warnings.size(); m-- > 0;) {
                std::string& w = r->results[k].warnings[m];
                if (w.size() > 15 && w.compare(w.size() - 15, 15, " (R-SHARED-002)") == 0 && (!finalCores.count(core(w)) || !covered.insert(core(w)).second)) continue;
                kept.push_back(std::move(w));
            }
            std::reverse(kept.begin(), kept.end());
            r->results[k].warnings = std::move(kept);
        }
        for (const std::string& f : finals)
            if (!covered.count(core(f))) {
                fprintf(stderr, "warning: %s\n", f.c_str());
                pluginWarnings.push_back(f);
            }
    }
    std::string saveError;
    std::vector<std::wstring> tablesWritten;  // the string tables the save writes
    // A dry run answers whether the real run would go through: the save's count refusal too.
    if (ok && o.dryRun) {
        saveError = s.editor->CountRefusal();
        if (!saveError.empty()) ok = false;
    }
    if (ok && !o.dryRun) {
        SaveOptions so;
        so.overwrite = o.overwrite;
        bool maps = false;
        if (!o.noMapDoc)
            for (const auto& res : r->results) maps = maps || res.mapApplied != nullptr;
        // With a map document, the map is written first and the plugin moved into place after it: a renumbered
        // plugin without its map can't be followed by its dependents, and a failed run leaves no output behind.
        std::wstring staged;
        std::vector<std::pair<std::wstring, std::wstring>> stagedTables;
        std::wstring stagedFolder;  // a Strings folder the save made
        if (maps) {
            so.staged = &staged;
            so.stagedTables = &stagedTables;
            so.stagedNewFolder = &stagedFolder;
        }
        std::vector<std::pair<std::wstring, std::wstring>> docMoves;
        std::vector<std::filesystem::path> madeFolders;  // folders this save made (the output's, the map document's)
        auto dropStaged = [&] {
            for (const auto& t : stagedTables) skqe::platform::RemoveFile(std::filesystem::path(t.first));
            for (const auto& t : docMoves) skqe::platform::RemoveFile(std::filesystem::path(t.first));
            skqe::platform::RemoveFile(std::filesystem::path(staged));
            if (!stagedFolder.empty()) skqe::platform::RemoveDir(std::filesystem::path(stagedFolder));  // only while empty
        };
        if (maps && !o.mapDoc.empty() && MapDocCount(r->results) > 1) {
            // --map-doc names one document; two maps would both be written there.
            saveError = "refused: this run writes " + std::to_string(MapDocCount(r->results)) +
                        " map documents (one per map: a dependent's update and a renumbering of the plugin, or two dependents' updates), and "
                        "--map-doc names one file. Leave --map-doc out (each goes to its default place) or run the ops one by one. Nothing was written.";
            ok = false;
        } else if (maps && MapDocConflict(r->results, o, &saveError)) {
            ok = false;
        } else {
            // The output's folder is made (Save refuses a game Data folder, made or not).
            std::error_code ec;
            std::filesystem::path parent = std::filesystem::absolute(o.out, ec).parent_path();
            std::string why;
            if (!parent.empty() && CanWriteOutput(o.out, true, {}, &why)) MakeFolders(parent, &madeFolders);
            tablesWritten = s.editor->TableOutputs(o.out);
            if (!s.editor->Save(o.out, so, &saveError)) {
                ok = false;
            } else if (maps) {
                if (!WriteMapDocs(r->results, plugin, staged, o, &saveError, &r->mapDoc, &docMoves, &madeFolders)) {
                    ok = false;
                    dropStaged();
                    r->mapDoc.clear();
                } else {
                    // The map document, the string tables and the plugin move into place as one: all, or none (an
                    // existing map document, tables and plugin are left as they were).
                    std::vector<std::pair<std::wstring, std::wstring>> moves = docMoves;
                    moves.insert(moves.end(), stagedTables.begin(), stagedTables.end());
                    std::error_code ec2;
                    moves.emplace_back(staged, std::filesystem::absolute(o.out, ec2).wstring());
                    std::string why2;
                    bool intact = true;
                    if (!CommitFiles(moves, &why2, &intact)) {
                        saveError = (intact ? "nothing was saved (plugin, string tables and map document left as they were): " : "the save failed: ") + why2;
                        ok = false;
                        dropStaged();
                        r->mapDoc.clear();
                    }
                }
            }
        }
        if (!ok) RemoveMadeFolders(madeFolders);
    }
    auto str = [](const std::string& v) {
        std::string q;
        skqe::WriteJson(skqe::Value::Str(v), &q);
        return q;
    };
    // The ops were fine and the save (or, in a dry run, its count check) was refused: that is journaled too.
    if (!ok && !saveError.empty() && o.journalRefusals && r->results.size() == ops.size() && (r->results.empty() || r->results.back().ok)) {
        skqe::edit::JournalRefusal jr;
        jr.status = "save_refused";
        jr.code = "save_refused";
        jr.message = saveError;
        jr.batchSize = ops.size();
        for (const auto& op : ops) jr.notSaved.push_back(op);
        jr.dryRun = o.dryRun;
        jr.how = o.how;
        jr.input = plugin;
        jr.intendedOutput = o.out;
        jr.editor = s.editor.get();
        const std::string jw = skqe::edit::JournalRefused(jr);
        if (!jw.empty()) {
            fprintf(stderr, "warning: %s\n", jw.c_str());
            if (!r->results.empty()) r->results.back().warnings.push_back(jw);
        }
    }
    // The saved plugin goes into the journal (a journal that cannot be written is a warning: the plugin is saved all the same).
    if (ok && !o.dryRun) {
        skqe::edit::JournalSaveInfo ji;
        ji.how = o.how;
        ji.input = plugin;
        ji.output = o.out;
        const std::string jw = skqe::edit::JournalSaved(*s.editor, ji, o.journalDefer, &r->journalOps);
        if (!jw.empty()) {
            fprintf(stderr, "warning: %s\n", jw.c_str());
            if (!r->results.empty()) r->results.back().warnings.push_back(jw);
            json += ",\"journal_warning\":" + str(jw);
        }
        if (!r->journalOps.empty()) {
            json += ",\"journal_ops\":[";
            for (size_t i = 0; i < r->journalOps.size(); ++i) json += (i ? "," : "") + str(r->journalOps[i]);
            json += "]";
        }
    }
    {
        // The results, as the ops (and then the journal) left them.
        std::string joined;
        for (size_t i = 0; i < r->results.size(); ++i) joined += (i ? "," : "") + ResultJson(r->results[i]);
        json.insert(resultsAt, joined);
    }
    if (!pluginWarnings.empty()) {
        json += ",\"plugin_warnings\":[";
        for (size_t i = 0; i < pluginWarnings.size(); ++i) json += (i ? "," : "") + str(pluginWarnings[i]);
        json += "]";
    }
    json += ",\"ok\":" + std::string(ok ? "true" : "false");
    if (!saveError.empty()) json += ",\"save_error\":" + str(saveError);
    if (ok && !o.dryRun) json += ",\"saved\":" + str(Narrow(o.out));
    if (ok && !o.dryRun && s.editor->localized()) {
        // A localized plugin reads its text from tables named after it, beside it: say so when there are none.
        std::error_code ec;
        fs::path out = fs::absolute(o.out, ec);
        fs::path table = out.parent_path() / L"Strings" / (out.stem().wstring() + L"_english.STRINGS");
        if (!fs::exists(table, ec)) {
            if (tablesWritten.empty()) {
                json += ",\"strings_note\":" + str("the plugin is localized and no string tables were written (no text changed): it reads its text from " +
                                                   Narrow(table.wstring()) + " and the .DLSTRINGS / .ILSTRINGS beside it; copy its tables there");
            } else {
                // Some languages' tables were written (the ones an op changed), english not: name both sides.
                std::string names;
                for (const auto& w : tablesWritten) names += (names.empty() ? "" : ", ") + Narrow(fs::path(w).filename().wstring());
                json += ",\"strings_note\":" + str("string tables written: " + names + "; the plugin's other tables (english: " + Narrow(table.wstring()) +
                                                   " and its .DLSTRINGS / .ILSTRINGS, and any other language's) were not changed and are not beside the output: copy them there");
            }
        }
    }
    if (o.noMapDoc) {
        json += ",\"note\":" + str("--no-map-doc: no FormID map document was written. Not recommended: without it, later skqe-w runs (apply-map on "
                                   "dependents, --dependents updates, undo) can't follow a renumbering of this plugin.");
    }
    if (ok && !r->mapDoc.empty()) {
        json += ",\"map_document\":" + str(Narrow(r->mapDoc));
        json += ",\"note\":" + str("FormID map written to " + Narrow(r->mapDoc) +
                                   " (and .csv). Keep it and publish it with the plugin: it is what updates plugins made against the old IDs.");
    }
    json += "}";
    r->json = json;
    r->ok = ok;
    r->status = ok ? 0 : 1;
    return ok;
}

// The plugins of --load-order (found in --data) that have `target` as a master, in load order. Plugins the load
// order lists that are not in --data go to missing, ones that don't open to unreadable (with why).
bool FindDependents(const OutputArgs& o, const std::string& target, std::vector<std::wstring>* out, std::vector<std::string>* missing,
                    std::vector<std::string>* unreadable, std::string* error) {
    // The full load order, as the game (and skqe build-db) builds it: skqe::LoadOrder (db_build.h), the one shared
    // function: the five base masters, Skyrim.ccc, the starred plugins.txt lines, every master before the others. Only
    // plugins with a file in --data are in it; a starred line without its file is reported missing.
    std::vector<std::string> active;
    if (!skqe::ReadPluginsTxt(o.loadOrder, &active, error)) return false;
    skqe::BuildOptions bo;
    bo.data = o.data;
    bo.loadOrderFile = o.loadOrder;
    std::string orderError;
    const std::vector<std::string> ordered = skqe::LoadOrder(bo, nullptr, &orderError);
    if (!orderError.empty()) {
        *error = orderError;
        return false;
    }
    auto lowerOf = [](std::string n) {
        for (auto& c : n) c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
        return n;
    };
    std::set<std::string> inOrder;
    for (const auto& n : ordered) inOrder.insert(lowerOf(n));
    for (const auto& n : active)
        if (!inOrder.count(lowerOf(n))) missing->push_back(n);
    const std::string low = lowerOf(target);
    for (const auto& n : ordered) {
        if (lowerOf(n) == low) continue;
        std::wstring w = skqe::platform::FromUtf8(n);
        std::filesystem::path path = std::filesystem::path(o.data) / w;
        std::string err;
        auto doc = Document::Open(path.wstring(), &err);
        if (!doc) {
            unreadable->push_back(n + ": " + err);
            continue;
        }
        for (const auto& m : MastersOfDocument(*doc)) {
            std::string lm = m;
            for (auto& c : lm) c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
            if (lm == low) {
                out->push_back(path.wstring());
                break;
            }
        }
    }
    return true;
}

static bool IsTes4(const Node& n) { return !n.isGroup && n.sig() == Sig{'T', 'E', 'S', '4'}; }

// The plugins of the load order (--load-order, files in --data) that have `target` as a master, as a JSON list in
// load order: for each, how many of its records carry the target's index and are the target's records (overrides)
// or not (injected; counted against the target in --data, when it is there). Plugins missing from --data or
// unreadable go to *missing / *unreadable.
bool DependentsJson(const OutputArgs& o, const std::string& target, std::string* listJson, std::string* error,
                    std::vector<std::string>* missingOut = nullptr, std::vector<std::string>* unreadableOut = nullptr) {
    std::vector<std::wstring> deps;
    std::vector<std::string> missing, unreadable;
    if (!FindDependents(o, target, &deps, &missing, &unreadable, error)) return false;
    if (missingOut) *missingOut = missing;
    if (unreadableOut) *unreadableOut = unreadable;
    // The target's own object IDs, from its copy in --data.
    std::set<uint32_t> own;
    bool haveTarget = false;
    {
        std::string why;
        auto td = Document::Open((std::filesystem::path(o.data) / std::filesystem::u8path(target)).wstring(), &why);
        if (td) {
            haveTarget = true;
            const uint32_t self = static_cast<uint32_t>(MastersOfDocument(*td).size());
            std::function<void(const Node&)> walk = [&](const Node& n) {
                for (const auto& c : n.children) {
                    if (c->isGroup) walk(*c);
                    else if (!IsTes4(*c) && c->formId() >> 24 >= self)
                        own.insert(c->formId() & 0xFFFFFF);
                }
            };
            walk(td->root());
        }
    }
    skqe::Value list = skqe::Value::List();
    for (const auto& d : deps) {
        std::string why;
        auto doc = Document::Open(d, &why);
        if (!doc) continue;
        const auto masters = MastersOfDocument(*doc);
        uint32_t t = UINT32_MAX;
        for (size_t i = 0; i < masters.size(); ++i)
            if (Lower(masters[i]) == Lower(target)) t = static_cast<uint32_t>(i);
        int64_t overrides = 0, injected = 0;
        std::function<void(const Node&)> walk = [&](const Node& n) {
            for (const auto& c : n.children) {
                if (c->isGroup) {
                    walk(*c);
                } else if (c->formId() >> 24 == t && !IsTes4(*c)) {
                    if (!haveTarget || own.count(c->formId() & 0xFFFFFF)) ++overrides;
                    else ++injected;
                }
            }
        };
        walk(doc->root());
        skqe::Value v = skqe::Value::Map();
        v.Set("plugin", skqe::Value::Str(Narrow(std::filesystem::path(d).filename().wstring())));
        v.Set("records_with_its_index", skqe::Value::Int(overrides + injected));
        if (haveTarget) {
            v.Set("overrides", skqe::Value::Int(overrides));
            v.Set("injected", skqe::Value::Int(injected));
        }
        list.Items().push_back(std::move(v));
    }
    listJson->clear();
    skqe::WriteJson(list, listJson);
    return true;
}

// skqe-w list-dependents <plugin> --load-order <plugins.txt> [--data <folder>]: the plugins that have it as a master.
int CmdListDependents(const std::vector<std::wstring>& args) {
    std::wstring plugin;
    OutputArgs o;
    for (size_t i = 0; i < args.size(); ++i) {
        if (args[i] == L"--load-order" && i + 1 < args.size()) o.loadOrder = args[++i];
        else if (args[i] == L"--data" && i + 1 < args.size()) o.data = args[++i];
        else if (args[i].rfind(L"--", 0) == 0) {
            fprintf(stderr, "unknown option %ls\n", PW(args[i]));
            return 2;
        } else plugin = args[i];
    }
    if (plugin.empty() || o.loadOrder.empty()) {
        fprintf(stderr, "usage: skqe-w list-dependents <plugin> --load-order <plugins.txt> [--data <folder>]\n");
        return 2;
    }
    if (o.data.empty()) o.data = std::filesystem::path(plugin).parent_path().wstring();
    const std::string name = Narrow(std::filesystem::path(plugin).filename().wstring());
    std::string list, err;
    std::vector<std::string> missing, unreadable;
    if (!DependentsJson(o, name, &list, &err, &missing, &unreadable)) {
        fprintf(stderr, "%s\n", err.c_str());
        return 2;
    }
    skqe::Value mv = skqe::Value::List(), uv = skqe::Value::List();
    for (const auto& x : missing) mv.Items().push_back(skqe::Value::Str(x));
    for (const auto& x : unreadable) uv.Items().push_back(skqe::Value::Str(x));
    std::string q, ms, us;
    skqe::WriteJson(skqe::Value::Str(name), &q);
    skqe::WriteJson(mv, &ms);
    skqe::WriteJson(uv, &us);
    printf("{\"plugin\":%s,\"dependents\":%s,\"missing_plugins\":%s,\"unreadable_plugins\":%s,\"ok\":true}\n", q.c_str(), list.c_str(), ms.c_str(), us.c_str());
    return 0;
}

// compact-light or renumber with --dependents: the plugin's map made in memory, keeping free the IDs that the load order's
// patches inject into it (unless the user accepts a patch's injections: those get IDs of their own), written to a
// temporary map document for the apply-map run that follows. *result is the op's JSON result (changes, warnings, the
// IDs kept free). False with *error empty: the op was refused, and *result says why.
bool CompactLightMap(const std::wstring& plugin, const skqe::Value& op, const OutputArgs& o, std::wstring* mapPath, std::string* result,
                     std::string* error) {
    OutputArgs dry = o;
    dry.dryRun = true;
    dry.journalRefusals = false;  // the command's own probe: the run that follows is the one the user asked for
    RunResult r;
    RunOne(plugin, {op}, dry, &r);
    if (!r.ok || r.results.empty() || !r.results.back().mapApplied) {
        *result = r.json.empty() ? "{\"ok\":false}" : r.json;
        return false;
    }
    MapDocument m = r.results.back().mapApplied->source;
    // IDs that patches inject into the plugin are not kept free (such a patch is anomalous: reported, never honoured);
    // only a "reserve" given in the op is.
    *result = ResultJson(r.results.back());
    m.original = {};  // the file the map was made from: this one
    IdentityOf(plugin, &m.original);
    m.compacted = {};
    std::filesystem::path tmp = std::filesystem::temp_directory_path() / (L"skqeedit_compact_" + std::to_wstring(skqe::platform::ProcessId()) + L".json");
    if (!WriteMapDocument(tmp.wstring(), m, error)) return false;
    *mapPath = tmp.wstring();
    return true;
}

int RunOps(const std::wstring& plugin, const std::vector<skqe::Value>& ops, const OutputArgs& o) {
    if (o.out.empty() && o.outDir.empty() && !o.dryRun) {
        fprintf(stderr, "give --out <file>, or --dry-run\n");
        return 2;
    }
    uint64_t start, stop;  // milliseconds
    start = skqe::platform::TickMs();
    auto finish = [&](const std::string& body, bool ok) {
        stop = skqe::platform::TickMs();
        std::string json = body;
        json.pop_back();  // the closing brace
        json += ",\"ms\":" + std::to_string(static_cast<long long>(stop - start)) + "}";
        puts(json.c_str());
        return ok ? 0 : 1;
    };
    if (!o.dependents) {
        RunResult r;
        if (!RunOne(plugin, ops, o, &r) && r.json.empty()) return r.status;
        // A plugin renumbered without --dependents, with --load-order and --data: the plugins of the load order
        // that have it as a master are listed, not updated (they still point at the old IDs).
        if (r.ok && !o.loadOrder.empty() && !o.data.empty() && !r.results.empty() && r.results.back().mapApplied &&
            r.results.back().mapApplied->asTarget && !r.json.empty() && r.json.back() == '}') {
            const std::string name = Narrow(std::filesystem::path(plugin).filename().wstring());
            std::string list, err;
            if (DependentsJson(o, name, &list, &err)) {
                r.json.pop_back();
                std::string note;
                skqe::WriteJson(skqe::Value::Str("these plugins of the load order have " + name +
                                                 " as a master and were not updated: they still point at the old IDs. Apply the map document to "
                                                 "each (apply-map <plugin> --map <document>), or run again with --dependents."),
                                &note);
                r.json += ",\"dependents_not_updated\":" + list + ",\"dependents_note\":" + note + "}";
            }
        }
        return finish(r.json, r.ok);
    }

    // --dependents: one apply-map on the map's own plugin, then the same map on every plugin of the load order that has
    // it as a master. All are checked in memory first; if any is refused, nothing is written.
    const std::string firstOp = ops.size() == 1 ? StrOf(ops[0], "op") : std::string();
    const bool makesMap = firstOp == "compact-light" || firstOp == "renumber";  // the op makes its map itself
    if ((firstOp != "apply-map" && !makesMap) || o.loadOrder.empty() || o.data.empty() || o.dryRun) {
        fprintf(stderr, "--dependents takes one apply-map, compact-light or renumber op on the map's own plugin, with --load-order, --data and --out\n");
        return 2;
    }
    std::string err;
    std::string compacted;  // compact-light / renumber: its result (JSON), with the IDs it kept free
    std::wstring mapPath;   // replaced below when injections are accepted
    struct TempFile {       // a temporary map document (.json and .csv), deleted when the run ends
        std::wstring path;
        ~TempFile() {
            if (path.empty()) return;
            skqe::platform::RemoveFile(std::filesystem::path(path));
            skqe::platform::RemoveFile(std::filesystem::path(path).replace_extension(L".csv"));
        }
    } tempCompact;
    if (makesMap) {
        if (!CompactLightMap(plugin, ops[0], o, &mapPath, &compacted, &err)) {
            if (err.empty()) return finish(compacted, false);
            fprintf(stderr, "%s\n", err.c_str());
            return 2;
        }
        tempCompact.path = mapPath;
    } else {
        mapPath = std::filesystem::u8path(StrOf(ops[0], "map")).wstring();
    }
    MapDocument m;
    if (!ReadMapDocument(mapPath, &m, &err)) {
        fprintf(stderr, "%s\n", err.c_str());
        return 2;
    }
    auto quoted = [](const std::string& v) {
        std::string q;
        skqe::WriteJson(skqe::Value::Str(v), &q);
        return q;
    };
    auto quotedList = [](const std::vector<std::string>& v) {
        skqe::Value l = skqe::Value::List();
        for (const auto& x : v) l.Items().push_back(skqe::Value::Str(x));
        std::string q;
        skqe::WriteJson(l, &q);
        return q;
    };
    // The plugin given must be the map's own: run on a dependent, the dependents found would include it again and
    // the map's plugin would never be renumbered.
    const std::string targetName = StrOf(ops[0], "target").empty() ? m.plugin : StrOf(ops[0], "target");
    if (Lower(Narrow(std::filesystem::path(plugin).filename().wstring())) != Lower(targetName)) {
        return finish("{\"ok\":false,\"code\":\"not_the_map_plugin\",\"message\":" +
                          quoted("refused: --dependents runs on the map's own plugin, " + targetName + "; " +
                                 Narrow(std::filesystem::path(plugin).filename().wstring()) +
                                 " is not it (to update one dependent, leave out --dependents). Nothing was written.") +
                          "}",
                      false);
    }
    std::vector<std::wstring> deps;
    std::vector<std::string> missing, unreadable;
    if (!FindDependents(o, targetName, &deps, &missing, &unreadable, &err)) {
        fprintf(stderr, "%s\n", err.c_str());
        return 2;
    }
    std::string missingJson;
    if (!missing.empty()) missingJson += ",\"missing_plugins\":" + quotedList(missing);
    if (!unreadable.empty()) missingJson += ",\"unreadable_plugins\":" + quotedList(unreadable);
    if ((!missing.empty() || !unreadable.empty()) && !o.allowMissing) {
        return finish("{\"ok\":false,\"code\":\"plugins_missing\"" + missingJson + ",\"message\":" +
                          quoted("refused: " + std::to_string(missing.size()) + " plugin(s) of the load order are not in --data and " +
                                 std::to_string(unreadable.size()) + " don't read, so dependents of " + targetName +
                                 " among them would be left on the old IDs. Point --data at the folder that holds every plugin, or give "
                                 "--allow-missing to go ahead without them. Nothing was written.") +
                          "}",
                      false);
    }
    const std::filesystem::path outDir = std::filesystem::path(o.out).parent_path();
    std::vector<skqe::Value> runOps = ops;
    if (makesMap) {
        // From here on the map compact-light or renumber made is applied like any other map document.
        skqe::Value a = skqe::Value::Map();
        a.Set("op", skqe::Value::Str("apply-map"));
        a.Set("map", skqe::Value::Str(Narrow(mapPath)));
        // compact-light's "force" passes its own refusal (an ESL-flagged plugin), not the apply-map checks of the
        // dependents; renumber's "force" is force-identity as before.
        for (const char* k : {"force", "force-identity", "force-possible"})
            if (const skqe::Value* f = ops[0].Find(k))
                if (firstOp != "compact-light" || std::string(k) != "force") a.Set(k, *f);
        runOps = {a};
    }
    std::string accepted;  // JSON: the injections renumbered
    TempFile tempMap;

    // --accept-injections: the user reviewed these patches and accepts the records they inject. Those records get IDs
    // counting down from 0xFFF (lowest old ID first); every one of those IDs must be free in the renumbered plugin,
    // else nothing happens. They join the map as rows "injected by <patch>; accepted by the user", so the patches
    // and everything that points at those records follow the same map.
    if (!o.acceptInjections.empty() && firstOp == "renumber") {
        fprintf(stderr, "--accept-injections works with apply-map and compact-light; renumber keeps injected IDs free (reserve)\n");
        return 2;
    }
    if (!o.acceptInjections.empty()) {
        struct Inj {
            std::string type, edid;
            std::vector<std::string> by;
        };
        std::map<uint32_t, Inj> inj;
        for (const auto& want : o.acceptInjections) {
            std::wstring found;
            for (const auto& d : deps)
                if (Lower(Narrow(std::filesystem::path(d).filename().wstring())) == Lower(want)) found = d;
            if (found.empty()) {
                fprintf(stderr, "--accept-injections %s: not a plugin of the load order that has %s as a master\n", want.c_str(), m.plugin.c_str());
                return 2;
            }
            auto doc = Document::Open(found, &err);
            if (!doc) {
                fprintf(stderr, "%s: %s\n", want.c_str(), err.c_str());
                return 2;
            }
            // compact-light: what the patch injects into the plugin as it is now (as the run without the flag finds
            // it), not against the map just made, where an injected record that happens to match the record the map
            // puts on its ID would read as made for a compacted copy.
            MapDocument against = m;
            if (makesMap)
                for (auto& row : against.rows) row.newId = row.oldId;
            auto list = InjectedRecordsOf(*doc, m.plugin, against);
            if (list.empty()) {
                fprintf(stderr, "--accept-injections %s: it injects no records into %s\n", want.c_str(), m.plugin.c_str());
                return 2;
            }
            for (const auto& r : list) {
                Inj& e = inj[r.objectId];
                if (e.type.empty()) {
                    e.type = r.type;
                    e.edid = r.editorId;
                }
                e.by.push_back(Narrow(std::filesystem::path(found).filename().wstring()));
            }
        }
        // The renumbered plugin's IDs after the map, and the lowest ID it may hold.
        std::map<uint32_t, uint32_t> holder;  // final ID -> old ID
        for (const auto& r : m.rows) holder[r.placed ? r.newId : r.oldId] = r.oldId;
        Session ts;
        if (!OpenSession(plugin, &ts)) return 2;
        const uint32_t floor = ts.editor->version() < skqe::edit::kHedr171 ? 0x800 : 0x001;
        const uint32_t n = static_cast<uint32_t>(inj.size());
        std::string why;
        if (n > 0x1000 - floor) {
            why = std::to_string(n) + " injected records don't fit between 0xFFF and " + skqe::edit::Hex6Id(floor);
        } else {
            uint32_t id = 0xFFF;
            for (auto& [old, e] : inj) {
                auto h = holder.find(id);
                if (h != holder.end()) {
                    why = "ID " + skqe::edit::Hex6Id(id) + " is not free: record " + skqe::edit::Hex6Id(h->second) + " of " + m.plugin + " holds it";
                    break;
                }
                --id;
            }
        }
        if (!why.empty()) {
            std::string q;
            skqe::WriteJson(skqe::Value::Str("refused: the accepted injections can't be renumbered down from 0xFFF (" + why + "). Nothing was written."), &q);
            return finish("{\"ok\":false,\"message\":" + q + "}", false);
        }
        skqe::Value list = skqe::Value::List();
        uint32_t id = 0xFFF;
        for (auto& [old, e] : inj) {
            MapRow r;
            r.oldId = old;
            r.newId = id--;
            r.type = e.type;
            r.editorId = e.edid;
            std::string names;
            for (const auto& b : e.by) names += (names.empty() ? "" : ", ") + b;
            r.how = std::string(kInjectedHowPrefix) + names + "; accepted by the user";
            skqe::Value v = skqe::Value::Map();
            v.Set("old_id", skqe::Value::Str(skqe::edit::Hex6Id(r.oldId)));
            v.Set("new_id", skqe::Value::Str(skqe::edit::Hex6Id(r.newId)));
            v.Set("type", skqe::Value::Str(r.type));
            v.Set("editor_id", skqe::Value::Str(r.editorId));
            v.Set("injected_by", skqe::Value::Str(names));
            list.Items().push_back(std::move(v));
            m.rows.push_back(std::move(r));
        }
        std::sort(m.rows.begin(), m.rows.end(), [](const MapRow& a, const MapRow& b) { return a.oldId < b.oldId; });
        skqe::WriteJson(list, &accepted);
        // The map with those rows, for this run.
        std::filesystem::path tmp = std::filesystem::temp_directory_path() / (L"skqeedit_map_" + std::to_wstring(skqe::platform::ProcessId()) + L".json");
        if (!WriteMapDocument(tmp.wstring(), m, &err)) {
            fprintf(stderr, "%s\n", err.c_str());
            return 2;
        }
        mapPath = tmp.wstring();
        tempMap.path = mapPath;
        std::filesystem::path tmpCsv = tmp;
        tmpCsv.replace_extension(L".csv");
        skqe::platform::RemoveFile(tmpCsv);
        runOps[0].Set("map", skqe::Value::Str(Narrow(mapPath)));
    }

    // Pass 1, in memory: the target and every dependent. A dependent that injects records into the target, was made
    // for a compacted copy of it, or points at IDs of it the map doesn't explain is an anomalous patch: left as it
    // was and reported, the rest go ahead. Any other refusal stops everything. The user's target is not checked
    // here (it is the one being renumbered); pass 2 checks each dependent against the target just written.
    for (auto& op : runOps) op.Set("check_target", skqe::Value::Bool(false));
    // The plugin itself runs the map and, with compact-light --esl, then gets the ESL flag and its light next object
    // ID (apply-map's "esl" key does that for the map's own plugin); the dependents run the map only.
    std::vector<skqe::Value> targetOps = runOps;
    if (firstOp == "compact-light") {
        const skqe::Value* esl = ops[0].Find("esl");
        if (esl && esl->kind() == skqe::Value::Kind::Bool && esl->AsBool()) targetOps[0].Set("esl", skqe::Value::Bool(true));
    }
    // The dependent header rule: a dependent with HEDR below 1.71 reads every object ID below 0x800 as Skyrim.esm's, so
    // one that would receive a new ID there must be resaved in the Creation Kit first.
    struct OldHeaderDependent {
        std::string plugin;
        float version;
        std::vector<std::string> ids;
    };
    std::vector<OldHeaderDependent> oldHeader;
    std::string body = "{\"dependents_found\":" + std::to_string(deps.size()) + missingJson + ",\"check\":[";
    bool allOk = true;
    std::vector<AnomalousPatch> anomalous;
    std::vector<std::string> anomalousCodes;
    std::set<std::wstring> skip;
    std::vector<OpResult> targetCheck;
    {
        OutputArgs dry = o;
        dry.dryRun = true;
        std::vector<std::wstring> all{plugin};
        all.insert(all.end(), deps.begin(), deps.end());
        for (size_t i = 0; i < all.size(); ++i) {
            RunResult r;
            OutputArgs one = dry;
            one.journalRefusals = i == 0;  // the target's refusal is the user's; a dependent's probe says what that run would skip
            RunOne(all[i], i == 0 ? targetOps : runOps, one, &r);
            if (i == 0) targetCheck = r.results;
            if (r.ok && i > 0 && r.hedrVersion < skqe::edit::kHedr171 && !r.results.empty() && r.results.back().mapApplied) {
                OldHeaderDependent od;
                od.plugin = Narrow(std::filesystem::path(all[i]).filename().wstring());
                od.version = r.hedrVersion;
                for (const auto& row : r.results.back().mapApplied->used)
                    if (row.newId != row.oldId && row.newId < 0x800) od.ids.push_back(skqe::edit::Hex6Id(row.oldId) + " -> " + skqe::edit::Hex6Id(row.newId));
                if (!od.ids.empty()) oldHeader.push_back(std::move(od));
            }
            if (r.ok) continue;
            const std::string code = r.results.empty() ? std::string() : r.results.back().code;
            if (i > 0 && (code == "injected_records" || code == "made_for_compacted_copy" || code == "new_id_references" || code == "dangling_references")) {
                AnomalousPatch a;
                a.plugin = Narrow(std::filesystem::path(all[i]).filename().wstring());
                IdentityOf(all[i], &a.identity);
                a.records = r.results.back().possibleMisses;
                if (code == "made_for_compacted_copy")
                    a.status = "not updated: made for a compacted copy of " + targetName +
                               " (its records sit at the map's new IDs with the type and editor ID of the records there); it goes with a compacted " +
                               targetName + " numbered like this map";
                else if (code == "new_id_references")
                    a.status = "not updated: points at new IDs of " + targetName + " that the copy the map was made from doesn't have; made for a compacted copy or "
                               "another version of " + targetName;
                else if (code == "dangling_references")
                    a.status = "not updated: points at IDs of " + targetName + " the map doesn't list, inside its new IDs; made for another version of " + targetName;
                anomalous.push_back(std::move(a));
                anomalousCodes.push_back(code);
                skip.insert(all[i]);
                continue;
            }
            allOk = false;
            if (body.back() != '[') body += ",";
            body += r.json.empty() ? "{\"ok\":false}" : r.json;
        }
    }
    body += "]";
    if (!allOk) {
        body += ",\"ok\":false,\"message\":\"refused: nothing was written (the refusals are under check)\"}";
        return finish(body, false);
    }
    if (!oldHeader.empty()) {
        std::string names, detail;
        for (const auto& od : oldHeader) {
            names += (names.empty() ? "" : ", ") + od.plugin;
            std::string ids;
            for (size_t k = 0; k < od.ids.size() && k < 5; ++k) ids += (ids.empty() ? "" : ", ") + od.ids[k];
            if (od.ids.size() > 5) ids += ", ... (" + std::to_string(od.ids.size()) + " in all)";
            detail += (detail.empty() ? "" : "; ") + od.plugin + " (" + std::to_string(od.ids.size()) + " ID(s): " + ids + ")";
        }
        skqe::Value list = skqe::Value::List();
        for (const auto& od : oldHeader) {
            skqe::Value v = skqe::Value::Map();
            v.Set("plugin", skqe::Value::Str(od.plugin));
            v.Set("ids", skqe::Value::Int(static_cast<int64_t>(od.ids.size())));
            list.Items().push_back(std::move(v));
        }
        std::string listJson;
        skqe::WriteJson(list, &listJson);
        body += ",\"ok\":false,\"code\":\"dependent_header\",\"dependents_old_header\":" + listJson + ",\"message\":" +
                quoted("refused: " + names + " (HEDR below 1.71) would receive new object IDs below 0x800, which a plugin with an old header reads as "
                       "Skyrim.esm forms: " + detail + ". Resave these in the Creation Kit now, before compacting " + targetName + ". Nothing was written.") +
                "}";
        return finish(body, false);
    }
    // Still pass 1: every file pass 2 would write must be writable (not into a game Data folder, not over an existing
    // file without --overwrite, not over an input, its folder there or makeable), and an existing map document must
    // be of this map. Else nothing is written: a half-written set would leave some plugins on old IDs and some on new.
    {
        std::vector<std::wstring> inputs{plugin};
        inputs.insert(inputs.end(), deps.begin(), deps.end());
        std::vector<std::string> problems;
        std::set<std::wstring> seen;
        auto check = [&](const std::wstring& out, bool overwrite) {
            std::wstring key = std::filesystem::absolute(out).wstring();
            for (auto& c : key) c = static_cast<wchar_t>(towlower(c));
            if (!seen.insert(key).second) {
                problems.push_back(Narrow(out) + ": written twice");
                return;
            }
            std::string why;
            if (!CanWriteOutput(out, overwrite, inputs, &why)) problems.push_back(Narrow(out) + ": " + why);
        };
        check(o.out, o.overwrite);
        for (const auto& d : deps)
            if (!skip.count(d)) check((outDir / std::filesystem::path(d).filename()).wstring(), o.overwrite);
        if (!o.noMapDoc) {
            for (const auto& r : targetCheck) {
                if (!r.mapApplied) continue;
                std::filesystem::path json = MapDocJson(MapDocPathOf(o, *r.mapApplied)), csv = json;
                csv.replace_extension(L".csv");
                check(json.wstring(), true);
                check(csv.wstring(), true);
            }
            std::string why;
            if (MapDocConflict(targetCheck, o, &why)) problems.push_back(why);
        }
        if (!problems.empty()) {
            body += ",\"ok\":false,\"code\":\"cannot_write\",\"output_problems\":" + quotedList(problems) +
                    ",\"message\":\"refused: some outputs can't be written, so nothing was written\"}";
            return finish(body, false);
        }
    }
    // Pass 2: the target, its map document, then each dependent with that document, each checked against the
    // target just written.
    RunResult t;
    RunOne(plugin, targetOps, o, &t);
    body = "{" + (compacted.empty() ? std::string() : (firstOp == "renumber" ? "\"renumber\":" : "\"compact_light\":") + compacted + ",") + "\"target\":" + t.json + missingJson + ",\"dependents\":[";
    bool ok = t.ok;
    if (ok) {
        skqe::Value depOp = skqe::Value::Map();
        depOp.Set("op", skqe::Value::Str("apply-map"));
        depOp.Set("map", skqe::Value::Str(Narrow(t.mapDoc.empty() ? mapPath : t.mapDoc)));
        depOp.Set("target_file", skqe::Value::Str(Narrow(o.out)));
        // The force flags pass 1 checked the dependents with: pass 2 must apply the same op, or a dependent pass 1
        // accepted would be refused after the target is written.
        for (const char* k : {"force", "force-identity", "force-possible"})
            if (const skqe::Value* f = runOps[0].Find(k)) depOp.Set(k, *f);
        bool first = true;
        for (size_t i = 0; i < deps.size(); ++i) {
            if (skip.count(deps[i])) continue;
            OutputArgs d = o;
            d.out = (outDir / std::filesystem::path(deps[i]).filename()).wstring();
            d.mapDoc = t.mapDoc;
            RunResult r;
            RunOne(deps[i], {depOp}, d, &r);
            if (!first) body += ",";
            first = false;
            body += r.json.empty() ? "{\"ok\":false}" : r.json;
            ok = ok && r.ok;
        }
    }
    body += "]";
    if (!accepted.empty()) body += ",\"accepted_injections\":" + accepted;
    // The anomalous patches: in the result and in the map document.
    if (!anomalous.empty()) {
        skqe::Value list = skqe::Value::List();
        for (const auto& a : anomalous) {
            skqe::Value av = skqe::Value::Map();
            av.Set("plugin", skqe::Value::Str(a.plugin));
            av.Set("code", skqe::Value::Str(anomalousCodes[&a - anomalous.data()]));
            av.Set("records", skqe::Value::Int(static_cast<int64_t>(a.records.size())));
            av.Set("status", skqe::Value::Str(a.status.empty() ? "not updated: injects records into " + m.plugin + "; most likely an out-of-date patch, replace it" : a.status));
            list.Items().push_back(std::move(av));
        }
        std::string q;
        skqe::WriteJson(list, &q);
        body += ",\"anomalous_patches\":" + q;
        if (ok && !t.mapDoc.empty()) {
            MapDocument written;
            std::string why;
            if (ReadMapDocument(t.mapDoc, &written, &why)) {
                written.anomalous = anomalous;
                if (!WriteMapDocument(t.mapDoc, written, &why)) ok = false;
            } else {
                ok = false;
            }
        }
    }
    body += ",\"ok\":" + std::string(ok ? "true" : "false");
    if (!t.mapDoc.empty()) {
        std::string q;
        skqe::WriteJson(skqe::Value::Str("FormID map written to " + Narrow(t.mapDoc) + " (and .csv), with a section for each of the " +
                                         std::to_string(deps.size() - anomalous.size()) + " dependents updated" +
                                         (anomalous.empty() ? std::string() : " and the " + std::to_string(anomalous.size()) +
                                          " anomalous patch(es) left as they were (see anomalous_patches)") +
                                         ". Keep it and publish it with the plugin: it is what updates plugins made against the old IDs."),
                        &q);
        body += ",\"note\":" + q;
    }
    body += "}";
    return finish(body, ok);
}

int CmdApply(const std::vector<std::wstring>& args) {
    std::wstring plugin, opsPath;
    OutputArgs o;
    o.how = "apply";
    for (size_t i = 0; i < args.size(); ++i) {
        if (args[i] == L"--ops" && i + 1 < args.size()) opsPath = args[++i];
        else if (args[i] == L"--out" && i + 1 < args.size()) o.out = args[++i];
        else if (args[i] == L"--data" && i + 1 < args.size()) o.data = args[++i];
        else if (args[i] == L"--load-order" && i + 1 < args.size()) o.loadOrder = args[++i];
        else if (args[i] == L"--overwrite") o.overwrite = true;
        else if (args[i] == L"--dry-run") o.dryRun = true;
        else if (args[i] == L"--map-doc" && i + 1 < args.size()) o.mapDoc = args[++i];
        else if (args[i] == L"--no-map-doc") o.noMapDoc = true;
        else if (args[i] == L"--dependents") o.dependents = true;
        else if (args[i] == L"--accept-injections" && i + 1 < args.size()) o.acceptInjections.push_back(Narrow(args[++i]));
        else if (args[i] == L"--allow-missing") o.allowMissing = true;
        else if (args[i] == L"--target-file" && i + 1 < args.size()) o.targetFile = args[++i];
        else plugin = args[i];
    }
    std::string text, err;
    if (plugin.empty() || opsPath.empty() || !ReadFileText(opsPath, &text)) {
        fprintf(stderr, "usage: skqe-w apply <plugin> --ops ops.json [--data <masters folder>] [--load-order <plugins.txt>] (--out <file> | --dry-run) [--overwrite]\n");
        return 2;
    }
    skqe::Value list;
    if (!skqe::ParseJson(text, &list, &err) || list.kind() != skqe::Value::Kind::List) {
        fprintf(stderr, "%ls: %s\n", PW(opsPath), err.empty() ? "expected a JSON list of ops" : PW(err));
        return 2;
    }
    return RunOps(plugin, list.Items(), o);
}

// The bytes of an empty plugin with a header as the Creation Kit writes one: TES4 at form version 44, HEDR 1.71 (no records,
// next object ID 0x800), INTV 1.
std::vector<uint8_t> EmptyPluginBytes() {
    std::vector<uint8_t> body;
    auto put32 = [](std::vector<uint8_t>* b, uint32_t v) {
        for (int k = 0; k < 4; ++k) b->push_back(static_cast<uint8_t>(v >> (8 * k)));
    };
    for (char c : std::string("HEDR")) body.push_back(static_cast<uint8_t>(c));
    body.push_back(12), body.push_back(0);
    const float version = 1.71f;
    uint32_t vbits;
    std::memcpy(&vbits, &version, 4);
    put32(&body, vbits);
    put32(&body, 0);
    put32(&body, 0x800);
    for (char c : std::string("INTV")) body.push_back(static_cast<uint8_t>(c));
    body.push_back(4), body.push_back(0);
    put32(&body, 1);
    std::vector<uint8_t> file;
    for (char c : std::string("TES4")) file.push_back(static_cast<uint8_t>(c));
    put32(&file, static_cast<uint32_t>(body.size()));
    put32(&file, 0);
    put32(&file, 0);
    put32(&file, 0);
    file.push_back(44), file.push_back(0);
    file.push_back(0), file.push_back(0);
    file.insert(file.end(), body.begin(), body.end());
    return file;
}

// skqe-w <op> <plugin> --key value ...: one op built from flags.
int CmdOneOp(const std::wstring& opName, const std::vector<std::wstring>& args) {
    std::wstring plugin, pluginOpt;
    OutputArgs o;
    o.how = "flag";
    skqe::Value op = skqe::Value::Map();
    op.Set("op", skqe::Value::Str(Narrow(opName)));
    // These are never numbers, whatever they look like.
    static const char* const kText[] = {"form", "field", "sig", "from", "name", "item", "raw", "edid", "parent", "type", "map", "target",
                                        "after", "before", "author", "description", "objectId", "nextObjectId", "redirect",
                                        "start"};
    for (size_t i = 0; i < args.size(); ++i) {
        const std::wstring& a = args[i];
        if (a == L"--out" && i + 1 < args.size()) {
            o.out = args[++i];
        } else if (a == L"--data" && i + 1 < args.size()) {
            o.data = args[++i];
        } else if (a == L"--load-order" && i + 1 < args.size()) {
            o.loadOrder = args[++i];
        } else if (a == L"--overwrite") {
            o.overwrite = true;
        } else if (a == L"--dry-run") {
            o.dryRun = true;
        } else if (a == L"--map-doc" && i + 1 < args.size()) {
            o.mapDoc = args[++i];
        } else if (a == L"--no-map-doc") {
            o.noMapDoc = true;
        } else if (a == L"--dependents") {
            o.dependents = true;
        } else if (a == L"--accept-injections" && i + 1 < args.size()) {
            o.acceptInjections.push_back(Narrow(args[++i]));
        } else if (a == L"--allow-missing") {
            o.allowMissing = true;
        } else if (a == L"--esl") {
            // A switch: never takes the next word as its value; the navmesh patch ops take auto, yes or no.
            const bool navPatchOp = opName == L"drop-navmesh" || opName == L"undelete-navmesh";
            if (navPatchOp && i + 1 < args.size() && args[i + 1].rfind(L"--", 0) != 0) op.Set("esl", skqe::Value::Str(Narrow(args[++i])));
            else op.Set("esl", skqe::Value::Bool(true));
        } else if (a == L"--out-dir" && i + 1 < args.size()) {
            o.outDir = args[++i];
            op.Set("out-dir", skqe::Value::Str(Narrow(o.outDir)));
        } else if (a == L"--plugin" && i + 1 < args.size() && opName == L"finalize-navmesh") {
            pluginOpt = args[++i];
        } else if (a == L"--target-file" && i + 1 < args.size()) {
            o.targetFile = args[++i];
        } else if (a.rfind(L"--", 0) == 0) {
            std::string key = Narrow(a.substr(2));
            bool nextIsValue = i + 1 < args.size() && args[i + 1].rfind(L"--", 0) != 0;
            if (!nextIsValue) {
                op.Set(key, skqe::Value::Bool(true));
                continue;
            }
            std::string val = Narrow(args[++i]);
            if (key == "text") {
                op.Set("value", skqe::Value::Str(val));
                continue;
            }
            skqe::Value parsed;
            std::string err;
            bool text = std::any_of(std::begin(kText), std::end(kText), [&](const char* k) { return key == k; });
            if (text || !skqe::ParseJson(val, &parsed, &err)) parsed = skqe::Value::Str(val);
            op.Set(key, std::move(parsed));
        } else {
            plugin = a;
        }
    }
    if (opName == L"finalize-navmesh" && !plugin.empty() && !pluginOpt.empty()) {
        fprintf(stderr, "finalize-navmesh: give the plugin once: positionally (it is edited, saved with --out) or with --plugin\n");
        return 2;
    }
    if (opName == L"finalize-navmesh" && plugin.empty()) {
        // finalize-navmesh --plugin P: the plugin the overrides go into. A file that exists is edited (and saved with
        // --out, as every op does); one that does not is made new, empty, and written. Neither a plugin nor --out: a
        // dry run on an empty plugin (the report only).
        std::error_code ec;
        const bool exists = !pluginOpt.empty() && std::filesystem::exists(std::filesystem::path(pluginOpt), ec);
        if (exists) {
            plugin = pluginOpt;
        } else {
            std::filesystem::path outFile = pluginOpt.empty() ? std::filesystem::path(L"Finalize.esp") : std::filesystem::absolute(std::filesystem::path(pluginOpt), ec);
            std::filesystem::path tempDir = std::filesystem::temp_directory_path(ec) / (L"skqeedit-fin" + std::to_wstring(skqe::platform::ProcessId()));
            std::filesystem::create_directories(tempDir, ec);
            std::filesystem::path temp = tempDir / outFile.filename();
            const std::vector<uint8_t> file = EmptyPluginBytes();
            {
                std::ofstream f(temp, std::ios::binary);
                f.write(reinterpret_cast<const char*>(file.data()), static_cast<std::streamsize>(file.size()));
                if (!f) {
                    fprintf(stderr, "cannot write %ls\n", PW(temp));
                    return 2;
                }
            }
            if (o.out.empty() && !pluginOpt.empty()) o.out = outFile.wstring();
            if (o.out.empty() && !o.dryRun) o.dryRun = true;
            skqe::Value header = skqe::Value::Map();
            header.Set("op", skqe::Value::Str("set-header"));
            header.Set("author", skqe::Value::Str("DEFAULT"));
            const int code = RunOps(temp.wstring(), {header, op}, o);
            std::filesystem::remove_all(tempDir, ec);
            return code;
        }
    }
    if ((opName == L"drop-navmesh" || opName == L"undelete-navmesh") && plugin.empty()) {
        // No plugin given. patch no: the plugin that holds the navmesh, from --data (it is saved with --out, never in the data
        // folder). Otherwise a new, empty plugin is the document: the op names the patch it makes, and it is saved in --out-dir
        // under that name (or in --out). An answer or an explanation writes nothing.
        const skqe::Value* pv = op.Find("patch");
        const std::string patch = pv && pv->IsString() ? pv->AsString() : "ask";
        if (patch == "no") {
            std::string from = StrOf(op, "from");
            const std::string nav = StrOf(op, "navmesh");
            if (from.empty() && opName == L"drop-navmesh" && nav.rfind(':') != std::string::npos) from = nav.substr(0, nav.rfind(':'));
            if (from.empty() || o.data.empty()) {
                fprintf(stderr, "%ls: patch no changes the plugin that holds the navmesh: give it (positionally, or --from <plugin> with --data)\n", PW(opName));
                return 2;
            }
            if (o.out.empty() && !o.outDir.empty()) {
                fprintf(stderr, "%ls: patch no saves the changed plugin under its own name with --out <file>; --out-dir is for a patch\n", PW(opName));
                return 2;
            }
            plugin = (std::filesystem::path(o.data) / std::filesystem::u8path(from)).wstring();
        } else {
            std::error_code ec;
            std::filesystem::path tempDir = std::filesystem::temp_directory_path(ec) / (L"skqeedit-patch" + std::to_wstring(skqe::platform::ProcessId()));
            std::filesystem::create_directories(tempDir, ec);
            std::filesystem::path temp = tempDir / L"skqeedit-patch.esp";
            const std::vector<uint8_t> file = EmptyPluginBytes();
            {
                std::ofstream f(temp, std::ios::binary);
                f.write(reinterpret_cast<const char*>(file.data()), static_cast<std::streamsize>(file.size()));
                if (!f) {
                    fprintf(stderr, "cannot write %ls\n", PW(temp));
                    return 2;
                }
            }
            if (patch != "yes" && o.out.empty()) o.dryRun = true;
            if (o.out.empty() && o.outDir.empty()) o.dryRun = true;
            skqe::Value header = skqe::Value::Map();
            header.Set("op", skqe::Value::Str("set-header"));
            header.Set("author", skqe::Value::Str("DEFAULT"));
            const int code = RunOps(temp.wstring(), {header, op}, o);
            std::filesystem::remove_all(tempDir, ec);
            return code;
        }
    }
    if (plugin.empty()) {
        fprintf(stderr, "give the plugin (skqe-w help)\n");
        return 2;
    }
    return RunOps(plugin, {op}, o);
}

// skqe-w generate-seq <plugin> (--out <file.seq> | --out-dir <folder>) [--overwrite]: the plugin's .seq file (its
// Start Game Enabled quests, see edit/seq.h). --out-dir writes <folder>\seq\<plugin name without extension>.seq.
int CmdGenerateSeq(const std::vector<std::wstring>& args) {
    std::wstring plugin, out, outDir;
    bool overwrite = false;
    for (size_t i = 0; i < args.size(); ++i) {
        if (args[i] == L"--out" && i + 1 < args.size()) out = args[++i];
        else if (args[i] == L"--out-dir" && i + 1 < args.size()) outDir = args[++i];
        else if (args[i] == L"--overwrite") overwrite = true;
        else if (args[i].rfind(L"--", 0) == 0) {
            fprintf(stderr, "generate-seq: unknown option %ls\n", PW(args[i]));
            return 2;
        } else plugin = args[i];
    }
    if (plugin.empty() || (out.empty() == outDir.empty())) {
        fprintf(stderr, "usage: skqe-w generate-seq <plugin> (--out <file.seq> | --out-dir <folder>) [--overwrite]\n");
        return 2;
    }
    std::string err;
    auto doc = Document::Open(plugin, &err);
    if (!doc) {
        fprintf(stderr, "generate-seq %ls: %s\n", PW(plugin), PW(err));
        return 2;
    }
    std::vector<uint32_t> entries;
    if (!SeqEntriesOf(*doc, &entries, &err)) {
        fprintf(stderr, "generate-seq %ls: %s\n", PW(plugin), PW(err));
        return 2;
    }
    if (out.empty()) out = outDir + L"\\seq\\" + skqe::edit::SeqFileNameOf(Widen(doc->name()));
    if (!skqe::edit::WriteSeqFile(out, entries, overwrite, &err, {plugin})) {
        fprintf(stderr, "generate-seq: %s\n", err.c_str());
        return 2;
    }
    printf("%zu entr%s written to %ls\n", entries.size(), entries.size() == 1 ? "y" : "ies", PW(out));
    return 0;
}

// skqe-w new-plugin <file>: a new, empty plugin with a header as the Creation Kit writes one: TES4 at form version
// 44, HEDR (1.71, or 1.70 with --version 1.70; record count 0; next object ID 0x800, or 0x001 for a light plugin with
// HEDR 1.71 and a master), CNAM (the author, else "DEFAULT" as the CK writes) / SNAM when given (UTF-8), the masters with their DATA, INTV 1. Flags: --esm, --esl,
// --localized. Masters (--master, repeatable) are added by add-master: placed by the load order rules from their files
// with --data (DATA then holds each file's size), else in the order given. An existing file is kept unless --overwrite
// (or --force).
int CmdNewPlugin(const std::vector<std::wstring>& args) {
    OutputArgs o;
    o.how = "new-plugin";
    std::vector<std::string> masters;
    std::string author, description;
    bool haveAuthor = false, haveDescription = false, esm = false, esl = false, localized = false;
    float version = 1.71f;
    for (size_t i = 0; i < args.size(); ++i) {
        const std::wstring& a = args[i];
        if (a == L"--master" && i + 1 < args.size()) masters.push_back(Narrow(args[++i]));
        else if (a == L"--author" && i + 1 < args.size()) author = Narrow(args[++i]), haveAuthor = true;
        else if (a == L"--description" && i + 1 < args.size()) description = Narrow(args[++i]), haveDescription = true;
        else if (a == L"--version" && i + 1 < args.size()) {
            std::wstring v = args[++i];
            if (v == L"1.70" || v == L"1.7") version = 1.70f;
            else if (v != L"1.71") {
                fprintf(stderr, "--version: 1.71 or 1.70\n");
                return 2;
            }
        } else if (a == L"--esm") esm = true;
        else if (a == L"--esl") esl = true;
        else if (a == L"--localized") localized = true;
        else if (a == L"--data" && i + 1 < args.size()) o.data = args[++i];
        else if (a == L"--load-order" && i + 1 < args.size()) o.loadOrder = args[++i];
        else if (a == L"--overwrite" || a == L"--force") o.overwrite = true;
        else if (a.rfind(L"--", 0) == 0) {
            fprintf(stderr, "new-plugin: unknown option %ls\n", PW(a));
            return 2;
        } else if (o.out.empty()) o.out = a;
        else {
            fprintf(stderr, "new-plugin takes one file\n");
            return 2;
        }
    }
    if (o.out.empty()) {
        fprintf(stderr, "usage: skqe-w new-plugin <file> [--version 1.70] [--master X.esm].. [--esm] [--esl] [--localized] [--author T] "
                        "[--description T] [--data <folder>] [--load-order <plugins.txt>] [--overwrite]\n");
        return 2;
    }
    // The header bytes; the ops below add the rest, so every rule of theirs holds.
    auto put32 = [](std::vector<uint8_t>* b, uint32_t v) {
        for (int k = 0; k < 4; ++k) b->push_back(static_cast<uint8_t>(v >> (8 * k)));
    };
    std::vector<uint8_t> body;
    for (char c : std::string("HEDR")) body.push_back(static_cast<uint8_t>(c));
    body.push_back(12), body.push_back(0);
    uint32_t vbits;
    std::memcpy(&vbits, &version, 4);
    put32(&body, vbits);
    put32(&body, 0);
    put32(&body, 0x800);
    for (char c : std::string("INTV")) body.push_back(static_cast<uint8_t>(c));
    body.push_back(4), body.push_back(0);
    put32(&body, 1);
    std::vector<uint8_t> file;
    for (char c : std::string("TES4")) file.push_back(static_cast<uint8_t>(c));
    put32(&file, static_cast<uint32_t>(body.size()));
    put32(&file, (esm ? 0x1u : 0u) | (esl ? 0x200u : 0u));  // localized: by the localize op below (it writes the tables)
    put32(&file, 0);  // FormID
    put32(&file, 0);  // version control
    file.push_back(44), file.push_back(0);  // form version, as the Creation Kit writes
    file.push_back(0), file.push_back(0);
    file.insert(file.end(), body.begin(), body.end());
    // Written under the output's own name in a folder of its own, then edited and saved to --out like any plugin.
    std::error_code ec;
    std::filesystem::path out = std::filesystem::absolute(o.out, ec);
    std::filesystem::path tempDir = std::filesystem::temp_directory_path(ec) / (L"skqeedit-new" + std::to_wstring(skqe::platform::ProcessId()));
    std::filesystem::create_directories(tempDir, ec);
    std::filesystem::path temp = tempDir / out.filename();
    {
        std::ofstream f(temp, std::ios::binary);
        f.write(reinterpret_cast<const char*>(file.data()), static_cast<std::streamsize>(file.size()));
        if (!f) {
            fprintf(stderr, "cannot write %ls\n", PW(temp));
            return 2;
        }
    }
    std::vector<skqe::Value> ops;
    for (const auto& m : masters) {
        skqe::Value op = skqe::Value::Map();
        op.Set("op", skqe::Value::Str("add-master"));
        op.Set("name", skqe::Value::Str(m));
        if (o.data.empty()) op.Set("at", skqe::Value::Str("end"));
        else op.Set("fileSize", skqe::Value::Bool(true));
        ops.push_back(op);
    }
    skqe::Value header = skqe::Value::Map();
    header.Set("op", skqe::Value::Str("set-header"));
    // No author given: "DEFAULT", what the Creation Kit writes then.
    header.Set("author", skqe::Value::Str(haveAuthor ? author : std::string("DEFAULT")));
    if (haveDescription) header.Set("description", skqe::Value::Str(description));
    // A light plugin with HEDR 1.71 and a master counts its own object IDs from 0x001.
    if (esl && version > skqe::edit::kHedr171 && !masters.empty()) header.Set("nextObjectId", skqe::Value::Str("000001"));
    ops.push_back(header);
    if (localized) {
        // The flag and its three (empty) english tables beside the plugin, as a localized plugin reads them.
        skqe::Value loc = skqe::Value::Map();
        loc.Set("op", skqe::Value::Str("localize"));
        ops.push_back(loc);
    }
    int code = RunOps(temp.wstring(), ops, o);
    std::filesystem::remove_all(tempDir, ec);
    return code;
}

// skqe-w placement-proof <layouts.tsv> <out.tsv>: for each line (records <TAB> type <TAB> signatures <TAB> indexes),
// each listed signature is taken out and placed again by add-sub's rule (no after / before); one line out per test:
// records, type, index, signature, the place it got (or -1 and the refusal). Read-only.
int CmdPlacementProof(const std::vector<std::wstring>& args) {
    if (args.size() != 2) {
        fprintf(stderr, "usage: skqe-w placement-proof <layouts.tsv> <out.tsv>\n");
        return 2;
    }
    if (!GuardedOutput("placement-proof", args[1])) return 2;
    std::string text, err;
    skqe::PatternCatalog catalog;
    EditData data;
    if (!ReadFileText(ExeFolder() + L"patterns.json", &text) || !catalog.Load(text, &err) || !LoadEditData(ExeFolder(), &catalog, &data, &err)) {
        fprintf(stderr, "patterns.json / edit data: %s\n", err.c_str());
        return 2;
    }
    // An empty plugin to hold the editor (nothing of it is read by the placement rule).
    std::vector<uint8_t> tes4 = {'T', 'E', 'S', '4', 18, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 44, 0, 0, 0,
                                 'H', 'E', 'D', 'R', 12, 0, 0x48, 0xE1, 0xDA, 0x3F, 0, 0, 0, 0, 0, 8, 0, 0};
    auto doc = Document::FromMemory(tes4.data(), tes4.size(), "Proof.esp", &err);
    if (!doc) {
        fprintf(stderr, "%s\n", err.c_str());
        return 2;
    }
    Editor ed(doc.get(), &data);
    std::ifstream in(std::filesystem::path(args[0]), std::ios::binary);
    std::ofstream out(skqe::platform::FsPath(args[1]), std::ios::binary);
    if (!in || !out) {
        fprintf(stderr, "cannot open the input or the output\n");
        return 2;
    }
    std::string line;
    uint64_t tests = 0;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        std::vector<std::string> col;
        for (size_t p = 0;;) {
            size_t q = line.find('\t', p);
            col.push_back(line.substr(p, q == std::string::npos ? std::string::npos : q - p));
            if (q == std::string::npos) break;
            p = q + 1;
        }
        if (col.size() < 4) continue;
        std::vector<Sig> sigs;
        for (size_t p = 0; p < col[2].size(); p += 5) {
            Sig s{};
            std::memcpy(s.data(), col[2].data() + p, 4);
            sigs.push_back(s);
        }
        for (size_t p = 0; p < col[3].size();) {
            size_t q = col[3].find(',', p);
            size_t i = static_cast<size_t>(std::stoul(col[3].substr(p, q == std::string::npos ? std::string::npos : q - p)));
            p = q == std::string::npos ? col[3].size() : q + 1;
            if (i >= sigs.size()) continue;
            std::vector<Sig> rest = sigs;
            rest.erase(rest.begin() + static_cast<std::ptrdiff_t>(i));
            std::string why;
            size_t at = ed.PlacementOf(col[1], rest, sigs[i], &why);
            for (auto& c : why)
                if (c == '\t' || c == '\n' || c == '\r') c = ' ';
            out << col[0] << '\t' << col[1] << '\t' << i << '\t' << std::string(sigs[i].data(), 4) << '\t'
                << (at == SIZE_MAX ? std::string("-1") : std::to_string(at)) << '\t' << why << '\n';
            ++tests;
        }
    }
    printf("{\"tests\":%llu}\n", static_cast<unsigned long long>(tests));
    return 0;
}

// skqe-w tree: the group and record skeleton, one line each, from the editor's own reading of the file.
void PrintTree(const Node& n, int depth) {
    for (const auto& c : n.children) {
        std::string pad(static_cast<size_t>(depth) * 2, ' ');
        if (c->isGroup) {
            uint32_t t = c->groupType(), l = c->groupLabel();
            char label[32];
            if (t == 0) snprintf(label, sizeof(label), "%.4s", reinterpret_cast<const char*>(c->header.data() + 8));
            else if (t == 2 || t == 3) snprintf(label, sizeof(label), "%d", static_cast<int32_t>(l));
            else if (t == 4 || t == 5) snprintf(label, sizeof(label), "%d,%d", static_cast<int16_t>(l >> 16), static_cast<int16_t>(l & 0xFFFF));
            else snprintf(label, sizeof(label), "%08X", l);
            printf("%sGRUP %u %s\n", pad.c_str(), t, label);
            PrintTree(*c, depth + 1);
        } else {
            printf("%s%.4s %08X flags=%08X v%u vc=%08X/%04X\n", pad.c_str(), reinterpret_cast<const char*>(c->header.data()), c->formId(), c->flags(),
                   c->formVersion(), c->U32At(16), c->U16At(22));
        }
    }
}

int CmdTree(const std::vector<std::wstring>& args) {
    if (args.size() != 1) {
        fprintf(stderr, "usage: skqe-w tree <plugin>\n");
        return 2;
    }
    std::string err;
    auto doc = Document::Open(args[0], &err);
    if (!doc) {
        fprintf(stderr, "%s: %s\n", Narrow(args[0]).c_str(), err.c_str());
        return 2;
    }
    PrintTree(doc->root(), 0);
    return 0;
}

std::string JsonText(const std::string& v) {
    std::string q;
    skqe::WriteJson(skqe::Value::Str(v), &q);
    return q;
}

// A validation rule's id (A-CAMS-001, T-WEAP-001): a letter, '-', ...; the structural checks' codes have no '-'.
bool IsRuleCode(const std::string& c) { return c.size() > 2 && c[1] == '-' && std::isupper(static_cast<unsigned char>(c[0])); }

// The validation rules next to the exe, placed on the catalog. False (with *err) when the file is missing or broken.
bool LoadRules(const skqe::PatternCatalog& cat, skqe::edit::RuleSet* rules, std::string* err) {
    std::string text;
    if (!ReadFileText(ExeFolder() + L"validation_rules.csv", &text)) {
        *err = "validation_rules.csv is not next to skqe-w.exe";
        return false;
    }
    if (!rules->Load(text, err)) {
        *err = "validation_rules.csv: " + *err;
        return false;
    }
    rules->Bind(cat);
    return true;
}

// skqe-w rules: the validation rules, how each is checked, and where it is placed.
int CmdRules(const std::vector<std::wstring>& args) {
    bool json = false, all = false;
    for (const auto& a : args) {
        if (a == L"--json") json = true;
        else if (a == L"--all") all = true;
        else {
            fprintf(stderr, "usage: skqe-w rules [--all] [--json]\n");
            return 2;
        }
    }
    skqe::PatternCatalog cat;
    std::string text, err;
    if (!ReadFileText(ExeFolder() + L"patterns.json", &text) || !cat.Load(text, &err)) {
        fprintf(stderr, "data files: %s\n", err.c_str());
        return 2;
    }
    skqe::edit::RuleSet rules;
    if (!LoadRules(cat, &rules, &err)) {
        fprintf(stderr, "%s\n", err.c_str());
        return 2;
    }
    // Per rule: placed keys / keys, and the reasons a key is not placed.
    std::map<std::string, std::pair<size_t, size_t>> placed;
    std::map<std::string, std::string> notPlaced;
    std::set<std::string> byIdOf;
    for (const auto& c : rules.Coverage()) {
        auto& pc = placed[c.rule];
        ++pc.second;
        if (c.status == "placed" || c.status == "code") ++pc.first;
        if (c.status == "placed" && !c.detail.empty()) byIdOf.insert(c.rule);
        else if (c.status == "not placed" && notPlaced[c.rule].empty()) notPlaced[c.rule] = c.key + ": " + c.detail;
    }
    for (const auto& i : rules.issues())
        fprintf(stderr, "validation_rules.csv line %zu%s: %s\n", i.line, i.rule.empty() ? "" : (" (" + i.rule + ")").c_str(), i.reason.c_str());
    std::map<std::string, size_t> byStatus;
    std::string out = json ? "[" : "";
    bool first = true;
    for (const auto& r : rules.rules()) {
        const auto& pc = placed[r.id];
        std::string status = r.status;
        if (r.status != "off" && pc.first == 0) status = "not placed";
        else if (r.status == "expr" && pc.first < pc.second) status = "expr (partly placed)";
        else if (r.status == "expr" && byIdOf.count(r.id)) status = "expr (by member id)";
        ++byStatus[status];
        if (json) {
            std::string why = r.status == "off" ? r.skip : notPlaced[r.id];
            out += std::string(first ? "" : ",") + "{\"rule\":" + JsonText(r.id) + ",\"severity\":" + JsonText(r.severity) +
                   ",\"kind\":" + JsonText(r.kind) + ",\"status\":" + JsonText(status) +
                   ",\"keys\":" + std::to_string(pc.second) + ",\"placed\":" + std::to_string(pc.first) +
                   ",\"expect\":" + JsonText(r.expect) + ",\"why\":" + JsonText(why) + "}";
            first = false;
        } else if (all || status != "expr") {
            std::string why = r.status == "off" ? r.skip : notPlaced[r.id];
            char line[256];
            snprintf(line, sizeof(line), "%-14s %-8s %-17s %-22s %zu/%zu  ", r.id.c_str(), r.severity.c_str(), r.kind.c_str(), status.c_str(),
                     pc.first, pc.second);
            out += line + (why.empty() ? r.expect : why) + "\n";
        }
    }
    if (json) {
        puts((out + "]").c_str());
        return 0;
    }
    fputs(out.c_str(), stdout);
    printf("rules: %zu", rules.rules().size());
    for (const auto& [st, n] : byStatus) printf("   %s %zu", st.c_str(), n);
    printf("\n");
    return 0;
}

// skqe-w check: scan and advise; --fix runs the fixes into --out.
int CmdCheck(const std::vector<std::wstring>& args) {
    std::vector<std::wstring> files;
    std::wstring csvPath, out, loadOrderPath;
    bool cyclesOnly = false;
    CheckOptions copt;
    bool json = false, summary = false, fix = false, overwrite = false, dryRun = false, validate = true, strict = false;
    std::set<std::string> codes;
    std::vector<std::string> onlyRules;
    auto split = [](const std::string& list, std::vector<std::string>* out) {
        size_t p = 0;
        while (p <= list.size()) {
            size_t c = list.find(',', p);
            if (c == std::string::npos) c = list.size();
            if (c > p) out->push_back(list.substr(p, c - p));
            p = c + 1;
        }
    };
    for (size_t i = 0; i < args.size(); ++i) {
        const std::wstring& a = args[i];
        if (a == L"--data" && i + 1 < args.size()) copt.data = args[++i];
        else if (a == L"--load-order" && i + 1 < args.size()) loadOrderPath = args[++i];
        else if (a == L"--cycles-only") cyclesOnly = true;
        else if (a == L"--no-validation") validate = false;
        else if (a == L"--strict") strict = true;
        else if (a == L"--validation" && i + 1 < args.size()) {
            std::wstring v = args[++i];
            if (v == L"off") validate = false;
            else if (v == L"error") copt.validation.lowest = 0;
            else if (v == L"warning") copt.validation.lowest = 1;
            else if (v == L"info") copt.validation.lowest = 2;
            else {
                fprintf(stderr, "--validation takes error, warning, info or off\n");
                return 2;
            }
        } else if (a == L"--rule" && i + 1 < args.size()) split(Narrow(args[++i]), &onlyRules);
        else if (a == L"--csv" && i + 1 < args.size()) csvPath = args[++i];
        else if (a == L"--out" && i + 1 < args.size()) out = args[++i];
        else if (a == L"--json") json = true;
        else if (a == L"--summary") summary = true;
        else if (a == L"--overwrite") overwrite = true;
        else if (a == L"--dry-run") dryRun = true;
        else if (a == L"--fix") {
            fix = true;
            if (i + 1 < args.size() && args[i + 1].rfind(L"--", 0) != 0 && !fs::exists(args[i + 1])) {
                std::string list = Narrow(args[++i]);
                size_t p = 0;
                while (p <= list.size()) {
                    size_t c = list.find(',', p);
                    if (c == std::string::npos) c = list.size();
                    if (c > p) codes.insert(list.substr(p, c - p));
                    p = c + 1;
                }
            }
        } else {
            Collect(a, &files);
        }
    }
    if ((files.empty() && loadOrderPath.empty()) || (fix && (files.size() != 1 || (out.empty() && !dryRun)))) {
        fprintf(stderr,
                "usage: skqe-w check <plugin|folder>... [--data <folder>] [--json] [--csv out.csv] [--summary]\n"
                "       [--validation error|warning|info|off] [--no-validation] [--rule ID,PREFIX*,..] [--strict]\n"
                "       skqe-w check <plugin> --fix [CODE,..] (--out <file> | --dry-run) [--overwrite] [--data <folder>]\n");
        return 2;
    }
    // Rule ids (A-CAMS-001, ...) name validation findings: they have no automatic fix.
    bool onlyRuleCodes = !codes.empty();
    for (auto it = codes.begin(); it != codes.end();) {
        if (IsRuleCode(*it)) {
            printf("fix: %s is a validation rule: rule findings have no automatic fix\n", it->c_str());
            it = codes.erase(it);
        } else {
            onlyRuleCodes = false;
            ++it;
        }
    }
    if (fix && onlyRuleCodes) {
        puts("fix: nothing to fix");
        return 0;
    }
    if (!GuardedReport("check --csv", csvPath)) return 2;
    if (std::vector<std::string> unknown = UnknownCheckCodes(codes); !unknown.empty()) {
        std::string list;
        for (const auto& c : unknown) list += (list.empty() ? "" : ", ") + c;
        fprintf(stderr, "--fix: no check has the code(s) %s; nothing done\n", list.c_str());
        return 2;
    }
    skqe::PatternCatalog cat;
    EditData data;
    std::string text, err;
    if (!ReadFileText(ExeFolder() + L"patterns.json", &text) || !cat.Load(text, &err) || !LoadEditData(ExeFolder(), &cat, &data, &err)) {
        fprintf(stderr, "data files: %s\n", err.c_str());
        return 2;
    }
    skqe::edit::RuleSet rules;
    if (!validate && !onlyRules.empty()) fprintf(stderr, "--rule is ignored: the validation layer is off\n");
    if (validate) {
        if (!LoadRules(cat, &rules, &err)) {
            fprintf(stderr, "validation is off: %s\n", err.c_str());
        } else {
            for (const auto& i : rules.issues())
                fprintf(stderr, "validation_rules.csv line %zu%s: %s\n", i.line, i.rule.empty() ? "" : (" (" + i.rule + ")").c_str(), i.reason.c_str());
            copt.validation.rules = &rules;
            copt.validation.only = onlyRules;
            std::string unknown;
            for (const auto& o : onlyRules) {
                bool hit = false;
                for (const auto& r : rules.rules())
                    hit = hit || r.id == o || (!o.empty() && o.back() == '*' && r.id.compare(0, o.size() - 1, o, 0, o.size() - 1) == 0);
                if (!hit) unknown += (unknown.empty() ? "" : ", ") + o;
            }
            if (!unknown.empty()) {
                fprintf(stderr, "--rule: no rule has the id(s) %s\n", unknown.c_str());
                return 2;
            }
            // A rule below the severity filter reports nothing: say so.
            static const char* names[] = {"error", "warning", "info"};
            for (const auto& r : rules.rules()) {
                bool named = false;
                for (const auto& o : onlyRules)
                    named = named || r.id == o || (!o.empty() && o.back() == '*' && r.id.compare(0, o.size() - 1, o, 0, o.size() - 1) == 0);
                const int rank = skqe::edit::SeverityRank(r.severity);
                if (named && rank > copt.validation.lowest)
                    fprintf(stderr, "--rule: %s is %s: its findings show only with --validation %s\n", r.id.c_str(), r.severity.c_str(), names[rank]);
                if (named && r.status == "off") fprintf(stderr, "--rule: %s is not checked (%s)\n", r.id.c_str(), r.skip.c_str());
            }
        }
    }
    if (cyclesOnly && loadOrderPath.empty()) {
        fprintf(stderr, "--cycles-only needs --load-order (and --data): the graph is built once for the whole order\n");
        return 2;
    }
    // --load-order: the cycles are judged across every active plugin of the order (the last copy of a form wins).
    std::unique_ptr<skqe::edit::LoadOrderGraph> orderGraph;
    if (!loadOrderPath.empty()) {
        if (copt.data.empty()) {
            fprintf(stderr, "--load-order needs --data (the folder with the plugins' files)\n");
            return 2;
        }
        std::vector<std::string> names;
        if (!skqe::edit::LoadOrderGraph::ReadOrder(loadOrderPath, copt.data, &names, &err)) {
            fprintf(stderr, "%ls: %s\n", PW(loadOrderPath), PW(err));
            return 2;
        }
        std::vector<std::string> notes;
        orderGraph = skqe::edit::LoadOrderGraph::Build(names, copt.data, &notes);
        for (const auto& n : notes) fprintf(stderr, "--load-order: %s\n", n.c_str());
        copt.loadOrder = orderGraph.get();
        // No plugin named: every plugin of the load order that has a file.
        if (files.empty()) {
            for (const auto& n : names) {
                std::error_code ec;
                const std::wstring w = Widen(n);
                if (fs::exists(fs::path(copt.data) / w, ec)) files.push_back((fs::path(copt.data) / w).wstring());
            }
        }
    }
    FILE* csv = nullptr;
    if (!csvPath.empty()) {
        if (!(csv = skqe::platform::OpenFile(std::filesystem::path(csvPath), "wb"))) {
            fprintf(stderr, "cannot write %ls\n", PW(csvPath));
            return 2;
        }
        fputs("plugin,severity,code,form,type,field,what,game,fix,value\n", csv);
    }
    std::map<std::string, std::pair<size_t, size_t>> perCode;  // code -> findings, plugins
    std::map<std::string, std::string> severityOf;
    size_t plugins = 0, clean = 0, withErrors = 0;
    bool anyError = false;
    if (files.size() > 1) skqe::edit::Editor::ShareBaseMasters(true);  // each base master read once, not once per plugin
    for (const auto& file : files) {
        CheckReport rep = cyclesOnly ? CycleOnlyReport(Narrow(fs::path(file).filename().wstring()), copt) : CheckFile(file, data, copt);
        ++plugins;
        bool err1 = false;
        std::set<std::string> seen;
        for (const auto& f : rep.findings) {
            if (f.severity == "error" && (strict || !IsRuleCode(f.code))) err1 = true;
            auto& pc = perCode[f.code];
            ++pc.first;
            if (seen.insert(f.code).second) ++pc.second;
            severityOf[f.code] = f.severity;
            if (csv) {
                fprintf(csv, "%s,%s,%s,%s,%s,%s,%s,%s,%s,%s\n", CsvField(rep.plugin).c_str(), f.severity.c_str(), f.code.c_str(),
                        CsvField(f.form).c_str(), CsvField(f.type).c_str(), CsvField(f.field).c_str(), CsvField(f.what).c_str(),
                        CsvField(f.game).c_str(), CsvField(f.fix).c_str(), CsvField(f.value).c_str());
            }
        }
        for (const auto& k : rep.skipped)
            if (csv) fprintf(csv, "%s,skipped,,,,,%s,,,\n", CsvField(rep.plugin).c_str(), CsvField(k).c_str());
        if (rep.findings.empty()) ++clean;
        if (err1) ++withErrors;
        anyError = anyError || err1;
        if (!summary || files.size() == 1) {
            if (json) puts(CheckJson(rep).c_str());
            else fputs(CheckLog(rep).c_str(), stdout);
        }
        if (!fix) continue;
        // The fixes, on a fresh copy of the document.
        std::vector<std::string> notFixed;
        size_t countsNotFixed = 0;
        std::vector<skqe::Value> ops = FixOps(rep, codes, copt.data, &notFixed);
        for (const auto& line : notFixed) puts(("fix: not fixed: " + line).c_str());
        for (const auto& op : ops)
            if (const skqe::Value* w = op.Find("winners"); w && w->kind() == skqe::Value::Kind::Bool && !w->AsBool())
                puts("fix: note: clean-masters judged by FormIDs only (no --data: what the masters hold and the navmesh winners were not checked; give --data and --load-order for that)");
        if (ops.empty()) {
            puts(notFixed.empty() ? "fix: nothing to fix" : "fix: nothing to fix that can be fixed safely, nothing saved");
            return anyError || !notFixed.empty() ? 1 : 0;
        }
        std::string why;
        auto doc = Document::Open(file, &why);
        if (!doc) {
            fprintf(stderr, "%s\n", why.c_str());
            return 2;
        }
        Editor ed(doc.get(), &data);
        if (!copt.data.empty()) ed.SetDataFolder(copt.data);
        if (!loadOrderPath.empty()) ed.SetLoadOrderPath(loadOrderPath);
        std::vector<std::string> applyLog, applyNotFixed;
        const bool ok = ApplyFixes(ed, ops, &applyNotFixed, &applyLog, &countsNotFixed);
        for (const auto& line : applyLog) puts(("fix: " + line).c_str());
        for (const auto& line : applyNotFixed) puts(("fix: not fixed: " + line).c_str());
        if (countsNotFixed) printf("fix: %zu count(s) not fixed, the other fixes are saved\n", countsNotFixed);
        if (!ok) {
            puts("fix: refused, nothing saved");
            return 1;
        }
        if (dryRun) {
            // The save's own refusal (a count that does not match, a group left unfinished) answers a dry run too.
            const std::string refusal = ed.CountRefusal();
            if (!refusal.empty()) {
                fprintf(stderr, "save: %s\n", refusal.c_str());
                return 1;
            }
            return 0;
        }
        SaveOptions so;
        so.overwrite = overwrite;
        if (!ed.Save(out, so, &why)) {
            fprintf(stderr, "save: %s\n", why.c_str());
            return 1;
        }
        printf("fix: saved %s\n", Narrow(out).c_str());
        {
            skqe::edit::JournalSaveInfo ji;
            ji.how = "check --fix";
            ji.input = file;
            ji.output = out;
            const std::string jw = skqe::edit::JournalSaved(ed, ji);
            if (!jw.empty()) fprintf(stderr, "warning: %s\n", jw.c_str());
        }
        CheckReport after = CheckFile(out, data, copt);
        fputs(("after: " + CheckLog(after)).c_str(), stdout);
        // Saved, but errors are left: the exit code says so (1), as a check with errors does.
        for (const auto& f : after.findings)
            if (f.severity == "error" && !IsRuleCode(f.code)) return 1;
        return 0;
    }
    if (csv) fclose(csv);
    if (summary) {
        printf("plugins: %zu   without findings: %zu   with errors: %zu\n", plugins, clean, withErrors);
        for (const auto& [code, n] : perCode)
            printf("  %-8s %-30s %8zu findings in %zu plugin(s)\n", severityOf[code].c_str(), code.c_str(), n.first, n.second);
    }
    return anyError ? 1 : 0;
}

int CmdShow(const std::vector<std::wstring>& args) {
    std::wstring plugin;
    std::string form = "TES4";
    for (size_t i = 0; i < args.size(); ++i) {
        if (args[i] == L"--form" && i + 1 < args.size()) form = Narrow(args[++i]);
        else plugin = args[i];
    }
    if (plugin.empty()) {
        fprintf(stderr, "usage: skqe-w show <plugin> [--form F]\n");
        return 2;
    }
    Session s;
    if (!OpenSession(plugin, &s)) return 2;
    std::string json;
    OpResult r = s.editor->Describe(form, &json);
    if (!r.ok) {
        puts(ResultJson(r).c_str());
        return 1;
    }
    puts(json.c_str());
    return 0;
}

// skqe-w why <plugin> --form F [--data D] [--load-order P] [--db x.db] [--json]: every reason the reference must be
// persistent, each with its short reason, the steps that explain it and the fix (persistence.h).
int CmdWhy(const std::vector<std::wstring>& args) {
    std::wstring plugin, data;
    std::string form;
    skqe::edit::PersistenceScope scope;
    bool json = false;
    for (size_t i = 0; i < args.size(); ++i) {
        if (args[i] == L"--form" && i + 1 < args.size()) form = Narrow(args[++i]);
        else if (args[i] == L"--data" && i + 1 < args.size()) data = args[++i];
        else if (args[i] == L"--load-order" && i + 1 < args.size()) scope.loadOrder = args[++i];
        else if (args[i] == L"--db" && i + 1 < args.size()) scope.db = args[++i];
        else if (args[i] == L"--json") json = true;
        else if (args[i] == L"--help") {
            puts("skqe-w why <plugin> --form F [--data <folder>] [--load-order <plugins.txt> | --db <x.db>] [--json]\n"
                 "  Every reason the Creation Kit has to keep the placed reference F persistent: its base object, its own\n"
                 "  data, and every form that points at it, each with a short reason, numbered steps and the fix.\n"
                 "  Searched: the plugin and its masters (--data; default the plugin's folder). --load-order: every active\n"
                 "  plugin of the load order, the winning copy of each referrer counting (plugins listed but not installed\n"
                 "  are named). --db: a skqe build-db database (its form_refs); it holds no navmesh door links, so links from\n"
                 "  other plugins' navmesh doors are not searched there (the result says so; --load-order finds them).\n"
                 "  Exit 0 (reasons or none), 1 (not a placed reference, not found), 2 (usage).");
            return 0;
        } else if (args[i].rfind(L"--", 0) == 0) {
            fprintf(stderr, "unknown option %ls\n", PW(args[i]));
            return 2;
        } else plugin = args[i];
    }
    if (plugin.empty() || form.empty() || (!scope.loadOrder.empty() && !scope.db.empty())) {
        fprintf(stderr, "usage: skqe-w why <plugin> --form F [--data <folder>] [--load-order <plugins.txt> | --db <x.db>] [--json]\n");
        return 2;
    }
    if (!scope.db.empty() && !fs::exists(scope.db)) {
        fprintf(stderr, "--db: %s does not exist\n", Narrow(scope.db).c_str());
        return 2;
    }
    Session s;
    if (!OpenSession(plugin, &s)) return 2;
    if (data.empty()) data = fs::absolute(fs::path(plugin)).parent_path().wstring();
    if (!data.empty()) s.editor->SetDataFolder(data);
    skqe::edit::PersistenceResult r = skqe::edit::PersistenceReasons(*s.editor, form, scope);
    if (json) {
        std::string j;
        skqe::WriteJson(skqe::edit::PersistenceJson(r), &j);
        puts(j.c_str());
    } else if (r.ok) {
        fputs(skqe::edit::PersistenceReport(r).c_str(), stdout);
    } else {
        fprintf(stderr, "%s: %s\n", r.code.c_str(), r.message.c_str());
    }
    return r.ok ? 0 : 1;
}

// skqe-w describe <plugin> --form F [--field P] [--json] [--full] [--data D], or describe --type T --field P [--json]:
// what each value is, holds and takes (the field model), from the plugin's record or from the catalogue alone.
int CmdDescribe(const std::vector<std::wstring>& args) {
    std::wstring plugin, data;
    std::string form, field, type;
    bool json = false, full = false;
    for (size_t i = 0; i < args.size(); ++i) {
        if (args[i] == L"--form" && i + 1 < args.size()) form = Narrow(args[++i]);
        else if (args[i] == L"--field" && i + 1 < args.size()) field = Narrow(args[++i]);
        else if (args[i] == L"--type" && i + 1 < args.size()) type = Narrow(args[++i]);
        else if (args[i] == L"--data" && i + 1 < args.size()) data = args[++i];
        else if (args[i] == L"--json") json = true;
        else if (args[i] == L"--full") full = true;
        else plugin = args[i];
    }
    if (!field.empty()) full = true;
    auto fail = [&](const char* code, const std::string& message) {
        if (json) {
            skqe::Value v = skqe::Value::Map();
            v.Set("ok", skqe::Value::Bool(false));
            v.Set("code", skqe::Value::Str(code));
            v.Set("message", skqe::Value::Str(message));
            std::string s;
            skqe::WriteJson(v, &s);
            puts(s.c_str());
        } else {
            fprintf(stderr, "%s: %s\n", code, message.c_str());
        }
        return 1;
    };
    skqe::Value out;
    std::string text;
    if (plugin.empty()) {
        if (type.empty()) {
            fprintf(stderr, "usage: skqe-w describe <plugin> --form F [--field P] [--json] [--full] | describe --type T --field P [--json]\n");
            return 2;
        }
        Session s;
        std::string err;
        if (!ReadFileText(ExeFolder() + L"patterns.json", &text) || !s.catalog.Load(text, &err)) {
            fprintf(stderr, "patterns.json: %s\n", err.empty() ? "cannot read it next to skqe-w.exe" : err.c_str());
            return 2;
        }
        if (!Editor::DescribeTypeField(s.catalog, type, field, full, &out, &text, &err)) return fail("not_found", err);
    } else {
        if (form.empty()) {
            fprintf(stderr, "usage: skqe-w describe <plugin> --form F [--field P] [--json] [--full]\n");
            return 2;
        }
        Session s;
        if (!OpenSession(plugin, &s)) return 2;
        if (!data.empty()) s.editor->SetDataFolder(data);
        OpResult r = s.editor->DescribeFields(form, field, full, &out, &text);
        if (!r.ok) return fail(r.code.c_str(), r.message);
    }
    if (json) {
        std::string j;
        skqe::WriteJson(out, &j);
        puts(j.c_str());
    } else {
        fputs(text.c_str(), stdout);
    }
    return 0;
}

void Help() {
    puts(R"(skqe-w: writes and edits Skyrim SE plugins. Never writes into a game
Data folder or the game's folder itself (beside SkyrimSE.exe), never replaces its input, and leaves every byte it
was not asked to change as it was.

  skqe-w generate-seq <plugin> (--out <file.seq> | --out-dir <folder>) [--overwrite]
      The plugin's .seq file: the FormIDs (as the plugin stores them, (masters << 24) | object ID, u32 little-endian,
      no header) of its own new quests with Start Game Enabled (DNAM bit 0x1), not deleted, in the order the plugin
      holds them; overrides of a master's quests are never listed; no such quest: a 0-byte file. --out-dir writes
      <folder>\seq\<plugin without extension>.seq (Ambriel.esp -> seq\Ambriel.seq). Never into a game Data folder; an existing file is kept unless --overwrite.
  skqe-w strings decompile <plugin | table file> --out <file.json> [--language english] [--overwrite]
  skqe-w strings compile <file.json> --out-dir <folder> [--name <base>] [--overwrite]
      Localized string tables as an editable file and back. decompile finds a plugin's .STRINGS / .DLSTRINGS /
      .ILSTRINGS the way the game does (loose Strings\<name>_<language>.<EXT> beside the plugin, then <name>.bsa,
      then "Skyrim - Interface.bsa"), or reads one table file, and writes JSON: "plugin", "language", "tables"
      (strings / dlstrings / ilstrings, each the decimal ID in numeric order and its text), "sources" and "notes"
      (damage, repeated IDs, IDs whose entries disagree). Text that is valid UTF-8 is a JSON string; any other
      bytes are {"hex":"..."}, so compile gives the same bytes back. compile writes <folder>\Strings\<name>_<language>.<EXT>
      for each table present (name from "plugin" without its extension, or --name). It refuses a non-numeric ID,
      ID 0, text with a NUL, and an existing file unless --overwrite; never into a game Data folder.
  skqe-w apply <plugin> --ops ops.json [--data <folder>] [--load-order <plugins.txt>] (--out <file> | --dry-run) [--overwrite]
      Run a list of ops. The first failure stops it and nothing is saved.
  skqe-w log [--last N] [--since T] [--until T] [--op NAME] [--op-id ID] [--batch ID] [--plugin P] [--form F] [--edid E]
               [--type T] [--field F] [--cause asked|ripple] [--status refused|saved] [--code C] [--json | --csv] [--entries] [--raw] [--rollback-plan [--out <file>]]
      The operation journal. Every op that changed a plugin is written down once its save has succeeded (not a successful
      dry run): one group per op, with the op as given, the files with their SHA-256, and an entry per
      changed value (form, type, editor ID, field as set takes it, before and after, and the raw bytes of every changed
      subrecord and record). Entries are found by comparing the bytes before and after the op, so a change the op made
      without saying so is there too, tagged ripple (a count kept in sync, a reference cleared, ONAM, header counts,
      FormIDs renumbered); what the op was asked to change is asked. Filters combine (all must hold; one given twice
      takes either value); times are shown in local time. --rollback-plan writes an apply ops file that puts the before
      bytes of the selected ops back, last first; it is never applied by itself. `skqe-w log --help` has the rest.
      The journal is in %LOCALAPPDATA%\skqe-w\journal (one file a month); SKQE_W_JOURNAL or --journal <folder>
      name another; --no-journal (on any command that saves) writes nothing for that call. A journal that cannot be
      written is a warning in the result, never a failed save. An op that changes more than 2000 records
      (--journal-records N, SKQE_W_JOURNAL_RECORDS) is kept record by record with a snapshot of the file before it.
      A refused op and a refused save are journaled as groups of their own (status refused / save_refused, the refusal
      code and message, the ops of the call that were not saved; "dry_run": true for a dry run), with no entries; filter
      them with --status and --code; --rollback-plan ignores them.
      A group without its commit line (a crash) is listed as torn and never planned; a plan is made only for the latest
      ops of a file, on the file as they left it (SHA-256), unless --force. rebuild, generate-seq and bashed-patch write
      no edited plugin and are not journaled.
  skqe-w <op> <plugin> --key value ... [--data <folder>] [--load-order <plugins.txt>] (--out <file> | --dry-run) [--overwrite] [--map-doc <file>]
      One op from flags: skqe-w set X.esp --form X.esp:000800 --field DATA.damage
      --value 9 --out Y.esp. Every op that apply accepts works so (skqe-w ops
      lists them). --text gives a value that is text even if it looks like a
      number. Numbers and JSON parse as JSON: a nested value (a condition, a
      property value) is JSON text after the flag: --condition '{"func_idx":72,...}'. A refusal that is a
      question (cell_crossing: an exterior reference moved 2 or more cells;
      an adjoining cell is not asked, the reference goes into it; unknown_area:
      to a position with no land; persistence_needed: clearing Persistent on
      a reference that has a reason, which force does not pass;
      make_persistent: a field now points at a temporary reference, written
      with a warning) passes with --confirm KIND[,KIND]
      ("confirm":["cell_crossing"] in an op). set --type T in place of
      --form: every record of type T, e.g. clear the chargen preset flag on
      every NPC_: skqe-w set X.esp --type NPC_ --field ACBS.flags
      --value '{"remove":["Is CharGen Face Preset"]}' --out Y.esp
      apply-map also takes --dependents (with --load-order, --data, --out;
      --allow-missing, --accept-injections <patch>), --target-file <the
      compacted plugin> (checked before a dependent is updated; --data serves
      too), --force-identity, --force-possible, --map-doc, --no-map-doc
      (skqe-w ops: apply-map; --no-map-doc is not recommended: without the
      map document later runs - apply-map on dependents, --dependents
      updates, undo - can't follow the renumbering). compact-light and renumber (--start <hex>)
      take the same options but --target-file; renumber takes no
      --accept-injections. compact-light also takes --esl: the ESL flag is set
      on the output after a successful compact (never on a file named .esl).
      Range: 2,048 own records or fewer take 0x800-0xFFF; 2,049-4,095 take
      0x001-0xFFF only with HEDR 1.71 and a master (else refused); more are
      refused. A plugin that already has the ESL flag is refused (already_light;
      force passes only that, not the identity checks of the dependents). IDs
      that patches inject are not kept free.
      With --dependents, a dependent with HEDR below 1.71 that would receive an
      ID below 0x800 refuses the run: resave it in the Creation Kit. With --load-order and --data but no --dependents,
      the result lists the plugins that have the renumbered one as a master
      (dependents_not_updated): they still point at the old IDs.
  skqe-w list-dependents <plugin> --load-order <plugins.txt> [--data <folder>]
      Read-only. The plugins of the load order that have <plugin> as a master
      (--data defaults to the plugin's folder), with how many of their records
      carry its index: overrides of its records, and injected ones. The load
      order is the game's: the five base masters, Skyrim.ccc (beside the Data
      folder), then plugins.txt.
  skqe-w navmesh-world --plugins <list file> --csv <out.csv> [--member N | --all] [--mirrors] [--flip] [--rule ID,..]
      The navmesh rules (C-NAVM-018 to 055) over a load order given as a list of plugin paths: the findings of the last
      plugin, of plugin N or of every plugin, judged against the winners of the whole list (the road path rules
      C-NAVM-050 to 054: each plugin's own NAVI against it and its masters, through their own; a plugin with no
      path list of its own is judged for the navmeshes it holds a record of, against the list that wins among it
      and its masters; one whose master is not in the list before it is not judged for these rules, and it is said).
)");
    puts(R"(  skqe-w profile <plugin|folder>... [--list file] [--data <folder>]... [--load-order plugins.txt] [--json | --csv] [--out <folder>]
                   [--bash-tags-csv <file>] [--shard i/n] [--threads N] [--tag-lists ordered|unordered] [--tags-compat analyzer] [--base-copy winning|defining] [--include-bethesda] [--pending-mb N] [--no-itm] [--no-tags] [--tags <csv>] [--itm-masters <folder>] [--evidence N] [--ccc <Skyrim.ccc>]
      Read-only: what each plugin does, from its records. New and override records per type, new placed references and
      the cells and worlds they are in, the record type histogram (a type over 50 / 75 / 90 percent), for each overridden
      type the sets of fields the overrides change against the copy they override (the winning copy among the plugin's
      own masters) with their shares and whether one set, or a few fields, covers 75 / 90 percent ("focused"), the masters
      (Bethesda, Creation Club, mod), ITM and deleted records, which mods' records it overrides ("patch-like": two or more
      non-Bethesda masters), the bash tags (rules in data/bash_tags.csv; --bash-tags-csv writes them in BashTags.csv's layout) with evidence, and a rule-based category.
      Masters are searched in the plugin's own folder, then in the --data folders; a master found as two different files
      is reported ambiguous (the first is used). Without plugins, --load-order plus --data profiles every plugin of the
      order. --out writes CSV tables (plugins, types, signatures, masters, tags, evidence, cells; one set per --shard).
      Not scanned, listed as skipped with a reason in the plugins table (columns skipped, tag_source) and counted in the summary:
      the 80 Bethesda plugins (the base masters and Creation Club plugins, data/bethesda_plugins.txt; --include-bethesda scans
      them), a Bashed Patch (TES4 author "BASHED PATCH"), and a plugin whose description holds a {{BASH:Tag1,Tag2}} block
      (the author's tags win; reason "tags in description"; removed Wrye Bash tags are dropped, the names it split into several tags are
      not carried but scanned for: only the successors the plugin's records call for are tags). A skipped plugin is still usable as a master.
  skqe-w patch-decisions <plugin|folder>... [--list file] --data <Data> [--load-order plugins.txt] [--ccc <Skyrim.ccc>] --db <out.db>
                   [--csv-dir <folder>] [--slice name] [--all] [--threads N] [--shard i/n] [--max-value-bytes N] [--append]
      Read-only: for every override record of a patch-like plugin (two or more mod masters; --all: every plugin), per field,
      what the patch's author decided: kept the winner, took one master's value, went back to the vanilla value, merged lists,
      merged flags or array elements, or wrote a new value. The copies are the record in every master that has it, in load
      order. Written to a SQLite database (plugins, records, decisions, meta; one transaction per plugin) and, with --csv-dir,
      class_by_type.csv, field_rules.csv (how often each candidate rule reproduces the patch), rules_by_class.csv and
      plugin_summary.csv. Fields where only the order of a set-like list differs are no rows; rows carry contested (a master other than the winner
      changed the field and the winner does not hold it) and, for records with a missing master, incomplete. The Bethesda plugins (and the
      Creation Club plugins --ccc / Skyrim.ccc lists) and Bashed Patches are not scanned; a plugin with a {{BASH:}} description
      is scanned and marked desc_tags. An existing --db is refused unless --append. The output may not be in a game folder.
  skqe-w bashed-patch compare --input <config.json> --patch <patch.esp> --data <Data> --out <folder> [--winner-only] [--no-carry-compression] [--mergers 315|dev] [--threads N]
      Read-only: predicts a bashed patch from the load order and the bash tags applied to each plugin (config.json: loadOrder,
      tags per plugin, importers with their sources, excluded plugins), then compares the prediction with the real patch record
      by record and field by field: slots.csv (one row per record and field where the prediction or the patch differs from the
      winning copy, with the state match / differs / not_in_patch / patch_only / record_missing) and records.csv.
  skqe-w navmesh-report <plugin|folder|--list file>... --out <folder> [--data <folder>]... [--shard i/n] [--no-overlap] [--no-rules] [--cap N]
      Tables for many plugins: navmesh connections across cells that do not touch, empty navmeshes, navmeshes in several
      pieces, navmeshes lying on one another, and the counts of every navmesh rule.
  skqe-w check-assets <folder | file.nif|.hkx|.dds|.pex | archive.bsa | plugin>... [--data <Data folder>] [--tier 2-4]
      [--strict] [--json] [--csv <file>] [--summary] [--threads N]
)" R"(  skqe-w check-assets --plugin-db <x_plugin.db> --assets-db <x_assets.db> [--loaded proven|possible|all] [--tier 2-4]
      [--strict] [--json] [--csv <file>] [--summary] [--threads N]
  skqe-w check-assets --build [--data <Data>] [--load-order <plugins.txt>] [--out-dir <folder>] [--loaded ..] [--tier ..]
)" R"(      Read-only. Asset files Skyrim SE cannot use, or may not: meshes with Skyrim LE geometry, 32-bit (LE) or
      unreadable Havok files, damaged or odd textures, and compiled scripts (.pex) that call Game.GetForm or
      Game.GetFormEx (AS-PEX-001 a hard-coded id with load-order byte 05-FD, FE or FF, AS-PEX-002 a computed id, AS-PEX-004 a
      GetForm literal of 0x80000000 or above, which always returns None (GetForm takes a signed int; GetFormEx does not), all tier 2:
      the byte is the plugin's position in the load order, which differs per installation, so use Game.GetFormFromFile;
      AS-PEX-003 a literal with byte 00-04, an official master, tier 1: reliable). In database mode a script is loaded
      when a used record attaches it (VMAD) or an attached script extends it; a global-function library (a shared GetForm
      helper no record attaches) shows as unreferenced. Four tiers: 1 benign, 2 warning, 3 serious, 4 critical (might
      crash, will crash, or corrupts). --tier takes one (3), a list (1,2,4), a range (2-4) or a mix (1,3-4); default 2-4.
      FILES MODE (a folder, files, archives or plugins; no load order): a folder is read with every .bsa in it; a plugin
      means <name>.bsa and <name> - Textures.bsa beside it and its own FaceGen folders (--data: where a bare plugin name
      is looked for). Nothing says whether the game loads a file, so every finding has `loaded: unknown`. Exit 1 when a
      tier 4 finding is reported (--strict: tier 3 too).
      DATABASE MODE (--plugin-db and --assets-db, a skqe build-db and a skqe build-assets database of the SAME snapshot,
      same --stamp; --build makes the pair first with the settings' Data folder and load order, or --data /
      --load-order, into --out-dir or the output.dir setting): a problem file only matters when the game loads it, so
      each finding says how the game reaches the file: `loaded` (proven = a form the game uses names it, directly or
      through a mesh, a Havok project chain or a folder convention (FaceGen, terrain LOD, interface, DAR/OAR animation
      folders); possible-script = only forms a script may fetch with a computed id reach it; unused-records = only winning
      records nothing used names; overridden-only = only record versions another plugin overrides; unreferenced = no
      record names it; not-winner = another copy of the path wins), `via` (one shortest chain from a root) and `records`
      (how many used records reach it). Used forms: placed objects and the cells and worlds, LSCR COBJ IDLE SMBN SMQN SMEN
      EQUP MOVT DOBJ CLFM WOOP, quests that start with the game, playable races and head parts, the engine's forms and
      Skyrim.esm's below 0x800, forms a script fetches by literal (GetFormFromFile and others), and everything they
      reference. A finding in a file that is not proven loaded counts as tier 1. WHAT THE DEFAULT SHOWS: --loaded proven
      and --tier 2-4, so only proven findings of tier 2-4; --loaded possible adds possible-script ones (flagged, their own
      tier); --loaded all lists every level (the not-proven ones are tier 1: add --tier 1-4). Exit 1 only when a PROVEN
      tier 4 finding is reported (--strict: tier 3 too). Counts of the levels you do not read are from the databases'
      facts (nothing re-read). --csv is the only file written (besides --build's databases), never into a game folder
      or --data. `skqe-w check-assets --list-checks` lists every check with its ID, tier and reason.
  skqe-w check <plugin|folder>... [--data <masters folder>] [--json] [--csv out.csv] [--summary]
      Scan and advise: reads each plugin, changes nothing, and lists every
      finding with a code, a severity (error: the game or the Creation Kit
      crashes or data is lost; warning: it reads something other than what was
      written; note: harmless), the form and field, what the game does, and the
      fix if there is one. --data names the masters' folder (default: the
      plugin's own). --json: one JSON object per plugin. --summary: counts per
      code over all plugins. Exit code 1 when any plugin has a structural error.
      The validation layer also judges each value against the rules in
      validation_rules.csv (next to the exe): a finding per value a rule
      rejects, its code the rule id, its severity the rule's (error, warning,
      info), with the value, what a valid one is and why it matters in the
      Creation Kit or the game. A rule on a FormID's target reads the masters'
      files (--data). --validation error|warning|info|off: the lowest
      severity reported (default warning: errors and warnings);
      --no-validation: off. --rule ID,PREFIX*,..: only those rules (a rule
      below the severity filter, or not checked, is said on stderr). A bad row
      of the rule file is skipped and named; the other rules run.
      --cycles-only (with --load-order): build the graph once for the whole order
      and report only the cycles, with none of the per-plugin checks (seconds
      for the whole order instead of the time of every plugin's own checks).
      --load-order <plugins.txt> (with --data): the cycles are judged across the
      whole load order (as skqe build-db has it: the five base masters, Skyrim.ccc, the starred lines of
      plugins.txt, every master before the other plugins) with the last copy of every form winning, so a loop that
      closes through plugins that are not masters of one another is found; each
      finding names the plugins whose copies make it. Without it a plugin is
      judged with its own masters only. With --load-order and no plugin named,
      every plugin of the load order that has a file is checked.
      Cycles: a leveled list (LVLI, LVLN, LVSP), an NPC_ template chain (TPLT),
      a world's parent chain (WNAM, where PNAM says it takes the parent's land,
      LOD or climate), a location's (PNAM) or a perk's (NNAM) that leads back to
      itself is a structural error (LEVELED_CYCLE, TEMPLATE_CYCLE,
      WORLD_PARENT_CYCLE, LOCATION_PARENT_CYCLE, PERK_CHAIN_CYCLE; the rules
      X-LVLI-CYCLE .. X-PERK-NNAM-CYCLE, which --rule selects): one finding per
      cycle with its forms and what the game does, found through the masters'
      files (--data) with each form's winning copy. The edit ops refuse to
      create one (code cycle; force writes it with a warning).
      Exit code: 1 when a plugin has a structural error; validation findings
      do not change it unless --strict is given (then an error-severity rule
      finding counts too). --fix fixes structural findings only (rule
      findings have no automatic fix) and exits on what it could not fix.
  skqe-w rules [--all] [--json]
      The validation rules: how each is checked (an expression, in code, or
      not, and why), and the fields it is placed on. Without --all only the
      rules that are not plain expressions are listed, then the counts.
)" R"(  skqe-w check <plugin> --fix [CODE,..] (--out <file> | --dry-run) [--overwrite]
      Runs the fixes of the findings (the errors, or those codes of any
      severity), each listed with its before and after, saves to --out and
      checks the result. What can't be fixed safely is listed as not fixed:
      Skyrim.esm is never removed, HEDR 0.94 never gets a 1.71 stamp, a count
      whose field is too narrow for its list is left (COUNT_MISMATCH: a
      one-byte LLCT with over 255 entries); COUNT_MISMATCH sets a count to
      its list's length, each as its own op: one that is refused is listed as
      not fixed and the other fixes are still saved. A code
      no check has is refused (exit code 2, nothing done). Exit code 1 when
      errors are left in the saved result.
  skqe-w show <plugin> [--form F]
      A record (default TES4): every value, its path, byte offset and size.
  skqe-w describe <plugin> --form F [--field P] [--json] [--full]
  skqe-w describe --type T --field P [--json]
      Read-only. What each value is, holds and takes: kind, value, range,
      options or flag names (with --field or --full), FormID target types,
      read-only and why, rules (cell_crossing, unknown_area). --type: from
      the catalogue and the dictionary alone. See SKQE_W_REFERENCE.md.
  skqe-w why <plugin> --form F [--data <folder>] [--load-order <plugins.txt> | --db <x.db>] [--json]
      Read-only. Why a placed reference (REFR, ACHR, P***) must be
      persistent: every reason the Creation Kit has (its base object, its
      own data, and every form that points at it: linked references,
      enable parents, script properties, quest aliases, packages,
      conditions, ...), each with a short reason, numbered steps that
      explain it, and the fix; or "no reason found" and what was searched.
      Searched: the plugin and its masters (--data, default: the plugin's
      folder); --load-order: also every active plugin of the load order;
      --db: a skqe build-db database (its form_refs: every plugin it holds;
      navmesh door links are not in it, and the result says so).
      --json: the shape the edit panel reads (SKQE_W_REFERENCE.md).
  skqe-w edit <plugin> --form F [--data <folder>] [--load-order <plugins.txt>] [--db <x.db>].. [--overwrite] [--keep-going] [--ascii] [--no-color]
      A terminal menu over one record: its values numbered, grouped by
      subrecord; a number edits one (enum: pick an option; flags: toggle;
      others: a value checked against its range). Every change is a set op.
      A question (cell_crossing, unknown_area) is asked: yes / no, either
      kept with "don't show this again" (/prompts lists and resets them).
      /save <file> /undo /diff /check /ops [file] /find <question> (skqe dbq,
      skqe.exe beside skqe-w.exe) /prompts /clear /help /exit. Never saves
      into the game's folder or its Data; onto the input only with
      --overwrite. A /command at any prompt leaves the prompt and runs. Reads a
      script of inputs from stdin too: it stops at the first refusal (exit 1)
      unless --keep-going, and answers a question with "<kind> <1-4>".
      Exit code 0: saved or quit.
  skqe-w tree <plugin>
      Read-only. Groups and records, one line each: group type and label;
      record type, stored FormID, flags, form version and the header's
      version-control bytes, in file order.
  skqe-w new-plugin <file> [--version 1.70] [--master X.esm].. [--esm]
      [--esl] [--localized] [--author T] [--description T] [--data <folder>]
      [--load-order <plugins.txt>] [--overwrite]
      A new, empty plugin with the header the Creation Kit writes: HEDR 1.71
      (or 1.70), next object ID 0x800 (0x001 for a light plugin with HEDR 1.71
      and a master), author and description as UTF-8, the masters (placed by
      the load order rules from their files with --data, which also gives each
      master's DATA its file size; else in the order given), INTV 1. An
      existing file is kept unless --overwrite (or --force).
  skqe-w placement-proof <layouts.tsv> <out.tsv>
      Read-only check of where add-sub places new subrecords: each input line
      (records, type, signatures, indexes) has each listed subrecord taken out
      and placed again; one line out per test (records, type, index,
      signature, the place it got or -1 and the refusal).
  skqe-w nif inspect <mesh> [--what header,bounds,textures,strings,skin,extra,collision|all] [--data <folder>]
      [--load-order <plugins.txt>] [--game-winner]
      Read-only. The NIF library's facts about one mesh, as its JSON on stdout
      (default sections: header, bounds, textures); the file it came from is
      printed on stderr ("source: ..."). <mesh> is an absolute or relative
      file, a path under the Data folder (the loose file, else the archive of
      the Data folder that holds it), or <archive>.bsa:<path in the archive>.
      A name that could mean two files is refused and the choices listed: a
      relative file under both the current folder and the Data folder, or an
      entry held by several archives (--game-winner takes the one the game
      loads last: its own archives, then plugin archives in load order from
      the five masters, Skyrim.ccc and --load-order). Bounds are raw floats in
      the mesh's own space (the root node's transform excluded), with the
      variants that include it or leave hidden shapes out. Exit 1 when the
      mesh is refused (not found, ambiguous, over 64 MiB, damaged, not Skyrim
      LE/SE) or this build has no NIF support, 2 usage; skqe-w nif version,
      or --version, names the library.
  skqe-w ops
      The ops and their arguments: set, add-sub, remove-sub, add-item,
      remove-item, add-record, copy-as-override, copy-as-new, duplicate,
      change-formid, delete-record, remove-override, add-master,
      remove-master, clean-masters, sort-masters, set-flags, move-ref,
      set-form-version, set-header, refresh-header, rebuild-onam, apply-map,
      compact-light, renumber, upgrade-le, localize, delocalize, add-condition,
      move-condition, move-sub, move-vertex, move-edge, snap-edge-to-cell-border (navmesh
      geometry; the result says what is left stale), finalize-navmesh (a cell's portals,
      grids, door links and navmesh info, rebuilt), drop-navmesh, undelete-navmesh and
      delete-navmesh (a navmesh dropped to -29999 or removed, its cell finalized, in a patch
      for the load order or in the plugin), the vmad-* script ops,
      undelete-refs, clean-itm and clean. A damaged header (TES4)
      refuses every op (bad_header).
      --data names the folder with the masters' files: add-master, sort-masters
      and copy-as-override place masters by the load order rules (the masters
      group first, every master before its dependents). --load-order orders the
      masters that don't depend on one another as in that plugins.txt.
  skqe-w rebuild --db x.db --out-dir <folder> [--name P] [--smallest N] [--offset N]
                   [--csv out.csv] [--keep-all] [--no-compare] [--overwrite] [--patterns patterns.json]
      An existing file in --out-dir is kept (cause output_exists) unless --overwrite; the source plugin is never replaced.
      Plugins written back from a skqe build-db --with rebuild database, smallest
      first (--smallest N of them, skipping --offset N; --name for one), each
      compared with its original at three levels. A rebuild identical in bytes is
      deleted unless --keep-all; --no-compare only writes. Refuses a game Data
      folder.
  skqe-w mastercheck <plugin|folder>... [--csv out.csv]
      Read-only. add-master on each plugin in memory, then every record compared
      with the original by decoded values and what its FormIDs point at.
  skqe-w selfcheck <plugin|folder>... [--threads n]
      Read-only. The tracer against the decoder on every subrecord, every value
      encoded back and compared, group placement against the writer's rules. A
      localized plugin's text fields are checked against its english tables:
      a subrecord that is no 4-byte ID or an ID that is text bytes is damage
      (text written inline under the flag), and fails the check.
  skqe-w roundtrip <plugin|folder>... [--csv out.csv] [--recompress] [--threads n]
      Read each plugin, write it back in memory at three levels, compare with the
      input. Writes nothing except --csv.

Exit codes: 0 done, 1 an op or check failed, 2 bad usage or unreadable input.)");
    puts(R"(
  skqe-w eslify plan --data <Data> --plugin X.esp [--load-order <plugins.txt>] [--all-plugins] [--overlay <folder>] --out-plan <dir> [--overwrite]
      Read-only on Data. Is the plugin eligible for ESL compaction, and what would it touch? Eligibility: not
      already light (already_light), its own records fit a light range (too_many_records: 2,048 or fewer take
      0x800-0xFFF, up to 4,095 need HEDR 1.71 and a master), no record names a master index past its master list
      (bad_master_index), no dependent with HEDR below 1.71 would receive an ID below 0x800 (dependent_header), and
      no dependent is refused by apply-map. The numbering is compact-light's, as a dry run. Every dependent in Data,
      active or not, is listed with the records to visit, overrides, expected changes, injected records (an
      anomalous patch: left as it is, reported), and CRITICAL missing-record references (to the plugin, answered by
      no record). Writes <dir>\plan.json (a stamp of every plugin read: size, CRC32, SHA-256; the range, counts and
      per-dependent lists; a placeholder for the outside files) and the map as X.esp.json, X.esp.csv and
      X.esp_FormIDMap.txt. Text summary on stdout; exit 0 eligible, 2 with the STOP reasons (also dependent_unreadable: a plugin that names the target but does not read). --load-order defaults to
      the game's plugins.txt (none found: every plugin counts as active); every dependent in Data is planned either
      way, --all-plugins is accepted for the command line of `eslify run`. --overlay <folder> (the out folder of earlier
      runs): a plugin that is in the folder is read from there instead of Data (the target and the dependents alike;
      the dependents are the plugins of both folders); each stamp in plan.json records the path read, and plan-check,
      verify and run use it.
  skqe-w eslify run --data <Data> --plugin X.esp --out <folder> [--load-order <plugins.txt>] [--all-plugins] [--dry-run] [--replace-catalog-map] [--pex <exe>] [--no-scripts]
  skqe-w eslify run <plan dir> --out <folder> [--all-plugins] [--dry-run] [--pex <exe>] [--no-scripts]
      Compacts the plugin into <folder>, the out folder, which is a mod of its own: <folder>\X.esp and every dependent
      that needed an update, <folder>\ESLification\X.esp_FormIDMap.txt (the catalog map) and X.esp.json / .csv (the map
      document), and a project folder <folder>\ESLification\projects\X.esp_<yyyymmdd_hhmmss>\ (plan.json, verify.txt,
      run.txt, out_manifest.json, backup\). --out is required: a folder that does not exist (made), an empty one, or
      one that has an ESLification\ folder; never a folder inside Data. Data is never written. The plan is made
      with the out folder as the overlay (a plugin an earlier run left there wins over Data's copy: a dependent of two
      compacted plugins ends with both renumberings). Not eligible: exit 2, the plan stays in the project folder. The
      target and every dependent the plan says to update are renumbered into the project's staging folder (apply-map of
      the plan's map, the ESL flag on the target unless it is an .esl file); anomalous patches are not touched and are
      listed in an injection report (run.txt and out_manifest.json); plugins that need no change are not written. The
      staged plugins are verified (as eslify verify): a failure removes staging and leaves the out folder as it was.
      Then every staged file moves into the out folder; a file it replaces goes to the project's backup\ first; each
      written file is read back and compared by SHA-256; out_manifest.json lists every file (path, kind, source,
      SHA-256, and the SHA-256 of what it replaced): undoing a run is putting the backup back. --dry-run: the plan and
      the inventory of everything a run would write (would_write.txt, plan.json outside_files), nothing outside the
      project folder. `eslify run <plan dir> --out <folder>` runs the plan a dry run left, after plan-check (a plan
      made for another out folder is refused). --pex and --no-scripts are for the outside-files pass.
  skqe-w eslify scan --data <Data> [--plugin X.esp] [--load-order <plugins.txt>] [--all-plugins] [--out <folder>] [--report <file>] [--pex <exe>] [--no-scripts]
      Read-only. For every compaction map of the catalog (<Data>\ESLification\*_FormIDMap.txt, and the out folder's; the
      out folder's map wins for a plugin) or only --plugin's: does it fit the compacted plugin the out folder / Data holds?
      Fits: no moved old ID is an own record of it, and every moved new ID is. Not fitting maps are listed with the reason
      (the original uncompacted plugin is in Data, the map does not fit, the plugin is not in Data) and not scanned. For a
      fitting map: every active plugin that names it as a master (--all-plugins: every plugin, inactive ones marked) is
      checked against the target's own IDs read from the compacted plugin: records still on old IDs (overrides and
      references), CRITICAL references no record answers, and injecting patches (ANOMALOUS: records under the target's index
      it does not have); scripts (pex patch --dry-run: to patch, computed IDs, unreadable); FaceGen and voice files with an old
      name and no new-named twin; config files with pairs still on old IDs. --out is an overlay (its plugins and maps count,
      its files win). --report: the same as tagged lines (MAP, PLUGIN, ANOMALOUS, CRITICAL, SCRIPT, FACEGEN, VOICE, CONFIG,
      NOTEFFECT, ABSENT, UNREADABLE, SUMMARY). Exit 0 always, 2 when it cannot run.
  skqe-w eslify patch --data <Data> --plugin <patch.esp> --out <folder> [--load-order <plugins.txt>] [--all-plugins] [--dry-run] [--pex <exe>] [--no-scripts] [--mod <folder>]
      A patch installed later. Every master of the patch that has a catalog map in effect and on which the patch still has
      old IDs is applied in one run, in master order (apply-map per master from the JSON map document beside the catalog
      map when it holds the same renumbering, else the text map with the compacted plugin's own records, so overrides of
      unchanged records are not injections); each step is staged and verified. A patch that injects records under any of
      those masters is refused as ANOMALOUS (exit 2, untouched, reported); one with no old ID: "nothing to do". The patch is
      read from the out folder first. Written into the out folder as eslify run does (staging, lock, commit, backup\,
      out_manifest.json, re-read), project folder <out>\ESLification\projects\<patch>_patch_<stamp>. Verified before the commit:
      the staged patch has no old ID of any applied map, no record added or lost, records the maps do not touch are
      byte-identical. --mod <folder>: the patch mod's own folder; its FaceGen, voice, config and script files for those
      masters' forms are renumbered too (the same pass as eslify run, with that folder as the source). --dry-run does
      everything but the commit.
  skqe-w eslify verify <plan dir> --compacted <folder>
      Read-only. First plan-check (below). Then the plugins of <folder> (made with compact-light --esl
      --dependents --out) against the originals the plan stamped in Data: a record twice is a failure; records the
      plan did not list byte-identical (header too); listed ones have the same header (flags, form version),
      decode to the planned values (old IDs mapped to new) with their subrecords in the original's order (plan.json's
      order_free_lists names the fields whose lists may be compared as sets: none), and no old FormID left, none in a
      subrecord the decoder cannot read unless plan.json's known_lookalikes lists that spot; overrides at their new
      IDs; the groups around a record (temporary or persistent children, blocks) as they were; all of TES4 (ONAM
      mapped, INTV, INCC, masters, HEDR count and, as planned, the next object ID); the ESL flag on the target. Every
      plugin the plan stamped is accounted for: dependents that need no change (or are anomalous) must be
      byte-identical when present, a plugin in the folder the plan does not name fails, a Strings file must equal
      Data's. Writes <plan dir>\verify.txt; exit 0 passed, 2 failed.
  skqe-w eslify plan-check <plan dir>
      Read-only. Does the plan still describe Data? Every stamped plugin, the listing of Data's plugins (a plugin
      added since may name the target as a master), plugins.txt, patterns.json, this exe and the plan's own map
      files are checked against the plan; exit 0 yes, 2 with what changed. `eslify run` (phase 3) calls it first.
  skqe-w eslify check-headers --data <Data> [--load-order <plugins.txt>] [--all-plugins] [--csv <file>]
      Read-only. Every plugin whose HEDR is below 1.709 reads each object ID below 0x800 as a Skyrim.esm form, whatever
      index the FormID carries. Lists those plugins' FormID values (record FormIDs and decoded fields) that are below
      0x800 under an index other than Skyrim.esm's (another master, or the plugin itself), grouped per plugin with the
      count, the distinct IDs and examples. BROKEN: the index names a plugin with HEDR 1.709 or higher that has a
      record of its own at that ID (the value was meant for it and lands on Skyrim.esm). Else "reads as Skyrim.esm's
      TYPE EDID" when Skyrim.esm has that ID, or "points at nothing either way". With --load-order only the active
      plugins are checked (--all-plugins: every plugin of Data); with neither, every plugin. A plugin with no master is not checked. --csv: one row per value.
  skqe-w esmify plan  --data <Data> --plugin X.esp --out-plan <folder> [--overlay <out folder>] [options]
  skqe-w esmify run   --data <Data> --plugin X.esp --out <folder> [--dry-run] [options]
  skqe-w esmify check --data <Data> --plugin X.esp [--overlay <out folder>] [options]
      options: [--load-order <plugins.txt>] [--persist F[,F..]] [--persist-scripted] [--with-masters] [--no-scripts] [--allow-unreadable]
      Gives a plugin the ESM flag, as the last step: first every reference that something finds by FormID (records of any
      plugin in Data, scripts, configs) is made persistent and put where the game reads it, changes to persistent
      references follow, stale cell tables (OFST) go, the header's override list (ONAM), record count and next object ID are
      rebuilt. The name stays X.esp and no FormID changes. Refused, with the reasons: a master without the ESM flag
      (--with-masters converts the chain in order), cells the game would not find or read in a master, damage, a plugin in
      Data that cannot be read and so may name something here (--allow-unreadable goes on without it). Reported:
      every record whose winner changes because a master loads earlier (load_order_changes.csv), forms scripts work out at
      run time, exterior cells named by FormID, references with scripts, large references, deleted navmeshes. The new file
      is checked with a reader of its own before anything is written. plan makes and checks it and drops it again; run
      writes it into the out folder as eslify run does (staging, lock, backup\, manifest); check looks at a plugin that is
      flagged already (run repairs it). Exit 0 done or fine, 2 refused, failed, or (check) something is missing.
  skqe-w esmify rollback <project folder>   undoes a run, finished or cut short
  skqe-w esmify finish   <project folder>   marks a run done whose files are all in place
  skqe-w apply-map also reads the catalog's own map text (<plugin>_FormIDMap.txt, with the !PLUGIN header lines
      and OLD|NEW rows): --map X.esp_FormIDMap.txt. Merge, version and rename maps are read, not applied.)");
}

std::wstring ExeDir() {
    return fs::path(skqe::platform::ExePath()).parent_path().wstring();
}

// skqe-w rebuild: plugins from a database, smallest first, each compared with its original.
int CmdRebuild(const std::vector<std::wstring>& args) {
    std::wstring db, patterns, outDir, csvPath;
    std::string only;
    int limit = 0, offset = 0;
    bool keepAll = false, noCompare = false;
    bool overwrite = false;
    for (size_t i = 0; i < args.size(); ++i) {
        const std::wstring& a = args[i];
        auto next = [&]() -> std::wstring { return i + 1 < args.size() ? args[++i] : std::wstring(); };
        if (a == L"--db") db = next();
        else if (a == L"--patterns") patterns = next();
        else if (a == L"--out-dir") outDir = next();
        else if (a == L"--csv") csvPath = next();
        else if (a == L"--name") only = Narrow(next());
        else if (a == L"--smallest") limit = skqe::platform::WToI(next().c_str());
        else if (a == L"--offset") offset = skqe::platform::WToI(next().c_str());
        else if (a == L"--keep-all") keepAll = true;
        else if (a == L"--overwrite") overwrite = true;
        else if (a == L"--no-compare") noCompare = true;
        else {
            fprintf(stderr, "rebuild: unknown option %ls\n", PW(a));
            return 2;
        }
    }
    if (db.empty() || outDir.empty()) {
        fprintf(stderr, "usage: skqe-w rebuild --db x.db --out-dir <folder> [--name P] [--smallest N] [--offset N] [--csv out.csv] [--keep-all] [--no-compare] [--overwrite]\n");
        return 2;
    }
    if (patterns.empty()) patterns = ExeDir() + L"\\patterns.json";
    if (!GuardedOutput("rebuild --out-dir", outDir + L"\\x.esp") || !GuardedReport("rebuild --csv", csvPath)) return 2;
    std::error_code ec;
    fs::create_directories(outDir, ec);
    Rebuilder rb;
    std::string err;
    if (!rb.Open(db, patterns, &err)) {
        fprintf(stderr, "rebuild: %s\n", err.c_str());
        return 2;
    }
    auto list = rb.ListPlugins(limit, offset, only, &err);
    if (!err.empty()) {
        fprintf(stderr, "rebuild: %s\n", err.c_str());
        return 2;
    }
    FILE* csv = nullptr;
    if (!csvPath.empty()) {
        csv = skqe::platform::OpenFile(std::filesystem::path(csvPath), "wb");
        if (csv) fputs("plugin,size,rebuilt_size,step,cause,detail\n", csv);
    }
    const char* kSteps[] = {"none", "a_decoded", "b_field_order", "c_bytes"};
    int counts[5] = {0};
    size_t total = 0, skipped = 0;
    for (const auto& p : list) {
        ++total;
        Bytes out;
        std::string why;
        int step = -1;
        std::string cause, detail;
        const bool built = rb.Build(p, &out, &why);
        std::wstring target = outDir + L"\\" + fs::path(std::wstring(p.path)).filename().wstring();
        int64_t rebuiltSize = -1;
        // Never the plugin it was built from; another existing file only with --overwrite.
        const bool isSource = skqe::SameFilePath(target, p.path);
        if (isSource || (!overwrite && skqe::platform::Exists(skqe::platform::FsPath(target)))) {
            cause = isSource ? "output_is_source" : "output_exists";
            detail = isSource ? "the output is the plugin it is rebuilt from: left as it is" : "exists: left as it is (--overwrite replaces it)";
            fprintf(stderr, "rebuild: %s: not written: %s %s%s\n", p.name.c_str(), Narrow(target).c_str(), isSource ? "is the plugin it is rebuilt from, which is never replaced" : "exists",
                    isSource ? "; give another --out-dir" : "; --overwrite replaces it");
            ++skipped;
            step = -2;
        } else if (!built) {
            cause = "rebuild_failed";
            detail = why;
        } else {
            rebuiltSize = static_cast<int64_t>(out.size());
            FILE* f = nullptr;
            if ((f = skqe::platform::OpenFile(std::filesystem::path(target), "wb"))) {
                if (!out.empty()) fwrite(out.data(), 1, out.size(), f);
                fclose(f);
            } else {
                cause = "cannot_write_output";
            }
            if (cause.empty() && !noCompare) {
                CompareResult r = ComparePlugins(target, p.path, rb.catalog());
                step = r.step;
                cause = r.cause;
                detail = r.detail;
            }
        }
        if (step != -2) ++counts[step + 1];
        if (!keepAll && step == 3) fs::remove(skqe::platform::FsPath(target), ec);
        if (csv) {
            fprintf(csv, "%s,%lld,%lld,%s,%s,%s\n", CsvField(p.name).c_str(), static_cast<long long>(p.size),
                    static_cast<long long>(rebuiltSize), step == -2 ? "skipped" : step < 0 ? "build_failed" : kSteps[step], CsvField(cause).c_str(),
                    CsvField(detail).c_str());
            fflush(csv);
        }
    }
    if (csv) fclose(csv);
    printf("plugins: %zu   bytes: %d   field order: %d   decoded: %d   neither: %d   build failed: %d   skipped (output exists): %zu\n", total, counts[4],
           counts[3], counts[2], counts[1], counts[0], skipped);
    return 0;
}

// Path options as typed (shell completion leaves a trailing "\" or "/" on a folder). A folder option loses its
// trailing separators, so "Data\" and "Data" name the same folder and its parent is the game folder (Skyrim.ccc
// lives there). A file option that ends in a separator names a folder, not a file: refused with a clear message.
bool NormalisePathArgs(std::vector<std::wstring>* args) {
    static const std::set<std::wstring> kFolders = {L"--data", L"--out-dir", L"--out-plan", L"--compacted"};
    static const std::set<std::wstring> kFiles = {L"--out", L"--map-doc", L"--load-order", L"--target-file", L"--ops", L"--csv", L"--db", L"--patterns"};
    auto isSep = [](wchar_t c) { return c == L'\\' || c == L'/'; };
    for (size_t i = 0; i + 1 < args->size(); ++i) {
        const std::wstring& opt = (*args)[i];
        std::wstring& v = (*args)[i + 1];
        if (kFolders.count(opt)) {
            // Keep a root ("C:\", "\"): its separator is the folder.
            while (v.size() > 1 && isSep(v.back()) && !(v.size() == 3 && v[1] == L':')) v.pop_back();
            ++i;
        } else if (kFiles.count(opt)) {
            if (!v.empty() && isSep(v.back())) {
                fprintf(stderr, "%ls %ls: names a folder (it ends in a separator); give a file\n", PW(opt), PW(v));
                return false;
            }
            ++i;
        }
    }
    return true;
}

// A run that saves into a staging folder and moves the files into place later (eslify run / patch) hands the journal groups of its
// saves here once the files are in place: each names the file it was moved to, in `outDir`. A warning is said, never fatal.
void FlushDeferredJournal(std::vector<skqe::edit::JournalGroup>* groups, const fs::path& outDir) {
    for (auto& g : *groups) {
        const skqe::Value* out = g.header.Find("output");
        if (out && out->IsString()) skqe::edit::SetJournalOutput(&g, (outDir / fs::u8path(out->AsString()).filename()).wstring());
    }
    const std::string jw = skqe::edit::WriteJournalGroups(*groups);
    if (!jw.empty()) fprintf(stderr, "warning: %s\n", jw.c_str());
    groups->clear();
}

#include "skqeedit_navreport.inc"
#include "skqeedit_profile.inc"
#include "skqeedit_decisions.inc"
#include "skqeedit_bashpatch.inc"
#include "skqeedit_eslify.inc"
#include "skqeedit_eslify_run.inc"
#include "skqeedit_eslify_scan.inc"
#include "skqeedit_eslify_patch.inc"
#include "skqeedit_esmify.inc"
#include "skqeedit_nif.inc"
#include "skqeedit_strings.inc"
#include "skqeedit_checkassets.inc"

}  // namespace

int SkqeWMain(int argc, wchar_t** argv) {
    skqe::platform::InitTextLocale();  // (Linux: %ls prints non-ASCII paths)
    if (argc < 2 || std::wstring(argv[1]) == L"help" || std::wstring(argv[1]) == L"--help") {
        Help();
        return argc < 2 ? 2 : 0;
    }
    std::wstring cmd = argv[1];
    if (cmd == L"--version" || cmd == L"version") {
        printf("skqe-w %s\n%s\n", SKQE_VERSION, skqe::nif::VersionLine().c_str());
        return 0;
    }
    std::vector<std::wstring> args(argv + 2, argv + argc);
    // The journal's own options, for every command that saves: --journal <folder>, --no-journal.
    {
        auto& jc = skqe::edit::JournalConfig();
        jc.version = SKQE_VERSION;
        jc.commit = SKQE_GIT_COMMIT;
        std::wstring envRecords;
        if (skqe::edit::SkqeWEnv("SKQE_W_JOURNAL_RECORDS", &envRecords)) jc.recordLevelAbove = static_cast<size_t>(skqe::platform::WToI64(envRecords.c_str()));
        // A journal option is an option, not the value of a flag that takes any text (--author --no-journal).
        static const std::set<std::wstring> kTextFlags = {L"--value", L"--text", L"--author", L"--description", L"--name", L"--edid", L"--item", L"--raw", L"--condition", L"--master"};
        std::vector<std::wstring> rest;
        for (size_t i = 0; i < args.size(); ++i) {
            const bool isValue = i > 0 && kTextFlags.count(args[i - 1]) && (rest.empty() || rest.back() == args[i - 1]);
            if (!isValue && args[i] == L"--no-journal") {
                jc.enabled = false;
            } else if (!isValue && args[i] == L"--journal") {
                if (i + 1 >= args.size()) {
                    fprintf(stderr, "--journal needs a folder\n");
                    return 2;
                }
                std::wstring f = args[++i];
                while (f.size() > 1 && (f.back() == L'\\' || f.back() == L'/')) f.pop_back();
                jc.folder = f;
            } else if (!isValue && args[i] == L"--journal-records") {
                if (i + 1 >= args.size() || args[i + 1].empty() || args[i + 1].find_first_not_of(L"0123456789") != std::wstring::npos) {
                    fprintf(stderr, "--journal-records needs a number of records\n");
                    return 2;
                }
                jc.recordLevelAbove = static_cast<size_t>(skqe::platform::WToI64(args[++i].c_str()));
            } else {
                rest.push_back(args[i]);
            }
        }
        args = rest;
        // Never into a game Data folder, as for every other file it writes.
        if (jc.enabled && !jc.folder.empty() && skqe::edit::InGameFolder(jc.folder)) {
            fprintf(stderr, "--journal: %s\n", skqe::edit::kGameFolderRefusal);
            return 2;
        }
        if (jc.enabled && jc.folder.empty() && cmd != L"log") {
            const std::wstring f = skqe::edit::JournalFolder();
            if (!f.empty() && skqe::edit::InGameFolder(f)) {
                fprintf(stderr, "SKQE_W_JOURNAL: %s\n", skqe::edit::kGameFolderRefusal);
                return 2;
            }
        }
    }
    if (!NormalisePathArgs(&args)) return 2;
    g_args = args;
    // A saved plugin never goes over a file the run reads, --overwrite or not.
    for (size_t i = 0; i + 1 < args.size(); ++i) {
        if (args[i] != L"--out") continue;
        for (size_t k = 0; k + 1 < args.size(); ++k) {
            const std::wstring& flag = args[k];
            if ((flag == L"--load-order" || flag == L"--ops" || flag == L"--db" || flag == L"--patterns" || flag == L"--list" || flag == L"--plugins") &&
                skqe::SameFilePath(args[i + 1], args[k + 1])) {
                fprintf(stderr, "%ls --out %ls: refused: it is the file given as %ls; nothing was written\n", PW(cmd), PW(args[i + 1]), PW(flag));
                return 2;
            }
        }
    }
    if (cmd == L"roundtrip") return CmdRoundTrip(args);
    if (cmd == L"selfcheck") return CmdSelfCheck(args);
    if (cmd == L"mastercheck") return CmdMasterCheck(args);
    if (cmd == L"rebuild") return CmdRebuild(args);
    if (cmd == L"apply") return CmdApply(args);
    if (cmd == L"show") return CmdShow(args);
    if (cmd == L"describe") return CmdDescribe(args);
    if (cmd == L"why") return CmdWhy(args);
    if (cmd == L"edit") return skqeedit::CmdEdit(args);
    if (cmd == L"tree") return CmdTree(args);
    if (cmd == L"list-dependents") return CmdListDependents(args);
    if (cmd == L"eslify") return CmdEslify(args);
    if (cmd == L"esmify") return CmdEsmify(args);
    if (cmd == L"check") return CmdCheck(args);
    if (cmd == L"check-assets") return CmdCheckAssets(args);
    if (cmd == L"navmesh-report") return CmdNavReport(args);
    if (cmd == L"navmesh-world") return CmdNavWorld(args);
    if (cmd == L"profile") return CmdProfile(args);
    if (cmd == L"patch-decisions") return CmdPatchDecisions(args);
    if (cmd == L"bashed-patch") return CmdBashedPatch(args);
    if (cmd == L"rules") return CmdRules(args);
    if (cmd == L"log") {
        std::string out, err;
        const int rc = skqe::edit::JournalLogCommand(args, &out, &err);
        fwrite(out.data(), 1, out.size(), stdout);
        fputs(err.c_str(), stderr);
        return rc;
    }
    if (cmd == L"new-plugin") return CmdNewPlugin(args);
    if (cmd == L"generate-seq") return CmdGenerateSeq(args);
    if (cmd == L"placement-proof") return CmdPlacementProof(args);
    if (cmd == L"nif") return CmdNif(args);
    if (cmd == L"strings") return CmdStrings(args);
    if (cmd == L"ops") {
        puts(OpHelp());
        return 0;
    }
    // Every op the editor knows (its own list) takes the flag form; the editor refuses a name it does not know.
    for (const std::string& op : skqe::edit::EditOpNames()) {
        if (cmd == Widen(op)) return CmdOneOp(cmd, args);
    }
    fprintf(stderr, "unknown command: %ls (try: skqe-w help)\n", PW(cmd));
    return 2;
}

#ifdef _WIN32
int wmain(int argc, wchar_t** argv) { return SkqeWMain(argc, argv); }
#else
// Linux: the arguments are UTF-8; the commands take them wide, as on Windows.
int main(int argc, char** argv) {
    std::vector<std::wstring> args = skqe::platform::Arguments(argc, argv);
    std::vector<wchar_t*> wargv;
    for (auto& a : args) wargv.push_back(a.data());
    wargv.push_back(nullptr);
    return SkqeWMain(argc, wargv.data());
}
#endif
