// skqe dbq: see dbq.h.
#include "dbq.h"

#include "platform/platform.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <fstream>
#include <functional>
#include <list>
#include <regex>
#include <set>
#include <sstream>
#include <tuple>

#include "data_files.h"
#include "pattern_value.h"
#include "sqlite3.h"

namespace skqe::dbq {
namespace {

// ---------------------------------------------------------------- strings

std::string ToUtf8(const std::wstring& w) {
    return platform::ToUtf8(w);
}
std::wstring ToWide(const std::string& s) {
    return platform::FromUtf8(s);
}
std::string Lower(std::string s) {
    for (char& c : s)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return s;
}
std::string Upper(std::string s) {
    for (char& c : s)
        if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    return s;
}
std::string Trim(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && static_cast<unsigned char>(s[a]) <= ' ') ++a;
    while (b > a && static_cast<unsigned char>(s[b - 1]) <= ' ') --b;
    return s.substr(a, b - a);
}
bool StartsWith(const std::string& s, const std::string& p) { return s.compare(0, p.size(), p) == 0; }
bool EndsWith(const std::string& s, const std::string& p) {
    return s.size() >= p.size() && s.compare(s.size() - p.size(), p.size(), p) == 0;
}
std::vector<std::string> SplitWs(const std::string& s) {
    std::vector<std::string> out;
    std::string cur;
    for (char c : s) {
        if (static_cast<unsigned char>(c) <= ' ') {
            if (!cur.empty()) out.push_back(cur), cur.clear();
        } else {
            cur += c;
        }
    }
    if (!cur.empty()) out.push_back(cur);
    return out;
}
std::string Join(const std::vector<std::string>& v, const std::string& sep) {
    std::string s;
    for (size_t i = 0; i < v.size(); ++i) s += (i ? sep : "") + v[i];
    return s;
}
std::string ReplaceAll(std::string s, const std::string& from, const std::string& to) {
    if (from.empty()) return s;
    size_t pos = 0;
    while ((pos = s.find(from, pos)) != std::string::npos) {
        s.replace(pos, from.size(), to);
        pos += to.size();
    }
    return s;
}
std::string Grouped(int64_t n) {
    std::string d = std::to_string(n < 0 ? -n : n), out;
    for (size_t i = 0; i < d.size(); ++i) {
        if (i && (d.size() - i) % 3 == 0) out += ',';
        out += d[i];
    }
    return (n < 0 ? "-" : "") + out;
}
bool IsHex(const std::string& s) {
    if (s.empty()) return false;
    for (char c : s)
        if (!isxdigit(static_cast<unsigned char>(c))) return false;
    return true;
}
int EditDistance(const std::string& a, const std::string& b) {  // Damerau (adjacent swaps)
    const size_t n = a.size(), m = b.size();
    std::vector<std::vector<int>> d(n + 1, std::vector<int>(m + 1));
    for (size_t i = 0; i <= n; ++i) d[i][0] = static_cast<int>(i);
    for (size_t j = 0; j <= m; ++j) d[0][j] = static_cast<int>(j);
    for (size_t i = 1; i <= n; ++i)
        for (size_t j = 1; j <= m; ++j) {
            int cost = a[i - 1] == b[j - 1] ? 0 : 1;
            d[i][j] = std::min({d[i - 1][j] + 1, d[i][j - 1] + 1, d[i - 1][j - 1] + cost});
            if (i > 1 && j > 1 && a[i - 1] == b[j - 2] && a[i - 2] == b[j - 1]) d[i][j] = std::min(d[i][j], d[i - 2][j - 2] + 1);
        }
    return d[n][m];
}
std::string Quote(const std::string& s) { return "\"" + s + "\""; }

// Normalized relative path as build-assets stores it.
std::string NormPath(std::string s) {
    s = Lower(Trim(s));
    for (char& c : s)
        if (c == '/') c = '\\';
    while (!s.empty() && (s.front() == '\\' || s.front() == '"')) s.erase(0, 1);
    while (!s.empty() && (s.back() == '"')) s.pop_back();
    if (StartsWith(s, "data\\")) s.erase(0, 5);
    return s;
}
std::string Ext(const std::string& s) {
    size_t dot = s.rfind('.');
    size_t slash = s.find_last_of("\\/");
    if (dot == std::string::npos || (slash != std::string::npos && dot < slash)) return "";
    return Lower(s.substr(dot + 1));
}
std::string BaseName(const std::string& s) {
    size_t slash = s.find_last_of("\\/");
    return slash == std::string::npos ? s : s.substr(slash + 1);
}

const std::set<std::string> kFileExts = {"dds", "tga", "nif", "bsa", "esp", "esm", "esl", "hkx", "pex", "psc", "wav", "xwm",
                                          "fuz", "lip", "tri", "swf", "seq", "bik", "txt", "ini", "json", "xml", "png", "btr",
                                          "bto", "egm", "kf", "gid", "jpg", "dll", "obj", "lst", "csv"};
bool IsPluginExt(const std::string& e) { return e == "esp" || e == "esm" || e == "esl"; }

// ---------------------------------------------------------------- tokens

enum class Ent { None, File, FormId, LoFormId, Number, Folder, Quoted };

struct Tok {
    std::string raw;    // lower case, punctuation stripped
    std::string word;   // canonical form (words only)
    Ent ent = Ent::None;
    std::string text;   // entity text
    std::string ext;    // File: extension
    double num = 0;     // Number
    bool kSuffix = false;
    bool possessive = false;
    std::string orig;   // as typed (case kept)
};

struct PTok {  // pattern token
    std::string word;
    int slot = -1;  // index into family slots
};

struct OptionDef {
    std::string fragment, order, sql;
    std::vector<std::string> drop;
};
struct SlotDef {
    std::string name, kind;
    bool optional = false, multi = false;
};
struct Extra {
    std::string title, sql;
};
struct Test {
    std::string q;
    int64_t minRows = 0;
};
struct Family {
    std::string id, db, group, title, sql, order, count = "count(*)", unit, handler, note;
    std::string noteNone;  // "note_none": the note instead of `note` when the answer has no rows
    std::string requiresSql, requiresMsg;
    bool detail = false;
    std::vector<SlotDef> slots;
    std::vector<std::pair<std::string, std::string>> defaults;
    std::map<std::string, OptionDef> options;
    std::vector<Extra> extra;
    std::vector<std::string> wordings;
    std::vector<std::vector<PTok>> patterns;  // compiled
    std::vector<std::vector<std::string>> implied;  // options each wording's own words imply
    std::vector<Test> tests;
    bool Supports(const std::string& opt) const { return opt == "count" || options.count(opt) != 0; }
};

struct Noun {
    std::string type;                                  // record type
    std::vector<std::vector<std::string>> kwGroups;    // each group: the record has one of these keywords
    std::vector<std::vector<int64_t>> raceGroups;      // each group: the NPC's race is one of these
    std::string sex;                                   // "1" female, "0" male, "" any
    std::vector<std::string> names;                    // the record's name contains one of these
    std::vector<std::string> labels;                   // what each part means, for the reply
};

struct Resolved {
    std::vector<std::pair<int64_t, std::string>> rows;  // (id or NULL=INT64_MIN, text)
    std::string summary;                                // "252 textures named x"
    bool ok = false;                                    // something to run with
    bool ambiguous = false;                             // ask
    std::vector<std::string> labels;                    // choices when ambiguous
    std::string why;                                    // when nothing matched
    double numberValue = 0;
    std::string param;                                  // bound :slot value
    std::vector<std::string> alternatives;              // picked one of these; the user can pick another
    int pickedIndex = -1;
    std::vector<std::string> keywords;                  // type slots: keyword editor IDs that narrow the type
    Noun noun;                                          // type slots: the parsed noun phrase
};
constexpr int kPluginSchema = 20;  // the plugin database layout dbq reads (forms.id, t_<name> physical tables; schema 20: asset_refs.name)
constexpr int kAssetSchema = 7;    // the assets database layout dbq reads (schema 7: nif_textures.name)
constexpr int64_t kNullId = INT64_MIN;

struct Candidate {
    const Family* fam = nullptr;
    double score = 0;
    std::vector<std::string> options;
    std::vector<SlotValue> slots;
    std::vector<std::string> ignored;  // option phrases this family can't use
};

int64_t NowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

std::string UriFor(const std::wstring& path) {
    std::string p = ToUtf8(path), out = "file:";
    for (char c : p) {
        unsigned char u = static_cast<unsigned char>(c);
        if (c == '\\') out += '/';
        else if (c == '%' || c == '#' || c == '?' || c == ' ' || c == '&' || c == '=' || u < 0x20) {
            char b[4];
            snprintf(b, sizeof b, "%%%02X", u);
            out += b;
        } else {
            out += c;
        }
    }
    return out + "?mode=ro&immutable=1";
}

}  // namespace

// ================================================================== Impl

struct Engine::Impl {
    // vocabulary
    std::map<std::string, std::string> canon;
    std::set<std::string> stop, vocab;
    std::map<std::string, std::string> types, formats, fileKinds;
    std::map<std::string, std::map<std::string, std::string>> valueMaps;  // slot kind -> word -> value
    size_t maxTypeWords = 1;
    std::vector<std::pair<std::string, std::vector<std::vector<std::string>>>> options;  // id -> phrases
    struct Scope {
        std::string id, slotKind;
        std::set<std::string> words;
    };
    std::vector<Scope> scopes;
    std::vector<std::vector<std::string>> refineMarkers;
    std::vector<Family> families;
    // "worlds": worldspace names (the form is the key, resolved through the database); "handler_tests": self-tests of
    // questions the handlers answer (family x_field)
    struct WorldName {
        std::string name, form, edid;
        bool city = false;
    };
    std::vector<WorldName> worldNames;
    std::vector<Test> handlerTests;
    std::set<std::string> tempTables;

    // databases
    sqlite3* db = nullptr;
    DbInfo pinfo, ainfo;
    bool hasPlugins = false, hasAssets = false;
    std::set<std::string> recordCodes;
    bool hasNameIndex = true;      // form_names(form_key, plugin_no); older build-db databases lack it
    std::string npcTable = "t_npc_";  // the NPC_ type table (physical name; keyed by forms.id)

    // Without the index a form's name is a scan of form_names per row: leave it out.
    std::string FixNames(const std::string& sql) const {
        if (hasNameIndex || sql.find("form_names") == std::string::npos) return sql;
        static const std::regex sub("\\(SELECT (\\w+)\\.name FROM form_names \\1 WHERE \\1\\.form_key = (\\w+)\\.form_key AND "
                                    "\\1\\.plugin_no = \\2\\.plugin_no AND \\1\\.name IS NOT NULL LIMIT 1\\)");
        return std::regex_replace(sql, sub, "NULL");
    }
    bool assetIndexes = false;
    int64_t deadline = 0;
    bool authorizing = false;

    ~Impl() {
        if (db) sqlite3_close(db);
    }

    // ------------------------------------------------------------ load
    bool Load(std::string* error) {
        std::string text;
        if (!ReadDataFile(L"dbq_families.json", &text)) {
            *error = "dbq_families.json not found (SKQE_DATA, next to skqe.exe, or built in)";
            return false;
        }
        Value root;
        if (!ParseJson(text, &root, error)) {
            *error = "dbq_families.json: " + *error;
            return false;
        }
        auto str = [](const Value* v) { return v && v->IsString() ? v->AsString() : std::string(); };
        if (const Value* syn = root.Find("synonyms"))
            for (const auto& [c, list] : syn->Members()) {
                for (const auto& w : list.Items()) canon[Lower(w.AsString())] = c;
                vocab.insert(c);
            }
        if (const Value* sw = root.Find("stopwords"))
            for (const auto& w : sw->Items()) stop.insert(Lower(w.AsString()));
        if (const Value* t = root.Find("types"))
            for (const auto& [k, v] : t->Members()) {
                types[Lower(k)] = v.AsString();
                maxTypeWords = std::max(maxTypeWords, SplitWs(k).size());
            }
        if (const Value* t = root.Find("record_type_names"))
            for (const auto& [code, name] : t->Members()) {
                std::string n = Lower(name.AsString());
                if (!types.count(n)) types[n] = code;
                maxTypeWords = std::max(maxTypeWords, SplitWs(n).size());
            }
        if (const Value* t = root.Find("texture_formats"))
            for (const auto& [k, v] : t->Members()) formats[Lower(k)] = v.AsString();
        if (const Value* t = root.Find("file_kinds"))
            for (const auto& [k, v] : t->Members()) fileKinds[k] = v.AsString();
        if (const Value* t = root.Find("race_groups"))
            for (const auto& [k, list] : t->Members())
                for (const auto& w : list.Items()) raceGroups[TypeKey(k)].push_back(Lower(w.AsString()));
        if (const Value* t = root.Find("value_maps"))
            for (const auto& [kind, m] : t->Members())
                for (const auto& [k, v] : m.Members()) valueMaps[kind][Lower(k)] = v.AsString();
        if (const Value* o = root.Find("options"))
            for (const auto& [id, def] : o->Members()) {
                std::vector<std::vector<std::string>> phrases;
                if (const Value* ph = def.Find("phrases"))
                    for (const auto& p : ph->Items()) phrases.push_back(SplitWs(CleanWords(p.AsString())));
                std::sort(phrases.begin(), phrases.end(), [](auto& a, auto& b) { return a.size() > b.size(); });
                options.push_back({id, phrases});
            }
        if (const Value* s = root.Find("scope_options"))
            for (const auto& [id, def] : s->Members()) {
                Scope sc;
                sc.id = id;
                sc.slotKind = str(def.Find("slot"));
                if (const Value* w = def.Find("words"))
                    for (const auto& x : w->Items()) sc.words.insert(x.AsString());
                scopes.push_back(sc);
            }
        if (const Value* r = root.Find("refine_markers"))
            for (const auto& m : r->Items()) refineMarkers.push_back(SplitWs(CleanWords(m.AsString())));
        if (const Value* wv = root.Find("worlds"))
            if (const Value* names = wv->Find("names"))
                for (const auto& x : names->Items()) {
                    WorldName wn;
                    wn.name = str(x.Find("name"));
                    wn.form = str(x.Find("form"));
                    wn.edid = str(x.Find("edid"));
                    if (const Value* c = x.Find("city")) wn.city = c->AsBool();
                    if (!wn.name.empty() && !wn.form.empty()) worldNames.push_back(wn);
                }
        if (const Value* ht = root.Find("handler_tests"))
            for (const auto& x : ht->Items()) {
                Test tt;
                tt.q = str(x.Find("q"));
                if (const Value* m = x.Find("min_rows")) m->ToInt(&tt.minRows);
                handlerTests.push_back(tt);
            }

        const Value* fams = root.Find("families");
        if (!fams) {
            *error = "dbq_families.json has no families";
            return false;
        }
        std::regex tempRe("\\bs_[a-z0-9_]+");
        for (const auto& fv : fams->Items()) {
            Family f;
            f.id = str(fv.Find("id"));
            f.db = str(fv.Find("db"));
            f.group = str(fv.Find("group"));
            f.title = str(fv.Find("title"));
            f.sql = str(fv.Find("sql"));
            f.order = str(fv.Find("order"));
            if (fv.Find("count")) f.count = str(fv.Find("count"));
            f.unit = str(fv.Find("unit"));
            f.handler = str(fv.Find("handler"));
            f.note = str(fv.Find("note"));
            f.noteNone = str(fv.Find("note_none"));
            if (const Value* d = fv.Find("detail")) f.detail = d->AsBool();
            if (const Value* r = fv.Find("requires")) {
                f.requiresSql = str(r->Find("sql"));
                f.requiresMsg = str(r->Find("message"));
            }
            if (const Value* sl = fv.Find("slots"))
                for (const auto& s : sl->Items()) {
                    SlotDef d;
                    d.name = str(s.Find("name"));
                    d.kind = str(s.Find("kind"));
                    if (const Value* o = s.Find("optional")) d.optional = o->AsBool();
                    if (const Value* m = s.Find("multi")) d.multi = m->AsBool();
                    f.slots.push_back(d);
                }
            if (const Value* d = fv.Find("defaults"))
                for (const auto& [k, v] : d->Members()) f.defaults.push_back({k, v.AsString()});
            if (const Value* o = fv.Find("options"))
                for (const auto& [k, v] : o->Members()) {
                    OptionDef od;
                    if (v.IsString()) {
                        od.fragment = v.AsString();
                    } else {
                        od.order = str(v.Find("order"));
                        od.sql = str(v.Find("sql"));
                        if (const Value* dr = v.Find("drop"))
                            for (const auto& x : dr->Items()) od.drop.push_back(x.AsString());
                    }
                    f.options[k] = od;
                }
            if (const Value* e = fv.Find("extra"))
                for (const auto& x : e->Items()) f.extra.push_back({str(x.Find("title")), str(x.Find("sql"))});
            if (const Value* w = fv.Find("wordings"))
                for (const auto& x : w->Items()) f.wordings.push_back(x.AsString());
            if (const Value* t = fv.Find("tests"))
                for (const auto& x : t->Items()) {
                    Test tt;
                    tt.q = str(x.Find("q"));
                    if (const Value* m = x.Find("min_rows")) m->ToInt(&tt.minRows);
                    f.tests.push_back(tt);
                }
            std::string all = f.sql;
            for (const auto& [k, od] : f.options) all += " " + od.fragment + " " + od.sql;
            for (const auto& e : f.extra) all += " " + e.sql;
            for (std::sregex_iterator it(all.begin(), all.end(), tempRe), end; it != end; ++it) tempTables.insert(it->str());
            for (const auto& s : f.slots) tempTables.insert("s_" + s.name);
            families.push_back(std::move(f));
        }
        for (const char* t : {"s_plugin", "s_folder", "s_archive", "s_archive_files", "s_kw", "s_race", "s_sex", "s_name"})
            tempTables.insert(t);
        // vocabulary words seen in wordings, for typo correction
        for (auto& f : families)
            for (const auto& w : f.wordings) {
                for (const auto& piece : SplitWs(CleanWords(w)))
                    if (piece.find('{') == std::string::npos) vocab.insert(CanonWord(piece, false));
            }
        if (const Value* fw = root.Find("field_words"))  // "word": "CODE"  or  "CODE": ["word", "synonym", ...]
            for (const auto& [k, v] : fw->Members()) {
                if (v.IsString()) RegisterFieldWord(k, v.AsString());
                else
                    for (const auto& x : v.Items()) RegisterFieldWord(x.AsString(), k);
            }
        if (const Value* fa = root.Find("field_arrays"))
            for (const auto& [field, def] : fa->Members()) {
                if (const Value* ws = def.Find("words"))
                    for (const auto& x : ws->Items()) RegisterFieldWord(x.AsString(), field);
                if (const Value* el = def.Find("elements")) {
                    int i = 0;
                    for (const auto& syns : el->Items()) {
                        for (const auto& x : syns.Items()) RegisterFieldWord(x.AsString(), field + "[" + std::to_string(i) + "]");
                        ++i;
                    }
                }
            }
        LoadTaught();
        RebuildTypeIndex();
        Compile();
        return true;
    }

    void Compile() {
        for (auto& f : families) {
            f.patterns.clear();
            f.implied.clear();
            for (const auto& w : f.wordings) {
                std::vector<std::string> imp;
                f.patterns.push_back(CompilePattern(f, w, &imp));
                f.implied.push_back(imp);
            }
        }
    }

    // ------------------------------------------------------------ taught words
    // Words the user taught ("draw a connection between "person", "actor" -> NPC_"),
    // kept in taught.json next to the history and merged over the built-in ones.
    Value taught = Value::Map();

    void LoadTaught() {
        std::ifstream f(skqe::platform::ResolveCase(StateDir() + L"\\taught.json"), std::ios::binary);
        if (!f) return;
        std::stringstream ss;
        ss << f.rdbuf();
        Value v;
        std::string err;
        if (!ParseJson(ss.str(), &v, &err) || v.kind() != Value::Kind::Map) return;
        taught = v;
        if (const Value* t = v.Find("types"))
            for (const auto& [k, code] : t->Members()) {
                types[k] = code.AsString();
                maxTypeWords = std::max(maxTypeWords, SplitWs(k).size());
            }
        if (const Value* t = v.Find("synonyms"))
            for (const auto& [k, c] : t->Members()) canon[k] = c.AsString();
        if (const Value* t = v.Find("fields"))
            for (const auto& [k, c] : t->Members()) {
                std::string codes = c.AsString(), one;
                for (char ch : codes + "|") {
                    if (ch == '|') {
                        if (!one.empty()) RegisterFieldWord(k, one);
                        one.clear();
                    } else {
                        one += ch;
                    }
                }
            }
        if (const Value* t = v.Find("values"))
            for (const auto& [kind, m] : t->Members())
                for (const auto& [k, val] : m.Members()) valueMaps[kind][k] = val.AsString();
    }

    void SaveTaught() {
        std::string text;
        WriteJson(taught, &text);
        std::ofstream f(skqe::platform::ResolveCase(StateDir() + L"\\taught.json"), std::ios::binary | std::ios::trunc);
        f << text;
    }

    void TaughtSet(const char* group, const std::string& key, const std::string& value, const std::string& sub = "") {
        Value g = taught.Find(group) ? *taught.Find(group) : Value::Map();
        if (sub.empty()) {
            g.Set(key, Value::Str(value));
        } else {
            Value m = g.Find(sub) ? *g.Find(sub) : Value::Map();
            m.Set(key, Value::Str(value));
            g.Set(sub, m);
        }
        taught.Set(group, g);
    }

    // ------------------------------------------------------------ types by name
    // A type phrase, singular or plural, any hyphenation: "battle axes",
    // "non-player characters" find "battle axe", "non-player character".
    std::map<std::string, std::string> typeIndex;

    static std::string Singular(const std::string& w) {
        if (w == "staves") return "staff";
        if (w == "elves") return "elf";
        if (w == "wolves") return "wolf";
        if (w == "dwarves") return "dwarf";
        if (w == "thieves") return "thief";
        if (w == "draugr" || w == "deer" || w == "fish" || w == "sheep" || w == "falmer" || w == "dremora" || w == "chaurus" ||
            w == "khajiit" || w == "atronach" || w == "skeever")
            return w;
        if (w == "knives") return "knife";
        if (w == "people") return "person";
        if (w == "men") return "man";
        if (w == "women") return "woman";
        if (w.size() > 4 && EndsWith(w, "ies")) return w.substr(0, w.size() - 3) + "y";
        if (w.size() > 4 && (EndsWith(w, "ches") || EndsWith(w, "shes") || EndsWith(w, "sses") || EndsWith(w, "xes")))
            return w.substr(0, w.size() - 2);
        if (w.size() > 3 && EndsWith(w, "s") && !EndsWith(w, "ss")) return w.substr(0, w.size() - 1);
        return w;
    }
    static std::string TypeKey(const std::string& phrase) {
        std::string p = Lower(phrase);
        for (char& c : p)
            if (c == '-' || c == '_') c = ' ';
        std::vector<std::string> words = SplitWs(p);
        for (auto& w : words) w = Singular(w);
        return Join(words, " ");
    }
    void RebuildTypeIndex() {
        typeIndex.clear();
        for (const auto& [k, v] : types) typeIndex[TypeKey(k)] = v;
        for (const auto& [k, v] : types) typeIndex[k] = v;  // exact spellings win
    }
    // ------------------------------------------------------------ noun phrases
    // "khajiit women", "iron swords", "ebony boots", "enemies": adjectives
    // (material, race, sex), then a noun (a type word, a race, a race group,
    // women / men). Each part narrows the records; see BuildTypeFilter.
    struct RaceInfo {
        int64_t key;
        std::string edid, name, edidNorm, nameNorm;
    };
    std::vector<RaceInfo> races;                                        // winning RACE records
    std::map<std::string, std::vector<std::string>> materials;          // "imperial studded" -> keyword editor IDs
    std::map<std::string, std::vector<std::string>> raceGroups;         // "enemy" -> race words (from the data file)
    std::list<Noun> nounStore;

    static std::string Squash(const std::string& s) {
        std::string o;
        for (char c : Lower(s))
            if (c != ' ' && c != '-' && c != '_' && c != '\'') o += c;
        return o;
    }
    static std::string SplitCamel(const std::string& s) {  // "ImperialStudded" -> "imperial studded", "KSWigs" -> "ks wigs"
        std::string o;
        for (size_t i = 0; i < s.size(); ++i) {
            char c = s[i];
            bool up = c >= 'A' && c <= 'Z';
            if (i > 0 && up) {
                char p = s[i - 1];
                bool prevLower = (p >= 'a' && p <= 'z') || (p >= '0' && p <= '9');
                bool nextLower = i + 1 < s.size() && s[i + 1] >= 'a' && s[i + 1] <= 'z';
                if (prevLower || (nextLower && p >= 'A' && p <= 'Z')) o += ' ';
            }
            o += c;
        }
        return Lower(o);
    }
    void LoadNounData() {
        races.clear();
        materials.clear();
        if (!hasPlugins) return;
        for (const auto& r : Rows("SELECT f.form_key, coalesce(f.edid, ''), coalesce(r.full, '') FROM forms f JOIN t_race r ON "
                                  "r.id = f.id WHERE f.type = 'RACE' AND f.is_winner", {}))
            races.push_back({std::atoll(r[0].c_str()), r[1], r[2], Lower(r[1]), Squash(r[2])});
        // materials: the user's rule (2026-11-13): every KYWD with WeapMaterial / ArmorMaterial
        // (DLC1/DLC2 and mod prefixes too), the rest of the name split at its capitals
        static const std::regex matRe("^(?:[A-Za-z0-9]+_)?(?:DLC[0-9]+)?(?:Weap|Weapon|Armor)Material([A-Za-z0-9]+)$");
        for (const auto& r : Rows("SELECT DISTINCT edid FROM forms WHERE type = 'KYWD' AND is_winner AND edid LIKE '%Material%'", {})) {
            std::smatch m;
            if (!std::regex_match(r[0], m, matRe)) continue;
            std::string phrase = SplitCamel(m[1].str());
            auto add = [&](const std::string& key) {
                auto& v = materials[key];
                if (std::find(v.begin(), v.end(), r[0]) == v.end()) v.push_back(r[0]);
            };
            add(phrase);
            std::vector<std::string> words = SplitWs(phrase);
            if (words.size() > 1) add(words[0]);  // "imperial" covers imperial heavy / light / studded
        }
    }
    // Race words: "khajiit", "high elf", "sabre cat", "wraith" -> RACE records.
    std::vector<int64_t> RaceIds(const std::string& word, std::vector<std::string>* labels) const {
        std::vector<int64_t> ids;
        std::string w = Squash(TypeKey(word));
        if (w.size() < 2) return ids;
        for (const auto& r : races) {
            std::string e = r.edidNorm;
            size_t us = e.rfind('_');
            if (us != std::string::npos) e = e.substr(us + 1);
            if (e.size() > 4 && e.compare(0, 3, "dlc") == 0 && isdigit(static_cast<unsigned char>(e[3]))) e = e.substr(4);
            // SabreCatRace, and the variants SabreCatSnowyRace, TrollFrostRace (not DragonPriestRace for "dragon")
            static const char* variants[] = {"snowy", "frost", "ice", "white", "black", "red", "giant", "spectral", "undead", "armored"};
            bool variant = false;
            if (StartsWith(e, w))
                for (const char* v : variants)
                    if (StartsWith(e.substr(w.size()), std::string(v) + "race")) variant = true;
            // ...or the word right before "Race": FrostbiteSpiderRace for "spider"
            if (StartsWith(e, w + "race") || variant || e.find(w + "race") != std::string::npos) {
                ids.push_back(r.key);
                if (labels) labels->push_back(r.edid);
            }
        }
        if (ids.empty())
            for (const auto& r : races)
                if (r.nameNorm == w) {
                    ids.push_back(r.key);
                    if (labels) labels->push_back(r.edid);
                }
        if (ids.empty())  // a word of the race's name: "wraith" -> Ice Wraith
            for (const auto& r : races) {
                std::vector<std::string> nw = SplitWs(Lower(r.name));
                if (std::find(nw.begin(), nw.end(), Lower(word)) != nw.end() ||
                    std::find(nw.begin(), nw.end(), Singular(Lower(word))) != nw.end()) {
                    ids.push_back(r.key);
                    if (labels) labels->push_back(r.edid);
                }
            }
        return ids;
    }
    // A race word or a group of them ("enemies", "human"): the race records, and the words that matched none.
    bool RaceTerm(const std::string& phrase, std::vector<int64_t>* ids, std::string* label) const {
        std::string key = TypeKey(phrase);
        auto g = raceGroups.find(key);
        if (g != raceGroups.end()) {
            std::vector<std::string> none;
            for (const auto& member : g->second) {
                auto got = RaceIds(member, nullptr);
                if (got.empty()) none.push_back(member);
                ids->insert(ids->end(), got.begin(), got.end());
            }
            *label = phrase + " (" + Join(g->second, ", ") + ")" + (none.empty() ? "" : "; no race found for " + Join(none, ", "));
            return !ids->empty();
        }
        std::vector<std::string> labels;
        *ids = RaceIds(phrase, &labels);
        if (ids->empty()) return false;
        if (labels.size() > 6) labels.resize(6), labels.push_back("...");
        *label = "race " + Join(labels, ", ");
        return true;
    }

    bool ParseNoun(const std::vector<std::string>& words, Noun* out) const {
        const size_t n = words.size();
        if (n == 0 || n > 8) return false;
        for (size_t k = std::min<size_t>(4, n); k >= 1; --k) {  // the noun: the last k words
            Noun noun;
            std::string head = Join(std::vector<std::string>(words.end() - k, words.end()), " ");
            std::string tv = TypeLookup(head);
            if (tv.empty() && k == 1 && head.size() >= 4) tv = FuzzyType(head);
            const auto* sexMap = valueMaps.count("sex") ? &valueMaps.at("sex") : nullptr;
            std::vector<int64_t> rids;
            std::string rlabel;
            if (!tv.empty()) {
                ApplyTypeValue(tv, &noun);
            } else if (sexMap && sexMap->count(Lower(head))) {
                noun.type = "NPC_";
                noun.sex = sexMap->at(Lower(head));
                noun.labels.push_back(noun.sex == "1" ? "female" : "male");
            } else if (RaceTerm(head, &rids, &rlabel)) {
                noun.type = "NPC_";
                noun.raceGroups.push_back(rids);
                noun.labels.push_back(rlabel);
            } else if (k == 1 && recordCodes.count(Upper(head))) {
                noun.type = Upper(head);
            } else {
                continue;
            }
            // the adjectives before it, longest phrase first
            size_t i = 0;
            bool ok = true;
            const size_t stop = n - k;
            while (i < stop && ok) {
                bool took = false;
                for (size_t len = std::min<size_t>(3, stop - i); len >= 1 && !took; --len) {
                    std::string ph = Join(std::vector<std::string>(words.begin() + i, words.begin() + i + len), " ");
                    std::string lp = Lower(ph);
                    auto mat = materials.find(lp);
                    if (mat != materials.end()) {
                        noun.kwGroups.push_back(mat->second);
                        noun.labels.push_back("material " + ph + " (" + Join(mat->second, ", ") + ")");
                        took = true;
                    } else if (sexMap && sexMap->count(lp) && (noun.type == "NPC_" || noun.type.empty())) {
                        noun.sex = sexMap->at(lp);
                        noun.labels.push_back(noun.sex == "1" ? "female" : "male");
                        took = true;
                    } else {
                        std::vector<int64_t> ids;
                        std::string label;
                        if (noun.type == "NPC_" && RaceTerm(ph, &ids, &label)) {
                            noun.raceGroups.push_back(ids);
                            noun.labels.push_back(label);
                            took = true;
                        }
                    }
                    if (took) i += len;
                }
                if (!took) ok = false;
            }
            if (!ok) continue;
            *out = noun;
            return true;
        }
        return false;
    }

    // A stored type value: "WEAP,ARMO|kw:A,B;kw:C;name:cloak;sex:1;race:nord;mat:iron".
    // Before "|": the record types. Each ";" part is one condition (all must
    // hold); commas inside a part mean any of. A part without "key:" is keywords.
    static std::vector<std::pair<std::string, std::vector<std::string>>> TypeValueParts(const std::string& val) {
        std::vector<std::pair<std::string, std::vector<std::string>>> out;
        if (val.find('|') == std::string::npos) return out;
        std::string rest = val.substr(val.find('|') + 1), cur;
        std::vector<std::string> segs;
        for (char c : rest + ";") {
            if (c == ';') {
                if (!Trim(cur).empty()) segs.push_back(Trim(cur));
                cur.clear();
            } else {
                cur += c;
            }
        }
        for (const auto& seg : segs) {
            std::string key = "kw", body = seg;
            size_t colon = seg.find(':');
            if (colon != std::string::npos) key = Lower(Trim(seg.substr(0, colon))), body = seg.substr(colon + 1);
            std::vector<std::string> items;
            std::string it;
            for (char c : body + ",") {
                if (c == ',') {
                    if (!Trim(it).empty()) items.push_back(Trim(it));
                    it.clear();
                } else {
                    it += c;
                }
            }
            if (!items.empty()) out.push_back({key, items});
        }
        return out;
    }

    // A type value -> the noun's parts
    void ApplyTypeValue(const std::string& val, Noun* noun) const {
        noun->type = val.substr(0, val.find('|'));
        for (const auto& [key, items] : TypeValueParts(val)) {
            if (key == "race") {
                std::vector<int64_t> ids;
                for (const auto& r : items) {
                    std::vector<int64_t> one;
                    std::string label;
                    if (RaceTerm(r, &one, &label)) ids.insert(ids.end(), one.begin(), one.end());
                }
                if (ids.empty()) ids.push_back(-1);  // no such race here: match nothing, not every race
                noun->raceGroups.push_back(ids);
                noun->labels.push_back("race " + Join(items, " or "));
                continue;
            }
            if (key == "mat") {
                std::vector<std::string> kws;
                for (const auto& m : items) {
                    auto it = materials.find(Lower(m));
                    if (it != materials.end()) kws.insert(kws.end(), it->second.begin(), it->second.end());
                }
                if (kws.empty()) kws.push_back("<no such material>");
                noun->kwGroups.push_back(kws);
                noun->labels.push_back("material " + Join(items, " or "));
                continue;
            }
            if (key == "kw") {
                noun->kwGroups.push_back(items);
                noun->labels.push_back("keyword " + Join(items, " or "));
            } else if (key == "name") {
                noun->names.insert(noun->names.end(), items.begin(), items.end());
                noun->labels.push_back("name or editor ID contains " + (items.size() > 8 ? Join(std::vector<std::string>(items.begin(), items.begin() + 8), " or ") + " or ..." : Join(items, " or ")));
            } else if (key == "sex") {
                noun->sex = items[0];
                noun->labels.push_back(items[0] == "1" ? "female" : "male");
            }
        }
    }

    // ------------------------------------------------------------ operators
    // teach greatsword = type:WEAP kywd:WeapTypeGreatsword
    //   type:WEAP,ARMO      record types (codes, or a type word I know)
    //   kywd:A,B            has keyword A or B; repeat kywd: for "and"
    //   name:"steel plate"  name or editor ID contains
    //   sex:female  race:nord  material:iron
    //   word:archive        another word for a word I know (not with the others)
    struct Ops {
        std::vector<std::string> types, names, races, mats;
        std::vector<std::vector<std::string>> kws;
        std::string sex, word, field;
    };
    static bool HasOps(const std::string& s) {
        static const std::regex re(
            "(^|\\s)(type|types|rt|kywd|keywords?|kw|name|edid|sex|races?|materials?|mat|word|synonym|fields?)\\s*:", std::regex::icase);
        return std::regex_search(s, re);
    }
    static bool ParseOps(const std::string& s, Ops* ops, std::string* why) {
        size_t i = 0;
        while (i < s.size()) {
            while (i < s.size() && isspace(static_cast<unsigned char>(s[i]))) ++i;
            if (i >= s.size()) break;
            size_t k = i;
            while (i < s.size() && s[i] != ':' && !isspace(static_cast<unsigned char>(s[i]))) ++i;
            std::string key = Lower(s.substr(k, i - k));
            while (i < s.size() && isspace(static_cast<unsigned char>(s[i]))) ++i;
            if (i >= s.size() || s[i] != ':') {
                *why = "Expected key:value, got \"" + key + "\". Keys: type, kywd, name, sex, race, material, word, field.";
                return false;
            }
            ++i;
            while (i < s.size() && isspace(static_cast<unsigned char>(s[i]))) ++i;
            std::string value;
            while (i < s.size() && !isspace(static_cast<unsigned char>(s[i]))) {
                if (s[i] == '"') {
                    size_t end = s.find('"', i + 1);
                    if (end == std::string::npos) end = s.size();
                    value += s.substr(i + 1, end - i - 1);
                    i = std::min(end + 1, s.size());
                } else {
                    value += s[i++];
                }
            }
            if (value.find('|') != std::string::npos || value.find(';') != std::string::npos) {
                *why = "A value can't contain | or ; (" + key + ":" + value + ").";
                return false;
            }
            std::vector<std::string> items;
            std::string cur;
            for (char c : value + ",") {
                if (c == ',') {
                    if (!Trim(cur).empty()) items.push_back(Trim(cur));
                    cur.clear();
                } else {
                    cur += c;
                }
            }
            if (items.empty()) {
                *why = key + ": has no value.";
                return false;
            }
            if (key == "type" || key == "types" || key == "rt") ops->types.insert(ops->types.end(), items.begin(), items.end());
            else if (key == "kywd" || key == "keyword" || key == "keywords" || key == "kw") ops->kws.push_back(items);
            else if (key == "name" || key == "edid") ops->names.insert(ops->names.end(), items.begin(), items.end());
            else if (key == "sex") ops->sex = items[0];
            else if (key == "race" || key == "races") ops->races.insert(ops->races.end(), items.begin(), items.end());
            else if (key == "material" || key == "materials" || key == "mat") ops->mats.insert(ops->mats.end(), items.begin(), items.end());
            else if (key == "word" || key == "synonym") ops->word = value;
            else if (key == "field" || key == "fields") ops->field = items[0];
            else {
                *why = "Unknown key \"" + key + "\". Keys: type, kywd, name, sex, race, material, word, field.";
                return false;
            }
        }
        if (!ops->field.empty() && (!ops->types.empty() || !ops->kws.empty() || !ops->names.empty() || !ops->sex.empty() ||
                                    !ops->races.empty() || !ops->mats.empty() || !ops->word.empty())) {
            *why = "field: stands alone: it makes a word mean a repeating field (CNTO, KWDA, SPLO, SNAM...).";
            return false;
        }
        if (!ops->word.empty() && (!ops->types.empty() || !ops->kws.empty() || !ops->names.empty() || !ops->sex.empty() ||
                                   !ops->races.empty() || !ops->mats.empty())) {
            *why = "word: stands alone: it makes a word mean another word. Use type:, kywd:, ... without it.";
            return false;
        }
        return true;
    }

    // A type value written as operators: "type:WEAP kywd:WeapTypeSword sex:female".
    static std::string FormatOps(const std::string& val) {
        auto quoted = [](const std::string& v) { return v.find(' ') != std::string::npos ? "\"" + v + "\"" : v; };
        std::string out = "type:" + val.substr(0, val.find('|'));
        for (const auto& [key, items] : TypeValueParts(val)) {
            std::string k = key == "kw" ? "kywd" : key == "mat" ? "material" : key;
            std::vector<std::string> shown = items;
            if (key == "sex")
                for (auto& s : shown) s = s == "1" ? "female" : s == "0" ? "male" : s;
            out += " " + k + ":" + quoted(Join(shown, ","));
        }
        return out;
    }

    // Teaches the terms before "=" to mean the operators' record filter.
    bool TeachOps(const std::string& lhs, const Ops& ops, std::string* message) {
        std::vector<std::string> codes;
        for (const auto& t : ops.types) {
            std::string u = Upper(t);
            if (recordCodes.count(u)) {
                codes.push_back(u);
                continue;
            }
            std::string tv = TypeLookup(t);
            if (tv.empty()) {
                *message = "No record type \"" + t + "\". Use a 4-letter code (WEAP, NPC_, ARMO...) or a type word I know.";
                return true;
            }
            for (const auto& c : SplitWs(ReplaceAll(tv.substr(0, tv.find('|')), ",", " "))) codes.push_back(c);
        }
        if (codes.empty()) {
            if (ops.sex.empty() && ops.races.empty()) {
                *message = "Say which record type: type:WEAP (race: and sex: alone mean NPC_).";
                return true;
            }
            codes.push_back("NPC_");
        }
        std::vector<std::string> uniq;
        for (const auto& c : codes)
            if (std::find(uniq.begin(), uniq.end(), c) == uniq.end()) uniq.push_back(c);
        std::string sex;
        if (!ops.sex.empty()) {
            std::string ls = Lower(ops.sex);
            if (ls == "1" || ls == "0") sex = ls;
            else if (valueMaps.count("sex") && valueMaps.at("sex").count(ls)) sex = valueMaps.at("sex").at(ls);
            else {
                *message = "sex: is female or male (or a word I know for them), not \"" + ops.sex + "\".";
                return true;
            }
        }
        std::vector<std::string> warn;
        if (hasPlugins)
            for (const auto& g : ops.kws)
                for (const auto& k : g)
                    if (Scalar("SELECT 1 FROM forms WHERE type = 'KYWD' AND edid = ?1 LIMIT 1", {k}).empty())
                        warn.push_back("no keyword " + k + " in this database");
        for (const auto& r : ops.races) {
            std::vector<int64_t> ids;
            std::string label;
            if (hasPlugins && !RaceTerm(r, &ids, &label)) warn.push_back("no race matches \"" + r + "\" in this database");
        }
        for (const auto& m : ops.mats)
            if (hasPlugins && !materials.count(Lower(m))) warn.push_back("no material \"" + m + "\" in this database");
        std::vector<std::string> segs;
        for (const auto& g : ops.kws) segs.push_back("kw:" + Join(g, ","));
        if (!ops.names.empty()) segs.push_back("name:" + Join(ops.names, ","));
        if (!sex.empty()) segs.push_back("sex:" + sex);
        if (!ops.races.empty()) segs.push_back("race:" + Join(ops.races, ","));
        if (!ops.mats.empty()) segs.push_back("mat:" + Join(ops.mats, ","));
        std::string val = Join(uniq, ",") + (segs.empty() ? "" : "|" + Join(segs, ";"));
        std::vector<std::string> terms = SplitTerms(lhs), done;
        if (terms.empty()) {
            *message = "Nothing to teach: put the word(s) before the =.";
            return true;
        }
        for (const auto& t : terms) {
            types[t] = val;
            TaughtSet("types", t, val);
            maxTypeWords = std::max(maxTypeWords, SplitWs(t).size());
            done.push_back("\"" + t + "\" = " + FormatOps(val));
        }
        RebuildTypeIndex();
        resolveCache.clear();
        SaveTaught();
        *message = "Learned:\n    " + Join(done, "\n    ");
        if (!warn.empty()) *message += "\n  Note: " + Join(warn, "; ");
        *message += "\n  (saved in " + ToUtf8(StateDir()) + "\\taught.json)";
        return true;
    }

    // ------------------------------------------------------------ /what
    bool IsTaught(const char* group, const std::string& key, const std::string& sub = "") {
        const Value* g = taught.Find(group);
        if (g && !sub.empty()) g = g->Find(sub);
        if (!g) return false;
        for (const auto& [k, v] : g->Members())
            if (k == key || (std::string(group) == "types" && TypeKey(k) == TypeKey(key))) return true;
        return false;
    }

    // Everything a word or phrase means here, written the way it can be taught.
    std::vector<std::string> What(const std::string& raw) {
        std::string p = Trim(raw);
        while (!p.empty() && (p.front() == '"' || p.front() == '\'')) p.erase(0, 1);
        while (!p.empty() && (p.back() == '"' || p.back() == '\'')) p.pop_back();
        std::vector<std::string> out;
        if (p.empty()) {
            out.push_back("/what <word or phrase>: what it means to me, e.g. /what greatsword");
            return out;
        }
        const std::string lp = Lower(p);
        if (stop.count(lp)) {  // "the", "of": nothing else to say (a race named "The ..." isn't it)
            out.push_back("\"" + p + "\" is a filler word: I skip it");
            return out;
        }
        auto tag = [](bool t) { return std::string(t ? "  (you taught it)" : "  (built in)"); };
        std::string tv = TypeLookup(p);
        if (!tv.empty()) out.push_back(p + " = " + FormatOps(tv) + tag(IsTaught("types", lp)));
        if (recordCodes.count(Upper(p))) {
            const std::string code = Upper(p);
            std::vector<std::string> words;
            for (const auto& [k, v] : types)
                if (v == code || StartsWith(v, code + "|") || StartsWith(v, code + ",") || v.find("," + code) != std::string::npos)
                    words.push_back(k);
            std::string line = code + " is a record type";
            if (!words.empty()) {
                if (words.size() > 15) words.resize(15), words.push_back("...");
                line += "; words for it: " + Join(words, ", ");
            }
            out.push_back(line);
        }
        {
            auto fw = fieldWords.find(TypeKey(p));
            if (fw != fieldWords.end())
                for (const auto& code : fw->second) {
                    std::vector<std::string> tabs;
                    for (const auto& r : Rows("SELECT table_name FROM st_tables WHERE kind = 'child' AND subrecord = ?1 ORDER BY table_name", {code}))
                        tabs.push_back(r[0]);
                    for (const auto& t : TypesForCode(code)) tabs.push_back(t);
                    out.push_back(p + " = field:" + code + tag(IsTaught("fields", lp)) + (tabs.empty() ? "" : "  (" + Join(tabs, ", ") + ")"));
                }
        }
        auto c = canon.find(lp);
        if (c != canon.end() && c->second != lp) out.push_back(p + " = word:" + c->second + tag(IsTaught("synonyms", lp)));
        for (const auto& [kind, mp] : valueMaps) {
            auto v = mp.find(lp);
            if (v == mp.end()) continue;
            std::string shown = kind == "sex" ? (v->second == "1" ? "female" : "male") : v->second;
            out.push_back(p + " = " + kind + ":" + shown + tag(IsTaught("values", lp, kind)));
        }
        auto m = materials.find(lp);
        if (m != materials.end()) out.push_back(p + " = material:" + p + "  (keywords " + Join(m->second, ", ") + "; from this database)");
        std::vector<int64_t> rids;
        std::string rlabel;
        if (hasPlugins && RaceTerm(p, &rids, &rlabel)) out.push_back(p + " = race:" + p + "  (" + rlabel + ")");
        const std::string cw = CanonWord(lp, false);
        if (vocab.count(cw)) {
            int n = 0;
            for (const auto& f : families)
                for (const auto& w : f.wordings)
                    if ((" " + Lower(w) + " ").find(" " + cw + " ") != std::string::npos) {
                        ++n;
                        break;
                    }
            out.push_back("\"" + cw + "\" is a word my questions use" + (n ? " (" + std::to_string(n) + " of them: /list " + cw + ")" : ""));
        }
        if (out.empty()) {
            out.push_back("I don't know \"" + p + "\" yet. Teach it, e.g.:");
            out.push_back("  teach " + p + " = type:WEAP kywd:<keyword>      or  teach " + p + " = word:<a word I know>");
        }
        return out;
    }

    // One edit away from exactly one type word (and not a word we know otherwise).
    std::string FuzzyType(const std::string& word) const {
        std::string w = Lower(word);
        if (canon.count(w) || vocab.count(w) || stop.count(w)) return "";
        std::string single = Singular(w), found;
        int hits = 0;
        for (const auto& [k, v] : typeIndex) {
            if (k.find(' ') != std::string::npos || k.size() < 3) continue;
            if (std::abs(static_cast<int>(k.size()) - static_cast<int>(single.size())) > 1) continue;
            if (EditDistance(k, single) == 1 || EditDistance(k, w) == 1) {
                if (found != v) ++hits;
                found = v;
            }
        }
        return hits == 1 ? found : "";
    }

    std::string TypeLookup(const std::string& phrase) const {
        auto it = typeIndex.find(Lower(phrase));
        if (it != typeIndex.end()) return it->second;
        it = typeIndex.find(TypeKey(phrase));
        return it == typeIndex.end() ? std::string() : it->second;
    }

    static std::vector<std::string> SplitTerms(const std::string& text) {
        std::vector<std::string> terms;
        static const std::regex quoted("[\"\xE2\x80\x9C\xE2\x80\x9D]([^\"\xE2\x80\x9C\xE2\x80\x9D]+)[\"\xE2\x80\x9C\xE2\x80\x9D]");
        for (std::sregex_iterator it(text.begin(), text.end(), quoted), end; it != end; ++it) terms.push_back(Lower(Trim((*it)[1].str())));
        if (!terms.empty()) return terms;
        std::string cur;
        std::string l = ReplaceAll(ReplaceAll(Lower(text), " and ", ","), " or ", ",");
        for (char c : l + ",") {
            if (c == ',' || c == ';') {
                std::string t = Trim(cur);
                while (!t.empty() && (t.back() == '.' || t.back() == ':')) t.pop_back();
                if (!t.empty()) terms.push_back(t);
                cur.clear();
            } else {
                cur += c;
            }
        }
        return terms;
    }

    // The keyword that names a term: WeapTypeSword for "sword", WeapTypeBattleaxe
    // for "battle axe", WeapTypeWarhammer for "battle hammer" (by its last word).
    static std::string PairKeyword(const std::string& term, const std::vector<std::string>& keywords) {
        std::string t;
        for (char c : Lower(term))
            if (c != ' ' && c != '-') t += c;
        std::string single = Singular(t);
        auto stem = [](const std::string& kw) {
            std::string k = Lower(kw);
            for (const char* pre : {"weaptype", "armortype", "weap", "armor", "vendoritem", "clothing"})
                if (StartsWith(k, pre) && k.size() > strlen(pre)) return k.substr(strlen(pre));
            return k;
        };
        for (const auto& k : keywords)
            if (stem(k) == t || stem(k) == single) return k;
        std::string best;
        auto ends = [&](const std::string& tail) {
            for (const auto& k : keywords)
                if (EndsWith(Lower(k), tail) && (best.empty() || k.size() < best.size())) best = k;
        };
        ends(single);
        if (best.empty()) {
            std::vector<std::string> words = SplitWs(Lower(term));
            if (words.size() > 1) ends(Singular(words.back()));
        }
        if (best.empty()) {  // "battlehammer" -> WeapTypeWarhammer: the longest shared ending, 4+ letters
            size_t bestLen = 3;
            for (const auto& k : keywords) {
                std::string a = stem(k), b = single;
                size_t n = 0;
                while (n < a.size() && n < b.size() && a[a.size() - 1 - n] == b[b.size() - 1 - n]) ++n;
                if (n > bestLen) bestLen = n, best = k;
            }
        }
        return best;
    }

    // Teaching lines:
    //   draw a connection between "actor", "npc", "person" -> NPC_
    //   sword, axe, battle axe = WEAP. Also associated keywords: WeapTypeSword, WeapTypeWarAxe, ...
    //   sword = WEAP + WeapTypeSword        teach women = female        connect bsa to archive
    // Returns false when the line isn't a teaching line.
    bool Teach(const std::string& line, std::string* message) {
        static const std::regex verbRe(
            "^\\s*(?:please\\s+)?(?:draw\\s+an?\\s+(?:connection|link)\\s+between|connect|link|teach(?:\\s+that)?|treat|map|remember\\s+that)\\s+"
            "(.+?)\\s*(?:->|=>|\xE2\x86\x92|=|\\s+means?\\s+|\\s+as\\s+|\\s+to\\s+|\\s+is\\s+|\\s+are\\s+)\\s*(.+?)\\s*$",
            std::regex::icase);
        static const std::regex bareRe("^\\s*([^=>]+?)\\s*(?:->|=>|\xE2\x86\x92|=)\\s*(.+?)\\s*$");
        std::smatch m;
        bool verb = std::regex_match(line, m, verbRe);
        if (!verb && !std::regex_match(line, m, bareRe)) return false;
        std::string lhs = m[1].str(), rhs = Trim(m[2].str());
        if (HasOps(rhs)) {  // teach greatsword = type:WEAP kywd:WeapTypeGreatsword
            Ops ops;
            std::string why;
            if (!ParseOps(rhs, &ops, &why)) {
                *message = why;
                return true;
            }
            if (!ops.field.empty()) return TeachField(lhs, ops.field, message);
            if (ops.word.empty()) return TeachOps(lhs, ops, message);
            rhs = ops.word;  // word:archive: a word for a word, as "teach bsa = archive"
            verb = true;
        }
        // "WEAP. Also associated keywords: A, B, C" / "WEAP + A" / "WEAP with keyword A"
        std::vector<std::string> keywordList;
        static const std::regex kwRe("^(.*?)(?:[.;,]?\\s*(?:also\\s+)?(?:associated\\s+|with\\s+(?:the\\s+)?)?keywords?\\s*:?\\s*|\\s*\\+\\s*)(.+)$",
                                     std::regex::icase);
        std::smatch km;
        std::string target = rhs;
        if (std::regex_match(rhs, km, kwRe)) {
            target = Trim(km[1].str());
            for (const auto& k : SplitTerms(km[2].str())) {
                std::string kk = Trim(k);
                // keep the editor ID's case from the line
                size_t at = Lower(km[2].str()).find(kk);
                keywordList.push_back(at == std::string::npos ? kk : Trim(km[2].str().substr(at, kk.size())));
            }
        }
        for (char q : {'"', '\'', '`', '.'}) target.erase(std::remove(target.begin(), target.end(), q), target.end());
        target = Trim(target);
        std::vector<std::string> terms = SplitTerms(lhs);
        if (terms.empty()) return false;
        std::string lt = Lower(target), code;
        if (recordCodes.count(Upper(target))) code = Upper(target);
        else if (!TypeLookup(lt).empty()) code = TypeLookup(lt).substr(0, TypeLookup(lt).find('|'));
        if (!verb && code.empty() && keywordList.empty()) {
            // a bare "x = y" is only a teaching line when y is something we know
            bool known = canon.count(lt) || vocab.count(CanonWord(lt, false));
            for (const auto& [kind, mp] : valueMaps)
                if (mp.count(lt)) known = true;
            if (!known) return false;
        }
        std::vector<std::string> done;
        if (!code.empty()) {
            // check the keywords exist
            std::vector<std::string> missingKw;
            for (const auto& k : keywordList)
                if (Scalar("SELECT 1 FROM forms WHERE type = 'KYWD' AND edid = ?1 LIMIT 1", {k}).empty()) missingKw.push_back(k);
            std::vector<std::string> unpaired;
            for (const auto& t : terms) {
                std::string kw = keywordList.size() == 1 ? keywordList[0] : PairKeyword(t, keywordList);
                std::string val = code + (kw.empty() ? "" : "|" + kw);
                types[t] = val;
                TaughtSet("types", t, val);
                maxTypeWords = std::max(maxTypeWords, SplitWs(t).size());
                done.push_back("\"" + t + "\" = " + code + (kw.empty() ? "" : " with " + kw));
                if (kw.empty() && !keywordList.empty()) unpaired.push_back(t);
            }
            RebuildTypeIndex();
            *message = "Learned:\n    " + Join(done, "\n    ");
            if (!unpaired.empty())
                *message += "\n  No keyword matched " + Join(unpaired, ", ") + ", so they mean every " + code +
                            ". To give one a keyword: " + unpaired[0] + " = " + code + " + <keyword>";
            if (!missingKw.empty()) *message += "\n  Not in this database (no such KYWD): " + Join(missingKw, ", ");
        } else {
            // a value word ("women" = female) or a word for a word ("bsa" = archive)
            std::string valueKind, value;
            for (const auto& [kind, mp] : valueMaps)
                if (mp.count(lt)) valueKind = kind, value = mp.at(lt);
            std::string c = valueKind.empty() ? CanonWord(lt, false) : "";
            if (valueKind.empty() && !vocab.count(c) && !canon.count(lt)) {
                *message = "I don't know \"" + target + "\" yet, so I can't connect anything to it. Connect words to a record type "
                           "(NPC_, WEAP, ARMO...), a type and keyword (WEAP + WeapTypeSword), or a word I already know "
                           "(mesh, texture, plugin, female...).";
                return true;
            }
            for (const auto& t : terms) {
                if (!valueKind.empty()) {
                    valueMaps[valueKind][t] = value;
                    TaughtSet("values", t, value, valueKind);
                } else if (t.find(' ') == std::string::npos) {
                    canon[t] = c;
                    TaughtSet("synonyms", t, c);
                } else {
                    continue;  // several words for one word: not supported
                }
                done.push_back("\"" + t + "\"");
            }
            if (done.empty()) {
                *message = "Only single words can stand for \"" + target + "\".";
                return true;
            }
            *message = "Learned: " + Join(done, ", ") + (done.size() == 1 ? " means \"" : " mean \"") + target + "\".";
            Compile();
        }
        resolveCache.clear();
        SaveTaught();
        *message += "\n  (saved in " + ToUtf8(StateDir()) + "\\taught.json)";
        return true;
    }

    // Lower case, quotes / brackets / trailing punctuation off, apostrophes out
    // (possessive 's handled by the tokenizer).
    static std::string CleanWords(const std::string& s) {
        std::string out;
        for (char c : Lower(s)) {
            if (c == '?' || c == '!' || c == ',' || c == ';' || c == '(' || c == ')' || c == '"') out += ' ';
            else if (c == '\'') continue;
            else out += c;
        }
        return out;
    }

    std::string CanonWord(const std::string& w, bool fuzzy) const {
        if (stop.count(w)) return w;
        auto it = canon.find(w);
        if (it != canon.end()) return it->second;
        if (w.size() > 3 && EndsWith(w, "ies")) {
            auto j = canon.find(w.substr(0, w.size() - 3) + "y");
            if (j != canon.end()) return j->second;
        }
        if (w.size() > 3 && EndsWith(w, "es")) {
            auto j = canon.find(w.substr(0, w.size() - 2));
            if (j != canon.end()) return j->second;
        }
        if (w.size() > 3 && EndsWith(w, "s")) {
            auto j = canon.find(w.substr(0, w.size() - 1));
            if (j != canon.end()) return j->second;
            if (vocab.count(w.substr(0, w.size() - 1))) return w.substr(0, w.size() - 1);
        }
        if (vocab.count(w)) return w;
        if (fuzzy && w.size() >= 5) {
            std::string best;
            int hits = 0;
            for (const auto& [k, c] : canon)
                if (k.size() >= 4 && std::abs(static_cast<int>(k.size()) - static_cast<int>(w.size())) <= 1 && EditDistance(k, w) == 1) {
                    if (best != c) ++hits;
                    best = c;
                }
            for (const auto& v : vocab)
                if (v.size() >= 4 && std::abs(static_cast<int>(v.size()) - static_cast<int>(w.size())) <= 1 && EditDistance(v, w) == 1) {
                    if (best != v && canon.find(v) == canon.end()) ++hits, best = v;
                }
            if (hits == 1) return best;
        }
        return w;
    }

    std::vector<PTok> CompilePattern(const Family& f, const std::string& wording, std::vector<std::string>* implied) const {
        // the same steps as a question: option phrases out (raw words), then
        // stop words out, then canonical words
        std::vector<std::string> raw = SplitWs(CleanWords(wording));
        for (const auto& [id, phrases] : options) {
            if (!f.Supports(id)) continue;
            for (const auto& ph : phrases)
                for (size_t i = 0; i + ph.size() <= raw.size();) {
                    bool m = !ph.empty();
                    for (size_t k = 0; k < ph.size() && m; ++k) m = raw[i + k] == ph[k];
                    if (m) {
                        raw.erase(raw.begin() + i, raw.begin() + i + ph.size());
                        if (std::find(implied->begin(), implied->end(), id) == implied->end()) implied->push_back(id);
                    } else {
                        ++i;
                    }
                }
        }
        std::vector<PTok> out;
        for (const auto& piece : raw) {
            if (piece.size() > 2 && piece.front() == '{') {
                std::string name = piece.substr(1, piece.find('}') - 1);
                for (size_t i = 0; i < f.slots.size(); ++i)
                    if (f.slots[i].name == name) out.push_back({"", static_cast<int>(i)});
                continue;
            }
            if (stop.count(piece)) continue;
            out.push_back({CanonWord(piece, false), -1});
        }
        return out;
    }

    // ------------------------------------------------------------ tokenize
    // `lowered` (words of the lowered question) in the question's own spelling when it appears there, else as it is.
    static std::string AsAsked(const std::string& question, const std::string& lowered) {
        const size_t p = Lower(question).find(lowered);
        return p == std::string::npos ? lowered : question.substr(p, lowered.size());
    }

    std::vector<Tok> Tokenize(const std::string& question) {
        std::vector<Tok> toks;
        std::string q = question;
        // quoted parts first
        std::vector<std::string> pieces;
        std::vector<bool> quoted;
        {
            std::string cur;
            bool inq = false;
            for (size_t i = 0; i < q.size(); ++i) {
                char c = q[i];
                bool open = c == '"' || (static_cast<unsigned char>(c) == 0xE2 && i + 2 < q.size() &&
                                         static_cast<unsigned char>(q[i + 1]) == 0x80 &&
                                         (static_cast<unsigned char>(q[i + 2]) == 0x9C || static_cast<unsigned char>(q[i + 2]) == 0x9D));
                if (open) {
                    if (static_cast<unsigned char>(c) == 0xE2) i += 2;
                    if (inq) {
                        pieces.push_back(cur), quoted.push_back(true), cur.clear();
                    } else {
                        for (auto& p : SplitWs(cur)) pieces.push_back(p), quoted.push_back(false);
                        cur.clear();
                    }
                    inq = !inq;
                    continue;
                }
                cur += c;
            }
            if (inq) pieces.push_back(cur), quoted.push_back(true);
            else
                for (auto& p : SplitWs(cur)) pieces.push_back(p), quoted.push_back(false);
        }
        for (size_t pi = 0; pi < pieces.size(); ++pi) {
            Tok t;
            if (quoted[pi]) {
                t.ent = Ent::Quoted;
                t.text = Trim(pieces[pi]);
                t.raw = Lower(t.text);
                if (t.text.empty()) continue;
                toks.push_back(t);
                continue;
            }
            std::string p = pieces[pi];
            // strip surrounding punctuation (keep dots inside names)
            while (!p.empty() && strchr("?!,;:()[]{}'`", p.front())) p.erase(0, 1);
            while (!p.empty() && strchr("?!,;()[]{}'`", p.back())) p.pop_back();
            while (!p.empty() && p.back() == '.' && Ext(p.substr(0, p.size() - 1)).empty() == false) p.pop_back();
            while (!p.empty() && p.back() == '.') p.pop_back();
            if (p.empty()) continue;
            std::string lp = Lower(p);
            if (EndsWith(lp, "'s") || EndsWith(lp, "\xE2\x80\x99s")) {
                t.possessive = true;
                lp = lp.substr(0, lp.size() - (lp[lp.size() - 2] == '\'' ? 2 : 4));
                p = p.substr(0, p.size() - (p[p.size() - 2] == '\'' ? 2 : 4));
            }
            t.raw = lp;
            t.orig = p;
            static const std::regex formRe("^(.+\\.(esm|esp|esl)):(?:0x)?([0-9a-f]{1,8})$");
            static const std::regex loRe("^(?:0x)?([0-9a-f]{8})$");
            static const std::regex numRe("^([0-9]+(?:\\.[0-9]+)?)(k|m|kb|mb|gb|px|x)?$");
            std::smatch m;
            if (std::regex_match(lp, m, formRe)) {
                t.ent = Ent::FormId;
                t.text = p;
            } else if (std::regex_match(lp, m, loRe) && std::any_of(lp.begin(), lp.end(), ::isdigit)) {
                t.ent = Ent::LoFormId;
                t.text = lp;
            } else if (std::regex_match(lp, m, numRe)) {
                t.ent = Ent::Number;
                t.text = lp;
                t.num = std::stod(m[1].str());
                std::string suf = m[2].str();
                if (suf == "k") t.kSuffix = true;
                if (suf == "m") t.num *= 1000000;
                if (suf == "kb") t.num *= 1024;
                if (suf == "mb") t.num *= 1024 * 1024;
                if (suf == "gb") t.num *= 1024.0 * 1024 * 1024;
            } else if (lp == "w/" || lp == "w/o" || lp == "-" || lp == "--" || lp == "&") {
                t.raw = lp == "w/o" ? "without" : lp == "w/" ? "with" : "and";
                t.word = t.raw;
            } else if (lp.find('\\') != std::string::npos || lp.find('/') != std::string::npos) {
                std::string e = Ext(lp);
                t.ent = (!e.empty() && kFileExts.count(e)) ? Ent::File : Ent::Folder;
                t.text = p;
                t.ext = e;
            } else if (kFileExts.count(Ext(lp)) && lp.size() > Ext(lp).size() + 1) {
                t.ent = Ent::File;
                t.text = p;
                t.ext = Ext(lp);
            } else {
                std::string w;
                for (char c : lp)
                    if (c != '\'') w += c;
                t.raw = w;
                t.word = CanonWord(w, true);
            }
            toks.push_back(t);
        }
        ExtendNames(&toks);
        return toks;
    }

    // "Immersive Jewelry.esp", "skyrim - textures0.bsa": a file name with
    // spaces arrives as several pieces. Join the words before it while the
    // longer name exists.
    void ExtendNames(std::vector<Tok>* toks) {
        for (size_t i = 0; i < toks->size(); ++i) {
            Tok& t = (*toks)[i];
            if (t.ent != Ent::File && t.ent != Ent::FormId) continue;
            const bool isPath = t.text.find('\\') != std::string::npos || t.text.find('/') != std::string::npos;
            std::string name = t.ent == Ent::FormId ? t.text.substr(0, t.text.rfind(':')) : t.text;
            std::string suffix = t.ent == Ent::FormId ? t.text.substr(t.text.rfind(':')) : "";
            if (NameExists(name, Ext(name))) continue;
            size_t bestStart = i;
            std::string best = name, joined = name;
            for (size_t k = 1; k <= 8 && k <= i; ++k) {
                const Tok& prev = (*toks)[i - k];
                // a path with spaces arrives as a folder piece, then words, then the file
                if (prev.ent != Ent::None && prev.ent != Ent::Number && !(isPath && prev.ent == Ent::Folder)) break;
                std::string pr = prev.ent == Ent::None ? prev.raw : prev.text;
                joined = pr + " " + joined;
                if (NameExists(joined, Ext(name))) {
                    best = joined;
                    bestStart = i - k;
                }
            }
            if (bestStart != i) {
                t.text = best + suffix;
                t.raw = Lower(t.text);
                toks->erase(toks->begin() + bestStart, toks->begin() + i);
                i = bestStart;
            }
        }
    }

    bool NameExists(const std::string& name, const std::string& ext) {
        if (!db) return false;
        auto it = existsCache.find(name);
        if (it != existsCache.end()) return it->second;
        bool e = NameExistsUncached(name, ext);
        existsCache[name] = e;
        return e;
    }
    bool NameExistsUncached(const std::string& name, const std::string& ext) {
        if (IsPluginExt(ext) && hasPlugins)
            return !Scalar("SELECT 1 FROM plugins WHERE name = ?1 COLLATE NOCASE", {name}).empty();
        if (name.find('\\') != std::string::npos || name.find('/') != std::string::npos) {
            std::string p = NormPath(name);
            if (hasAssets && !Scalar("SELECT 1 FROM paths WHERE path = ?1 LIMIT 1", {p}).empty()) return true;
            if (hasPlugins && !Scalar("SELECT 1 FROM asset_refs WHERE path = ?1 LIMIT 1", {p}).empty()) return true;
            return false;
        }
        if (hasAssets) return !Scalar("SELECT 1 FROM paths WHERE name = lower(?1) LIMIT 1", {name}).empty();
        return false;
    }

    // ------------------------------------------------------------ sql helpers
    std::string Scalar(const std::string& sql, const std::vector<std::string>& args) {
        sqlite3_stmt* st = nullptr;
        if (sqlite3_prepare_v2(db, sql.c_str(), -1, &st, nullptr) != SQLITE_OK) return "";
        for (size_t i = 0; i < args.size(); ++i)
            sqlite3_bind_text(st, static_cast<int>(i + 1), args[i].c_str(), -1, SQLITE_TRANSIENT);
        std::string out;
        if (sqlite3_step(st) == SQLITE_ROW) {
            const char* t = reinterpret_cast<const char*>(sqlite3_column_text(st, 0));
            out = t ? t : "\x01";  // non-empty for a NULL row
        }
        sqlite3_finalize(st);
        return out;
    }
    std::vector<std::vector<std::string>> Rows(const std::string& sql, const std::vector<std::string>& args, int limit = 100000) {
        std::vector<std::vector<std::string>> out;
        sqlite3_stmt* st = nullptr;
        if (sqlite3_prepare_v2(db, FixNames(sql).c_str(), -1, &st, nullptr) != SQLITE_OK) {
            if (platform::GetEnv("SKQE_DBQ_DEBUG"))
                fprintf(stderr, "dbq: cannot prepare (%s): %.300s\n", sqlite3_errmsg(db), sql.c_str());
            return out;
        }
        for (size_t i = 0; i < args.size(); ++i)
            sqlite3_bind_text(st, static_cast<int>(i + 1), args[i].c_str(), -1, SQLITE_TRANSIENT);
        while (static_cast<int>(out.size()) < limit && sqlite3_step(st) == SQLITE_ROW) {
            std::vector<std::string> r;
            for (int c = 0; c < sqlite3_column_count(st); ++c) {
                const char* t = reinterpret_cast<const char*>(sqlite3_column_text(st, c));
                r.push_back(t ? t : "");
            }
            out.push_back(r);
        }
        sqlite3_finalize(st);
        return out;
    }
    bool Exec(const std::string& sql) { return sqlite3_exec(db, sql.c_str(), nullptr, nullptr, nullptr) == SQLITE_OK; }

    static int Progress(void* p) {
        auto* self = static_cast<Impl*>(p);
        return self->deadline && NowMs() > self->deadline ? 1 : 0;
    }
    static int Authorize(void* p, int action, const char* a, const char* b, const char*, const char*) {
        auto* self = static_cast<Impl*>(p);
        if (!self->authorizing) return SQLITE_OK;
        int rc = AuthorizeAction(action, a, b);
        if (rc != SQLITE_OK && platform::GetEnv("SKQE_DBQ_DEBUG"))
            fprintf(stderr, "denied action %d (%s, %s)\n", action, a ? a : "", b ? b : "");
        return rc;
    }
    static int AuthorizeAction(int action, const char* a, const char* b) {
        switch (action) {
            case SQLITE_PRAGMA:
                return b == nullptr ? SQLITE_OK : SQLITE_DENY;  // reading a pragma only
            case SQLITE_SELECT:
            case SQLITE_READ:
            case SQLITE_RECURSIVE:
                return SQLITE_OK;
            case SQLITE_FUNCTION: {
                std::string f = a ? Lower(a) : "";
                if (f == "zeroblob" || f == "randomblob" || f == "load_extension" || f == "readfile" || f == "writefile")
                    return SQLITE_DENY;
                return SQLITE_OK;
            }
            default:
                return SQLITE_DENY;
        }
    }

    // ------------------------------------------------------------ open
    bool OpenDbs(const std::vector<std::wstring>& paths, std::string* error) {
        if (db) sqlite3_close(db), db = nullptr;
        pinfo = DbInfo{};
        ainfo = DbInfo{};
        hasPlugins = hasAssets = false;
        std::vector<DbInfo> infos;
        for (const auto& p : paths) {
            if (p.empty()) continue;
            DbInfo info;
            info.path = p;
            sqlite3* d = nullptr;
            if (!platform::Exists(p)) {
                *error = "no such database: " + ToUtf8(p);
                return false;
            }
            if (sqlite3_open_v2(UriFor(p).c_str(), &d, SQLITE_OPEN_READONLY | SQLITE_OPEN_URI, nullptr) != SQLITE_OK) {
                *error = "cannot open " + ToUtf8(p) + ": " + (d ? sqlite3_errmsg(d) : "");
                if (d) sqlite3_close(d);
                return false;
            }
            std::string buildState;  // build-db --early: "early" until the full database replaces it
            sqlite3_stmt* st = nullptr;
            if (sqlite3_prepare_v2(d, "SELECT key, value FROM skqe_meta", -1, &st, nullptr) == SQLITE_OK) {
                while (sqlite3_step(st) == SQLITE_ROW) {
                    std::string k = reinterpret_cast<const char*>(sqlite3_column_text(st, 0));
                    const char* v = reinterpret_cast<const char*>(sqlite3_column_text(st, 1));
                    std::string val = v ? v : "";
                    if (k == "built_by") info.builtBy = val;
                    if (k == "built_at") info.builtAt = val;
                    if (k == "data_dir") info.dataDir = val;
                    if (k == "schema_version") info.schema = atoi(val.c_str());
                    if (k == "build_state") buildState = val;
                }
                sqlite3_finalize(st);
            }
            sqlite3_close(d);
            if (buildState == "early" || buildState == "superseded") {
                *error = ToUtf8(p) + " is still being built: names and FormIDs can be looked up already, questions work "
                         "when build-db finishes (about two minutes)";
                return false;
            }
            if (buildState == "failed") {
                *error = ToUtf8(p) + " is an unfinished build: build it again (skqe build-db)";
                return false;
            }
            if (info.builtBy.find("build-db") != std::string::npos) {
                // The plugin database's physical layout (forms.id, t_<name> tables) is schema 20; the questions read it directly.
                if (info.schema != kPluginSchema) {
                    *error = ToUtf8(p) + (info.schema < kPluginSchema ? " was built by an older skqe" : " was built by a newer skqe") +
                             " (schema " + std::to_string(info.schema) + "); " +
                             (info.schema < kPluginSchema ? "rebuild it with skqe build-db" : "this skqe reads schema " + std::to_string(kPluginSchema));
                    return false;
                }
                info.ok = true;
                pinfo = info;
            } else if (info.builtBy.find("build-assets") != std::string::npos) {
                if (info.schema != kAssetSchema) {
                    *error = ToUtf8(p) + (info.schema < kAssetSchema ? " was built by an older skqe" : " was built by a newer skqe") +
                             " (schema " + std::to_string(info.schema) + "); " +
                             (info.schema < kAssetSchema ? "rebuild it with skqe build-assets"
                                                         : "this skqe reads schema " + std::to_string(kAssetSchema));
                    return false;
                }
                info.ok = true;
                ainfo = info;
            } else {
                *error = ToUtf8(p) + " is not a skqe database (no skqe_meta.built_by)";
                return false;
            }
        }
        hasPlugins = pinfo.ok;
        hasAssets = ainfo.ok;
        if (!hasPlugins && !hasAssets) {
            *error = "no database set";
            return false;
        }
        const std::wstring mainPath = hasPlugins ? pinfo.path : ainfo.path;
        if (sqlite3_open_v2(UriFor(mainPath).c_str(), &db, SQLITE_OPEN_READONLY | SQLITE_OPEN_URI, nullptr) != SQLITE_OK) {
            *error = "cannot open " + ToUtf8(mainPath);
            return false;
        }
        sqlite3_db_config(db, SQLITE_DBCONFIG_DEFENSIVE, 1, nullptr);
        sqlite3_db_config(db, SQLITE_DBCONFIG_TRUSTED_SCHEMA, 0, nullptr);
        sqlite3_limit(db, SQLITE_LIMIT_LENGTH, 64 * 1024 * 1024);
        if (hasPlugins && hasAssets) {
            sqlite3_stmt* st = nullptr;
            sqlite3_prepare_v2(db, "ATTACH DATABASE ?1 AS assets", -1, &st, nullptr);
            std::string uri = UriFor(ainfo.path);
            sqlite3_bind_text(st, 1, uri.c_str(), -1, SQLITE_TRANSIENT);
            int rc = sqlite3_step(st);
            sqlite3_finalize(st);
            if (rc != SQLITE_DONE) {
                *error = "cannot attach " + ToUtf8(ainfo.path) + ": " + sqlite3_errmsg(db);
                return false;
            }
        }
        Exec("PRAGMA temp_store = MEMORY; PRAGMA cache_size = -262144;");
        if (hasPlugins && hasAssets) Exec("PRAGMA assets.cache_size = -262144;");
        resolveCache.clear();
        existsCache.clear();
        nameCache.clear();
        for (const auto& t : tempTables) Exec("CREATE TEMP TABLE IF NOT EXISTS " + t + "(id INTEGER, txt TEXT)");
        if (hasAssets)
            assetIndexes = !Scalar("SELECT 1 FROM sqlite_master WHERE type = 'index' AND name = 'paths_name'", {}).empty() ||
                           !Scalar("SELECT 1 FROM assets.sqlite_master WHERE type = 'index' AND name = 'paths_name'", {}).empty();
        recordCodes.clear();
        npcTable = hasPlugins ? Scalar("SELECT coalesce(data_table, table_name) FROM st_tables WHERE record_type = 'NPC_' AND kind = 'type'", {}) : "";
        if (npcTable.empty()) npcTable = "t_npc_";
        LoadNounData();
        hasNameIndex = !hasPlugins || !Scalar("SELECT 1 FROM sqlite_master WHERE type = 'index' AND tbl_name = 'form_names' AND "
                                               "sql LIKE '%form_key%'", {}).empty();
        if (hasPlugins)
            for (const auto& r : Rows("SELECT DISTINCT record_type FROM st_tables WHERE record_type IS NOT NULL", {})) recordCodes.insert(r[0]);
        sqlite3_progress_handler(db, 10000, &Impl::Progress, this);
        sqlite3_set_authorizer(db, &Impl::Authorize, this);
        return true;
    }

    bool Available(const Family& f) const {
        if (f.db == "assets") return hasAssets;
        if (f.db == "plugins") return hasPlugins;
        if (f.db == "both") return hasAssets && hasPlugins;
        return false;
    }

    // ------------------------------------------------------------ matching

    struct Detected {
        std::vector<std::string> options;  // supported by this family
        std::vector<std::string> ignored;  // phrases of options it doesn't support
        std::vector<Tok> toks;             // what is left
    };

    static bool WordsAt(const std::vector<Tok>& toks, size_t i, const std::vector<std::string>& ph) {
        if (i + ph.size() > toks.size()) return false;
        for (size_t k = 0; k < ph.size(); ++k)
            if (toks[i + k].ent != Ent::None || toks[i + k].raw != ph[k]) return false;
        return true;
    }

    Detected DetectOptions(const Family& f, const std::vector<Tok>& in) const {
        Detected d;
        d.toks = in;
        for (const auto& [id, phrases] : options) {
            for (const auto& ph : phrases) {
                if (ph.empty()) continue;
                for (size_t i = 0; i < d.toks.size();) {
                    if (WordsAt(d.toks, i, ph)) {
                        if (f.Supports(id)) {
                            if (std::find(d.options.begin(), d.options.end(), id) == d.options.end()) d.options.push_back(id);
                            d.toks.erase(d.toks.begin() + i, d.toks.begin() + i + ph.size());
                            continue;
                        }
                        if (std::find(d.ignored.begin(), d.ignored.end(), Join(ph, " ")) == d.ignored.end())
                            d.ignored.push_back(Join(ph, " "));
                    }
                    ++i;
                }
            }
        }
        return d;
    }

    bool EntityFits(const Tok& t, const std::string& kind) const {
        const std::string& e = t.ext;
        switch (t.ent) {
            case Ent::Quoted:
                return kind != "number" && kind != "folder";
            case Ent::FormId:
            case Ent::LoFormId:
                return kind == "form";
            case Ent::Number:
                return kind == "number";
            case Ent::Folder:
                return kind == "folder";
            case Ent::File:
                if (kind == "file" || kind == "ref_file") return !IsPluginExt(e) || kind == "file";
                if (kind == "texture") return e == "dds" || e == "tga" || e == "png";
                if (kind == "mesh") return e == "nif" || e == "btr" || e == "bto";
                if (kind == "archive") return e == "bsa";
                if (kind == "sound") return e == "wav" || e == "xwm" || e == "fuz" || e == "lip";
                if (kind == "animation") return e == "hkx" || e == "kf";
                if (kind == "script" || kind == "script_name") return e == "pex" || e == "psc";
                if (kind == "tri") return e == "tri";
                if (kind == "plugin" || kind == "plugin_name") return IsPluginExt(e);
                return false;
            default:
                return false;
        }
    }

    // Can these free words fill a slot of this kind?
    // Every word capitalized as typed and the last one singular: written like a name
    // ("the Iron Sword"), unlike "iron swords" or "Khajiit women".
    static bool Titled(const std::vector<Tok>& toks, size_t i, size_t n) {
        for (size_t k = i; k < i + n; ++k) {
            const std::string& o = toks[k].orig;
            if (o.empty() || !(o[0] >= 'A' && o[0] <= 'Z')) return false;
        }
        const std::string last = Lower(toks[i + n - 1].orig);
        return Singular(last) == last;
    }

    // FreeFits depends only on the words (raw, stemmed word, capitalised or not) and the slot kind, and the matcher asks it
    // for the same few (words, kind) pairs from every wording of every family: remember the answers. (This was 2.8 s of
    // the 2.9 s a question took on a real load order.)
    mutable std::unordered_map<std::string, bool> freeFitsCache;
    bool FreeFits(const std::vector<Tok>& toks, size_t i, size_t n, const std::string& kind) const {
        std::string key = kind;
        key += '\x1d';
        for (size_t k = i; k < i + n; ++k) {
            if (toks[k].ent != Ent::None) return false;
            key += toks[k].raw;
            key += '\x1f';
            key += toks[k].word;
            key += '\x1e';
        }
        key += Titled(toks, i, n) ? 'T' : 't';
        auto it = freeFitsCache.find(key);
        if (it != freeFitsCache.end()) return it->second;
        const bool fits = FreeFitsUncached(toks, i, n, kind);
        if (freeFitsCache.size() > 200000) freeFitsCache.clear();
        freeFitsCache.emplace(std::move(key), fits);
        return fits;
    }
    bool FreeFitsUncached(const std::vector<Tok>& toks, size_t i, size_t n, const std::string& kind) const {
        std::vector<std::string> words;
        bool unknown = false;
        for (size_t k = i; k < i + n; ++k) {
            if (toks[k].ent != Ent::None) return false;
            words.push_back(toks[k].raw);
            bool valueWord = false;
            for (const auto& [vk, mp] : valueMaps)
                if (mp.count(toks[k].raw)) valueWord = true;
            if (!vocab.count(toks[k].word) && !canon.count(toks[k].raw) && TypeLookup(toks[k].raw).empty() &&
                !recordCodes.count(Upper(toks[k].raw)) && !valueWord)
                unknown = true;
        }
        std::string joined = Join(words, " ");
        if (kind == "type") {
            Noun noun;
            if (n >= 2 && Titled(toks, i, n)) return false;  // "Iron Sword" is a record's name, not iron + sword
            return ParseNoun(words, &noun);
        }
        if (kind == "format") return n == 1 && formats.count(joined) != 0;
        if (valueMaps.count(kind)) return n <= 3 && valueMaps.at(kind).count(joined) != 0;
        if (kind == "filekind") return n == 1 && fileKinds.count(toks[i].word) != 0;
        if (kind == "game") return n == 1 && (joined == "le" || joined == "se" || joined == "sse" || joined == "oldrim" ||
                                               joined == "legendary" || joined == "both");
        if (kind == "number" || kind == "folder") return false;
        if (kind == "field") {
            Noun noun;
            return n <= 4 && !ParseNoun(words, &noun);
        }
        if (kind == "text" || kind == "script_name") return n <= 6;
        // names (forms, plugins, files without extension): at least one word
        // that isn't question vocabulary, and not a record type phrase ("battle axes")
        if (Titled(toks, i, n)) return true;  // "the Iron Sword": a name
        if (!TypeLookup(joined).empty()) return false;
        {
            Noun noun;
            if (ParseNoun(words, &noun)) return false;  // "iron swords", "enemies", "sabre cats"
        }
        return unknown && n <= 6;
    }

    struct Align {
        double score = 0;
        std::vector<std::pair<int, std::string>> captures;  // slot index -> text
    };

    double WordWeight(const std::string& w) const {
        if (w == "what" || w == "who" || w == "how" || w == "show") return 0.35;
        return 1.0;
    }

    // A name fills a slot; the more specific the slot, the better the fit
    // (Dawnguard.esm is a plugin before it is a file).
    double SlotGain(const Tok& t, const std::string& kind) const {
        double g = (kind == "file" || kind == "ref_file") && t.ent == Ent::File ? 1.35 : 1.5;
        if (t.possessive && kind == "form") g += 0.25;
        return g;
    }

    // The same words in another order: "Dragonborn.esm masters" for
    // "masters of {plugin}". Only when every slot takes a name (an entity),
    // and a little below an in-order match.
    Align BagPattern(const Family& f, const std::vector<Tok>& q, const std::vector<PTok>& p) const {
        Align a;
        double total = 0, gain = 0;
        std::vector<bool> used(q.size(), false);
        for (const auto& t : p) {
            total += t.slot >= 0 ? 1.5 : WordWeight(t.word);
            if (t.slot >= 0) {
                bool got = false;
                for (size_t i = 0; i < q.size() && !got; ++i)
                    if (!used[i] && q[i].ent != Ent::None && EntityFits(q[i], f.slots[t.slot].kind)) {
                        used[i] = true;
                        gain += SlotGain(q[i], f.slots[t.slot].kind);
                        a.captures.push_back({t.slot, q[i].text});
                        got = true;
                    }
                if (!got && !f.slots[t.slot].optional) return {};
                if (!got) gain += 0.6;
            } else {
                for (size_t i = 0; i < q.size(); ++i)
                    if (!used[i] && q[i].ent == Ent::None && q[i].word == t.word) {
                        used[i] = true;
                        gain += WordWeight(t.word);
                        break;
                    }
            }
        }
        if (total <= 0) return {};
        double cost = 0;
        for (size_t i = 0; i < q.size(); ++i)
            if (!used[i]) cost += q[i].ent != Ent::None ? 1.5 : (stop.count(q[i].raw) ? 0.02 : (vocab.count(q[i].word) ? 0.5 : 0.3));
        a.score = std::max(0.0, std::min(1.0, (gain - cost) / total)) * 0.92;
        return a;
    }

    Align AlignPattern(const Family& f, const std::vector<Tok>& q, const std::vector<PTok>& p) const {
        const size_t n = q.size(), m = p.size();
        const double NEG = -1e9;
        struct Cell {
            double v = -1e9;
            int pi = -1, pj = -1;
            int slot = -1;
            size_t from = 0, len = 0;
        };
        std::vector<std::vector<Cell>> dp(n + 1, std::vector<Cell>(m + 1));
        dp[0][0].v = 0;
        double total = 0;
        for (const auto& t : p) total += t.slot >= 0 ? 1.5 : WordWeight(t.word);
        if (total <= 0) return {};
        auto relax = [&](size_t i, size_t j, double v, size_t fi, size_t fj, int slot, size_t from, size_t len) {
            if (v > dp[i][j].v) dp[i][j] = {v, static_cast<int>(fi), static_cast<int>(fj), slot, from, len};
        };
        for (size_t i = 0; i <= n; ++i)
            for (size_t j = 0; j <= m; ++j) {
                double v = dp[i][j].v;
                if (v <= NEG / 2) continue;
                if (i < n) {  // skip a question token
                    const Tok& t = q[i];
                    double cost = t.ent != Ent::None ? 1.5 : (stop.count(t.raw) ? 0.02 : (vocab.count(t.word) ? 0.5 : 0.3));
                    relax(i + 1, j, v - cost, i, j, -1, 0, 0);
                }
                if (j < m) {
                    const PTok& pt = p[j];
                    if (pt.slot < 0) {
                        relax(i, j + 1, v, i, j, -1, 0, 0);  // pattern word unmatched
                        if (i < n && q[i].ent == Ent::None && q[i].word == pt.word)
                            relax(i + 1, j + 1, v + WordWeight(pt.word), i, j, -1, 0, 0);
                    } else {
                        const SlotDef& sd = f.slots[pt.slot];
                        if (sd.optional) relax(i, j + 1, v + 0.6, i, j, -1, 0, 0);
                        if (i < n && EntityFits(q[i], sd.kind))
                            relax(i + 1, j + 1, v + SlotGain(q[i], sd.kind), i, j, pt.slot, i, 1);
                        for (size_t len = 1; len <= 6 && i + len <= n; ++len) {
                            if (!FreeFits(q, i, len, sd.kind)) continue;
                            double pen = 0.08 * static_cast<double>(len - 1);
                            if (q[i + len - 1].possessive) pen += sd.kind == "form" ? -0.25 : 0.4;
                            for (size_t k = i; k < i + len; ++k)
                                if (vocab.count(q[k].word) && sd.kind != "type" && sd.kind != "filekind" && sd.kind != "format" &&
                                    sd.kind != "game")
                                    pen += 0.35;
                            relax(i + len, j + 1, v + 1.2 - pen, i, j, pt.slot, i, len);
                        }
                    }
                }
            }
        Align a;
        if (dp[n][m].v <= NEG / 2) return a;
        a.score = std::max(0.0, std::min(1.0, dp[n][m].v / total));
        // captures
        size_t i = n, j = m;
        while (i || j) {
            const Cell& c = dp[i][j];
            if (c.pi < 0) break;
            if (c.slot >= 0) {
                std::vector<std::string> words;
                for (size_t k = c.from; k < c.from + c.len; ++k)
                    words.push_back(q[k].ent != Ent::None ? q[k].text : (q[k].orig.empty() ? q[k].raw : q[k].orig));
                a.captures.push_back({c.slot, Join(words, " ")});
            }
            i = static_cast<size_t>(c.pi);
            j = static_cast<size_t>(c.pj);
        }
        return a;
    }

    // Scope options: "in X.esp", "inside y.bsa", "under textures\armor".
    struct ScopeHit {
        std::string option, slotName, text;
        size_t at = 0;
    };
    std::vector<ScopeHit> FindScopes(const Family& f, const std::vector<Tok>& toks) const {
        std::vector<ScopeHit> hits;
        for (size_t i = 0; i + 1 < toks.size(); ++i) {
            if (toks[i].ent != Ent::None) continue;
            for (const auto& sc : scopes) {
                if (!f.options.count(sc.id) || !sc.words.count(toks[i].raw)) continue;
                const Tok& t = toks[i + 1];
                bool fits = (sc.slotKind == "plugin" && (EntityFits(t, "plugin"))) ||
                            (sc.slotKind == "archive" && EntityFits(t, "archive")) ||
                            (sc.slotKind == "folder" && t.ent == Ent::Folder);
                if (fits) hits.push_back({sc.id, sc.slotKind, t.text, i});
            }
        }
        return hits;
    }

    Candidate Score(const Family& f, const std::vector<Tok>& toks) const {
        Candidate best;
        best.fam = &f;
        Detected d = DetectOptions(f, toks);
        std::vector<Tok> base;
        for (const auto& t : d.toks)
            if (!(t.ent == Ent::None && stop.count(t.raw))) base.push_back(t);
        // with and without scope options taken out
        std::vector<std::pair<std::vector<Tok>, std::vector<ScopeHit>>> variants;
        variants.push_back({base, {}});
        auto hits = FindScopes(f, base);
        if (!hits.empty()) {
            std::vector<Tok> cut;
            std::set<size_t> drop;
            for (const auto& h : hits) drop.insert(h.at), drop.insert(h.at + 1);
            for (size_t i = 0; i < base.size(); ++i)
                if (!drop.count(i)) cut.push_back(base[i]);
            variants.push_back({cut, hits});
        }
        for (const auto& [q, sc] : variants) {
            for (size_t pi = 0; pi < f.patterns.size(); ++pi) {
                const auto& p = f.patterns[pi];
                Align a = AlignPattern(f, q, p);
                Align bag = BagPattern(f, q, p);
                if (bag.score > a.score) a = bag;
                // a wording that says "inactive plugins" only fits a question that says inactive too
                const auto& imp = f.implied[pi];
                if (!imp.empty()) {
                    double have = 0;
                    for (const auto& o : imp)
                        if (std::find(d.options.begin(), d.options.end(), o) != d.options.end()) have += 1;
                    a.score = a.score * (static_cast<double>(p.size()) + have) / (static_cast<double>(p.size()) + static_cast<double>(imp.size()));
                }
                double s = a.score + (sc.empty() ? 0 : 0.02);
                if (s > best.score) {
                    best.score = s;
                    best.options = d.options;
                    best.ignored = d.ignored;
                    best.slots.clear();
                    for (const auto& [slot, text] : a.captures)
                        best.slots.push_back({f.slots[slot].name, f.slots[slot].kind, text, -1});
                    for (const auto& h : sc) {
                        best.options.push_back(h.option);
                        best.slots.push_back({h.slotName, h.slotName, h.text, -1});
                    }
                }
            }
        }
        static const std::set<std::string> fileKinds2 = {"file", "texture", "mesh", "archive", "sound", "animation", "script", "tri", "ref_file"};
        for (const auto& sv : best.slots)
            if (sv.kind == "text") {
                best.score *= 0.93;  // free text is the fallback reading of a name
                Noun noun;
                if (ParseNoun(SplitWs(Lower(sv.text)), &noun)) best.score *= 0.9;  // "khajiit women": a noun, rarely a value
            }
        for (const auto& sv : best.slots)
            if (fileKinds2.count(sv.kind) && Ext(sv.text).empty() && sv.text.find('\\') == std::string::npos) best.score *= 0.9;
        // A record type phrase of 2+ words in the question ("battle axes", a taught "iron gear")
        // is one type: a reading that keeps it whole gains a little, one that splits it into a
        // name and a type ("battle" as a plugin, "axes" as the type) loses.
        for (size_t i = 0; i < toks.size(); ++i) {
            if (toks[i].ent != Ent::None) continue;
            std::string ph = toks[i].raw;
            for (size_t j = i + 1; j < toks.size() && j - i < maxTypeWords; ++j) {
                if (toks[j].ent != Ent::None) break;
                ph += " " + toks[j].raw;
                if (TypeLookup(ph).empty()) continue;
                bool whole = false, split = false;
                for (const auto& sv : best.slots) {
                    const std::string t = Lower(sv.text);
                    if (t.empty()) continue;
                    if ((" " + t + " ").find(" " + ph + " ") != std::string::npos) whole = true;
                    else if ((" " + ph + " ").find(" " + t + " ") != std::string::npos) split = true;
                }
                if (split) best.score *= 0.85;
                else if (whole) best.score *= 1.05;
            }
        }
        // a required slot nobody filled
        for (const auto& sd : f.slots) {
            if (sd.optional) continue;
            bool have = std::any_of(best.slots.begin(), best.slots.end(), [&](const SlotValue& v) { return v.name == sd.name; });
            if (!have) best.score *= 0.3;
        }
        return best;
    }

    // ------------------------------------------------------------ resolve

    std::string KindFilter(const std::string& kind) const {
        if (kind == "texture") return " AND p.kind = 'texture'";
        if (kind == "mesh") return " AND p.kind = 'mesh'";
        if (kind == "archive") return " AND p.kind = 'archive'";
        if (kind == "sound") return " AND p.kind IN ('audio', 'voice')";
        if (kind == "animation") return " AND p.kind = 'animation'";
        if (kind == "script") return " AND p.kind = 'script'";
        if (kind == "tri") return " AND p.ext = 'tri'";
        return "";
    }
    std::string KindRoot(const std::string& kind, const std::string& ext) const {
        if (kind == "texture" || ext == "dds" || ext == "tga") return "textures\\";
        if (kind == "mesh" || ext == "nif" || ext == "tri" || ext == "btr") return "meshes\\";
        if (kind == "script" || ext == "pex") return "scripts\\";
        if (ext == "psc") return "scripts\\source\\";
        if (kind == "sound" || ext == "wav" || ext == "xwm" || ext == "fuz" || ext == "lip") return "sound\\";
        if (kind == "animation" || ext == "hkx") return "meshes\\";
        return "";
    }
    std::string KindNoun(const std::string& kind, bool plural) const {
        static const std::map<std::string, std::string> nouns = {
            {"texture", "texture"}, {"mesh", "mesh"},     {"archive", "archive"}, {"sound", "sound file"},
            {"animation", "animation"}, {"script", "script"}, {"tri", "TRI file"}, {"file", "file"}, {"ref_file", "file"}};
        auto it = nouns.find(kind);
        std::string n = it == nouns.end() ? "file" : it->second;
        if (plural) n += (n.back() == 'h' ? "es" : "s");
        return n;
    }

    Resolved ResolvePath(const std::string& kind, const std::string& typed) {
        Resolved r;
        std::string t = NormPath(typed);
        if (t.empty()) return r;
        if (!hasAssets) {
            r.why = "needs an asset database (skqe build-assets)";
            return r;
        }
        std::string ext = Ext(t);
        std::string kf = KindFilter(kind);
        auto take = [&](const std::string& sql, const std::vector<std::string>& args, int cap) {
            auto rows = Rows(sql, args, cap + 1);
            r.rows.clear();
            for (const auto& row : rows) r.rows.push_back({std::atoll(row[0].c_str()), row[1]});
            return rows.size();
        };
        const std::string sel = "SELECT p.path_id, p.path FROM paths p WHERE ";
        // 1. a path
        if (t.find('\\') != std::string::npos) {
            std::string root = KindRoot(kind, ext);
            if (take(sel + "p.path IN (?1, ?2)" + kf, {t, root + t}, 5)) {
                r.ok = true;
                r.summary = r.rows.size() == 1 ? "" : std::to_string(r.rows.size()) + " paths";
                return r;
            }
            size_t n = take(sel + "p.path LIKE '%\\' || ?1" + kf + " ORDER BY p.path", {t}, 50);
            if (n) return Finish(r, kind, typed, n > 50, "ending in");
        }
        // 2. a name
        std::string name = BaseName(t);
        if (!ext.empty()) {
            size_t n = take(sel + "p.name = ?1" + kf + " ORDER BY p.path", {name}, 5000);
            if (n) {
                r.ok = true;
                if (n > 1) r.summary = Grouped(static_cast<int64_t>(n)) + " " + KindNoun(kind, true) + " named " + name;
                return r;
            }
        } else {
            size_t n = take(sel + "p.name LIKE ?1 || '.%'" + kf + " ORDER BY p.path", {name}, 5000);
            if (n) {
                std::set<std::string> names;
                for (const auto& row : r.rows) names.insert(BaseName(row.second));
                if (names.size() == 1) {
                    r.ok = true;
                    if (n > 1) r.summary = Grouped(static_cast<int64_t>(n)) + " " + KindNoun(kind, true) + " named " + *names.begin();
                    return r;
                }
                return Finish(r, kind, typed, n > 50, "named");
            }
        }
        // 3. textures that exist nowhere but meshes still name them
        if (kind == "texture") {
            std::string full = t.find('\\') != std::string::npos ? (StartsWith(t, "textures\\") ? t : "textures\\" + t) : "";
            auto rows = full.empty()
                            ? Rows("SELECT DISTINCT texture FROM nif_textures WHERE path_id IS NULL AND name = lower(?1) LIMIT 51", {name})
                            : Rows("SELECT DISTINCT texture FROM nif_textures WHERE path_id IS NULL AND texture = ?1 LIMIT 51", {full});
            if (!rows.empty()) {
                r.rows.clear();
                for (const auto& row : rows) r.rows.push_back({kNullId, row[0]});
                r.ok = true;
                r.summary = rows.size() == 1 ? "no such file exists; meshes still name it" :
                                               std::to_string(rows.size()) + " texture paths that exist nowhere";
                return r;
            }
        }
        // 4. part of a name
        size_t n = take(sel + "p.name LIKE '%' || ?1 || '%'" + kf + " ORDER BY length(p.name), p.path", {name}, 50);
        if (n) return Finish(r, kind, typed, n > 50, "containing");
        r.why = "no " + KindNoun(kind, false) + " matches \"" + typed + "\"";
        return r;
    }

    Resolved& Finish(Resolved& r, const std::string& kind, const std::string& typed, bool more, const char* how) {
        if (r.rows.size() == 1) {
            r.ok = true;
            return r;
        }
        r.ambiguous = true;
        r.ok = true;
        r.summary = (more ? "more than 50" : std::to_string(r.rows.size())) + " " + KindNoun(kind, true) + " " + how + " \"" +
                    typed + "\"";
        if (r.rows.size() > 50) r.rows.resize(50);
        for (const auto& row : r.rows) r.labels.push_back(row.second);
        return r;
    }

    Resolved ResolveRefFile(const std::string& typed) {
        Resolved r;
        if (hasAssets) {
            r = ResolvePath("file", typed);
            for (auto& row : r.rows) row.first = kNullId;
            return r;
        }
        std::string t = NormPath(typed);
        std::string root = KindRoot("", Ext(t));
        auto rows = Rows("SELECT DISTINCT path FROM asset_refs WHERE path IN (?1, ?2) LIMIT 5", {t, root + t});
        if (rows.empty()) rows = Rows("SELECT DISTINCT path FROM asset_refs WHERE name = lower(?1) LIMIT 51", {BaseName(t)});
        for (const auto& row : rows) r.rows.push_back({kNullId, row[0]});
        if (r.rows.empty()) {
            r.why = "no record names a file \"" + typed + "\"";
            return r;
        }
        return Finish(r, "file", typed, r.rows.size() > 50, "ending in");
    }

    Resolved ResolvePlugin(const std::string& typed, bool nameOnly) {
        Resolved r;
        std::string t = Trim(typed);
        if (!hasPlugins) {
            if (nameOnly) {
                std::string e = Ext(t);
                if (IsPluginExt(e)) {
                    r.rows.push_back({kNullId, t});
                    r.ok = true;
                    return r;
                }
                if (hasAssets) {
                    auto rows = Rows("SELECT name FROM paths WHERE kind = 'plugin' AND name LIKE lower(?1) || '.es_' LIMIT 20", {t});
                    for (const auto& row : rows) r.rows.push_back({kNullId, row[0]});
                    if (!r.rows.empty()) return Finish(r, "plugin", typed, false, "named");
                }
                r.rows.push_back({kNullId, t + ".esp"});
                r.ok = true;
                return r;
            }
            r.why = "needs a plugin database (skqe build-db)";
            return r;
        }
        auto q = [&](const std::string& where, const std::vector<std::string>& args) {
            auto rows = Rows("SELECT plugin_no, name FROM plugins WHERE " + where + " ORDER BY load_order IS NULL, load_order LIMIT 51", args);
            r.rows.clear();
            for (const auto& row : rows) r.rows.push_back({std::atoll(row[0].c_str()), row[1]});
            return rows.size();
        };
        size_t n = q("name = ?1 COLLATE NOCASE", {t});
        if (!n) n = q("name IN (?1 || '.esm', ?1 || '.esp', ?1 || '.esl') COLLATE NOCASE", {t});
        if (!n) n = q("name LIKE ?1 || '%'", {t});
        if (!n) n = q("name LIKE '%' || ?1 || '%'", {t});
        if (!n) {
            r.why = "no plugin matches \"" + typed + "\"";
            return r;
        }
        if (n == 1) {
            r.ok = true;
            return r;
        }
        r.ambiguous = true;
        r.ok = true;
        r.summary = std::to_string(n > 50 ? 50 : n) + (n > 50 ? "+" : "") + " plugins match \"" + typed + "\"";
        if (r.rows.size() > 50) r.rows.resize(50);
        for (const auto& row : r.rows) r.labels.push_back(row.second);
        return r;
    }

    std::string FormLabelSql() const {
        return "(SELECT o.name FROM plugins o WHERE o.plugin_no = f.form_key >> 24) || ':' || printf('%06X', f.form_key & 16777215)"
               " || '  ' || f.type || '  ' || coalesce(f.edid, '') || coalesce('  \"' || (SELECT n.name FROM form_names n WHERE "
               "n.form_key = f.form_key AND n.plugin_no = f.plugin_no AND n.name IS NOT NULL LIMIT 1) || '\"', '')";
    }

    int sv_pick_ = -1;
    Resolved ResolveForm(const std::string& typed, bool multi) {
        Resolved r;
        if (!hasPlugins) {
            r.why = "needs a plugin database (skqe build-db)";
            return r;
        }
        std::string t = Trim(typed);
        std::string lt = Lower(t);
        std::vector<std::string> typesOf;
        std::vector<int64_t> ownerOrder;
        auto fill = [&](const std::string& sql, const std::vector<std::string>& args) {
            auto rows = Rows(sql, args, 201);
            r.rows.clear();
            r.labels.clear();
            typesOf.clear();
            ownerOrder.clear();
            for (const auto& row : rows) {
                r.rows.push_back({std::atoll(row[0].c_str()), row[1]});
                r.labels.push_back(row[1]);
                typesOf.push_back(row[2]);
                ownerOrder.push_back(row[3].empty() ? 1 << 30 : std::atoll(row[3].c_str()));
            }
            return rows.size();
        };
        const std::string pick = "SELECT f.form_key, " + FormLabelSql() +
                                 ", f.type, (SELECT o.load_order FROM plugins o WHERE o.plugin_no = f.form_key >> 24) FROM forms f WHERE f.is_winner AND ";
        // Plugin.esm:XXXXXX
        static const std::regex formRe("^(.+\\.(?:esm|esp|esl)):(?:0x)?([0-9a-fA-F]{1,8})$", std::regex::icase);
        std::smatch m;
        if (std::regex_match(t, m, formRe)) {
            Resolved pl = ResolvePlugin(m[1].str(), false);
            if (!pl.ok || pl.ambiguous || pl.rows.empty()) {
                r.why = "no plugin " + m[1].str();
                return r;
            }
            int64_t no = pl.rows[0].first;
            int64_t id = std::stoll(m[2].str(), nullptr, 16);
            bool light = Scalar("SELECT is_light FROM plugins WHERE plugin_no = ?1", {std::to_string(no)}) == "1";
            int64_t key = (no << 24) + (id & (light ? 0xFFF : 0xFFFFFF));
            if (fill(pick + "f.form_key = ?1", {std::to_string(key)})) {
                r.ok = true;
                return r;
            }
            r.why = "no record " + t;
            return r;
        }
        // 8-digit load-order FormID
        if (lt.size() >= 8 && IsHex(lt.substr(lt.size() - 8)) && (lt.size() == 8 || StartsWith(lt, "0x"))) {
            uint32_t v = static_cast<uint32_t>(std::stoul(lt.substr(lt.size() - 8), nullptr, 16));
            std::string sql;
            if ((v >> 24) == 0xFE)
                sql = "f.form_key = (SELECT plugin_no FROM plugins WHERE is_light AND load_order IS NOT NULL AND mod_index = " +
                      std::to_string((v >> 12) & 0xFFF) + ") * 16777216 + " + std::to_string(v & 0xFFF);
            else
                sql = "f.form_key = (SELECT plugin_no FROM plugins WHERE NOT is_light AND load_order IS NOT NULL AND mod_index = " +
                      std::to_string(v >> 24) + ") * 16777216 + " + std::to_string(v & 0xFFFFFF);
            if (fill(pick + sql, {})) {
                r.ok = true;
                r.summary = "load-order FormID " + Upper(lt.substr(lt.size() - 8)) + " is " + r.labels[0];
                return r;
            }
            r.why = "no record has the load-order FormID " + Upper(lt.substr(lt.size() - 8));
            return r;
        }
        bool exact = true;
        // editor ID
        size_t n = fill(pick + "f.form_key IN (SELECT form_key FROM forms WHERE edid = ?1) ORDER BY f.type", {t});
        // display name, any copy
        if (!n)
            n = fill(pick + "f.form_key IN (SELECT n.form_key FROM fts_names s JOIN form_names n ON n.id = s.rowid WHERE "
                            "fts_names MATCH ?1 AND (n.name = ?2 COLLATE NOCASE OR n.edid = ?2 COLLATE NOCASE)) ORDER BY f.type",
                     {"\"" + ReplaceAll(t, "\"", "") + "\"", t});
        if (!n) exact = false;
        if (!n)  // words of the name
            n = fill(pick + "f.form_key IN (SELECT n.form_key FROM fts_names s JOIN form_names n ON n.id = s.rowid WHERE "
                            "fts_names MATCH ?1) ORDER BY f.type",
                     {"\"" + ReplaceAll(t, "\"", "") + "\""});
        if (!n)
            n = fill(pick + "f.form_key IN (SELECT n.form_key FROM fts_names_tri s JOIN form_names n ON n.id = s.rowid WHERE "
                            "fts_names_tri MATCH ?1) ORDER BY f.type",
                     {"\"" + ReplaceAll(t, "\"", "") + "\""});
        if (!n) {
            r.why = "no record is named \"" + typed + "\"";
            return r;
        }
        if (n == 1 || multi) {
            r.ok = true;
            if (n > 1) r.summary = (n > 200 ? "200+" : std::to_string(n)) + " records match \"" + typed + "\"";
            return r;
        }
        r.ok = true;
        r.summary = (n > 200 ? "200+" : std::to_string(n)) + " records match \"" + typed + "\"";
        if (r.rows.size() > 30) r.rows.resize(30), r.labels.resize(30), typesOf.resize(30), ownerOrder.resize(30);
        // Several records share the name. When exactly one is a main kind of
        // record (an NPC, not her hair part), or exactly one comes from the
        // base game, use it and offer the others.
        if (exact && sv_pick_ < 0) {
            static const std::set<std::string> mainTypes = {"NPC_", "WEAP", "ARMO", "BOOK", "ALCH", "MISC", "SPEL", "QUST", "FACT", "RACE",
                                                            "CONT", "KEYM", "AMMO", "SCRL", "INGR", "SHOU", "PERK", "LCTN", "CELL", "WRLD",
                                                            "FURN", "DOOR", "ACTI", "LVLI", "LVLN", "OTFT", "ENCH", "MGEF", "CLAS", "SLGM"};
            int pickIdx = -1, mains = 0;
            for (size_t i = 0; i < typesOf.size(); ++i)
                if (mainTypes.count(typesOf[i])) ++mains, pickIdx = static_cast<int>(i);
            if (mains != 1) {
                pickIdx = -1;
                int base = 0;
                for (size_t i = 0; i < ownerOrder.size(); ++i)
                    if (ownerOrder[i] < 5 && (mains == 0 || mainTypes.count(typesOf[i]))) ++base, pickIdx = static_cast<int>(i);
                if (base != 1) pickIdx = -1;
            }
            if (pickIdx >= 0) {
                r.alternatives = r.labels;
                r.pickedIndex = pickIdx;
                r.summary = std::to_string(r.labels.size()) + " records are named \"" + typed + "\"; using " + r.labels[pickIdx] +
                            ". Type a number to use another.";
                r.rows = {r.rows[pickIdx]};
                return r;
            }
        }
        r.ambiguous = true;
        return r;
    }

    std::map<std::string, Resolved> resolveCache;
    std::map<std::string, bool> existsCache;

    Resolved ResolveSlot(const Family& f, const SlotValue& sv) {
        bool multi = std::any_of(f.slots.begin(), f.slots.end(), [&](const SlotDef& d) { return d.name == sv.name && d.multi; });
        std::string key = sv.kind + "|" + sv.text + "|" + std::to_string(sv.pick) + "|" + (multi ? "m" : "") +
                          (sv.kind == "number" && f.id.find("texture") != std::string::npos ? "px" : "");
        auto it = resolveCache.find(key);
        if (it != resolveCache.end()) return it->second;
        Resolved r = ResolveSlotUncached(f, sv);
        resolveCache[key] = r;
        return r;
    }

    Resolved ResolveSlotUncached(const Family& f, const SlotValue& sv) {
        Resolved r;
        const std::string& k = sv.kind;
        std::string t = Trim(sv.text);
        if (k == "texture" || k == "mesh" || k == "archive" || k == "sound" || k == "animation" || k == "script" || k == "tri" ||
            k == "file")
            r = ResolvePath(k, t);
        else if (k == "ref_file")
            r = ResolveRefFile(t);
        else if (k == "plugin")
            r = ResolvePlugin(t, false);
        else if (k == "plugin_name") {
            r = ResolvePlugin(t, true);
            for (auto& row : r.rows) row.first = kNullId;
        } else if (k == "form") {
            sv_pick_ = sv.pick;
            r = ResolveForm(t, std::any_of(f.slots.begin(), f.slots.end(), [&](const SlotDef& d) { return d.name == sv.name && d.multi; }));
            sv_pick_ = -1;
        } else if (k == "folder") {
            std::string p = NormPath(t);
            if (!p.empty() && p.back() != '\\') p += '\\';
            r.rows.push_back({kNullId, p});
            r.ok = !p.empty();
        } else if (k == "script_name") {
            std::string s = BaseName(NormPath(t));
            if (EndsWith(s, ".pex") || EndsWith(s, ".psc")) s = s.substr(0, s.size() - 4);
            r.rows.push_back({kNullId, s});
            r.ok = !s.empty();
        } else if (k == "type") {
            Noun noun;
            if (!ParseNoun(SplitWs(Lower(t)), &noun)) {
                r.why = "\"" + t + "\" isn't a record type I know";
            } else if (hasPlugins && [&] {
                           std::vector<std::string> codes = SplitWs(ReplaceAll(noun.type, ",", " "));
                           return !std::all_of(codes.begin(), codes.end(), [&](const std::string& c) { return recordCodes.count(c) != 0; });
                       }()) {
                r.why = "no record type " + noun.type;
            } else {
                for (const auto& c : SplitWs(ReplaceAll(noun.type, ",", " "))) r.rows.push_back({kNullId, c});
                r.param = SplitWs(ReplaceAll(noun.type, ",", " "))[0];
                r.ok = true;
                r.noun = noun;
                r.summary = noun.type + (noun.labels.empty() ? "" : ": " + Join(noun.labels, "; "));
            }
        } else if (k == "filekind") {
            std::string w = CanonWord(Lower(t), true);
            if (fileKinds.count(w)) {
                r.rows.push_back({kNullId, fileKinds.at(w)});
                if (fileKinds.at(w) == "audio") r.rows.push_back({kNullId, "voice"});
                r.ok = true;
            }
        } else if (k == "format") {
            std::string lt = Lower(t);
            if (formats.count(lt)) {
                r.param = formats.at(lt);
                r.ok = true;
            } else {
                r.why = "unknown texture format " + t;
            }
        } else if (valueMaps.count(k)) {
            std::string lt = Lower(t);
            if (valueMaps.at(k).count(lt)) {
                r.param = valueMaps.at(k).at(lt);
                r.ok = true;
            } else {
                r.why = "\"" + t + "\" isn't a known " + k;
            }
        } else if (k == "game") {
            std::string lt = Lower(t);
            r.param = (lt == "le" || lt == "oldrim" || lt == "legendary") ? "le" : lt == "both" ? "both" : "se";
            r.ok = true;
        } else if (k == "number") {
            static const std::regex numRe("^([0-9]+(?:\\.[0-9]+)?)(k|m|kb|mb|gb|px|x)?$");
            std::smatch m;
            std::string lt = Lower(t);
            if (std::regex_match(lt, m, numRe)) {
                double v = std::stod(m[1].str());
                std::string suf = m[2].str();
                bool pixels = f.id.find("texture") != std::string::npos;
                if (suf == "k") v *= pixels ? 1024 : 1000;
                if (suf == "m") v *= 1000000;
                if (suf == "kb") v *= 1024;
                if (suf == "mb") v *= 1024 * 1024;
                if (suf == "gb") v *= 1024.0 * 1024 * 1024;
                r.numberValue = v;
                r.param = std::to_string(static_cast<int64_t>(v));
                r.ok = true;
            }
        } else {  // text, field
            r.param = t;
            r.rows.push_back({kNullId, t});
            r.ok = !t.empty();
        }
        if (!r.ok && r.why.empty()) r.why = "couldn't understand \"" + t + "\" as a " + k;
        if (sv.pick >= 0 && sv.pick < static_cast<int>(r.rows.size())) {
            auto row = r.rows[sv.pick];
            r.rows = {row};
            r.ambiguous = false;
            r.summary.clear();
        }
        if ((k == "text" || k == "field") && r.rows.empty()) r.rows.push_back({kNullId, t});
        if (r.param.empty() && !r.rows.empty()) r.param = r.rows[0].second;
        return r;
    }

    // ------------------------------------------------------------ run

    std::string Interpreted(const Family& f, const std::vector<SlotValue>& slots, const std::vector<std::string>& opts) const {
        std::string s = f.title;
        for (const auto& sd : f.slots) {
            std::string val;
            for (const auto& v : slots)
                if (v.name == sd.name) val = v.text;
            std::string key = "{" + sd.name + "}";
            if (val.empty() && sd.kind == "type") {
                s = ReplaceAll(s, key, "records");
            } else if (val.empty()) {
                s = ReplaceAll(s, key + " ", "");
                s = ReplaceAll(s, " " + key, "");
                s = ReplaceAll(s, key, "");
            } else {
                s = ReplaceAll(s, key, sd.kind == "type" || sd.kind == "filekind" || sd.kind == "number" ? val : "\"" + val + "\"");
            }
        }
        std::vector<std::string> extra;
        for (const auto& o : opts) {
            std::string scopeText;
            for (const auto& v : slots)
                if ((o == "in_plugin" && v.name == "plugin" && !f.Supports("x_plugin_slot")) || (o == "in_folder" && v.name == "folder") ||
                    (o == "in_archive" && v.name == "archive"))
                    scopeText = v.text;
            if (o == "count" && f.detail) continue;
            if (o == "count") extra.push_back("how many");
            else if (o == "in_plugin" || o == "in_folder" || o == "in_archive") extra.push_back("in " + scopeText);
            else extra.push_back(ReplaceAll(o, "_", " "));
        }
        if (!extra.empty()) s += " (" + Join(extra, ", ") + ")";
        return s;
    }

    // The noun's parts as temp rows: s_kw(id keyword, txt group), s_race(id race, txt group),
    // s_sex(id), s_name(txt); typeFilter is the matching clause for {typefilter}.
    std::string typeFilter;
    void FillNoun(const Noun& noun) {
        typeFilter = "(f.type IN (SELECT txt FROM s_type)";
        for (size_t g = 0; g < noun.kwGroups.size(); ++g) {
            std::string grp = "k" + std::to_string(g);
            for (const auto& kw : noun.kwGroups[g]) {
                sqlite3_stmt* st = nullptr;
                if (sqlite3_prepare_v2(db, "INSERT INTO s_kw SELECT form_key, ?2 FROM forms WHERE type = 'KYWD' AND edid = ?1", -1, &st,
                                       nullptr) == SQLITE_OK) {
                    sqlite3_bind_text(st, 1, kw.c_str(), -1, SQLITE_TRANSIENT);
                    sqlite3_bind_text(st, 2, grp.c_str(), -1, SQLITE_TRANSIENT);
                    sqlite3_step(st);
                    sqlite3_finalize(st);
                }
            }
            typeFilter += " AND EXISTS(SELECT 1 FROM t_form_refs kr WHERE kr.form_id = f.id AND "
                          "kr.ref_key IN (SELECT id FROM s_kw WHERE txt = '" + grp + "'))";
        }
        for (size_t g = 0; g < noun.raceGroups.size(); ++g) {
            std::string grp = "r" + std::to_string(g);
            for (int64_t id : noun.raceGroups[g]) Exec("INSERT INTO s_race VALUES(" + std::to_string(id) + ", '" + grp + "')");
            typeFilter += " AND EXISTS(SELECT 1 FROM \"" + npcTable + "\" rn WHERE rn.id = f.id AND "
                          "rn.rnam IN (SELECT id FROM s_race WHERE txt = '" + grp + "'))";
        }
        if (!noun.sex.empty()) {
            Exec("INSERT INTO s_sex VALUES(" + std::to_string(atoi(noun.sex.c_str())) + ", NULL)");
            typeFilter += " AND EXISTS(SELECT 1 FROM \"" + npcTable + "\" sx WHERE sx.id = f.id AND "
                          "(sx.acbs_flags & 1) = (SELECT id FROM s_sex))";
        }
        if (!noun.names.empty()) {
            for (const auto& nm : noun.names) {
                sqlite3_stmt* st = nullptr;
                if (sqlite3_prepare_v2(db, "INSERT INTO s_name VALUES(NULL, ?1)", -1, &st, nullptr) == SQLITE_OK) {
                    sqlite3_bind_text(st, 1, nm.c_str(), -1, SQLITE_TRANSIENT);
                    sqlite3_step(st);
                    sqlite3_finalize(st);
                }
            }
            typeFilter += " AND EXISTS(SELECT 1 FROM s_name sn WHERE f.edid LIKE '%' || sn.txt || '%' OR EXISTS(SELECT 1 FROM "
                          "form_names nm WHERE nm.form_key = f.form_key AND nm.plugin_no = f.plugin_no AND (' ' || nm.name) LIKE "
                          "'% ' || sn.txt || '%'))";
        }
        typeFilter += ")";
    }

    // Where a value lives for these types: "(f.flags & 4) <> 0 OR EXISTS(... spit_flags & 131072 ...)".
    std::string valueWhere;
    std::string ValueCondition(const Resolved& type, const std::string& value, std::string* why) {
        valueWhere.clear();
        std::vector<std::string> conds, where;
        std::string v = Trim(value);
        for (const auto& row : type.rows) {
            const std::string& rt = row.second;
            for (const auto& m : Rows("SELECT bit FROM record_flags_v WHERE record_type = ?1 AND label = ?2 COLLATE NOCASE", {rt, v})) {
                conds.push_back("(f.type = '" + rt + "' AND (f.flags & " + std::to_string(1LL << atoi(m[0].c_str())) + ") <> 0)");
                where.push_back(rt + " record header flag bit " + m[0]);
            }
            auto fields = Rows("SELECT coalesce(t.data_table, t.table_name), t.kind, c.column_name, c.path, 'flag', v.bit FROM st_tables t JOIN st_columns c ON "
                               "c.table_name = t.table_name JOIN ut_flag_kinds k ON k.kind_name = c.flag_kind JOIN ut_flag_values v ON "
                               "v.fk_kind = k.id WHERE t.record_type = ?1 AND v.label = ?2 COLLATE NOCASE UNION ALL "
                               "SELECT coalesce(t.data_table, t.table_name), t.kind, c.column_name, c.path, 'enum', v.position FROM st_tables t JOIN st_columns c ON "
                               "c.table_name = t.table_name JOIN ut_enum_kinds k ON k.kind_name = c.enum_kind JOIN ut_enum_values v ON "
                               "v.fk_kind = k.id WHERE t.record_type = ?1 AND v.label = ?2 COLLATE NOCASE",
                               {rt, v});
            for (const auto& fld : fields) {
                std::string col = "x.\"" + fld[2] + "\"";
                std::string test = fld[4] == "flag" ? "(" + col + " & " + std::to_string(1LL << atoi(fld[5].c_str())) + ") <> 0"
                                                    : col + " = " + fld[5];
                conds.push_back("(f.type = '" + rt + "' AND EXISTS(SELECT 1 FROM \"" + fld[0] + "\" x WHERE x." + (fld[1] == "child" ? "form_id" : "id") + " = f.id AND " + test + "))");
                where.push_back(fld[3] + (fld[4] == "flag" ? " flag bit " : " = ") + fld[5]);
            }
        }
        if (conds.empty()) {
            std::vector<std::string> types;
            for (const auto& row : type.rows) types.push_back(row.second);
            *why = "No flag or value \"" + v + "\" in any " + Join(types, "/") + " field. To see the ones there are: flags of " +
                   types[0];
            return "";
        }
        valueWhere = "\"" + v + "\" is " + Join(where, ", or ");
        return Join(conds, " OR ");
    }

    std::string BuildSql(const Family& f, const std::vector<std::string>& opts, std::string* order) const {
        std::string sql = f.sql;
        for (const auto& o : opts) {
            auto it = f.options.find(o);
            if (it != f.options.end() && !it->second.sql.empty()) sql = it->second.sql;
        }
        std::set<std::string> dropped;
        std::string optFrag;
        *order = f.order;
        for (const auto& o : opts) {
            auto it = f.options.find(o);
            if (it == f.options.end()) continue;
            for (const auto& d : it->second.drop) dropped.insert(d);
            if (!it->second.fragment.empty()) optFrag += " " + it->second.fragment;
            if (!it->second.order.empty()) *order = it->second.order;
        }
        std::string def;
        for (const auto& [k, v] : f.defaults)
            if (!dropped.count(k)) def += " " + v;
        sql = ReplaceAll(sql, "{defaults}", def);
        sql = ReplaceAll(sql, "{opts}", optFrag);
        sql = ReplaceAll(sql, "{order}", *order);
        sql = ReplaceAll(sql, "{typefilter}", typeFilter.empty() ? "(f.type IN (SELECT txt FROM s_type))" : typeFilter);
        return sql;
    }

    bool FillTemps(const Family& f, const std::vector<SlotValue>& slots, std::map<std::string, Resolved>* res, Answer* a) {
        authorizing = false;
        typeFilter.clear();
        for (const auto& t : tempTables) Exec("DELETE FROM " + t);
        std::vector<std::string> summaries;
        for (const auto& sv : slots) {
            Resolved r = ResolveSlot(f, sv);
            if (!r.ok) {
                a->kind = Answer::Kind::Unknown;
                a->message = r.why;
                return false;
            }
            if (r.ambiguous) {
                a->kind = Answer::Kind::Ask;
                a->message = r.summary + ". Which one?";
                for (size_t i = 0; i < r.labels.size(); ++i) {
                    a->choices.push_back(r.labels[i]);
                    Interpretation in = a->interp;
                    for (auto& s : in.slots)
                        if (s.name == sv.name) s.pick = static_cast<int>(i), s.text = sv.text;
                    a->choiceInterps.push_back(in);
                }
                return false;
            }
            if (!r.summary.empty()) summaries.push_back(r.summary);
            if (!r.alternatives.empty() && a->choices.empty()) {
                for (size_t i = 0; i < r.alternatives.size(); ++i) {
                    a->choices.push_back(r.alternatives[i]);
                    Interpretation in = a->interp;
                    for (auto& s2 : in.slots)
                        if (s2.name == sv.name) s2.pick = static_cast<int>(i);
                    a->choiceInterps.push_back(in);
                }
            }
            std::string table = "s_" + sv.name;
            if (sv.kind == "type") FillNoun(r.noun);
            if (sv.name == "archive" ||
                std::any_of(a->interp.options.begin(), a->interp.options.end(), [](const std::string& o) { return o == "in_archive"; })) {
                // archives as files rows, for in_archive
                if (sv.kind == "archive" || sv.name == "archive")
                    for (const auto& row : r.rows)
                        if (row.first != kNullId)
                            Exec("INSERT INTO s_archive_files SELECT file_id, NULL FROM files WHERE path_id = " + std::to_string(row.first));
            }
            sqlite3_stmt* st = nullptr;
            if (sqlite3_prepare_v2(db, ("INSERT INTO " + table + " VALUES(?1, ?2)").c_str(), -1, &st, nullptr) == SQLITE_OK) {
                for (const auto& row : r.rows) {
                    if (row.first == kNullId) sqlite3_bind_null(st, 1);
                    else sqlite3_bind_int64(st, 1, row.first);
                    sqlite3_bind_text(st, 2, row.second.c_str(), -1, SQLITE_TRANSIENT);
                    sqlite3_step(st);
                    sqlite3_reset(st);
                }
                sqlite3_finalize(st);
            }
            (*res)[sv.name] = r;
        }
        a->resolved = Join(summaries, "; ");
        return true;
    }

    void BindParams(sqlite3_stmt* st, const std::map<std::string, Resolved>& res) {
        for (int i = 1; i <= sqlite3_bind_parameter_count(st); ++i) {
            const char* nm = sqlite3_bind_parameter_name(st, i);
            if (!nm) continue;
            std::string name = nm + 1;
            auto it = res.find(name);
            if (it == res.end()) {
                sqlite3_bind_null(st, i);
                continue;
            }
            const Resolved& r = it->second;
            if (r.numberValue != 0 || name == "number") sqlite3_bind_double(st, i, r.numberValue);
            else sqlite3_bind_text(st, i, r.param.c_str(), -1, SQLITE_TRANSIENT);
        }
    }

    // Runs sql, keeps rows [offset, offset+page), counts all.
    bool RunPaged(const std::string& sql, const std::map<std::string, Resolved>& res, int64_t offset, int64_t page, Answer* a) {
        sqlite3_stmt* st = nullptr;
        authorizing = true;
        deadline = NowMs() + 120000;
        int rc = sqlite3_prepare_v2(db, FixNames(sql).c_str(), -1, &st, nullptr);
        if (rc != SQLITE_OK) {
            authorizing = false;
            a->kind = Answer::Kind::Error;
            a->message = std::string("query failed: ") + sqlite3_errmsg(db);
            return false;
        }
        BindParams(st, res);
        int cols = sqlite3_column_count(st);
        a->table.columns.clear();
        a->table.numeric.assign(cols, true);
        for (int c = 0; c < cols; ++c) a->table.columns.push_back(sqlite3_column_name(st, c));
        int64_t n = 0;
        std::vector<bool> sawText(cols, false);
        while ((rc = sqlite3_step(st)) == SQLITE_ROW) {
            if (n >= offset && (page <= 0 || n < offset + page)) {
                std::vector<std::string> row;
                for (int c = 0; c < cols; ++c) {
                    int type = sqlite3_column_type(st, c);
                    const char* t = reinterpret_cast<const char*>(sqlite3_column_text(st, c));
                    if (type == SQLITE_TEXT || type == SQLITE_BLOB) sawText[c] = true;
                    if (type == SQLITE_FLOAT) {
                        double d = sqlite3_column_double(st, c);
                        char b[64];
                        snprintf(b, sizeof b, "%g", d);
                        row.push_back(b);
                    } else {
                        row.push_back(t ? t : "");
                    }
                }
                a->table.rows.push_back(row);
            }
            ++n;
        }
        authorizing = false;
        deadline = 0;
        sqlite3_finalize(st);
        for (int c = 0; c < cols; ++c) a->table.numeric[c] = !sawText[c];
        if (rc != SQLITE_DONE) {
            a->kind = Answer::Kind::Error;
            a->message = rc == SQLITE_INTERRUPT ? "the query took longer than 2 minutes and was stopped" : std::string("query failed: ") + sqlite3_errmsg(db);
            return false;
        }
        a->total = n;
        a->offset = offset;
        return true;
    }

    // A family's note describes its rows; with none, its note_none (when it has one) says what that means instead.
    Answer RunInterp(const Interpretation& in, int64_t offset, int64_t page) {
        Answer a = RunInterpRows(in, offset, page);
        if (a.kind == Answer::Kind::Rows && a.total == 0)
            if (const Family* f = Find(in.family); f && !f->noteNone.empty()) a.note = f->noteNone;
        return a;
    }

    Answer RunInterpRows(const Interpretation& in, int64_t offset, int64_t page) {
        Answer a;
        a.interp = in;
        int64_t t0 = NowMs();
        if (in.family == "x_field") {
            forcedPick = in.slots.empty() ? -1 : in.slots[0].pick;
            const bool answered = !in.slots.empty() && AnyFieldQuestion(in.slots[0].text, offset, page, &a);
            forcedPick = -1;
            if (!answered) {
                a.kind = Answer::Kind::Unknown;
                a.message = "I can't answer that field question any more.";
            }
            a.interp = in;
            a.ms = static_cast<double>(NowMs() - t0);
            return a;
        }
        const Family* f = Find(in.family);
        if (!f) {
            a.message = "unknown family " + in.family;
            return a;
        }
        if (!Available(*f)) {
            a.kind = Answer::Kind::Unknown;
            a.message = f->db == "assets"  ? "That needs an asset database: skqe build-assets, then skqe db use <assets.db>."
                        : f->db == "plugins" ? "That needs a plugin database: skqe build-db, then skqe db use <plugins.db>."
                                             : "That needs both databases: skqe db use <plugins.db> <assets.db>.";
            return a;
        }
        a.interpreted = Interpreted(*f, in.slots, in.options);
        a.note = f->note;
        a.unit = f->unit;
        if (!f->requiresSql.empty() && Scalar(f->requiresSql, {}).empty()) {
            a.kind = Answer::Kind::Info;
            a.message = f->requiresMsg;
            return a;
        }
        std::map<std::string, Resolved> res;
        if (!FillTemps(*f, in.slots, &res, &a)) return a;
        if (f->handler == "value_filter") {
            std::string why;
            std::string cond = ValueCondition(res["type"], res["text"].param, &why);
            if (cond.empty()) {
                a.kind = Answer::Kind::Unknown;
                a.message = why;
                return a;
            }
            std::string order;
            std::string sql = ReplaceAll(BuildSql(*f, in.options, &order), "{valuecond}", cond);
            a.sql = sql;
            a.resolved += std::string(a.resolved.empty() ? "" : "; ") + valueWhere;
            bool cnt = std::find(in.options.begin(), in.options.end(), "count") != in.options.end();
            if (cnt) {
                Answer tmp;
                if (!RunPaged("SELECT count(*) FROM (" + sql + ")", res, 0, 1, &tmp)) return tmp;
                a.kind = Answer::Kind::Info;
                a.countValue = tmp.table.rows.empty() ? 0 : std::atoll(tmp.table.rows[0][0].c_str());
                a.message = Grouped(a.countValue) + " records";
                return a;
            }
            if (!RunPaged(sql, res, offset, page, &a)) return a;
            a.kind = Answer::Kind::Rows;
            a.ms = static_cast<double>(NowMs() - t0);
            return a;
        }
        if (!f->handler.empty()) {
            RunHandler(*f, res, offset, page, &a);
            a.ms = static_cast<double>(NowMs() - t0);
            return a;
        }
        std::string order;
        std::string sql = BuildSql(*f, in.options, &order);
        bool count = std::find(in.options.begin(), in.options.end(), "count") != in.options.end() && !f->detail;
        if (count && !f->detail) {
            std::string csql = "SELECT " + f->count + " FROM (" + ReplaceAll(sql, order, "") + ")";
            Answer tmp;
            if (!RunPaged(csql, res, 0, 1, &tmp)) {
                a.kind = tmp.kind;
                a.message = tmp.message;
                return a;
            }
            a.kind = Answer::Kind::Info;
            a.countValue = tmp.table.rows.empty() ? 0 : std::atoll(tmp.table.rows[0][0].c_str());
            a.message = Grouped(a.countValue) + " " + (f->unit.empty() ? "rows" : f->unit);
            a.sql = csql;
            a.ms = static_cast<double>(NowMs() - t0);
            return a;
        }
        a.sql = sql;
        if (f->detail) {
            if (!RunPaged(sql, res, 0, 0, &a)) return a;
            a.kind = Answer::Kind::Detail;
            Table pane;
            pane.columns = {"Property", "Value"};
            if (!a.table.rows.empty())
                for (size_t c = 0; c < a.table.columns.size(); ++c)
                    pane.rows.push_back({a.table.columns[c], a.table.rows[0][c]});
            a.total = static_cast<int64_t>(a.table.rows.size());
            if (a.table.rows.empty()) {
                a.kind = Answer::Kind::Unknown;
                a.message = "nothing found (the game may not load any copy of it)";
                return a;
            }
            a.table = pane;
            a.table.numeric = {false, false};
            for (const auto& e : f->extra) {
                Answer x;
                if (!RunPaged(e.sql, res, 0, 0, &x)) continue;
                Table t;
                t.columns = {e.title, ""};
                for (auto& r : x.table.rows) t.rows.push_back({r.size() > 0 ? r[0] : "", r.size() > 1 ? r[1] : ""});
                t.numeric = {false, false};
                a.sections.push_back({e.title, t});
            }
            a.ms = static_cast<double>(NowMs() - t0);
            return a;
        }
        if (!RunPaged(sql, res, offset, page, &a)) return a;
        a.kind = Answer::Kind::Rows;
        if (!hasNameIndex && sql.find("form_names") != std::string::npos)
            a.note += std::string(a.note.empty() ? "" : " ") +
                      "(Names are left out: this database was built before skqe indexed them. A new build-db fills them in.)";
        a.ms = static_cast<double>(NowMs() - t0);
        return a;
    }

    const Family* Find(const std::string& id) const {
        for (const auto& f : families)
            if (f.id == id) return &f;
        return nullptr;
    }

    // ------------------------------------------------------------ handlers

    std::map<int64_t, std::string> nameCache;
    std::string FormName(int64_t key) {
        auto it = nameCache.find(key);
        if (it != nameCache.end()) return it->second;
        auto rows = Rows("SELECT (SELECT name FROM plugins WHERE plugin_no = ?1 >> 24) || ':' || printf('%06X', ?1 & 16777215), "
                         "(SELECT edid FROM forms WHERE form_key = ?1 AND is_winner) ",
                         {std::to_string(key)});
        std::string s = rows.empty() ? std::to_string(key) : rows[0][0] + (rows[0][1].empty() ? "" : " " + rows[0][1]);
        nameCache[key] = s;
        return s;
    }

    struct Col {
        std::string table, name, path, kind, desc;
        std::string phys;    // the physical table (st_tables.data_table) that holds the rows
        bool child = false;  // a child table: keyed by (form_id, idx); a type table by id
    };
    std::vector<Col> ColumnsOf(const std::string& type, bool children) {
        std::vector<Col> out;
        auto rows = Rows("SELECT c.table_name, c.column_name, coalesce(c.path, ''), coalesce(c.kind, ''), coalesce(c.description, ''), t.kind, "
                         "coalesce(t.data_table, t.table_name) FROM st_tables t JOIN st_columns c ON c.table_name = t.table_name WHERE t.record_type = ?1 AND t.kind IN "
                         "('type', 'child') ORDER BY t.kind = 'child', t.table_name, c.position",
                         {type});
        for (const auto& r : rows) {
            if (!children && r[5] == "child") continue;
            out.push_back({r[0], r[1], r[2], r[3], r[4], r[6], r[5] == "child"});
        }
        return out;
    }

    std::string Display(const Col& c, sqlite3_stmt* st, int i) {
        int type = sqlite3_column_type(st, i);
        if (type == SQLITE_NULL) return "";
        if (c.kind == "formid" && type == SQLITE_INTEGER) {
            int64_t v = sqlite3_column_int64(st, i);
            return v ? FormName(v) : "NULL";
        }
        if (c.kind == "uint64" && type == SQLITE_TEXT) {  // stored with leading zeros to 20 digits
            std::string s = reinterpret_cast<const char*>(sqlite3_column_text(st, i));
            size_t z = s.find_first_not_of('0');
            return z == std::string::npos ? "0" : s.substr(z);
        }
        if (c.kind == "flags" && type == SQLITE_INTEGER) {
            char b[32];
            snprintf(b, sizeof b, "0x%llX", static_cast<unsigned long long>(sqlite3_column_int64(st, i)));
            return b;
        }
        if (type == SQLITE_BLOB) {
            const unsigned char* p = static_cast<const unsigned char*>(sqlite3_column_blob(st, i));
            int n = sqlite3_column_bytes(st, i);
            std::string s;
            char b[4];
            for (int k = 0; k < n && k < 32; ++k) snprintf(b, sizeof b, "%02X", p[k]), s += b;
            return s + (n > 32 ? "..." : "");
        }
        if (type == SQLITE_FLOAT) {
            char b[64];
            snprintf(b, sizeof b, "%g", sqlite3_column_double(st, i));
            return b;
        }
        const char* t = reinterpret_cast<const char*>(sqlite3_column_text(st, i));
        return t ? t : "";
    }

    // property -> value for one copy of a record (type table + child tables)
    // A record copy's fields as (label, shown value). compared: only what `skqe export --conflicts` compares, so
    // a sub-field named unknown or unused (CRDT.unknown1) is left out.
    std::vector<std::pair<std::string, std::string>> CopyFields(const std::string& type, int64_t id, bool compared = false) {
        auto unknownName = [](const std::string& label) {
            const size_t sep = label.find_first_of(".[");  // the signature itself is never such a name
            const std::string n = Lower(sep == std::string::npos ? std::string() : label.substr(sep));
            return n.find("unknown") != std::string::npos || n.find("unused") != std::string::npos;
        };
        std::vector<std::pair<std::string, std::string>> out;
        auto cols = ColumnsOf(type, true);
        std::map<std::string, std::vector<Col>> byTable;
        std::vector<std::string> order;
        for (const auto& c : cols) {
            if (!byTable.count(c.table)) order.push_back(c.table);
            byTable[c.table].push_back(c);
        }
        bool first = true;
        for (const auto& t : order) {
            const auto& tc = byTable[t];
            bool child = !first;
            std::string sql = "SELECT * FROM \"" + tc[0].phys + "\" WHERE " + (child ? "form_id" : "id") + " = ?1";
            if (child) sql += " ORDER BY idx";
            first = false;
            sqlite3_stmt* st = nullptr;
            if (sqlite3_prepare_v2(db, sql.c_str(), -1, &st, nullptr) != SQLITE_OK) continue;
            sqlite3_bind_int64(st, 1, id);
            std::map<std::string, Col> colByName;
            for (const auto& c : tc) colByName[c.name] = c;
            int row = 0;
            while (sqlite3_step(st) == SQLITE_ROW) {
                std::vector<std::string> parts;
                for (int i = 0; i < sqlite3_column_count(st); ++i) {
                    std::string nm = sqlite3_column_name(st, i);
                    if (nm == "form_key" || nm == "plugin_no" || nm == "idx" || nm == "id" || nm == "form_id") continue;
                    Col c = colByName.count(nm) ? colByName[nm] : Col{t, nm, nm, "", ""};
                    std::string v = Display(c, st, i);
                    if (v.empty()) continue;
                    std::string label = c.path.empty() ? c.name : c.path;
                    if (compared && unknownName(label.find_first_of(".[") == std::string::npos ? "." + label : label)) continue;
                    if (!child) out.push_back({label, v});
                    else {
                        size_t dot = label.find('.');
                        parts.push_back((dot == std::string::npos ? label : label.substr(dot + 1)) + "=" + v);
                    }
                }
                if (child && !parts.empty()) {
                    std::string sig = tc.empty() ? t : tc.back().path.substr(0, tc.back().path.find_first_of(".["));
                    for (const auto& c : tc)
                        if (!c.path.empty()) {
                            sig = c.path.substr(0, c.path.find_first_of(".["));
                            break;
                        }
                    out.push_back({sig + "[" + std::to_string(row) + "]", Join(parts, ", ")});
                }
                ++row;
            }
            sqlite3_finalize(st);
        }
        return out;
    }

    void RunHandler(const Family& f, std::map<std::string, Resolved>& res, int64_t offset, int64_t page, Answer* a) {
        a->table = Table{};
        if (f.handler == "fields_of_type") {
            std::string type = res["type"].param;
            auto cols = ColumnsOf(type, true);
            a->table.columns = {"table", "column", "field (xEdit path)", "kind", "description"};
            int64_t n = 0;
            for (const auto& c : cols) {
                if (c.kind == "key") continue;
                if (n >= offset && n < offset + page) a->table.rows.push_back({c.table, c.name, c.path, c.kind, c.desc});
                ++n;
            }
            a->table.numeric.assign(5, false);
            a->total = n;
            a->offset = offset;
            a->kind = n ? Answer::Kind::Rows : Answer::Kind::Unknown;
            if (!n) a->message = "no fields known for " + type;
            return;
        }
        int64_t key = res["form"].rows.empty() ? 0 : res["form"].rows[0].first;
        std::string type = Scalar("SELECT type FROM forms WHERE form_key = ?1 LIMIT 1", {std::to_string(key)});
        auto copies = Rows("SELECT f.plugin_no, p.name, f.is_winner, f.id FROM forms f JOIN plugins p ON p.plugin_no = f.plugin_no WHERE "
                           "f.form_key = ?1 ORDER BY p.load_order IS NULL, p.load_order, f.id",
                           {std::to_string(key)});
        if (copies.empty()) {
            a->kind = Answer::Kind::Unknown;
            a->message = "no such record";
            return;
        }
        if (f.handler == "record_detail") {
            int64_t winner = std::atoll(copies.back()[3].c_str());
            std::string winnerName = copies.back()[1];
            for (const auto& c : copies)
                if (c[2] == "1") winner = std::atoll(c[3].c_str()), winnerName = c[1];
            a->kind = Answer::Kind::Detail;
            a->table.columns = {"Field", "Value"};
            a->table.rows.push_back({"Form", FormName(key)});
            a->table.rows.push_back({"Type", type});
            a->table.rows.push_back({"Winning copy", winnerName});
            a->table.rows.push_back({"Copies", std::to_string(copies.size())});
            for (auto& [k, v] : CopyFields(type, winner)) a->table.rows.push_back({k, v});
            a->table.numeric = {false, false};
            a->total = static_cast<int64_t>(a->table.rows.size());
            return;
        }
        if (f.handler == "record_compare") {
            if (copies.size() < 2) {
                a->kind = Answer::Kind::Info;
                a->message = "Only " + copies[0][1] + " has this record, so there is nothing to compare.";
                return;
            }
            std::vector<std::map<std::string, std::string>> vals;
            std::vector<std::string> props;
            std::set<std::string> seen;
            for (const auto& c : copies) {
                std::map<std::string, std::string> m;
                for (auto& [k, v] : CopyFields(type, std::atoll(c[3].c_str()), true)) {
                    m[k] = v;
                    if (seen.insert(k).second) props.push_back(k);
                }
                vals.push_back(m);
            }
            a->table.columns = {"field"};
            for (const auto& c : copies) a->table.columns.push_back(c[1] + (c[2] == "1" ? " (wins)" : ""));
            int64_t n = 0;
            for (const auto& p : props) {
                std::set<std::string> distinct;
                for (auto& m : vals) distinct.insert(m.count(p) ? m[p] : "");
                if (distinct.size() < 2) continue;
                if (n >= offset && (page <= 0 || n < offset + page)) {  // page 0: every row, as the SQL families
                    std::vector<std::string> row = {p};
                    for (auto& m : vals) row.push_back(m.count(p) ? m[p] : "");
                    a->table.rows.push_back(row);
                }
                ++n;
            }
            a->table.numeric.assign(a->table.columns.size(), false);
            a->total = n;
            a->offset = offset;
            a->kind = Answer::Kind::Rows;
            if (!n) {
                a->kind = Answer::Kind::Info;
                a->message = "All " + std::to_string(copies.size()) + " copies have the same values in every field skqe compares.";
            }
            return;
        }
        if (f.handler == "record_field") {
            std::string want = Lower(res["field"].param);
            std::vector<std::string> wantWords = SplitWs(ReplaceAll(ReplaceAll(want, "_", " "), ".", " "));
            auto cols = ColumnsOf(type, true);
            double bestScore = 0;
            std::vector<Col> best;
            for (const auto& c : cols) {
                if (c.kind == "key") continue;
                std::string hay = Lower(c.path + " " + c.name + " " + c.desc);
                for (char& ch : hay)
                    if (ch == '_' || ch == '.' || ch == '[' || ch == ']' || ch == '(' || ch == ')') ch = ' ';
                std::vector<std::string> hw = SplitWs(hay);
                double s = 0;
                for (const auto& w : wantWords) {
                    std::string cw = w;
                    if (cw.size() > 3 && cw.back() == 's') cw.pop_back();
                    for (const auto& h : hw) {
                        std::string ch = h;
                        if (ch.size() > 3 && ch.back() == 's') ch.pop_back();
                        if (ch == cw) {
                            s += 1;
                            break;
                        }
                    }
                }
                std::string tail = Lower(c.path.substr(c.path.find_last_of('.') == std::string::npos ? 0 : c.path.find_last_of('.') + 1));
                if (tail == want || Lower(c.path) == want || Lower(c.name) == want) s += 1.5;
                if (s > bestScore) bestScore = s, best = {c};
                else if (s == bestScore && s > 0) best.push_back(c);
            }
            if (bestScore <= 0) {
                a->kind = Answer::Kind::Unknown;
                a->message = "A " + type + " record has no field like \"" + want + "\". Try: fields of " + type;
                return;
            }
            if (best.size() > 4) best.resize(4);
            a->table.columns = {"plugin", "wins", "field", "value"};
            for (const auto& c : copies) {
                int64_t fid = std::atoll(c[3].c_str());
                for (const auto& col : best) {
                    std::string sql = "SELECT \"" + col.name + "\" FROM \"" + col.phys + "\" WHERE " + (col.child ? "form_id" : "id") + " = ?1";
                    sqlite3_stmt* st = nullptr;
                    if (sqlite3_prepare_v2(db, sql.c_str(), -1, &st, nullptr) != SQLITE_OK) continue;
                    sqlite3_bind_int64(st, 1, fid);
                    std::vector<std::string> vals;
                    while (sqlite3_step(st) == SQLITE_ROW) vals.push_back(Display(col, st, 0));
                    sqlite3_finalize(st);
                    a->table.rows.push_back({c[1], c[2] == "1" ? "Yes" : "", col.path.empty() ? col.name : col.path, Join(vals, "; ")});
                }
            }
            a->table.numeric.assign(4, false);
            a->total = static_cast<int64_t>(a->table.rows.size());
            a->kind = Answer::Kind::Rows;
            return;
        }
    }

    // ------------------------------------------------------------ field words
    // teach inventory = field:CNTO. A field word means a repeating subrecord, resolved per record type
    // through the data dictionary: the child table st_tables(kind child, record_type, subrecord = CNTO),
    // its formid column = what an entry holds, its "count" int column = the quantity.
    //
    // Questions (see FieldQuestion):
    //   how many female npcs from X.esm have a weapon in their inventory   records with an entry whose item matches
    //   how many arrows are in Nazeem's inventory                          SUM(count) of the matching entries
    //   what's in Nazeem's inventory                                       the entries
    //   "from X.esm" = records X adds (form_key >> 24 = X's plugin_no), "in X.esm" = also its overrides;
    //   always the winning copy of a record.
    //
    // Leveled lists. An entry whose item is an LVLI is followed. The math, per list L at player level PL:
    //   none   = LVLD / 100 (chance none); when LVLG names a global, that global's value / 100.
    //   usable = the entries with level <= PL.
    //   Without flag 1 ("calculate from all levels <= PC level") only the usable entries at the highest level
    //   that is <= PL stay; with flag 4 ("use all") every usable entry stays and is given, otherwise the
    //   game picks one of the kept entries, each equally likely: w = 1 / kept.
    //   One roll gives entry e with p(e) = (1 - none) * w ("use all": w = 1).
    //   An entry reached with R rolls is reached at least once with step = 1 - (1 - p(e))^R.
    //   R is the CNTO count for a list held directly (N rolls); for a list inside a list it is the entry's
    //   count when the outer list has flag 2 ("calculate for each item in count"), else 1 roll (and the
    //   count multiplies the quantity instead). An item entry gives `count` copies.
    //   A path's chance is the product of its steps along the way; an item reached by several paths gets the
    //   SUM of the path chances (exact for branches of one roll; across rolls the expected count, can pass 100%).
    //   Default (no "at level N"): every entry of every list is listed; each path carries the level it first
    //   appears at (the highest LVLO level along it) and its chance worked at that level. Lists are followed to
    //   depth 12; a list already on the path is not entered again (cycle).
    //   Not modelled: templates (an NPC using a template's inventory), special-loot flag 8.
    std::map<std::string, std::vector<std::string>> fieldWords;  // TypeKey(word) -> its codes (subrecord, SUB.field, SUB.field[i], TYPE:SUB)
    std::map<std::string, std::string> fieldWordText;           // TypeKey(word) -> as taught

    bool TeachField(const std::string& lhs, std::string code, std::string* message) {
        static const std::regex shape("^(?:[A-Za-z0-9_]{4}:)?[A-Za-z0-9]{4}(\\.[A-Za-z0-9_]+)?(\\[[^\\]]+\\])?$");
        if (!std::regex_match(code, shape)) {
            *message = "field: is a 4-letter subrecord code (CNTO, KWDA, SPLO, SNAM...), SUB.name for a column (DNAM.health), "
                       "SUB.name[3] for one slot of an array, SUB.name[Flag name] for one flag, and TYPE: in front to limit it to one record type.";
            return true;
        }
        size_t at = code.find(':') != std::string::npos ? code.find(':') + 1 : 0;
        for (size_t i = 0; i < at; ++i) code[i] = static_cast<char>(toupper(static_cast<unsigned char>(code[i])));
        for (size_t i = at; i < at + 4; ++i) code[i] = static_cast<char>(toupper(static_cast<unsigned char>(code[i])));
        std::vector<std::string> tabs;
        if (hasPlugins) {
            if (code.size() == 4) {
                for (const auto& r : Rows("SELECT table_name FROM st_tables WHERE kind = 'child' AND subrecord = ?1 ORDER BY table_name", {code}))
                    tabs.push_back(r[0]);
            }
            if (tabs.empty())
                for (const auto& t : TypesForCode(code)) tabs.push_back(t);
            if (tabs.empty()) {
                *message = "No field " + code + " in this database (no child table and no column for it).";
                return true;
            }
        }
        std::vector<std::string> terms = SplitTerms(lhs), done;
        if (terms.empty()) {
            *message = "Nothing to teach: put the word(s) before the =.";
            return true;
        }
        for (const auto& t : terms) {
            RegisterFieldWord(t, code);
            TaughtSet("fields", t, Join(fieldWords[TypeKey(t)], "|"));
            done.push_back("\"" + t + "\" = field:" + code);
        }
        resolveCache.clear();
        SaveTaught();
        *message = "Learned:\n    " + Join(done, "\n    ");
        if (!tabs.empty()) *message += "\n  (" + Join(tabs, ", ") + ")";
        *message += "\n  (saved in " + ToUtf8(StateDir()) + "\\taught.json)";
        return true;
    }

    struct FieldTable {
        std::string table, entryCol, qtyCol;
        std::vector<std::string> extra;  // the entry's other int columns (a faction's rank)
        std::string sibling;             // an effect's EFIT table: magnitude, area, duration of the same idx
        std::string phys, sibPhys;       // the physical tables (st_tables.data_table) of table and sibling
    };
    std::map<std::string, std::pair<bool, FieldTable>> fieldTableCache;
    bool FieldTableFor(const std::string& type, const std::string& code, FieldTable* out) {
        const std::string key = type + "/" + code;
        auto it = fieldTableCache.find(key);
        if (it == fieldTableCache.end()) {
            FieldTable ft;
            bool ok = false;
            auto t = Rows("SELECT table_name, coalesce(data_table, table_name) FROM st_tables WHERE kind = 'child' AND record_type = ?1 AND subrecord = ?2", {type, code});
            if (!t.empty()) {
                ft.table = t[0][0];
                ft.phys = t[0][1];
                for (const auto& c : Rows("SELECT column_name, kind FROM st_columns WHERE table_name = ?1 ORDER BY position", {ft.table})) {
                    if (c[1] == "formid" && ft.entryCol.empty()) ft.entryCol = c[0];
                    if (c[1] == "int" && Lower(c[0]) == "count") ft.qtyCol = c[0];
                    else if (c[1] == "int" && c[0] != "idx") ft.extra.push_back(c[0]);
                }
                ok = !ft.entryCol.empty();
                if (ok && EndsWith(ft.table, "_efid")) {
                    ft.sibPhys = Scalar("SELECT coalesce(data_table, table_name) FROM st_tables WHERE table_name = ?1", {ft.table.substr(0, ft.table.size() - 5) + "_efit"});
                    if (!ft.sibPhys.empty()) ft.sibling = ft.table.substr(0, ft.table.size() - 5) + "_efit";
                }
            }
            it = fieldTableCache.insert({key, {ok, ft}}).first;
        }
        if (it->second.first) *out = it->second.second;
        return it->second.first;
    }
    std::set<std::string> TypesWithField(const std::string& code) {
        std::set<std::string> s;
        for (const auto& r : Rows("SELECT record_type FROM st_tables WHERE kind = 'child' AND subrecord = ?1", {code})) s.insert(r[0]);
        return s;
    }

    struct ItemInfo {
        std::string type;
        int64_t plugin = 0;
        int64_t id = 0;  // forms.id of the winning copy: the key of its rows in the physical tables
    };
    std::map<int64_t, ItemInfo> itemCache;
    const ItemInfo& Item(int64_t key) {
        auto it = itemCache.find(key);
        if (it != itemCache.end()) return it->second;
        ItemInfo ii;
        auto r = Rows("SELECT type, plugin_no, id FROM forms WHERE form_key = ?1 AND is_winner", {std::to_string(key)});
        if (!r.empty()) ii.type = r[0][0], ii.plugin = std::atoll(r[0][1].c_str()), ii.id = std::atoll(r[0][2].c_str());
        return itemCache.insert({key, ii}).first->second;
    }

    static bool IsLeveledType(const std::string& t) { return t == "LVLI" || t == "LVLN" || t == "LVSP"; }
    struct LvEntry {
        int64_t level, ref, count;
    };
    struct LvList {
        bool ok = false;
        double none = 0;
        int64_t flags = 0;
        std::vector<LvEntry> entries;
    };
    std::map<int64_t, LvList> lvCache;
    LvList& LvLoad(int64_t key) {
        auto it = lvCache.find(key);
        if (it != lvCache.end()) return it->second;
        LvList L;
        const ItemInfo ii = Item(key);
        if (IsLeveledType(ii.type)) {
            const std::string lt = Lower(ii.type);  // lvli / lvln / lvsp share one layout
            const std::string k = std::to_string(ii.id);
            auto h = Rows("SELECT lvld, lvlf, lvlg FROM t_" + lt + " WHERE id = ?1", {k});
            if (!h.empty()) {
                L.ok = true;
                L.none = std::min(100.0, std::max(0.0, atof(h[0][0].c_str())));
                L.flags = std::atoll(h[0][1].c_str());
                if (!h[0][2].empty() && h[0][2] != "0") {
                    auto g = Rows("SELECT g.fltv FROM t_glob g JOIN forms f ON f.id = g.id AND f.is_winner "
                                  "WHERE f.form_key = ?1",
                                  {h[0][2]});
                    if (!g.empty() && !g[0][0].empty()) L.none = std::min(100.0, std::max(0.0, atof(g[0][0].c_str())));
                }
                for (const auto& e : Rows("SELECT level, reference, count FROM t_" + lt + "_lvlo WHERE form_id = ?1 ORDER BY idx", {k}))
                    if (!e[1].empty() && e[1] != "0")
                        L.entries.push_back({std::atoll(e[0].c_str()), std::atoll(e[1].c_str()), std::max<int64_t>(1, std::atoll(e[2].c_str()))});
            }
        }
        return lvCache.insert({key, L}).first->second;
    }

    struct Reach {
        int64_t item;
        double chance, qty;
        int64_t level;              // the player level from which this path can appear: the highest LVLO level along it
        std::vector<int64_t> path;  // the lists on the way (empty = direct)
    };
    // level >= 0: chances at that player level. level < 0 (the default): every entry of every list is reached;
    // an entry's chance is worked at the player level where it first appears (pathLevel = the highest LVLO
    // level on the way down, including its own), where the list keeps it (flag 1 / use all / top level).
    // The expansion of one list, relative to reaching it (chance 1, quantity 1), memoized by (list, rolls, level,
    // pathLevel): a list reached from many places is walked once. A list already being walked is a cycle: cut.
    typedef std::tuple<int64_t, int64_t, int64_t, int64_t> LvKey;
    std::map<LvKey, std::vector<Reach>> lvMemo;
    std::set<LvKey> lvBusy;
    struct ItemFilter;
    const ItemFilter* lvFilter = nullptr;  // the question's item filter: leaves that don't match are not kept (memo is per question)
    const std::vector<Reach>& LvRel(int64_t list, int64_t rolls, int64_t level, int64_t pathLevel, int depth) {
        static const std::vector<Reach> kNone;
        const LvKey key{list, rolls, level, pathLevel};
        auto memo = lvMemo.find(key);
        if (memo != lvMemo.end()) return memo->second;
        if (depth >= 12 || lvBusy.count(key)) return kNone;
        const LvList L = LvLoad(list);  // a copy: the cache may grow below
        std::vector<Reach> out;
        if (L.ok) {
            lvBusy.insert(key);
            const bool allLevels = (L.flags & 1) != 0, each = (L.flags & 2) != 0, useAll = (L.flags & 4) != 0;
            auto keptAt = [&](int64_t pl) {
                std::vector<size_t> kept;
                int64_t top = -1;
                for (const auto& e : L.entries)
                    if (e.level <= pl) top = std::max(top, e.level);
                for (size_t i = 0; i < L.entries.size(); ++i)
                    if (L.entries[i].level <= pl && (allLevels || useAll || L.entries[i].level == top)) kept.push_back(i);
                return kept;
            };
            std::map<int64_t, std::vector<size_t>> keptByLevel;  // the kept entries at each player level asked about
            for (size_t i = 0; i < L.entries.size(); ++i) {
                const LvEntry& e = L.entries[i];
                const int64_t at = level >= 0 ? level : std::max(pathLevel, e.level);
                auto kb = keptByLevel.find(at);
                if (kb == keptByLevel.end()) kb = keptByLevel.insert({at, keptAt(at)}).first;
                const std::vector<size_t>& kept = kb->second;
                if (std::find(kept.begin(), kept.end(), i) == kept.end()) continue;
                const double w = useAll ? 1.0 : 1.0 / static_cast<double>(kept.size());
                const double p = (1.0 - L.none / 100.0) * w;
                const double step = 1.0 - std::pow(1.0 - p, static_cast<double>(std::max<int64_t>(1, rolls)));
                if (step <= 0) continue;
                const int64_t pl = std::max(pathLevel, e.level);
                if (IsLeveledType(Item(e.ref).type)) {
                    const double qf = each ? 1.0 : static_cast<double>(e.count);
                    const std::vector<Reach>& sub = LvRel(e.ref, each ? e.count : 1, level, pl, depth + 1);
                    for (const auto& r : sub) {
                        Reach x{r.item, step * r.chance, qf * r.qty, r.level, {}};
                        x.path.reserve(r.path.size() + 1);
                        x.path.push_back(list);
                        x.path.insert(x.path.end(), r.path.begin(), r.path.end());
                        out.push_back(std::move(x));
                    }
                } else if (!lvFilter || ItemMatches(*lvFilter, e.ref)) {
                    out.push_back({e.ref, step, static_cast<double>(e.count), pl, {list}});
                }
            }
            lvBusy.erase(key);
        }
        return lvMemo.insert({key, std::move(out)}).first->second;
    }

    struct ItemFilter {
        bool any = true;
        std::vector<std::string> types, names;
        std::vector<std::vector<std::string>> kwGroups;
    };
    std::map<int64_t, bool> itemMatchCache;
    bool ItemMatches(const ItemFilter& f, int64_t key) {
        if (f.any) return true;
        auto it = itemMatchCache.find(key);
        if (it != itemMatchCache.end()) return it->second;
        const ItemInfo ii = Item(key);
        bool ok = ii.type != "";
        if (ok && !f.types.empty()) ok = std::find(f.types.begin(), f.types.end(), ii.type) != f.types.end();
        const std::string k = std::to_string(key), p = std::to_string(ii.plugin), fid = std::to_string(ii.id);
        for (const auto& g : f.kwGroups) {
            if (!ok) break;
            std::string list;
            for (const auto& kw : g) list += (list.empty() ? "'" : ",'") + ReplaceAll(kw, "'", "''") + "'";
            ok = !Scalar("SELECT 1 FROM t_form_refs WHERE form_id = ?1 AND ref_key IN (SELECT form_key FROM forms WHERE "
                         "type = 'KYWD' AND is_winner AND edid IN (" + list + ")) LIMIT 1", {fid}).empty();
        }
        if (ok && !f.names.empty()) {
            bool any = false;
            for (const auto& nm : f.names) {
                if (!Scalar("SELECT 1 FROM forms WHERE form_key = ?1 AND is_winner AND edid LIKE '%' || ?2 || '%'", {k, nm}).empty() ||
                    (hasNameIndex && !Scalar("SELECT 1 FROM form_names WHERE form_key = ?1 AND plugin_no = ?2 AND name LIKE '%' || ?3 || '%'", {k, p, nm}).empty()))
                    any = true;
            }
            ok = any;
        }
        return itemMatchCache[key] = ok;
    }

    std::map<int64_t, std::string> labelCache;
    std::string Label(int64_t key) {
        auto it = labelCache.find(key);
        if (it != labelCache.end()) return it->second;
        std::string s = FormName(key);
        if (hasNameIndex) {
            std::string nm = Scalar("SELECT name FROM form_names WHERE form_key = ?1 AND name IS NOT NULL LIMIT 1", {std::to_string(key)});
            if (!nm.empty() && nm != "\x01") s += " \"" + nm + "\"";
        }
        return labelCache[key] = s;
    }
    std::string ShortForm(int64_t key) {  // Plugin.esm:XXXXXX
        std::string s = FormName(key);
        static const std::regex re("^(.*?\.es[mpl]:[0-9A-Fa-f]{6})", std::regex::icase);  // plugin names may hold spaces
        std::smatch m;
        return std::regex_search(s, m, re) ? m[1].str() : s;
    }
    static std::string Pct(double p) {
        double v = p * 100.0;
        if (v >= 99.95 && v < 100.05) return "100%";
        if (v >= 100.05) {
            char b[32];
            snprintf(b, sizeof b, "%.0f%%", v);
            return b;
        }
        if (v < 0.1) return "<0.1%";
        char b[32];
        snprintf(b, sizeof b, "%.1f", v);
        std::string s = b;
        if (EndsWith(s, ".0")) s.resize(s.size() - 2);
        return s + "%";
    }
    static std::string Num(double q) {
        char b[32];
        if (std::fabs(q - std::round(q)) < 0.005) snprintf(b, sizeof b, "%.0f", q);
        else snprintf(b, sizeof b, "%.2f", q);
        return b;
    }

    // Everything one record's field gives, per item: the direct quantity and every leveled-list path.
    struct ItemAgg {
        double direct = 0;
        bool isDirect = false;
        std::vector<const Reach*> paths;  // the leveled-list paths (chance, quantity per hit, from level, lists); owned by filtCache
        std::string extra;         // a direct entry's other columns ("rank 1")
    };
    std::map<std::tuple<int64_t, int64_t, int64_t>, std::vector<Reach>> filtCache;
    std::map<int64_t, ItemAgg> RecordItems(const FieldTable& ft, int64_t id, int64_t level, const ItemFilter& filter) {
        std::map<int64_t, ItemAgg> agg;
        std::string extraCols;
        for (const auto& x : ft.extra) extraCols += ", \"" + x + "\"";
        std::string sql = "SELECT \"" + ft.entryCol + "\", " + (ft.qtyCol.empty() ? "1" : "\"" + ft.qtyCol + "\"") + extraCols + " FROM \"" + ft.phys +
                          "\" WHERE form_id = ?1 ORDER BY idx";
        std::map<std::string, std::string> efit;  // idx -> "magnitude 25, area 0, duration 30"
        if (!ft.sibling.empty()) {
            sql = ReplaceAll(sql, " FROM ", ", idx FROM ");
            for (const auto& r : Rows("SELECT idx, magnitude, area, duration FROM \"" + ft.sibPhys + "\" WHERE form_id = ?1", {std::to_string(id)}))
                efit[r[0]] = "magnitude " + Num(atof(r[1].c_str())) + ", area " + r[2] + ", duration " + r[3];
        }
        for (const auto& e : Rows(sql, {std::to_string(id)})) {
            if (e[0].empty() || e[0] == "0") continue;
            const int64_t item = std::atoll(e[0].c_str());
            const int64_t cnt = e[1].empty() ? 1 : std::atoll(e[1].c_str());
            if (IsLeveledType(Item(item).type)) {
                const auto ck = std::make_tuple(item, std::max<int64_t>(1, cnt), level);
                const std::vector<Reach>& rel = LvRel(item, std::max<int64_t>(1, cnt), level, 0, 0);
                auto fk = filtCache.find(ck);  // the paths that match the question's item, once per list
                if (fk == filtCache.end()) {
                    std::vector<Reach> kept;
                    for (const auto& r : rel)
                        if (r.chance > 0 && ItemMatches(filter, r.item)) kept.push_back(r);
                    fk = filtCache.insert({ck, std::move(kept)}).first;
                }
                for (const auto& r : fk->second) agg[r.item].paths.push_back(&r);
            } else if (ItemMatches(filter, item)) {
                auto& a = agg[item];
                a.isDirect = true;
                a.direct += static_cast<double>(cnt);
                for (size_t i = 0; i < ft.extra.size() && i + 2 < e.size(); ++i)
                    if (!e[i + 2].empty()) a.extra += (a.extra.empty() ? "" : ", ") + ft.extra[i] + " " + e[i + 2];
                if (!ft.sibling.empty() && efit.count(e.back())) a.extra += (a.extra.empty() ? "" : ", ") + efit[e.back()];
            }
        }
        return agg;
    }
    // The chances of one item add up: 100% for a direct entry, plus each path's chance. Exact for branches of one
    // roll (a list picks one entry); across separate rolls it is the expected number of the item, so it can pass
    // 100% and is shown as it is.
    static double Total(const ItemAgg& a) {
        double t = a.isDirect ? 1.0 : 0.0;
        for (const auto* p : a.paths) t += p->chance;
        return t;
    }
    std::string PathText(const Reach& r) {
        std::vector<std::string> ls;
        for (int64_t l : r.path) ls.push_back(ShortForm(l));
        return Pct(r.chance) + " chance via LVL " + Join(ls, " -> ");
    }

    // The question's pieces, as words (punctuation gone, apostrophes kept).
    static std::vector<std::string> QWords(const std::string& s) {
        std::string o;
        for (char c : Lower(s)) {
            if (c == '?' || c == '!' || c == ',' || c == ';' || c == '(' || c == ')' || c == '"') o += ' ';
            else o += c;
        }
        std::vector<std::string> w = SplitWs(o);
        for (auto& t : w)
            while (!t.empty() && (t.back() == '.' || t.back() == ':')) t.pop_back();
        w.erase(std::remove(w.begin(), w.end(), std::string()), w.end());
        return w;
    }
    static bool In(const std::string& w, std::initializer_list<const char*> set) {
        for (const char* s : set)
            if (w == s) return true;
        return false;
    }

    // Answers a question that uses a field word. False: it isn't one (the normal matcher takes it).
    bool FieldOnce(const std::string& question, int64_t offset, int64_t page, Answer* a, size_t pick, size_t* total) {
        if (fieldWords.empty() || !hasPlugins) return false;
        itemMatchCache.clear();
        filtCache.clear();
        lvMemo.clear();
        lvBusy.clear();
        lvFilter = nullptr;
        std::string s = Lower(question);
        for (char& c : s)
            if (c == '?' || c == '!' || c == ',' || c == ';' || c == '"') c = ' ';
        std::smatch m;
        int64_t level = -1;  // -1: every level (no "at level N" in the question)
        static const std::regex lvRe("\\b(?:at\\s+)?(?:the\\s+)?(?:player\\s+)?level\\s+(\\d+)\\b");
        if (std::regex_search(s, m, lvRe)) {
            level = std::min(1000, atoi(m[1].str().c_str()));
            s = m.prefix().str() + " " + m.suffix().str();
        }
        static const std::regex plRe("(?:^|\\s)(added\\s+by|from|by|in|of|within|inside)\\s+([^\\s]+\\.(?:esm|esp|esl))(?=\\s|$)");
        std::string pluginName, pluginWord;
        if (std::regex_search(s, m, plRe)) {
            pluginWord = m[1].str();
            pluginName = m[2].str();
            s = m.prefix().str() + " " + m.suffix().str();
        }
        std::vector<std::string> w = QWords(s);
        // the field word
        struct Match {
            size_t fi, flen;
            std::string code;
        };
        std::vector<Match> matches;  // every word that names a child-table field, tried one after the other
        for (size_t i = 0; i < w.size(); ++i) {
            size_t bestLen = 0;
            std::string bestCode;
            for (const auto& [key, cs] : fieldWords) {
                std::string childCode;
                for (const auto& c : cs)
                    if (IsChildCode(c)) childCode = c;  // column words: ColumnQuestion
                if (childCode.empty()) continue;
                std::vector<std::string> kw = SplitWs(key);
                if (kw.empty() || i + kw.size() > w.size() || kw.size() <= bestLen) continue;
                bool ok = true;
                for (size_t j = 0; j < kw.size() && ok; ++j) ok = Singular(w[i + j]) == kw[j];
                if (ok) bestLen = kw.size(), bestCode = childCode;
            }
            if (bestLen) {
                matches.push_back({i, bestLen, bestCode});
                i += bestLen - 1;
            }
        }
        *total = matches.size();
        if (pick >= matches.size()) return false;
        const size_t fi = matches[pick].fi, flen = matches[pick].flen;
        const std::string code = matches[pick].code;
        static const std::initializer_list<const char*> stopWords = {
            "in", "of", "the", "are", "is", "what", "whats", "what's", "how", "many", "much", "show", "list", "do", "does", "count", "total",
            "number", "there", "a", "an", "inside", "within", "for", "on", "me", "tell", "give", "and", "at", "from", "has", "have", "all", "any", "some"};
        auto isStop = [&](const std::string& t) { return In(t, stopWords); };
        const std::string prev = fi > 0 ? w[fi - 1] : "";
        std::string owner;
        bool ownerMode = false;
        if (EndsWith(prev, "'s") && prev.size() > 2) {
            ownerMode = true;
            std::vector<std::string> o = {prev.substr(0, prev.size() - 2)};
            for (size_t i = fi - 1; i-- > 0 && !isStop(w[i]);) o.insert(o.begin(), w[i]);
            owner = Join(o, " ");
        } else if (fi + flen < w.size() && w[fi + flen] == "of") {
            ownerMode = true;
            std::vector<std::string> o;
            for (size_t i = fi + flen + 1; i < w.size(); ++i)
                if (!(o.empty() && w[i] == "the")) o.push_back(w[i]);
            owner = Join(o, " ");
        } else if (!In(prev, {"their", "its", "his", "her", "the"}) && code == "KWDA") {
            return false;  // "weapons with keyword X" stays with the question families
        }
        auto stripArticles = [](std::vector<std::string> v) {
            v.erase(std::remove_if(v.begin(), v.end(), [](const std::string& t) { return In(t, {"a", "an", "any", "some", "the", "of", "all"}); }), v.end());
            return v;
        };
        ItemFilter filter;
        std::string itemLabel = "anything";
        auto itemFromWords = [&](const std::vector<std::string>& words) {
            if (words.empty() || (words.size() == 1 && In(words[0], {"item", "items", "thing", "things", "stuff", "object", "objects", "entry", "entries"}))) return;
            Noun n;
            filter.any = false;
            itemLabel = Join(words, " ");
            if (ParseNoun(words, &n) && !n.type.empty() && n.sex.empty() && n.raceGroups.empty()) {
                filter.types = SplitWs(ReplaceAll(n.type, ",", " "));
                filter.kwGroups = n.kwGroups;
                filter.names = n.names;
                return;
            }
            for (const auto& t : words) filter.names.push_back(Singular(t));
        };
        std::set<std::string> allowed = TypesWithField(code);
        if (allowed.empty()) return false;
        const std::string fieldWord = Join(std::vector<std::string>(w.begin() + fi, w.begin() + fi + flen), " ");

        struct Subject {
            int64_t key, id;  // id = forms.id of the winning copy
            std::string type;
        };
        std::vector<Subject> subjects;
        std::string headSubject, scopeText;
        bool sumMode = false;
        if (ownerMode) {
            if (owner.empty()) return false;
            // the item: between the count words and "are in"
            bool cnt = false;
            size_t start = w.size();
            for (size_t i = 0; i < fi; ++i) {
                if (In(w[i], {"many", "much"})) cnt = true, start = i + 1;
                else if (In(w[i], {"number", "count", "total"}) && start == w.size()) {
                    cnt = true;
                    start = i + 1 + ((i + 1 < w.size() && w[i + 1] == "of") ? 1 : 0);
                }
            }
            if (fi + flen < w.size() && In(w[fi + flen], {"count", "total"})) cnt = true;
            sumMode = cnt;
            if (start < fi) {
                std::vector<std::string> iw;
                for (size_t i = start; i < fi; ++i) {
                    if (In(w[i], {"are", "is", "do", "does", "did", "in", "inside", "within", "has", "have", "that"})) break;
                    iw.push_back(w[i]);
                }
                itemFromWords(stripArticles(iw));
            }
            Resolved r = ResolveForm(owner, true);
            if (!r.ok) return false;
            for (const auto& row : r.rows) {
                const ItemInfo ii = Item(row.first);
                if (allowed.count(ii.type) && subjects.size() < 12) subjects.push_back({row.first, ii.id, ii.type});
            }
            if (subjects.empty()) return false;
            headSubject = owner;
        } else {
            size_t v = w.size();
            for (size_t i = 0; i < fi; ++i)
                if (In(w[i], {"have", "has", "with", "carrying", "carries", "carry", "holding", "holds", "hold", "contain", "contains", "containing",
                              "own", "owns", "wearing", "had"})) {
                    v = i;
                    break;
                }
            if (v == w.size()) return false;
            std::vector<std::string> left(w.begin(), w.begin() + v), right(w.begin() + v + 1, w.begin() + fi);
            static const std::initializer_list<const char*> leadStops = {"how", "many", "number", "of", "count", "list", "show", "me", "which", "what", "whats", "what's",
                                                                           "all", "the", "give", "tell", "total", "are", "there", "is", "do", "does", "a", "an", "any"};
            size_t b = 0;
            while (b < left.size() && In(left[b], leadStops)) ++b;
            left.erase(left.begin(), left.begin() + b);
            while (!left.empty() && In(left.back(), {"that", "who", "which", "are", "all", "do"})) left.pop_back();
            if (left.empty()) return false;
            while (!right.empty() && In(right.back(), {"their", "its", "his", "her", "the"})) right.pop_back();
            while (!right.empty() && In(right.back(), {"in", "inside", "within", "on"})) right.pop_back();
            while (!right.empty() && In(right.front(), {"that", "who", "which"})) right.erase(right.begin());
            Noun noun;
            if (!ParseNoun(left, &noun) || noun.type.empty()) return false;
            itemFromWords(stripArticles(right));
            std::vector<std::string> codes;
            for (const auto& c : SplitWs(ReplaceAll(noun.type, ",", " ")))
                if (allowed.count(c)) codes.push_back(c);
            if (codes.empty()) return false;
            std::string pno;
            if (!pluginName.empty()) {
                pno = Scalar("SELECT plugin_no FROM plugins WHERE name = ?1 COLLATE NOCASE", {pluginName});
                if (!pno.empty()) pluginName = Scalar("SELECT name FROM plugins WHERE plugin_no = ?1", {pno});
                if (pno.empty()) {
                    a->kind = Answer::Kind::Unknown;
                    a->message = "No plugin named " + pluginName + " in this database.";
                    return true;
                }
            }
            for (const auto& t : tempTables) Exec("DELETE FROM " + t);
            typeFilter.clear();
            for (const auto& c : codes) Exec("INSERT INTO s_type VALUES(NULL, '" + c + "')");
            FillNoun(noun);
            std::string sql = "SELECT f.form_key, f.id, f.type FROM forms f WHERE f.is_winner AND " + typeFilter;
            if (!pno.empty()) {
                bool from = pluginWord == "from" || pluginWord == "by" || pluginWord == "added by";
                sql += from ? " AND (f.form_key >> 24) = " + pno
                            : " AND EXISTS(SELECT 1 FROM forms x WHERE x.form_key = f.form_key AND x.plugin_no = " + pno + ")";
                scopeText = std::string(from ? " added by " : " in ") + pluginName;
            }
            sql += " ORDER BY f.form_key";
            for (const auto& r : Rows(sql, {})) subjects.push_back({std::atoll(r[0].c_str()), std::atoll(r[1].c_str()), r[2]});
            headSubject = Join(noun.labels, ", ");
            headSubject = (headSubject.empty() ? "" : headSubject + " ") + noun.type;
            for (const auto& t : tempTables) Exec("DELETE FROM " + t);
        }

        // run
        lvFilter = &filter;
        const int64_t dbgT0 = NowMs();
        a->table = Table{};
        // Many records ("how many / which female npcs have a weapon"): one row per record that qualifies. One owner
        // ("what's in Nazeem's inventory"): one row per entry and leveled-list path.
        const bool perRecord = !ownerMode;
        if (perRecord) {
            a->table.columns = {"record", "items", "how", "example"};
            a->table.numeric = {false, true, false, false};
        } else {
            a->table.columns = {"record", "item", sumMode ? "count" : "in field", "from level", "chance", "via"};
            a->table.numeric = {false, false, true, true, true, false};
        }
        int64_t qualify = 0, direct = 0, viaOnly = 0;
        double sumDirect = 0, sumExpected = 0;
        for (const auto& sub : subjects) {
            FieldTable ft;
            if (!FieldTableFor(sub.type, code, &ft)) continue;
            auto agg = RecordItems(ft, sub.id, level, filter);
            if (agg.empty()) continue;
            ++qualify;
            bool hasDirect = false;
            for (const auto& [item, ia] : agg) hasDirect = hasDirect || ia.isDirect;
            direct += hasDirect ? 1 : 0;
            viaOnly += hasDirect ? 0 : 1;
            if (perRecord) {
                // the example: a direct item first, else the item most likely through leveled lists
                int64_t best = 0;
                double bestP = -1;
                for (const auto& [item, ia] : agg) {
                    const double pr = ia.isDirect ? 2.0 : Total(ia);
                    if (pr > bestP) bestP = pr, best = item;
                }
                a->table.rows.push_back({Label(sub.key), std::to_string(agg.size()), hasDirect ? "directly" : "only through leveled lists",
                                         best ? Label(best) : ""});
                continue;
            }
            for (const auto& [item, ia] : agg) {
                const std::string rec = Label(sub.key), itm = Label(item);
                double expected = 0;
                sumDirect += ia.direct;
                if (ia.isDirect) a->table.rows.push_back({rec, itm, Num(ia.direct), "", "100%", "directly" + (ia.extra.empty() ? "" : " (" + ia.extra + ")")});
                // every path counts in the sum; at most kMaxPaths of them are listed (the likeliest), the rest are counted
                constexpr size_t kMaxPaths = 20;
                for (const auto* r : ia.paths) expected += r->chance * r->qty;
                std::vector<const Reach*> ps = ia.paths;
                if (ps.size() > kMaxPaths) {
                    std::partial_sort(ps.begin(), ps.begin() + kMaxPaths, ps.end(), [](const Reach* x, const Reach* y) { return x->chance > y->chance; });
                    ps.resize(kMaxPaths);
                }
                std::stable_sort(ps.begin(), ps.end(), [](const Reach* x, const Reach* y) { return x->level < y->level; });
                for (const auto* r : ps) a->table.rows.push_back({rec, itm, Num(r->qty), std::to_string(r->level), Pct(r->chance), PathText(*r)});
                if (ia.paths.size() > ps.size())
                    a->table.rows.push_back({rec, itm, "", "", "", "... and " + std::to_string(ia.paths.size() - ps.size()) + " more paths (all counted in the total)"});
                sumExpected += expected;
                const size_t sources = ia.paths.size() + (ia.isDirect ? 1 : 0);
                if (sources > 1)
                    a->table.rows.push_back({rec, itm, "~" + Num(ia.direct + expected), "", Pct(Total(ia)), "total of " + std::to_string(sources) + " sources"});
            }
        }
        if (platform::GetEnv("SKQE_DBQ_DEBUG"))
            fprintf(stderr, "field question: %zu subjects, loop %lld ms, items %zu, lists cached %zu, rows %zu\n", subjects.size(), static_cast<long long>(NowMs() - dbgT0), itemCache.size(), lvMemo.size(), a->table.rows.size());
        const std::string levelText = level >= 0 ? " (chances at player level " + std::to_string(level) + ")" : " (every level; each line says from which level)";
        a->kind = Answer::Kind::Rows;
        a->unit = perRecord ? "records" : "entries";
        const std::string field = code == "CNTO" ? "inventory" : fieldWord;
        if (ownerMode) {
            std::string who = headSubject;
            if (subjects.size() == 1) who = Label(subjects[0].key);
            std::string what = filter.any ? "items" : itemLabel;
            if (sumMode) {
                a->countValue = static_cast<int64_t>(std::llround(sumDirect));
                a->resolved = who + ": " + Num(sumDirect) + " " + what + " in the " + field + " directly" +
                              (sumExpected > 0 ? ", plus about " + Num(sumExpected) + " expected from leveled lists" + levelText : "");
            } else {
                a->countValue = static_cast<int64_t>(a->table.rows.size());
                a->resolved = "In the " + field + " of " + who + ": " + std::to_string(a->table.rows.size()) + " " +
                              (filter.any ? "entries" : AsAsked(question, itemLabel) + " entries") + (sumExpected > 0 ? levelText : "");
            }
        } else {
            a->countValue = qualify;
            // The item as the question spelled it ("IronSword", not the lowered "ironsword"), with "a" or "an".
            const std::string label = AsAsked(question, itemLabel);
            const bool vowel = !label.empty() && std::strchr("aeiouAEIOU", label[0]) != nullptr;
            std::string what = filter.any ? "something" : (vowel ? "an " : "a ") + label;
            a->resolved = std::to_string(qualify) + " of " + std::to_string(subjects.size()) + " " + headSubject + scopeText + " have " + what + (code == "CNTO" ? " in their " : " ") +
                          field + (level >= 0 ? levelText : std::string()) + ": " + std::to_string(direct) + " directly, " + std::to_string(viaOnly) + " only through leveled lists";
        }
        a->total = static_cast<int64_t>(a->table.rows.size());
        a->offset = std::min<int64_t>(offset, a->total);
        if (page > 0 || offset > 0) {
            std::vector<std::vector<std::string>> rows;
            for (int64_t i = a->offset; i < a->total && (page <= 0 || i < a->offset + page); ++i) rows.push_back(a->table.rows[static_cast<size_t>(i)]);
            a->table.rows = rows;
        }
        a->note = perRecord
                      ? "One row per record that qualifies: how many matching items it can have, whether any is in the " + field +
                            " directly or only through leveled lists, and an example. Ask about one record (\"what's in <name>'s " + field +
                            "\") for every entry and leveled-list path with its chance; say \"at level N\" for one player level."
                      : "Leveled lists are followed: each line is one path, with the player level it first appears at (the highest list level on the way) "
                        "and its chance there (chance none, flags all levels / each in count / use all, N rolls). The chances of one item are added "
                        "(it can pass 100%: across rolls the sum is the expected number). Say \"at level N\" for the chances at that player level.";
        a->interpreted = question;
        a->sql = "(field question: " + code + ")";
        Interpretation in;
        in.family = "x_field";
        in.slots.push_back({"q", "text", question, -1});
        in.score = 1.0;
        a->interp = in;
        return true;
    }

    // ------------------------------------------------------------ column words
    // A field word can also name a COLUMN of a record type's table, written as the subrecord and field:
    //   teach health = field:DNAM.health               a plain column (npc_.dnam_health)
    //   teach outfit = field:DOFT                      a single-subrecord column (npc_.doft)
    //   teach smithing = field:DNAM.skill_values[4]    one slot of an array column (json)
    //   teach auto-calc stats = field:ACBS.flags[Auto-calc stats]    one flag by name (yes / no)
    //   teach class = field:NPC_:CNAM                  "TYPE:" limits a word to one record type
    // One word may carry several codes ("weight": WEAP DATA.weight, ARMO DATA.weight, NPC_ NAM7); the question's
    // record type (or the owner record's type) picks the one that exists. Question shapes (ColumnQuestion):
    //   Nazeem's health / health of Nazeem / Nazeem's skills         the values, flags and enums by name
    //   npcs with one handed above 50, npcs from X.esm with health over 200      numbers: above over more than greater than
    //                                                       higher than at least below under less than fewer than lower
    //                                                       than at most equal to exactly; a bare number = equal
    //   highest archery npc, top 10 npcs by sneak                     ranking (top / highest / best, bottom / lowest / worst)
    //   npcs whose race is Nord, npcs with outfit ArmorIronOutfit     form values, matched by editor ID or name
    //   npcs with auto-calc stats, npcs without auto-calc stats       a flag word
    // For an NPC with ACBS "auto-calc stats", or a template that supplies the stats (template flag "Stats" with a
    // TPLT), the game does not use the DNAM values: those rows are marked, nothing is computed.
    std::map<std::string, std::map<int, std::string>> elemNames;  // array field -> slot -> display name
    std::map<std::string, std::string> codeName;                    // code -> its first word

    void RegisterFieldWord(const std::string& term, const std::string& code) {
        auto& v = fieldWords[TypeKey(term)];
        if (std::find(v.begin(), v.end(), code) == v.end()) v.push_back(code);
        fieldWordText[TypeKey(term)] = term;
        if (!codeName.count(code)) codeName[code] = term;
        size_t b = code.find('[');
        if (b != std::string::npos && isdigit(static_cast<unsigned char>(code[b + 1]))) {
            auto& names = elemNames[code.substr(0, b)];
            int idx = atoi(code.c_str() + b + 1);
            if (!names.count(idx)) names[idx] = term;
        }
    }

    struct ColSpec {
        bool ok = false, array = false;
        std::string type, table, col, kind, flagKind, enumKind, bitName;  // table: the physical type table
        int idx = -1;
    };
    std::map<std::string, ColSpec> colSpecCache;
    ColSpec ColSpecFor(const std::string& type, const std::string& codeIn) {
        const std::string key = type + "/" + codeIn;
        auto it = colSpecCache.find(key);
        if (it != colSpecCache.end()) return it->second;
        ColSpec s;
        std::string code = codeIn;
        bool prefixOk = true;
        size_t colon = code.find(':');
        if (colon != std::string::npos) {
            prefixOk = code.substr(0, colon) == type;
            code = code.substr(colon + 1);
        }
        std::string base = code, br;
        if (size_t b = code.find('['); b != std::string::npos) {
            base = code.substr(0, b);
            br = code.substr(b + 1, code.size() - b - 2);
        }
        std::string colName = Lower(ReplaceAll(base, ".", "_"));
        if (prefixOk) {
            auto tr = Rows("SELECT table_name, coalesce(data_table, table_name) FROM st_tables WHERE kind = 'type' AND record_type = ?1", {type});
            std::string table = tr.empty() ? "" : tr[0][0];
            auto r = table.empty() ? std::vector<std::vector<std::string>>() :
                                     Rows("SELECT kind, coalesce(flag_kind, ''), coalesce(enum_kind, '') FROM st_columns WHERE table_name = ?1 AND column_name = ?2",
                                          {table, colName});
            if (!r.empty() && r[0][0] != "key") {
                s.ok = true;
                s.type = type, s.table = tr[0][1], s.col = colName, s.kind = r[0][0], s.flagKind = r[0][1], s.enumKind = r[0][2];
                s.array = s.kind == "json";
                if (!br.empty()) {
                    if (isdigit(static_cast<unsigned char>(br[0]))) s.idx = atoi(br.c_str());
                    else s.bitName = br;
                }
            }
        }
        return colSpecCache[key] = s;
    }
    std::map<std::string, std::set<std::string>> typesForCodeCache;
    std::set<std::string> TypesForCode(const std::string& codeIn) {
        auto it = typesForCodeCache.find(codeIn);
        if (it != typesForCodeCache.end()) return it->second;
        std::set<std::string> out;
        std::string code = codeIn;
        size_t colon = code.find(':');
        if (colon != std::string::npos) {
            if (ColSpecFor(code.substr(0, colon), codeIn).ok) out.insert(code.substr(0, colon));
        } else {
            std::string base = code.substr(0, code.find('['));
            for (const auto& r : Rows("SELECT t.record_type FROM st_columns c JOIN st_tables t ON t.table_name = c.table_name WHERE c.column_name = ?1 AND t.kind = 'type' "
                                      "AND c.kind <> 'key'",
                                      {Lower(ReplaceAll(base, ".", "_"))}))
                out.insert(r[0]);
        }
        return typesForCodeCache[codeIn] = out;
    }
    std::map<std::string, bool> isChildCodeCache;
    bool IsChildCode(const std::string& code) {
        auto it = isChildCodeCache.find(code);
        if (it != isChildCodeCache.end()) return it->second;
        return isChildCodeCache[code] = code.size() == 4 && !TypesWithField(code).empty();
    }

    // flag / enum names
    std::map<std::string, std::vector<std::pair<int64_t, std::string>>> flagValuesCache, enumValuesCache;
    const std::vector<std::pair<int64_t, std::string>>& FlagValues(const std::string& kind) {
        auto it = flagValuesCache.find(kind);
        if (it != flagValuesCache.end()) return it->second;
        std::vector<std::pair<int64_t, std::string>> v;
        for (const auto& r : Rows("SELECT v.bit, v.label FROM ut_flag_kinds k JOIN ut_flag_values v ON v.fk_kind = k.id WHERE k.kind_name = ?1 ORDER BY v.bit", {kind}))
            v.push_back({std::atoll(r[0].c_str()), r[1]});
        return flagValuesCache[kind] = v;
    }
    const std::vector<std::pair<int64_t, std::string>>& EnumValues(const std::string& kind) {
        auto it = enumValuesCache.find(kind);
        if (it != enumValuesCache.end()) return it->second;
        std::vector<std::pair<int64_t, std::string>> v;
        for (const auto& r : Rows("SELECT v.position, v.label FROM ut_enum_kinds k JOIN ut_enum_values v ON v.fk_kind = k.id WHERE k.kind_name = ?1 ORDER BY v.position", {kind}))
            v.push_back({std::atoll(r[0].c_str()), r[1]});
        return enumValuesCache[kind] = v;
    }
    static std::string Squash2(const std::string& s) {
        std::string o;
        for (char c : Lower(s))
            if (isalnum(static_cast<unsigned char>(c))) o += c;
        return o;
    }
    // A stored value as the question shows it: names for flags and enums, the record for a form.
    std::string ShowValue(const ColSpec& sp, const std::string& v) {
        if (v.empty()) return "";
        if (sp.kind == "formid") {
            int64_t k = std::atoll(v.c_str());
            return k ? Label(k) : "none";
        }
        if (!sp.bitName.empty()) return v == "1" ? "yes" : "no";
        if (!sp.flagKind.empty()) {
            const int64_t bits = std::atoll(v.c_str());
            std::vector<std::string> names;
            for (const auto& [bit, label] : FlagValues(sp.flagKind))
                if ((bits >> bit) & 1) names.push_back(label);
            std::sort(names.begin(), names.end());
            return names.empty() ? "(none)" : Join(names, ", ");
        }
        if (!sp.enumKind.empty()) {
            for (const auto& [pos, label] : EnumValues(sp.enumKind))
                if (std::to_string(pos) == v || label == v) return label;
            return v;
        }
        if (sp.kind == "real") {
            char b[48];
            snprintf(b, sizeof b, "%.6g", atof(v.c_str()));
            return b;
        }
        return v;
    }
    // Form records a phrase names: an editor ID, a name, or (no exact one) a name that contains it.
    std::vector<int64_t> FormsNamed(const std::string& phrase, const std::string& type = "") {
        std::vector<int64_t> keys;
        const std::string p = Trim(phrase);
        if (p.empty()) return keys;
        const std::string tf = type.empty() ? "" : " AND type = '" + type + "'";
        const std::string tk = type.empty() ? "" : " AND form_key IN (SELECT form_key FROM forms WHERE type = '" + type + "')";
        auto run = [&](const std::string& sql, const std::string& arg) {
            for (const auto& r : Rows(sql, {arg})) keys.push_back(std::atoll(r[0].c_str()));
            return !keys.empty();
        };
        if (run("SELECT DISTINCT form_key FROM forms WHERE edid = ?1 COLLATE NOCASE" + tf + " LIMIT 50", p)) return keys;
        if (hasNameIndex && run("SELECT DISTINCT form_key FROM form_names WHERE name = ?1 COLLATE NOCASE" + tk + " LIMIT 50", p)) return keys;
        if (run("SELECT DISTINCT form_key FROM forms WHERE edid LIKE '%' || ?1 || '%'" + tf + " LIMIT 50", ReplaceAll(p, " ", ""))) return keys;
        if (hasNameIndex) run("SELECT DISTINCT form_key FROM form_names WHERE name LIKE '%' || ?1 || '%'" + tk + " LIMIT 50", p);
        return keys;
    }
    static std::vector<int64_t> JsonInts(const std::string& text) {
        std::vector<int64_t> out;
        Value v;
        std::string err;
        if (!ParseJson(text, &v, &err)) return out;
        for (const auto& x : v.Items()) {
            int64_t n = 0;
            out.push_back(x.ToInt(&n) ? n : 0);
        }
        return out;
    }
    static std::string StatsCaveat(const std::string& flags, const std::string& tflags, const std::string& tplt) {
        const int64_t f = std::atoll(flags.c_str()), t = std::atoll(tflags.c_str());
        std::vector<std::string> v;
        if (f & 0x10) v.push_back("auto-calc stats");
        if ((t & 0x2) && !tplt.empty() && tplt != "0") v.push_back("stats from a template");
        return Join(v, " + ");
    }
    static std::string Cap(std::string s) {
        if (!s.empty() && s[0] >= 'a' && s[0] <= 'z') s[0] = static_cast<char>(s[0] - 'a' + 'A');
        return s;
    }
    static bool IsDnamStat(const ColSpec& sp) {
        return sp.col == "dnam_skill_values" || sp.col == "dnam_health" || sp.col == "dnam_magicka" || sp.col == "dnam_stamina";
    }
    // the per-row note: auto-calc / template stats for DNAM values, the level multiplier for ACBS level
    std::string RowNote(const ColSpec& sp, const std::vector<std::string>& cav) {
        if (cav.size() < 3) return "";
        if (IsDnamStat(sp)) return StatsCaveat(cav[0], cav[1], cav[2]);
        if (sp.col == "acbs_level" && (std::atoll(cav[0].c_str()) & 0x80)) return "PC Level Mult: a multiplier (level / 1000 x player level)";
        return "";
    }

    bool ColumnOnce(const std::string& question, int64_t offset, int64_t page, Answer* a, size_t pick, size_t* total) {
        if (!hasPlugins) return false;
        std::string s = Lower(question);
        for (char& c : s)
            if (c == '?' || c == '!' || c == ',' || c == ';' || c == '"') c = ' ';
        std::smatch m;
        static const std::regex plRe("(?:^|\\s)(added\\s+by|from|by|in|of|within|inside)\\s+([^\\s]+\\.(?:esm|esp|esl))(?=\\s|$)");
        std::string pluginName, pluginWord;
        if (std::regex_search(s, m, plRe)) {
            pluginWord = m[1].str();
            pluginName = m[2].str();
            s = m.prefix().str() + " " + m.suffix().str();
        }
        for (char& c : s)
            if (c == '-') c = ' ';
        std::vector<std::string> w = QWords(s);
        // every word of the question that names a column (the longest at each place), tried one after the other
        struct Match {
            size_t fi, flen;
            std::vector<std::string> codes;
        };
        std::vector<Match> matches;
        for (size_t i = 0; i < w.size(); ++i) {
            size_t bestLen = 0;
            std::vector<std::string> bestCodes;
            for (const auto& [key, cs] : fieldWords) {
                std::vector<std::string> kw = SplitWs(key);
                if (kw.empty() || i + kw.size() > w.size() || kw.size() <= bestLen) continue;
                bool ok = true;
                for (size_t j = 0; j < kw.size() && ok; ++j) ok = Singular(w[i + j]) == kw[j];
                if (!ok) continue;
                std::vector<std::string> cc;
                for (const auto& c : cs)
                    if (!IsChildCode(c) && !TypesForCode(c).empty()) cc.push_back(c);
                if (cc.empty()) continue;
                bestCodes = cc, bestLen = kw.size();
            }
            if (bestLen) {
                matches.push_back({i, bestLen, bestCodes});
                i += bestLen - 1;
            }
        }
        *total = matches.size();
        if (pick >= matches.size()) return false;
        const size_t fi = matches[pick].fi, flen = matches[pick].flen;
        const std::vector<std::string> codes = matches[pick].codes;
        const std::string phrase = Join(std::vector<std::string>(w.begin() + fi, w.begin() + fi + flen), " ");
        static const std::initializer_list<const char*> stops = {
            "how", "many", "number", "of", "count", "list", "show", "me", "which", "what", "whats", "what's", "all", "the", "give", "tell", "total", "are", "there", "is",
            "do", "does", "a", "an", "any", "with", "that", "who", "have", "has", "having", "by", "for", "in", "at", "whose", "where", "ranked", "sorted", "order", "its", "their", "own"};
        const std::string prev = fi > 0 ? w[fi - 1] : "";
        std::string owner;
        bool ownerMode = false;
        if (EndsWith(prev, "'s") && prev.size() > 2) {
            ownerMode = true;
            std::vector<std::string> o = {prev.substr(0, prev.size() - 2)};
            for (size_t i = fi - 1; i-- > 0 && !In(w[i], stops);) o.insert(o.begin(), w[i]);
            owner = Join(o, " ");
        } else if (fi + flen < w.size() && w[fi + flen] == "of") {
            ownerMode = true;
            std::vector<std::string> o;
            for (size_t i = fi + flen + 1; i < w.size(); ++i)
                if (!(o.empty() && w[i] == "the")) o.push_back(w[i]);
            owner = Join(o, " ");
        }
        a->table = Table{};
        a->table.columns = {"record", "field", "value", "note"};
        a->table.numeric = {false, false, true, false};
        int64_t caveats = 0, subjectsN = 0;
        std::string headline, scopeText, footer;
        bool dnamStats = false;
        auto fieldTitle = [&](const ColSpec& sp, size_t slot) {
            if (sp.array) {
                auto& names = elemNames[codes.empty() ? "" : codes[0].substr(0, codes[0].find('['))];
                auto f = names.find(static_cast<int>(slot));
                return f != names.end() ? Cap(f->second) : "#" + std::to_string(slot);
            }
            return Cap(codes.size() == 1 && codeName.count(codes[0]) ? codeName[codes[0]] : phrase);
        };
        // the codes' column spec for a record type
        auto specFor = [&](const std::string& type) {
            for (const auto& c : codes) {
                ColSpec sp = ColSpecFor(type, c);
                if (sp.ok) return sp;
            }
            return ColSpec();
        };
        const bool isNpcTable = true;
        (void)isNpcTable;
        auto cavCols = [&](const ColSpec& sp) { return sp.table == npcTable ? ", n.acbs_flags, n.acbs_template_flags, n.tplt" : ", NULL, NULL, NULL"; };
        if (ownerMode) {
            if (owner.empty()) return false;
            Resolved r = ResolveForm(owner, true);
            if (!r.ok) return false;
            std::vector<std::pair<int64_t, ColSpec>> subs;
            for (const auto& row : r.rows) {
                ColSpec sp = specFor(Item(row.first).type);
                if (sp.ok && subs.size() < 12) subs.push_back({row.first, sp});
            }
            if (subs.empty()) return false;
            for (const auto& [k, sp] : subs) {
                const ItemInfo ii = Item(k);
                auto rows = Rows("SELECT n.\"" + sp.col + "\"" + cavCols(sp) + " FROM \"" + sp.table + "\" n WHERE n.id = ?1",
                                 {std::to_string(ii.id)});
                if (rows.empty()) continue;
                ++subjectsN;
                const std::vector<std::string> cav(rows[0].begin() + 1, rows[0].end());
                const std::string note = RowNote(sp, cav);
                dnamStats = dnamStats || IsDnamStat(sp);
                if (!note.empty()) ++caveats;
                if (sp.array) {
                    std::vector<int64_t> vals = JsonInts(rows[0][0]);
                    for (size_t i = 0; i < vals.size(); ++i)
                        if (sp.idx < 0 || static_cast<size_t>(sp.idx) == i) a->table.rows.push_back({Label(k), fieldTitle(sp, i), std::to_string(vals[i]), note});
                } else {
                    ColSpec shown = sp;
                    a->table.rows.push_back({Label(k), fieldTitle(sp, 0), ShowValue(shown, rows[0][0]), note});
                }
            }
            if (a->table.rows.empty()) return false;
            headline = Cap(phrase) + " of " + (subs.size() == 1 ? Label(subs[0].first) : owner);
        } else {
            bool rankDesc = false, rank = false;
            int64_t topN = 10;
            for (size_t i = 0; i < w.size(); ++i) {
                if (In(w[i], {"highest", "best", "top", "strongest"})) rank = true, rankDesc = true;
                else if (In(w[i], {"lowest", "worst", "bottom", "weakest"})) rank = true, rankDesc = false;
                if (rank && In(w[i], {"top", "bottom"}) && i + 1 < w.size() && !w[i + 1].empty() && isdigit(static_cast<unsigned char>(w[i + 1][0])))
                    topN = atoll(w[i + 1].c_str());
            }
            bool negate = false;
            for (size_t i = 0; i < fi; ++i)
                if (In(w[i], {"without", "lacking", "not", "no"})) negate = true;
            // the right of the word: a comparison, a number, or a value phrase
            std::vector<std::string> right(w.begin() + fi + flen, w.end());
            while (!right.empty() && In(right[0], {"of", "is", "are", "a", "has", "=", "equals", "equal", "to", "as", "be", "was", "the"}) &&
                   !(right[0] == "equal" || right[0] == "equals")) right.erase(right.begin());
            // the records: what is left of the sentence
            std::vector<std::string> left;
            for (size_t i = 0; i < fi; ++i)
                if (!In(w[i], stops) && !In(w[i], {"highest", "best", "top", "lowest", "worst", "bottom", "strongest", "weakest", "without", "lacking", "not", "no"}) &&
                    !isdigit(static_cast<unsigned char>(w[i][0])))
                    left.push_back(w[i]);
            if (rank)
                for (size_t i = fi + flen; i < w.size(); ++i)
                    if (!In(w[i], stops) && !isdigit(static_cast<unsigned char>(w[i][0]))) left.push_back(w[i]);
            // "essential npcs": a flag word before its noun; the words after it are the records
            bool bitWord = false;
            for (const auto& c : codes) bitWord = bitWord || (c.find('[') != std::string::npos && isalpha(static_cast<unsigned char>(c[c.find('[') + 1])));
            if (bitWord) {
                std::vector<std::string> rest;
                for (const auto& t : right)
                    if (!In(t, stops)) rest.push_back(t);
                if (left.empty()) left = rest, right.clear();
                else if (!rest.empty()) return false;  // more than one condition: not understood, never half-answered
            }
            Noun noun;
            std::vector<std::string> types;
            if (left.empty()) {
                std::set<std::string> ts;
                for (const auto& c : codes)
                    for (const auto& t : TypesForCode(c)) ts.insert(t);
                if (ts.size() != 1) return false;
                noun.type = *ts.begin();
            } else if (!ParseNoun(left, &noun) || noun.type.empty()) {
                return false;
            }
            std::vector<ColSpec> specs;
            for (const auto& t : SplitWs(ReplaceAll(noun.type, ",", " "))) {
                ColSpec sp = specFor(t);
                if (sp.ok) specs.push_back(sp);
            }
            if (specs.empty()) return false;
            const ColSpec& first = specs[0];
            // what the question asks of the value
            enum class Op { None, Cmp, Rank, Form, Enum, Bit } op = Op::None;
            std::string cmp;
            double num = 0;
            std::string valuePhrase;
            const bool numeric = !first.array || first.idx >= 0 ? (first.kind == "int" || first.kind == "real" || first.array) &&
                                                                      first.flagKind.empty() && first.enumKind.empty() && first.bitName.empty()
                                                                : false;
            if (!first.bitName.empty()) {
                op = Op::Bit;
            } else if (rank && numeric) {
                op = Op::Rank;
            } else if (numeric) {
                static const std::vector<std::pair<std::vector<std::string>, std::string>> ops = {
                    {{"greater", "than", "or", "equal", "to"}, ">="}, {{"at", "least"}, ">="}, {{"greater", "than"}, ">"}, {{"more", "than"}, ">"},
                    {{"higher", "than"}, ">"}, {{"above"}, ">"}, {{"over"}, ">"}, {{"fewer", "than"}, "<"}, {{"less", "than"}, "<"}, {{"lower", "than"}, "<"},
                    {{"below"}, "<"}, {{"under"}, "<"}, {{"at", "most"}, "<="}, {{"equal", "to"}, "="}, {{"equals"}, "="}, {{"equal"}, "="}, {{"exactly"}, "="}};
                size_t used = 0;
                while (!right.empty() && In(right[0], {"level", "skill"}) && false) right.erase(right.begin());
                for (const auto& [ph, o] : ops)
                    if (right.size() >= ph.size() && std::equal(ph.begin(), ph.end(), right.begin())) {
                        cmp = o, used = ph.size();
                        break;
                    }
                if (cmp.empty()) cmp = "=";
                if (used >= right.size() || right[used].empty() || !(isdigit(static_cast<unsigned char>(right[used][0])) || right[used][0] == '-')) return false;
                num = atof(right[used].c_str());
                for (size_t i = used + 1; i < right.size(); ++i)  // only a unit may follow the number
                    if (!In(right[i], {"gold", "points", "pts", "point", "percent", "%", "hp", "units", "lbs"})) return false;
                op = Op::Cmp;
            } else if (first.kind == "formid" && !right.empty()) {
                op = Op::Form;
                valuePhrase = Join(right, " ");
            } else if (!first.enumKind.empty() && !right.empty()) {
                op = Op::Enum;
                valuePhrase = Join(right, " ");
            } else {
                return false;
            }
            std::string pno;
            if (!pluginName.empty()) {
                pno = Scalar("SELECT plugin_no FROM plugins WHERE name = ?1 COLLATE NOCASE", {pluginName});
                if (pno.empty()) {
                    a->kind = Answer::Kind::Unknown;
                    a->message = "No plugin named " + pluginName + " in this database.";
                    return true;
                }
                pluginName = Scalar("SELECT name FROM plugins WHERE plugin_no = ?1", {pno});
            }
            std::string valueText;  // for the headline
            std::vector<std::pair<double, std::vector<std::string>>> collected;
            for (const auto& sp : specs) {
                for (const auto& t : tempTables) Exec("DELETE FROM " + t);
                typeFilter.clear();
                Exec("INSERT INTO s_type VALUES(NULL, '" + sp.type + "')");
                FillNoun(noun);
                std::string val;
                if (sp.array) val = "CAST(json_extract(n.\"" + sp.col + "\", '$[" + std::to_string(sp.idx) + "]') AS INTEGER)";
                else if (op == Op::Bit) {
                    int bit = -1;
                    for (const auto& [b, label] : FlagValues(sp.flagKind))
                        if (Squash2(label) == Squash2(sp.bitName)) bit = static_cast<int>(b);
                    if (bit < 0) return false;
                    val = "((n.\"" + sp.col + "\" >> " + std::to_string(bit) + ") & 1)";
                } else {
                    val = "n.\"" + sp.col + "\"";
                }
                std::string cond;
                if (op == Op::Cmp) {
                    char nb[48];
                    snprintf(nb, sizeof nb, "%.10g", num);
                    cond = " AND v " + cmp + " " + nb;
                }
                else if (op == Op::Bit) cond = std::string(" AND v = ") + (negate ? "0" : "1");
                else if (op == Op::Form) {
                    std::vector<int64_t> keys = FormsNamed(valuePhrase);
                    if (keys.empty()) {
                        pendingUnknown = "No record is named \"" + valuePhrase + "\".";  // said only when no other reading works
                        return false;
                    }
                    std::string list;
                    for (int64_t k : keys) list += (list.empty() ? "" : ",") + std::to_string(k);
                    cond = " AND v IN (" + list + ")";
                    valueText = keys.size() == 1 ? Label(keys[0]) : valuePhrase;
                } else if (op == Op::Enum) {
                    std::string list;
                    for (const auto& [pos, label] : EnumValues(sp.enumKind))
                        if (Squash2(label) == Squash2(valuePhrase)) list += (list.empty() ? "" : ",") + std::to_string(pos);
                    if (list.empty()) {
                        std::vector<std::string> opts;
                        for (const auto& [pos, label] : EnumValues(sp.enumKind)) opts.push_back(label);
                        pendingUnknown = "\"" + valuePhrase + "\" is not one of: " + Join(opts, ", ");
                        return false;
                    }
                    cond = " AND v IN (" + list + ")";
                    valueText = valuePhrase;
                }
                std::string sql = "SELECT f.form_key, " + val + " AS v" + cavCols(sp) + " FROM forms f JOIN \"" + sp.table +
                                  "\" n ON n.id = f.id WHERE f.is_winner AND " + typeFilter + " AND " + val + " IS NOT NULL" + cond;
                if (!pno.empty()) {
                    bool from = pluginWord == "from" || pluginWord == "by" || pluginWord == "added by";
                    sql += from ? " AND (f.form_key >> 24) = " + pno : " AND EXISTS(SELECT 1 FROM forms x WHERE x.form_key = f.form_key AND x.plugin_no = " + pno + ")";
                    scopeText = std::string(from ? " added by " : " in ") + pluginName;
                }
                sql += std::string(" ORDER BY v ") + (op == Op::Rank && !rankDesc ? "ASC" : "DESC") + ", f.form_key";
                if (op == Op::Rank) sql += " LIMIT " + std::to_string(std::max<int64_t>(1, topN));
                for (const auto& r : Rows(sql, {})) {
                    ++subjectsN;
                    const std::vector<std::string> cav(r.begin() + 2, r.end());
                    const std::string note = RowNote(sp, cav);
                    dnamStats = dnamStats || IsDnamStat(sp);
                    if (!note.empty()) ++caveats;
                    collected.push_back({atof(r[1].c_str()), {Label(std::atoll(r[0].c_str())), fieldTitle(sp, static_cast<size_t>(std::max(0, sp.idx))), ShowValue(sp, r[1]), note}});
                }
            }
            for (const auto& t : tempTables) Exec("DELETE FROM " + t);
            if (op == Op::Rank) {
                std::stable_sort(collected.begin(), collected.end(), [&](const auto& x, const auto& y) { return rankDesc ? x.first > y.first : x.first < y.first; });
                if (static_cast<int64_t>(collected.size()) > topN) collected.resize(static_cast<size_t>(std::max<int64_t>(1, topN)));
            }
            for (auto& c : collected) a->table.rows.push_back(c.second);
            const std::string sk = fieldTitle(first, static_cast<size_t>(std::max(0, first.idx)));
            std::string who = Join(noun.labels, ", ");
            who = (who.empty() ? "" : who + " ") + noun.type;
            static const std::map<std::string, std::string> words = {{">", "above"}, {">=", "at least"}, {"<", "below"}, {"<=", "at most"}, {"=", "exactly"}};
            const std::string n = std::to_string(a->table.rows.size());
            if (op == Op::Rank) headline = std::string(rankDesc ? "Top " : "Bottom ") + n + " " + who + scopeText + " by " + sk;
            else if (op == Op::Cmp) headline = n + " " + who + scopeText + " with " + sk + " " + words.at(cmp) + " " + Num(num);
            else if (op == Op::Bit) headline = n + " " + who + scopeText + (negate ? " without " : " with ") + sk;
            else headline = n + " " + who + scopeText + " with " + sk + " " + valueText;
            a->countValue = static_cast<int64_t>(a->table.rows.size());
        }
        a->kind = Answer::Kind::Rows;
        a->unit = "rows";
        if (ownerMode) a->countValue = static_cast<int64_t>(a->table.rows.size());
        a->resolved = headline;
        if (dnamStats) {
            a->resolved += caveats ? ": " + std::to_string(caveats) + " of " + std::to_string(subjectsN) +
                                         " use auto-calc stats or template stats (marked in the note column): the game does not use their DNAM values"
                                   : "";
            footer = "Values are the NPC's DNAM values. For an NPC with ACBS \"auto-calc stats\", or a template that supplies stats, the game does not use "
                     "them; those rows are marked and no auto-calc value is computed.";
            bool basePool = false;
            for (const auto& c : codes) basePool = basePool || c == "DNAM.health" || c == "DNAM.magicka" || c == "DNAM.stamina";
            if (basePool)
                footer += " DNAM health / magicka / stamina are base values the game adds to what the class and the level give (with the ACBS offsets); "
                          "they are not the in-game totals.";
            a->note = footer;
        }
        a->total = static_cast<int64_t>(a->table.rows.size());
        a->offset = std::min<int64_t>(offset, a->total);
        if (page > 0 || offset > 0) {
            std::vector<std::vector<std::string>> rows;
            for (int64_t i = a->offset; i < a->total && (page <= 0 || i < a->offset + page); ++i) rows.push_back(a->table.rows[static_cast<size_t>(i)]);
            a->table.rows = rows;
        }
        a->interpreted = question;
        a->sql = "(column question)";
        Interpretation in;
        in.family = "x_field";
        in.slots.push_back({"q", "text", question, -1});
        in.score = 1.0;
        a->interp = in;
        return true;
    }
    // npcs in the CompanionsFaction / female npcs in the Companions faction: the name is a FACT record, the field is SNAM.
    bool MemberQuestion(const std::string& question, int64_t offset, int64_t page, Answer* a) {
        if (!hasPlugins) return false;
        std::string s = Lower(question);
        for (char& c : s)
            if (c == '?' || c == '!' || c == ',' || c == ';' || c == '"') c = ' ';
        static const std::regex plRe("(?:^|\\s)(added\\s+by|from|by|in|of|within|inside)\\s+([^\\s]+\\.(?:esm|esp|esl))(?=\\s|$)");
        std::smatch m;
        std::string pluginName, pluginWord;
        if (std::regex_search(s, m, plRe)) {
            pluginWord = m[1].str();
            pluginName = m[2].str();
            s = m.prefix().str() + " " + m.suffix().str();
        }
        std::vector<std::string> w = QWords(s);
        size_t c = w.size();
        for (size_t i = 1; i < w.size(); ++i)
            if (In(w[i], {"in", "of", "belonging"}) || (w[i] == "to" && In(w[i - 1], {"belonging", "belong", "belongs"}))) {
                c = i;
                break;
            }
        if (c == w.size()) return false;
        std::vector<std::string> left(w.begin(), w.begin() + c), right(w.begin() + c + 1, w.end());
        size_t b = 0;
        while (b < left.size() && In(left[b], {"how", "many", "number", "of", "count", "list", "show", "me", "which", "what", "whats", "what's", "all", "the", "give", "tell", "total", "are", "there", "is", "do", "does", "a", "an", "any", "members", "member"}))
            ++b;
        left.erase(left.begin(), left.begin() + b);
        while (!right.empty() && In(right[0], {"the", "a", "an", "to"})) right.erase(right.begin());
        while (!right.empty() && In(right.back(), {"faction", "factions"})) right.pop_back();
        if (left.empty() || right.empty()) return false;
        Noun noun;
        if (!ParseNoun(left, &noun) || noun.type.empty()) return false;
        std::vector<int64_t> keys;
        for (int64_t k : FormsNamed(Join(right, " "), "FACT")) keys.push_back(k);
        if (keys.empty()) return false;
        FieldTable ft;
        const std::string type = SplitWs(ReplaceAll(noun.type, ",", " "))[0];
        if (!FieldTableFor(type, "SNAM", &ft)) return false;
        std::string pno;
        if (!pluginName.empty()) {
            pno = Scalar("SELECT plugin_no FROM plugins WHERE name = ?1 COLLATE NOCASE", {pluginName});
            if (pno.empty()) {
                a->kind = Answer::Kind::Unknown;
                a->message = "No plugin named " + pluginName + " in this database.";
                return true;
            }
            pluginName = Scalar("SELECT name FROM plugins WHERE plugin_no = ?1", {pno});
        }
        for (const auto& t : tempTables) Exec("DELETE FROM " + t);
        typeFilter.clear();
        Exec("INSERT INTO s_type VALUES(NULL, '" + type + "')");
        FillNoun(noun);
        std::string list, extraCols;
        for (int64_t k : keys) list += (list.empty() ? "" : ",") + std::to_string(k);
        for (const auto& x : ft.extra) extraCols += ", c.\"" + x + "\"";
        std::string sql = "SELECT f.form_key, c.\"" + ft.entryCol + "\"" + extraCols + " FROM forms f JOIN \"" + ft.phys +
                          "\" c ON c.form_id = f.id WHERE f.is_winner AND " + typeFilter + " AND c.\"" + ft.entryCol + "\" IN (" + list + ")";
        std::string scopeText;
        if (!pno.empty()) {
            bool from = pluginWord == "from" || pluginWord == "by" || pluginWord == "added by";
            sql += from ? " AND (f.form_key >> 24) = " + pno : " AND EXISTS(SELECT 1 FROM forms x WHERE x.form_key = f.form_key AND x.plugin_no = " + pno + ")";
            scopeText = std::string(from ? " added by " : " in ") + pluginName;
        }
        sql += " ORDER BY f.form_key";
        a->table = Table{};
        a->table.columns = {"record", "faction", "detail"};
        a->table.numeric = {false, false, false};
        for (const auto& r : Rows(sql, {})) {
            std::vector<std::string> det;
            for (size_t i = 0; i < ft.extra.size() && i + 2 < r.size(); ++i)
                if (!r[i + 2].empty()) det.push_back(ft.extra[i] + " " + r[i + 2]);
            a->table.rows.push_back({Label(std::atoll(r[0].c_str())), Label(std::atoll(r[1].c_str())), Join(det, ", ")});
        }
        for (const auto& t : tempTables) Exec("DELETE FROM " + t);
        std::string who = Join(noun.labels, ", ");
        who = (who.empty() ? "" : who + " ") + type;
        a->kind = Answer::Kind::Rows;
        a->unit = "records";
        a->countValue = static_cast<int64_t>(a->table.rows.size());
        a->resolved = std::to_string(a->table.rows.size()) + " " + who + scopeText + " in " + (keys.size() == 1 ? Label(keys[0]) : Join(right, " "));
        a->total = static_cast<int64_t>(a->table.rows.size());
        a->offset = std::min<int64_t>(offset, a->total);
        if (page > 0 || offset > 0) {
            std::vector<std::vector<std::string>> rows;
            for (int64_t i = a->offset; i < a->total && (page <= 0 || i < a->offset + page); ++i) rows.push_back(a->table.rows[static_cast<size_t>(i)]);
            a->table.rows = rows;
        }
        a->interpreted = question;
        a->sql = "(faction membership)";
        Interpretation in;
        in.family = "x_field";
        in.slots.push_back({"q", "text", question, -1});
        in.score = 1.0;
        a->interp = in;
        return true;
    }
    bool FieldQuestion(const std::string& question, int64_t offset, int64_t page, Answer* a) {
        size_t total = 1;
        for (size_t pick = 0; pick < total; ++pick)
            if (FieldOnce(question, offset, page, a, pick, &total)) return true;
        return false;
    }
    std::string pendingUnknown;
    bool ColumnQuestion(const std::string& question, int64_t offset, int64_t page, Answer* a) {
        size_t total = 1;
        pendingUnknown.clear();
        for (size_t pick = 0; pick < total; ++pick)
            if (ColumnOnce(question, offset, page, a, pick, &total)) return true;
        if (!pendingUnknown.empty()) {
            a->kind = Answer::Kind::Unknown;
            a->message = pendingUnknown;
            return true;
        }
        return false;
    }
    bool AnyFieldQuestion(const std::string& q, int64_t offset, int64_t page, Answer* a) {
        return LivesQuestion(q, offset, page, a) || FormListQuestion(q, offset, page, a) || LeveledListQuestion(q, offset, page, a) || SpellTierQuestion(q, offset, page, a) || FactionShortcutQuestion(q, offset, page, a) || PlaceQuestion(q, offset, page, a) || WorldThingsQuestion(q, offset, page, a) || RelationQuestion(q, offset, page, a) || BookQuestion(q, offset, page, a) || RaceBonusQuestion(q, offset, page, a) || ColumnQuestion(q, offset, page, a) ||
               FieldQuestion(q, offset, page, a) || MemberQuestion(q, offset, page, a);
    }

    // ------------------------------------------------------------ books that teach, race skill bonuses
    // book.data_flags bit 0 "Teaches Skill": data_teaches = an actor value 6..23 (the skill words' index + 6);
    // bit 2 "Teaches Spell": data_teaches = the spell's form key. A spell's school is the magic skill (actor value) of
    // its first effect's MGEF. race.data_skill_boosts = JSON [{skill: actor value or -1, boost}].
    //   books that teach smithing / how many skill books for each skill / spell tomes that teach a destruction spell /
    //   what does <book> teach / which book teaches Firebolt / Nord's skill bonuses / races with a smithing bonus
    std::string SkillNameOfAv(int64_t av) {
        auto& names = elemNames["DNAM.skill_values"];
        auto it = names.find(static_cast<int>(av - 6));
        return it == names.end() ? "" : Cap(it->second);
    }
    // a skill word in the question: its slot (0..17) and where it is
    bool FindSkillWord(const std::vector<std::string>& w, int* idx, size_t* pos, size_t* len) {
        *len = 0;
        for (size_t i = 0; i < w.size(); ++i)
            for (const auto& [key, cs] : fieldWords) {
                std::vector<std::string> kw = SplitWs(key);
                if (kw.empty() || kw.size() <= *len || i + kw.size() > w.size()) continue;
                bool ok = true;
                for (size_t j = 0; j < kw.size() && ok; ++j) ok = Singular(w[i + j]) == kw[j];
                if (!ok) continue;
                for (const auto& c : cs)
                    if (c.compare(0, 18, "DNAM.skill_values[") == 0) *idx = atoi(c.c_str() + 18), *pos = i, *len = kw.size();
            }
        return *len > 0;
    }
    std::string SpellSchool(int64_t spell) {
        const ItemInfo ii = Item(spell);
        auto e = Rows("SELECT efid FROM t_spel_efid WHERE form_id = ?1 ORDER BY idx LIMIT 1", {std::to_string(ii.id)});
        if (e.empty() || e[0][0].empty()) return "";
        const int64_t mg = std::atoll(e[0][0].c_str());
        auto m = Rows("SELECT data_magic_skill FROM t_mgef WHERE id = ?1", {std::to_string(Item(mg).id)});
        return m.empty() || m[0][0].empty() ? "" : SkillNameOfAv(std::atoll(m[0][0].c_str()));
    }
    void FinishRows(Answer* a, const std::string& q, int64_t offset, int64_t page, const std::string& headline) {
        a->kind = Answer::Kind::Rows;
        a->unit = "rows";
        a->resolved = headline;
        a->total = static_cast<int64_t>(a->table.rows.size());
        a->countValue = a->total;
        a->offset = std::min<int64_t>(offset, a->total);
        if (page > 0 || offset > 0) {
            std::vector<std::vector<std::string>> rows;
            for (int64_t i = a->offset; i < a->total && (page <= 0 || i < a->offset + page); ++i) rows.push_back(a->table.rows[static_cast<size_t>(i)]);
            a->table.rows = rows;
        }
        a->interpreted = q;
        Interpretation in;
        in.family = "x_field";
        in.slots.push_back({"q", "text", q, -1});
        in.score = 1.0;
        a->interp = in;
    }

    bool BookQuestion(const std::string& question, int64_t offset, int64_t page, Answer* a) {
        if (!hasPlugins || Scalar("SELECT 1 FROM st_tables WHERE data_table = 't_book'", {}).empty()) return false;
        std::string s = Lower(question);
        for (char& c : s)
            if (c == '?' || c == '!' || c == ',' || c == ';' || c == '"' || c == '-') c = ' ';
        std::vector<std::string> w = QWords(s);
        bool teach = false, skillBook = false, spellTome = false, many = false, perSkill = false;
        size_t teachAt = w.size();
        for (size_t i = 0; i < w.size(); ++i) {
            if (In(w[i], {"teach", "teaches", "teaching", "taught"}) && !teach) teach = true, teachAt = i;
            if (Singular(w[i]) == "book" && i > 0 && w[i - 1] == "skill") skillBook = true;
            if ((Singular(w[i]) == "tome" && i > 0 && w[i - 1] == "spell") || w[i] == "spellbook" || w[i] == "spellbooks" || w[i] == "spell" && i + 1 < w.size() && Singular(w[i + 1]) == "book") spellTome = true;
            if (In(w[i], {"many", "number", "count", "total"})) many = true;
            if (i + 1 < w.size() && In(w[i], {"each", "per", "every", "by"}) && w[i + 1] == "skill") perSkill = true;
        }
        if (!teach && !skillBook && !spellTome) return false;
        bool bookWord = false;
        for (const auto& t : w) bookWord = bookWord || Singular(t) == "book" || Singular(t) == "tome" || t == "spellbook" || t == "spellbooks";
        int sIdx = -1;
        size_t sPos = 0, sLen = 0;
        const bool hasSkill = FindSkillWord(w, &sIdx, &sPos, &sLen);
        std::vector<int64_t> bookKeys, spellKeys;
        std::string schoolWanted;
        // what does <book> teach
        if (teach && !bookWord || (teach && teachAt >= 3 && w[0] == "what" && In(w[1], {"does", "do"}))) {
            size_t from = (w.size() > 2 && In(w[1], {"does", "do"})) ? 2 : 0;
            std::string name = Join(std::vector<std::string>(w.begin() + from, w.begin() + teachAt), " ");
            for (int64_t k : FormsNamed(name, "BOOK")) bookKeys.push_back(k);
            if (bookKeys.empty()) return false;
        } else if (teach) {
            // which book teaches <thing>: a skill word, a school ("a destruction spell"), or a spell's name
            std::vector<std::string> rest(w.begin() + teachAt + 1, w.end());
            while (!rest.empty() && In(rest[0], {"a", "an", "the", "any", "me", "you"})) rest.erase(rest.begin());
            if (!hasSkill || sPos < teachAt) {
                if (!rest.empty()) {
                    std::string nm = Join(rest, " ");
                    for (int64_t k : FormsNamed(nm, "SPEL")) spellKeys.push_back(k);
                    if (spellKeys.empty() && !(skillBook || spellTome)) {
                        a->kind = Answer::Kind::Unknown;
                        a->message = "No spell or skill named \"" + nm + "\".";
                        return true;
                    }
                }
            }
            if (hasSkill && sPos > teachAt) {
                bool spellWord = false;
                for (size_t i = sPos + sLen; i < w.size(); ++i) spellWord = spellWord || Singular(w[i]) == "spell";
                if (spellWord || spellTome) schoolWanted = SkillNameOfAv(sIdx + 6);
            }
        }
        std::string cond = "(b.data_flags & 5) <> 0";
        if (skillBook && !spellTome) cond = "(b.data_flags & 1) <> 0";
        if (spellTome && !skillBook) cond = "(b.data_flags & 4) <> 0";
        if (!schoolWanted.empty()) cond = "(b.data_flags & 4) <> 0";
        else if (hasSkill && spellKeys.empty() && bookKeys.empty()) cond = "(b.data_flags & 1) <> 0 AND b.data_teaches = " + std::to_string(sIdx + 6);
        if (!spellKeys.empty()) {
            std::string l;
            for (int64_t k : spellKeys) l += (l.empty() ? "" : ",") + std::to_string(k);
            cond = "(b.data_flags & 4) <> 0 AND b.data_teaches IN (" + l + ")";
        }
        if (!bookKeys.empty()) {
            std::string l;
            for (int64_t k : bookKeys) l += (l.empty() ? "" : ",") + std::to_string(k);
            cond = "f.form_key IN (" + l + ") AND (b.data_flags & 5) <> 0";
        }
        auto rows = Rows("SELECT f.form_key, b.data_flags, b.data_teaches FROM forms f JOIN t_book b ON b.id = f.id "
                         "WHERE f.is_winner AND f.type = 'BOOK' AND " + cond + " ORDER BY b.data_flags & 1 DESC, b.data_teaches, f.form_key",
                         {});
        if (rows.empty() && !bookKeys.empty()) {
            a->kind = Answer::Kind::Info;
            a->message = "That book teaches nothing through its data (its flags have neither \"Teaches Skill\" nor \"Teaches Spell\"); a script may do it.";
            return true;
        }
        a->table = Table{};
        a->note = "A skill book's data_teaches is an actor value (6 One-Handed .. 23 Enchanting); a spell tome's is the spell. A spell's school is the school of its first effect.";
        if (perSkill && !spellTome) {
            std::map<int64_t, int64_t> perAv;
            for (const auto& r : rows)
                if (std::atoll(r[1].c_str()) & 1) ++perAv[std::atoll(r[2].c_str())];
            a->table.columns = {"skill", "books"};
            a->table.numeric = {false, true};
            for (const auto& [av, n] : perAv) a->table.rows.push_back({SkillNameOfAv(av).empty() ? "actor value " + std::to_string(av) : SkillNameOfAv(av), std::to_string(n)});
            FinishRows(a, question, offset, page, "Skill books for each skill: " + std::to_string(rows.size()) + " books in " + std::to_string(perAv.size()) + " skills");
            return true;
        }
        a->table.columns = {"book", "teaches", "kind", "school"};
        a->table.numeric = {false, false, false, false};
        int64_t nSkill = 0, nSpell = 0;
        for (const auto& r : rows) {
            const int64_t key = std::atoll(r[0].c_str()), fl = std::atoll(r[1].c_str()), tv = std::atoll(r[2].c_str());
            if (fl & 1) {
                ++nSkill;
                a->table.rows.push_back({Label(key), SkillNameOfAv(tv).empty() ? "actor value " + std::to_string(tv) : SkillNameOfAv(tv), "skill", ""});
            } else if (fl & 4) {
                const std::string school = SpellSchool(tv);
                if (!schoolWanted.empty() && school != schoolWanted) continue;
                ++nSpell;
                a->table.rows.push_back({Label(key), tv ? Label(tv) : "none", "spell", school});
            }
        }
        std::string head = std::to_string(a->table.rows.size()) + " books";
        if (!bookKeys.empty()) head = "What " + std::to_string(bookKeys.size()) + (bookKeys.size() == 1 ? " book teaches" : " books teach");
        else if (!spellKeys.empty()) head += " teach that spell";
        else if (!schoolWanted.empty()) head += " teach a " + schoolWanted + " spell";
        else if (hasSkill) head += " teach " + SkillNameOfAv(sIdx + 6);
        else if (skillBook && !spellTome) head += " teach a skill";
        else if (spellTome && !skillBook) head += " teach a spell";
        else head += " teach a skill (" + std::to_string(nSkill) + ") or a spell (" + std::to_string(nSpell) + ")";
        (void)many;
        FinishRows(a, question, offset, page, head);
        return true;
    }

    bool RaceBonusQuestion(const std::string& question, int64_t offset, int64_t page, Answer* a) {
        if (!hasPlugins || Scalar("SELECT 1 FROM st_columns WHERE table_name = 'race' AND column_name = 'data_skill_boosts'", {}).empty()) return false;
        std::string s = Lower(question);
        for (char& c : s)
            if (c == '?' || c == '!' || c == ',' || c == ';' || c == '"' || c == '-') c = ' ';
        std::vector<std::string> w = QWords(s);
        bool bonus = false, raceWord = false;
        size_t bonusAt = w.size();
        for (size_t i = 0; i < w.size(); ++i) {
            if (In(w[i], {"bonus", "bonuses", "boost", "boosts", "bonuss"}) && !bonus) bonus = true, bonusAt = i;
            if (Singular(w[i]) == "race") raceWord = true;
        }
        if (!bonus) return false;
        int sIdx = -1;
        size_t sPos = 0, sLen = 0;
        const bool hasSkill = FindSkillWord(w, &sIdx, &sPos, &sLen);
        bool skillWord = false;
        for (size_t i = 0; i + 1 < w.size(); ++i) skillWord = skillWord || (w[i] == "skill" && i + 1 == bonusAt);
        if (!skillWord && !hasSkill) return false;
        // an owner: Nord's skill bonuses / skill bonuses of Nord
        std::string owner;
        size_t skillAt = skillWord ? bonusAt - 1 : bonusAt;
        if (skillAt > 0 && EndsWith(w[skillAt - 1], "'s") && w[skillAt - 1].size() > 2) owner = w[skillAt - 1].substr(0, w[skillAt - 1].size() - 2);
        else if (bonusAt + 1 < w.size() && w[bonusAt + 1] == "of")
            for (size_t i = bonusAt + 2; i < w.size(); ++i)
                if (!(owner.empty() && In(w[i], {"the", "race"})) && w[i] != "race") owner += (owner.empty() ? "" : " ") + w[i];
        a->table = Table{};
        a->table.columns = {"race", "skill", "bonus"};
        a->table.numeric = {false, false, true};
        std::string head;
        auto skillOf = [&](int64_t av) { return SkillNameOfAv(av).empty() ? "actor value " + std::to_string(av) : SkillNameOfAv(av); };
        if (!owner.empty() && !hasSkill) {
            std::vector<int64_t> keys;
            for (int64_t k : FormsNamed(owner, "RACE")) keys.push_back(k);
            if (keys.empty()) return false;
            for (int64_t k : keys) {
                auto r = Rows("SELECT data_skill_boosts FROM t_race WHERE id = ?1", {std::to_string(Item(k).id)});
                if (r.empty()) continue;
                Value v;
                std::string err;
                if (!ParseJson(r[0][0], &v, &err)) continue;
                for (const auto& x : v.Items()) {
                    int64_t av = -1, bo = 0;
                    if (const Value* sk = x.Find("skill")) sk->ToInt(&av);
                    if (const Value* bv = x.Find("boost")) bv->ToInt(&bo);
                    if (av >= 6 && av <= 23 && bo != 0) a->table.rows.push_back({Label(k), skillOf(av), (bo > 0 ? "+" : "") + std::to_string(bo)});
                }
            }
            head = "Skill bonuses of " + (keys.size() == 1 ? Label(keys[0]) : owner);
        } else {
            std::string cond = hasSkill ? " AND json_extract(j.value, '$.skill') = " + std::to_string(sIdx + 6) : " AND json_extract(j.value, '$.skill') BETWEEN 6 AND 23";
            auto rows = Rows("SELECT f.form_key, json_extract(j.value, '$.skill'), json_extract(j.value, '$.boost') FROM forms f JOIN t_race r ON r.id = f.id, json_each(r.data_skill_boosts) j WHERE f.is_winner AND f.type = 'RACE' AND json_extract(j.value, '$.boost') <> 0" + cond +
                             " ORDER BY json_extract(j.value, '$.boost') DESC, f.form_key", {});
            for (const auto& r : rows) {
                const int64_t bo = std::atoll(r[2].c_str());
                a->table.rows.push_back({Label(std::atoll(r[0].c_str())), skillOf(std::atoll(r[1].c_str())), (bo > 0 ? "+" : "") + std::to_string(bo)});
            }
            head = std::to_string(rows.size()) + " race skill bonuses" + (hasSkill ? " to " + skillOf(sIdx + 6) : "");
        }
        (void)raceWord;
        FinishRows(a, question, offset, page, head);
        a->sql = "(race skill bonuses)";
        return true;
    }

    // ------------------------------------------------------------ spell tiers
    // Novice / Apprentice / Adept / Expert / Master, decided from the data, never guessed:
    //   1. the spell's half-cost perk (SPEL SPIT half_cost_perk): its EditorID ends in the tier's skill number
    //      (MAG_Elementalist50 = 50), else its name holds a tier word ("Master Conjuration");
    //   2. else the minimum skill level (MGEF data_min_skill_level) of the spell's costliest effect, which is the one
    //      with the largest base cost x magnitude x duration (a missing magnitude or duration counts as 1); only the
    //      exact levels 0 / 25 / 50 / 75 / 100 name a tier (0 Novice, 25 Apprentice, 50 Adept, 75 Expert, 100 Master).
    // A spell with neither is left out and counted. Spells where the perk and the MGEF level name different tiers are
    // counted too ("spell tier conflicts" lists them). The school is the first effect's magic skill, as for tomes.
    struct SpellTier {
        int64_t key = 0;
        int perkTier = -1, mgefTier = -1, tier = -1, spellType = -1;
        int64_t level = -1, school = -1;
        std::string perk;  // the half-cost perk's EditorID
    };
    std::vector<SpellTier> spellTiers;
    bool spellTiersBuilt = false;
    static std::string TierName(int t) {
        static const char* n[] = {"Novice", "Apprentice", "Adept", "Expert", "Master"};
        return t >= 0 && t < 5 ? n[t] : "";
    }
    static int TierOfLevel(int64_t l) { return l == 0 ? 0 : l == 25 ? 1 : l == 50 ? 2 : l == 75 ? 3 : l == 100 ? 4 : -1; }
    void BuildSpellTiers() {
        if (spellTiersBuilt) return;
        spellTiersBuilt = true;
        spellTiers.clear();
        std::map<int64_t, int> perkCache;
        std::map<int64_t, std::string> perkEdid;
        auto perkTierOf = [&](int64_t pk) {
            auto it = perkCache.find(pk);
            if (it != perkCache.end()) return it->second;
            std::string edid = Scalar("SELECT edid FROM forms WHERE form_key = ?1 AND is_winner", {std::to_string(pk)});
            std::string name = hasNameIndex ? Scalar("SELECT name FROM form_names WHERE form_key = ?1 AND name IS NOT NULL LIMIT 1", {std::to_string(pk)}) : "";
            if (edid == "\x01") edid.clear();
            if (name == "\x01") name.clear();
            perkEdid[pk] = edid;
            int tier = -1;
            size_t e = edid.size();
            while (e > 0 && isdigit(static_cast<unsigned char>(edid[e - 1]))) --e;
            if (e < edid.size()) tier = TierOfLevel(atoll(edid.c_str() + e));
            if (tier < 0) {
                const std::string l = Lower(name + " " + edid);
                static const char* words[] = {"novice", "apprentice", "adept", "expert", "master"};
                for (int i = 0; i < 5; ++i)
                    if (l.find(words[i]) != std::string::npos) tier = i;
            }
            return perkCache[pk] = tier;
        };
        auto rows = Rows("SELECT f.form_key, s.spit_half_cost_perk, s.spit_spell_type, e.idx, t.magnitude, t.duration, m.data_base_cost, m.data_min_skill_level, m.data_magic_skill "
                         "FROM forms f JOIN t_spel s ON s.id = f.id "
                         "LEFT JOIN t_spel_efid e ON e.form_id = f.id "
                         "LEFT JOIN t_spel_efit t ON t.form_id = e.form_id AND t.idx = e.idx "
                         "LEFT JOIN forms mf ON mf.form_key = e.efid AND mf.is_winner "
                         "LEFT JOIN t_mgef m ON m.id = mf.id "
                         "WHERE f.is_winner AND f.type = 'SPEL' ORDER BY f.form_key, e.idx",
                         {});
        int64_t cur = -1;
        double bestCost = -1;
        int64_t firstIdx = INT64_MAX;
        SpellTier st;
        auto flush = [&]() {
            if (cur < 0) return;
            // the MGEF level only tiers a real spell (type Spell); abilities, powers, diseases... have no school tier unless a perk says so
            st.tier = st.perkTier >= 0 ? st.perkTier : (st.spellType == 0 ? st.mgefTier : -1);
            spellTiers.push_back(st);
        };
        for (const auto& r : rows) {
            const int64_t key = std::atoll(r[0].c_str());
            if (key != cur) {
                flush();
                cur = key;
                st = SpellTier();
                st.key = key;
                bestCost = -1;
                firstIdx = INT64_MAX;
                st.spellType = r[2].empty() ? -1 : atoi(r[2].c_str());
                if (!r[1].empty() && r[1] != "0") {
                    const int64_t pk = std::atoll(r[1].c_str());
                    st.perkTier = perkTierOf(pk);
                    st.perk = perkEdid[pk];
                }
            }
            if (r[3].empty() || r[7].empty()) continue;
            const int64_t idx = std::atoll(r[3].c_str());
            const double cost = atof(r[6].c_str()) * std::max(1.0, atof(r[4].c_str())) * std::max(1.0, atof(r[5].c_str()));
            if (idx < firstIdx && !r[8].empty()) firstIdx = idx, st.school = std::atoll(r[8].c_str());
            if (cost > bestCost) {
                bestCost = cost;
                st.level = std::atoll(r[7].c_str());
                st.mgefTier = TierOfLevel(st.level);
            }
        }
        flush();
    }
    std::string TierSource(const SpellTier& t) {
        if (t.perkTier >= 0 && t.tier == t.perkTier) return "half-cost perk " + t.perk + (t.mgefTier >= 0 && t.mgefTier != t.perkTier ? " (MGEF level " + std::to_string(t.level) + " says " + TierName(t.mgefTier) + ")" : "");
        if (t.tier >= 0) return "MGEF minimum skill level " + std::to_string(t.level) + (t.perk.empty() ? "" : " (perk " + t.perk + " names no tier)");
        return "neither a tiered perk nor an exact MGEF level" + (t.level >= 0 ? " (level " + std::to_string(t.level) + ")" : "");
    }
    std::string TierNote(int64_t* nSpell = nullptr) {
        int64_t all = 0, viaPerk = 0, viaMgef = 0, neither = 0, conflicts = 0, spellType = 0, spellNeither = 0, notSpell = 0;
        for (const auto& t : spellTiers) {
            ++all;
            if (t.tier < 0) {
                ++neither;
                if (t.spellType != 0) ++notSpell;
            } else if (t.perkTier >= 0) {
                ++viaPerk;
            } else {
                ++viaMgef;
            }
            if (t.perkTier >= 0 && t.mgefTier >= 0 && t.perkTier != t.mgefTier) ++conflicts;
            if (t.spellType == 0) {
                ++spellType;
                if (t.tier < 0) ++spellNeither;
            }
        }
        if (nSpell) *nSpell = all;
        return "Tier = the half-cost perk's tier when it names one (" + std::to_string(viaPerk) + " spells), else the MGEF minimum skill level of the costliest effect (base cost x magnitude x duration; " +
               std::to_string(viaMgef) + " spells); " + std::to_string(neither) + " of " + std::to_string(all) + " have no tier and are left out: " + std::to_string(spellNeither) + " of the " +
               std::to_string(spellType) + " spells of type Spell have neither a tiered perk nor an exact MGEF level, and " + std::to_string(notSpell) +
               " abilities / powers / diseases etc. have no tiered perk (the MGEF level is only used for type Spell). The perk and the MGEF level name different tiers for " + std::to_string(conflicts) + " spells (\"spell tier conflicts\" lists them).";
    }

    bool SpellTierQuestion(const std::string& question, int64_t offset, int64_t page, Answer* a) {
        if (!hasPlugins || Scalar("SELECT 1 FROM st_tables WHERE data_table = 't_spel_efid'", {}).empty()) return false;
        std::string s = Lower(question);
        for (char& c : s)
            if (c == '?' || c == '!' || c == ',' || c == ';' || c == '"' || c == '-') c = ' ';
        std::vector<std::string> w = QWords(s);
        int tierWord = -1;
        bool spellish = false, tome = false, tierToken = false, each = false, conflictWord = false;
        size_t tierTokenAt = 0;
        static const char* names[] = {"novice", "apprentice", "adept", "expert", "master"};
        for (size_t i = 0; i < w.size(); ++i) {
            for (int t = 0; t < 5; ++t)
                if (w[i] == names[t] || w[i] == std::string(names[t]) + "s") tierWord = t;
            const std::string sg = Singular(w[i]);
            if (sg == "spell" || sg == "tome" || sg == "spellbook" || sg == "scroll") spellish = true;
            if (sg == "tome" || w[i] == "spellbook" || w[i] == "spellbooks") tome = true;
            if (w[i] == "tier" || w[i] == "tiers") tierToken = true, tierTokenAt = i;
            if (In(w[i], {"each", "per", "every", "by"})) each = true;
            if (In(w[i], {"disagree", "disagrees", "conflict", "conflicts", "conflicting", "differ", "differs", "mismatch", "mismatches"})) conflictWord = true;
        }
        if (tierWord < 0 && !tierToken) return false;
        if (tierWord >= 0 && !spellish && !tierToken) return false;
        int sIdx = -1;
        size_t sPos = 0, sLen = 0;
        const bool hasSchool = FindSkillWord(w, &sIdx, &sPos, &sLen) && sIdx >= 12 && sIdx <= 16;
        BuildSpellTiers();
        a->table = Table{};
        std::string head;
        auto schoolOk = [&](const SpellTier& t) { return !hasSchool || t.school == sIdx + 6; };
        auto schoolName = [&](const SpellTier& t) { return t.school >= 0 ? SkillNameOfAv(t.school) : std::string(); };
        if (tierToken && tierWord < 0 && !conflictWord && !each) {
            // which tier is <spell> / <spell>'s tier / tier of <spell>
            std::string name;
            for (size_t i = 0; i < w.size(); ++i)
                if (EndsWith(w[i], "'s") && w[i].size() > 2 && i + 1 == tierTokenAt) {
                    name = w[i].substr(0, w[i].size() - 2);
                    for (size_t j = i; j-- > 0 && !In(w[j], {"the", "what", "which", "is", "of"});) name = w[j] + " " + name;
                }
            if (name.empty())
                for (size_t i = 0; i < w.size(); ++i)
                    if (In(w[i], {"is", "of", "was", "for"}) && i > 0 && i >= tierTokenAt) {
                        std::vector<std::string> rest(w.begin() + i + 1, w.end());
                        while (!rest.empty() && In(rest[0], {"the", "a", "an", "spell"})) rest.erase(rest.begin());
                        name = Join(rest, " ");
                        break;
                    }
            if (name.empty()) return false;
            std::vector<int64_t> keys = FormsNamed(name, "SPEL");
            if (keys.empty()) return false;
            a->table.columns = {"spell", "tier", "school", "decided by"};
            a->table.numeric = {false, false, false, false};
            for (const auto& t : spellTiers)
                if (std::find(keys.begin(), keys.end(), t.key) != keys.end())
                    a->table.rows.push_back({Label(t.key), t.tier >= 0 ? TierName(t.tier) : "unknown", schoolName(t), TierSource(t)});
            if (a->table.rows.empty()) return false;
            head = "Tier of " + (a->table.rows.size() == 1 ? a->table.rows[0][0] : name);
        } else if (conflictWord && tierToken) {
            a->table.columns = {"spell", "perk says", "MGEF level says", "school"};
            a->table.numeric = {false, false, false, false};
            for (const auto& t : spellTiers)
                if (t.perkTier >= 0 && t.mgefTier >= 0 && t.perkTier != t.mgefTier && schoolOk(t))
                    a->table.rows.push_back({Label(t.key), TierName(t.perkTier) + " (" + t.perk + ")", TierName(t.mgefTier) + " (level " + std::to_string(t.level) + ")", schoolName(t)});
            head = std::to_string(a->table.rows.size()) + " spells whose half-cost perk and MGEF level name different tiers";
        } else if (tierWord < 0 && each) {
            std::map<int, int64_t> per;
            int64_t none = 0;
            for (const auto& t : spellTiers)
                if (schoolOk(t) && (!spellish || true)) (t.tier >= 0 ? per[t.tier] : none)++;
            a->table.columns = {"tier", "spells"};
            a->table.numeric = {false, true};
            for (int t = 0; t < 5; ++t) a->table.rows.push_back({TierName(t), std::to_string(per[t])});
            a->table.rows.push_back({"no tier", std::to_string(none)});
            head = "Spells per tier" + std::string(hasSchool ? " (" + SkillNameOfAv(sIdx + 6) + ")" : "");
        } else if (tierWord >= 0 && tome) {
            // spell tomes for expert spells
            std::map<int64_t, const SpellTier*> bySpell;
            for (const auto& t : spellTiers) bySpell[t.key] = &t;
            a->table.columns = {"book", "teaches", "tier", "school"};
            a->table.numeric = {false, false, false, false};
            for (const auto& r : Rows("SELECT f.form_key, b.data_teaches FROM forms f JOIN t_book b ON b.id = f.id "
                                      "WHERE f.is_winner AND f.type = 'BOOK' AND (b.data_flags & 4) <> 0 ORDER BY f.form_key", {})) {
                auto it = bySpell.find(std::atoll(r[1].c_str()));
                if (it == bySpell.end() || it->second->tier != tierWord || !schoolOk(*it->second)) continue;
                a->table.rows.push_back({Label(std::atoll(r[0].c_str())), Label(it->second->key), TierName(tierWord), schoolName(*it->second)});
            }
            head = std::to_string(a->table.rows.size()) + " spell tomes teach a " + TierName(tierWord) + " spell" + (hasSchool ? " of " + SkillNameOfAv(sIdx + 6) : "");
        } else if (tierWord >= 0) {
            a->table.columns = {"spell", "tier", "school", "decided by"};
            a->table.numeric = {false, false, false, false};
            for (const auto& t : spellTiers)
                if (t.tier == tierWord && schoolOk(t)) a->table.rows.push_back({Label(t.key), TierName(t.tier), schoolName(t), TierSource(t)});
            head = std::to_string(a->table.rows.size()) + " " + TierName(tierWord) + (hasSchool ? " " + SkillNameOfAv(sIdx + 6) : "") + " spells";
        } else {
            return false;
        }
        FinishRows(a, question, offset, page, head);
        a->note = TierNote();
        return true;
    }

    // ------------------------------------------------------------ places: cells of a location
    // A place is an LCTN (EditorID or name; "Riverwood" -> RiverwoodLocation) with all its child locations (lctn.pnam
    // is the parent, recursively). Its cells are the winning CELLs whose XLCN is in that tree. An interior (cell
    // data_flags bit 0) without an XLCN is placed through load doors: a REFR whose base is a DOOR and whose xtel_door
    // is the partner door in another cell; the cell holding the partner door belongs to the place when the door sits in
    // one of the place's cells. Door chains (interior -> interior, a cave's second level) are followed; a cell is
    // visited once. Those rows say "via load door from <cell>".
    //   what are the cells of Riverwood / interior cells of Riverwood / exterior cells of Kynesgrove / interiors in Karthwasten
    //   which place is the Sleeping Giant Inn in
    struct PlaceInfo {
        std::string edid;
        int64_t parent = 0;
    };
    std::map<int64_t, PlaceInfo> placeMap;  // winning LCTN -> edid, parent
    bool placesBuilt = false;
    int forcedPick = -1;
    void BuildPlaces() {
        if (placesBuilt) return;
        placesBuilt = true;
        for (const auto& r : Rows("SELECT f.form_key, coalesce(f.edid, ''), coalesce(l.pnam, 0) FROM forms f JOIN t_lctn l ON l.id = f.id "
                                  "WHERE f.is_winner AND f.type = 'LCTN'", {}))
            placeMap[std::atoll(r[0].c_str())] = {r[1], std::atoll(r[2].c_str())};
    }
    bool IsUnder(int64_t loc, const std::set<int64_t>& roots) {
        for (int guard = 0; loc && guard < 40; ++guard) {
            if (roots.count(loc)) return true;
            auto it = placeMap.find(loc);
            if (it == placeMap.end()) return false;
            loc = it->second.parent;
        }
        return false;
    }
    // the locations a place name can mean: an exact EditorID / name / name + "Location", else any that contain it;
    // a location inside another match is not a separate choice
    std::vector<int64_t> FindPlaces(const std::string& name) {
        BuildPlaces();
        const std::string squash = Squash2(name);
        std::vector<int64_t> exact, partial;
        for (const auto& [k, p] : placeMap) {
            const std::string e = Squash2(p.edid);
            std::string nm = hasNameIndex ? Scalar("SELECT name FROM form_names WHERE form_key = ?1 AND name IS NOT NULL LIMIT 1", {std::to_string(k)}) : "";
            if (nm == "\x01") nm.clear();
            const std::string n2 = Squash2(nm);
            if (e == squash || e == squash + "location" || n2 == squash || n2 == "the" + squash) exact.push_back(k);
            else if (e.find(squash) != std::string::npos || n2.find(squash) != std::string::npos) partial.push_back(k);
        }
        std::vector<int64_t> c = exact.empty() ? partial : exact;
        std::set<int64_t> all(c.begin(), c.end());
        std::vector<int64_t> top;
        for (int64_t k : c) {
            std::set<int64_t> others = all;
            others.erase(k);
            if (!IsUnder(placeMap[k].parent, others)) top.push_back(k);  // keep it unless an ancestor is also a match
        }
        return top;
    }
    struct PlaceCell {
        int64_t key;
        bool interior;
        int64_t loc;      // its XLCN (0 = none)
        int64_t viaCell;  // the cell holding the load door it was reached from (0 = by XLCN)
    };

    std::vector<PlaceCell> CellsOfPlace(int64_t place, size_t* byXlcnOut, size_t* treeOut) {
        BuildPlaces();
        std::set<int64_t> tree = {place};
        for (bool grew = true; grew;) {  // the place and every location below it
            grew = false;
            for (const auto& [k, p] : placeMap)
                if (!tree.count(k) && p.parent && tree.count(p.parent)) tree.insert(k), grew = true;
        }
        std::string list;
        for (int64_t k : tree) list += (list.empty() ? "" : ",") + std::to_string(k);
        std::vector<PlaceCell> cells;
        std::set<int64_t> seen;
        for (const auto& r : Rows("SELECT f.form_key, c.data_flags, c.xlcn FROM forms f JOIN t_cell c ON c.id = f.id "
                                  "WHERE f.is_winner AND f.type = 'CELL' AND c.xlcn IN (" + list + ") ORDER BY f.form_key", {})) {
            cells.push_back({std::atoll(r[0].c_str()), (std::atoll(r[1].c_str()) & 1) != 0, std::atoll(r[2].c_str()), 0});
            seen.insert(cells.back().key);
        }
        const size_t byXlcn = cells.size();
        // interiors without an XLCN, through load doors (breadth first from the place's own cells)
        std::vector<int64_t> queue;
        for (const auto& c : cells) queue.push_back(c.key);
        for (size_t qi = 0; qi < queue.size() && queue.size() < 5000; ++qi) {
            const int64_t from = queue[qi];
            for (const auto& d : Rows("SELECT dd.parent_key FROM forms f JOIN t_refr r ON r.id = f.id "
                                      "JOIN forms b ON b.form_key = r.name AND b.is_winner AND b.type = 'DOOR' JOIN forms dd ON dd.form_key = r.xtel_door AND dd.is_winner "
                                      "WHERE f.parent_key = ?1 AND f.is_winner AND f.type = 'REFR' AND r.xtel_door IS NOT NULL", {std::to_string(from)})) {
                if (d[0].empty()) continue;
                const int64_t to = std::atoll(d[0].c_str());
                if (seen.count(to)) continue;
                auto cr = Rows("SELECT data_flags, xlcn FROM t_cell WHERE id = ?1", {std::to_string(Item(to).id)});
                if (cr.empty()) continue;
                const bool inter = (std::atoll(cr[0][0].c_str()) & 1) != 0;
                const int64_t xl = cr[0][1].empty() ? 0 : std::atoll(cr[0][1].c_str());
                if (!inter || xl) continue;  // only an interior with no location of its own is placed by a door
                seen.insert(to);
                cells.push_back({to, true, 0, from});
                queue.push_back(to);
            }
        }
        if (byXlcnOut) *byXlcnOut = byXlcn;
        if (treeOut) *treeOut = tree.size();
        return cells;
    }

    // ------------------------------------------------------------ worlds: cells of a worldspace by its name
    // The "worlds" table of dbq_families.json maps a display name to a worldspace FormID (Plugin.esm:XXXXXX); the
    // FormID is resolved through the database, so a mod that renames the EditorID changes nothing. A name matches
    // case-insensitively, ignoring apostrophes, commas and a leading "the"; the table's EditorID and the record's
    // current one work too. A city also takes "the city of X" and "X city". The cells of a worldspace are the winning
    // CELLs whose parent is the WRLD (all exterior). Asked for the cells themselves, every one of them counts; asked for
    // things in the world, only the cells that hold a placed REFR or a NAVM (most are empty). Interiors have no
    // worldspace and are never included.
    struct WorldHit {
        int64_t key = 0;
        const WorldName* w = nullptr;
        std::string core;  // the place name as asked, without "the", "city of", "city"
        bool cityPhrase = false;
    };
    static std::string WorldNorm(const std::string& s) {
        std::string o;
        const std::string l = Lower(s);
        for (size_t i = 0; i < l.size(); ++i) {
            const unsigned char c = static_cast<unsigned char>(l[i]);
            if (c == '\'' || c == ',' || c == '`') continue;
            if (c == 0xE2 && i + 2 < l.size() && static_cast<unsigned char>(l[i + 1]) == 0x80 &&
                (static_cast<unsigned char>(l[i + 2]) == 0x98 || static_cast<unsigned char>(l[i + 2]) == 0x99)) {
                i += 2;  // a curly apostrophe
                continue;
            }
            o += isspace(c) ? ' ' : static_cast<char>(c);
        }
        std::vector<std::string> w = SplitWs(o);
        while (!w.empty() && w[0] == "the") w.erase(w.begin());
        return Join(w, " ");
    }
    std::map<std::string, int64_t> worldKeyCache;  // form text -> winning WRLD form key (0 = not in this database)
    int64_t WorldKey(const WorldName& wn) {
        auto it = worldKeyCache.find(wn.form);
        if (it != worldKeyCache.end()) return it->second;
        int64_t key = 0;
        static const std::regex formRe("^(.+\\.(?:esm|esp|esl)):(?:0x)?([0-9a-fA-F]{1,8})$", std::regex::icase);
        std::smatch m;
        if (hasPlugins && std::regex_match(wn.form, m, formRe)) {
            auto pl = Rows("SELECT plugin_no, is_light FROM plugins WHERE name = ?1 COLLATE NOCASE", {m[1].str()});
            if (!pl.empty()) {
                const int64_t no = std::atoll(pl[0][0].c_str());
                const int64_t id = std::stoll(m[2].str(), nullptr, 16) & (pl[0][1] == "1" ? 0xFFF : 0xFFFFFF);
                const int64_t k = (no << 24) + id;
                if (!Scalar("SELECT 1 FROM forms WHERE form_key = ?1 AND is_winner AND type = 'WRLD'", {std::to_string(k)}).empty()) key = k;
            }
        }
        return worldKeyCache[wn.form] = key;
    }
    std::map<int64_t, std::string> worldEdidCache;
    const std::string& WorldEdidNow(int64_t key) {
        auto it = worldEdidCache.find(key);
        if (it != worldEdidCache.end()) return it->second;
        return worldEdidCache[key] = Scalar("SELECT coalesce(edid, '') FROM forms WHERE form_key = ?1 AND is_winner", {std::to_string(key)});
    }
    // the world a place phrase names ("the city of windhelm", "riften city", "giants grove", "WindhelmWorld")
    bool FindWorld(const std::vector<std::string>& words, WorldHit* out) {
        if (worldNames.empty() || words.empty()) return false;
        std::vector<std::string> w;
        for (const auto& x : words) w.push_back(WorldNorm(x));
        w.erase(std::remove(w.begin(), w.end(), std::string()), w.end());
        while (!w.empty() && w[0] == "the") w.erase(w.begin());
        bool cityPhrase = false;
        if (w.size() > 2 && w[0] == "city" && w[1] == "of") w.erase(w.begin(), w.begin() + 2), cityPhrase = true;
        else if (w.size() > 1 && w.back() == "city") w.pop_back(), cityPhrase = true;
        const std::string p = WorldNorm(Join(w, " "));
        if (p.empty()) return false;
        for (const auto& wn : worldNames) {
            if (cityPhrase && !wn.city) continue;
            const bool named = WorldNorm(wn.name) == p || Lower(wn.edid) == p;
            const int64_t key = WorldKey(wn);
            if (!key) continue;  // not in this database: the location reading may still fit
            if (!named && Lower(WorldEdidNow(key)) != p) continue;  // the record's EditorID now (a mod may have renamed it)
            out->key = key;
            out->w = &wn;
            out->core = p;
            out->cityPhrase = cityPhrase;
            return true;
        }
        return false;
    }
    std::string WorldLabel(const WorldHit& h) {
        const std::string edid = WorldEdidNow(h.key);
        return h.w->name + " (worldspace " + (edid.empty() ? "" : edid + " ") + ShortForm(h.key) + ")";
    }
    // the interpretation line: which reading was used, and the location it was preferred over
    std::string WorldInterp(const WorldHit& h, const std::string& what) {
        std::string s = what + " " + WorldLabel(h);
        std::vector<int64_t> locs = FindPlaces(h.core);
        if (!locs.empty()) s += "; the world was used, not the location " + Label(locs[0]) + (locs.size() > 1 ? " (or " + std::to_string(locs.size() - 1) + " more)" : "");
        return s;
    }
    std::vector<int64_t> WorldCells(int64_t wrld, bool occupied) {
        std::string sql = "SELECT f.form_key FROM forms f WHERE f.is_winner AND f.type = 'CELL' AND f.parent_key = ?1";
        if (occupied) sql += " AND EXISTS(SELECT 1 FROM forms r WHERE r.parent_key = f.form_key AND r.is_winner AND r.type IN ('REFR', 'NAVM'))";
        std::vector<int64_t> out;
        for (const auto& r : Rows(sql + " ORDER BY f.form_key", {std::to_string(wrld)})) out.push_back(std::atoll(r[0].c_str()));
        return out;
    }
    int64_t WorldCellCount(int64_t wrld) {
        return std::atoll(Scalar("SELECT count(*) FROM forms f WHERE f.is_winner AND f.type = 'CELL' AND f.parent_key = ?1", {std::to_string(wrld)}).c_str());
    }
    static std::string WorldThingsNote(size_t used, int64_t all) {
        return "Things in a worldspace are searched in its cells that hold at least one placed REFR or a NAVM: " + std::to_string(used) + " of its " + std::to_string(all) +
               " cells (the empty ones are skipped). Interior cells have no worldspace and are not included (\"cells of <location>\" lists a location's cells, interiors included).";
    }

    // things placed in a world: "npcs in Solitude", "doors inside Whiterun", "what is placed in the city of Markarth",
    // "what is in Blackreach". A type word lists those refs; none lists what is placed, by base record type.
    bool WorldThingsQuestion(const std::string& question, int64_t offset, int64_t page, Answer* a) {
        if (!hasPlugins || worldNames.empty()) return false;
        std::vector<std::string> w = QWords(question);
        WorldHit h;
        size_t at = w.size();
        for (size_t i = 0; i + 1 < w.size() && at == w.size(); ++i)
            if (In(w[i], {"in", "inside", "within", "at", "of"}) && FindWorld(std::vector<std::string>(w.begin() + static_cast<std::ptrdiff_t>(i) + 1, w.end()), &h)) at = i;
        if (at == w.size()) return false;
        bool many = false;
        std::vector<std::string> head;
        for (size_t i = 0; i < at; ++i) {
            const std::string& x = w[i];
            if (In(Singular(x), {"cell", "interior", "exterior"})) return false;  // the cells themselves: PlaceQuestion
            if (x == "many" || x == "count" || x == "number") many = true;
            if (In(x, {"what", "whats", "what's", "which", "who", "list", "show", "me", "all", "the", "are", "is", "there", "how", "many", "count", "number", "of", "placed", "place",
                       "everything", "every", "any", "find", "give", "do", "does", "have", "has", "a", "an", "stands", "stand", "sits", "located", "found", "exist", "exists", "thing", "things"}))
                continue;
            head.push_back(x);
        }
        std::string type;
        if (!head.empty()) {
            type = TypeLookup(Join(head, " "));
            // a compound type word (bed = CONT,FURN,STAT named bed, chest...) is not one record type: those are mostly
            // interiors and keep the other readings
            if (type.empty() || type.find_first_of(",|") != std::string::npos) return false;
        }
        const std::vector<int64_t> cells = WorldCells(h.key, true);
        const int64_t all = WorldCellCount(h.key);
        std::string cl;
        for (int64_t c : cells) cl += (cl.empty() ? "" : ",") + std::to_string(c);
        if (cl.empty()) cl = "-1";
        a->table = Table{};
        const std::string where = WorldLabel(h);
        if (type.empty()) {
            a->table.columns = {"placed", "base type", "refs", "distinct bases"};
            a->table.numeric = {false, false, true, true};
            int64_t total = 0;
            for (const auto& r : Rows("SELECT f.type, coalesce(b.type, '') AS bt, count(*) AS n, count(DISTINCT coalesce(r.name, x.name)) FROM forms f "
                                      "LEFT JOIN t_refr r ON r.id = f.id AND f.type = 'REFR' LEFT JOIN t_achr x ON x.id = f.id AND f.type = 'ACHR' "
                                      "LEFT JOIN forms b ON b.form_key = coalesce(r.name, x.name) AND b.is_winner "
                                      "WHERE f.is_winner AND f.parent_key IN (" + cl + ") GROUP BY f.type, bt ORDER BY n DESC, f.type, bt", {})) {
                total += std::atoll(r[2].c_str());
                const bool ref = r[0] == "REFR" || r[0] == "ACHR";
                a->table.rows.push_back({r[0], ref ? r[1] : "", r[2], ref ? r[3] : ""});
            }
            FinishRows(a, question, offset, page, std::to_string(total) + " placed records in " + where + ", by type");
            if (many) a->countValue = total;
        } else if (type == "NPC_" || type == "ACHR") {
            a->table.columns = {"npc", "placed ref", "cell"};
            a->table.numeric = {false, false, false};
            for (const auto& r : Rows("SELECT x.name, f.form_key, f.parent_key FROM forms f JOIN t_achr x ON x.id = f.id WHERE f.is_winner AND f.type = 'ACHR' AND f.parent_key IN (" + cl +
                                      ") ORDER BY x.name, f.form_key", {}))
                a->table.rows.push_back({r[0].empty() ? "" : Label(std::atoll(r[0].c_str())), ShortForm(std::atoll(r[1].c_str())), Label(std::atoll(r[2].c_str()))});
            FinishRows(a, question, offset, page, std::to_string(a->table.rows.size()) + " NPCs placed in " + where);
        } else if (type == "NAVM") {
            a->table.columns = {"navmesh", "cell"};
            a->table.numeric = {false, false};
            for (const auto& r : Rows("SELECT f.form_key, f.parent_key FROM forms f WHERE f.is_winner AND f.type = 'NAVM' AND f.parent_key IN (" + cl + ") ORDER BY f.parent_key, f.form_key", {}))
                a->table.rows.push_back({ShortForm(std::atoll(r[0].c_str())), Label(std::atoll(r[1].c_str()))});
            FinishRows(a, question, offset, page, std::to_string(a->table.rows.size()) + " navmeshes in " + where);
        } else {
            const bool anyRef = type == "REFR";
            a->table.columns = {"base", "placed ref", "cell"};
            if (anyRef) a->table.columns.push_back("base type");
            a->table.numeric.assign(a->table.columns.size(), false);
            std::string sql = "SELECT r.name, f.form_key, f.parent_key, coalesce(b.type, '') FROM forms f JOIN t_refr r ON r.id = f.id LEFT JOIN forms b ON b.form_key = r.name AND b.is_winner "
                              "WHERE f.is_winner AND f.type = 'REFR' AND f.parent_key IN (" + cl + ")";
            if (!anyRef) sql += " AND b.type = ?1";
            for (const auto& r : Rows(sql + " ORDER BY r.name, f.form_key", anyRef ? std::vector<std::string>{} : std::vector<std::string>{type})) {
                std::vector<std::string> row = {r[0].empty() ? "" : Label(std::atoll(r[0].c_str())), ShortForm(std::atoll(r[1].c_str())), Label(std::atoll(r[2].c_str()))};
                if (anyRef) row.push_back(r[3]);
                a->table.rows.push_back(row);
            }
            FinishRows(a, question, offset, page, std::to_string(a->table.rows.size()) + " placed " + (anyRef ? std::string("references") : type + " refs") + " in " + where);
        }
        a->interpreted = WorldInterp(h, type.empty() ? "what is placed in" : (type == "NPC_" || type == "ACHR") ? "NPCs placed in" : anyRefWord(type));
        a->note = WorldThingsNote(cells.size(), all);
        a->sql = "(things in a worldspace)";
        return true;
    }
    static std::string anyRefWord(const std::string& type) { return type == "REFR" ? "references placed in" : type + " refs placed in"; }

    bool PlaceQuestion(const std::string& question, int64_t offset, int64_t page, Answer* a) {
        if (!hasPlugins || Scalar("SELECT 1 FROM st_tables WHERE data_table = 't_lctn'", {}).empty()) return false;
        std::string s = Lower(question);
        for (char& c : s)
            if (c == '?' || c == '!' || c == ',' || c == ';' || c == '"') c = ' ';
        std::vector<std::string> w = QWords(s);
        bool cellWord = false, interior = false, exterior = false, whichPlace = false;
        size_t cellAt = w.size();
        for (size_t i = 0; i < w.size(); ++i) {
            const std::string sg = Singular(w[i]);
            if (sg == "cell") cellWord = true, cellAt = std::min(cellAt, i);
            if (sg == "interior") interior = true, cellWord = true, cellAt = std::min(cellAt, i);
            if (sg == "exterior") exterior = true, cellWord = true, cellAt = std::min(cellAt, i);
        }
        if (w.size() >= 3 && In(w[0], {"which", "what", "where"}) && In(Singular(w[1]), {"place", "town", "location", "city", "hold", "area"}) && w.size() >= 4 && In(w[2], {"is", "are"})) whichPlace = true;
        if (!cellWord && !whichPlace) return false;
        BuildPlaces();
        if (placeMap.empty()) return false;
        a->table = Table{};
        // ---- which place is <cell> in
        if (whichPlace) {
            std::vector<std::string> nm(w.begin() + 3, w.end());
            while (!nm.empty() && In(nm.back(), {"in", "located", "found", "at"})) nm.pop_back();
            while (!nm.empty() && In(nm[0], {"the"})) nm.erase(nm.begin());
            if (nm.empty()) return false;
            const std::string name = Join(nm, " ");
            std::vector<int64_t> keys = FormsNamed(name, "CELL");
            if (keys.empty()) return false;
            a->table.columns = {"cell", "place", "inside", "via"};
            a->table.numeric = {false, false, false, false};
            for (int64_t k : keys) {
                if (a->table.rows.size() >= 20) break;
                auto r = Rows("SELECT xlcn FROM t_cell WHERE id = ?1", {std::to_string(Item(k).id)});
                int64_t loc = r.empty() || r[0][0].empty() ? 0 : std::atoll(r[0][0].c_str());
                std::string via;
                if (!loc) {  // a load door back to a cell that has one: the partner door's cell
                    for (const auto& d : Rows("SELECT sp.parent_key FROM forms d JOIN t_refr r ON r.id = d.id JOIN forms sp ON sp.form_key = r.xtel_door AND sp.is_winner "
                                              "WHERE d.parent_key = ?1 AND d.is_winner AND d.type = 'REFR' AND r.xtel_door IS NOT NULL LIMIT 20", {std::to_string(k)})) {
                        const int64_t src = std::atoll(d[0].c_str());
                        auto sr = Rows("SELECT xlcn FROM t_cell WHERE id = ?1", {std::to_string(Item(src).id)});
                        if (!sr.empty() && !sr[0][0].empty() && std::atoll(sr[0][0].c_str())) {
                            loc = std::atoll(sr[0][0].c_str());
                            via = "load door from " + Label(src);
                            break;
                        }
                    }
                }
                std::vector<std::string> chain;
                int64_t at = loc;
                for (int guard = 0; at && guard < 12; ++guard) {
                    chain.push_back(placeMap.count(at) ? Label(at) : std::to_string(at));
                    at = placeMap.count(at) ? placeMap[at].parent : 0;
                }
                a->table.rows.push_back({Label(k), chain.empty() ? "unknown (no location on the cell, no load door to a located cell)" : chain[0], chain.size() > 1 ? Join(std::vector<std::string>(chain.begin() + 1, chain.end()), " > ") : "", via});
            }
            if (a->table.rows.empty()) return false;
            FinishRows(a, question, offset, page, "Place of " + (a->table.rows.size() == 1 ? a->table.rows[0][0] : name));
            a->sql = "(place of a cell)";
            return true;
        }
        // ---- cells of <place>
        size_t at = w.size();
        for (size_t i = cellAt + 1; i < w.size(); ++i)
            if (In(w[i], {"of", "in", "at", "inside", "within"})) {
                at = i;
                break;
            }
        if (at >= w.size() - 1) return false;
        // a world name: every cell of the worldspace, empty ones included (asked for the cells themselves)
        WorldHit wh;
        const bool world = FindWorld(std::vector<std::string>(w.begin() + static_cast<std::ptrdiff_t>(at) + 1, w.end()), &wh);
        if (world && !interior) {
            a->table.columns = {"cell", "grid", "location", "placed REFR + NAVM"};
            a->table.numeric = {false, false, false, true};
            int64_t empty = 0;
            for (const auto& r : Rows("SELECT f.form_key, c.xclc_x, c.xclc_y, coalesce(c.xlcn, 0), "
                                      "(SELECT count(*) FROM forms x WHERE x.parent_key = f.form_key AND x.is_winner AND x.type IN ('REFR', 'NAVM')) "
                                      "FROM forms f JOIN t_cell c ON c.id = f.id WHERE f.is_winner AND f.type = 'CELL' AND f.parent_key = ?1 ORDER BY f.form_key", {std::to_string(wh.key)})) {
                const int64_t loc = std::atoll(r[3].c_str());
                if (r[4] == "0") ++empty;
                a->table.rows.push_back({Label(std::atoll(r[0].c_str())), r[1].empty() ? "(no grid)" : r[1] + ", " + r[2], loc ? Label(loc) : "", r[4]});
            }
            FinishRows(a, question, offset, page, std::to_string(a->table.rows.size()) + " cells of " + WorldLabel(wh) + ": every cell of the worldspace; " + std::to_string(empty) + " of them hold no placed REFR or NAVM");
            a->interpreted = WorldInterp(wh, "cells of");
            a->note = "A worldspace's cells are the CELLs whose parent is the WRLD (all exterior); asked for the cells themselves, every one is listed, empty ones included. "
                      "Interior cells have no worldspace and are not included (\"interior cells of <place>\" reads the location's cells).";
            a->sql = "(cells of a worldspace)";
            return true;
        }
        std::vector<std::string> nm(w.begin() + at + 1, w.end());
        while (!nm.empty() && In(nm[0], {"the"})) nm.erase(nm.begin());
        while (!nm.empty() && In(nm.back(), {"location", "place", "town", "city", "hold", "village"}) && nm.size() > 1) nm.pop_back();
        if (nm.empty()) return false;
        const std::string name = world ? wh.core : Join(nm, " ");
        if (name.find(".es") != std::string::npos) return false;
        std::vector<int64_t> places = FindPlaces(name);
        if (platform::GetEnv("SKQE_DBQ_DEBUG")) fprintf(stderr, "place %s: %zu candidates, %zu locations known\n", name.c_str(), places.size(), placeMap.size());
        if (places.empty()) return false;
        if (places.size() > 1) {
            int pick = forcedPick;
            if (pick < 0 || pick >= static_cast<int>(places.size())) {
                a->kind = Answer::Kind::Ask;
                a->message = std::to_string(places.size()) + " locations match \"" + name + "\". Which one?";
                for (size_t i = 0; i < places.size() && i < 12; ++i) {
                    a->choices.push_back(Label(places[i]));
                    Interpretation in;
                    in.family = "x_field";
                    in.slots.push_back({"q", "text", question, static_cast<int>(i)});
                    in.score = 1.0;
                    a->choiceInterps.push_back(in);
                }
                return true;
            }
            places = {places[static_cast<size_t>(pick)]};
        }
        const int64_t place = places[0];
        size_t byXlcn = 0, treeSize = 0;
        std::vector<PlaceCell> cells = CellsOfPlace(place, &byXlcn, &treeSize);
        a->table.columns = {"cell", "kind", "location", "via"};
        a->table.numeric = {false, false, false, false};
        int64_t nInt = 0, nExt = 0, nDoor = 0;
        for (const auto& c : cells) {
            if (interior && !c.interior) continue;
            if (exterior && c.interior) continue;
            (c.interior ? nInt : nExt)++;
            if (c.viaCell) ++nDoor;
            a->table.rows.push_back({Label(c.key), c.interior ? "interior" : "exterior", c.loc && placeMap.count(c.loc) ? Label(c.loc) : "", c.viaCell ? "via load door from " + Label(c.viaCell) : ""});
        }
        std::string head = std::to_string(a->table.rows.size()) + std::string(interior ? " interior" : exterior ? " exterior" : "") + " cells of " + Label(place) + " (" +
                           std::to_string(treeSize) + " locations)";
        if (!interior && !exterior) head += ": " + std::to_string(nInt) + " interiors, " + std::to_string(nExt) + " exteriors";
        head += "; " + std::to_string(byXlcn) + " by location, " + std::to_string(cells.size() - byXlcn) + " more interiors placed only through load doors";
        FinishRows(a, question, offset, page, head);
        a->note = "A cell belongs to a place when its location (XLCN) is the place or one of its child locations. An interior with no location is placed through a load door "
                  "(a door whose partner door sits in one of the place's cells), following door chains; those rows say so.";
        if (world) {  // interiors asked of a world name: a worldspace has none, so the location was read
            a->interpreted = "interior cells of the location " + Label(place) + "; the worldspace " + WorldLabel(wh) + " has no interior cells";
            a->note += " A worldspace has no interior cells, so the location of that name was used.";
        }
        a->sql = "(cells of a place)";
        return true;
    }

    // ------------------------------------------------------------ relationships (RELA) and faction shortcuts
    // A RELA joins two NPCs: data_parent and data_child, with an association type (ASTP) and a rank. The ASTP's own
    // titles name the two sides: mprt / fprt = the parent side's title for a male / female NPC, mcht / fcht = the
    // child side's. Each row is told from the other person's side: "<other> is <owner>'s <title by the other's sex>".
    // Words come from the data: the ASTP EditorIDs (spouse, siblings, courting...), their titles (wife, father, uncle...),
    // the rank names (lover, ally, friend, rival, foe, enemy...), plus parent(s) / child(ren).
    struct AstpInfo {
        std::string edid, mprt, fprt, mcht, fcht;
        bool family = false;
    };
    std::map<int64_t, AstpInfo> astpMap;
    bool astpBuilt = false;
    void BuildAstp() {
        if (astpBuilt) return;
        astpBuilt = true;
        for (const auto& r : Rows("SELECT f.form_key, coalesce(a.edid, ''), coalesce(a.mprt, ''), coalesce(a.fprt, ''), coalesce(a.mcht, ''), coalesce(a.fcht, ''), coalesce(a.data_flags, 0) "
                                  "FROM forms f JOIN t_astp a ON a.id = f.id WHERE f.is_winner AND f.type = 'ASTP'", {}))
            astpMap[std::atoll(r[0].c_str())] = {r[1], r[2], r[3], r[4], r[5], (std::atoll(r[6].c_str()) & 1) != 0};
    }
    std::map<int64_t, int> femaleCache;
    bool IsFemale(int64_t npc) {
        auto it = femaleCache.find(npc);
        if (it != femaleCache.end()) return it->second != 0;
        auto r = Rows("SELECT acbs_flags FROM \"" + npcTable + "\" WHERE id = ?1", {std::to_string(Item(npc).id)});
        const bool f = !r.empty() && (std::atoll(r[0][0].c_str()) & 1);
        femaleCache[npc] = f ? 1 : 0;
        return f;
    }
    // the title of one side of an association for an NPC
    std::string AstpTitle(const AstpInfo& a, bool parentSide, int64_t npc) {
        const bool f = IsFemale(npc);
        const std::string& t = parentSide ? (f ? a.fprt : a.mprt) : (f ? a.fcht : a.mcht);
        return t;
    }
    struct RelaRow {
        int64_t parent, child, assoc;
        int rank;
        bool secret;
    };

    bool RelationQuestion(const std::string& question, int64_t offset, int64_t page, Answer* a) {
        if (!hasPlugins || Scalar("SELECT 1 FROM st_tables WHERE data_table = 't_rela'", {}).empty()) return false;
        std::string s = Lower(question);
        for (char& c : s)
            if (c == '?' || c == '!' || c == ',' || c == ';' || c == '"') c = ' ';
        std::vector<std::string> w = QWords(s);
        BuildAstp();
        // ---- the relation word
        struct Rel {
            std::string kind;   // "all", "assoc", "role", "title", "rank", "secret"
            std::string value;  // association EditorID / title / role / rank label
            bool parentRole = false;
        } rel;
        size_t relAt = w.size();
        auto lowerEq = [](const std::string& x, const std::string& y) { return Lower(x) == Lower(y); };
        static const std::vector<std::pair<std::string, std::string>> assocWords = {{"spouse", "Spouse"}, {"married", "Spouse"}, {"sibling", "Siblings"}, {"courting", "Courting"}, {"courts", "Courting"},
                                                                                    {"cousin", "Cousins"}, {"conspirator", "Conspirators"}};
        std::vector<std::string> rankNames;
        for (const auto& [pos, label] : EnumValues("rela_data_rank")) rankNames.push_back(Lower(label));
        for (size_t i = 0; i < w.size() && rel.kind.empty(); ++i) {
            const std::string sg = Singular(w[i]);
            if (sg == "relationship" || sg == "relation") rel.kind = "all", relAt = i;
            else if (i + 1 < w.size() && w[i] == "secret" && (Singular(w[i + 1]) == "relationship")) rel.kind = "secret", relAt = i;
            else if (sg == "parent") rel.kind = "role", rel.value = "ParentChild", rel.parentRole = true, relAt = i;
            else if (sg == "child" || sg == "children") rel.kind = "role", rel.value = "ParentChild", rel.parentRole = false, relAt = i;
            else {
                for (const auto& [wd, as] : assocWords)
                    if (sg == wd || w[i] == wd) rel.kind = "assoc", rel.value = as, relAt = i;
                if (rel.kind.empty())
                    for (size_t r = 0; r < rankNames.size(); ++r)
                        if (sg == rankNames[r] || (rankNames[r] == "ally" && sg == "ally")) rel.kind = "rank", rel.value = std::to_string(r), relAt = i;
                if (rel.kind.empty())  // a title from the ASTP records: wife, father, uncle, boyfriend...
                    for (const auto& [k, as] : astpMap)
                        for (const std::string& t : {as.mprt, as.fprt, as.mcht, as.fcht})
                            if (!t.empty() && Lower(t) == sg && rel.kind.empty()) rel.kind = "title", rel.value = sg, relAt = i;
            }
        }
        if (rel.kind.empty()) return false;
        (void)lowerEq;
        // ---- the NPC: X's <word> / <word> of X / who is courting X / married to X
        std::string owner;
        static const std::initializer_list<const char*> stops = {"who", "is", "are", "what", "whats", "what's", "the", "of", "a", "an", "how", "many", "list", "show", "me", "all", "does", "do", "has", "have",
                                                                  "which", "npcs", "npc", "people", "with", "to", "by", "from", "his", "her", "their", "relationships", "relationship"};
        if (relAt > 0 && EndsWith(w[relAt - 1], "'s") && w[relAt - 1].size() > 2) {
            std::vector<std::string> o = {w[relAt - 1].substr(0, w[relAt - 1].size() - 2)};
            for (size_t i = relAt - 1; i-- > 0 && !In(w[i], stops);) o.insert(o.begin(), w[i]);
            owner = Join(o, " ");
        } else if (relAt + 1 < w.size() && In(w[relAt + 1], {"of", "to", "by"})) {
            std::vector<std::string> o;
            for (size_t i = relAt + 2; i < w.size(); ++i)
                if (!(o.empty() && w[i] == "the")) o.push_back(w[i]);
            owner = Join(o, " ");
        } else if (relAt + 1 < w.size() && In(w[relAt], {"courting", "courts", "married"}) ) {
            std::vector<std::string> o;
            for (size_t i = relAt + 1; i < w.size(); ++i)
                if (!(o.empty() && In(w[i], {"the", "to"}))) o.push_back(w[i]);
            owner = Join(o, " ");
        } else if (rel.kind != "secret") {
            return false;
        }
        std::vector<int64_t> keys;
        if (rel.kind != "secret") {
            if (owner.empty()) return false;
            Resolved r = ResolveForm(owner, true);
            if (!r.ok) return false;
            for (const auto& row : r.rows)
                if (Item(row.first).type == "NPC_" && keys.size() < 8) keys.push_back(row.first);
            if (keys.empty()) return false;
        }
        // ---- the relationships
        std::vector<RelaRow> rows;
        std::string sql = "SELECT r.data_parent, r.data_child, coalesce(r.data_association_type, 0), coalesce(r.data_rank, -1), coalesce(r.data_secret, 0) FROM forms f JOIN t_rela r ON r.id = f.id "
                          "WHERE f.is_winner AND f.type = 'RELA'";
        if (rel.kind == "secret") sql += " AND r.data_secret = 1";
        for (const auto& r : Rows(sql, {})) rows.push_back({std::atoll(r[0].c_str()), std::atoll(r[1].c_str()), std::atoll(r[2].c_str()), atoi(r[3].c_str()), r[4] == "1"});
        a->table = Table{};
        a->table.columns = {"owner", "other", "other is the owner's", "owner is the other's", "rank", "secret"};
        a->table.numeric = {false, false, false, false, false, false};
        auto rankName = [&](int r) {
            for (const auto& [pos, label] : EnumValues("rela_data_rank"))
                if (pos == r) return label;
            return std::string();
        };
        auto emit = [&](int64_t owner, const RelaRow& rr) {
            const bool ownerIsParent = rr.parent == owner;
            const int64_t other = ownerIsParent ? rr.child : rr.parent;
            auto ai = astpMap.find(rr.assoc);
            std::string otherIs, ownerIs;
            if (ai != astpMap.end()) {
                otherIs = AstpTitle(ai->second, !ownerIsParent, other);  // the other is the parent if the owner is the child
                ownerIs = AstpTitle(ai->second, ownerIsParent, owner);
                if (otherIs.empty()) otherIs = ai->second.edid;
                if (ownerIs.empty()) ownerIs = ai->second.edid;
            }
            a->table.rows.push_back({Label(owner), Label(other), otherIs, ownerIs, rankName(rr.rank), rr.secret ? "secret" : ""});
        };
        if (rel.kind == "secret") {
            for (const auto& rr : rows) emit(rr.parent, rr);
        } else {
            for (int64_t k : keys)
                for (const auto& rr : rows) {
                    if (rr.parent != k && rr.child != k) continue;
                    const bool ownerIsParent = rr.parent == k;
                    const int64_t other = ownerIsParent ? rr.child : rr.parent;
                    auto ai = astpMap.find(rr.assoc);
                    bool ok = false;
                    if (rel.kind == "all") ok = true;
                    else if (rel.kind == "rank") ok = rr.rank == atoi(rel.value.c_str());
                    else if (ai == astpMap.end()) ok = false;
                    else if (rel.kind == "assoc") ok = Lower(ai->second.edid) == Lower(rel.value);
                    else if (rel.kind == "role") ok = Lower(ai->second.edid) == Lower(rel.value) && (rel.parentRole ? !ownerIsParent : ownerIsParent);  // "parents": the other is the parent
                    else if (rel.kind == "title") ok = Lower(AstpTitle(ai->second, !ownerIsParent, other)) == rel.value;
                    if (ok) emit(k, rr);
                }
        }
        std::string head;
        if (rel.kind == "secret") head = std::to_string(a->table.rows.size()) + " secret relationships";
        else head = std::to_string(a->table.rows.size()) + " " + (rel.kind == "all" ? "relationships" : rel.kind == "rank" ? Lower(rankName(atoi(rel.value.c_str()))) + " relationships" : "'" + w[relAt] + "' relations") +
                    " of " + (keys.size() == 1 ? Label(keys[0]) : owner);
        FinishRows(a, question, offset, page, head);
        a->note = "From the ASTP records: the titles name each side by sex (e.g. ParentChild: Father / Mother and Son / Daughter); the association is the record's own EditorID.";
        a->sql = "(relationships)";
        return true;
    }

    // potential spouse / follower / bandit: members of a faction, with optional sex, place and plugin
    bool FactionShortcutQuestion(const std::string& question, int64_t offset, int64_t page, Answer* a) {
        if (!hasPlugins || Scalar("SELECT 1 FROM st_tables WHERE data_table = 't_npc__snam'", {}).empty()) return false;
        std::string s = Lower(question);
        for (char& c : s)
            if (c == '?' || c == '!' || c == ',' || c == ';' || c == '"') c = ' ';
        static const std::regex plRe("(?:^|\\s)(added\\s+by|from|by|in|of|within|inside)\\s+([^\\s]+\\.(?:esm|esp|esl))(?=\\s|$)");
        std::smatch m;
        std::string pluginName, pluginWord;
        if (std::regex_search(s, m, plRe)) {
            pluginWord = m[1].str();
            pluginName = m[2].str();
            s = m.prefix().str() + " " + m.suffix().str();
        }
        std::vector<std::string> w = QWords(s);
        std::string factionEdid, label;
        size_t at = w.size(), len = 0;
        auto has = [&](size_t i, std::initializer_list<const char*> phrase) {
            size_t j = i;
            for (const char* p : phrase) {
                if (j >= w.size() || Singular(w[j]) != Singular(std::string(p))) return false;
                ++j;
            }
            return true;
        };
        for (size_t i = 0; i < w.size() && factionEdid.empty(); ++i) {
            if (has(i, {"potential", "spouse"}) || has(i, {"marriageable"}) || has(i, {"can", "marry"}) || has(i, {"can", "be", "married"})) {
                factionEdid = "PotentialMarriageFaction", label = "potential spouses";
                at = i, len = has(i, {"marriageable"}) ? 1 : has(i, {"can", "be", "married"}) ? 3 : 2;
            } else if (has(i, {"potential", "follower"}) || has(i, {"recruitable"}) || has(i, {"can", "follow"})) {
                factionEdid = "PotentialFollowerFaction", label = "potential followers";
                at = i, len = has(i, {"recruitable"}) ? 1 : 2;
            } else if (has(i, {"bandit"})) {
                factionEdid = "BanditFaction", label = "bandits";
                at = i, len = 1;
            }
        }
        if (factionEdid.empty()) return false;
        std::vector<int64_t> fkeys = FormsNamed(factionEdid, "FACT");
        if (fkeys.empty()) return false;
        // sex and place around the phrase
        std::string sex;
        std::string placeName;
        for (size_t i = 0; i < w.size(); ++i) {
            if (i >= at && i < at + len) continue;
            if (valueMaps.count("sex") && valueMaps.at("sex").count(w[i])) sex = valueMaps.at("sex").at(w[i]);
            if (In(w[i], {"in", "at", "of", "near"}) && i + 1 < w.size() && i > at) {
                std::vector<std::string> nm(w.begin() + i + 1, w.end());
                while (!nm.empty() && In(nm[0], {"the"})) nm.erase(nm.begin());
                placeName = Join(nm, " ");
                break;
            }
        }
        std::set<int64_t> placeCellSet;
        std::string placeLabel;
        std::string worldNote, worldInterp;
        WorldHit wh;
        // these NPCs mostly stand indoors (homes, inns), which a worldspace never holds: the location of the name wins
        // ("Riften city" too); a world name with no such location reads the world's occupied cells
        const bool world = !placeName.empty() && FindWorld(QWords(placeName), &wh);
        if (world) placeName = wh.core;
        if (world && FindPlaces(placeName).empty()) {
            const std::vector<int64_t> wc = WorldCells(wh.key, true);
            placeCellSet.insert(wc.begin(), wc.end());
            placeLabel = WorldLabel(wh);
            worldNote = WorldThingsNote(wc.size(), WorldCellCount(wh.key));
            worldInterp = WorldInterp(wh, label + " placed in");
        } else if (!placeName.empty()) {
            if (world) worldNote = "\"" + wh.w->name + "\" also names a worldspace; the location was used because its interiors hold most of these NPCs.";
            std::vector<int64_t> places = FindPlaces(placeName);
            if (places.empty()) return false;
            if (places.size() > 1) {
                int pick = forcedPick;
                if (pick < 0 || pick >= static_cast<int>(places.size())) {
                    a->kind = Answer::Kind::Ask;
                    a->message = std::to_string(places.size()) + " locations match \"" + placeName + "\". Which one?";
                    for (size_t i = 0; i < places.size() && i < 12; ++i) {
                        a->choices.push_back(Label(places[i]));
                        Interpretation in;
                        in.family = "x_field";
                        in.slots.push_back({"q", "text", question, static_cast<int>(i)});
                        in.score = 1.0;
                        a->choiceInterps.push_back(in);
                    }
                    return true;
                }
                places = {places[static_cast<size_t>(pick)]};
            }
            std::vector<PlaceCell> cells = CellsOfPlace(places[0], nullptr, nullptr);
            for (const auto& c : cells) placeCellSet.insert(c.key);
            placeLabel = Label(places[0]);
            if (world) worldInterp = label + " placed in the location " + placeLabel + "; the location was used, not the worldspace " + WorldLabel(wh) + ", because these NPCs are mostly in interior cells";
        }
        std::string pno;
        if (!pluginName.empty()) {
            pno = Scalar("SELECT plugin_no FROM plugins WHERE name = ?1 COLLATE NOCASE", {pluginName});
            if (pno.empty()) {
                a->kind = Answer::Kind::Unknown;
                a->message = "No plugin named " + pluginName + " in this database.";
                return true;
            }
            pluginName = Scalar("SELECT name FROM plugins WHERE plugin_no = ?1", {pno});
        }
        std::string flist;
        for (int64_t k : fkeys) flist += (flist.empty() ? "" : ",") + std::to_string(k);
        std::string sql = "SELECT DISTINCT f.form_key, n.tplt, n.acbs_flags FROM forms f JOIN \"" + npcTable + "\" n ON n.id = f.id "
                          "JOIN t_npc__snam c ON c.form_id = f.id WHERE f.is_winner AND f.type = 'NPC_' AND c.faction IN (" + flist + ")";
        if (!sex.empty()) sql += std::string(" AND (n.acbs_flags & 1) = ") + (atoi(sex.c_str()) ? "1" : "0");
        std::string scopeText;
        if (!pno.empty()) {
            const bool from = pluginWord == "from" || pluginWord == "by" || pluginWord == "added by";
            sql += from ? " AND (f.form_key >> 24) = " + pno : " AND EXISTS(SELECT 1 FROM forms x WHERE x.form_key = f.form_key AND x.plugin_no = " + pno + ")";
            scopeText = std::string(from ? " added by " : " in ") + pluginName;
        }
        sql += " ORDER BY f.form_key";
        std::set<int64_t> placed;
        if (!placeName.empty()) {  // NPCs placed (ACHR) in one of the place's cells
            std::string cl;
            for (int64_t c : placeCellSet) cl += (cl.empty() ? "" : ",") + std::to_string(c);
            if (!cl.empty())
                for (const auto& r : Rows("SELECT DISTINCT r.name FROM forms f JOIN t_achr r ON r.id = f.id WHERE f.is_winner AND f.type = 'ACHR' AND f.parent_key IN (" + cl + ")", {}))
                    placed.insert(std::atoll(r[0].c_str()));
        }
        a->table = Table{};
        a->table.columns = {"npc", "sex", "template"};
        a->table.numeric = {false, false, false};
        int64_t withTpl = 0, lvlnTpl = 0;
        for (const auto& r : Rows(sql, {})) {
            const int64_t k = std::atoll(r[0].c_str());
            if (!placeName.empty() && !placed.count(k)) continue;
            std::string tpl;
            if (!r[1].empty() && r[1] != "0") {
                const int64_t t = std::atoll(r[1].c_str());
                ++withTpl;
                const bool lv = Item(t).type == "LVLN";
                if (lv) ++lvlnTpl;
                tpl = (lv ? "leveled NPC " : "template ") + ShortForm(t);
            }
            a->table.rows.push_back({Label(k), (std::atoll(r[2].c_str()) & 1) ? "female" : "male", tpl});
        }
        std::string head = std::to_string(a->table.rows.size()) + (sex.empty() ? "" : (atoi(sex.c_str()) ? " female" : " male")) + " " + label + scopeText +
                           (placeName.empty() ? "" : " placed in " + placeLabel);
        FinishRows(a, question, offset, page, head);
        a->note = "Members of " + factionEdid + " (NPC_ SNAM, winning copy)" + (placeName.empty() ? "" : "; placed = an ACHR of the NPC sits in a cell of the place (its cells by location, plus load-door interiors)") +
                  ". " + std::to_string(withTpl) + " of them have a template NPC (TPLT), " + std::to_string(lvlnTpl) + " of those a leveled NPC (LVLN) whose NPCs come from the list.";
        if (!worldNote.empty()) a->note += " " + worldNote;
        if (!worldInterp.empty()) a->interpreted = worldInterp;
        a->sql = "(faction shortcut)";
        return true;
    }

    // ------------------------------------------------------------ who lives in / with, form lists, leveled list contents
    // A bed is a placed REFR whose base is a FURN with the "Has Sleep Marker" flag (furn_mnam bit 31): beds, bedrolls,
    // hammocks. The owner is the ref's XOWN, else the cell's XOWN (the rank limit XRNK goes with it): an NPC, or a FACT
    // whose members (npc__snam, rank >= XRNK when set) all live there. Beds with no owner are counted, not dropped.
    struct Bed {
        int64_t ref, cell, base, owner;
        bool hasRank;
        int64_t rank;
        std::string baseEdid;
    };
    std::vector<Bed> BedsInCells(const std::set<int64_t>& cells) {
        std::vector<Bed> out;
        if (cells.empty()) return out;
        std::string cl;
        for (int64_t c : cells) cl += (cl.empty() ? "" : ",") + std::to_string(c);
        for (const auto& r : Rows("SELECT f.form_key, f.parent_key, b.form_key, coalesce(b.edid, ''), coalesce(r.xown, 0), r.xrnk, coalesce(c.xown, 0), c.xrnk "
                                  "FROM forms f JOIN t_refr r ON r.id = f.id "
                                  "JOIN forms b ON b.form_key = r.name AND b.is_winner AND b.type = 'FURN' "
                                  "JOIN t_furn u ON u.id = b.id AND (u.mnam_active_markers & 2147483648) <> 0 "
                                  "JOIN forms cf ON cf.form_key = f.parent_key AND cf.is_winner AND cf.type = 'CELL' "
                                  "JOIN t_cell c ON c.id = cf.id "
                                  "WHERE f.parent_key IN (" + cl + ") AND f.is_winner AND f.type = 'REFR' ORDER BY f.parent_key, f.form_key", {})) {
            Bed b;
            b.ref = std::atoll(r[0].c_str());
            b.cell = std::atoll(r[1].c_str());
            b.base = std::atoll(r[2].c_str());
            b.baseEdid = r[3];
            const int64_t ro = std::atoll(r[4].c_str()), co = std::atoll(r[6].c_str());
            b.owner = ro ? ro : co;
            const std::string& rk = ro ? r[5] : r[7];
            b.hasRank = !rk.empty();
            b.rank = rk.empty() ? 0 : std::atoll(rk.c_str());
            out.push_back(b);
        }
        return out;
    }
    std::map<std::pair<int64_t, int64_t>, std::vector<int64_t>> factionMemberCache;
    const std::vector<int64_t>& FactionMembers(int64_t faction, bool hasRank, int64_t minRank) {
        const auto key = std::make_pair(faction, hasRank ? minRank : INT64_MIN);
        auto it = factionMemberCache.find(key);
        if (it != factionMemberCache.end()) return it->second;
        std::vector<int64_t> v;
        std::string sql = "SELECT DISTINCT f.form_key FROM forms f JOIN t_npc__snam s ON s.form_id = f.id "
                          "WHERE f.is_winner AND f.type = 'NPC_' AND s.faction = ?1";
        if (hasRank) sql += " AND s.rank >= " + std::to_string(minRank);
        for (const auto& r : Rows(sql + " ORDER BY f.form_key", {std::to_string(faction)})) v.push_back(std::atoll(r[0].c_str()));
        return factionMemberCache[key] = v;
    }
    // rows for beds: one per bed and person; a faction owner lists the faction, then every member
    void BedRows(const std::vector<Bed>& beds, const std::set<int64_t>& placed, Answer* a, int64_t exceptNpc, int64_t* nNpc, int64_t* nFaction, int64_t* nMembers, int64_t* nUnowned) {
        std::map<int64_t, int64_t> unowned;
        for (const auto& b : beds) {
            const std::string bed = (b.baseEdid.empty() ? ShortForm(b.base) : b.baseEdid) + " " + ShortForm(b.ref);
            const std::string type = b.owner ? Item(b.owner).type : "";
            if (type == "NPC_") {
                if (b.owner == exceptNpc) continue;
                ++*nNpc;
                a->table.rows.push_back({Label(b.cell), bed, "NPC", Label(b.owner)});
            } else if (type == "FACT") {
                ++*nFaction;
                const auto& members = FactionMembers(b.owner, b.hasRank, b.rank);
                const std::string fl = "faction " + Label(b.owner) + (b.hasRank ? " (rank >= " + std::to_string(b.rank) + ")" : "");
                // only the members with a placed ref (ACHR) in the asked cells live here; a broad faction (innkeepers) would flood the answer
                int64_t here = 0;
                for (int64_t m : members) {
                    if (!placed.count(m)) continue;
                    ++here;
                    if (m == exceptNpc) continue;
                    ++*nMembers;
                    a->table.rows.push_back({Label(b.cell), bed, fl, Label(m)});
                }
                if (members.empty()) a->table.rows.push_back({Label(b.cell), bed, fl, "(no members)"});
                else if (here == 0) a->table.rows.push_back({Label(b.cell), bed, fl, std::to_string(members.size()) + " members, none placed here"});
            } else {
                ++unowned[b.cell];
                ++*nUnowned;
            }
        }
        for (const auto& [cell, n] : unowned) a->table.rows.push_back({Label(cell), "unowned (" + std::to_string(n) + ")", "no owner", ""});
    }

    std::set<int64_t> PlacedNpcs(const std::set<int64_t>& cells) {
        std::set<int64_t> out;
        if (cells.empty()) return out;
        std::string cl;
        for (int64_t c : cells) cl += (cl.empty() ? "" : ",") + std::to_string(c);
        for (const auto& r : Rows("SELECT DISTINCT r.name FROM forms f JOIN t_achr r ON r.id = f.id WHERE f.is_winner AND f.type = 'ACHR' AND f.parent_key IN (" + cl + ")", {}))
            if (!r[0].empty()) out.insert(std::atoll(r[0].c_str()));
        return out;
    }
    bool LivesQuestion(const std::string& question, int64_t offset, int64_t page, Answer* a) {
        if (!hasPlugins) return false;
        std::string s = Lower(question);
        for (char& c : s)
            if (c == '?' || c == '!' || c == ',' || c == ';' || c == '"') c = ' ';
        std::vector<std::string> w = QWords(s);
        size_t at = w.size();
        for (size_t i = 0; i + 1 < w.size() && at == w.size(); ++i)
            if (In(w[i], {"live", "lives", "living", "sleep", "sleeps", "sleeping", "resides", "reside"}) && In(w[i + 1], {"in", "at", "inside", "with"})) at = i;
        if (at == w.size() || at == 0 || !In(w[0], {"who", "which", "what", "whom"})) return false;
        const bool with = w[at + 1] == "with";
        std::vector<std::string> nm(w.begin() + at + 2, w.end());
        while (!nm.empty() && In(nm[0], {"the"})) nm.erase(nm.begin());
        if (nm.empty()) return false;
        const std::string name = Join(nm, " ");
        a->table = Table{};
        a->table.columns = {"cell", "bed", "owner", "who lives there"};
        a->table.numeric = {false, false, false, false};
        int64_t nNpc = 0, nFaction = 0, nMembers = 0, nUnowned = 0;
        std::string head, worldNote, worldInterp;
        if (with) {
            Resolved r = ResolveForm(name, true);
            if (!r.ok) return false;
            int64_t npc = 0;
            for (const auto& row : r.rows)
                if (Item(row.first).type == "NPC_") {
                    npc = row.first;
                    break;
                }
            if (!npc) return false;
            // her beds: owned by her, or by a faction she belongs to (rank high enough); beds of a cell she owns
            std::vector<std::pair<int64_t, int64_t>> factions;  // faction, rank
            for (const auto& f : Rows("SELECT faction, rank FROM t_npc__snam WHERE form_id = ?1", {std::to_string(Item(npc).id)}))
                factions.push_back({std::atoll(f[0].c_str()), f[1].empty() ? 0 : std::atoll(f[1].c_str())});
            std::string owners = std::to_string(npc);
            for (const auto& [f, rk] : factions) owners += "," + std::to_string(f);
            std::set<int64_t> cells;
            for (const auto& c : Rows("SELECT DISTINCT f.parent_key, r.xown, r.xrnk FROM forms f JOIN t_refr r ON r.id = f.id "
                                      "JOIN forms b ON b.form_key = r.name AND b.is_winner AND b.type = 'FURN' "
                                      "JOIN t_furn u ON u.id = b.id AND (u.mnam_active_markers & 2147483648) <> 0 "
                                      "WHERE f.is_winner AND f.type = 'REFR' AND r.xown IN (" + owners + ")", {})) {
                const int64_t own = std::atoll(c[1].c_str());
                bool mine = own == npc;
                for (const auto& [f, rk] : factions)
                    if (own == f && (c[2].empty() || rk >= std::atoll(c[2].c_str()))) mine = true;
                if (mine) cells.insert(std::atoll(c[0].c_str()));
            }
            for (const auto& c : Rows("SELECT f.form_key FROM forms f JOIN t_cell c ON c.id = f.id WHERE f.is_winner AND f.type = 'CELL' AND c.xown IN (" + owners + ")", {}))
                cells.insert(std::atoll(c[0].c_str()));
            // a faction's beds are many (every inn of the innkeepers): keep the cells where this NPC is placed, when there are any
            std::set<int64_t> placedCells;
            for (const auto& c : Rows("SELECT DISTINCT f.parent_key FROM forms f JOIN t_achr r ON r.id = f.id WHERE f.is_winner AND f.type = 'ACHR' AND r.name = ?1", {std::to_string(npc)}))
                if (!c[0].empty()) placedCells.insert(std::atoll(c[0].c_str()));
            std::set<int64_t> both;
            for (int64_t c : cells)
                if (placedCells.count(c)) both.insert(c);
            const bool narrowed = !both.empty() && both.size() < cells.size();
            if (!both.empty()) cells = both;
            if (cells.empty()) {
                a->kind = Answer::Kind::Info;
                a->message = Label(npc) + " owns no bed (nor belongs to a faction that owns one), so nobody is found to live with them.";
                return true;
            }
            BedRows(BedsInCells(cells), PlacedNpcs(cells), a, npc, &nNpc, &nFaction, &nMembers, &nUnowned);
            head = "Who lives with " + Label(npc) + ": " + std::to_string(cells.size()) + " cell(s) hold their beds" + (narrowed ? " (only the cells where they are placed)" : "");
        } else {
            std::set<int64_t> cells;
            std::string where;
            WorldHit wh;
            std::vector<int64_t> places;
            // homes are interiors, which a worldspace never holds: the location of the name wins here ("Riften city"
            // and "the city of Riften" too); a world name with no such location reads the world's occupied cells
            const bool world = FindWorld(nm, &wh);
            places = FindPlaces(world ? wh.core : name);
            if (world && !places.empty()) {
                worldInterp = "who lives in the location " + Label(places.size() == 1 ? places[0] : places[static_cast<size_t>(std::clamp(forcedPick, 0, static_cast<int>(places.size()) - 1))]) +
                              "; the location was used, not the worldspace " + WorldLabel(wh) + ", because homes are interior cells and a worldspace has none";
                worldNote = "\"" + wh.w->name + "\" also names a worldspace; the location was used because its interiors hold the homes.";
            } else if (world) {
                const std::vector<int64_t> wc = WorldCells(wh.key, true);
                cells.insert(wc.begin(), wc.end());
                where = WorldLabel(wh);
                worldNote = WorldThingsNote(wc.size(), WorldCellCount(wh.key));
                worldInterp = WorldInterp(wh, "who lives in");
                if (cells.empty()) cells.insert(-1);
            }
            if (!places.empty()) {
                if (places.size() > 1) {
                    int pick = forcedPick;
                    if (pick < 0 || pick >= static_cast<int>(places.size())) {
                        a->kind = Answer::Kind::Ask;
                        a->message = std::to_string(places.size()) + " locations match \"" + name + "\". Which one?";
                        for (size_t i = 0; i < places.size() && i < 12; ++i) {
                            a->choices.push_back(Label(places[i]));
                            Interpretation in;
                            in.family = "x_field";
                            in.slots.push_back({"q", "text", question, static_cast<int>(i)});
                            in.score = 1.0;
                            a->choiceInterps.push_back(in);
                        }
                        return true;
                    }
                    places = {places[static_cast<size_t>(pick)]};
                }
                for (const auto& c : CellsOfPlace(places[0], nullptr, nullptr)) cells.insert(c.key);
                where = Label(places[0]);
            } else if (where.empty()) {
                for (int64_t k : FormsNamed(name, "CELL")) cells.insert(k);
                where = name;
            }
            if (cells.empty()) return false;
            BedRows(BedsInCells(cells), PlacedNpcs(cells), a, 0, &nNpc, &nFaction, &nMembers, &nUnowned);
            head = "Who lives in " + where + ": " + std::to_string(cells.size()) + " cell(s)";
        }
        head += "; beds owned by an NPC " + std::to_string(nNpc) + ", by a faction " + std::to_string(nFaction) + " (" + std::to_string(nMembers) + " member rows), unowned " + std::to_string(nUnowned);
        FinishRows(a, question, offset, page, head);
        a->note = "A bed is a placed ref whose base furniture has the Sleep Marker flag (so bedrolls and hammocks count). The owner is the ref's own, else the cell's; a faction owner lists the members "
                  "(rank >= the ref's minimum rank when set) that have a placed ref (ACHR) in these cells; if none is placed here, one row says \"N members, none placed here\".";
        if (!worldNote.empty()) a->note += " " + worldNote;
        if (!worldInterp.empty()) a->interpreted = worldInterp;
        a->sql = "(who lives)";
        return true;
    }

    // ---- form lists
    bool PickOne(std::vector<int64_t>* keys, const std::string& question, const std::string& name, Answer* a) {
        if (keys->size() <= 1) return true;
        const int pick = forcedPick;
        if (pick >= 0 && pick < static_cast<int>(keys->size())) {
            *keys = {(*keys)[static_cast<size_t>(pick)]};
            return true;
        }
        a->kind = Answer::Kind::Ask;
        a->message = std::to_string(keys->size()) + " records match \"" + name + "\". Which one?";
        for (size_t i = 0; i < keys->size() && i < 12; ++i) {
            a->choices.push_back(Label((*keys)[i]));
            Interpretation in;
            in.family = "x_field";
            in.slots.push_back({"q", "text", question, static_cast<int>(i)});
            in.score = 1.0;
            a->choiceInterps.push_back(in);
        }
        return false;
    }
    bool FormListQuestion(const std::string& question, int64_t offset, int64_t page, Answer* a) {
        if (!hasPlugins || Scalar("SELECT 1 FROM st_tables WHERE data_table = 't_flst_lnam'", {}).empty()) return false;
        std::string s = Lower(question);
        for (char& c : s)
            if (c == '?' || c == '!' || c == ',' || c == ';' || c == '"') c = ' ';
        std::vector<std::string> w = QWords(s);
        size_t at = w.size(), len = 0;
        for (size_t i = 0; i < w.size() && at == w.size(); ++i) {
            if (w[i] == "formlist" || w[i] == "formlists") at = i, len = 1;
            else if (w[i] == "form" && i + 1 < w.size() && Singular(w[i + 1]) == "list") at = i, len = 2;
        }
        if (at == w.size()) return false;
        std::vector<std::string> nm(w.begin() + at + len, w.end());
        while (!nm.empty() && In(nm.back(), {"have", "has", "contain", "contains", "hold", "holds", "include", "includes"})) nm.pop_back();
        while (!nm.empty() && In(nm[0], {"the", "named", "called"})) nm.erase(nm.begin());
        if (nm.empty()) return false;
        const std::string name = Join(nm, " ");
        std::vector<int64_t> keys = FormsNamed(name, "FLST");
        if (keys.empty()) return false;
        if (!PickOne(&keys, question, name, a)) return true;
        const int64_t list = keys[0];
        a->table = Table{};
        a->table.columns = {"#", "entry", "type"};
        a->table.numeric = {true, false, false};
        int64_t nForms = 0, nNested = 0, idx = 0;
        for (const auto& r : Rows("SELECT lnam FROM t_flst_lnam WHERE form_id = ?1 ORDER BY idx", {std::to_string(Item(list).id)})) {
            if (r[0].empty() || r[0] == "0") continue;
            const int64_t e = std::atoll(r[0].c_str());
            const std::string t = Item(e).type;
            if (t == "FLST") ++nNested;
            else ++nForms;
            a->table.rows.push_back({std::to_string(++idx), Label(e), t.empty() ? "(missing)" : t + (t == "FLST" ? " (nested list, not expanded)" : "")});
        }
        FinishRows(a, question, offset, page,
                   std::to_string(a->table.rows.size()) + " entries in form list " + Label(list) + ": " + std::to_string(nForms) + " forms, " + std::to_string(nNested) + " nested form lists");
        a->sql = "(form list)";
        return true;
    }

    // ---- leveled list contents (LVLI items, LVLN NPCs, LVSP spells)
    bool LeveledListQuestion(const std::string& question, int64_t offset, int64_t page, Answer* a) {
        if (!hasPlugins) return false;
        std::string s = Lower(question);
        for (char& c : s)
            if (c == '?' || c == '!' || c == ',' || c == ';' || c == '"') c = ' ';
        int64_t level = -1;
        std::smatch m;
        static const std::regex lvRe("\\b(?:at\\s+)?(?:the\\s+)?(?:player\\s+)?level\\s+(\\d+)\\b");
        if (std::regex_search(s, m, lvRe)) {
            level = std::min(1000, atoi(m[1].str().c_str()));
            s = m.prefix().str() + " " + m.suffix().str();
        }
        std::vector<std::string> w = QWords(s);
        size_t at = w.size();
        for (size_t i = 0; i < w.size() && at == w.size(); ++i) {
            if ((w[i] == "leveled" || w[i] == "levelled" || w[i] == "level") && i + 1 < w.size() && Singular(w[i + 1]) == "list") at = i + 2;
            else if (In(w[i], {"lvli", "lvln", "lvsp"})) at = i + 1;
        }
        if (at >= w.size()) return false;
        std::vector<std::string> nm(w.begin() + at, w.end());
        while (!nm.empty() && In(nm[0], {"the", "named", "called", "of"})) nm.erase(nm.begin());
        while (!nm.empty() && In(nm.back(), {"return", "returns", "give", "gives", "contain", "contains", "drop", "drops", "yield", "yields", "have", "has", "hold", "holds"})) nm.pop_back();
        if (nm.empty()) return false;
        const std::string name = Join(nm, " ");
        std::vector<int64_t> keys;
        for (const auto& r : Rows("SELECT DISTINCT form_key FROM forms WHERE is_winner AND type IN ('LVLI', 'LVLN', 'LVSP') AND edid = ?1 COLLATE NOCASE", {name})) keys.push_back(std::atoll(r[0].c_str()));
        if (keys.empty())
            for (const auto& r : Rows("SELECT DISTINCT form_key FROM forms WHERE is_winner AND type IN ('LVLI', 'LVLN', 'LVSP') AND edid LIKE '%' || ?1 || '%' ORDER BY edid LIMIT 50", {name})) keys.push_back(std::atoll(r[0].c_str()));
        if (keys.empty()) return false;
        if (!PickOne(&keys, question, name, a)) return true;
        const int64_t list = keys[0];
        lvFilter = nullptr;
        lvMemo.clear();
        lvBusy.clear();
        std::vector<Reach> reach = LvRel(list, 1, level, 0, 0);
        std::map<int64_t, std::vector<const Reach*>> byItem;
        std::vector<int64_t> order;
        for (const auto& r : reach) {
            if (r.chance <= 0) continue;
            if (!byItem.count(r.item)) order.push_back(r.item);
            byItem[r.item].push_back(&r);
        }
        a->table = Table{};
        a->table.columns = {"item", "count", "from level", "chance", "via"};
        a->table.numeric = {false, true, true, true, false};
        constexpr size_t kMaxPaths = 20;
        for (int64_t item : order) {
            const auto& paths = byItem[item];
            double total = 0, expected = 0;
            for (const auto* r : paths) total += r->chance, expected += r->chance * r->qty;
            // identical paths (same chain, level, count: the list holds that entry several times) are one row
            struct Group {
                const Reach* first;
                int n = 0;
            };
            std::vector<Group> groups;
            std::map<std::tuple<std::vector<int64_t>, int64_t, double>, size_t> where;
            for (const auto* r : paths) {
                const auto key = std::make_tuple(r->path, r->level, r->qty);
                auto it = where.find(key);
                if (it == where.end()) where[key] = groups.size(), groups.push_back({r, 1});
                else ++groups[it->second].n;
            }
            const size_t all = groups.size();
            if (groups.size() > kMaxPaths) {
                std::partial_sort(groups.begin(), groups.begin() + kMaxPaths, groups.end(), [](const Group& x, const Group& y) { return x.first->chance * x.n > y.first->chance * y.n; });
                groups.resize(kMaxPaths);
            }
            std::stable_sort(groups.begin(), groups.end(), [](const Group& x, const Group& y) { return x.first->level < y.first->level; });
            const std::string label = Label(item);
            for (const auto& g : groups) {
                const double each = g.first->chance, sum = each * g.n;
                std::string via = PathText(Reach{g.first->item, sum, g.first->qty, g.first->level, g.first->path});
                if (g.n > 1) via += " (" + std::to_string(g.n) + " entries of " + Pct(each) + ")";
                a->table.rows.push_back({label, Num(g.first->qty), std::to_string(g.first->level), Pct(sum), via});
            }
            if (all > groups.size()) a->table.rows.push_back({label, "", "", "", "... and " + std::to_string(all - groups.size()) + " more paths (all counted in the total)"});
            if (paths.size() > 1) a->table.rows.push_back({label, "~" + Num(expected), "", Pct(total), "total of " + std::to_string(paths.size()) + " entries"});
        }
        const std::string typeName = Item(list).type == "LVLN" ? "NPCs" : Item(list).type == "LVSP" ? "spells" : "items";
        FinishRows(a, question, offset, page,
                   std::to_string(order.size()) + " " + typeName + " can come from " + Label(list) + (level >= 0 ? " (chances at player level " + std::to_string(level) + ")" : " (every level; each line says from which level)"));
        a->note = "Every entry of every nested list is followed: each line is one path with the player level it first appears at and its chance there (chance none, flags, N rolls); the chances of one item are added "
                  "(across rolls the sum is the expected count and can pass 100%). Say \"at level N\" for the chances at that player level.";
        a->sql = "(leveled list)";
        return true;
    }

    // ------------------------------------------------------------ ask

    bool HasRefineMarker(const std::vector<Tok>& toks) const {
        for (const auto& m : refineMarkers)
            for (size_t i = 0; i < toks.size(); ++i)
                if (WordsAt(toks, i, m)) return true;
        return false;
    }

    Answer AskQ(const std::string& question, const Interpretation* last, int64_t offset, int64_t page) {
        int64_t t0 = NowMs();
        Answer a;
        std::string q = Trim(question);
        if (q.empty()) {
            a.kind = Answer::Kind::Unknown;
            a.message = "Ask a question, for example: which meshes use femalehead.dds";
            return a;
        }
        Answer fieldUnknown;   // "No record is named ..." from a column reading: said only when no family reads the question
        bool haveFieldUnknown = false;
        if (AnyFieldQuestion(q, offset, page, &a)) {
            if (a.kind == Answer::Kind::Unknown && !pendingUnknown.empty() && a.message == pendingUnknown) {
                fieldUnknown = a;
                haveFieldUnknown = true;
                a = Answer();
            } else {
                a.ms = static_cast<double>(NowMs() - t0);
                return a;
            }
        }
        freeFitsCache.clear();  // words can be taught between questions
        std::vector<Tok> toks = Tokenize(q);
        std::vector<Candidate> cands;
        Candidate missingBest;  // the best family whose database is not loaded: it may fit far better than any that is
        double missingScore = 0;
        for (const auto& f : families) {
            if (!Available(f)) {
                Candidate c = Score(f, toks);
                if (c.score > missingScore) missingScore = c.score, missingBest = c;
                continue;
            }
            Candidate c = Score(f, toks);
            if (c.score > 0.05) cands.push_back(c);
        }
        std::sort(cands.begin(), cands.end(), [](const Candidate& x, const Candidate& y) { return x.score > y.score; });

        // follow-up: change the last question
        Candidate refine;
        double refineScore = 0;
        if (last && !last->family.empty()) {
            const Family* lf = Find(last->family);
            if (lf && Available(*lf)) {
                Detected d = DetectOptions(*lf, toks);
                std::vector<Tok> rest;
                for (const auto& t : d.toks)
                    if (!(t.ent == Ent::None && stop.count(t.raw))) rest.push_back(t);
                refine.fam = lf;
                refine.options = last->options;
                refine.slots = last->slots;
                for (auto& s : refine.slots) s.pick = -1;
                bool changed = false;
                for (const auto& o : d.options)
                    if (std::find(refine.options.begin(), refine.options.end(), o) == refine.options.end())
                        refine.options.push_back(o), changed = true;
                // "show all" / "all of them again": options off
                for (size_t i = 0; i < toks.size(); ++i)
                    if (WordsAt(toks, i, {"all", "of", "them"}) || WordsAt(toks, i, {"show", "all"}) || WordsAt(toks, i, {"no", "filter"})) {
                        refine.options.clear();
                        changed = true;
                    }
                // a new name of the same kind replaces the old one
                std::vector<size_t> used;
                for (auto& s : refine.slots)
                    for (size_t i = 0; i < rest.size(); ++i)
                        if (rest[i].ent != Ent::None && EntityFits(rest[i], s.kind) &&
                            std::find(used.begin(), used.end(), i) == used.end()) {
                            s.text = rest[i].text;
                            used.push_back(i);
                            changed = true;
                            break;
                        }
                // scope words ("in X.esp")
                for (const auto& h : FindScopes(*lf, rest)) {
                    if (std::find(refine.options.begin(), refine.options.end(), h.option) == refine.options.end()) refine.options.push_back(h.option);
                    refine.slots.push_back({h.slotName, h.slotName, h.text, -1});
                    changed = true;
                }
                size_t leftover = 0;
                for (size_t i = 0; i < rest.size(); ++i)
                    if (std::find(used.begin(), used.end(), i) == used.end() && !(rest[i].ent == Ent::None && canon.count(rest[i].raw) == 0 && vocab.count(rest[i].word) == 0 && rest[i].raw.size() <= 3))
                        ++leftover;
                bool marker = HasRefineMarker(toks);
                // "only missing" after a question that has no such option: say so
                size_t uncovered = 0;  // words that are neither option phrases nor refine words
                {
                    std::vector<bool> cov(rest.size(), false);
                    auto cover = [&](const std::vector<std::string>& ph) {
                        for (size_t i = 0; i < rest.size(); ++i)
                            if (!ph.empty() && WordsAt(rest, i, ph))
                                for (size_t k = 0; k < ph.size(); ++k) cov[i + k] = true;
                    };
                    for (const auto& [id, phrases] : options)
                        for (const auto& ph : phrases) cover(ph);
                    for (const auto& m : refineMarkers) cover(m);
                    for (bool c : cov) uncovered += c ? 0 : 1;
                }
                if (!changed && !d.ignored.empty() && uncovered == 0) {
                    std::vector<std::string> takes;
                    for (const auto& [o, def] : lf->options) takes.push_back(ReplaceAll(o, "_", " "));
                    a.kind = Answer::Kind::Info;
                    a.message = "\"" + Join(d.ignored, "\", \"") + "\" can't narrow the last question (" + Interpreted(*lf, last->slots, last->options) + ")." +
                                (takes.empty() ? "" : " It takes: " + Join(takes, ", ") + ".");
                    a.interp = *last;
                    a.ms = static_cast<double>(NowMs() - t0);
                    return a;
                }
                if (changed && (marker || leftover == 0)) refineScore = leftover == 0 ? 0.97 : 0.85;
                else if (changed && leftover <= 1) refineScore = 0.6;
            }
        }
        double top = cands.empty() ? 0 : cands[0].score;
        if (haveFieldUnknown && top < 0.75) {   // no family reads it either: the column reading's complaint stands
            fieldUnknown.ms = static_cast<double>(NowMs() - t0);
            return fieldUnknown;
        }
        if (refineScore > 0 && refineScore >= top) {
            Interpretation in;
            in.family = refine.fam->id;
            in.options = refine.options;
            in.slots = refine.slots;
            in.score = refineScore;
            in.refined = true;
            a = RunInterp(in, offset, page);
            a.interp = in;
            a.ms = static_cast<double>(NowMs() - t0);
            return a;
        }

        // resolve the best few: a name that matches nothing sinks its family
        size_t check = std::min<size_t>(cands.size(), 6);
        std::vector<std::string> whyNot;
        for (size_t i = 0; i < check; ++i) {
            if (cands[i].score < 0.3) break;
            for (const auto& sv : cands[i].slots) {
                if (sv.kind == "text" || sv.kind == "field" || sv.kind == "number") continue;
                Resolved r = ResolveSlot(*cands[i].fam, sv);
                if (!r.ok) {
                    cands[i].score *= 0.45;
                    whyNot.push_back(r.why);
                } else if (r.ambiguous) {
                    cands[i].score *= 0.85;
                }
            }
        }
        std::sort(cands.begin(), cands.end(), [](const Candidate& x, const Candidate& y) { return x.score > y.score; });
        top = cands.empty() ? 0 : cands[0].score;
        // A question for the database that isn't loaded ("how many female npcs in skyrim.esm" with only the asset
        // database): say which database it needs instead of answering a weaker match from the other one.
        if (missingBest.fam && missingScore >= 0.5 && missingScore > top + 0.05) {
            a.kind = Answer::Kind::Unknown;
            const std::string& db = missingBest.fam->db;
            a.message = std::string(db == "assets"    ? "That needs an asset database: skqe build-assets, then skqe db use <assets.db>."
                                    : db == "plugins" ? "That needs a plugin database: skqe build-db, then skqe db use <plugins.db>."
                                                      : "That needs both databases: skqe db use <plugins.db> <assets.db>.") +
                        " (It reads as: " + missingBest.fam->title + ".)";
            a.ms = static_cast<double>(NowMs() - t0);
            return a;
        }
        auto interpOf = [](const Candidate& c) {
            Interpretation in;
            in.family = c.fam->id;
            in.options = c.options;
            in.slots = c.slots;
            in.score = c.score;
            return in;
        };
        if (top >= 0.6) {
            // a near tie between different readings: ask
            if (cands.size() > 1 && cands[1].fam->id != cands[0].fam->id && cands[1].score > top - 0.05 &&
                (top < 0.92 || cands[1].score >= top - 0.005)) {
                a.kind = Answer::Kind::Ask;
                a.message = "Two readings fit. Which did you mean?";
                for (size_t i = 0; i < cands.size() && i < 3 && cands[i].score > top - 0.08; ++i) {
                    a.choices.push_back(Interpreted(*cands[i].fam, cands[i].slots, cands[i].options));
                    a.choiceInterps.push_back(interpOf(cands[i]));
                }
                a.ms = static_cast<double>(NowMs() - t0);
                return a;
            }
            Interpretation in = interpOf(cands[0]);
            a = RunInterp(in, offset, page);
            if (!cands[0].ignored.empty() && a.kind != Answer::Kind::Error)
                a.note += std::string(a.note.empty() ? "" : " ") + "(Ignored: \"" + Join(cands[0].ignored, "\", \"") + "\" - not an option here.)";
            a.ms = static_cast<double>(NowMs() - t0);
            return a;
        }
        if (top >= 0.33) {
            a.kind = Answer::Kind::Ask;
            a.message = "Not sure what you're asking. Closest:";
            for (size_t i = 0; i < cands.size() && i < 3 && cands[i].score >= 0.25; ++i) {
                a.choices.push_back(Interpreted(*cands[i].fam, cands[i].slots, cands[i].options));
                a.choiceInterps.push_back(interpOf(cands[i]));
            }
            if (!whyNot.empty()) a.note = "(" + whyNot[0] + ")";
            a.ms = static_cast<double>(NowMs() - t0);
            return a;
        }
        a.kind = Answer::Kind::Unknown;
        a.message = "I don't know that one yet.";
        if (!whyNot.empty()) a.message += " (" + whyNot[0] + ")";
        for (size_t i = 0; i < cands.size() && i < 3; ++i) {
            a.choices.push_back(Interpreted(*cands[i].fam, cands[i].slots, cands[i].options));
            a.choiceInterps.push_back(interpOf(cands[i]));
        }
        a.ms = static_cast<double>(NowMs() - t0);
        return a;
    }
};

// ================================================================== Engine

Engine::Engine() : impl_(std::make_unique<Impl>()) {}
Engine::~Engine() = default;
bool Engine::LoadFamilies(std::string* error) { return impl_->Load(error); }
bool Engine::Open(const std::vector<std::wstring>& dbs, std::string* error) { return impl_->OpenDbs(dbs, error); }
const DbInfo& Engine::plugins() const { return impl_->pinfo; }
const DbInfo& Engine::assets() const { return impl_->ainfo; }
Answer Engine::Ask(const std::string& q, const Interpretation* last, int64_t offset, int64_t page) {
    return impl_->AskQ(q, last, offset, page);
}
Table SplitRecordColumns(const Table& t) {
    static const std::regex rec("^(.+?\\.es[mpl]):([0-9A-Fa-f]{6,8})(?: ([^ \"][^ ]*))?(?: \"(.*)\")?$", std::regex::icase);
    std::vector<bool> isRec(t.columns.size(), false);
    for (size_t c = 0; c < t.columns.size(); ++c) {
        size_t seen = 0;
        bool all = true;
        for (const auto& r : t.rows) {
            if (c >= r.size() || r[c].empty()) continue;
            ++seen;
            if (!std::regex_match(r[c], rec)) {
                all = false;
                break;
            }
        }
        isRec[c] = all && seen > 0;
    }
    Table out;
    for (size_t c = 0; c < t.columns.size(); ++c) {
        if (isRec[c]) {
            out.columns.push_back(t.columns[c] + "_formid");
            out.columns.push_back(t.columns[c] + "_edid");
            out.columns.push_back(t.columns[c] + "_name");
        } else {
            out.columns.push_back(t.columns[c]);
        }
    }
    for (const auto& r : t.rows) {
        std::vector<std::string> row;
        for (size_t c = 0; c < t.columns.size(); ++c) {
            const std::string cell = c < r.size() ? r[c] : "";
            std::smatch m;
            if (isRec[c]) {
                if (!cell.empty() && std::regex_match(cell, m, rec)) {
                    row.push_back(m[1].str() + ":" + m[2].str());
                    row.push_back(m[3].matched ? m[3].str() : "");
                    row.push_back(m[4].matched ? m[4].str() : "");
                } else {
                    row.insert(row.end(), 3, "");
                }
            } else {
                row.push_back(cell);
            }
        }
        out.rows.push_back(row);
    }
    out.numeric.assign(out.columns.size(), false);
    return out;
}

Answer Engine::Run(const Interpretation& in, int64_t offset, int64_t page) { return impl_->RunInterp(in, offset, page); }
bool Engine::Teach(const std::string& line, std::string* message) { return impl_->Teach(line, message); }

std::vector<std::string> Engine::What(const std::string& phrase) { return impl_->What(phrase); }

std::vector<Engine::FamilyInfo> Engine::Families() const {
    std::vector<FamilyInfo> out;
    for (const auto& f : impl_->families) {
        std::string ex = f.wordings.empty() ? "" : f.wordings[0];
        out.push_back({f.id, f.group, f.title, ex, f.db, impl_->Available(f), f.tests.empty() ? "" : f.tests[0].q});
    }
    return out;
}

std::vector<std::string> Engine::Explain(const std::string& question) {
    std::vector<std::string> out;
    auto toks = impl_->Tokenize(question);
    std::string line = "tokens:";
    for (const auto& t : toks) {
        static const char* names[] = {"", "file", "formid", "lo-formid", "number", "folder", "quoted"};
        line += " [" + (t.ent == Ent::None ? t.raw + (t.word != t.raw ? "=" + t.word : "") : std::string(names[static_cast<int>(t.ent)]) + ":" + t.text) + "]";
    }
    out.push_back(line);
    std::vector<Candidate> cands;
    for (const auto& f : impl_->families)
        if (impl_->Available(f)) cands.push_back(impl_->Score(f, toks));
    std::sort(cands.begin(), cands.end(), [](const Candidate& x, const Candidate& y) { return x.score > y.score; });
    for (size_t i = 0; i < cands.size() && i < 8; ++i) {
        char b[32];
        snprintf(b, sizeof b, "%.3f", cands[i].score);
        std::string l = std::string(b) + "  " + cands[i].fam->id;
        for (const auto& sv : cands[i].slots) l += "  " + sv.name + "=\"" + sv.text + "\"";
        if (!cands[i].options.empty()) l += "  options: " + Join(cands[i].options, ",");
        out.push_back(l);
    }
    return out;
}

std::vector<std::string> Engine::SelfTest(int* failures, int* run) {
    std::vector<std::string> out;
    *failures = 0;
    *run = 0;
    // wordings that read the same in two families (after stop words and synonyms)
    std::map<std::string, std::string> seenPat;
    for (const auto& f : impl_->families)
        for (size_t i = 0; i < f.patterns.size(); ++i) {
            std::string key;
            for (const auto& t : f.patterns[i]) key += (t.slot >= 0 ? "{" + f.slots[t.slot].kind + "}" : t.word) + " ";
            for (const auto& o : f.implied[i]) key += "+" + o;
            auto it = seenPat.find(key);
            if (it != seenPat.end() && it->second != f.id) {
                out.push_back("DUP   \"" + f.wordings[i] + "\" (" + f.id + ") reads the same as a wording of " + it->second + ": " + key);
                ++*failures;
            } else {
                seenPat[key] = f.id;
            }
        }
    if (impl_->hasPlugins)  // questions the handlers answer (family x_field)
        for (const auto& t : impl_->handlerTests) {
            ++*run;
            Answer a = impl_->AskQ(t.q, nullptr, 0, 10);
            const bool ok = a.interp.family == "x_field" && a.kind == Answer::Kind::Rows && a.total >= t.minRows;
            char buf[64];
            snprintf(buf, sizeof buf, "%6.0f ms", a.ms);
            std::string line = std::string(ok ? "ok    " : "FAIL  ") + buf + "  x_field  \"" + t.q + "\"";
            if (!ok) {
                line += "  -> " + (a.interp.family == "x_field" ? std::string() : "got " + (a.interp.family.empty() ? std::string("(none)") : a.interp.family) + ", ") +
                        (a.message.empty() ? std::to_string(a.total) + " rows" : a.message);
                ++*failures;
            }
            out.push_back(line);
        }
    for (const auto& f : impl_->families) {
        if (!impl_->Available(f)) continue;
        for (const auto& t : f.tests) {
            ++*run;
            Answer a = impl_->AskQ(t.q, nullptr, 0, 10);
            bool famOk = a.interp.family == f.id;
            bool kindOk = a.kind == Answer::Kind::Rows || a.kind == Answer::Kind::Detail ||
                          (a.kind == Answer::Kind::Info && (a.countValue >= 0 || !a.message.empty()));
            bool rowsOk = a.total >= t.minRows || a.countValue >= t.minRows || (a.kind == Answer::Kind::Info && t.minRows == 0);
            bool ok = famOk && kindOk && rowsOk;
            char buf[64];
            snprintf(buf, sizeof buf, "%6.0f ms", a.ms);
            std::string line = std::string(ok ? "ok    " : "FAIL  ") + buf + "  " + f.id + "  \"" + t.q + "\"";
            if (!famOk) line += "  -> got " + (a.interp.family.empty() ? std::string("(none)") : a.interp.family);
            if (!kindOk || !rowsOk) line += "  -> " + (a.message.empty() ? std::to_string(a.total) + " rows" : a.message);
            if (!ok) ++*failures;
            out.push_back(line);
        }
    }
    return out;
}

// ================================================================== state & log

std::string LocalTimeText(const std::string& isoUtc) {
    unsigned y, mo, d, h, mi, s = 0;
    if (sscanf(isoUtc.c_str(), "%4u-%2u-%2uT%2u:%2u:%2u", &y, &mo, &d, &h, &mi, &s) < 5) return isoUtc;
    std::tm utc{};
    utc.tm_year = static_cast<int>(y) - 1900;
    utc.tm_mon = static_cast<int>(mo) - 1;
    utc.tm_mday = static_cast<int>(d);
    utc.tm_hour = static_cast<int>(h);
    utc.tm_min = static_cast<int>(mi);
    utc.tm_sec = static_cast<int>(s);
    const time_t t = platform::TimeFromUtc(&utc);
    std::tm local{};
    if (t == static_cast<time_t>(-1) || !platform::LocalTime(t, &local)) return isoUtc;
    std::tm asUtc = local;  // the local wall time read as UTC: its difference is the offset that applied then
    const long long minutes = (static_cast<long long>(platform::TimeFromUtc(&asUtc)) - static_cast<long long>(t)) / 60;
    char zone[24] = "UTC";
    if (minutes != 0) {
        const long long a = minutes < 0 ? -minutes : minutes;
        if (a % 60) snprintf(zone, sizeof(zone), "UTC%c%lld:%02lld", minutes < 0 ? '-' : '+', a / 60, a % 60);
        else snprintf(zone, sizeof(zone), "UTC%c%lld", minutes < 0 ? '-' : '+', a / 60);
    }
    char buf[64];
    snprintf(buf, sizeof(buf), "%04d-%02d-%02d %02d:%02d %s", local.tm_year + 1900, local.tm_mon + 1, local.tm_mday, local.tm_hour,
             local.tm_min, zone);
    return buf;
}

std::wstring StateDir() {
    // SKQE_DBQ_STATE: another folder, so tests don't write into the real history
    std::wstring env;
    if (platform::GetEnv("SKQE_DBQ_STATE", &env) && !env.empty()) {
        platform::MakeDir(env);
        return env;
    }
    // %LOCALAPPDATA%\\skqe\\dbq; on Linux $XDG_DATA_HOME/skqe/dbq (~/.local/share/skqe/dbq); macOS ~/Library/Application Support/skqe/dbq
    std::wstring dir = platform::LocalAppDataDir();
#ifndef _WIN32
    std::error_code ec;
    std::filesystem::create_directories(platform::ResolveCase(dir), ec);
#endif
    dir += platform::kSep;
    dir += L"skqe";
    platform::MakeDir(dir);
    dir += platform::kSep;
    dir += L"dbq";
    platform::MakeDir(dir);
    return dir;
}

namespace {
std::string IsoNow() {
    std::time_t t = std::time(nullptr);
    std::tm tm{};
    platform::LocalTime(t, &tm);
    char b[32];
    std::strftime(b, sizeof b, "%Y-%m-%dT%H:%M:%S", &tm);
    return b;
}
void AppendLine(const std::wstring& file, const std::string& line) {
    std::ofstream f(skqe::platform::ResolveCase(file), std::ios::binary | std::ios::app);
    f << line << "\n";
}
Value SlotsToValue(const std::vector<SlotValue>& slots) {
    Value list = Value::List();
    for (const auto& s : slots) {
        Value m = Value::Map();
        m.Set("name", Value::Str(s.name));
        m.Set("kind", Value::Str(s.kind));
        m.Set("text", Value::Str(s.text));
        if (s.pick >= 0) m.Set("pick", Value::Int(s.pick));
        list.Items().push_back(m);
    }
    return list;
}
Value InterpToValue(const Interpretation& in) {
    Value m = Value::Map();
    m.Set("family", Value::Str(in.family));
    Value opts = Value::List();
    for (const auto& o : in.options) opts.Items().push_back(Value::Str(o));
    m.Set("options", opts);
    m.Set("slots", SlotsToValue(in.slots));
    if (in.refined) m.Set("refined", Value::Bool(true));
    return m;
}
bool InterpFromValue(const Value& v, Interpretation* in) {
    const Value* f = v.Find("family");
    if (!f || !f->IsString()) return false;
    in->family = f->AsString();
    in->options.clear();
    in->slots.clear();
    if (const Value* o = v.Find("options"))
        for (const auto& x : o->Items()) in->options.push_back(x.AsString());
    if (const Value* s = v.Find("slots"))
        for (const auto& x : s->Items()) {
            SlotValue sv;
            if (const Value* a = x.Find("name")) sv.name = a->AsString();
            if (const Value* a = x.Find("kind")) sv.kind = a->AsString();
            if (const Value* a = x.Find("text")) sv.text = a->AsString();
            if (const Value* a = x.Find("pick")) sv.pick = static_cast<int>(a->AsInt());
            in->slots.push_back(sv);
        }
    return true;
}
const char* KindName(Answer::Kind k) {
    switch (k) {
        case Answer::Kind::Rows: return "rows";
        case Answer::Kind::Detail: return "detail";
        case Answer::Kind::Ask: return "ask";
        case Answer::Kind::Unknown: return "unknown";
        case Answer::Kind::Error: return "error";
        case Answer::Kind::Info: return "info";
    }
    return "";
}
}  // namespace

std::string InterpToJson(const Interpretation& in) {
    std::string s;
    WriteJson(InterpToValue(in), &s);
    return s;
}
bool InterpFromJson(const std::string& json, Interpretation* in) {
    Value v;
    std::string err;
    return ParseJson(json, &v, &err) && InterpFromValue(v, in);
}

void LogQuestion(const std::string& source, const std::string& question, const Answer& a, const std::vector<std::wstring>& dbs) {
    Value m = Value::Map();
    m.Set("time", Value::Str(IsoNow()));
    m.Set("source", Value::Str(source));
    m.Set("q", Value::Str(question));
    m.Set("result", Value::Str(KindName(a.kind)));
    m.Set("interpreted", Value::Str(a.interpreted));
    m.Set("interp", InterpToValue(a.interp));
    m.Set("total", Value::Int(a.total));
    if (a.countValue >= 0) m.Set("count", Value::Int(a.countValue));
    if (!a.message.empty()) m.Set("message", Value::Str(a.message));
    if (!a.choices.empty()) {
        Value c = Value::List();
        for (const auto& x : a.choices) c.Items().push_back(Value::Str(x));
        m.Set("choices", c);
    }
    m.Set("ms", Value::Int(static_cast<int64_t>(a.ms)));
    Value d = Value::List();
    for (const auto& p : dbs) d.Items().push_back(Value::Str(ToUtf8(p)));
    m.Set("dbs", d);
    std::string line;
    WriteJson(m, &line);
    AppendLine(StateDir() + L"\\history.jsonl", line);
}

void LogFeedback(const std::string& kind, const std::string& text) {
    Value m = Value::Map();
    m.Set("time", Value::Str(IsoNow()));
    m.Set("feedback", Value::Str(kind));
    m.Set("text", Value::Str(text));
    std::string line;
    WriteJson(m, &line);
    AppendLine(StateDir() + L"\\history.jsonl", line);
}

bool LoadState(CliState* s) {
    std::ifstream f(skqe::platform::ResolveCase(StateDir() + L"\\state.json"), std::ios::binary);
    if (!f) return false;
    std::stringstream ss;
    ss << f.rdbuf();
    Value v;
    std::string err;
    if (!ParseJson(ss.str(), &v, &err)) return false;
    if (const Value* d = v.Find("dbs"))
        for (const auto& x : d->Items()) s->dbs.push_back(ToWide(x.AsString()));
    if (const Value* l = v.Find("last")) s->hasLast = InterpFromValue(*l, &s->last);
    if (const Value* x = v.Find("question")) s->lastQuestion = x->AsString();
    if (const Value* x = v.Find("offset")) s->offset = x->AsInt();
    if (const Value* x = v.Find("page_size")) s->pageSize = x->AsInt();
    if (const Value* x = v.Find("console")) s->console = x->AsString();
    if (const Value* x = v.Find("time")) s->time = x->AsInt();
    if (const Value* x = v.Find("no_db")) s->noDb = x->AsString();
    if (const Value* x = v.Find("build_pid")) s->buildPid = x->AsInt();
    if (const Value* c = v.Find("choices"))
        for (const auto& x : c->Items()) {
            Interpretation in;
            if (InterpFromValue(x, &in)) s->choices.push_back(in);
        }
    return true;
}

bool SaveState(const CliState& s) {
    Value m = Value::Map();
    Value d = Value::List();
    for (const auto& p : s.dbs) d.Items().push_back(Value::Str(ToUtf8(p)));
    m.Set("dbs", d);
    if (s.hasLast) {
        m.Set("last", InterpToValue(s.last));
        m.Set("question", Value::Str(s.lastQuestion));
        m.Set("offset", Value::Int(s.offset));
        m.Set("page_size", Value::Int(s.pageSize));
        m.Set("console", Value::Str(s.console));
        m.Set("time", Value::Int(s.time));
    }
    Value c = Value::List();
    for (const auto& in : s.choices) c.Items().push_back(InterpToValue(in));
    m.Set("choices", c);
    if (!s.noDb.empty()) m.Set("no_db", Value::Str(s.noDb));
    if (s.buildPid) m.Set("build_pid", Value::Int(s.buildPid));
    std::string text;
    WriteJson(m, &text);
    std::ofstream f(skqe::platform::ResolveCase(StateDir() + L"\\state.json"), std::ios::binary | std::ios::trunc);
    f << text;
    return static_cast<bool>(f);
}

}  // namespace skqe::dbq
