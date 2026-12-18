// skqe-w edit: a terminal menu over one record of a plugin.
//
// The record's values come from the field model (Editor::DescribeFields, the same LeafSpecs `describe` prints),
// numbered 1..N and grouped by subrecord. A number opens a value: an enum's options, a flag list to toggle, or a
// prompt with the valid range. Every change is a `set` op sent through Editor::Apply, as `skqe-w apply` sends it:
// the menu has no edit rules of its own, and /ops prints the ops that reproduce the session. A refusal that is a
// question (OpResult::confirm, ConfirmKinds) is asked here; the answer goes back into the op's "confirm" list.
//
// Look and feel: the shared console module (src/console.h) only. With stdin not a console (a script of inputs), each
// input is echoed after its prompt so the output reads as a transcript; with stdout not a console, plain text.
// State: edit_history.jsonl (inputs) and edit_settings.json (answers kept for questions) in the dbq state folder.
#include "edit_menu.h"
#include "side_files.h"

#include "platform/platform.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "console.h"
#include "dbq.h"
#include "edit/check.h"
#include "edit/document.h"
#include "edit/journal.h"
#include "edit/ops.h"
#include "edit/pw.h"
#include "pattern_engine.h"
#include "pattern_value.h"

namespace skqeedit {
namespace {

namespace con = skqe::console;
namespace fs = std::filesystem;
using skqe::Value;
using namespace skqe::edit;

const size_t kPage = 40;  // rows a page (the console module gives no console height)

std::string N(const std::wstring& w) { return con::U8(w); }
std::wstring Wd(const std::string& s) { return con::W(s); }

std::string Lower(std::string s) {
    for (auto& c : s) c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string Json(const Value& v) {
    std::string s;
    skqe::WriteJson(v, &s);
    return s;
}

std::string Str(const Value& v, const char* key) {
    const Value* x = v.Find(key);
    return x && x->IsString() ? x->AsString() : std::string();
}

bool AllDigits(const std::string& s) { return !s.empty() && s.find_first_not_of("0123456789") == std::string::npos; }

std::wstring ExeFolder() {
    return fs::path(skqe::platform::ExePath()).parent_path().wstring();
}

bool ReadText(const fs::path& p, std::string* out) {
    std::ifstream f(p, std::ios::binary);
    if (!f) return false;
    out->assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    return true;
}

// Whether input comes from a person: a console, or a mintty / msys terminal (Git Bash without winpty: a named pipe
// called \msys-...-ptyN-from-master). Anything else is a script. Not in the console module (noted for it).
bool InputIsPerson() { return skqe::platform::StdinIsPerson(); }

// ---------------------------------------------------------------- the record's values

struct Leaf {
    std::string field;  // "ACBS.flags", "KWDA[2]", "CTDA[0].run_on"
    std::string group;  // the subrecord it belongs to: "ACBS", "KWDA", "CTDA[0]"
    std::string name;   // within it: "flags", "[2]", "run_on", "" (the whole subrecord)
    std::string kind;
    Value spec;  // describe's LeafSpec JSON (full)
    bool editable = true;
};

std::vector<Leaf> LeavesOf(const Value& described) {
    std::vector<Leaf> out;
    const Value* leaves = described.Find("leaves");
    if (!leaves) return out;
    for (const Value& l : leaves->Items()) {
        Leaf x;
        x.field = Str(l, "field");
        x.kind = Str(l, "kind");
        x.spec = l;
        const Value* ed = l.Find("editable");
        x.editable = !(ed && ed->kind() == Value::Kind::Bool && !ed->AsBool());
        size_t dot = x.field.find('.');
        if (dot != std::string::npos) {
            x.group = x.field.substr(0, dot);
            x.name = x.field.substr(dot + 1);
        } else {
            x.group = x.field.substr(0, std::min<size_t>(4, x.field.size()));
            x.name = x.field.substr(x.group.size());
        }
        out.push_back(std::move(x));
    }
    return out;
}

// The menu's numbering of the values: plain 1..N in describe's order. What the user types to pick a value maps through
// this alone, so another numbering (a collapsible tree, proposed) can replace it without touching the rest.
struct Numbering {
    std::vector<std::string> labels;  // per leaf
    // The leaf a typed number names, or -1.
    int Find(const std::string& typed) const {
        for (size_t i = 0; i < labels.size(); ++i)
            if (labels[i] == typed) return static_cast<int>(i);
        return -1;
    }
};
Numbering NumberLeaves(const std::vector<Leaf>& leaves) {
    Numbering n;
    for (size_t i = 0; i < leaves.size(); ++i) n.labels.push_back(std::to_string(i + 1));
    return n;
}

std::string FloatText(double v) {
    char b[64];
    snprintf(b, sizeof b, "%.6f", v);
    return b;
}

// A value as the table shows it.
std::string NowText(const Leaf& l) {
    const Value* v = l.spec.Find("value");
    if (!v) return "";
    if (l.kind == "flags") {
        std::string s;
        if (const Value* set = l.spec.Find("set"))
            for (const Value& n : set->Items()) s += (s.empty() ? "" : ", ") + n.AsString();
        std::string unnamed = Str(l.spec, "unnamed_set");
        if (!unnamed.empty()) s += (s.empty() ? "" : " ") + std::string("+") + unnamed;
        return s.empty() ? "(none)" : s;
    }
    if (l.kind == "enum") {
        std::string label = Str(l.spec, "label");
        return label.empty() ? Json(*v) : label + " (" + Json(*v) + ")";
    }
    if (l.kind == "int" && v->kind() == Value::Kind::Int) return con::Grouped(v->AsInt());
    if (v->IsString()) return v->AsString();
    return Json(*v);
}

std::string RangeText(const Leaf& l) {
    const Value* r = l.spec.Find("range");
    if (!r || r->Items().size() != 2) return "";
    const Value& lo = r->Items()[0];
    const Value& hi = r->Items()[1];
    if (lo.IsString()) return lo.AsString() + " - " + hi.AsString();
    if (std::fabs(hi.AsFloat()) > 1e30) return "any number";
    return FloatText(lo.AsFloat()) + " - " + FloatText(hi.AsFloat());
}

// Labels the options give to several values (describe's "ambiguous"): set takes them only as numbers.
std::set<std::string> AmbiguousOf(const Leaf& l) {
    std::set<std::string> out;
    if (const Value* a = l.spec.Find("ambiguous"))
        for (const Value& x : a->Items())
            if (x.IsString()) out.insert(x.AsString());
    return out;
}

// An option's or a flag's label in a pick list, marked when it is ambiguous.
std::string LabelCell(const std::string& label, const std::set<std::string>& ambiguous) {
    return ambiguous.count(label) ? label + " (several values: pick by number)" : label;
}

size_t CountOf(const Leaf& l, const char* key) {
    const Value* v = l.spec.Find(key);
    return v ? v->Items().size() : 0;
}

// What a value takes, for the table.
std::string TakesText(const Leaf& l) {
    if (!l.editable) return "read-only";
    if (l.kind == "enum") return "enum, " + std::to_string(CountOf(l, "options")) + " options";
    if (l.kind == "flags") return "flags, " + std::to_string(CountOf(l, "flags")) + " names";
    if (l.kind == "int" || l.kind == "float") return RangeText(l);
    if (l.kind == "formid") {
        const Value* t = l.spec.Find("targets");
        std::string s;
        if (t && t->kind() == Value::Kind::List)
            for (const Value& x : t->Items()) s += (s.empty() ? "" : ",") + x.AsString();
        return "FormID" + (s.empty() ? std::string(" (any)") : " " + s);
    }
    if (l.kind == "bool") return "true / false";
    if (l.kind == "string" || l.kind == "lstring") return "text";
    return l.kind;
}

// ---------------------------------------------------------------- state files

// A file in the dbq state folder; the folder is made when it is missing (with its parents).
std::wstring StatePath(const wchar_t* name) {
    const std::wstring dir = skqe::dbq::StateDir();
    std::error_code ec;
    fs::create_directories(dir, ec);
    return dir + skqe::platform::kSep + name;
}

std::vector<std::wstring> LoadHistory() {
    std::vector<std::wstring> h;
    std::string text;
    if (!ReadText(StatePath(L"edit_history.jsonl"), &text)) return h;
    size_t p = 0;
    while (p < text.size()) {
        size_t e = text.find('\n', p);
        if (e == std::string::npos) e = text.size();
        Value v;
        std::string err;
        if (e > p && skqe::ParseJson(std::string_view(text).substr(p, e - p), &v, &err)) {
            std::string in = Str(v, "input");
            if (!in.empty()) h.push_back(Wd(in));
        }
        p = e + 1;
    }
    if (h.size() > 500) h.erase(h.begin(), h.end() - 500);
    return h;
}

void AppendHistory(const std::wstring& plugin, const std::string& form, const std::string& input) {
    Value v = Value::Map();
    char t[32];
    std::time_t now = std::time(nullptr);
    std::tm tm{};
    skqe::platform::LocalTime(now, &tm);
    strftime(t, sizeof t, "%Y-%m-%dT%H:%M:%S", &tm);
    v.Set("time", Value::Str(t));
    v.Set("plugin", Value::Str(N(plugin)));
    v.Set("form", Value::Str(form));
    v.Set("input", Value::Str(input));
    std::ofstream f(fs::path(StatePath(L"edit_history.jsonl")), std::ios::binary | std::ios::app);
    f << Json(v) << "\n";
}

// Answers kept for questions ("don't show this again"): kind -> "yes" / "no". edit_settings.json:
// {"answers":{"cell_crossing":"yes"}}.
std::map<std::string, std::string> LoadAnswers() {
    std::map<std::string, std::string> a;
    std::string text, err;
    Value v;
    if (!ReadText(StatePath(L"edit_settings.json"), &text) || !skqe::ParseJson(text, &v, &err)) return a;
    if (const Value* m = v.Find("answers"); m && m->kind() == Value::Kind::Map)
        for (const auto& [k, x] : m->Members())
            if (x.IsString() && (x.AsString() == "yes" || x.AsString() == "no")) a[k] = x.AsString();
    return a;
}

// Writes the answers into edit_settings.json; the file's other keys are kept. False when it can't be written.
bool SaveAnswers(const std::map<std::string, std::string>& a) {
    const std::wstring path = StatePath(L"edit_settings.json");
    Value v = Value::Map();
    std::string text, err;
    Value old;
    if (ReadText(path, &text) && skqe::ParseJson(text, &old, &err) && old.kind() == Value::Kind::Map) v = old;
    Value m = Value::Map();
    for (const auto& [k, x] : a) m.Set(k, Value::Str(x));
    v.Set("answers", std::move(m));
    std::ofstream f(fs::path(path), std::ios::binary | std::ios::trunc);
    f << Json(v) << "\n";
    f.close();
    return !f.fail();
}

// ---------------------------------------------------------------- processes

// Runs a program; stdout captured into *out when given (else inherited, as is stdin: the same console).
// Its exit code, or -1 when it did not start.
int RunProcess(const std::vector<std::wstring>& args, std::string* out) {
    fflush(stdout);
    return out ? skqe::platform::RunCaptureArgs(args, out) : skqe::platform::RunProcess(args);
}

// ---------------------------------------------------------------- the menu

struct Options {
    std::wstring plugin, data, loadOrder;
    std::vector<std::wstring> dbs;
    std::string form;
    bool overwrite = false, ascii = false, noColor = false;
    bool keepGoing = false;  // a script (stdin not a console) goes on after a refusal, as a person would
    bool script = false;     // a script, whatever stdin is
    std::set<std::string> confirm;  // questions answered yes up front (--confirm)
};

struct Logged {
    Value op;
    OpResult res;
};

class Menu {
public:
    explicit Menu(Options o) : o_(std::move(o)) {}
    int Run();

private:
    Options o_;
    skqe::PatternCatalog catalog_;
    EditData data_;
    std::unique_ptr<Document> doc_;
    std::unique_ptr<Editor> editor_;
    std::string form_;  // the record shown, Owner.esm:XXXXXX
    std::string type_, edid_;
    std::vector<Leaf> leaves_;
    Numbering numbers_;
    size_t page_ = 0;  // first row shown
    std::vector<Logged> log_;
    bool exitWarned_ = false;
    size_t savedMark_ = 0;   // log_ entries at the last save (or the start)
    bool diverged_ = false;  // an undo went below savedMark_: the saved file differs whatever the log holds
    bool Dirty() const { return diverged_ || log_.size() != savedMark_; }
    std::string Unsaved() const {
        return !diverged_ && log_.size() > savedMark_ ? std::to_string(log_.size() - savedMark_) + " change(s) not saved"
                                                      : "changes since the last /save not saved";
    }
    void MarkSaved() {
        savedMark_ = log_.size();
        diverged_ = false;
    }
    std::vector<std::wstring> history_;
    std::map<std::string, std::string> answers_;
    bool echo_ = false;    // input is a script: echo it
    bool strict_ = false;  // a script stops at the first refusal or unexpected question (no --keep-going)
    std::string stop_;     // why a script stopped
    std::string pending_;  // a /command typed at a sub-prompt: run at the main prompt
    size_t line_ = 0;      // script lines read

    bool Open(std::string* error);
    std::string Forms(const std::string& text) const;
    bool Load(const std::string& form, std::string* error);
    void Header();
    void Table();
    std::string Ask(const std::string& prompt, bool* eof, bool main = false);
    // A refusal: said; in a strict script the run stops (true: stop now).
    bool Refuse(const std::string& message, bool* eof);
    bool Cancelled() const { return !pending_.empty(); }
    void Note(const std::string& s) { con::Out("  " + std::string(con::Dim()) + s + con::Reset() + "\n"); }
    void Error(const std::string& s) { con::Out("  " + std::string(con::Red()) + s + con::Reset() + "\n"); }
    void Good(const std::string& s) { con::Out("  " + std::string(con::Green()) + s + con::Reset() + "\n"); }

    // A refused op, or a refused save (with the session's unsaved ops), goes into the journal; a failure to write it is a note.
    void JournalRefusedOp(const Value& op, const OpResult& res);
    void JournalRefusedSave(const std::string& why, const fs::path& out);

    enum class Outcome { Done, Refused, Kept };
    Outcome Apply(Value op, OpResult* res, bool* eof);
    bool Question(const std::string& kind, const std::string& message, bool* yes, bool* eof);
    void Edit(size_t i, bool* eof);
    void EditEnum(const Leaf& l, bool* eof);
    void EditFlags(size_t i, bool* eof);
    void EditValue(const Leaf& l, bool* eof);
    Value SetOp(const std::string& field, Value value) const;
    void ShowChanges(const OpResult& r);
    void Warnings(const OpResult& r);

    bool Command(const std::string& line, bool* eof, bool* quit);
    void Save(const std::string& arg, bool* eof);
    bool Reopen(std::string* error);
    void Undo();
    void Diff();
    void Check();
    void Ops(const std::string& arg, bool* eof);
    void Find(const std::string& question, bool* eof);
    void Prompts(const std::string& arg);
    void Help();
    bool OpenRow(const std::string& form, const std::string& plugin, bool* eof);
};

bool Menu::Open(std::string* error) {
    std::string text, err;
    if (!ReadText(fs::path(ExeFolder()) / L"patterns.json", &text) || !catalog_.Load(text, &err)) {
        *error = "patterns.json: " + (err.empty() ? std::string("cannot read it next to skqe-w.exe") : err);
        return false;
    }
    if (!LoadEditData(ExeFolder() + L"\\", &catalog_, &data_, &err)) {
        *error = err;
        return false;
    }
    doc_ = Document::Open(o_.plugin, &err);
    if (!doc_) {
        *error = N(o_.plugin) + ": " + err;
        return false;
    }
    editor_ = std::make_unique<Editor>(doc_.get(), &data_);
    if (!o_.data.empty()) editor_->SetDataFolder(o_.data);
    if (!o_.loadOrder.empty()) {
        std::vector<std::string> names;
        if (!ReadLoadOrder(o_.loadOrder, &names, &err)) {
            *error = N(o_.loadOrder) + ": " + err;
            return false;
        }
        editor_->SetLoadOrder(names);
    }
    return true;
}

// Stored FormIDs in a value's text ("[0002816C]", as describe gives them) as Owner.esm:XXXXXX, by this plugin's
// masters (an index past them: the plugin's own); 0 is "none".
std::string Menu::Forms(const std::string& text) const {
    std::string out;
    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '[' && i + 9 < text.size() && text[i + 9] == ']' &&
            std::all_of(text.begin() + static_cast<std::ptrdiff_t>(i) + 1, text.begin() + static_cast<std::ptrdiff_t>(i) + 9,
                        [](char c) { return isxdigit(static_cast<unsigned char>(c)) != 0; })) {
            const uint32_t id = static_cast<uint32_t>(std::stoul(text.substr(i + 1, 8), nullptr, 16));
            if (id == 0) {
                out += "none";
            } else {
                const auto& m = editor_->masters();
                const size_t idx = id >> 24;
                char b[16];
                snprintf(b, sizeof b, ":%06X", id & 0xFFFFFF);
                out += (idx < m.size() ? m[idx] : doc_->name()) + b;
            }
            i += 9;
            continue;
        }
        out += text[i];
    }
    return out;
}

// The record's values, from the field model.
bool Menu::Load(const std::string& form, std::string* error) {
    Value out;
    std::string text;
    OpResult r = editor_->DescribeFields(form, "", true, &out, &text);
    if (!r.ok) {
        *error = r.code + ": " + r.message;
        return false;
    }
    form_ = Str(out, "form");
    type_ = Str(out, "type");
    edid_ = Str(out, "edid");
    leaves_ = LeavesOf(out);
    numbers_ = NumberLeaves(leaves_);
    return true;
}

void Menu::Header() {
    const char* bullet = con::style().unicode ? "\xE2\x80\xA2" : "*";
    con::Out(std::string(con::Accent()) + bullet + con::Reset() + " " + con::Bold() + type_ + (edid_.empty() ? "" : " " + edid_) + " " + form_ +
             con::Reset() + "\n");
    size_t editable = 0;
    for (const Leaf& l : leaves_) editable += l.editable;
    Note("in " + N(fs::path(o_.plugin).filename().wstring()) + " (" + N(fs::absolute(o_.plugin).wstring()) + "): " +
         std::to_string(leaves_.size()) + " values, " + std::to_string(editable) + " editable; a number edits one, /help lists commands");
}

void Menu::Table() {
    con::Grid g;
    g.columns = {"#", "sub", "value", "now", "takes"};
    g.right = {true, false, false, false, false};
    if (page_ >= leaves_.size()) page_ = 0;
    const size_t end = std::min(leaves_.size(), page_ + kPage);
    for (size_t i = page_; i < end; ++i) {
        const Leaf& l = leaves_[i];
        const bool first = i == page_ || leaves_[i - 1].group != l.group;
        g.rows.push_back({numbers_.labels[i], first ? l.group : "", l.name.empty() ? "(value)" : l.name, Forms(NowText(l)), TakesText(l)});
    }
    con::PrintGrid(g);
    if (leaves_.size() > kPage) {
        Note("values " + std::to_string(page_ + 1) + "-" + std::to_string(end) + " of " + std::to_string(leaves_.size()) +
             (end < leaves_.size() ? ": Enter for more" : ": Enter for the first page"));
    }
}

std::string Menu::Ask(const std::string& prompt, bool* eof, bool main) {
    *eof = false;
    std::string line;
    if (main && !echo_ && con::style().color) {
        con::InputBox box(&history_);
        line = box.Read(eof);
    } else {
        con::Out(std::string(con::Accent()) + prompt + con::Reset());
        fflush(stdout);
        line = con::ReadLine(eof);
        if (echo_) {
            ++line_;
            if (line_ == 1 && line.rfind("\xEF\xBB\xBF", 0) == 0) line.erase(0, 3);  // a UTF-8 BOM (Notepad)
            con::Out(*eof ? "\n" : line + "\n");
        }
    }
    while (!line.empty() && (line.back() == ' ' || line.back() == '\t')) line.pop_back();
    size_t s = line.find_first_not_of(" \t");
    line = s == std::string::npos ? "" : line.substr(s);
    if (!main && !*eof && !line.empty() && line[0] == '/') {
        // At a sub-prompt a /command leaves it and runs; "//" gives a value that starts with "/".
        if (line.rfind("//", 0) == 0) {
            line.erase(0, 1);
        } else {
            pending_ = line;
            Note("left " + prompt.substr(prompt.find_first_not_of(' ')) + "for " + line.substr(0, line.find(' ')));
            return "";
        }
    }
    if (main && !line.empty() && !*eof) {
        if (!con::style().color || echo_) {
            if (history_.empty() || history_.back() != Wd(line)) history_.push_back(Wd(line));
        }
        AppendHistory(o_.plugin, form_, line);
    }
    fflush(stdout);
    return line;
}

bool Menu::Refuse(const std::string& message, bool* eof) {
    Error(message);
    if (!strict_) return false;
    stop_ = "script line " + std::to_string(line_) + ": " + message;
    *eof = true;
    return true;
}

Value Menu::SetOp(const std::string& field, Value value) const {
    Value op = Value::Map();
    op.Set("op", Value::Str("set"));
    op.Set("form", Value::Str(form_));
    op.Set("field", Value::Str(field));
    op.Set("value", std::move(value));
    return op;
}

// An op's notes (a reference re-homed into the cell its position lies in) and warnings, each once.
void Menu::Warnings(const OpResult& r) {
    std::set<std::string> seen;
    for (const auto& n : r.notes)
        if (seen.insert(n).second) Note(Forms(n));
    for (const auto& w : r.warnings)
        if (seen.insert(w).second) Note("warning: " + Forms(w));
}

void Menu::ShowChanges(const OpResult& r) {
    for (const Change& c : r.changes) {
        if (c.what == "unchanged") Note(c.field + ": unchanged (" + Forms(c.after) + ")");
        else Good(c.field + ": " + Forms(c.before) + " -> " + Forms(c.after));
    }
    Warnings(r);
}

// Asks a question (a refusal an op passes when confirmed). *yes: the answer. False on end of input.
bool Menu::Question(const std::string& kind, const std::string& message, bool* yes, bool* eof) {
    if (o_.confirm.count(kind)) {
        *yes = true;
        Note(kind + ": yes (--confirm)");
        return true;
    }
    // A script does not use the kept answers: only its own lines (and --confirm) answer, the same on every machine.
    auto kept = strict_ ? answers_.end() : answers_.find(kind);
    if (kept != answers_.end()) {
        *yes = kept->second == "yes";
        Note(kind + ": " + kept->second + " (your saved answer; /prompts to change it)");
        return true;
    }
    std::string text = message;
    size_t cut = text.rfind(" (confirm " + kind);
    if (cut != std::string::npos) text.erase(cut);
    con::Out("  " + std::string(con::Accent()) + "? " + kind + con::Reset() + ": " + text + "\n");
    con::Out("     1  Yes\n     2  Yes and don't show this again\n     3  No\n     4  No and don't show this again\n");
    if (strict_) Note("a script answers with a line \"" + kind + " <1-4>\"");
    while (true) {
        std::string a = Ask("  answer> ", eof);
        if (*eof) return false;
        if (Cancelled()) {
            if (strict_) {
                const std::string line = pending_;
                pending_.clear();
                Refuse("the question " + kind + " was asked and the script does not answer it (it reads \"" + line + "\"; a line \"" + kind +
                           " <1-4>\" answers)",
                       eof);
                return false;
            }
            *yes = false;
            return true;
        }
        if (strict_) {
            // A script answers this question by name, so a line meant for something else never answers it.
            if (a.rfind(kind + " ", 0) != 0) {
                Refuse("the question " + kind + " was asked and the script does not answer it (a line \"" + kind + " <1-4>\" does)", eof);
                return false;
            }
            a = a.substr(kind.size() + 1);
            a.erase(0, a.find_first_not_of(' '));
        }
        if (a == "1" || a == "2") *yes = true;
        else if (a == "3" || a == "4" || a.empty()) *yes = false;
        else {
            if (Refuse("answer 1 to 4", eof)) return false;
            continue;
        }
        if (a == "2" || a == "4") {
            answers_[kind] = *yes ? "yes" : "no";
            if (SaveAnswers(answers_)) Note("kept: " + kind + " is answered " + answers_[kind] + " from now on (/prompts to change it)");
            else Error("could not write " + N(StatePath(L"edit_settings.json")) + ": the answer holds for this session only");
        }
        return true;
    }
}

// Sends an op through the editor. A question in the refusal is asked; a yes sends the op again with the kind
// confirmed. Done: applied (logged); Refused: refused with *res; Kept: a question answered no.
Menu::Outcome Menu::Apply(Value op, OpResult* res, bool* eof) {
    for (int round = 0; round < 8; ++round) {
        NodePtr before = doc_->rootPtr();
        *res = editor_->Apply(op);
        if (res->ok) {
            bool changed = doc_->rootPtr() != before;
            for (const Change& c : res->changes) changed = changed || c.what != "unchanged";
            if (changed) {
                log_.push_back({op, *res});
                exitWarned_ = false;
            }
            return Outcome::Done;
        }
        if (res->confirm.empty()) {
            JournalRefusedOp(op, *res);
            return Outcome::Refused;
        }
        bool yes = false;
        if (!Question(res->confirm, res->message, &yes, eof)) return Outcome::Kept;
        if (!yes) return Outcome::Kept;
        Value list = Value::List();
        if (const Value* c = op.Find("confirm"); c && c->kind() == Value::Kind::List) list = *c;
        list.Items().push_back(Value::Str(res->confirm));
        op.Set("confirm", std::move(list));
    }
    JournalRefusedOp(op, *res);
    return Outcome::Refused;
}

void Menu::JournalRefusedOp(const Value& op, const OpResult& res) {
    skqe::edit::JournalRefusal jr;
    jr.status = "refused";
    jr.code = res.code;
    jr.message = res.message;
    jr.op = op;
    jr.how = "edit menu";
    jr.input = o_.plugin;
    jr.editor = editor_.get();
    if (const std::string jw = skqe::edit::JournalRefused(jr); !jw.empty()) Note("warning: " + jw);
}

void Menu::JournalRefusedSave(const std::string& why, const fs::path& out) {
    skqe::edit::JournalRefusal jr;
    jr.status = "save_refused";
    jr.code = "save_refused";
    jr.message = why;
    for (const Logged& l : log_) jr.notSaved.push_back(l.op);
    jr.how = "edit menu";
    jr.input = o_.plugin;
    jr.intendedOutput = out.wstring();
    jr.editor = editor_.get();
    if (const std::string jw = skqe::edit::JournalRefused(jr); !jw.empty()) Note("warning: " + jw);
}

void Menu::Edit(size_t i, bool* eof) {
    const Leaf l = leaves_[i];
    con::Out("  " + std::string(con::Accent()) + l.field + con::Reset() + "  " + Forms(NowText(l)) + "\n");
    if (!l.editable) {
        Error("read-only: " + Str(l.spec, "why"));
        return;
    }
    if (l.kind == "enum" && CountOf(l, "options")) EditEnum(l, eof);
    else if (l.kind == "flags" && CountOf(l, "flags")) EditFlags(i, eof);
    else EditValue(l, eof);
    std::string err;
    if (!Load(form_, &err)) Error(err);
}

void Menu::EditEnum(const Leaf& l, bool* eof) {
    const Value& opts = *l.spec.Find("options");
    const Value* cur = l.spec.Find("value");
    const std::set<std::string> ambiguous = AmbiguousOf(l);
    size_t first = 0;
    while (true) {
        con::Grid g;
        g.columns = {"#", "", "option", "value"};
        g.right = {true, false, false, true};
        const size_t end = std::min(opts.Items().size(), first + kPage);
        for (size_t k = first; k < end; ++k) {
            const Value& o = opts.Items()[k];
            const bool now = cur && cur->kind() == Value::Kind::Int && o.Items()[0].AsInt() == cur->AsInt();
            g.rows.push_back({std::to_string(k + 1), now ? "*" : "", LabelCell(o.Items()[1].AsString(), ambiguous), std::to_string(o.Items()[0].AsInt())});
        }
        con::PrintGrid(g, 4);
        if (opts.Items().size() > kPage)
            Note("options " + std::to_string(first + 1) + "-" + std::to_string(end) + " of " + std::to_string(opts.Items().size()) +
                 (end < opts.Items().size() ? ": Enter for more" : ": Enter to leave it"));
        Note("a number picks an option (a label or a value works too); Enter " +
             std::string(end < opts.Items().size() ? "shows more" : "leaves it as it is"));
        while (true) {
            std::string a = Ask("  pick> ", eof);
            if (*eof || Cancelled()) return;
            if (a.empty()) {
                if (end < opts.Items().size()) {
                    first = end;
                    break;
                }
                Note("kept");
                return;
            }
            Value v = Value::Str(a);
            if (AllDigits(a)) {
                size_t k = static_cast<size_t>(std::stoull(a.size() > 9 ? "0" : a));
                if (k < 1 || k > opts.Items().size()) {
                    if (Refuse(a + ": pick 1 to " + std::to_string(opts.Items().size()), eof)) return;
                    continue;
                }
                v = Value::Int(opts.Items()[k - 1].Items()[0].AsInt());
            }
            OpResult r;
            Outcome out = Apply(SetOp(l.field, v), &r, eof);
            if (out == Outcome::Done) {
                ShowChanges(r);
                return;
            }
            if (*eof || Cancelled()) return;
            if (out == Outcome::Kept && strict_) return;
            if (out == Outcome::Refused && Refuse(r.code + ": " + r.message, eof)) return;
        }
    }
}

void Menu::EditFlags(size_t i, bool* eof) {
    auto show = [&](const Leaf& l) {
        con::Grid g;
        g.columns = {"#", "set", "flag", "bit"};
        g.right = {true, false, false, true};
        std::set<std::string> on;
        if (const Value* s = l.spec.Find("set"))
            for (const Value& n : s->Items()) on.insert(n.AsString());
        const Value& flags = *l.spec.Find("flags");
        const std::set<std::string> ambiguous = AmbiguousOf(l);
        for (size_t k = 0; k < flags.Items().size(); ++k) {
            const std::string& name = flags.Items()[k].Items()[1].AsString();
            g.rows.push_back({std::to_string(k + 1), on.count(name) ? "[x]" : "[ ]", LabelCell(name, ambiguous), std::to_string(flags.Items()[k].Items()[0].AsInt())});
        }
        con::PrintGrid(g, 4);
        std::string unnamed = Str(l.spec, "unnamed_set");
        if (!unnamed.empty()) Note("also set, unnamed: " + unnamed + " (kept)");
        Note("a number toggles a flag; Enter alone finishes");
    };
    show(leaves_[i]);
    while (true) {
        std::string a = Ask("  toggle> ", eof);
        if (*eof || Cancelled() || a.empty()) {
            if (!*eof && !Cancelled()) Note("done");
            return;
        }
        const Leaf& l = leaves_[i];
        const Value& flags = *l.spec.Find("flags");
        if (!AllDigits(a) || a.size() > 9 || std::stoul(a) < 1 || std::stoul(a) > flags.Items().size()) {
            if (Refuse(a + ": toggle 1 to " + std::to_string(flags.Items().size()), eof)) return;
            continue;
        }
        const Value& f = flags.Items()[std::stoul(a) - 1];
        const std::string name = f.Items()[1].AsString();
        bool on = false;
        if (const Value* s = l.spec.Find("set"))
            for (const Value& n : s->Items()) on = on || n.AsString() == name;
        Value change = Value::Map();
        change.Set(on ? "remove" : "add", Value::List({Value::Int(f.Items()[0].AsInt())}));
        OpResult r;
        Outcome out = Apply(SetOp(l.field, change), &r, eof);
        if (out == Outcome::Done) {
            con::Out("  " + std::string(con::Green()) + "-> " + (on ? "[ ] " : "[x] ") + name + con::Reset() + "\n");
            Warnings(r);
            std::string err;
            if (!Load(form_, &err)) {
                Error(err);
                return;
            }
        } else if (out == Outcome::Refused) {
            if (Refuse(r.code + ": " + r.message, eof)) return;
        }
        if (*eof || Cancelled()) return;
    }
}

void Menu::EditValue(const Leaf& l, bool* eof) {
    std::string takes = l.kind + (Str(l.spec, "type") != l.kind ? " " + Str(l.spec, "type") : "");
    std::string range = RangeText(l);
    if (!range.empty()) takes += ", " + range;
    if (l.kind == "formid") takes += ": Owner.esm:XXXXXX (" + TakesText(l) + ")";
    if (l.kind == "bool") takes += ": true / false";
    Note("takes " + takes);
    if (const Value* rules = l.spec.Find("rules"))
        for (const Value& r : rules->Items())
            Note(Str(r, "id") + (r.Find("confirm") ? " (asks)" : "") + ": " + Str(r, "summary"));
    std::string note = Str(l.spec, "note");
    if (!note.empty()) Note("note: " + note);
    Note("Enter alone leaves it as it is");
    while (true) {
        std::string a = Ask("  value> ", eof);
        if (*eof || Cancelled()) return;
        if (a.empty()) {
            Note("kept");
            return;
        }
        OpResult r;
        Outcome out = Apply(SetOp(l.field, Value::Str(a)), &r, eof);
        if (out == Outcome::Done) {
            ShowChanges(r);
            return;
        }
        if (*eof || Cancelled()) return;
        if (out == Outcome::Kept && strict_) return;  // a script goes on with its next line at the main prompt
        if (out == Outcome::Refused && Refuse(r.code + ": " + r.message, eof)) return;
        Note("another value, or Enter to leave it");
    }
}

// ---------------------------------------------------------------- commands

void Menu::Help() {
    con::Out(R"(  a number      edit that value (enum: pick an option; flags: toggle; others: type a value)
  Enter         the next page of values (after the last, the first again, refreshed)
  /save <file>  write the plugin to <file> (never into the game's folder; onto the input only with --overwrite)
  /undo         take back the last change
  /diff         the changes so far
  /check        run check on the plugin as it is now (in memory)
  /ops [file]   the JSON op list that reproduces the session (for skqe-w apply), or into <file>
  /find <q>     ask skqe dbq "<q>" and open one of its records
  /prompts      the questions (cell_crossing, ...) and the answers kept for them; /prompts reset [kind]
  /clear        clear the screen and show the record again
  /help         this list
  /exit         leave (asks once when changes are not saved); /quit too
  At a value, option or answer prompt a /command leaves the prompt and runs; //text gives a value "/text".
  A script (stdin not a console) stops at the first refusal (exit code 1) unless --keep-going; it answers a
  question with a line "<kind> <1-4>", e.g. "cell_crossing 1".
)");
}

// A path as Windows resolves it, without the \\?\ and \\.\ prefixes (\\?\UNC\server\share -> \\server\share), made
// absolute and canonical as far as it exists.
fs::path Normalised(const std::wstring& in) {
    std::wstring p = in;
    if (skqe::platform::kSep == L'\\')
    for (auto& c : p)
        if (c == L'/') c = L'\\';
    if (p.rfind(L"\\\\?\\UNC\\", 0) == 0) p = L"\\\\" + p.substr(8);
    else if (p.rfind(L"\\\\?\\", 0) == 0 || p.rfind(L"\\\\.\\", 0) == 0) p = p.substr(4);
    std::error_code ec;
    // (the way the kernel reads it: on Linux a link is followed where it is met, so `link/..` is the parent of its target)
    fs::path a(skqe::platform::KernelPath(p));
    fs::path c = fs::weakly_canonical(a, ec);
    return ec ? a : c;
}

// The parts of a path, lower case, with no empty part (a trailing separator): paths are compared part by part, on every system.
std::vector<std::string> PathParts(const fs::path& p) {
    std::vector<std::string> parts;
    for (const auto& x : p) {
        std::string s = Lower(N(x.wstring()));
        while (!s.empty() && (s.back() == '\\' || s.back() == '/')) s.pop_back();
        if (!s.empty()) parts.push_back(std::move(s));
    }
    return parts;
}

// Whether the menu may write `out`: never directly in the game's folder (the folder that holds SkyrimSE.exe), never in
// its Data folder or below it, never in the --data folder. Other folders inside the game's folder (an MO2 instance's
// mods) are fine. *why when not.
bool GuardOutput(const std::wstring& out, const std::wstring& dataDir, std::string* why) {
    const fs::path o = Normalised(out);
    std::error_code ec;
    if (skqe::platform::Exists(o.parent_path() / L"SkyrimSE.exe")) {
        *why = "refused: " + N(o.wstring()) + " is in the game's folder (" + N(o.parent_path().wstring()) +
               ", which holds SkyrimSE.exe); the game's files are never written: write elsewhere";
        return false;
    }
    for (fs::path p = o.parent_path(); !p.empty(); p = p.parent_path()) {
        if (Lower(N(p.filename().wstring())) == "data" && skqe::platform::Exists(p.parent_path() / L"SkyrimSE.exe")) {
            *why = "refused: " + N(o.wstring()) + " is in the game's Data folder (" + N(p.wstring()) +
                   ", SkyrimSE.exe beside it); the game's files are never written: write elsewhere";
            return false;
        }
        if (p == p.parent_path()) break;
    }
    if (!dataDir.empty()) {
        const fs::path d = Normalised(dataDir);
        // (part by part, not as text with a separator appended: the output's folder is inside --data, or is it, at any depth)
        const std::vector<std::string> a = PathParts(o.parent_path()), dd = PathParts(d);
        if (!dd.empty() && a.size() >= dd.size() && std::equal(dd.begin(), dd.end(), a.begin())) {
            *why = "refused: " + N(o.wstring()) + " is inside the --data folder (" + N(d.wstring()) + "), the game's Data folder: write elsewhere";
            return false;
        }
    }
    return true;
}

// Opens the plugin again (after a save onto it) and replays the session's ops onto it, so the edits, the undo steps
// and /ops stay as they were.
bool Menu::Reopen(std::string* error) {
    if (!Open(error)) return false;
    for (const Logged& l : log_) {
        OpResult r = editor_->Apply(l.op);
        if (!r.ok) {
            *error = "replaying " + Str(l.op, "field") + ": " + r.code + ": " + r.message;
            return false;
        }
    }
    return Load(form_, error);
}

void Menu::Save(const std::string& arg, bool* eof) {
    if (arg.empty()) {
        Refuse("/save <file>: name the output file", eof);
        return;
    }
    std::string why;
    if (!GuardOutput(Wd(arg), o_.data, &why)) {
        JournalRefusedSave(why, Wd(arg));
        Refuse(why, eof);
        return;
    }
    std::error_code ec;
    const fs::path out = Normalised(Wd(arg));
    const fs::path input = Normalised(o_.plugin);
    if (fs::exists(out, ec) && skqe::IsLoadOrderFileName(out.wstring())) {
        Refuse("refused: " + N(out.wstring()) + " is a load order file", eof);
        return;
    }
    // The input by file identity (a hard link is the input too).
    const bool sameFile = fs::exists(out, ec) && fs::equivalent(out, input, ec);
    if (sameFile && !o_.overwrite) {
        JournalRefusedSave("refused: that is the input plugin; save to another file, or start the menu with --overwrite to write onto it", out);
        Refuse("refused: that is the input plugin; save to another file, or start the menu with --overwrite to write onto it", eof);
        return;
    }
    if (sameFile && Lower(N(out.wstring())) != Lower(N(input.wstring()))) {
        Refuse("refused: " + N(out.wstring()) + " is another name (a hard link) of the input " + N(input.wstring()) +
                   "; saving onto it would part the two names: save onto the input's own name, or to another file",
               eof);
        return;
    }
    if (!sameFile) {
        SaveOptions so;
        so.overwrite = o_.overwrite;
        if (!editor_->Save(out.wstring(), so, &why)) {
            JournalRefusedSave(why, out);
            Refuse("not saved: " + why, eof);
            return;
        }
        MarkSaved();
        Good("saved " + N(out.wstring()));
        {
            // The ops of this session that this save holds go into the journal.
            skqe::edit::JournalSaveInfo ji;
            ji.how = "edit menu";
            ji.input = o_.plugin;
            ji.output = out.wstring();
            const std::string jw = skqe::edit::JournalSaved(*editor_, ji);
            if (!jw.empty()) Note("warning: " + jw);
        }
        return;
    }
    // A read-only input is refused here, at once: the move below retries a locked file for ten seconds, and a read-only attribute never
    // goes away by itself.
    {
        skqe::platform::FileInfo fi;
        if (skqe::platform::Stat(out, &fi) && fi.readOnly) {
            Refuse("not saved: the input could not be replaced (it is read-only); the session keeps its " + std::to_string(log_.size()) +
                       " change(s): save to another file",
                   eof);
            return;
        }
    }
    // Onto the input: written beside it, the input released (it is mapped), then replaced. Either way the session
    // goes on with its edits: from the saved file, or (the input could not be replaced) replayed onto the input.
    const std::wstring temp = out.wstring() + L".skqeedit-" + std::to_wstring(skqe::platform::ProcessId());
    if (!editor_->TableOutputs(temp).empty()) {
        Refuse("refused: this save writes string tables, which go beside the output by its name: save to another file", eof);
        return;
    }
    SaveOptions so;
    so.overwrite = true;
    if (!editor_->Save(temp, so, &why)) {
        JournalRefusedSave(why, out);
        Refuse("not saved: " + why, eof);
        return;
    }
    // The journal groups wait until the input is replaced (the save went to a temp file beside it).
    std::vector<skqe::edit::JournalGroup> journalGroups;
    {
        skqe::edit::JournalSaveInfo ji;
        ji.how = "edit menu";
        ji.input = o_.plugin;
        ji.output = temp;
        const std::string jw = skqe::edit::JournalSaved(*editor_, ji, &journalGroups);
        if (!jw.empty()) Note("warning: " + jw);
    }
    editor_.reset();
    doc_.reset();
    Editor::ForgetFileTypes();
    std::string err;
    uint32_t e = 0;
    if (!skqe::platform::MoveFileRetrying(fs::path(temp), out, true, &e, 1500)) {  // (a short wait: a scanner may hold the file for a moment; a program that keeps it is refused)
        if (Reopen(&err)) {
            skqe::platform::RemoveFile(fs::path(temp));
            Refuse("not saved: the input " + N(out.wstring()) + " could not be replaced (error " + std::to_string(e) + ", read-only or in use by another program); the session keeps its " +
                       std::to_string(log_.size()) + " change(s): save to another file",
                   eof);
        } else {
            // The edits are in the temp file: kept there, and said.
            Refuse("not saved: the input " + N(out.wstring()) + " could not be replaced (error " + std::to_string(e) + "), and reopening it failed (" + err +
                       "); the edited plugin is kept as " + N(temp),
                   eof);
            stop_ = stop_.empty() ? "the session could not go on: the edited plugin is kept as " + N(temp) : stop_;
            *eof = true;
        }
        return;
    }
    Good("saved onto the input " + N(out.wstring()) + "; undo and /ops start again from it");
    for (auto& g : journalGroups) skqe::edit::SetJournalOutput(&g, out.wstring());
    if (const std::string jw = skqe::edit::WriteJournalGroups(journalGroups); !jw.empty()) Note("warning: " + jw);
    log_.clear();
    MarkSaved();
    if (!Open(&err) || !Load(form_, &err)) {
        Refuse("reopening the plugin: " + err, eof);
        stop_ = stop_.empty() ? "reopening the plugin: " + err : stop_;
        *eof = true;
    }
}

void Menu::Undo() {
    if (log_.empty() || !editor_->CanUndo()) {
        Note("nothing to undo");
        return;
    }
    editor_->Undo();
    const Logged l = log_.back();
    log_.pop_back();
    if (log_.size() < savedMark_) diverged_ = true;
    Good("undone: " + Str(l.op, "op") + " " + Str(l.op, "form") + " " + Str(l.op, "field"));
    std::string err;
    if (!Load(form_, &err)) Error(err);
}

// The changes so far: per form and field, the first value before and the last after.
void Menu::Diff() {
    struct Net {
        std::string before, after;
    };
    std::vector<std::pair<std::pair<std::string, std::string>, Net>> net;
    for (const Logged& l : log_) {
        for (const Change& c : l.res.changes) {
            if (c.what == "unchanged") continue;
            auto key = std::make_pair(c.form, c.field);
            auto it = std::find_if(net.begin(), net.end(), [&](const auto& n) { return n.first == key; });
            if (it == net.end()) net.push_back({key, {c.before, c.after}});
            else it->second.after = c.after;
        }
    }
    con::Grid g;
    g.columns = {"form", "field", "before", "after"};
    for (const auto& [k, n] : net)
        if (n.before != n.after) g.rows.push_back({k.first, k.second, Forms(n.before), Forms(n.after)});
    if (g.rows.empty()) {
        Note("no changes");
        return;
    }
    con::PrintGrid(g);
}

void Menu::Check() {
    Bytes bytes;
    std::string err;
    if (!doc_->Serialize(&bytes, {}, &err)) {
        Error("check: " + err);
        return;
    }
    CheckOptions opt;
    opt.data = o_.data.empty() ? fs::absolute(o_.plugin).parent_path().wstring() : o_.data;
    CheckReport rep = CheckBytes(bytes.data(), bytes.size(), doc_->name(), data_, opt);
    con::Out(CheckLog(rep));
}

void Menu::Ops(const std::string& arg, bool* eof) {
    std::string text = "[";
    for (size_t i = 0; i < log_.size(); ++i) text += std::string(i ? "," : "") + "\n  " + Json(log_[i].op);
    text += log_.empty() ? "]\n" : "\n]\n";
    if (arg.empty()) {
        con::Out(text);
        return;
    }
    std::string why;
    if (!GuardOutput(Wd(arg), o_.data, &why)) {
        Refuse(why, eof);
        return;
    }
    if (std::string cannot; !skqe::MayWriteReport(Normalised(Wd(arg)).wstring(), {o_.plugin}, &cannot)) {
        Refuse("refused: " + cannot, eof);
        return;
    }
    std::ofstream f(Normalised(Wd(arg)), std::ios::binary | std::ios::trunc);
    f << text;
    f.close();
    if (f.fail()) Refuse("could not write " + arg, eof);
    else Good(std::to_string(log_.size()) + " op(s) written to " + arg + " (skqe-w apply " + N(fs::path(o_.plugin).filename().wstring()) +
              " --ops " + arg + " --out <file>)");
}

void Menu::Prompts(const std::string& arg) {
    if (arg.rfind("reset", 0) == 0) {
        std::string kind = arg.size() > 5 ? arg.substr(5) : "";
        kind.erase(0, kind.find_first_not_of(' '));
        std::map<std::string, std::string> next = answers_;
        if (kind.empty()) next.clear();
        else if (!next.erase(kind)) {
            Error(kind + ": no answer is kept for it");
            return;
        }
        if (!SaveAnswers(next)) {
            Error("not reset: " + N(StatePath(L"edit_settings.json")) + " could not be written");
            return;
        }
        answers_ = next;
        Good(kind.empty() ? "reset: every question is asked again" : "reset: " + kind + " is asked again");
        return;
    }
    if (!arg.empty()) {
        Error("/prompts, or /prompts reset [kind]");
        return;
    }
    con::Grid g;
    g.columns = {"question", "answer", "when"};
    for (const ConfirmKind& k : ConfirmKinds()) {
        auto it = answers_.find(k.kind);
        g.rows.push_back({k.kind, it == answers_.end() ? "asks" : "always " + it->second, k.title});
    }
    con::PrintGrid(g);
    Note("/prompts reset [kind] asks again");
}

bool IsPluginName(const std::string& s) {
    const std::string l = Lower(s);
    if (l.size() <= 4) return false;
    const std::string ext = l.substr(l.size() - 4);
    return ext == ".esp" || ext == ".esm" || ext == ".esl";
}

// /find: skqe dbq "<question>" --json (skqe.exe beside skqe-w.exe), its rows numbered; a number opens one.
// Which record a row is (fields of dbq's --json answer this relies on):
//   the form: the column "form" (Owner.esm:XXXXXX), else the question's one slot of kind "form";
//   the plugin: the first of the columns in_plugin, plugin, winner_in, winning_plugin, winner whose value in this
//   row is a plugin file name; else, for the family p_records_in_plugin, its one slot of kind "plugin".
// Nothing else is guessed: a row that says neither is not opened.
void Menu::Find(const std::string& question, bool* eof) {
    if (question.empty()) {
        Refuse("/find <question>, e.g. /find npcs in Skyrim.esm", eof);
        return;
    }
    const std::wstring skqeName = std::wstring(L"skqe") + skqe::platform::kExeSuffix;
    const fs::path skqe = fs::path(ExeFolder()) / skqeName;
    std::error_code ec;
    if (!fs::exists(skqe, ec)) {
        Refuse("/find: " + N(skqeName) + " not found next to " + N(std::wstring(L"skqe-w") + skqe::platform::kExeSuffix) + " (" + N(ExeFolder()) + "); /find runs skqe dbq", eof);
        return;
    }
    std::vector<std::wstring> cmd{skqe.wstring(), L"dbq", Wd(question), L"--json"};
    for (const auto& db : o_.dbs) cmd.insert(cmd.end(), {L"--db", db});
    std::string out;
    int code = RunProcess(cmd, &out);
    Value a;
    std::string err;
    if (code < 0 || !skqe::ParseJson(out, &a, &err)) {
        Refuse("/find: skqe dbq gave no answer" + (code < 0 ? std::string(" (it did not start)") : " (exit code " + std::to_string(code) + ")"), eof);
        return;
    }
    const std::string result = Str(a, "result");
    const char* bullet = con::style().unicode ? "\xE2\x80\xA2" : "*";
    con::Out(std::string(con::Accent()) + bullet + con::Reset() + " " + Str(a, "interpreted") + "\n");
    if (!Str(a, "resolved").empty()) Note(Str(a, "resolved"));
    // The interpretation: its family and its slots of kind form / plugin.
    Value interp;
    std::string family, slotForm, slotPlugin;
    int formSlots = 0, pluginSlots = 0;
    if (skqe::ParseJson(Str(a, "interpretation"), &interp, &err)) {
        family = Str(interp, "family");
        if (const Value* slots = interp.Find("slots"))
            for (const Value& sl : slots->Items()) {
                if (Str(sl, "kind") == "form") ++formSlots, slotForm = Str(sl, "text");
                if (Str(sl, "kind") == "plugin") ++pluginSlots, slotPlugin = Str(sl, "text");
            }
    }
    const Value* cols = a.Find("columns");
    const Value* rows = a.Find("rows");
    int formCol = -1;
    std::vector<int> pluginCols;
    if (cols) {
        for (const char* want : {"in_plugin", "plugin", "winner_in", "winning_plugin", "winner"})
            for (size_t c = 0; c < cols->Items().size(); ++c)
                if (cols->Items()[c].AsString() == want) pluginCols.push_back(static_cast<int>(c));
        for (size_t c = 0; c < cols->Items().size(); ++c)
            if (cols->Items()[c].AsString() == "form" && formCol < 0) formCol = static_cast<int>(c);
    }
    const bool formFromSlot = formCol < 0 && formSlots == 1;
    if (result != "rows" || !rows || rows->Items().empty() || (formCol < 0 && !formFromSlot)) {
        if (!Str(a, "message").empty()) Note(Str(a, "message"));
        if (result == "rows" && rows && !rows->Items().empty()) Note("these rows name no record: nothing to open");
        else if (result == "rows") Note("no rows");
        else Note("dbq answered " + result + ": ask a question that lists records");
        return;
    }
    size_t first = 0;
    const size_t total = rows->Items().size();
    while (true) {
        con::Grid g;
        g.columns.push_back("#");
        g.right.push_back(true);
        for (const Value& c : cols->Items()) {
            g.columns.push_back(c.AsString());
            g.right.push_back(false);
        }
        const size_t end = std::min(total, first + kPage);
        for (size_t r = first; r < end; ++r) {
            std::vector<std::string> row = {std::to_string(r + 1)};
            for (const Value& v : rows->Items()[r].Items())
                row.push_back(AllDigits(v.AsString()) && v.AsString().size() > 4 ? con::Grouped(std::strtoll(v.AsString().c_str(), nullptr, 10)) : v.AsString());
            g.rows.push_back(row);
        }
        con::PrintGrid(g);
        Note("rows " + std::to_string(first + 1) + "-" + std::to_string(end) + " of " + std::to_string(total) + "; a number opens one, Enter " +
             (end < total ? "shows more" : "goes back"));
        while (true) {
            std::string n = Ask("  open> ", eof);
            if (*eof || Cancelled()) return;
            if (n.empty()) {
                if (end < total) {
                    first = end;
                    break;
                }
                return;
            }
            if (!AllDigits(n) || n.size() > 9 || std::stoul(n) < 1 || std::stoul(n) > total) {
                if (Refuse(n + ": open 1 to " + std::to_string(total), eof)) return;
                continue;
            }
            const Value& row = rows->Items()[std::stoul(n) - 1];
            const std::string form = formCol >= 0 ? row.Items()[static_cast<size_t>(formCol)].AsString() : slotForm;
            std::string plugin;
            for (int c : pluginCols) {
                const std::string v = row.Items()[static_cast<size_t>(c)].AsString();
                if (IsPluginName(v)) {
                    plugin = v;
                    break;
                }
            }
            if (plugin.empty() && family == "p_records_in_plugin" && pluginSlots == 1 && IsPluginName(slotPlugin)) plugin = slotPlugin;
            if (plugin.empty()) {
                if (Refuse("row " + n + " does not say which plugin its record " + form +
                               " is from; nothing opened (ask for records in a plugin: /find <type> in X.esp)",
                           eof)) {
                    return;
                }
                continue;
            }
            if (OpenRow(form, plugin, eof)) return;
            if (*eof) return;
        }
    }
}

// Opens a record dbq named in `plugin`: in this session when that is this plugin, else in a new menu (skqe-w edit,
// the same console) on that plugin's file from --data or beside this one. True when something opened.
bool Menu::OpenRow(const std::string& form, const std::string& plugin, bool* eof) {
    const std::string mine = N(fs::path(o_.plugin).filename().wstring());
    if (Lower(plugin) == Lower(mine)) {
        std::string err;
        const std::string was = form_;
        if (!Load(form, &err)) {
            Load(was, &err);
            Refuse(err, eof);
            return false;
        }
        page_ = 0;
        Header();
        Table();
        return true;
    }
    std::error_code ec;
    fs::path file;
    for (const fs::path& dir : {fs::path(o_.data), fs::absolute(o_.plugin).parent_path()}) {
        if (dir.empty()) continue;
        if (fs::exists(dir / Wd(plugin), ec)) {
            file = dir / Wd(plugin);
            break;
        }
    }
    if (file.empty()) {
        Refuse(plugin + " was not found in --data or beside " + mine + ": nothing opened", eof);
        return false;
    }
    std::vector<std::wstring> cmd{(fs::path(ExeFolder()) / (std::wstring(L"skqe-w") + skqe::platform::kExeSuffix)).wstring(), L"edit", file.wstring(), L"--form", Wd(form)};
    if (!o_.data.empty()) cmd.insert(cmd.end(), {L"--data", o_.data});
    if (!o_.loadOrder.empty()) cmd.insert(cmd.end(), {L"--load-order", o_.loadOrder});
    for (const auto& db : o_.dbs) cmd.insert(cmd.end(), {L"--db", db});
    if (o_.ascii) cmd.push_back(L"--ascii");
    if (o_.noColor) cmd.push_back(L"--no-color");
    if (o_.keepGoing) cmd.push_back(L"--keep-going");
    if (o_.script) cmd.push_back(L"--script");
    if (!o_.confirm.empty()) {
        std::string list;
        for (const auto& k : o_.confirm) list += (list.empty() ? "" : ",") + k;
        cmd.insert(cmd.end(), {L"--confirm", Wd(list)});
    }
    Note("opening " + form + " in " + plugin + " (a new menu; /exit comes back here)");
    int code = RunProcess(cmd, nullptr);
    Note("back in " + mine + (code == 0 ? "" : " (that menu ended with exit code " + std::to_string(code) + ")"));
    if (code != 0 && strict_) {
        stop_ = "the menu on " + plugin + " ended with exit code " + std::to_string(code);
        *eof = true;
        return true;
    }
    Header();
    Table();
    return true;
}

// A line at the main prompt that starts with '/'. *quit: leave.
bool Menu::Command(const std::string& line, bool* eof, bool* quit) {
    size_t sp = line.find(' ');
    const std::string cmd = Lower(line.substr(0, sp));
    std::string arg = sp == std::string::npos ? "" : line.substr(sp + 1);
    arg.erase(0, arg.find_first_not_of(' '));
    if (cmd != "/exit" && cmd != "/quit") exitWarned_ = false;
    if (cmd == "/exit" || cmd == "/quit") {
        if (Dirty() && !exitWarned_) {
            Error(Unsaved() + ": /save <file> first, or " + cmd + " again to leave without saving");
            exitWarned_ = true;
            return true;
        }
        *quit = true;
    } else if (cmd == "/save") {
        Save(arg, eof);
    } else if (cmd == "/undo") {
        Undo();
    } else if (cmd == "/diff") {
        Diff();
    } else if (cmd == "/check") {
        Check();
    } else if (cmd == "/ops") {
        Ops(arg, eof);
    } else if (cmd == "/find") {
        Find(arg, eof);
    } else if (cmd == "/prompts") {
        Prompts(arg);
    } else if (cmd == "/help") {
        Help();
    } else if (cmd == "/clear") {
        if (con::style().color) con::Out("\x1b[2J\x1b[H");
        page_ = 0;
        Header();
        Table();
    } else {
        Refuse(cmd + ": unknown command; /help lists them", eof);
    }
    return true;
}

int Menu::Run() {
    std::string err;
    if (!Open(&err)) {
        fprintf(stderr, "%s\n", err.c_str());
        return 2;
    }
    if (!Load(o_.form, &err)) {
        fprintf(stderr, "%s\n", err.c_str());
        return 1;
    }
    echo_ = o_.script || !InputIsPerson();
    strict_ = echo_ && !o_.keepGoing;
    history_ = LoadHistory();
    answers_ = LoadAnswers();
    Header();
    Table();
    bool quit = false;
    while (!quit) {
        bool eof = false;
        std::string line;
        if (!pending_.empty()) {
            line.swap(pending_);
        } else {
            line = Ask("> ", &eof, true);
        }
        if (eof) break;
        if (line.empty()) {
            page_ += kPage;
            if (page_ >= leaves_.size()) page_ = 0;
            Header();
            Table();
            continue;
        }
        if (line[0] == '/') {
            Command(line, &eof, &quit);
        } else {
            int i = numbers_.Find(line);
            if (i < 0) Refuse(line + ": no value has that number (1 to " + std::to_string(leaves_.size()) + "); /help lists commands", &eof);
            else Edit(static_cast<size_t>(i), &eof);
        }
        if (eof) break;
    }
    fflush(stdout);
    if (!stop_.empty()) {
        std::string unsaved;
        if (Dirty() && !log_.empty()) {
            // The session's ops, kept for the person who runs the script (apply them to the input to get them back).
            const std::wstring rec = StatePath(L"edit_recovery_ops.json");
            std::string text = "[";
            for (size_t i = 0; i < log_.size(); ++i) text += std::string(i ? "," : "") + "\n  " + Json(log_[i].op);
            text += "\n]\n";
            std::ofstream f(fs::path(rec), std::ios::binary | std::ios::trunc);
            f << text;
            f.close();
            unsaved = "; the changes since the last /save were not saved" +
                      (f.fail() ? std::string() : " (their ops: " + N(rec) + ")");
        }
        fprintf(stderr, "skqe-w edit: script stopped at %s; nothing after it ran%s. A script stops at the first refusal; --keep-going runs it as a person would.\n",
                stop_.c_str(), unsaved.c_str());
        return 1;
    }
    if (Dirty()) Note("end of input: " + Unsaved());
    return 0;
}

}  // namespace

int CmdEdit(const std::vector<std::wstring>& args) {
    Options o;
    for (size_t i = 0; i < args.size(); ++i) {
        const std::wstring& a = args[i];
        if (a == L"--form" && i + 1 < args.size()) o.form = N(args[++i]);
        else if (a == L"--data" && i + 1 < args.size()) o.data = args[++i];
        else if (a == L"--load-order" && i + 1 < args.size()) o.loadOrder = args[++i];
        else if (a == L"--db" && i + 1 < args.size()) o.dbs.push_back(args[++i]);
        else if (a == L"--overwrite") o.overwrite = true;
        else if (a == L"--keep-going") o.keepGoing = true;
        else if (a == L"--script") o.script = true;
        else if (a == L"--confirm" && i + 1 < args.size()) {
            std::string list = N(args[++i]);
            size_t p = 0;
            while (p <= list.size()) {
                size_t q = list.find(',', p);
                if (q == std::string::npos) q = list.size();
                std::string k = list.substr(p, q - p);
                while (!k.empty() && k.front() == ' ') k.erase(0, 1);
                while (!k.empty() && k.back() == ' ') k.pop_back();
                bool known = false;
                for (const ConfirmKind& ck : ConfirmKinds()) known = known || k == ck.kind;
                if (!k.empty() && !known) {
                    fprintf(stderr, "edit: --confirm: no question is called %s\n", k.c_str());
                    return 2;
                }
                if (!k.empty()) o.confirm.insert(k);
                p = q + 1;
            }
        }
        else if (a == L"--ascii") o.ascii = true;
        else if (a == L"--no-color") o.noColor = true;
        else if (a.rfind(L"--", 0) == 0) {
            fprintf(stderr, "edit: unknown option %ls\n", PW(a));
            return 2;
        } else o.plugin = a;
    }
    if (o.plugin.empty() || o.form.empty()) {
        fprintf(stderr,
                "usage: skqe-w edit <plugin> --form <Owner.esm:XXXXXX> [--data <folder>] [--load-order <plugins.txt>] [--db <x.db>].. "
                "[--overwrite] [--confirm KIND[,KIND]] [--script] [--keep-going] [--ascii] [--no-color]\n");
        return 2;
    }
    con::Setup();
    if (o.ascii) con::style().unicode = false;
    if (o.noColor) con::style().color = false;
    Menu m(o);
    return m.Run();
}

}  // namespace skqeedit
