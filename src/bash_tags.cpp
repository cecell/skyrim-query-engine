#include "bash_tags.h"

#include "data_files.h"

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <set>

namespace skqe::bashtags {

using recdiff::Dump;
using recdiff::Pick;
using recdiff::SameValues;
using recdiff::SigMap;

namespace {

std::vector<std::string> CsvRow(const std::string& line) {
    std::vector<std::string> out;
    std::string cur;
    bool q = false;
    for (size_t i = 0; i < line.size(); ++i) {
        const char c = line[i];
        if (q) {
            if (c == '"' && i + 1 < line.size() && line[i + 1] == '"') cur += '"', ++i;
            else if (c == '"') q = false;
            else cur += c;
        } else if (c == '"') {
            q = true;
        } else if (c == ',') {
            out.push_back(cur);
            cur.clear();
        } else {
            cur += c;
        }
    }
    out.push_back(cur);
    return out;
}

std::string Short(std::string s, size_t n = 200) {
    if (s.size() > n) s = s.substr(0, n) + "...";
    return s;
}

std::string DumpAll(const std::vector<Value>& v) {
    if (v.empty()) return "(absent)";
    if (v.size() == 1) return Short(Dump(v[0]));
    std::string s = "[";
    for (size_t i = 0; i < v.size(); ++i) s += (i ? "," : "") + Dump(v[i]);
    return Short(s + "]");
}

// A list rule's entries: a list value gives its items, anything else itself.
std::vector<std::string> Entries(const std::vector<Value>& vs) {
    std::vector<std::string> out;
    for (const auto& v : vs) {
        if (v.kind() == Value::Kind::List) {
            for (const auto& i : v.Items()) out.push_back(Dump(i));
        } else {
            out.push_back(Dump(v));
        }
    }
    return out;
}

std::map<std::string, int> Count(const std::vector<std::string>& e) {
    std::map<std::string, int> m;
    for (const auto& s : e) ++m[s];
    return m;
}

// Flags field: the first value as an unsigned number (absent: 0).
uint64_t FlagsOf(const std::vector<Value>& vs) {
    for (const auto& v : vs) {
        if (v.kind() == Value::Kind::List && !v.Items().empty() && v.Items()[0].kind() == Value::Kind::Int)
            return static_cast<uint64_t>(v.Items()[0].AsInt());
        if (v.kind() == Value::Kind::Int || v.kind() == Value::Kind::Bool) return static_cast<uint64_t>(v.AsInt());
    }
    return 0;
}

std::vector<Value> PickAlt(const SigMap& m, const std::vector<std::string>& alts) {
    for (const auto& a : alts) {
        auto v = Pick(m, a);
        if (!v.empty()) return v;
    }
    return {};
}

// Tuples of a list_relev rule: entry key -> the tuples (members joined) of every instance.
std::map<std::string, std::vector<std::string>> Tuples(const SigMap& m, const std::vector<std::string>& members) {
    std::vector<std::vector<Value>> per;
    size_t n = SIZE_MAX;
    for (const auto& mem : members) {
        per.push_back(Pick(m, mem));
        n = std::min(n, per.back().size());
    }
    std::map<std::string, std::vector<std::string>> out;
    if (n == SIZE_MAX) return out;
    for (size_t i = 0; i < n; ++i) {
        std::string t;
        for (size_t k = 0; k < per.size(); ++k) t += (k ? "," : "") + Dump(per[k][i]);
        out[Dump(per[0][i])].push_back(t);
    }
    for (auto& e : out) std::sort(e.second.begin(), e.second.end());
    return out;
}

// Set comparison: repeated subrecords and list members in a canonical order.
void SortValues(std::vector<Value>* v) {
    auto canon = [](Value* x) {
        if (x->kind() == Value::Kind::List) {
            std::stable_sort(x->Items().begin(), x->Items().end(), [](const Value& a, const Value& b) { return Dump(a) < Dump(b); });
        }
    };
    for (auto& x : *v) canon(&x);
    std::stable_sort(v->begin(), v->end(), [](const Value& a, const Value& b) { return Dump(a) < Dump(b); });
}

// Fields that are sets of unrelated entries: order is no change. Positional lists (OBND, destructible stages, DALC, objectives ...) are not.
bool SetLike(const std::string& field) {
    static const std::set<std::string> k = {"KWDA", "SNAM", "SPLO", "PKID", "XCLR", "INAM", "PRKR", "SPOR", "OCOR", "GWOR", "ECOR"};
    for (const auto& a : recdiff::Split(field, '|'))
        for (const auto& b : recdiff::Split(a, ','))
            for (const auto& c : recdiff::Split(b, '+'))
                if (c.size() < 4 || !k.count(c.substr(0, 4))) return false;
    return true;
}

}  // namespace

bool Table::Parse(const std::string& csv, std::string* error) {
    rules_.clear();
    byType_.clear();
    tags_.clear();
    size_t at = 0, lineNo = 0;
    while (at < csv.size()) {
        size_t e = csv.find('\n', at);
        std::string line = csv.substr(at, e == std::string::npos ? std::string::npos : e - at);
        at = e == std::string::npos ? csv.size() : e + 1;
        ++lineNo;
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        if (line.empty() || line[0] == '#') continue;
        if (line.rfind("tag,", 0) == 0) continue;  // the header line
        auto c = CsvRow(line);
        if (c.size() != 5) {
            *error = "bash_tags.csv line " + std::to_string(lineNo) + ": 5 columns expected";
            return false;
        }
        Rule r;
        r.tag = c[0], r.record = c[1], r.field = c[2];
        if (!c[3].empty()) r.bit = std::atoi(c[3].c_str());
        const std::string& m = c[4];
        if (m == "default") r.mode = Mode::Default;
        else if (m == "flag_bits") r.mode = Mode::FlagBits;
        else if (m == "list_add") r.mode = Mode::ListAdd;
        else if (m == "list_delev") r.mode = Mode::ListDelev;
        else if (m == "list_relev") r.mode = Mode::ListRelev;
        else if (m == "equivalent") r.mode = Mode::Equivalent;
        else if (m == "flag_count") r.mode = Mode::FlagCount;
        else {
            *error = "bash_tags.csv line " + std::to_string(lineNo) + ": unknown mode " + m;
            return false;
        }
        if (r.mode == Mode::FlagBits && (r.bit < 1 || r.bit > 32)) {
            *error = "bash_tags.csv line " + std::to_string(lineNo) + ": flag_bit must be 1 to 32";
            return false;
        }
        if (r.tag.empty() || r.record.size() != 4 || r.field.size() < 4) {
            *error = "bash_tags.csv line " + std::to_string(lineNo) + ": tag, 4-letter record and field expected";
            return false;
        }
        rules_.push_back(std::move(r));
    }
    Index();
    return !rules_.empty() || (*error = "bash_tags.csv has no rules", false);
}

void Table::Index() {
    byType_.clear();
    cover_.clear();
    std::set<std::string> tags;
    for (size_t i = 0; i < rules_.size(); ++i) {
        byType_[rules_[i].record].push_back(i);
        tags.insert(rules_[i].tag);
    }
    for (const auto& r : rules_)
        for (const auto& a : recdiff::Split(r.field, '|'))
            for (const auto& b : recdiff::Split(a, ','))
                for (const auto& c : recdiff::Split(b, '+')) {
                    if (c.size() < 4) continue;
                    std::string path = c.size() > 5 && c[4] == '.' ? c.substr(5) : std::string();
                    cover_[r.record].push_back({c.substr(0, 4), path});
                }
    tags_.assign(tags.begin(), tags.end());
}

// The user's earlier analyzer where it differs from the table (see bash_tags.h).
void Table::ApplyAnalyzerCompat() {
    static const std::set<std::string> silent = {"EffectStats", "Outfits.Add", "Outfits.Remove", "NPC.Perks.Add", "NPC.Perks.Remove",
                                                 "NPC.Perks.Change", "Relations.Add", "Relations.Change", "Relations.Remove", "SpellStats"};
    std::vector<Rule> out;
    for (const auto& r : rules_) {
        if (silent.count(r.tag)) continue;
        if (r.tag == "Actors.RecordFlags" || r.tag == "C.RecordFlags") continue;
        if (r.tag == "Graphics" && r.mode == Mode::Equivalent) continue;
        out.push_back(r);
    }
    auto add = [&](const char* tag, const char* rec, const char* field, int bit, Mode m) {
        Rule r;
        r.tag = tag, r.record = rec, r.field = field, r.bit = bit, r.mode = m;
        out.push_back(r);
    };
    add("Actors.RecordFlags", "NPC_", "ACBS.flags", 0, Mode::FlagCount);
    add("C.RecordFlags", "CELL", "DATA.flags", 0, Mode::FlagCount);
    for (const char* rec : {"ARMO", "ARMA"}) {
        add("Graphics", rec, "BODT.first_person_flags", 0, Mode::Default);
        add("Graphics", rec, "BOD2.first_person_flags", 0, Mode::Default);
    }
    rules_ = std::move(out);
    compat_ = true;
    Index();
}

bool Table::LoadFile(const std::wstring& path, std::string* error) {
    std::ifstream f(path, std::ios::binary);
    if (!f) {
        *error = "cannot read bash_tags.csv";
        return false;
    }
    std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    return Parse(text, error);
}

bool Table::LoadData(std::string* error) {
    std::string text;
    if (!ReadDataFile(L"bash_tags.csv", &text)) {
        *error = "bash_tags.csv not found (SKQE_DATA, next to the exe)";
        return false;
    }
    return Parse(text, error);
}

bool Table::Covers(const std::string& type, const std::string& changed) const {
    auto it = cover_.find(type);
    if (it == cover_.end() || changed.size() < 4) return false;
    const std::string sig = changed.substr(0, 4);
    const std::string cp = changed.size() > 5 && changed[4] == '.' ? changed.substr(5) : std::string();
    for (const auto& e : it->second) {
        if (e.first != sig) continue;
        if (e.second.empty() || cp.empty() || cp == e.second) return true;
        if (cp.compare(0, e.second.size() + 1, e.second + ".") == 0) return true;
        if (e.second.compare(0, cp.size() + 1, cp + ".") == 0) return true;
    }
    return false;
}

const std::vector<size_t>* Table::RulesFor(const std::string& type) const {
    auto it = byType_.find(type);
    return it == byType_.end() ? nullptr : &it->second;
}

void Evaluate(const Table& table, const std::string& type, const SigMap& over, const SigMap& base,
              const std::function<void(const Evidence&)>& emit, size_t perRuleCap) {
    const auto* idx = table.RulesFor(type);
    if (!idx) return;
    for (size_t ri : *idx) {
        const Rule& r = table.rules()[ri];
        Evidence ev;
        ev.tag = r.tag;
        ev.field = r.field;
        switch (r.mode) {
            case Mode::Default: {
                auto o = Pick(over, r.field), b = Pick(base, r.field);
                if (table.unorderedLists() && SetLike(r.field)) {
                    SortValues(&o);
                    SortValues(&b);
                }
                if (SameValues(o, b)) break;
                ev.what = b.empty() ? "added" : o.empty() ? "removed" : "changed";
                ev.oldValue = DumpAll(b), ev.newValue = DumpAll(o);
                emit(ev);
                break;
            }
            case Mode::Equivalent: {
                const auto alts = recdiff::Split(r.field, '|');
                auto o = PickAlt(over, alts), b = PickAlt(base, alts);
                if (SameValues(o, b)) break;
                ev.what = b.empty() ? "added" : o.empty() ? "removed" : "changed";
                ev.oldValue = DumpAll(b), ev.newValue = DumpAll(o);
                emit(ev);
                break;
            }
            case Mode::FlagBits: {
                const uint64_t mask = 1ull << (r.bit - 1);
                const uint64_t o = FlagsOf(Pick(over, r.field)), b = FlagsOf(Pick(base, r.field));
                if ((o & mask) == (b & mask)) break;
                ev.what = "bit " + std::to_string(r.bit) + " changed";
                ev.oldValue = (b & mask) ? "set" : "clear", ev.newValue = (o & mask) ? "set" : "clear";
                emit(ev);
                break;
            }
            case Mode::FlagCount: {
                const auto pop = [](uint64_t v) { int n = 0; for (; v; v &= v - 1) ++n; return n; };
                const int o = pop(FlagsOf(Pick(over, r.field))), b = pop(FlagsOf(Pick(base, r.field)));
                if (o == b) break;
                ev.what = "flag count changed";
                ev.oldValue = std::to_string(b), ev.newValue = std::to_string(o);
                emit(ev);
                break;
            }
            case Mode::ListAdd:
            case Mode::ListDelev: {
                const auto co = Count(Entries(Pick(over, r.field))), cb = Count(Entries(Pick(base, r.field)));
                size_t n = 0;
                const bool add = r.mode == Mode::ListAdd;
                const auto& from = add ? co : cb;
                const auto& against = add ? cb : co;
                for (const auto& e : from) {
                    auto it = against.find(e.first);
                    const int other = it == against.end() ? 0 : it->second;
                    if (e.second <= other) continue;
                    ev.what = add ? "added" : "removed";
                    ev.oldValue = add ? "(absent)" : e.first + " x" + std::to_string(e.second);
                    ev.newValue = add ? e.first + " x" + std::to_string(e.second) : (other ? "x" + std::to_string(other) : "(absent)");
                    if (add && other) ev.oldValue = "x" + std::to_string(other);
                    emit(ev);
                    if (++n >= perRuleCap) break;
                }
                break;
            }
            case Mode::ListRelev: {
                const auto members = recdiff::Split(r.field, ',');
                const auto to = Tuples(over, members), tb = Tuples(base, members);
                size_t n = 0;
                for (const auto& e : to) {
                    auto it = tb.find(e.first);
                    if (it == tb.end() || it->second == e.second) continue;
                    // Instances only one side has: an entry that gained or lost an instance is add / delev's; one whose
                    // tuple changed has instances on both sides.
                    std::vector<std::string> onlyOver, onlyBase;
                    std::set_difference(e.second.begin(), e.second.end(), it->second.begin(), it->second.end(), std::back_inserter(onlyOver));
                    std::set_difference(it->second.begin(), it->second.end(), e.second.begin(), e.second.end(), std::back_inserter(onlyBase));
                    if (onlyOver.empty() || onlyBase.empty()) continue;
                    ev.what = "re-leveled";
                    std::string a, b;
                    for (const auto& t : onlyBase) a += (a.empty() ? "" : " ") + t;
                    for (const auto& t : onlyOver) b += (b.empty() ? "" : " ") + t;
                    ev.oldValue = Short(a), ev.newValue = Short(b);
                    emit(ev);
                    if (++n >= perRuleCap) break;
                }
                break;
            }
        }
    }
}

}  // namespace skqe::bashtags
