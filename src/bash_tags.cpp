#include "bash_tags.h"

#include "data_files.h"

#include <algorithm>
#include <cctype>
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
    static const std::set<std::string> k = {"KWDA", "SNAM", "SPLO", "PKID", "XCLR", "INAM", "PRKR", "SPOR", "OCOR", "GWOR", "ECOR", "MODS", "MO2S", "MO3S", "MO4S", "MO5S"};
    static const std::set<std::string> members = {"DATA.skill_boosts"};  // a list of (skill, boost) pairs: any order
    if (members.count(field)) return true;
    for (const auto& a : recdiff::Split(field, '|'))
        for (const auto& b : recdiff::Split(a, ','))
            for (const auto& c : recdiff::Split(b, '+'))
                if (c.size() < 4 || !k.count(c.substr(0, 4))) return false;
    return true;
}

// Canonical form of the picked values of a rule's field for comparing: set-like lists sorted; in a model group ("MODL+MODS") the alternate
// texture list sorted (Wrye Bash keeps it sorted).
void Canon(const Table& table, const std::string& field, std::vector<Value>* v) {
    if (!table.unorderedLists()) return;
    if (field.find('+') != std::string::npos) {
        for (auto& x : *v) {
            if (x.kind() != Value::Kind::List || x.Items().size() != 2 || !x.Items()[0].IsString()) continue;
            const std::string& sig = x.Items()[0].AsString();
            if ((sig == "MODS" || sig == "MO2S" || sig == "MO3S" || sig == "MO4S" || sig == "MO5S") && x.Items()[1].kind() == Value::Kind::List)
                std::stable_sort(x.Items()[1].Items().begin(), x.Items()[1].Items().end(), [](const Value& a, const Value& b) { return Dump(a) < Dump(b); });
        }
        return;
    }
    if (SetLike(field)) SortValues(v);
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
        if (c.size() != 5 && c.size() != 6) {
            *error = "bash_tags.csv line " + std::to_string(lineNo) + ": 5 or 6 columns expected";
            return false;
        }
        Rule r;
        r.tag = c[0], r.record = c[1], r.field = c[2];
        if (!c[3].empty()) r.bit = std::atoi(c[3].c_str());
        if (c.size() == 6) r.fid = c[5] == "1";
        const std::string& m = c[4];
        if (m == "default") r.mode = Mode::Default;
        else if (m == "flag_bits") r.mode = Mode::FlagBits;
        else if (m == "list_add") r.mode = Mode::ListAdd;
        else if (m == "list_delev") r.mode = Mode::ListDelev;
        else if (m == "list_relev") r.mode = Mode::ListRelev;
        else if (m == "equivalent") r.mode = Mode::Equivalent;
        else if (m == "flag_count") r.mode = Mode::FlagCount;
        else if (m == "winner") r.mode = Mode::Winner;
        else if (m == "entry_add") r.mode = Mode::EntryAdd;
        else if (m == "entry_remove") r.mode = Mode::EntryRemove;
        else if (m == "entry_change") r.mode = Mode::EntryChange;
        else if (m == "delev") r.mode = Mode::Delev;
        else if (m == "possible_add") r.mode = Mode::PossibleAdd;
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
    fidMarked_ = false;
    for (const auto& r : rules_) fidMarked_ = fidMarked_ || r.fid;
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
                    // a list element ("DNAM.skill_values[3]") covers the list's path: a changed field names the list, not its position
                    while (!path.empty() && path.back() == ']') {
                        const size_t b = path.rfind('[');
                        if (b == std::string::npos) break;
                        path.resize(b);
                    }
                    cover_[r.record].push_back({c.substr(0, 4), path});
                }
    tags_.assign(tags.begin(), tags.end());
}

Table Table::Subset(const std::set<std::string>& tags) const {
    Table t;
    t.compat_ = compat_;
    t.unordered_ = unordered_;
    t.winnerOnly_ = winnerOnly_;
    for (const auto& r : rules_)
        if (tags.count(r.tag)) t.rules_.push_back(r);
    t.Index();
    t.fidMarked_ = fidMarked_;
    return t;
}

std::vector<Value> SlotValues(const Table& table, const Rule& r, const SigMap& m) {
    switch (r.mode) {
        case Mode::FlagBits: return {Value::Int((FlagsOf(Pick(m, r.field)) >> (r.bit - 1)) & 1)};
        case Mode::Equivalent: return PickAlt(m, recdiff::Split(r.field, '|'));
        default: {
            auto v = Pick(m, r.field);
            Canon(table, r.field, &v);
            return v;
        }
    }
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

bool Table::LoadAnalyzerData(std::string* error) {
    std::string text;
    if (!ReadDataFile(L"bash_tags_analyzer.csv", &text)) {
        *error = "bash_tags_analyzer.csv not found (SKQE_DATA, next to the exe)";
        return false;
    }
    if (!Parse(text, error)) return false;
    compat_ = true;
    return true;
}

bool Table::LoadData(std::string* error) {
    std::string text;
    if (!ReadDataFile(L"bash_tags.csv", &text)) {
        *error = "bash_tags.csv not found (SKQE_DATA, next to the exe)";
        return false;
    }
    return Parse(text, error);
}

bool Table::AppendData(const std::wstring& name, std::string* error) {
    std::string text;
    if (!ReadDataFile(name, &text)) {
        *error = "data file not found (SKQE_DATA, next to the exe)";
        return false;
    }
    Table extra;
    if (!extra.Parse(text, error)) return false;
    for (const auto& r : extra.rules_) rules_.push_back(r);
    Index();
    return true;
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

namespace {

bool FormIdText(const std::string& s, std::string* owner) {
    const size_t c = s.rfind(':');
    if (c == std::string::npos || c == 0 || s.size() != c + 7) return false;
    for (size_t i = c + 1; i < s.size(); ++i)
        if (!std::isxdigit(static_cast<unsigned char>(s[i]))) return false;
    *owner = s.substr(0, c);
    return true;
}

// FormIDs anywhere in a value whose owner is not in `active`.
bool PointsOutside(const Value& v, const std::set<std::string>& active) {
    std::string owner;
    switch (v.kind()) {
        case Value::Kind::String: return FormIdText(v.AsString(), &owner) && !active.count(owner);
        case Value::Kind::List:
            for (const auto& i : v.Items())
                if (PointsOutside(i, active)) return true;
            return false;
        case Value::Kind::Map:
            for (const auto& m : v.Members())
                if (PointsOutside(m.second, active)) return true;
            return false;
        default: return false;
    }
}

// The entries of a list field: each occurrence is an entry; an occurrence that is a list of FormIDs (an array subrecord) is its items.
}  // namespace

std::vector<Value> ListEntries(const SigMap& m, const std::string& field) {
    std::vector<Value> out;
    for (auto& v : Pick(m, field)) {
        bool ids = v.kind() == Value::Kind::List && !v.Items().empty();
        std::string o;
        if (ids)
            for (const auto& i : v.Items()) ids = ids && i.IsString() && FormIdText(i.AsString(), &o);
        if (ids) {
            for (const auto& i : v.Items()) out.push_back(i);
        } else {
            out.push_back(v);
        }
    }
    return out;
}

std::string EntryKey(const Value& e) {
    if (e.kind() == Value::Kind::Map && !e.Members().empty()) return Dump(e.Members()[0].second);
    if (e.kind() == Value::Kind::List && !e.Items().empty()) return Dump(e.Items()[0]);
    return Dump(e);
}

// The merge engine's comparison of a source list with a master list: equal entries are matched first, leftover entries with one key
// are changes, the rest are added (source) or removed (master).
EntryDelta CompareEntries(const std::vector<Value>& src, const std::vector<Value>& master) {
    EntryDelta d;
    std::vector<bool> usedM(master.size(), false), usedS(src.size(), false);
    for (size_t i = 0; i < src.size(); ++i)
        for (size_t j = 0; j < master.size(); ++j)
            if (!usedM[j] && recdiff::SameValue(src[i], master[j])) {
                usedM[j] = usedS[i] = true;
                break;
            }
    for (size_t i = 0; i < src.size(); ++i) {
        if (usedS[i]) continue;
        const std::string k = EntryKey(src[i]);
        for (size_t j = 0; j < master.size(); ++j)
            if (!usedM[j] && EntryKey(master[j]) == k) {
                d.changed.push_back({master[j], src[i]});
                usedM[j] = usedS[i] = true;
                break;
            }
    }
    for (size_t i = 0; i < src.size(); ++i)
        if (!usedS[i]) d.added.push_back(src[i]);
    for (size_t j = 0; j < master.size(); ++j)
        if (!usedM[j]) d.removed.push_back(master[j]);
    return d;
}

namespace {

// One rule against one master copy; true when it fires (evidence emitted).
bool EvalRule(const Table& table, const Rule& r, const SigMap& over, const SigMap& base, const std::function<void(const Evidence&)>& emit,
              size_t perRuleCap) {
    Evidence ev;
    ev.tag = r.tag;
    ev.field = r.field;
    ev.rule = &r;
    switch (r.mode) {
        case Mode::Default:
        case Mode::Winner: {
            auto o = Pick(over, r.field), b = Pick(base, r.field);
            Canon(table, r.field, &o);
            Canon(table, r.field, &b);
            if (SameValues(o, b)) return false;
            ev.what = b.empty() ? "added" : o.empty() ? "removed" : "changed";
            ev.oldValue = DumpAll(b), ev.newValue = DumpAll(o);
            if (r.field == recdiff::kHeaderFlags32 && o.size() == 1 && b.size() == 1) {
                // The compression bit is storage state: a record flags difference in that bit alone is no tag, only a note.
                const uint64_t x = FlagsOf(o) ^ FlagsOf(b);
                if (x != 0 && (x & ~0x00040000ull) == 0) ev.possible = true, ev.what = "compression bit only";
            }
            emit(ev);
            return true;
        }
        case Mode::Equivalent: {
            const auto alts = recdiff::Split(r.field, '|');
            auto o = PickAlt(over, alts), b = PickAlt(base, alts);
            if (SameValues(o, b)) return false;
            ev.what = b.empty() ? "added" : o.empty() ? "removed" : "changed";
            ev.oldValue = DumpAll(b), ev.newValue = DumpAll(o);
            emit(ev);
            return true;
        }
        case Mode::FlagBits: {
            const uint64_t mask = 1ull << (r.bit - 1);
            const uint64_t o = FlagsOf(Pick(over, r.field)), b = FlagsOf(Pick(base, r.field));
            if ((o & mask) == (b & mask)) return false;
            ev.what = "bit " + std::to_string(r.bit) + " changed";
            ev.oldValue = (b & mask) ? "set" : "clear", ev.newValue = (o & mask) ? "set" : "clear";
            emit(ev);
            return true;
        }
        case Mode::FlagCount: {
            const auto pop = [](uint64_t v) { int n = 0; for (; v; v &= v - 1) ++n; return n; };
            const int o = pop(FlagsOf(Pick(over, r.field))), b = pop(FlagsOf(Pick(base, r.field)));
            if (o == b) return false;
            ev.what = "flag count changed";
            ev.oldValue = std::to_string(b), ev.newValue = std::to_string(o);
            emit(ev);
            return true;
        }
        case Mode::PossibleAdd:
        case Mode::EntryAdd:
        case Mode::EntryRemove:
        case Mode::EntryChange: {
            const EntryDelta d = CompareEntries(ListEntries(over, r.field), ListEntries(base, r.field));
            size_t n = 0;
            if (r.mode == Mode::EntryChange) {
                for (const auto& c : d.changed) {
                    ev.what = "changed";
                    ev.oldValue = Short(Dump(c.first)), ev.newValue = Short(Dump(c.second));
                    emit(ev);
                    if (++n >= perRuleCap) break;
                }
            } else {
                const bool add = r.mode == Mode::EntryAdd || r.mode == Mode::PossibleAdd;
                ev.possible = r.mode == Mode::PossibleAdd;
                for (const auto& e : add ? d.added : d.removed) {
                    ev.what = add ? "added" : "removed";
                    ev.oldValue = add ? "(absent)" : Short(Dump(e)), ev.newValue = add ? Short(Dump(e)) : "(absent)";
                    emit(ev);
                    if (++n >= perRuleCap) break;
                }
            }
            return n > 0;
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
            return n > 0;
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
            return n > 0;
        }
        case Mode::Delev: break;  // needs every copy: Evaluate
    }
    return false;
}

// The Wrye Bash importer a tag belongs to: one FormID into a plugin that is not loaded skips the record for every tag of its importer.
std::string ImporterOf(const std::string& tag) {
    static const std::set<std::string> actors = {"Actors.ACBS", "Actors.AIData", "Actors.RecordFlags", "Actors.Stats", "Actors.CombatStyle",
                                                 "Actors.DeathItem", "Actors.Voice", "NPC.AIPackageOverrides", "NPC.AttackRace", "NPC.Class",
                                                 "NPC.CrimeFaction", "NPC.DefaultOutfit", "NPC.Race"};
    static const std::set<std::string> races = {"R.Body-Size-F", "R.Body-Size-M", "R.Description", "R.Skills", "R.Stats", "R.Voice-F", "R.Voice-M"};
    if (actors.count(tag)) return "actors";
    if (races.count(tag)) return "races";
    if (tag.rfind("C.", 0) == 0) return "cells";
    return tag;
}

}  // namespace

void Evaluate(const Table& table, const std::string& type, const SigMap& over, const SigMap& base,
              const std::function<void(const Evidence&)>& emit, size_t perRuleCap) {
    EvalContext ctx;
    ctx.bases = {&base};
    ctx.winner = &base;
    Evaluate(table, type, over, ctx, emit, perRuleCap);
}

void Evaluate(const Table& table, const std::string& type, const SigMap& over, const EvalContext& ctx,
              const std::function<void(const Evidence&)>& emit, size_t perRuleCap) {
    const auto* idx = table.RulesFor(type);
    if (!idx || ctx.bases.empty() || !ctx.winner) return;
    // A FormID the record points at, in a plugin that is not loaded, skips the record for the whole tag.
    std::set<std::string> skip;
    if (ctx.active && !ctx.active->empty() && table.anyMaster()) {
        const bool marked = table.fidMarked();
        for (size_t ri : *idx) {
            const Rule& r = table.rules()[ri];
            if (marked ? !r.fid : (r.tag == "Keywords" || r.tag == "Destructible")) continue;
            if (r.mode != Mode::Default && r.mode != Mode::Equivalent && r.mode != Mode::FlagBits) continue;
            for (const auto& v : Pick(over, recdiff::Split(r.field, '|')[0]))
                if (PointsOutside(v, *ctx.active)) skip.insert(ImporterOf(r.tag));
        }
    }
    for (size_t ri : *idx) {
        const Rule& r = table.rules()[ri];
        if (skip.count(ImporterOf(r.tag))) continue;
        if (r.tag == "C.Water" && r.field == "XCLW" && table.anyMaster()) {
            if (FlagsOf(Pick(over, "DATA.flags")) & 1) continue;  // an interior cell: the water height is not carried
        }
        if (r.mode == Mode::Delev) {
            // An entry some master has that the plugin's list lacks.
            std::set<std::string> have;
            for (const auto& e : ListEntries(over, r.field)) have.insert(EntryKey(e));
            Evidence ev;
            ev.tag = r.tag;
            ev.field = r.field;
            ev.rule = &r;
            size_t n = 0;
            std::set<std::string> done;
            for (const SigMap* b : ctx.bases) {
                for (const auto& e : ListEntries(*b, r.field)) {
                    if (n >= perRuleCap) break;
                    const std::string k = EntryKey(e);
                    if (have.count(k) || !done.insert(k).second) continue;
                    ev.what = "removed";
                    ev.oldValue = Short(Dump(e)), ev.newValue = "(absent)";
                    emit(ev);
                    ++n;
                }
                if (n >= perRuleCap) break;
            }
            continue;
        }
        if (r.mode == Mode::Winner || !table.anyMaster() || r.mode == Mode::ListAdd || r.mode == Mode::ListDelev) {
            EvalRule(table, r, over, *ctx.winner, emit, perRuleCap);
        } else if (r.mode == Mode::EntryAdd || r.mode == Mode::EntryRemove || r.mode == Mode::EntryChange || r.mode == Mode::PossibleAdd) {
            EvalRule(table, r, over, *ctx.bases.back(), emit, perRuleCap);  // the last master in master order
        } else if (table.winnerOnly()) {
            EvalRule(table, r, over, *ctx.winner, emit, perRuleCap);
        } else {
            for (const SigMap* b : ctx.bases)  // differs from any master's own copy
                if (EvalRule(table, r, over, *b, emit, perRuleCap)) break;
        }
    }
}

}  // namespace skqe::bashtags
