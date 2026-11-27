// skqe dbq / skqe db use: the command line and the interactive console over
// skqe::dbq::Engine (src/dbq.h).
#include <windows.h>
#include <fcntl.h>
#include <io.h>

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <regex>
#include <string>
#include <thread>
#include <vector>

#include "asset_build.h"
#include "console.h"
#include "db_build.h"
#include "dbq.h"
#include "pattern_value.h"
#include "staging_find.h"

namespace {

using skqe::dbq::Answer;
using skqe::dbq::CliState;
using skqe::dbq::Engine;
using skqe::dbq::Interpretation;

// The look shared with skqeedit's edit menu: src/console.h.
namespace con = skqe::console;
using con::Box;
using con::Cols;
using con::Fit;
using con::Grouped;
using con::InputBox;
using con::Lines;
using con::Out;
using con::Pad;
using con::Rep;
using con::U8;
using con::W;
con::Style& g = con::style();
#define RESET con::Reset()
#define BOLD con::Bold()
#define DIM con::Dim()
#define ACCENT con::Accent()
#define BLUE con::Blue()
#define GREEN con::Green()
#define RED con::Red()
#define GREY con::Grey()
void SetupConsole() { con::Setup(); }
std::string ReadLineConsole(bool* eof) { return con::ReadLine(eof); }

std::string Lower(std::string s) {
    for (char& c : s) c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
    return s;
}
std::string Join(const std::vector<std::string>& v, const char* sep) {
    std::string out;
    for (size_t i = 0; i < v.size(); ++i) out += (i ? sep : "") + v[i];
    return out;
}
std::wstring PathName(const std::wstring& p) {
    const size_t slash = p.find_last_of(L"\\/");
    return slash == std::wstring::npos ? p : p.substr(slash + 1);
}
std::wstring FullPath(const std::wstring& p) {
    wchar_t buf[MAX_PATH * 4];
    DWORD n = GetFullPathNameW(p.c_str(), static_cast<DWORD>(std::size(buf)), buf, nullptr);
    return n ? std::wstring(buf, n) : p;
}

// ---------------------------------------------------------------- output

std::string Bytes(const std::string& v) {
    char* end = nullptr;
    double d = strtod(v.c_str(), &end);
    if (v.empty() || *end) return v;
    const char* units[] = {"B", "KB", "MB", "GB", "TB"};
    int u = 0;
    while (d >= 1024 && u < 4) d /= 1024, ++u;
    char b[32];
    snprintf(b, sizeof b, u ? "%.1f %s" : "%.0f %s", d, units[u]);
    return b;
}
bool IsSizeColumn(const std::string& c) {
    std::string l = c;
    for (auto& ch : l) ch = static_cast<char>(tolower(static_cast<unsigned char>(ch)));
    return (l.find("size") != std::string::npos && l.find("(px)") == std::string::npos && l != "array size") || l == "unpacked size";
}
std::string Cell(const std::string& col, const std::string& v, bool numeric) {
    if (IsSizeColumn(col)) return Bytes(v);
    if (numeric && !v.empty() && v.find_first_not_of("-0123456789") == std::string::npos && v.size() > 4 &&
        col.find("order") == std::string::npos && col.find("rank") == std::string::npos && col.find("id") == std::string::npos)
        return Grouped(_atoi64(v.c_str()));
    return v;
}

// A table with box lines, fitted to the console width; cells formatted for dbq
// (sizes in KB / MB, large numbers grouped).
void PrintTable(const skqe::dbq::Table& t, int indent = 2) {
    con::Grid grid;
    grid.columns = t.columns;
    grid.right = t.numeric;
    for (const auto& r : t.rows) {
        std::vector<std::string> row;
        for (size_t c = 0; c < t.columns.size(); ++c)
            row.push_back(Cell(t.columns[c], c < r.size() ? r[c] : "", c < t.numeric.size() && t.numeric[c]));
        grid.rows.push_back(row);
    }
    con::PrintGrid(grid, indent);
}

// Property / value pane; values with line breaks take several lines.
void PrintPane(const skqe::dbq::Table& t, const std::string& title) {
    std::vector<std::pair<std::string, std::string>> rows;
    for (const auto& r : t.rows) {
        std::string v = r.size() > 1 ? r[1] : "", shown;
        size_t s = 0;
        while (true) {
            size_t e = v.find('\n', s);
            shown += (s ? "\n" : "") + Cell(r[0], v.substr(s, e == std::string::npos ? std::string::npos : e - s), false);
            if (e == std::string::npos) break;
            s = e + 1;
        }
        rows.push_back({r.empty() ? "" : r[0], shown});
    }
    con::PrintPane(rows, title);
}

void PrintAnswer(const Answer& a, bool showSql) {
    std::string bullet = g.unicode ? "\xE2\x97\x8F " : "* ";
    if (!a.interpreted.empty())
        Out(std::string(ACCENT) + bullet + RESET + BOLD + a.interpreted + RESET + (a.interp.refined ? std::string(DIM) + "  (refining the last question)" + RESET : "") + "\n");
    if (!a.resolved.empty()) Out(std::string("  ") + DIM + a.resolved + RESET + "\n");
    switch (a.kind) {
        case Answer::Kind::Rows: {
            if (a.total == 0) {
                Out(std::string("  ") + GREEN + "Nothing found." + RESET + "\n");
                break;
            }
            int64_t last = a.offset + static_cast<int64_t>(a.table.rows.size());
            Out("  " + Grouped(a.total) + " " + (a.unit.empty() ? "rows" : a.unit) + (a.total > static_cast<int64_t>(a.table.rows.size()) ? ", showing " + Grouped(a.offset + 1) + "-" + Grouped(last) : "") + "\n");
            PrintTable(a.table);
            break;
        }
        case Answer::Kind::Detail:
            PrintPane(a.table, "Details");
            for (const auto& [title, t] : a.sections)
                if (!t.rows.empty()) PrintPane(t, title);
            break;
        case Answer::Kind::Info:
            Out(std::string("  ") + BOLD + a.message + RESET + "\n");
            break;
        case Answer::Kind::Ask:
            Out(std::string("  ") + ACCENT + a.message + RESET + "\n");
            for (size_t i = 0; i < a.choices.size(); ++i)
                Out(std::string("   ") + BOLD + std::to_string(i + 1) + RESET + "  " + a.choices[i] + "\n");
            break;
        case Answer::Kind::Unknown:
            Out(std::string("  ") + RED + a.message + RESET + "\n");
            if (!a.choices.empty()) {
                Out(std::string("  ") + DIM + "Closest:" + RESET + "\n");
                for (size_t i = 0; i < a.choices.size(); ++i)
                    Out(std::string("   ") + BOLD + std::to_string(i + 1) + RESET + "  " + a.choices[i] + "\n");
            }
            break;
        case Answer::Kind::Error:
            Out(std::string("  ") + RED + a.message + RESET + "\n");
            break;
    }
    if ((a.kind == Answer::Kind::Rows || a.kind == Answer::Kind::Detail || a.kind == Answer::Kind::Info) && !a.choices.empty()) {
        Out(std::string("  ") + DIM + "Other matches (type the number):" + RESET + "\n");
        for (size_t i = 0; i < a.choices.size() && i < 12; ++i)
            Out(std::string("   ") + DIM + std::to_string(i + 1) + "  " + a.choices[i] + RESET + "\n");
    }
    if (!a.note.empty()) Out(std::string("  ") + DIM + a.note + RESET + "\n");
    if (showSql && !a.sql.empty()) Out(std::string("  ") + DIM + "SQL: " + a.sql + RESET + "\n");
}

std::string CsvField(const std::string& s) {
    if (s.find_first_of(",\"\n\r") == std::string::npos) return s;
    std::string o = "\"";
    for (char c : s) o += c == '"' ? "\"\"" : std::string(1, c);
    return o + "\"";
}
std::string CsvText(const Answer& a) {
    const skqe::dbq::Table t = skqe::dbq::SplitRecordColumns(a.table);  // record cells: <col>_formid, <col>_edid, <col>_name
    std::string out;
    for (size_t c = 0; c < t.columns.size(); ++c) out += (c ? "," : "") + CsvField(t.columns[c]);
    out += "\n";
    for (const auto& r : t.rows) {
        for (size_t c = 0; c < r.size(); ++c) out += (c ? "," : "") + CsvField(r[c]);
        out += "\n";
    }
    return out;
}
void PrintCsv(const Answer& a) { Out(CsvText(a)); }
void PrintJson(const Answer& a) {
    using skqe::Value;
    Value m = Value::Map();
    m.Set("interpreted", Value::Str(a.interpreted));
    m.Set("interpretation", Value::Str(skqe::dbq::InterpToJson(a.interp)));
    m.Set("result", Value::Str(a.kind == Answer::Kind::Rows ? "rows" : a.kind == Answer::Kind::Detail ? "detail" : a.kind == Answer::Kind::Ask ? "ask" : a.kind == Answer::Kind::Info ? "info" : a.kind == Answer::Kind::Unknown ? "unknown" : "error"));
    if (!a.message.empty()) m.Set("message", Value::Str(a.message));
    if (!a.resolved.empty()) m.Set("resolved", Value::Str(a.resolved));
    if (a.countValue >= 0) m.Set("count", Value::Int(a.countValue));
    m.Set("total", Value::Int(a.total));
    m.Set("offset", Value::Int(a.offset));
    Value cols = Value::List();
    for (const auto& c : a.table.columns) cols.Items().push_back(Value::Str(c));
    m.Set("columns", cols);
    Value rows = Value::List();
    for (const auto& r : a.table.rows) {
        Value row = Value::List();
        for (const auto& c : r) row.Items().push_back(Value::Str(c));
        rows.Items().push_back(row);
    }
    m.Set("rows", rows);
    if (!a.choices.empty()) {
        Value ch = Value::List();
        for (const auto& c : a.choices) ch.Items().push_back(Value::Str(c));
        m.Set("choices", ch);
    }
    for (const auto& [title, t] : a.sections) {
        Value sec = Value::List();
        for (const auto& r : t.rows) {
            Value row = Value::List();
            for (const auto& c : r) row.Items().push_back(Value::Str(c));
            sec.Items().push_back(row);
        }
        m.Set(title, sec);
    }
    std::string s;
    skqe::WriteJson(m, &s);
    Out(s + "\n");
}

std::string ConsoleKey() {
    char b[32];
    snprintf(b, sizeof b, "%p", static_cast<void*>(GetConsoleWindow()));
    return b;
}
int64_t NowSec() { return static_cast<int64_t>(time(nullptr)); }

bool OpenEngine(Engine& e, const std::vector<std::wstring>& dbs) {
    std::string err;
    if (!e.LoadFamilies(&err)) {
        fprintf(stderr, "%s\n", err.c_str());
        return false;
    }
    if (dbs.empty()) {
        fprintf(stderr, "No database set. Run: skqe db use <plugins.db> [<assets.db>]   (or pass --db <file.db>)\n");
        return false;
    }
    if (!e.Open(dbs, &err)) {
        fprintf(stderr, "%s\n", err.c_str());
        return false;
    }
    return true;
}

std::string DbLine(const skqe::dbq::DbInfo& d, const char* label) {
    if (!d.ok) return "";
    std::string name = U8(d.path);
    size_t s = name.find_last_of("\\/");
    const std::string at = skqe::dbq::LocalTimeText(d.builtAt);  // local time, with its offset from UTC
    return std::string(label) + (s == std::string::npos ? name : name.substr(s + 1)) + "  (built " + at + ")";
}

// Every family under its group (groups in the order they first appear): its first wording, and a filled-in
// example question (its first self-test) when it has one.
void PrintFamilies(Engine& e, const std::string& filter) {
    std::vector<std::string> groups;
    std::map<std::string, std::vector<Engine::FamilyInfo>> byGroup;
    for (const auto& f : e.Families()) {
        if (!filter.empty() && f.group.find(filter) == std::string::npos && f.id.find(filter) == std::string::npos) continue;
        if (!byGroup.count(f.group)) groups.push_back(f.group);
        byGroup[f.group].push_back(f);
    }
    for (const auto& g : groups) {
        Out(std::string("\n  ") + BOLD + g + RESET + "\n");
        for (const auto& f : byGroup[g]) {
            std::string line = std::string("   ") + (f.available ? "" : DIM) + f.example;
            if (!f.sample.empty() && f.sample != f.example) {
                if (f.example.size() < 36) line += std::string(36 - f.example.size(), ' ');
                line += std::string(f.available ? DIM : "") + "  e.g. " + f.sample;
            }
            line += RESET;
            if (!f.available) line += std::string(DIM) + "  (needs the " + f.db + " db)" + RESET;
            Out(line + "\n");
        }
    }
    Out("\n");
}

// ---------------------------------------------------------------- console

const char kConsoleHelp[] = R"(  Ask in plain English, for example:
    which meshes use femalehead.dds          what does Dawnguard.esm override
    textures of femalehead.nif               who changes Lydia
    which textures are missing               details of Skyrim - Textures0.bsa
  Then narrow it: "only missing", "in bsas", "how many", "in textures\armor\", "same for malehead.dds"

  Enter        next page              /prev, /page N, /all   paging
  1, 2, 3      pick a numbered choice /list [word]           every question it knows
  /sql         show the SQL (toggle)  /csv [file], /json     the whole answer as CSV / JSON
  /good, /bad [why], /note text       mark the last answer (saved with your questions)
  Teach it words: draw a connection between "person", "actor" -> NPC_   (or: teach women = female)
    exactly: teach greatsword = type:WEAP kywd:WeapTypeGreatsword    keys: type kywd name sex race material word
    (kywd:A,B = A or B; kywd:A kywd:B = both; name:"text with spaces")
  /what word   what a word means to me, in the same key:value form
  /db [a.db] [b.db]                   show or change the databases
  /build [data|local|folder]          build a database in the background (no folder: choose), or how far it is
  /history     your recent questions  /clear   /exit
)";

// Earlier questions, oldest first, for Up / Down.
std::vector<std::wstring> LoadInputHistory() {
    std::vector<std::wstring> h;
    std::ifstream f(skqe::dbq::StateDir() + L"\\history.jsonl", std::ios::binary);
    std::string l;
    while (std::getline(f, l)) {
        skqe::Value v;
        std::string err;
        if (!skqe::ParseJson(l, &v, &err)) continue;
        const skqe::Value* q = v.Find("q");
        if (!q || !q->IsString() || q->AsString().empty()) continue;
        std::wstring w = W(q->AsString());
        if (h.empty() || h.back() != w) h.push_back(w);
    }
    if (h.size() > 1000) h.erase(h.begin(), h.end() - 1000);
    return h;
}

void Banner(Engine& e) {
    Box b = Lines();
    std::vector<std::string> lines = {std::string(ACCENT) + (g.unicode ? "\xE2\x9C\xBB " : "* ") + RESET + BOLD + "skqe dbq" + RESET + "  ask your load order in plain English",
                                      ""};
    std::string p = DbLine(e.plugins(), "plugins  "), a = DbLine(e.assets(), "assets   ");
    if (!p.empty()) lines.push_back(std::string(DIM) + p + RESET);
    if (!a.empty()) lines.push_back(std::string(DIM) + a + RESET);
    lines.push_back("");
    lines.push_back(std::string(DIM) + "/help for help, /list for every question, /exit to leave" + RESET);
    size_t w = 0;
    auto vis = [](const std::string& s) {  // width without VT codes
        size_t n = 0;
        bool esc = false;
        for (unsigned char c : s) {
            if (c == 0x1b) esc = true;
            else if (esc && c == 'm') esc = false;
            else if (!esc && (c & 0xC0) != 0x80) ++n;
        }
        return n;
    };
    for (const auto& l : lines) w = std::max(w, vis(l));
    w += 2;
    std::string out = std::string(GREY) + b.tl + Rep(b.h, w + 2) + b.tr + RESET + "\n";
    for (const auto& l : lines) out += std::string(GREY) + b.v + RESET + "  " + l + std::string(w - vis(l), ' ') + GREY + b.v + RESET + "\n";
    out += std::string(GREY) + b.bl + Rep(b.h, w + 2) + b.br + RESET + "\n\n";
    Out(out);
}

// ---------------------------------------------------------------- no database yet
//
// With no database, dbq offers to build one (skqe db build, in a background
// process at half the cores, below normal priority) or to answer each question
// from a throwaway database of the whole load order (read once per console
// session). The answers are the same; only slower.

constexpr wchar_t kPluginsDbName[] = L"skqe_plugins.db";
constexpr wchar_t kAssetsDbName[] = L"skqe_assets.db";

// Where the game's files are: the Data folder, the mod manager, the load order.
struct BuildInputs {
    std::wstring data, loadOrder, mo2, profile, staging;
    std::vector<std::pair<std::string, std::wstring>> present;  // MO2: its virtual Data's plugins
    std::string manager;                                        // vortex, mo2, manual, or "" (none found)
};

bool FindInputs(BuildInputs* in, std::string* err) {
    const skqe::StagingEnv env = skqe::CurrentStagingEnv();
    if (!skqe::ResolveDataFolder(L"", env, &in->data, err)) return false;
    skqe::StagingResult r;
    std::string ignore;
    if (skqe::FindStaging(in->data, "", env, &r, &ignore)) {
        in->manager = r.chosen.manager;
        if (r.chosen.manager == "mo2") {
            in->mo2 = r.chosen.instance;
            in->profile = W(r.chosen.profile);
        } else {
            in->staging = r.chosen.staging;
        }
    }
    if (!in->mo2.empty()) return skqe::Mo2VirtualPlugins(in->data, in->mo2, in->profile, &in->present, &in->loadOrder, err);
    wchar_t local[MAX_PATH] = {};
    GetEnvironmentVariableW(L"LOCALAPPDATA", local, MAX_PATH);
    const std::wstring txt = std::wstring(local) + L"\\Skyrim Special Edition\\plugins.txt";
    if (GetFileAttributesW(txt.c_str()) != INVALID_FILE_ATTRIBUTES) in->loadOrder = txt;
    return true;
}

std::wstring LocalDbFolder() {
    wchar_t local[MAX_PATH] = {};
    GetEnvironmentVariableW(L"LOCALAPPDATA", local, MAX_PATH);
    return std::wstring(local) + L"\\skqe\\db";
}

std::wstring Slash(std::wstring p) {
    while (!p.empty() && (p.back() == L'\\' || p.back() == L'/')) p.pop_back();
    return p + L"\\";
}

// "data" = the game's Data folder, "local" = %LOCALAPPDATA%\skqe\db, else that folder.
std::wstring DbFolderFor(const std::string& where, const BuildInputs& in) {
    if (where == "data") return Slash(in.data);
    if (where == "local") return Slash(LocalDbFolder());
    return Slash(FullPath(W(where)));
}

int HalfTheCores() { return std::max(1, static_cast<int>(std::thread::hardware_concurrency()) / 2); }

// The remembered databases after adding `fresh`: each replaces the remembered one of its kind.
std::vector<std::wstring> MergeByKind(const std::vector<std::wstring>& fresh, const std::vector<std::wstring>& old) {
    std::wstring plugins, assets;
    for (const auto* list : {&fresh, &old})
        for (const auto& path : *list) {  // one at a time: a file that is gone just drops out
            Engine o;
            std::string err;
            if (!o.LoadFamilies(&err) || !o.Open({path}, &err)) continue;
            if (plugins.empty() && o.plugins().ok) plugins = o.plugins().path;
            if (assets.empty() && o.assets().ok) assets = o.assets().path;
        }
    std::vector<std::wstring> out;
    if (!plugins.empty()) out.push_back(plugins);
    if (!assets.empty()) out.push_back(assets);
    return out;
}

bool PidIsSkqe(DWORD pid, HANDLE* out) {
    HANDLE h = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return false;
    wchar_t name[MAX_PATH * 2] = {};
    DWORD n = static_cast<DWORD>(std::size(name));
    DWORD code = 0;
    const bool ok = QueryFullProcessImageNameW(h, 0, name, &n) && GetExitCodeProcess(h, &code) && code == STILL_ACTIVE &&
                    _wcsicmp(PathName(name).c_str(), L"skqe.exe") == 0;
    if (!ok) {
        CloseHandle(h);
        return false;
    }
    *out = h;
    return true;
}

struct NoDb {
    bool active = false;  // no database open: answers come from throwaway builds
    bool slow = false;    // the user chose "speed is irrelevant"
    BuildInputs in;
    bool found = false;
    std::string findError;
    std::wstring tmpPlugins, tmpAssets;  // this session's throwaway databases
    HANDLE build = nullptr;              // the background skqe db build
    std::wstring buildLog;
    ~NoDb() {
        if (build) CloseHandle(build);
        for (const auto& t : {tmpPlugins, tmpAssets})
            if (!t.empty()) DeleteFileW(t.c_str());  // our own temp files
    }
    bool Find() {
        if (!found && findError.empty()) found = FindInputs(&in, &findError);
        return found;
    }
};

std::wstring BuildLogPath() { return skqe::dbq::StateDir() + L"\\build.log"; }

// The last line the background build printed.
std::string LastLogLine(const std::wstring& path) {
    std::ifstream f(path, std::ios::binary);
    std::string l, last;
    while (std::getline(f, l)) {
        while (!l.empty() && (l.back() == '\r' || l.back() == ' ')) l.pop_back();
        if (!l.empty()) last = l;
    }
    return last;
}

// Starts `skqe db build --in <where>` as a background process (below normal
// priority, no window, output to build.log). It remembers the databases itself
// when it finishes, so closing the console doesn't stop it.
bool StartBuild(NoDb& nd, const std::string& where, std::string* err) {
    wchar_t exe[MAX_PATH * 2] = {};
    GetModuleFileNameW(nullptr, exe, static_cast<DWORD>(std::size(exe)));
    nd.buildLog = BuildLogPath();
    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    HANDLE log = CreateFileW(nd.buildLog.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, CREATE_ALWAYS,
                             FILE_ATTRIBUTE_NORMAL, nullptr);
    if (log == INVALID_HANDLE_VALUE) {
        *err = "cannot write " + U8(nd.buildLog);
        return false;
    }
    STARTUPINFOW si{sizeof(si)};
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = log;
    si.hStdError = log;
    si.hStdInput = nullptr;
    PROCESS_INFORMATION pi{};
    std::wstring cmd = L"\"" + std::wstring(exe) + L"\" db build --in \"" + W(where) + L"\"";
    const BOOL ok = CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW | BELOW_NORMAL_PRIORITY_CLASS, nullptr,
                                   nullptr, &si, &pi);
    CloseHandle(log);
    if (!ok) {
        *err = "cannot start skqe db build";
        return false;
    }
    CloseHandle(pi.hThread);
    if (nd.build) CloseHandle(nd.build);
    nd.build = pi.hProcess;
    CliState s;
    skqe::dbq::LoadState(&s);
    s.buildPid = static_cast<int64_t>(pi.dwProcessId);
    s.noDb.clear();
    skqe::dbq::SaveState(s);
    return true;
}

// "" = no build; "running" / "done" / "failed".
std::string BuildState(NoDb& nd) {
    if (!nd.build) return "";
    if (WaitForSingleObject(nd.build, 0) == WAIT_TIMEOUT) return "running";
    DWORD code = 1;
    GetExitCodeProcess(nd.build, &code);
    CloseHandle(nd.build);
    nd.build = nullptr;
    CliState s;
    skqe::dbq::LoadState(&s);
    s.buildPid = 0;
    skqe::dbq::SaveState(s);
    return code == 0 ? "done" : "failed";
}

// A build started earlier (from another window, or before the console closed) that is still running.
void AttachBuild(NoDb& nd, const CliState& s) {
    HANDLE h = nullptr;
    if (s.buildPid && PidIsSkqe(static_cast<DWORD>(s.buildPid), &h)) {
        nd.build = h;
        nd.buildLog = BuildLogPath();
    }
}

std::string BuildProgress(NoDb& nd) {
    std::string last = LastLogLine(nd.buildLog.empty() ? BuildLogPath() : nd.buildLog);
    return last.empty() ? "starting" : last;
}

// The question that comes with no database. Returns "1", "2", "3" or "" (no answer).
std::string AskNoDbChoice(NoDb& nd, const std::function<std::string(bool*)>& read) {
    const bool found = nd.Find();
    std::string out = "\n  There is no database to work from so each query scans each plugin every time which is very slow. With a\n"
                      "  database they will be " +
                      std::string(BOLD) + "much" + RESET + " faster. Would you like to build the database in:\n";
    out += "   1. game's data folder" + (found ? std::string(DIM) + "  " + U8(Slash(nd.in.data)) + RESET : std::string()) + ",\n";
    out += "   2. the app's AppData\\Local folder " + std::string(DIM) + U8(Slash(LocalDbFolder())) + RESET + ", or\n";
    out += "   3. Speed is irrelevant. Don't build it.\n\n";
    Out(out);
    for (int tries = 0; tries < 3; ++tries) {
        bool eof = false;
        std::string c = read(&eof);
        if (eof) return "";
        while (!c.empty() && (c.back() == ' ' || c.back() == '.')) c.pop_back();
        while (!c.empty() && c.front() == ' ') c.erase(0, 1);
        if (c == "1" || c == "2" || c == "3") return c;
        Out(std::string("  ") + DIM + "1, 2 or 3." + RESET + "\n");
    }
    return "";
}

// Acts on the choice: starts the build (1, 2) or remembers "slow" (3).
void ApplyNoDbChoice(NoDb& nd, const std::string& c) {
    if (c == "3") {
        nd.slow = true;
        CliState s;
        skqe::dbq::LoadState(&s);
        s.noDb = "slow";
        skqe::dbq::SaveState(s);
        Out(std::string("  ") + DIM +
            "OK: questions are answered by reading the whole load order (once per console session; every time for a single "
            "skqe dbq command). /build makes a database any time." +
            RESET + "\n\n");
        return;
    }
    if (c != "1" && c != "2") return;
    if (!nd.Find()) {
        Out(std::string("  ") + RED + "Can't build it: " + nd.findError + RESET + "\n\n");
        return;
    }
    std::string err;
    const std::string where = c == "1" ? "data" : "local";
    if (!StartBuild(nd, where, &err)) {
        Out(std::string("  ") + RED + err + RESET + "\n\n");
        return;
    }
    Out(std::string("  ") + GREEN + "Building the database in the background" + RESET + DIM + " (" + std::to_string(HalfTheCores()) + " of " +
        std::to_string(std::thread::hardware_concurrency()) + " cores, " + U8(DbFolderFor(where, nd.in)) +
        "). Keep asking: until it's ready, answers come from reading the plugins. /build shows how far it is." + RESET + "\n\n");
}

std::wstring TempDb(const wchar_t* kind) {
    wchar_t tmp[MAX_PATH] = {};
    GetTempPathW(MAX_PATH, tmp);
    return std::wstring(tmp) + L"skqe_dbq_" + std::to_wstring(GetCurrentProcessId()) + L"_" + kind + L".db";
}

// Answers without a database: builds a throwaway one of the whole load order
// (the asset part only when a question needs it).
Answer SlowAsk(Engine& e, NoDb& nd, const std::string& q, const Interpretation* last, int64_t pageSize, bool progressToStderr = false) {
    auto progress = [&](const std::string& line) {
        if (progressToStderr) {
            fprintf(stderr, "%s\n", line.c_str());
        } else {
            Out(std::string("  ") + DIM + line + RESET + "\n");
            fflush(stdout);
        }
    };
    Answer a;
    a.kind = Answer::Kind::Error;
    if (!nd.Find()) {
        a.message = "No database, and no game found to read: " + nd.findError;
        return a;
    }
    // Always the whole load order: load order, active masters, dependents and invalid
    // references are only right when every plugin is read. Read once per console
    // session, then reused for its later questions.
    const ULONGLONG t0 = GetTickCount64();
    if (nd.tmpPlugins.empty()) {
        skqe::BuildOptions o;
        o.out = TempDb(L"plugins");
        o.data = nd.in.data;
        o.present = nd.in.present;
        o.loadOrderFile = nd.in.loadOrder;
        o.quiet = true;
        progress("No database: reading every plugin of the load order (a minute or two)...");
        std::string err;
        if (skqe::BuildDb(o, &err) != 0) {
            DeleteFileW(o.out.c_str());
            a.message = "Couldn't read the plugins: " + err;
            return a;
        }
        nd.tmpPlugins = o.out;
    }
    std::vector<std::wstring> open = {nd.tmpPlugins};
    if (!nd.tmpAssets.empty()) open.push_back(nd.tmpAssets);
    std::string err;
    if (!e.Open(open, &err)) {
        a.message = err;
        return a;
    }
    a = e.Ask(q, last, 0, pageSize);
    if ((a.kind == Answer::Kind::Error || a.kind == Answer::Kind::Unknown) && a.message.find("asset database") != std::string::npos &&
        nd.tmpAssets.empty()) {
        skqe::AssetOptions ao;
        ao.out = TempDb(L"assets");
        ao.data = nd.in.data;
        ao.staging = nd.in.staging;
        ao.mo2 = nd.in.mo2;
        ao.profile = nd.in.profile;
        ao.loadOrderFile = nd.in.mo2.empty() ? nd.in.loadOrder : L"";
        ao.quiet = true;
        progress("No database: reading every file in Data, the mod folders and the archives...");
        if (skqe::BuildAssets(ao, &err) != 0) {
            a.kind = Answer::Kind::Error;
            a.message = "Couldn't read the asset files: " + err;
            return a;
        }
        nd.tmpAssets = ao.out;
        if (!e.Open({nd.tmpPlugins, nd.tmpAssets}, &err)) {
            a.kind = Answer::Kind::Error;
            a.message = err;
            return a;
        }
        a = e.Ask(q, last, 0, pageSize);
    }
    const double s = static_cast<double>(GetTickCount64() - t0) / 1000.0;
    char took[96];
    snprintf(took, sizeof took, "Answered without a database in %.1f s. /build makes one, and then it takes milliseconds.", s);
    a.note += (a.note.empty() ? "" : "\n") + std::string(took);
    return a;
}

int RunConsole(Engine& e, std::vector<std::wstring> dbs, int64_t pageSize, NoDb& nd) {
    std::vector<std::wstring> inputHistory = LoadInputHistory();
    InputBox input(&inputHistory);
    auto reader = [&](bool* eof) { return input.Read(eof); };
    bool hasLast = false;
    // A background build that finished: open what it built.
    auto checkBuild = [&] {
        const std::string state = BuildState(nd);
        if (state == "done") {
            CliState s;
            skqe::dbq::LoadState(&s);
            std::string err;
            if (!s.dbs.empty() && e.Open(s.dbs, &err)) {
                dbs = s.dbs;
                nd.active = false;
                hasLast = false;
                Out(std::string("  ") + GREEN + "The database is ready; questions use it from now on." + RESET + "\n");
                for (const auto& l : {DbLine(e.plugins(), "plugins  "), DbLine(e.assets(), "assets   ")})
                    if (!l.empty()) Out("  " + std::string(DIM) + l + RESET + "\n");
                Out("\n");
            }
        } else if (state == "failed") {
            Out(std::string("  ") + RED + "The database build failed: " + BuildProgress(nd) + RESET + DIM + "  (/build to try again; the log is " +
                U8(BuildLogPath()) + ")" + RESET + "\n\n");
        }
    };
    Banner(e);
    if (nd.active) {
        if (BuildState(nd) == "running")
            Out(std::string("  ") + DIM + "Building the database in the background (" + BuildProgress(nd) +
                "). Until it's ready, answers come from reading the plugins." + RESET + "\n\n");
        else if (nd.slow)
            Out(std::string("  ") + DIM + "No database: questions read the whole load order (once per session). /build makes one." + RESET + "\n\n");
        else
            Out(std::string("  ") + DIM + "No database yet." + RESET + "\n\n");
    }
    Interpretation last;
    std::string lastQ;
    Answer lastA;
    int64_t offset = 0;
    bool showSql = false;
    std::vector<Interpretation> choices;
    while (true) {
        bool eof = false;
        std::string line = input.Read(&eof);
        if (eof) break;
        std::string cmd = line;
        while (!cmd.empty() && cmd.back() == ' ') cmd.pop_back();
        while (!cmd.empty() && cmd.front() == ' ') cmd.erase(0, 1);
        if (nd.build) checkBuild();
        Answer a;
        bool show = true;
        bool logIt = false;
        if (cmd.empty() || cmd == "/next" || cmd == "/more") {
            if (!hasLast) continue;
            offset += pageSize;
            if (offset >= lastA.total && lastA.kind == Answer::Kind::Rows) {
                Out(std::string("  ") + DIM + "That was the last page." + RESET + "\n\n");
                offset -= pageSize;
                continue;
            }
            a = e.Run(last, offset, pageSize);
        } else if (cmd == "/prev") {
            if (!hasLast) continue;
            offset = std::max<int64_t>(0, offset - pageSize);
            a = e.Run(last, offset, pageSize);
        } else if (cmd.rfind("/page ", 0) == 0) {
            if (!hasLast) continue;
            offset = std::max<int64_t>(0, (_atoi64(cmd.c_str() + 6) - 1) * pageSize);
            a = e.Run(last, offset, pageSize);
        } else if (cmd == "/all") {
            if (!hasLast) continue;
            offset = 0;
            a = e.Run(last, 0, 0);
        } else if (cmd == "/exit" || cmd == "/quit" || cmd == "exit" || cmd == "quit") {
            break;
        } else if (cmd == "/help" || cmd == "help" || cmd == "?") {
            Out(kConsoleHelp);
            Out("\n");
            continue;
        } else if (cmd == "/build" || cmd.rfind("/build ", 0) == 0) {
            // /build: progress, or the three choices; /build data | local | <folder>: build there now
            if (BuildState(nd) == "running") {
                Out(std::string("  ") + DIM + "Building: " + BuildProgress(nd) + RESET + "\n\n");
                continue;
            }
            std::string where = cmd.size() > 7 ? cmd.substr(7) : "";
            if (where.empty()) {
                const std::string c = AskNoDbChoice(nd, reader);
                if (c == "1" || c == "2") ApplyNoDbChoice(nd, c);
                else Out("\n");
                continue;
            }
            std::string err;
            if (!nd.Find()) Out(std::string("  ") + RED + "Can't build it: " + nd.findError + RESET + "\n\n");
            else if (!StartBuild(nd, where, &err)) Out(std::string("  ") + RED + err + RESET + "\n\n");
            else Out(std::string("  ") + GREEN + "Building in the background" + RESET + DIM + " (" + U8(DbFolderFor(where, nd.in)) + "). /build shows how far it is." + RESET + "\n\n");
            continue;
        } else if (cmd == "/what" || cmd.rfind("/what ", 0) == 0) {
            for (const auto& l : e.What(cmd.size() > 5 ? cmd.substr(5) : "")) Out("  " + l + "\n");
            Out("\n");
            continue;
        } else if (cmd.rfind("/list", 0) == 0) {
            PrintFamilies(e, cmd.size() > 6 ? cmd.substr(6) : "");
            continue;
        } else if (cmd == "/sql") {
            showSql = !showSql;
            Out(std::string("  ") + DIM + (showSql ? "SQL on" : "SQL off") + RESET + "\n\n");
            continue;
        } else if (cmd == "/clear") {
            Out("\x1b[2J\x1b[H");
            Banner(e);
            continue;
        } else if (cmd == "/good" || cmd.rfind("/bad", 0) == 0 || cmd.rfind("/note", 0) == 0) {
            std::string kind = cmd.substr(1, cmd.find(' ') == std::string::npos ? std::string::npos : cmd.find(' ') - 1);
            std::string why = cmd.find(' ') == std::string::npos ? "" : cmd.substr(cmd.find(' ') + 1);
            skqe::dbq::LogFeedback(kind, "q: " + lastQ + " | interpreted: " + lastA.interpreted + (why.empty() ? "" : " | " + why));
            Out(std::string("  ") + GREEN + "Saved." + RESET + DIM + " (it goes with your questions in " + U8(skqe::dbq::StateDir()) + "\\history.jsonl)" + RESET + "\n\n");
            continue;
        } else if (cmd == "/history") {
            std::ifstream f(skqe::dbq::StateDir() + L"\\history.jsonl", std::ios::binary);
            std::vector<std::string> qs;
            std::string l;
            while (std::getline(f, l)) {
                skqe::Value v;
                std::string err;
                if (skqe::ParseJson(l, &v, &err))
                    if (const skqe::Value* q = v.Find("q")) qs.push_back(q->AsString());
            }
            for (size_t i = qs.size() > 20 ? qs.size() - 20 : 0; i < qs.size(); ++i) Out("  " + std::string(DIM) + qs[i] + RESET + "\n");
            Out("\n");
            continue;
        } else if (cmd.rfind("/db", 0) == 0) {
            if (cmd.size() > 4) {
                std::vector<std::wstring> newDbs;
                std::string rest = cmd.substr(4);
                std::string cur;
                bool q = false;
                for (char c : rest) {
                    if (c == '"') q = !q;
                    else if (c == ' ' && !q) {
                        if (!cur.empty()) newDbs.push_back(FullPath(W(cur))), cur.clear();
                    } else cur += c;
                }
                if (!cur.empty()) newDbs.push_back(FullPath(W(cur)));
                std::string err;
                if (!e.Open(newDbs, &err)) {
                    Out(std::string("  ") + RED + err + RESET + "\n\n");
                    e.Open(dbs, &err);
                    continue;
                }
                dbs = newDbs;
                CliState s;
                skqe::dbq::LoadState(&s);
                s.dbs = dbs;
                s.hasLast = false;
                skqe::dbq::SaveState(s);
                hasLast = false;
                nd.active = false;
            }
            std::string p = DbLine(e.plugins(), "plugins  "), a2 = DbLine(e.assets(), "assets   ");
            if (!p.empty()) Out("  " + p + "\n");
            if (!a2.empty()) Out("  " + a2 + "\n");
            Out("\n");
            continue;
        } else if (cmd == "/csv" || cmd.rfind("/csv ", 0) == 0 || cmd == "/json") {
            if (!hasLast) continue;
            Answer all = e.Run(last, 0, 0);
            if (cmd.size() > 5) {
                FILE* f = nullptr;
                if (_wfopen_s(&f, W(cmd.substr(5)).c_str(), L"wb") == 0 && f) {
                    const std::string csv = CsvText(all);
                    fwrite(csv.data(), 1, csv.size(), f);
                    fclose(f);
                    Out(std::string("  ") + GREEN + "Wrote " + Grouped(static_cast<int64_t>(all.table.rows.size())) + " rows to " + cmd.substr(5) + RESET + "\n\n");
                }
            } else if (cmd == "/json") {
                PrintJson(all);
            } else {
                PrintCsv(all);
            }
            continue;
        } else if (!cmd.empty() && cmd.find_first_not_of("0123456789") == std::string::npos && !choices.empty()) {
            size_t i = static_cast<size_t>(atoi(cmd.c_str()));
            if (i < 1 || i > choices.size()) {
                Out(std::string("  ") + DIM + "Pick 1 to " + std::to_string(choices.size()) + "." + RESET + "\n\n");
                continue;
            }
            offset = 0;
            a = e.Run(choices[i - 1], 0, pageSize);
            logIt = true;
        } else {
            std::string taughtMsg;
            if (e.Teach(cmd, &taughtMsg)) {
                Answer t;
                t.kind = Answer::Kind::Info;
                t.message = taughtMsg;
                skqe::dbq::LogQuestion("console", cmd, t, dbs);
                Out(std::string("  ") + GREEN + taughtMsg + RESET + "\n\n");
                continue;
            }
            offset = 0;
            if (nd.active) {
                // the first question with no database: offer to build one
                if (!nd.slow && BuildState(nd) != "running") ApplyNoDbChoice(nd, AskNoDbChoice(nd, reader));
                if (!nd.active) a = e.Ask(cmd, hasLast ? &last : nullptr, 0, pageSize);  // a build just finished
                else a = SlowAsk(e, nd, cmd, hasLast ? &last : nullptr, pageSize);
            } else {
                a = e.Ask(cmd, hasLast ? &last : nullptr, 0, pageSize);
            }
            logIt = true;
        }
        if (logIt) skqe::dbq::LogQuestion("console", cmd, a, dbs);
        if (show) {
            PrintAnswer(a, showSql);
            if (a.kind == Answer::Kind::Rows && a.offset + static_cast<int64_t>(a.table.rows.size()) < a.total)
                Out(std::string("  ") + DIM + "Enter for more" + (g.unicode ? " \xC2\xB7 " : " - ") + "/bad if this is wrong" + RESET + "\n");
            char ms[32];
            snprintf(ms, sizeof ms, "%.0f ms", a.ms);
            Out(std::string("  ") + DIM + ms + RESET + "\n\n");
        }
        if (a.kind == Answer::Kind::Ask || a.kind == Answer::Kind::Unknown) {
            choices = a.choiceInterps;
        } else if (a.kind != Answer::Kind::Error) {
            choices = a.choiceInterps;
            last = a.interp;
            hasLast = !last.family.empty();
            lastA = a;
            if (logIt) lastQ = cmd;
        }
    }
    return 0;
}

}  // namespace

extern const char kHelpDbq[];
const char kHelpDbq[] = R"HELP(skqe dbq ["question"] [options]     ask a database a question in plain English
skqe db use <file.db> [<file.db>]  remember the database(s) dbq asks (plugins and/or assets)
skqe db build [--in data|local|<folder>]   build both for this game and remember them

With no database, dbq offers to build one (in the background, half the cores)
or answers each question by reading the plugins it needs, which is slow.

  skqe dbq                       the interactive console (paging, follow-ups, /help)
  skqe dbq "which meshes use femalehead.dds"
  skqe dbq --next | --prev | --page N | --all     page through the last answer
  skqe dbq "only missing"        narrow the last question (follow-ups work here too)
  skqe dbq 2                     pick choice 2 of the last answer
  skqe dbq --list [word]         every question it knows: its first wording, and an
                                 example (e.g. ...); word: only the groups / ids with it
  skqe dbq --what <word>         what a word means to it (type, keywords, synonym, value...)

  --db <file.db>                 use this database for this question (repeat for both)
  --limit N                      rows per page (default 10)
  --json | --csv                 the whole answer, for scripts (no paging state)
  --sql                          also print the SQL that ran
  --new                          don't treat this as a follow-up
  --ascii                        plain + - | lines instead of box drawing
  --selftest                     run every family's tests against the database(s)

The answers come from tested SQL templates (dbq_families.json next to skqe.exe),
never from generated SQL. When a question or a name is ambiguous, it asks.
Every question you ask is saved in %LOCALAPPDATA%\skqe\dbq\history.jsonl so
the wording can be tuned; nothing leaves your PC.
)HELP";

int DbUseCommand(int argc, wchar_t** argv);
int DbBuildCommand(int argc, wchar_t** argv);
int DbqCommand(int argc, wchar_t** argv);

// skqe db use <file.db> [<file.db>]: remembers a plugin database (build-db) and an
// asset database (build-assets), one of each. A database replaces only the one of
// its own kind, so "db use new_assets.db" keeps the plugin database; --only keeps
// just the ones given. No database: shows them. --clear forgets both.
int DbUseCommand(int argc, wchar_t** argv) {
    CliState s;
    skqe::dbq::LoadState(&s);
    std::vector<std::wstring> dbs;
    bool clear = false, only = false;
    for (int i = 3; i < argc; ++i) {
        std::wstring a = argv[i];
        if (a == L"--clear") clear = true;
        else if (a == L"--only") only = true;
        else if (a == L"--help" || a == L"-h") {
            printf("skqe db use <file.db> [<file.db>]   remember a plugin and / or an asset database for skqe dbq\n"
                   "  A plugin database (build-db) replaces the remembered plugin database, an asset database\n"
                   "  (build-assets) the asset one; the other stays. --only: keep just the ones given.\n"
                   "skqe db use            show them        skqe db use --clear    forget them\n");
            return 0;
        }
        else dbs.push_back(FullPath(a));
    }
    if (clear) {
        s.dbs.clear();
        s.hasLast = false;
        skqe::dbq::SaveState(s);
        printf("cleared\n");
        return 0;
    }
    if (!dbs.empty() && !only) {
        Engine fresh;
        if (!OpenEngine(fresh, dbs)) return 1;  // says why a new one won't open
        dbs = MergeByKind(dbs, s.dbs);         // each replaces the remembered one of its kind
    }
    if (dbs.empty()) dbs = s.dbs;
    if (dbs.empty()) {
        printf("No database set. skqe db use <plugins.db> [<assets.db>]\n");
        return 0;
    }
    Engine e;
    if (!OpenEngine(e, dbs)) return 1;
    s.dbs = dbs;
    s.hasLast = false;
    s.choices.clear();
    skqe::dbq::SaveState(s);
    SetupConsole();
    std::string p = DbLine(e.plugins(), "plugins  "), a = DbLine(e.assets(), "assets   ");
    if (!p.empty()) printf("%s\n", p.c_str());
    if (!a.empty()) printf("%s\n", a.c_str());
    return 0;
}

// skqe db build [--in data|local|<folder>] [--threads n] [--plugins-only | --assets-only] [--no-use]:
// finds the game's Data folder, the mod manager and the load order, builds
// skqe_plugins.db and skqe_assets.db in the folder (default: %LOCALAPPDATA%\skqe\db)
// with half the cores, and remembers them for skqe dbq.
int DbBuildCommand(int argc, wchar_t** argv) {
    std::string where = "local";
    int threads = 0;
    bool plugins = true, assets = true, use = true;
    for (int i = 3; i < argc; ++i) {
        std::wstring a = argv[i];
        if (a == L"--in" && i + 1 < argc) where = U8(argv[++i]);
        else if (a == L"--threads" && i + 1 < argc) threads = _wtoi(argv[++i]);
        else if (a == L"--plugins-only") assets = false;
        else if (a == L"--assets-only") plugins = false;
        else if (a == L"--no-use") use = false;
        else if (a == L"--help" || a == L"-h") {
            printf("skqe db build [--in data|local|<folder>] [--threads n] [--plugins-only | --assets-only] [--no-use]\n"
                   "  Builds skqe_plugins.db (build-db) and skqe_assets.db (build-assets) for this game's Data folder,\n"
                   "  its mod manager (Vortex, MO2's selected profile) and load order, and remembers them for skqe dbq.\n"
                   "  --in data: in the Data folder; local (default): %%LOCALAPPDATA%%\\skqe\\db; or a folder.\n"
                   "  --threads: default half the logical cores, so the PC stays usable.\n");
            return 0;
        } else {
            fprintf(stderr, "db build: unknown option %s (skqe db build --help)\n", U8(a).c_str());
            return 2;
        }
    }
    if (threads <= 0) threads = HalfTheCores();
    BuildInputs in;
    std::string err;
    if (!FindInputs(&in, &err)) {
        fprintf(stderr, "db build: %s\n", err.c_str());
        return 1;
    }
    const std::wstring folder = DbFolderFor(where, in);
    std::error_code ec;
    std::filesystem::create_directories(folder, ec);
    fprintf(stderr, "Data:        %s\nload order:  %s\nmods:        %s\ndatabases:   %s (%d threads)\n", U8(in.data).c_str(),
            in.loadOrder.empty() ? "every plugin in Data" : U8(in.loadOrder).c_str(),
            in.manager.empty() ? "no mod manager found" : (in.manager + " " + U8(in.mo2.empty() ? in.staging : in.mo2 + L", profile " + in.profile)).c_str(),
            U8(folder).c_str(), threads);
    std::vector<std::wstring> built;
    if (plugins) {
        skqe::BuildOptions o;
        o.out = folder + kPluginsDbName;
        o.data = in.data;
        o.present = in.present;
        o.loadOrderFile = in.loadOrder;
        if (!in.mo2.empty()) {
            o.dataSource = "MO2 " + U8(in.mo2) + ", profile " + U8(in.profile);
            o.mo2Instance = in.mo2;
            o.mo2Profile = in.profile;
        }
        o.threads = threads;
        if (skqe::BuildDb(o, &err) != 0) {
            fprintf(stderr, "db build: %s\n", err.c_str());
            return 1;
        }
        built.push_back(o.out);
    }
    if (assets) {
        skqe::AssetOptions a;
        a.out = folder + kAssetsDbName;
        a.data = in.data;
        a.staging = in.staging;
        a.mo2 = in.mo2;
        a.profile = in.profile;
        a.loadOrderFile = in.mo2.empty() ? in.loadOrder : L"";
        a.threads = threads;
        if (skqe::BuildAssets(a, &err) != 0) {
            fprintf(stderr, "db build: %s\n", err.c_str());
            return 1;
        }
        built.push_back(a.out);
    }
    if (use) {
        CliState s;
        skqe::dbq::LoadState(&s);
        s.dbs = MergeByKind(built, s.dbs);
        s.hasLast = false;
        s.choices.clear();
        s.noDb.clear();
        if (s.buildPid == static_cast<int64_t>(GetCurrentProcessId())) s.buildPid = 0;
        skqe::dbq::SaveState(s);
    }
    for (const auto& b : built) fprintf(stderr, "built: %s\n", U8(b).c_str());
    return 0;
}

int DbqCommand(int argc, wchar_t** argv) {
    std::vector<std::wstring> dbs;
    std::string question, listFilter;
    bool next = false, prev = false, all = false, json = false, csv = false, sql = false, fresh = false, list = false, selftest = false,
         explain = false, what = false;
    int64_t page = -1, limit = 10;
    for (int i = 2; i < argc; ++i) {
        std::wstring a = argv[i];
        if (a == L"--db" && i + 1 < argc) dbs.push_back(FullPath(argv[++i]));
        else if (a == L"--next") next = true;
        else if (a == L"--prev") prev = true;
        else if (a == L"--page" && i + 1 < argc) page = _wtoi64(argv[++i]);
        else if (a == L"--all") all = true;
        else if (a == L"--json") json = true;
        else if (a == L"--csv") csv = true;
        else if (a == L"--sql") sql = true;
        else if (a == L"--new") fresh = true;
        else if (a == L"--ascii") g.unicode = false;
        else if (a == L"--limit" && i + 1 < argc) limit = std::max<int64_t>(1, _wtoi64(argv[++i]));
        else if (a == L"--list") {
            list = true;
            if (i + 1 < argc && argv[i + 1][0] != L'-') listFilter = U8(argv[++i]);
        } else if (a == L"--selftest") selftest = true;
        else if (a == L"--explain") explain = true;
        else if (a == L"--what") what = true;
        else question += (question.empty() ? "" : " ") + U8(a);
    }
    CliState st;
    skqe::dbq::LoadState(&st);
    bool stateless = !dbs.empty() || json || csv;
    if (dbs.empty()) dbs = st.dbs;
    SetupConsole();
    NoDb nd;   // before the engine: destroyed after it, so its temp databases are closed when it deletes them
    Engine e;
    if (dbs.empty()) {  // no database: offer one, or answer from the plugins (slow)
        std::string err;
        if (!e.LoadFamilies(&err)) {
            fprintf(stderr, "%s\n", err.c_str());
            return 2;
        }
        nd.active = true;
        nd.slow = st.noDb == "slow";
    } else if (!OpenEngine(e, dbs)) {
        return 2;
    }
    AttachBuild(nd, st);
    if (list) {
        PrintFamilies(e, listFilter);
        return 0;
    }
    if (selftest && nd.active) {
        fprintf(stderr, "--selftest needs a database: skqe db build, or skqe db use <file.db>\n");
        return 2;
    }
    if (selftest) {
        int fails = 0, run = 0;
        for (const auto& l : e.SelfTest(&fails, &run)) Out(l + "\n");
        Out(std::to_string(run - fails) + " of " + std::to_string(run) + " tests passed\n");
        return fails ? 1 : 0;
    }
    if (what) {
        for (const auto& l : e.What(question)) Out(l + "\n");
        return 0;
    }
    if (explain) {
        for (const auto& l : e.Explain(question)) Out(l + "\n");
        return 0;
    }
    bool interactive = question.empty() && !next && !prev && !all && page < 0;
    if (interactive) return RunConsole(e, dbs, limit, nd);
    if (nd.active) {  // one question, no database
        if (next || prev || page >= 0 || (all && question.empty())) {
            fprintf(stderr, "With no database there is no earlier answer to page through: ask again, or build one (skqe db build).\n");
            return 1;
        }
        std::string taughtMsg;
        if (e.Teach(question, &taughtMsg)) {
            printf("%s\n", taughtMsg.c_str());
            return 0;
        }
        DWORD inMode = 0;
        const bool consoleIn = GetConsoleMode(GetStdHandle(STD_INPUT_HANDLE), &inMode) != 0;
        if (!nd.slow && BuildState(nd) != "running") {
            if (consoleIn && !json && !csv)
                ApplyNoDbChoice(nd, AskNoDbChoice(nd, [](bool* eof) {
                    Out("> ");
                    fflush(stdout);
                    return con::ReadLine(eof);
                }));
            else
                fprintf(stderr, "No database: reading the plugins for this question (slow). skqe db build makes one.\n");
        }
        Answer a = SlowAsk(e, nd, question, nullptr, (json || csv || all) ? 0 : limit, json || csv);
        skqe::dbq::LogQuestion("cli", question, a, {});
        if (json) PrintJson(a);
        else if (csv) PrintCsv(a);
        else PrintAnswer(a, sql);
        return a.kind == Answer::Kind::Error ? 1 : 0;
    }

    const bool sameConsole = st.hasLast && st.console == ConsoleKey() && NowSec() - st.time < 30 * 60;
    Answer a;
    std::string logged = question;
    int64_t pageSize = (json || csv || all) ? 0 : limit;
    if (next || prev || page >= 0 || (all && question.empty())) {
        if (!sameConsole) {
            fprintf(stderr, "There is no recent question in this window to page through. Ask one first.\n");
            return 1;
        }
        int64_t off = st.offset;
        if (next) off += st.pageSize;
        if (prev) off = std::max<int64_t>(0, off - st.pageSize);
        if (page >= 1) off = (page - 1) * limit;
        if (all) off = 0;
        a = e.Run(st.last, off, pageSize);
        if (a.kind == Answer::Kind::Rows && off >= a.total && a.total > 0) {
            printf("That was the last page.\n");
            return 0;
        }
        st.offset = off;
        logged = "";
    } else if (!question.empty() && question.find_first_not_of("0123456789") == std::string::npos && sameConsole && !st.choices.empty()) {
        size_t i = static_cast<size_t>(atoi(question.c_str()));
        if (i < 1 || i > st.choices.size()) {
            fprintf(stderr, "Pick 1 to %zu.\n", st.choices.size());
            return 1;
        }
        a = e.Run(st.choices[i - 1], 0, pageSize);
        st.offset = 0;
    } else {
        std::string taughtMsg;
        if (e.Teach(question, &taughtMsg)) {
            Answer t;
            t.kind = Answer::Kind::Info;
            t.message = taughtMsg;
            skqe::dbq::LogQuestion("cli", question, t, dbs);
            printf("%s\n", taughtMsg.c_str());
            return 0;
        }
        a = e.Ask(question, (sameConsole && !fresh && !stateless) ? &st.last : nullptr, 0, pageSize);
        st.offset = 0;
    }
    if (!logged.empty()) skqe::dbq::LogQuestion("cli", logged, a, dbs);
    if (json) PrintJson(a);
    else if (csv) PrintCsv(a);
    else {
        PrintAnswer(a, sql);
        if (a.kind == Answer::Kind::Rows && a.offset + static_cast<int64_t>(a.table.rows.size()) < a.total)
            Out(std::string("  ") + DIM + "skqe dbq --next for more" + RESET + "\n");
        if (a.kind == Answer::Kind::Ask || (a.kind == Answer::Kind::Unknown && !a.choices.empty()))
            Out(std::string("  ") + DIM + "skqe dbq <number> to pick one" + RESET + "\n");
    }
    if (!stateless) {
        if (a.kind == Answer::Kind::Ask || a.kind == Answer::Kind::Unknown) {
            st.choices = a.choiceInterps;
            st.console = ConsoleKey();
            st.time = NowSec();
        } else if (a.kind != Answer::Kind::Error) {
            st.hasLast = !a.interp.family.empty();
            st.last = a.interp;
            if (!logged.empty()) st.lastQuestion = logged;
            st.pageSize = limit;
            st.console = ConsoleKey();
            st.time = NowSec();
            st.choices = a.choiceInterps;
        }
        skqe::dbq::SaveState(st);
    }
    return a.kind == Answer::Kind::Error ? 1 : 0;
}
