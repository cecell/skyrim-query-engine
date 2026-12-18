#include "edit/field_model.h"

#include <climits>
#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>

#include <sqlite3.h>

#include "data_files.h"

namespace skqe::edit {
namespace {

std::string Lower(std::string s) {
    for (char& c : s) c = static_cast<char>(c >= 'A' && c <= 'Z' ? c + 32 : c);
    return s;
}

std::string JsonOf(const Value& v) {
    std::string s;
    WriteJson(v, &s);
    return s;
}

std::string LeafName(const std::string& path) {
    size_t cut = path.find_last_of(".]");
    return cut == std::string::npos ? path : path.substr(cut + 1);
}

bool Digits(const std::string& t) {
    return !t.empty() && std::all_of(t.begin(), t.end(), [](char c) { return c >= '0' && c <= '9'; });
}

}  // namespace

bool NumberTextOf(const std::string& s, int64_t* out, bool* overflow) {
    if (overflow) *overflow = false;
    size_t i = 0;
    while (i < s.size() && (s[i] == ' ' || s[i] == '	')) ++i;
    size_t j = i;
    if (j < s.size() && (s[j] == '+' || s[j] == '-')) ++j;
    const bool hex = j + 1 < s.size() && s[j] == '0' && (s[j + 1] == 'x' || s[j + 1] == 'X');
    if (i == s.size()) return false;
    char* end = nullptr;
    errno = 0;
    const long long v = std::strtoll(s.c_str() + i, &end, hex ? 16 : 10);
    if (end == s.c_str() + i || *end) return false;
    if (errno == ERANGE) {
        if (overflow) *overflow = true;
        return false;
    }
    *out = v;
    return true;
}

namespace {

// An integer from a JSON number (a float only when whole) or text (decimal, or 0x.. hex: NumberTextOf).
// Bool is not a number here. *overflow: text past 64 bits.
bool IntegerOf(const Value& v, int64_t* out, bool* overflow = nullptr) {
    if (overflow) *overflow = false;
    if (v.kind() == Value::Kind::Int) {
        *out = v.AsInt();
        return true;
    }
    if (v.kind() == Value::Kind::Float) {
        const double d = v.AsFloat();
        if (!std::isfinite(d) || d != std::trunc(d)) return false;
        if (std::fabs(d) >= 9.2e18) {
            if (overflow) *overflow = true;
            return false;
        }
        *out = static_cast<int64_t>(d);
        return true;
    }
    if (!v.IsString() || v.AsString().empty()) return false;
    return NumberTextOf(v.AsString(), out, overflow);
}

bool DoubleOf(const Value& v, double* out) {
    if (v.kind() == Value::Kind::Int) {
        *out = static_cast<double>(v.AsInt());
        return true;
    }
    if (v.kind() == Value::Kind::Float) {
        *out = v.AsFloat();
        return true;
    }
    if (!v.IsString() || v.AsString().empty()) return false;
    char* end = nullptr;
    const double d = std::strtod(v.AsString().c_str(), &end);
    if (*end) return false;
    *out = d;
    return true;
}

std::string RangeText(const LeafSpec& s) {
    std::string what = s.type;
    if (s.bitWidth) {
        what += " (bit" + std::string(s.bitWidth > 1 ? "s " : " ") + std::to_string(s.bitLo) +
                (s.bitWidth > 1 ? "-" + std::to_string(s.bitLo + s.bitWidth - 1) : std::string()) + ")";
    }
    return what + " takes " + NumberText(s.lo, s.integral) + " to " + NumberText(s.hi, s.integral);
}

bool OutOfRange(const LeafSpec& s, const std::string& shown, std::string* err) {
    *err = shown + " is out of range: " + RangeText(s);
    return false;
}

// An integer for the spec's range: refused past it. Unsigned fields of 4 bytes or less are read as unsigned.
bool InRange(const LeafSpec& s, int64_t v, const std::string& shown, std::string* err) {
    if (!s.hasRange) return true;
    if (static_cast<double>(v) < s.lo || static_cast<double>(v) > s.hi) return OutOfRange(s, shown, err);
    return true;
}

// The values a label stands for (exact, or in any case when exact finds none), in option order, distinct.
std::vector<int64_t> ValuesOf(const LeafSpec& s, const std::string& name, bool anyCase) {
    std::vector<int64_t> vals;
    for (const auto& o : s.options) {
        if (anyCase ? Lower(o.label) != Lower(name) : o.label != name) continue;
        if (std::find(vals.begin(), vals.end(), o.value) == vals.end()) vals.push_back(o.value);
    }
    return vals;
}

std::string ValueListText(const std::vector<int64_t>& vals) {
    std::string t;
    for (size_t i = 0; i < vals.size(); ++i) t += (i == 0 ? "" : i + 1 == vals.size() ? " and " : ", ") + std::to_string(vals[i]);
    return t;
}

std::string OptionList(const std::vector<LeafOption>& opts, int bits = 64) {
    std::string list;
    for (const auto& o : opts)
        if (o.value < bits) list += (list.empty() ? "" : ", ") + o.label + " (" + std::to_string(o.value) + ")";
    return list;
}

// The flag forms, on the raw bits of the value (the member's own bits for a packed member).
bool FlagInput(const LeafSpec& s, const Value& in, uint64_t raw, Value* out, std::string* err) {
    const int bits = s.Bits();
    const uint64_t width = bits >= 64 ? ~uint64_t{0} : (uint64_t{1} << bits) - 1;
    const bool named = s.kind == "flags" && !s.options.empty();
    auto maskOf = [&](const Value& item, uint64_t* mask) {
        if (item.kind() == Value::Kind::Int || (item.IsString() && Digits(item.AsString()))) {
            int64_t n = bits;
            if (item.kind() == Value::Kind::Int) n = item.AsInt();
            else if (item.AsString().size() <= 18) n = std::strtoll(item.AsString().c_str(), nullptr, 10);
            if (n < 0 || n >= bits) {
                *err = "bit " + JsonOf(item) + " is not in a " + std::to_string(bits) + "-bit value (0 to " + std::to_string(bits - 1) + ")";
                return false;
            }
            *mask = uint64_t{1} << n;
            return true;
        }
        if (!item.IsString()) {
            *err = "a flag is a name, a bit number or a \"0x..\" mask, not " + JsonOf(item);
            return false;
        }
        const std::string& t = item.AsString();
        if (t.size() > 2 && t[0] == '0' && (t[1] == 'x' || t[1] == 'X')) {
            bool hex = t.size() <= 18 && std::all_of(t.begin() + 2, t.end(), [](char c) { return std::isxdigit(static_cast<unsigned char>(c)) != 0; });
            uint64_t m = hex ? std::strtoull(t.c_str() + 2, nullptr, 16) : ~uint64_t{0};
            if (!hex || (m & ~width)) {
                *err = "the mask " + t + " is not hex digits that fit a " + std::to_string(bits) + "-bit value";
                return false;
            }
            *mask = m;
            return true;
        }
        if (!named) {
            *err = s.kind == "flags" ? "no flag names here (" + s.from + " names no bits): give bit numbers or \"0x..\" masks, not \"" + t + "\""
                                     : "no flag names here (the dictionary links no flag list to it): give bit numbers or \"0x..\" masks, not \"" + t + "\"";
            return false;
        }
        uint64_t m = 0;
        for (const auto& o : s.options)
            if (o.value < bits && o.label == t) m |= uint64_t{1} << o.value;
        if (!m) {
            for (const auto& o : s.options)
                if (o.value < bits && Lower(o.label) == Lower(t)) m |= uint64_t{1} << o.value;
        }
        if (!m) {
            *err = "no flag named \"" + t + "\" in " + s.from + "; names: " + OptionList(s.options, bits);
            return false;
        }
        if (m & (m - 1)) {
            std::string list;
            for (int b = 0; b < bits; ++b)
                if ((m >> b) & 1) list += (list.empty() ? "" : ", ") + std::to_string(b);
            *err = "\"" + t + "\" names several bits in " + s.from + " (" + list + "): give bit numbers";
            return false;
        }
        *mask = m;
        return true;
    };
    if (in.kind() == Value::Kind::Map) {
        for (const auto& m : in.Members()) {
            if (m.first != "add" && m.first != "remove") {
                *err = "flags take {\"add\":[..],\"remove\":[..]}, not \"" + m.first + "\"";
                return false;
            }
        }
        for (const char* key : {"add", "remove"}) {
            const Value* list = in.Find(key);
            if (!list) continue;
            if (list->kind() != Value::Kind::List) {
                *err = std::string(key) + " takes a list";
                return false;
            }
            for (const Value& item : list->Items()) {
                uint64_t mask = 0;
                if (!maskOf(item, &mask)) return false;
                raw = std::strcmp(key, "add") == 0 ? raw | mask : raw & ~mask;
            }
        }
    } else {
        // A list: the named bits become exactly these; unnamed bits stay unless listed.
        if (!named) {
            *err = "a list replaces named flags, and " + (s.kind == "flags" ? s.from + " names no bits" : std::string("this value has no flag names")) +
                   ": give {\"add\":[..],\"remove\":[..]} or a number";
            return false;
        }
        // A name several bits share does not name a bit: those bits stay unless listed by number.
        for (const auto& o : s.options)
            if (o.value < bits && !SharedLabel(s, o.label)) raw &= ~(uint64_t{1} << o.value);
        for (const Value& item : in.Items()) {
            uint64_t mask = 0;
            if (!maskOf(item, &mask)) return false;
            raw |= mask;
        }
    }
    int64_t v = static_cast<int64_t>(raw & width);
    if (s.isSigned && bits < 64 && ((raw >> (bits - 1)) & 1)) v -= int64_t{1} << bits;
    *out = Value::Int(v);
    return true;
}

}  // namespace

// ---- the dictionary -----------------------------------------------------------------------------------------------

namespace {
// A value known by its position ("[3]" of REFR XLOC): it has no leaf name. A link names it by subrecord and
// position ("XLOC[3]"), and the naming rule for a subrecord that is one value is not for it.
bool Positional(const std::string& path) { return !path.empty() && path.back() == ']'; }
}  // namespace

std::string Dictionary::FlagKindOf(const std::string& rt, const std::string& fs, const std::string& path, bool* isEnum) const {
    *isEnum = false;
    if (Positional(path)) {
        // Only a flag link: an enumeration on a position (XLOC[0], the lock level) is names to show
        // (ut_value_links), the value stays a number.
        for (const std::string& key : {rt + "|" + fs + "|" + fs + path, "*|" + fs + "|" + fs + path}) {
            auto it = linkKinds.find(key);
            if (it != linkKinds.end() && !it->second.second.empty()) return it->second.second;
        }
        return std::string();
    }
    const std::string leaf = LeafName(path);
    for (const std::string& key : {rt + "|" + fs + "|" + leaf, "*|" + fs + "|" + leaf}) {
        auto it = linkKinds.find(key);
        if (it == linkKinds.end()) continue;
        if (!it->second.second.empty()) return it->second.second;
        if (!it->second.first.empty()) {
            *isEnum = true;
            return it->second.first;
        }
    }
    const std::string rf = Lower(rt) + "_" + Lower(fs);
    if (leaf.empty()) return flagKinds.count(rf) ? rf : std::string();
    if (flagKinds.count(rf + "_" + leaf)) return rf + "_" + leaf;
    if (enumKinds.count(rf + "_" + leaf)) {
        *isEnum = true;
        return rf + "_" + leaf;
    }
    return {};
}

bool Dictionary::Coded(const std::string& rt, const std::string& fs, const std::string& path) const {
    if (Positional(path)) return links.count(rt + "|" + fs + "|" + fs + path) || links.count("*|" + fs + "|" + fs + path);
    const std::string leaf = LeafName(path);
    if (links.count(rt + "|" + fs + "|" + leaf) || links.count("*|" + fs + "|" + leaf)) return true;
    const std::string rf = Lower(rt) + "_" + Lower(fs);
    if (leaf.empty()) return flagKinds.count(rf) > 0;
    return flagKinds.count(rf + "_" + leaf) > 0 || enumKinds.count(rf + "_" + leaf) > 0;
}

namespace {
Dictionary LoadDictionary() {
    Dictionary d;
    std::string sql;
    if (!ReadDataFile(L"ut_reference.sql", &sql)) return d;
    sqlite3* db = nullptr;
    if (sqlite3_open(":memory:", &db) != SQLITE_OK) return d;
    if (sqlite3_exec(db, sql.c_str(), nullptr, nullptr, nullptr) == SQLITE_OK) {
        auto each = [&](const char* q, auto&& row) {
            sqlite3_stmt* st = nullptr;
            if (sqlite3_prepare_v2(db, q, -1, &st, nullptr) != SQLITE_OK) return;
            while (sqlite3_step(st) == SQLITE_ROW) row(st);
            sqlite3_finalize(st);
        };
        auto text = [](sqlite3_stmt* st, int i) {
            const unsigned char* t = sqlite3_column_text(st, i);
            return t ? std::string(reinterpret_cast<const char*>(t)) : std::string();
        };
        each("SELECT record_type, subrecord, leaf FROM ut_field_links WHERE enum_kind IS NOT NULL OR flag_kind IS NOT NULL",
             [&](sqlite3_stmt* st) { d.links.insert(text(st, 0) + "|" + text(st, 1) + "|" + text(st, 2)); });
        each("SELECT kind_name FROM ut_flag_kinds", [&](sqlite3_stmt* st) { d.flagKinds.insert(text(st, 0)); });
        each("SELECT kind_name FROM ut_enum_kinds", [&](sqlite3_stmt* st) { d.enumKinds.insert(text(st, 0)); });
        each("SELECT record_type, subrecord, leaf, enum_kind, flag_kind FROM ut_field_links", [&](sqlite3_stmt* st) {
            d.linkKinds[text(st, 0) + "|" + text(st, 1) + "|" + text(st, 2)] = {text(st, 3), text(st, 4)};
        });
        each("SELECT record_type, subrecord, field, enum_kind, flag_kind FROM ut_value_links", [&](sqlite3_stmt* st) {
            d.valueLinks[text(st, 0) + "|" + text(st, 1) + "|" + text(st, 2)] = {text(st, 3), text(st, 4)};
        });
        each("SELECT k.kind_name, v.bit, v.label FROM ut_flag_values v JOIN ut_flag_kinds k ON k.id = v.fk_kind ORDER BY v.bit",
             [&](sqlite3_stmt* st) { d.flagBits[text(st, 0)].emplace_back(sqlite3_column_int(st, 1), text(st, 2)); });
        each("SELECT k.kind_name, v.position, v.label FROM ut_enum_values v JOIN ut_enum_kinds k ON k.id = v.fk_kind ORDER BY v.position",
             [&](sqlite3_stmt* st) { d.enumValues[text(st, 0)].emplace_back(sqlite3_column_int64(st, 1), text(st, 2)); });
    }
    sqlite3_close(db);
    return d;
}
}  // namespace

const Dictionary& Dict() {
    static const Dictionary d = LoadDictionary();
    return d;
}

// ---- specs --------------------------------------------------------------------------------------------------------

std::string FieldText(const std::string& sig, const std::string& path) {
    if (path.empty()) return sig;
    return path[0] == '[' ? sig + path : sig + "." + path;
}

std::string NumberText(double v, bool integral) {
    char buf[64];
    if (integral || (v == std::trunc(v) && std::fabs(v) < 1e15)) {
        snprintf(buf, sizeof(buf), "%.0f", v);
        std::string s = buf;
        if (!integral) s += ".0";
        return s;
    }
    // Shortest text that reads back as the same double, or as the same float32 when the value is one.
    const bool isFloat = std::fabs(v) <= std::numeric_limits<float>::max() && static_cast<double>(static_cast<float>(v)) == v;
    for (int prec = 6; prec <= 17; ++prec) {
        snprintf(buf, sizeof(buf), "%.*g", prec, v);
        const double back = std::strtod(buf, nullptr);
        if (back == v || (isFloat && static_cast<float>(back) == static_cast<float>(v))) break;
    }
    return buf;
}

namespace {
// A value's names for describe (LeafSpec::valueNames), from its ut_value_links row.
void AddValueNames(const std::string& rt, const std::string& sig, const std::string& path, LeafSpec* s) {
    std::string anyIndex;  // "door_links[3].door_crc" -> "door_links[n].door_crc"; a bare "[3]" is a position and stays
    for (size_t i = 0; i < path.size(); ++i) {
        const size_t close = path[i] == '[' && i > 0 && path[i - 1] != ']' ? path.find(']', i) : std::string::npos;
        if (close != std::string::npos) {
            anyIndex += "[n]";
            i = close;
        } else {
            anyIndex.push_back(path[i]);
        }
    }
    const Dictionary& d = Dict();
    auto link = d.valueLinks.find(rt + "|" + sig + "|" + path);
    if (link == d.valueLinks.end()) link = d.valueLinks.find(rt + "|" + sig + "|" + anyIndex);
    if (link == d.valueLinks.end()) return;
    const std::string& enumKind = link->second.first;
    const std::string& flagKind = link->second.second;
    if (!enumKind.empty()) {
        auto it = d.enumValues.find(enumKind);
        if (it == d.enumValues.end()) return;
        s->namesFrom = enumKind;
        for (const auto& e : it->second) s->valueNames.push_back({e.first, e.second});
    } else if (!flagKind.empty()) {
        auto it = d.flagBits.find(flagKind);
        if (it == d.flagBits.end()) return;
        s->namesFrom = flagKind;
        for (const auto& b : it->second)
            if (b.first < s->Bits() || s->Bits() <= 0) s->valueNames.push_back({b.first, b.second});
    }
}
}  // namespace

LeafSpec SpecOfPattern(const std::string& rt, const std::string& sig, const std::string& path, const Pattern* leaf) {
    LeafSpec s;
    s.field = FieldText(sig, path);
    if (!leaf) {
        s.kind = "count";
        s.type = "count";
        s.editable = false;
        s.why = "a list's length: it follows the list (add-item / remove-item)";
        return s;
    }
    const LeafFacts f = FactsOfLeaf(*leaf);
    s.type = f.type;
    s.width = f.width;
    s.bitLo = f.bitLo;
    s.bitWidth = f.bitWidth;
    s.isSigned = f.isSigned;
    s.hasRange = f.hasRange;
    s.integral = f.integral;
    s.lo = f.lo;
    s.hi = f.hi;
    s.freeBits = f.freeBits;
    if (rt == "ARMO" && sig == "DNAM" && path == "armor_rating") {
        s.aboveRange = "the highest armor rating the game holds is 655.35, because it reads only the low 2 bytes of DNAM "
                       "as the rating (rating x 100, at most 65535)";
    }
    const std::string& t = f.type;
    const bool integer = t == "uint8" || t == "uint16" || t == "uint32" || t == "int8" || t == "int16" || t == "int32" ||
                         t == "hex_uint8" || t == "packed_uint" || t == "packed_int";
    if (t == "flags") {
        s.kind = "flags";
        s.from = "catalogue";
        for (const auto& b : f.flagNames) s.options.push_back({b.first, b.second});
    } else if (t.rfind("enum_", 0) == 0) {
        s.kind = f.enumNames.empty() ? "int" : "enum";
        if (!f.enumNames.empty()) s.from = "catalogue";
        for (const auto& e : f.enumNames) s.options.push_back({e.first, e.second});
        s.aliases = f.enumAliases;
    } else if (integer) {
        s.kind = "int";
        bool isEnum = false;
        const std::string kind = Dict().FlagKindOf(rt, sig, path, &isEnum);
        if (!kind.empty() && isEnum) {
            auto it = Dict().enumValues.find(kind);
            if (it != Dict().enumValues.end() && !it->second.empty()) {
                s.kind = "enum";
                s.from = kind;
                const int bits = s.Bits();
                for (const auto& e : it->second) {
                    int64_t v = e.first;
                    // A negative value on an unsigned field: the bits it is stored as.
                    if (v < 0 && !s.isSigned && bits < 64) v += int64_t{1} << bits;
                    s.options.push_back({v, e.second});
                }
            }
        } else if (!kind.empty()) {
            s.kind = "flags";
            s.from = kind;
            auto it = Dict().flagBits.find(kind);
            if (it != Dict().flagBits.end())
                for (const auto& b : it->second) s.options.push_back({b.first, b.second});
        }
    } else if (t == "uint64") {
        s.kind = "int";
    } else if (t == "bool" || t == "bool32" || t == "packed_bool") {
        s.kind = "bool";
    } else if (t == "formid") {
        s.kind = "formid";
    } else if (t == "lstring") {
        s.kind = "lstring";
    } else if (t == "zstring" || t == "str8" || t == "str16" || t == "str32" || t == "fourcc") {
        s.kind = "string";
    } else if (t == "bytes") {
        s.kind = "bytes";
    } else if (t == "color_rgb" || t == "color_rgba") {
        s.kind = "color";
    } else if (t == "packed_rest") {
        s.kind = "unnamed_bits";
    } else if (t == "empty_marker") {
        s.kind = "marker";
        s.editable = false;
        s.why = "a marker: it holds no value";
    } else if (t == "value_ref") {
        s.kind = "computed";
        s.editable = false;
        s.why = "computed from other values";
    } else if (t == "structure") {
        s.kind = "structure";
    } else {
        s.kind = "float";
    }
    if (s.kind == "enum" || s.kind == "flags") s.hasRange = s.hasRange && true;
    AddValueNames(rt, sig, path, &s);
    return s;
}

bool ParseLeafInput(const LeafSpec& s, const Value& in, const uint8_t* cur, size_t curSize, Value* out, std::string* err) {
    *out = in;
    if (in.IsString() && in.AsString().rfind("raw:", 0) == 0) return true;  // exact bytes, any kind
    if (in.kind() == Value::Kind::Bool && s.kind != "bool") {
        *err = "true / false is only for a bool value; give a number";
        return false;
    }
    if (s.kind == "enum") {
        if (in.kind() == Value::Kind::Map || in.kind() == Value::Kind::List) {
            *err = "an enumeration (" + s.from + "), not flags: give one value";
            return false;
        }
        int64_t v;
        bool overflow = false;
        if (in.IsString() && !IntegerOf(in, &v, &overflow) && !overflow) {
            const std::string& name = in.AsString();
            // A label the options give to several values names none of them: refused, unless the value holds one
            // of them now (asking for a value's own label changes nothing).
            std::vector<int64_t> vals = ValuesOf(s, name, false);
            if (vals.empty()) vals = ValuesOf(s, name, true);
            if (vals.empty()) {
                for (const auto& a : s.aliases)
                    if (Lower(a.first) == Lower(name) && std::find(vals.begin(), vals.end(), a.second) == vals.end()) vals.push_back(a.second);
            }
            if (vals.size() > 1) {
                // The value now: from its bytes (a packed member: its bits), else the traced value.
                int64_t now = 0;
                bool known = false;
                if (cur && curSize >= 1 && curSize <= 8) {
                    uint64_t raw = 0;
                    for (size_t i = 0; i < curSize; ++i) raw |= static_cast<uint64_t>(cur[i]) << (8 * i);
                    int bits = static_cast<int>(curSize) * 8;
                    if (s.bitWidth) {
                        raw = (raw >> s.bitLo) & ((uint64_t{1} << s.bitWidth) - 1);
                        bits = s.bitWidth;
                    }
                    now = static_cast<int64_t>(raw);
                    if (s.isSigned && bits < 64 && ((raw >> (bits - 1)) & 1)) now -= int64_t{1} << bits;
                    known = true;
                } else if (s.hasValue && s.value.kind() == Value::Kind::Int) {
                    known = s.value.ToInt(&now);
                }
                if (known && std::find(vals.begin(), vals.end(), now) != vals.end()) {
                    *out = Value::Int(now);
                    return true;
                }
                *err = "\"" + name + "\" is " + ValueListText(vals) + " in " + s.from + ": give the number";
                return false;
            }
            if (vals.size() == 1) {
                *out = Value::Int(vals[0]);
                return true;
            }
            *err = "no option \"" + name + "\" in " + s.from + "; options: " + OptionList(s.options) + " (or give a number)";
            return false;
        }
        if (overflow) return OutOfRange(s, in.IsString() ? in.AsString() : JsonOf(in), err);
        if (!IntegerOf(in, &v)) {
            *err = "an option's label or its number, not " + JsonOf(in);
            return false;
        }
        if (!InRange(s, v, std::to_string(v), err)) return false;
        *out = Value::Int(v);
        return true;
    }
    if (s.kind == "flags" || (s.kind == "int" && in.kind() == Value::Kind::Map)) {
        if (in.kind() == Value::Kind::Map || (s.kind == "flags" && in.kind() == Value::Kind::List)) {
            if (s.Bits() <= 0 || s.Bits() > 32) {
                *err = "flag forms take a value of 32 bits or less";
                return false;
            }
            uint64_t raw = 0;
            const size_t n = std::min<size_t>(curSize, 4);
            for (size_t i = 0; cur && i < n; ++i) raw |= static_cast<uint64_t>(cur[i]) << (8 * i);
            if (s.bitWidth) raw = (raw >> s.bitLo) & ((uint64_t{1} << s.bitWidth) - 1);
            else if (s.width < 8) raw &= (uint64_t{1} << (s.width * 8)) - 1;
            return FlagInput(s, in, raw, out, err);
        }
        if (in.kind() == Value::Kind::List) {
            *err = "flags take a list of names, bit numbers and \"0x..\" masks, {\"add\":[..],\"remove\":[..]}, or a number";
            return false;
        }
        int64_t v;
        bool overflow = false;
        if (!IntegerOf(in, &v, &overflow)) {
            if (overflow) return OutOfRange(s, in.IsString() ? in.AsString() : JsonOf(in), err);
            *err = "flags take a list of names, bit numbers and \"0x..\" masks, {\"add\":[..],\"remove\":[..]}, or a number";
            return false;
        }
        if (!InRange(s, v, std::to_string(v), err)) return false;
        *out = Value::Int(v);
        return true;
    }
    if (s.kind == "int") {
        if (s.type == "uint64") {
            // The encoder reads text (20 digits do not fit an int64): give it decimal, as every number is read.
            if (in.IsString()) {
                const std::string& t = in.AsString();
                const bool hex = t.size() > 2 && t[0] == '0' && (t[1] == 'x' || t[1] == 'X');
                char* end = nullptr;
                errno = 0;
                const unsigned long long u = std::strtoull(t.c_str(), &end, hex ? 16 : 10);
                if (!t.empty() && t[0] != '-' && !*end && errno != ERANGE) *out = Value::Str(std::to_string(u));
            }
            return true;
        }
        int64_t v;
        bool overflow = false;
        if (!IntegerOf(in, &v, &overflow)) {
            if (overflow) return OutOfRange(s, in.IsString() ? in.AsString() : JsonOf(in), err);
            return true;  // the encoder says why ("expected an integer")
        }
        if (!InRange(s, v, std::to_string(v), err)) return false;
        *out = Value::Int(v);
        return true;
    }
    if (s.kind == "float") {
        double d;
        if (!DoubleOf(in, &d)) return true;  // "Default", or the encoder says why
        // Every float-based kind alike (float32, div / scaled, color255, rad2deg): no NaN, no infinity.
        if (std::isnan(d) || std::isinf(d)) {
            *err = "not a finite number";
            return false;
        }
        if (!s.hasRange) return true;
        if (s.hi >= 1e30) {
            // A float32 range (scaled by a divisor or not): every value whose float32 rounding is finite is in
            // range, so FLT_MAX in its shortest spelling ("3.4028235e38") is too. Half an ulp past FLT_MAX rounds
            // to infinity.
            const double fmax = static_cast<double>(std::numeric_limits<float>::max());
            const double edge = (fmax + std::ldexp(1.0, 103)) * (s.hi / fmax);
            if (std::fabs(d) >= edge) return OutOfRange(s, NumberText(d, false), err);
            return true;
        }
        // Stored integers round: half a step past either end still rounds into the range.
        const double slack = s.width ? (s.hi - s.lo) / (std::ldexp(1.0, s.width * 8) - 1) / 2 : 0;
        if (d < s.lo - slack || d > s.hi + slack) {
            OutOfRange(s, NumberText(d, false), err);
            if (d > s.hi && !s.aboveRange.empty()) *err += "; " + s.aboveRange;
            return false;
        }
        return true;
    }
    if (s.kind == "bool") {
        if (in.IsString()) {
            const std::string t = Lower(in.AsString());
            if (t == "true" || t == "false") {
                *out = Value::Bool(t == "true");
                return true;
            }
            int64_t v;
            if (IntegerOf(in, &v)) {
                *out = Value::Int(v);
                return true;
            }
            *err = "a bool takes true or false (or 1 / 0), not \"" + in.AsString() + "\"";
            return false;
        }
        return true;
    }
    return true;
}

std::vector<std::string> SharedLabels(const LeafSpec& s) {
    std::vector<std::string> out;
    for (size_t i = 0; i < s.options.size(); ++i) {
        const std::string& l = s.options[i].label;
        if (std::find(out.begin(), out.end(), l) != out.end()) continue;
        if (ValuesOf(s, l, false).size() > 1) out.push_back(l);
    }
    return out;
}

bool SharedLabel(const LeafSpec& s, const std::string& label) { return ValuesOf(s, label, false).size() > 1; }

// ---- output -------------------------------------------------------------------------------------------------------

namespace {
std::string CurrentLabel(const LeafSpec& s) {
    int64_t v;
    if (!s.hasValue || !s.value.ToInt(&v) || s.value.kind() == Value::Kind::Bool) return s.label;
    for (const auto& o : s.options)
        if (o.value == v) return o.label;
    return s.label;
}

// Flags: the names of the set bits, and the set bits no name covers.
void SetBits(const LeafSpec& s, std::vector<std::string>* names, uint64_t* unnamed) {
    *unnamed = 0;
    int64_t v;
    if (!s.hasValue || s.value.kind() != Value::Kind::Int || !s.value.ToInt(&v)) {
        if (s.hasValue && s.value.kind() == Value::Kind::List)
            for (const Value& n : s.value.Items())
                if (n.IsString()) names->push_back(n.AsString());
        return;
    }
    const int bits = s.Bits() > 0 && s.Bits() <= 64 ? s.Bits() : 32;
    uint64_t raw = static_cast<uint64_t>(v);
    if (bits < 64) raw &= (uint64_t{1} << bits) - 1;
    for (int b = 0; b < bits; ++b) {
        if (!((raw >> b) & 1)) continue;
        bool found = false;
        for (const auto& o : s.options) {
            if (o.value == b) {
                names->push_back(o.label);
                found = true;
                break;
            }
        }
        if (!found) *unnamed |= uint64_t{1} << b;
    }
}
}  // namespace

Value SpecJson(const LeafSpec& s, bool full) {
    Value j = Value::Map();
    j.Set("field", Value::Str(s.field));
    j.Set("kind", Value::Str(s.kind));
    j.Set("type", Value::Str(s.type));
    if (s.bitWidth) {
        j.Set("bits", Value::Str(std::to_string(s.bitLo) + (s.bitWidth > 1 ? "-" + std::to_string(s.bitLo + s.bitWidth - 1) : std::string())));
    }
    if (s.hasValue) j.Set("value", s.value);
    if (s.kind == "enum") {
        std::string label = CurrentLabel(s);
        if (!label.empty()) j.Set("label", Value::Str(label));
    }
    if (s.kind == "flags") {
        std::vector<std::string> names;
        uint64_t unnamed = 0;
        SetBits(s, &names, &unnamed);
        if (s.hasValue) {
            Value list = Value::List();
            for (const auto& n : names) list.Items().push_back(Value::Str(n));
            j.Set("set", std::move(list));
            if (unnamed) {
                char buf[32];
                snprintf(buf, sizeof(buf), "0x%llX", static_cast<unsigned long long>(unnamed));
                j.Set("unnamed_set", Value::Str(buf));
            }
        }
    }
    if (s.hasRange && (s.kind == "int" || s.kind == "float" || s.kind == "enum" || s.kind == "flags")) {
        if (s.integral) {
            j.Set("range", Value::List({Value::Str(NumberText(s.lo, true)), Value::Str(NumberText(s.hi, true))}));
        } else {
            j.Set("range", Value::List({Value::Float(s.lo), Value::Float(s.hi)}));
        }
    }
    if (s.kind == "unnamed_bits") {
        char buf[32];
        snprintf(buf, sizeof(buf), "0x%X", s.freeBits);
        j.Set("mask", Value::Str(buf));
    }
    if (!s.from.empty()) j.Set("from", Value::Str(s.from));
    if (!s.options.empty()) {
        if (full) {
            Value list = Value::List();
            for (const auto& o : s.options) list.Items().push_back(Value::List({Value::Int(o.value), Value::Str(o.label)}));
            j.Set(s.kind == "flags" ? "flags" : "options", std::move(list));
        } else {
            j.Set(s.kind == "flags" ? "flag_count" : "option_count", Value::Int(static_cast<int64_t>(s.options.size())));
        }
    }
    if (!s.valueNames.empty()) {
        j.Set("names_from", Value::Str(s.namesFrom));
        if (full) {
            Value list = Value::List();
            for (const auto& o : s.valueNames) list.Items().push_back(Value::List({Value::Int(o.value), Value::Str(o.label)}));
            j.Set(Dict().flagBits.count(s.namesFrom) ? "bit_names" : "value_names", std::move(list));
        } else {
            j.Set("name_count", Value::Int(static_cast<int64_t>(s.valueNames.size())));
        }
    }
    if (const std::vector<std::string> shared = SharedLabels(s); !shared.empty()) {
        // Labels several values share: set refuses them (give the number), add / remove too for flags.
        Value list = Value::List();
        for (const auto& l : shared) list.Items().push_back(Value::Str(l));
        j.Set("ambiguous", std::move(list));
    }
    if (full && !s.aliases.empty()) {
        Value list = Value::List();
        for (const auto& a : s.aliases) list.Items().push_back(Value::List({Value::Int(a.second), Value::Str(a.first)}));
        j.Set("aliases", std::move(list));
    }
    if (s.kind == "formid") {
        Value list = Value::List();
        for (const auto& t : s.targets) list.Items().push_back(Value::Str(t));
        j.Set("targets", s.targets.empty() ? Value::Str("any") : std::move(list));
    }
    if (!s.editable) {
        j.Set("editable", Value::Bool(false));
        j.Set("why", Value::Str(s.why));
    }
    if (!s.note.empty()) j.Set("note", Value::Str(s.note));
    if (!s.rules.empty()) {
        Value list = Value::List();
        for (const auto& r : s.rules) {
            Value rv = Value::Map();
            rv.Set("id", Value::Str(r.id));
            rv.Set("severity", Value::Str(r.severity));
            rv.Set("summary", Value::Str(r.summary));
            if (r.confirm) rv.Set("confirm", Value::Bool(true));
            list.Items().push_back(std::move(rv));
        }
        j.Set("rules", std::move(list));
    }
    return j;
}

std::string SpecText(const LeafSpec& s, bool full) {
    std::string line = s.field + "  " + s.kind;
    if (s.type != s.kind) line += " " + s.type;
    if (s.bitWidth) line += " bits " + std::to_string(s.bitLo) + (s.bitWidth > 1 ? "-" + std::to_string(s.bitLo + s.bitWidth - 1) : std::string());
    if (s.hasValue) {
        std::string v = JsonOf(s.value);
        if (v.size() > 80) v = v.substr(0, 77) + "...";
        line += " = " + v;
        if (s.kind == "enum") {
            std::string label = CurrentLabel(s);
            if (!label.empty() && label != s.value.AsString()) line += " (" + label + ")";
        }
        if (s.kind == "flags") {
            std::vector<std::string> names;
            uint64_t unnamed = 0;
            SetBits(s, &names, &unnamed);
            std::string set;
            for (const auto& n : names) set += (set.empty() ? "" : ", ") + n;
            if (unnamed) {
                char buf[32];
                snprintf(buf, sizeof(buf), "0x%llX", static_cast<unsigned long long>(unnamed));
                set += std::string(set.empty() ? "" : ", ") + "unnamed " + buf;
            }
            line += " [" + set + "]";
        }
    }
    if (s.hasRange && (s.kind == "int" || (s.kind == "float" && s.hi < 1e30))) line += "  (" + NumberText(s.lo, s.integral) + " to " + NumberText(s.hi, s.integral) + ")";
    if (s.kind == "unnamed_bits") {
        char buf[32];
        snprintf(buf, sizeof(buf), "  (bits of mask 0x%X)", s.freeBits);
        line += buf;
    }
    if (!s.options.empty()) {
        if (full) line += "\n    " + std::string(s.kind == "flags" ? "flags" : "options") + " (" + s.from + "): " + OptionList(s.options, s.kind == "flags" ? 64 : INT_MAX);  // an enum lists every value, not only those below 64
        else line += "  " + std::to_string(s.options.size()) + (s.kind == "flags" ? " flags" : " options") + " (" + s.from + ")";
    }
    if (!s.valueNames.empty()) {
        const std::string what = Dict().flagBits.count(s.namesFrom) ? "bit names" : "value names";
        if (full) line += "\n    " + what + " (" + s.namesFrom + "): " + OptionList(s.valueNames, INT_MAX);
        else line += "  " + std::to_string(s.valueNames.size()) + " " + what + " (" + s.namesFrom + ")";
    }
    if (s.kind == "formid") {
        std::string t;
        for (const auto& x : s.targets) t += (t.empty() ? "" : ",") + x;
        line += "  -> " + (t.empty() ? std::string("any") : t);
    }
    if (const std::vector<std::string> shared = SharedLabels(s); !shared.empty()) {
        std::string t;
        for (const auto& l : shared) t += (t.empty() ? "" : ", ") + l + " (" + ValueListText(ValuesOf(s, l, false)) + ")";
        line += "\n    ambiguous (give the number): " + t;
    }
    if (!s.editable) line += "\n    read-only: " + s.why;
    if (!s.note.empty()) line += "\n    note: " + s.note;
    for (const auto& r : s.rules) line += "\n    rule " + r.id + " (" + (r.confirm ? std::string("confirm") : r.severity) + "): " + r.summary;
    return line;
}

}  // namespace skqe::edit
