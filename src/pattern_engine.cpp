#include "pattern_engine.h"

#include <algorithm>
#include <bitset>
#include <cctype>
#include <cerrno>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <tuple>

namespace skqe {
namespace {

float BitsToFloat(uint32_t u) {
    float f;
    std::memcpy(&f, &u, sizeof(f));
    return f;
}

}  // namespace

enum class PType : uint8_t { Prim, Seq, Repeat, Union, Opt, Skip, Bytes, Window, Bitfield, Packed };

enum class Prim : uint8_t {
    U8, U16, U32, I8, I16, I32, F32, Bool, HexU8, EmptyMarker, Lstring, Formid,
    I32Div100, I16Div100, U16Div65535, U8Div100, F32Div100, U32Div100,
    FloatRad2Deg, FloatDefault, FloatDefaultRad2Deg, FloatColor255, Scaled, ValueRef,
    ColorRgb, ColorRgba, Zstring, Str8, Str16, Str32, EnumU8, EnumU16, EnumU32,
    Fourcc, U16Div100,
    Bool32, U64,
    PackedUint, PackedInt, PackedBool,  // a member of a packed integer: reads no bytes of its own
    PackedRest,                         // a packed integer's bits no member names (its _unnamed_bits)
};

// One step of a display transform.
struct DispStep {
    char op = 'x';  // 'x' multiply, '/' divide, '+' add, '-' subtract, 'r' reciprocal (1/x, 0 stays 0)
    double k = 1;
};

struct Pattern {
    PType type = PType::Prim;

    // Packed member: bits [bitLo, bitLo + bitWidth) of the packed integer (size = its width)
    int bitLo = 0;
    int bitWidth = 0;

    // Display transform: the text, its steps, and its condition (a sibling's value is one of `dispIf`)
    std::string disp;
    std::vector<DispStep> dispSteps;
    std::string dispIfField;
    std::vector<int64_t> dispIf;

    // Primitive (and bitfield's "as")
    Prim prim = Prim::U8;
    std::optional<std::string> bindAs;
    std::optional<std::map<std::string, std::string>> enumMap;
    std::map<std::string, int64_t> enumAliases;  // "aliases": earlier names still taken as input (never shown)
    std::string scaledRead = "uint8";
    double scaledOffset = 0.0;
    double scaledDivisor = 1.0;
    std::optional<Value> refExpr;
    bool refAsFormid = false;

    // Seq
    std::vector<std::pair<std::shared_ptr<const Pattern>, std::optional<std::string>>> items;
    bool unwrap = false;

    // Repeat / Opt / Window body; Repeat / Skip / Bytes / Window count
    std::shared_ptr<const Pattern> body;
    std::optional<Value> n;
    int nPfx = 0;  // 0 = none, else 1, 2 or 4 bytes

    // Union
    std::string on;
    std::optional<int64_t> mask;  // cases are looked up on (value & mask)
    std::map<std::string, std::shared_ptr<const Pattern>> cases;
    // Case keys "lo..hi" (inclusive integer ranges), tried after the exact keys
    std::vector<std::tuple<int64_t, int64_t, std::shared_ptr<const Pattern>>> ranges;
    std::shared_ptr<const Pattern> deflt;
    bool rawFallback = false;  // the default is the catalogue's raw bytes under the reserved id "unexpected_size", after explicit cases: a layout it does not know

    // Bitfield, Packed (and a packed member: its integer's width)
    int size = 4;
    std::map<int, std::string> bits;
    // Packed: the members are in `items` (each with its id); `covered` = the bits some member names
    uint32_t covered = 0;
    std::shared_ptr<const Pattern> rest;  // the leaf of its _unnamed_bits, when some bits are unnamed

    bool usesRemaining = false;  // this node or one below it reads $_remaining
    bool vmadString = false;     // a VMAD String property value (or an element of a String array): the one counted string that is UTF-8
};

namespace {

[[noreturn]] void BadShape(const std::string& what) { throw PatternError(false, "Bad pattern shape: " + what); }

const std::map<std::string, Prim>& PrimNames() {
    static const std::map<std::string, Prim> names = {
        {"uint8", Prim::U8}, {"uint16", Prim::U16}, {"uint32", Prim::U32},
        {"int8", Prim::I8}, {"int16", Prim::I16}, {"int32", Prim::I32},
        {"float32", Prim::F32}, {"float32_disp_rad2deg", Prim::F32},
        {"bool", Prim::Bool}, {"hex_uint8", Prim::HexU8}, {"empty_marker", Prim::EmptyMarker},
        {"lstring", Prim::Lstring}, {"formid", Prim::Formid},
        {"int32_div100", Prim::I32Div100}, {"int16_div100", Prim::I16Div100},
        {"uint16_div65535", Prim::U16Div65535}, {"uint8_div100", Prim::U8Div100},
        {"uint16_div100", Prim::U16Div100}, {"fourcc", Prim::Fourcc},
        {"float32_div100", Prim::F32Div100}, {"uint32_div100", Prim::U32Div100},
        {"float_rad2deg", Prim::FloatRad2Deg}, {"float_default", Prim::FloatDefault},
        {"float_default_rad2deg", Prim::FloatDefaultRad2Deg}, {"float_color255", Prim::FloatColor255},
        {"scaled", Prim::Scaled}, {"value_ref", Prim::ValueRef},
        {"color_rgb", Prim::ColorRgb}, {"color_rgba", Prim::ColorRgba},
        {"zstring", Prim::Zstring}, {"str8", Prim::Str8}, {"str16", Prim::Str16}, {"str32", Prim::Str32},
        {"enum_uint8", Prim::EnumU8}, {"enum_uint16", Prim::EnumU16}, {"enum_uint32", Prim::EnumU32},
        {"bool32", Prim::Bool32}, {"uint64", Prim::U64},
    };
    return names;
}

// "x255", "1/x", "x0.999 /255 +0.001", "x2 if:type=1,3": steps applied left to right, then
// an optional condition on a sibling member's value. False with *why when malformed.
bool ParseDisplay(const std::string& text, std::vector<DispStep>* steps, std::string* ifField, std::vector<int64_t>* ifValues,
                  std::string* why) {
    steps->clear();
    ifField->clear();
    ifValues->clear();
    size_t i = 0;
    auto fail = [why](const std::string& w) {
        if (why) *why = w;
        return false;
    };
    while (i < text.size()) {
        if (text[i] == ' ') {
            ++i;
            continue;
        }
        size_t end = text.find(' ', i);
        std::string tok = text.substr(i, end == std::string::npos ? std::string::npos : end - i);
        i = end == std::string::npos ? text.size() : end;
        if (tok == "1/x") {
            steps->push_back({'r', 0});
            continue;
        }
        if (tok.rfind("if:", 0) == 0) {
            size_t eq = tok.find('=');
            if (eq == std::string::npos || eq == 3 || eq + 1 >= tok.size()) return fail("disp: 'if:' needs field=v,v..");
            *ifField = tok.substr(3, eq - 3);
            std::string list = tok.substr(eq + 1);
            size_t p = 0;
            while (p <= list.size()) {
                size_t c = list.find(',', p);
                std::string n = list.substr(p, c == std::string::npos ? std::string::npos : c - p);
                char* e = nullptr;
                long long v = strtoll(n.c_str(), &e, 0);
                if (n.empty() || *e) return fail("disp: 'if:' value not an integer: " + n);
                ifValues->push_back(v);
                if (c == std::string::npos) break;
                p = c + 1;
            }
            if (i < text.size() && text.find_first_not_of(' ', i) != std::string::npos) return fail("disp: 'if:' must come last");
            continue;
        }
        if (!ifField->empty()) return fail("disp: 'if:' must come last");
        char op = tok[0];
        if (op != 'x' && op != '/' && op != '+' && op != '-') return fail("disp: unknown step " + tok);
        char* e = nullptr;
        double k = strtod(tok.c_str() + 1, &e);
        if (tok.size() < 2 || *e || !std::isfinite(k)) return fail("disp: step needs a number: " + tok);
        if (op == '/' && k == 0) return fail("disp: divide by 0");
        steps->push_back({op, k});
    }
    if (steps->empty()) return fail("disp: no step");
    return true;
}

int Width(const Value* v) {
    if (!v || !v->IsString()) return 0;
    const std::string& s = v->AsString();
    if (s == "uint8") return 1;
    if (s == "uint16") return 2;
    if (s == "uint32") return 4;
    BadShape("expected uint8/uint16/uint32, got " + s);
}

std::optional<std::string> IdOf(const Value& node) {
    if (node.kind() == Value::Kind::Map) {
        const Value* id = node.Find("id");
        if (id && id->IsString()) return id->AsString();
    }
    return std::nullopt;
}

std::shared_ptr<const Pattern> Compile(const Value& j);

// The id the engine gives a packed integer's unnamed bits, in any case (a database column name ignores case).
bool ReservedId(const std::string& id) {
    static const char kName[] = "_unnamed_bits";
    if (id.size() != sizeof(kName) - 1) return false;
    for (size_t i = 0; i < id.size(); ++i)
        if (std::tolower(static_cast<unsigned char>(id[i])) != kName[i]) return false;
    return true;
}

std::vector<std::pair<std::shared_ptr<const Pattern>, std::optional<std::string>>> CompileItems(const Value& list) {
    std::vector<std::pair<std::shared_ptr<const Pattern>, std::optional<std::string>>> items;
    for (const auto& n : list.Items()) {
        std::optional<std::string> id = IdOf(n);
        if (id && ReservedId(*id)) BadShape("_unnamed_bits (in any case) is the engine's name for a packed integer's unnamed bits");
        items.emplace_back(Compile(n), id);
    }
    return items;
}

const Value& Required(const Value& obj, const char* key, const char* node) {
    const Value* v = obj.Find(key);
    if (!v) BadShape(std::string(node) + " missing '" + key + "'");
    return *v;
}

bool ReadsRemaining(const std::optional<Value>& n) { return n && n->IsString() && n->AsString() == "$_remaining"; }

std::shared_ptr<const Pattern> CompileNode(const Value& j);

// A leaf's optional "disp": a display transform that leaves the decoded value as stored.
void CompileDisplay(const Value& j, Pattern* p) {
    const Value* d = j.Find("disp");
    if (!d) return;
    if (!d->IsString()) BadShape("'disp' must be text");
    std::string why;
    if (!ParseDisplay(d->AsString(), &p->dispSteps, &p->dispIfField, &p->dispIf, &why)) BadShape(why);
    p->disp = d->AsString();
}

// "5", "0-5": a packed member's bit range.
void ParseBits(const Value& b, int* lo, int* width) {
    int64_t one;
    if (b.ToInt(&one)) {
        *lo = static_cast<int>(one);
        *width = 1;
        if (one < 0 || one > 63) BadShape("packed: bit out of range");
        return;
    }
    if (!b.IsString()) BadShape("packed: 'bits' must be \"n\" or \"lo-hi\"");
    const std::string& s = b.AsString();
    size_t dash = s.find('-');
    char* e = nullptr;
    long a = strtol(s.c_str(), &e, 10);
    if (s.empty() || (dash == std::string::npos ? *e != 0 : e != s.c_str() + dash)) BadShape("packed: bad bits " + s);
    long z = a;
    if (dash != std::string::npos) {
        z = strtol(s.c_str() + dash + 1, &e, 10);
        if (dash + 1 >= s.size() || *e) BadShape("packed: bad bits " + s);
    }
    if (a < 0 || z < a || z > 63) BadShape("packed: bad bits " + s);
    *lo = static_cast<int>(a);
    *width = static_cast<int>(z - a + 1);
}

std::shared_ptr<const Pattern> Compile(const Value& j) {
    std::shared_ptr<const Pattern> c = CompileNode(j);
    auto* p = const_cast<Pattern*>(c.get());
    p->usesRemaining = (p->type == PType::Union && p->on == "$_remaining") || ReadsRemaining(p->n) ||
                       (p->body && p->body->usesRemaining) || (p->deflt && p->deflt->usesRemaining);
    for (const auto& item : p->items) p->usesRemaining = p->usesRemaining || item.first->usesRemaining;
    if (p->type == PType::Seq) {
        // Members of a packed integer without an id join this structure; its unnamed bits would too, under one
        // name, so only one such integer here may leave bits unnamed.
        int gaps = 0;
        for (const auto& item : p->items) {
            const Pattern& c = *item.first;
            const uint32_t width = c.size >= 4 ? 0xFFFFFFFFu : (1u << (8 * c.size)) - 1;
            if (c.type == PType::Packed && !item.second && (width & ~c.covered)) ++gaps;
        }
        if (gaps > 1) BadShape("two packed integers without an id leave bits unnamed in one structure");
    }
    for (const auto& kv : p->cases) p->usesRemaining = p->usesRemaining || kv.second->usesRemaining;
    return c;
}

std::shared_ptr<const Pattern> CompileNode(const Value& j) {
    auto p = std::make_shared<Pattern>();
    switch (j.kind()) {
        case Value::Kind::String: {
            if (j.AsString() == "bytes") {
                p->type = PType::Bytes;
                return p;
            }
            auto it = PrimNames().find(j.AsString());
            if (it == PrimNames().end()) throw PatternError(false, "Unknown primitive type: " + j.AsString());
            p->prim = it->second;
            return p;
        }
        case Value::Kind::List:
            p->type = PType::Seq;
            p->items = CompileItems(j);
            return p;
        case Value::Kind::Map: break;
        default: BadShape("pattern must be string/list/dict");
    }

    const Value* tv = j.Find("t");
    if (!tv || !tv->IsString()) BadShape("dict node missing 't' key");
    const std::string& t = tv->AsString();
    auto prim = PrimNames().find(t);
    if (prim != PrimNames().end()) {
        p->prim = prim->second;
        if (const Value* as = j.Find("as"); as && as->IsString()) p->bindAs = as->AsString();
        if (const Value* a = j.Find("aliases"); a && a->kind() == Value::Kind::Map) {
            for (const auto& m : a->Members()) {
                int64_t n;
                if (!m.second.ToInt(&n)) BadShape("enum alias not a number: " + m.first);
                p->enumAliases[m.first] = n;
            }
        }
        if (const Value* e = j.Find("enum"); e && e->kind() == Value::Kind::Map) {
            p->enumMap.emplace();
            for (const auto& m : e->Members()) {
                if (m.second.IsString()) (*p->enumMap)[m.first] = m.second.AsString();
            }
        }
        if (p->prim == Prim::Scaled) {
            if (const Value* r = j.Find("read"); r && r->IsString()) p->scaledRead = r->AsString();
            auto num = [&j](const char* key, double dflt) {
                const Value* v = j.Find(key);
                if (!v) return dflt;
                if (v->kind() == Value::Kind::Int) return static_cast<double>(v->AsInt());
                if (v->kind() == Value::Kind::Float) return v->AsFloat();
                return dflt;
            };
            p->scaledOffset = num("offset", 0.0);
            p->scaledDivisor = num("divisor", 1.0);
        }
        if (p->prim == Prim::ValueRef) {
            if (const Value* r = j.Find("ref")) p->refExpr = *r;
            if (const Value* f = j.Find("as_formid"); f && f->kind() == Value::Kind::Bool) p->refAsFormid = f->AsBool();
        }
        CompileDisplay(j, p.get());
        return p;
    }

    if (t == "seq") {
        const Value& d = Required(j, "do", "seq");
        if (d.kind() != Value::Kind::List) BadShape("seq 'do' must be a list");
        p->type = PType::Seq;
        p->items = CompileItems(d);
        if (const Value* u = j.Find("unwrap"); u && u->kind() == Value::Kind::Bool) p->unwrap = u->AsBool();
    } else if (t == "repeat") {
        p->type = PType::Repeat;
        p->body = Compile(Required(j, "do", "repeat"));
        p->nPfx = Width(j.Find("n_pfx"));
        if (const Value* n = j.Find("n")) p->n = *n;
    } else if (t == "union") {
        p->type = PType::Union;
        const Value* on = j.Find("on");
        if (!on || !on->IsString()) BadShape("union missing 'on'");
        p->on = on->AsString();
        if (p->on.rfind("$@LAST:", 0) == 0) {  // checked here, not first when a record has a subrecord before it
            std::string list = p->on.substr(7);
            for (size_t q = 0; q <= list.size();) {
                size_t c = list.find(',', q);
                if ((c == std::string::npos ? list.size() : c) - q != 4) BadShape("$@LAST: signatures are 4 characters: " + p->on);
                if (c == std::string::npos) break;
                q = c + 1;
            }
        }
        if (const Value* mask = j.Find("mask")) {
            int64_t m;
            if (!mask->ToInt(&m)) BadShape("union 'mask' must be an integer");
            p->mask = m;
        }
        if (const Value* cs = j.Find("cases"); cs && cs->kind() == Value::Kind::Map) {
            for (const auto& m : cs->Members()) {
                size_t dots = m.first.find("..");
                if (dots != std::string::npos) {  // "lo..hi": every integer from lo to hi
                    char* e1 = nullptr;
                    char* e2 = nullptr;
                    long long lo = strtoll(m.first.c_str(), &e1, 10);
                    long long hi = strtoll(m.first.c_str() + dots + 2, &e2, 10);
                    if (dots == 0 || e1 != m.first.c_str() + dots || dots + 2 >= m.first.size() || *e2 || hi < lo) {
                        BadShape("union case range not lo..hi: " + m.first);
                    }
                    for (const auto& [l2, h2, arm] : p->ranges)
                        if (lo <= h2 && l2 <= hi) BadShape("union case ranges overlap: " + m.first);
                    p->ranges.emplace_back(lo, hi, Compile(m.second));
                    continue;
                }
                p->cases[m.first] = Compile(m.second);
            }
        }
        if (const Value* d = j.Find("default")) p->deflt = Compile(*d);
        if (const Value* d = j.Find("default")) {
            const Value* dt = d->Find("t");
            const Value* did = d->Find("id");
            p->rawFallback = (!p->cases.empty() || !p->ranges.empty()) && dt && dt->IsString() && dt->AsString() == "bytes" && did &&
                             did->IsString() && did->AsString() == "unexpected_size";
        }
        // The property value of a VMAD script: its String arm (and the String[] arm's elements) is UTF-8 text; every other
        // counted string (names, file names, 3D names) is not.
        if (p->on == "$ptype" || p->on == "$alias_ptype") {
            for (const char* key : {"2", "12"}) {
                auto it = p->cases.find(key);
                if (it == p->cases.end()) continue;
                // The String[] arm is a union on the script version over a repeat of the string: look through both.
                std::function<void(const std::shared_ptr<const Pattern>&)> mark = [&](const std::shared_ptr<const Pattern>& node) {
                    if (!node) return;
                    if (node->type == PType::Repeat) {
                        mark(node->body);
                    } else if (node->type == PType::Union) {
                        for (const auto& kv : node->cases) mark(kv.second);
                        for (const auto& r : node->ranges) mark(std::get<2>(r));
                        mark(node->deflt);
                    } else if (node->type == PType::Prim && node->prim == Prim::Str16) {
                        const_cast<Pattern*>(node.get())->vmadString = true;
                    }
                };
                mark(it->second);
            }
        }
    } else if (t == "opt") {
        p->type = PType::Opt;
        p->body = Compile(Required(j, "do", "opt"));
    } else if (t == "skip") {
        p->type = PType::Skip;
        p->n = Required(j, "n", "skip");
    } else if (t == "bytes") {
        p->type = PType::Bytes;
        if (const Value* n = j.Find("n")) p->n = *n;
    } else if (t == "window") {
        p->type = PType::Window;
        p->body = Compile(Required(j, "do", "window"));
        p->nPfx = Width(j.Find("n_pfx"));
        if (const Value* n = j.Find("n")) p->n = *n;
    } else if (t == "bitfield") {
        p->type = PType::Bitfield;
        int w = Width(j.Find("size"));
        p->size = w ? w : 4;
        if (const Value* bs = j.Find("bits"); bs && bs->kind() == Value::Kind::Map) {
            for (const auto& m : bs->Members()) {
                const std::string& k = m.first;
                if (k.empty() || k.size() > 3 || k.find_first_not_of("0123456789") != std::string::npos ||
                    std::stoi(k) > 255) {
                    BadShape("bitfield bit key not a uint: " + k);
                }
                if (!m.second.IsString()) BadShape("bitfield value not a string for bit " + k);
                p->bits[std::stoi(k)] = m.second.AsString();
            }
        }
        if (const Value* as = j.Find("as"); as && as->IsString()) p->bindAs = as->AsString();
    } else if (t == "packed") {
        // Named bit ranges of one integer: {"t":"packed","size":"uint8","do":[{"id":"n","bits":"0-5"},
        // {"id":"b","bits":7,"t":"bool"}]}. Members are "uint" (default), "int" (two's complement in its
        // width) or "bool" (one bit). Without an id of its own, its members join the enclosing structure.
        p->type = PType::Packed;
        int w = Width(j.Find("size"));
        p->size = w ? w : 4;
        if (const Value* as = j.Find("as"); as && as->IsString()) p->bindAs = as->AsString();
        const Value& d = Required(j, "do", "packed");
        if (d.kind() != Value::Kind::List || d.Items().empty()) BadShape("packed 'do' must be a list of members");
        uint64_t used = 0;
        for (const Value& m : d.Items()) {
            if (m.kind() != Value::Kind::Map) BadShape("packed member must be an object");
            std::optional<std::string> id = IdOf(m);
            if (!id) BadShape("packed member needs an id");
            if (ReservedId(*id)) BadShape("_unnamed_bits (in any case) is the engine's name for a packed integer's unnamed bits");
            auto mp = std::make_shared<Pattern>();
            mp->type = PType::Prim;
            mp->size = p->size;
            ParseBits(Required(m, "bits", "packed member"), &mp->bitLo, &mp->bitWidth);
            if (mp->bitLo + mp->bitWidth > p->size * 8) BadShape("packed member " + *id + " outside the integer");
            const uint64_t mask = ((mp->bitWidth == 64 ? ~uint64_t{0} : (uint64_t{1} << mp->bitWidth) - 1)) << mp->bitLo;
            if (used & mask) BadShape("packed member " + *id + " overlaps another");
            used |= mask;
            std::string mt = "uint";
            if (const Value* tv2 = m.Find("t"); tv2 && tv2->IsString()) mt = tv2->AsString();
            if (mt == "uint") mp->prim = Prim::PackedUint;
            else if (mt == "int") mp->prim = Prim::PackedInt;
            else if (mt == "bool") mp->prim = Prim::PackedBool;
            else BadShape("packed member type not uint/int/bool: " + mt);
            if (mp->prim == Prim::PackedBool && mp->bitWidth != 1) BadShape("packed bool " + *id + " must be one bit");
            if (mp->prim == Prim::PackedInt && mp->bitWidth < 2) BadShape("packed int " + *id + " needs 2 bits or more");
            if (const Value* as = m.Find("as"); as && as->IsString()) mp->bindAs = as->AsString();
            CompileDisplay(m, mp.get());
            p->items.emplace_back(mp, id);
        }
        p->covered = static_cast<uint32_t>(used);
        const uint32_t width = p->size >= 4 ? 0xFFFFFFFFu : (1u << (8 * p->size)) - 1;
        if (width & ~p->covered) {
            auto rp = std::make_shared<Pattern>();
            rp->type = PType::Prim;
            rp->prim = Prim::PackedRest;
            rp->size = p->size;
            rp->covered = p->covered;
            p->rest = rp;
        }
    } else {
        throw PatternError(false, "Unknown structural node type: " + t);
    }
    return p;
}

// ---- decoding ---------------------------------------------------------------

struct Cursor {
    const uint8_t* data;
    size_t pos;
    size_t end;

    size_t Remaining() const { return end > pos ? end - pos : 0; }
    bool AtEnd() const { return pos >= end; }
    const uint8_t* Read(size_t n) {
        if (pos + n > end) {
            throw PatternError(true, "Overread: need " + std::to_string(n) + " bytes at " + std::to_string(pos) +
                                         ", window end " + std::to_string(end));
        }
        const uint8_t* p = data + pos;
        pos += n;
        return p;
    }
    uint8_t U8() { return *Read(1); }
    uint16_t U16() { const uint8_t* b = Read(2); return static_cast<uint16_t>(b[0] | (b[1] << 8)); }
    uint32_t U32() {
        const uint8_t* b = Read(4);
        return static_cast<uint32_t>(b[0]) | (static_cast<uint32_t>(b[1]) << 8) |
               (static_cast<uint32_t>(b[2]) << 16) | (static_cast<uint32_t>(b[3]) << 24);
    }
    float F32() { return BitsToFloat(U32()); }
    uint32_t ReadUint(int width) { return width == 1 ? U8() : width == 2 ? U16() : U32(); }
};

struct Recorder;

class Scope {
public:
    explicit Scope(const DecodeContext& ctx) : ctx_(&ctx) {
        frames_.emplace_back();
        auto& root = frames_.back();
        root.emplace_back("@RT", Value::Str(ctx.rt));
        root.emplace_back("@FSIG", Value::Str(ctx.fsig));
        root.emplace_back("@FormVersion", Value::Int(ctx.formVersion));
        root.emplace_back("@Localized", Value::Bool(ctx.localized));
        if (ctx.epft) root.emplace_back("@EPFT", Value::Int(*ctx.epft));
        root.emplace_back("@EDID0", Value::Str(ctx.edidPrefix));
        root.emplace_back("@ANAM", Value::Str(ctx.lastAnam));
    }
    void Bind(const std::string& name, Value v) { frames_.back().emplace_back(name, std::move(v)); }
    const Value* Lookup(std::string_view name) const {
        for (auto f = frames_.rbegin(); f != frames_.rend(); ++f) {
            for (auto it = f->rbegin(); it != f->rend(); ++it) {
                if (it->first == name) return &it->second;
            }
        }
        return nullptr;
    }
    const Value& Require(std::string_view name) const {
        const Value* v = Lookup(name);
        if (!v) throw PatternError(false, "Undefined $name in scope: " + std::string(name));
        return *v;
    }
    void Push() { frames_.emplace_back(); }
    void Pop() {
        if (frames_.size() > 1) frames_.pop_back();
    }
    // Encoder trials: back to an earlier state.
    std::pair<size_t, size_t> Mark() const { return {frames_.size(), frames_.back().size()}; }
    void Restore(std::pair<size_t, size_t> m) {
        frames_.resize(m.first);
        frames_.back().resize(m.second, {"", Value()});
    }
    bool deferDisplay = false;                // see Exec
    std::vector<TraceLeaf>* trace = nullptr;  // set by TraceSubrecord: also report where each leaf's bytes are
    Recorder* rec = nullptr;                  // set by CaptureSubrecord: note what the value cannot say
    const std::unordered_set<const Pattern*>* want = nullptr;  // set by CollectSubrecord: the nodes to report
    std::vector<NodeHit>* hits = nullptr;

    // A literal, a "$name" / "$@KEY" lookup, or one of the meta-refs.
    Value Resolve(const Value& raw, const Cursor& cur) const {
        if (raw.IsString() && !raw.AsString().empty() && raw.AsString()[0] == '$') {
            std::string_view name(raw.AsString());
            name.remove_prefix(1);
            if (name == "_remaining") return Value::Int(static_cast<int64_t>(cur.Remaining()));
            if (name == "_pos") return Value::Int(static_cast<int64_t>(cur.pos));
            int peek = name == "_peek_u8" ? 1 : name == "_peek_u16" ? 2 : name == "_peek_u32" ? 4 : 0;
            if (peek) {
                if (cur.Remaining() < static_cast<size_t>(peek)) {
                    throw PatternError(true, "Overread: peek " + std::to_string(peek) + " at " + std::to_string(cur.pos));
                }
                Cursor c = cur;
                return Value::Int(c.ReadUint(peek));
            }
            if (name.substr(0, 10) == "_popcount_") {
                const Value& v = Require(name.substr(10));
                int64_t i;
                if (!v.ToInt(&i)) BadShape("$_popcount_: scope variable is not an integer");
                return Value::Int(static_cast<int64_t>(std::bitset<64>(static_cast<uint64_t>(i)).count()));
            }
            // Where the subrecord sits in its record: the signature just before it, or which of
            // several signatures came last before it ("" when none did).
            if (name == "@PREV") {
                const std::string& pr = ctx_->prior;
                return Value::Str(pr.size() >= 4 ? pr.substr(pr.size() - 4) : std::string());
            }
            if (name.substr(0, 6) == "@LAST:") return Value::Str(LastOf(name.substr(6)));
            return Require(name);
        }
        if (raw.kind() == Value::Kind::List || raw.kind() == Value::Kind::Map) BadShape("cannot resolve as scalar");
        return raw;
    }

    bool display() const { return ctx_->display; }

private:
    // "ANAM,ENAM": the one of these that occurs last in ctx.prior.
    std::string LastOf(std::string_view list) const {
        const std::string& pr = ctx_->prior;
        for (size_t at = pr.size() / 4; at-- > 0;) {
            std::string_view sig(pr.data() + at * 4, 4);
            for (size_t p = 0; p < list.size();) {
                size_t c = list.find(',', p);
                std::string_view one = list.substr(p, c == std::string_view::npos ? std::string_view::npos : c - p);
                if (one.size() != 4) BadShape("$@LAST: signatures are 4 characters");
                if (one == sig) return std::string(sig);
                if (c == std::string_view::npos) break;
                p = c + 1;
            }
        }
        return std::string();
    }

    const DecodeContext* ctx_;
    std::vector<std::vector<std::pair<std::string, Value>>> frames_;
};

int64_t ResolveCount(const Value& n, Scope& scope, const Cursor& cur, const char* what) {
    Value r = scope.Resolve(n, cur);
    int64_t i;
    if (!r.ToInt(&i)) BadShape(std::string(what) + " 'n' must resolve to an integer");
    if (i < 0) BadShape(std::string(what) + " 'n' negative");
    return i;
}

std::string HexBytes(const uint8_t* b, size_t n) {
    static const char kHex[] = "0123456789ABCDEF";
    std::string s;
    s.reserve(n * 2);
    for (size_t i = 0; i < n; ++i) {
        s.push_back(kHex[b[i] >> 4]);
        s.push_back(kHex[b[i] & 15]);
    }
    return s;
}

std::string FormidText(uint32_t raw) {
    char buf[16];
    snprintf(buf, sizeof(buf), "[%08X]", raw);
    return buf;
}

std::string ReadZ(Cursor& cur) {
    size_t start = cur.pos;
    size_t z = start;
    while (z < cur.end && cur.data[z] != 0) ++z;
    std::string s = TextToUtf8(cur.data + start, z - start);
    cur.pos = z < cur.end ? z + 1 : z;
    return s;
}

// A uint64 as its decimal text, always: one JSON type for every value, and a
// TEXT column that keeps all 64 bits (SQLite has no unsigned 64-bit integer).
Value U64Value(uint64_t u) { return Value::Str(std::to_string(u)); }

// Bits of a packed integer no member names, as they sit in it (0 when none).
uint32_t Unnamed(const Pattern& p, uint32_t raw) {
    const uint32_t width = p.size >= 4 ? 0xFFFFFFFFu : (1u << (8 * p.size)) - 1;
    return raw & width & ~p.covered;
}
const char kUnnamedBits[] = "_unnamed_bits";

// The value of one member of a packed integer.
Value MemberValue(const Pattern& m, uint32_t raw) {
    uint32_t mask = m.bitWidth >= 32 ? 0xFFFFFFFFu : (1u << m.bitWidth) - 1;
    uint32_t bits = (raw >> m.bitLo) & mask;
    switch (m.prim) {
        case Prim::PackedBool: return Value::Bool(bits != 0);
        case Prim::PackedInt: {
            int64_t i = bits;
            if (bits & (1u << (m.bitWidth - 1))) i -= int64_t{1} << m.bitWidth;
            return Value::Int(i);
        }
        default: return Value::Int(bits);
    }
}

// A display transform's steps applied to a number (rounded to 6 decimals, as the
// float display of the reference database rounds).
bool DisplayNumber(const Pattern& p, const Value& raw, Value* out) {
    double d;
    if (raw.kind() == Value::Kind::Int) d = static_cast<double>(raw.AsInt());
    else if (raw.kind() == Value::Kind::Float) d = raw.AsFloat();
    else return false;
    if (!std::isfinite(d)) return false;
    for (const DispStep& s : p.dispSteps) {
        switch (s.op) {
            case 'x': d *= s.k; break;
            case '/': d /= s.k; break;
            case '+': d += s.k; break;
            case '-': d -= s.k; break;
            case 'r': d = d == 0 ? 0 : 1 / d; break;
        }
    }
    if (!std::isfinite(d)) return false;
    // 9 significant digits: what a float32 can say, and no small value rounds to 0.
    char buf[40];
    snprintf(buf, sizeof(buf), "%.9g", d);
    d = strtod(buf, nullptr);
    if (d == 0) d = 0;  // no -0
    *out = Value::Float(d);
    return true;
}

// f32 degrees from f32 radians, as xEdit (and the Rust engine) compute them.
double Rad2Deg(float rad) {
    float deg = rad * (180.0f / 3.14159265358979323846f);
    if (deg < 0.0f) deg += 360.0f;
    if (deg == 0.0f) deg = 0.0f;
    return deg;
}

Value ExecPrim(const Pattern& node, Cursor& cur, Scope& scope) {
    std::optional<int64_t> rawInt;  // what "as" binds for enum/formid/lstring
    Value v;
    switch (node.prim) {
        case Prim::U8: v = Value::Int(cur.U8()); break;
        case Prim::U16: v = Value::Int(cur.U16()); break;
        case Prim::U32: v = Value::Int(cur.U32()); break;
        case Prim::I8: v = Value::Int(static_cast<int8_t>(cur.U8())); break;
        case Prim::I16: v = Value::Int(static_cast<int16_t>(cur.U16())); break;
        case Prim::I32: v = Value::Int(static_cast<int32_t>(cur.U32())); break;
        case Prim::F32: v = Value::Float(cur.F32()); break;
        case Prim::FloatRad2Deg: v = Value::Float(Rad2Deg(cur.F32())); break;
        case Prim::FloatDefault:
        case Prim::FloatDefaultRad2Deg: {
            uint32_t raw = cur.U32();
            if (raw == 0x7F7FFFFF) v = Value::Str("Default");
            else if (node.prim == Prim::FloatDefault) v = Value::Float(BitsToFloat(raw));
            else v = Value::Float(Rad2Deg(BitsToFloat(raw)));
            break;
        }
        case Prim::FloatColor255: {
            float r = std::round(cur.F32() * 255.0f);
            // Rust `as i64`: saturating, NaN -> 0.
            int64_t i = std::isnan(r) ? 0 : r >= 9.2233720368547758e18f ? INT64_MAX
                      : r <= -9.2233720368547758e18f ? INT64_MIN : static_cast<int64_t>(r);
            v = Value::Int(i);
            break;
        }
        case Prim::Bool: {  // 0 false, 1 true; any other byte as the number it is, so no byte is hidden
            uint8_t b = cur.U8();
            v = b <= 1 ? Value::Bool(b != 0) : Value::Int(b);
            break;
        }
        case Prim::Bool32: {  // 0 false, 1 true; any other value as the number it is, so no byte is hidden
            uint32_t b = cur.U32();
            v = b <= 1 ? Value::Bool(b != 0) : Value::Int(b);
            break;
        }
        case Prim::U64: {
            uint64_t lo = cur.U32();
            uint64_t hi = cur.U32();
            v = U64Value(lo | (hi << 32));
            break;
        }
        case Prim::PackedUint:
        case Prim::PackedInt:
        case Prim::PackedBool:
        case Prim::PackedRest:
            BadShape("a packed member outside its packed integer");
        case Prim::HexU8: {
            char buf[8];
            snprintf(buf, sizeof(buf), "0x%02X", cur.U8());
            v = Value::Str(buf);
            break;
        }
        case Prim::EmptyMarker: break;
        case Prim::Lstring: {
            const Value* loc = scope.Lookup("@Localized");
            bool localized = loc && loc->kind() == Value::Kind::Bool ? loc->AsBool() : true;
            if (localized) {
                uint32_t raw = cur.U32();
                rawInt = raw;
                char buf[32];
                snprintf(buf, sizeof(buf), "[LSTRING:0x%08X]", raw);
                v = Value::Str(buf);
            } else {
                v = Value::Str(ReadZ(cur));
            }
            break;
        }
        case Prim::Formid: {
            uint32_t raw = cur.U32();
            rawInt = raw;
            v = Value::Str(FormidText(raw));
            break;
        }
        case Prim::I32Div100: v = Value::Float(static_cast<int32_t>(cur.U32()) / 100.0); break;
        case Prim::I16Div100: v = Value::Float(static_cast<int16_t>(cur.U16()) / 100.0); break;
        case Prim::U16Div65535: v = Value::Float(cur.U16() / 65535.0); break;
        case Prim::U8Div100: v = Value::Float(cur.U8() / 100.0); break;
        case Prim::U16Div100: v = Value::Float(cur.U16() / 100.0); break;
        case Prim::Fourcc: {
            // Four characters; all zero bytes read as "" (no code).
            const uint8_t* b = cur.Read(4);
            std::string code(reinterpret_cast<const char*>(b), 4);
            if (b[0] == 0 && b[1] == 0 && b[2] == 0 && b[3] == 0) code.clear();
            v = Value::Str(code);
            break;
        }
        case Prim::F32Div100: v = Value::Float(static_cast<double>(cur.F32()) / 100.0); break;
        case Prim::U32Div100: v = Value::Float(cur.U32() / 100.0); break;
        case Prim::Scaled: {
            const std::string& r = node.scaledRead;
            double raw;
            if (r == "uint8") raw = cur.U8();
            else if (r == "int8") raw = static_cast<int8_t>(cur.U8());
            else if (r == "uint16") raw = cur.U16();
            else if (r == "int16") raw = static_cast<int16_t>(cur.U16());
            else if (r == "uint32") raw = cur.U32();
            else if (r == "int32") raw = static_cast<int32_t>(cur.U32());
            else if (r == "float32") raw = cur.F32();
            else throw PatternError(false, "scaled: unknown 'read' type: " + r);
            v = Value::Float(node.scaledDivisor != 0.0 ? (raw - node.scaledOffset) / node.scaledDivisor
                                                       : raw - node.scaledOffset);
            break;
        }
        case Prim::ValueRef: {
            if (!node.refExpr) throw PatternError(false, "value_ref missing 'ref'");
            if (!node.refExpr->IsString() || node.refExpr->AsString().empty() || node.refExpr->AsString()[0] != '$') {
                throw PatternError(false, "value_ref requires 'ref' starting with $");
            }
            v = scope.Resolve(*node.refExpr, cur);
            int64_t i;
            if (node.refAsFormid && v.ToInt(&i) && i >= 0 && i <= 0xFFFFFFFFLL) {
                v = Value::Str(FormidText(static_cast<uint32_t>(i)));
            }
            break;
        }
        case Prim::ColorRgb:
        case Prim::ColorRgba: {
            size_t n = node.prim == Prim::ColorRgb ? 3 : 4;
            const uint8_t* b = cur.Read(n);
            std::vector<Value> c;
            for (size_t k = 0; k < n; ++k) c.push_back(Value::Int(b[k]));
            v = Value::List(std::move(c));
            break;
        }
        case Prim::Zstring: v = Value::Str(ReadZ(cur)); break;
        case Prim::Str8:
        case Prim::Str16:
        case Prim::Str32: {
            size_t n = cur.ReadUint(node.prim == Prim::Str8 ? 1 : node.prim == Prim::Str16 ? 2 : 4);
            const uint8_t* b = cur.Read(n);
            v = Value::Str(TextToUtf8(b, n));
            break;
        }
        case Prim::EnumU8:
        case Prim::EnumU16:
        case Prim::EnumU32: {
            uint32_t raw = cur.ReadUint(node.prim == Prim::EnumU8 ? 1 : node.prim == Prim::EnumU16 ? 2 : 4);
            rawInt = raw;
            if (node.enumMap) {
                auto it = node.enumMap->find(std::to_string(raw));
                if (it != node.enumMap->end()) {
                    v = Value::Str(it->second);
                } else {
                    char buf[16];
                    snprintf(buf, sizeof(buf), "0x%X", raw);
                    v = Value::Str(buf);
                }
            } else {
                v = Value::Int(raw);
            }
            break;
        }
    }
    if (node.bindAs) scope.Bind(*node.bindAs, rawInt ? Value::Int(*rawInt) : v);
    return v;
}

// Puts a seq's or repeat's segment in front of the paths of the leaves its item
// reported, the way skqe's Select walks the decoded value.
void PrefixLeaves(std::vector<TraceLeaf>* leaves, size_t from, size_t to, const std::string& seg) {
    for (size_t i = from; i < to; ++i) {
        std::string& path = (*leaves)[i].path;
        if (path.empty()) path = seg;
        else if (path[0] == '[') path = seg + path;
        else path = seg + "." + path;
    }
}

// Notes what a leaf's value can't give back. Defined below, next to the encoder.
void RecordLeaf(const Pattern& p, uint32_t site, const uint8_t* start, size_t n, const Value& v, Scope& scope);
void RecordGap(const Pattern& p, uint32_t site, const uint8_t* start, size_t n, Scope& scope);
void RecordOpt(uint32_t site, const Value& v, Scope& scope);
void RecordPad(uint32_t site, const uint8_t* start, size_t n, Scope& scope);
uint32_t RecSite(Scope& scope);
struct RecMark {
    size_t events = 0;
    uint32_t site = 0;
};
RecMark RecordMark(Scope& scope);
void RecordRollback(Scope& scope, RecMark m);
void RecordPeekFloat(uint32_t site, Scope& scope);

thread_local std::vector<UnknownLayout>* g_unknownLayouts = nullptr;

// The arm a union takes for a selector value: an exact key, else a "lo..hi" range, else the default.
const Pattern* PickCase(const Pattern& p, const Value& on) {
    auto it = p.cases.find(on.LookupKey());
    if (it != p.cases.end()) return it->second.get();
    int64_t i;
    if (!p.ranges.empty() && on.kind() != Value::Kind::String && on.ToInt(&i)) {
        for (const auto& [lo, hi, arm] : p.ranges)
            if (i >= lo && i <= hi) return arm.get();
    }
    return p.deflt.get();
}

// A packed integer without an id of its own: its members join the enclosing structure.
bool Spliced(const std::pair<std::shared_ptr<const Pattern>, std::optional<std::string>>& item) {
    return item.first->type == PType::Packed && !item.second;
}

std::optional<Value> ExecNode(const Pattern& p, Cursor& cur, Scope& scope);

// A value as stored (CollectSubrecord): the number behind an enum, a FormID, flags or a "Default" float.
NodeHit StoredValue(const Pattern& p, const uint8_t* at, size_t n, Value decoded) {
    NodeHit h;
    h.node = &p;
    auto readUint = [&](size_t k) {
        uint32_t x = 0;
        for (size_t i = 0; i < k && i < n; ++i) x |= uint32_t(at[i]) << (8 * i);
        return x;
    };
    if (p.type == PType::Bitfield || p.type == PType::Packed) {
        h.value = Value::Int(readUint(static_cast<size_t>(p.size)));
        return h;
    }
    if (p.type != PType::Prim) {
        h.value = std::move(decoded);
        return h;
    }
    switch (p.prim) {
        case Prim::Formid:
            h.value = Value::Int(readUint(4));
            h.formId = true;
            break;
        case Prim::EnumU8: h.value = Value::Int(readUint(1)); break;
        case Prim::EnumU16: h.value = Value::Int(readUint(2)); break;
        case Prim::EnumU32: h.value = Value::Int(readUint(4)); break;
        case Prim::HexU8: h.value = Value::Int(readUint(1)); break;
        case Prim::Bool:
        case Prim::Bool32:
            h.value = decoded.kind() == Value::Kind::Bool ? Value::Int(decoded.AsBool() ? 1 : 0) : std::move(decoded);
            break;
        case Prim::FloatDefault:
        case Prim::FloatDefaultRad2Deg:
            h.value = decoded.IsString() ? Value::Float(3.4028234663852886e+38) : std::move(decoded);
            h.f32 = p.prim == Prim::FloatDefault;
            break;
        case Prim::F32:
            h.value = std::move(decoded);
            h.f32 = true;
            break;
        default: h.value = std::move(decoded); break;
    }
    return h;
}

// nullopt = a skip, which an enclosing seq drops. With CollectSubrecord's set, also reports the wanted nodes.
std::optional<Value> Exec(const Pattern& p, Cursor& cur, Scope& scope) {
    if (!scope.want) return ExecNode(p, cur, scope);
    const size_t start = cur.pos;
    std::optional<Value> r = ExecNode(p, cur, scope);
    if (p.type == PType::Packed) {
        // Members are not executed on their own: their values come from the integer.
        uint32_t raw = 0;
        for (size_t i = 0; i < static_cast<size_t>(p.size) && start + i < cur.pos; ++i) raw |= uint32_t(cur.data[start + i]) << (8 * i);
        for (const auto& [member, id] : p.items)
            if (scope.want->count(member.get())) scope.hits->push_back(NodeHit{member.get(), MemberValue(*member, raw), false, false});
    }
    if (r && scope.want->count(&p)) scope.hits->push_back(StoredValue(p, cur.data + start, cur.pos - start, *r));
    return r;
}

std::optional<Value> ExecNode(const Pattern& p, Cursor& cur, Scope& scope) {
    // A structure that applies its members' display transforms itself (after reading all of them, so a
    // condition tests a sibling's stored value) sets this for the member it is about to read.
    const bool deferred = scope.deferDisplay;
    scope.deferDisplay = false;
    switch (p.type) {
        case PType::Prim: {
            size_t start = cur.pos;
            const uint32_t site = scope.rec ? RecSite(scope) : 0;
            Value v = ExecPrim(p, cur, scope);
            if (scope.trace) scope.trace->push_back({"", start, cur.pos - start, &p, v, p.bindAs.has_value()});
            if (scope.rec) RecordLeaf(p, site, cur.data + start, cur.pos - start, v, scope);
            if (scope.display() && !deferred && !p.dispSteps.empty() && p.dispIfField.empty()) {
                Value shown;
                if (DisplayNumber(p, v, &shown)) v = std::move(shown);
            }
            return v;
        }

        case PType::Seq: {
            std::vector<Value> results;
            std::vector<std::optional<std::string>> ids;
            std::vector<size_t> pos;              // the "_n" a result without an id is named by
            std::vector<const Pattern*> leafOf;   // the leaf behind each result (displays), or null
            bool labeled = false;
            size_t next = 0;
            std::vector<std::pair<size_t, size_t>> ranges;  // leaves each result reported
            const bool display = scope.display();
            for (const auto& item : p.items) {
                size_t mark = scope.trace ? scope.trace->size() : 0;
                const bool direct = item.first->type == PType::Prim || Spliced(item);
                scope.deferDisplay = display && direct;  // applied below, from stored values
                std::optional<Value> r = Exec(*item.first, cur, scope);
                scope.deferDisplay = false;
                if (!r) continue;
                if (Spliced(item) && r->kind() == Value::Kind::Map) {
                    // The members' leaves already have their paths at this level.
                    for (size_t k = 0; k < r->Members().size(); ++k) {
                        results.push_back(r->Members()[k].second);
                        ids.push_back(r->Members()[k].first);
                        pos.push_back(next);
                        leafOf.push_back(k < item.first->items.size() ? item.first->items[k].first.get() : nullptr);
                        if (scope.trace) ranges.emplace_back(scope.trace->size(), scope.trace->size());
                    }
                    next += item.first->items.size();  // the same whether its unnamed bits are set or not
                    labeled = true;
                    continue;
                }
                results.push_back(std::move(*r));
                ids.push_back(item.second);
                pos.push_back(next++);
                leafOf.push_back(direct ? item.first.get() : nullptr);
                if (item.second) labeled = true;
                if (scope.trace) ranges.emplace_back(mark, scope.trace->size());
            }
            if (scope.trace && (labeled || !p.unwrap || results.size() != 1)) {
                for (size_t i = 0; i < ranges.size(); ++i) {
                    std::string seg = labeled ? (ids[i] ? *ids[i] : "_" + std::to_string(pos[i])) : "[" + std::to_string(i) + "]";
                    PrefixLeaves(scope.trace, ranges[i].first, ranges[i].second, seg);
                }
            }
            if (display) {
                // Every direct member's transform, applied once the structure is read: a condition ("x2
                // if:type=1,3") tests the sibling's stored value, which may come after the leaf.
                const std::vector<Value> stored = results;
                for (size_t i = 0; i < results.size(); ++i) {
                    const Pattern* lp = leafOf[i];
                    if (!lp || lp->dispSteps.empty()) continue;
                    if (!lp->dispIfField.empty()) {
                        const Value* sib = nullptr;
                        for (size_t k = 0; k < stored.size(); ++k)
                            if (ids[k] && *ids[k] == lp->dispIfField) sib = &stored[k];
                        int64_t sv;
                        if (!sib || sib->kind() == Value::Kind::Float || !sib->ToInt(&sv) ||
                            std::find(lp->dispIf.begin(), lp->dispIf.end(), sv) == lp->dispIf.end()) {
                            continue;
                        }
                    }
                    Value shown;
                    if (DisplayNumber(*lp, stored[i], &shown)) results[i] = std::move(shown);
                }
            }
            if (labeled) {
                Value m = Value::Map();
                for (size_t i = 0; i < results.size(); ++i) {
                    m.Set(ids[i] ? *ids[i] : "_" + std::to_string(pos[i]), std::move(results[i]));
                }
                return m;
            }
            if (p.unwrap && results.size() == 1) return std::move(results[0]);
            return Value::List(std::move(results));
        }

        case PType::Repeat: {
            std::optional<int64_t> count;
            if (p.nPfx) {
                size_t start = cur.pos;
                count = cur.ReadUint(p.nPfx);
                // Not part of the decoded value, but an edit of the list must know it.
                if (scope.trace) scope.trace->push_back({"#count", start, cur.pos - start, nullptr, Value::Int(*count), true});
            } else if (p.n) count = ResolveCount(*p.n, scope, cur, "repeat");
            std::vector<Value> items;
            if (count) {
                // The count comes from the data. Far more items than bytes
                // left means damaged data (an element that reads nothing would
                // otherwise repeat billions of times).
                if (*count > static_cast<int64_t>(cur.Remaining()) + 1024) {
                    throw PatternError(false, "repeat: count " + std::to_string(*count) + " exceeds the data");
                }
                for (int64_t k = 0; k < *count; ++k) {
                    scope.Push();
                    std::optional<Value> v;
                    size_t mark = scope.trace ? scope.trace->size() : 0;
                    try {
                        v = Exec(*p.body, cur, scope);
                    } catch (...) {
                        scope.Pop();
                        throw;
                    }
                    scope.Pop();
                    if (scope.trace) PrefixLeaves(scope.trace, mark, scope.trace->size(), "[" + std::to_string(k) + "]");
                    items.push_back(v ? std::move(*v) : Value());
                }
            } else {
                // Until the window ends; a short final element ends the list
                // (rolled back), it is not an error.
                while (!cur.AtEnd()) {
                    size_t start = cur.pos;
                    scope.Push();
                    std::optional<Value> v;
                    size_t mark = scope.trace ? scope.trace->size() : 0;
                    const RecMark recMark = scope.rec ? RecordMark(scope) : RecMark{};
                    try {
                        v = Exec(*p.body, cur, scope);
                    } catch (const PatternError& e) {
                        scope.Pop();
                        if (!e.overread()) throw;
                        cur.pos = start;
                        if (scope.trace) scope.trace->resize(mark);  // rolled back
                        if (scope.rec) RecordRollback(scope, recMark);
                        break;
                    }
                    scope.Pop();
                    if (scope.trace) {
                        PrefixLeaves(scope.trace, mark, scope.trace->size(), "[" + std::to_string(items.size()) + "]");
                    }
                    items.push_back(v ? std::move(*v) : Value());
                    if (cur.pos == start) break;
                }
            }
            return Value::List(std::move(items));
        }

        case PType::Union: {
            const bool peekUnion = p.on.rfind("$_peek", 0) == 0;
            const uint32_t peekSite = (scope.rec && peekUnion) ? RecSite(scope) : 0;
            Value on = scope.Resolve(Value::Str(p.on), cur);
            if (p.mask) {
                int64_t i;
                if (!on.ToInt(&i)) BadShape("union 'mask' on a value that is not an integer");
                on = Value::Int(i & *p.mask);
            }
            const Pattern* c = PickCase(p, on);
            if (!c) BadShape("union: no case for key " + on.LookupKey());
            if (c == p.deflt.get() && p.rawFallback && g_unknownLayouts) {
                UnknownLayout u;
                u.pattern = &p;
                u.selector = p.on;
                for (const auto& kv : p.cases) u.cases.push_back(kv.first);
                for (const auto& r : p.ranges) u.cases.push_back(std::to_string(std::get<0>(r)) + ".." + std::to_string(std::get<1>(r)));
                bool seen = false;
                for (const UnknownLayout& o : *g_unknownLayouts) seen = seen || o.pattern == &p;
                if (!seen) g_unknownLayouts->push_back(std::move(u));
            }
            if (scope.rec && peekUnion && c->type == PType::Prim && c->prim == Prim::F32 &&
                cur.Remaining() >= 4) {
                // A whole number read as a float: in a column it's the same as
                // an integer, and a rebuild would pick the integer arm.
                float f;
                memcpy(&f, cur.data + cur.pos, 4);
                if (std::isfinite(f) && std::trunc(f) == f) RecordPeekFloat(peekSite, scope);
            }
            return Exec(*c, cur, scope);
        }

        case PType::Opt: {
            const uint32_t site = scope.rec ? RecSite(scope) : 0;
            if (cur.AtEnd()) return Value();
            std::optional<Value> r = Exec(*p.body, cur, scope);
            if (scope.rec) RecordOpt(site, r ? *r : Value(), scope);
            return r;
        }

        case PType::Skip: {
            const uint32_t site = scope.rec ? RecSite(scope) : 0;
            int64_t n = ResolveCount(*p.n, scope, cur, "skip");
            if (n > 0) {
                const uint8_t* b = cur.Read(static_cast<size_t>(n));
                if (scope.rec) RecordGap(p, site, b, static_cast<size_t>(n), scope);
            }
            return std::nullopt;
        }

        case PType::Bytes: {
            if (scope.rec) RecSite(scope);
            size_t n = p.n ? static_cast<size_t>(ResolveCount(*p.n, scope, cur, "bytes")) : cur.Remaining();
            size_t start = cur.pos;
            const uint8_t* b = cur.Read(n);
            Value v = Value::Str(HexBytes(b, n));
            if (scope.trace) scope.trace->push_back({"", start, n, &p, v, false});
            return v;
        }

        case PType::Window: {
            size_t len;
            if (p.nPfx) len = cur.ReadUint(p.nPfx);
            else if (p.n) len = static_cast<size_t>(ResolveCount(*p.n, scope, cur, "window"));
            else BadShape("window: need 'n' or 'n_pfx'");
            size_t subEnd = cur.pos + len;
            if (subEnd > cur.end) BadShape("window: subwindow extends past parent end");
            size_t savedEnd = cur.end;
            cur.end = subEnd;
            std::optional<Value> r;
            const size_t winStart = cur.pos, traced = scope.trace ? scope.trace->size() : 0;
            try {
                r = Exec(*p.body, cur, scope);  // parent scope, no push
            } catch (...) {
                cur.end = savedEnd;
                cur.pos = subEnd;
                throw;
            }
            if (scope.rec) {
                const uint32_t site = RecSite(scope);  // after the body: events stay in ordinal order
                if (cur.pos < subEnd) RecordPad(site, cur.data + cur.pos, subEnd - cur.pos, scope);
            }
            // A window holding one value (a path in a fixed-length slot): the value owns the whole window.
            if (scope.trace && scope.trace->size() == traced + 1 && (*scope.trace)[traced].offset == winStart &&
                (*scope.trace)[traced].pattern == p.body.get()) {
                (*scope.trace)[traced].slot = subEnd - winStart;
            }
            cur.end = savedEnd;
            cur.pos = subEnd;  // always skip the whole window
            return r ? std::move(*r) : Value();
        }

        case PType::Bitfield: {
            size_t start = cur.pos;
            const uint32_t site = scope.rec ? RecSite(scope) : 0;
            uint32_t raw = cur.ReadUint(p.size);
            std::vector<Value> flags;
            for (const auto& [bit, name] : p.bits) {
                if (bit < 32 && (raw & (1u << bit))) flags.push_back(Value::Str(name));
            }
            if (p.bindAs) scope.Bind(*p.bindAs, Value::Int(raw));
            Value v = Value::List(std::move(flags));
            if (scope.trace) scope.trace->push_back({"", start, cur.pos - start, &p, v, p.bindAs.has_value()});
            if (scope.rec) RecordLeaf(p, site, cur.data + start, cur.pos - start, v, scope);
            return v;
        }

        case PType::Packed: {
            size_t start = cur.pos;
            const uint32_t site = scope.rec ? RecSite(scope) : 0;
            uint32_t raw = cur.ReadUint(p.size);
            if (p.bindAs) scope.Bind(*p.bindAs, Value::Int(raw));
            Value m = Value::Map();
            for (const auto& [member, id] : p.items) {
                Value v = MemberValue(*member, raw);
                if (member->bindAs) scope.Bind(*member->bindAs, v);
                // Each member's leaf covers the whole integer: an edit rewrites the integer, keeping the other bits.
                if (scope.trace) {
                    scope.trace->push_back({*id, start, cur.pos - start, member.get(), v,
                                            p.bindAs.has_value() || member->bindAs.has_value()});
                }
                m.Set(*id, std::move(v));
            }
            // Bits no member names are part of the value whenever they are set: a comparison of two values (ITM,
            // conflicts, diff) must see every byte.
            const uint32_t rest = Unnamed(p, raw);
            if (rest) m.Set(kUnnamedBits, Value::Int(rest));
            // A leaf even when they are 0 (and so not in the value): skqe-w can set them, and an edit that clears
            // or sets them keeps the subrecord's list of leaves.
            if (scope.trace && p.rest) {
                scope.trace->push_back({kUnnamedBits, start, cur.pos - start, p.rest.get(), Value::Int(rest), false});
            }
            if (scope.rec) RecordLeaf(p, site, cur.data + start, cur.pos - start, m, scope);
            if (scope.display() && !deferred) {
                for (const auto& [member, id] : p.items) {
                    if (member->dispSteps.empty() || !member->dispIfField.empty()) continue;
                    Value shown;
                    if (Value* v = m.FindMutable(*id); v && DisplayNumber(*member, *v, &shown)) *v = std::move(shown);
                }
            }
            return m;
        }
    }
    return Value();
}

}  // namespace

std::shared_ptr<const Pattern> CompilePattern(const Value& json) { return Compile(json); }

Value DecodeSubrecord(const Pattern& pattern, const uint8_t* data, size_t size, const DecodeContext& ctx) {
    Cursor cur{data, 0, size};
    Scope scope(ctx);
    std::optional<Value> v = Exec(pattern, cur, scope);
    return v ? std::move(*v) : Value();
}

Value CollectSubrecord(const Pattern& pattern, const uint8_t* data, size_t size, const DecodeContext& ctx,
                       const std::unordered_set<const Pattern*>& want, std::vector<NodeHit>* hits) {
    Cursor cur{data, 0, size};
    Scope scope(ctx);
    scope.want = &want;
    scope.hits = hits;
    std::optional<Value> v = Exec(pattern, cur, scope);
    return v ? std::move(*v) : Value();
}

namespace {

struct PathTok {
    std::string name;  // "", seq, repeat, opt, default, case*, caseN, #count
    std::optional<size_t> index;
};

std::vector<PathTok> PathTokens(const std::string& path) {
    std::vector<PathTok> out;
    size_t p = 0;
    while (p <= path.size()) {
        size_t q = path.find('/', p);
        if (q == std::string::npos) q = path.size();
        std::string part = path.substr(p, q - p);
        p = q + 1;
        bool count = false;
        if (part.size() >= 6 && part.compare(part.size() - 6, 6, "#count") == 0) {
            count = true;
            part.resize(part.size() - 6);
        }
        size_t i = 0;
        while (i < part.size()) {
            PathTok t;
            size_t j = i;
            while (j < part.size() && part[j] != '[') ++j;
            t.name = part.substr(i, j - i);
            i = j;
            if (i < part.size() && part[i] == '[') {
                size_t e = part.find(']', i);
                if (e == std::string::npos) break;
                t.index = static_cast<size_t>(std::strtoull(part.c_str() + i + 1, nullptr, 10));
                i = e + 1;
            }
            out.push_back(t);
        }
        if (count) out.push_back({"#count", std::nullopt});
        if (q == path.size()) break;
    }
    return out;
}

void FindId(const Pattern& p, const std::string& id, std::vector<PathTarget>* out, int depth) {
    if (depth > 64) return;
    switch (p.type) {
        case PType::Seq:
        case PType::Packed:
            for (const auto& [item, iid] : p.items) {
                if ((iid && *iid == id) || (!iid && item->bindAs && *item->bindAs == id)) out->push_back({item.get(), false});
                else FindId(*item, id, out, depth + 1);
            }
            break;
        case PType::Union:
            for (const auto& kv : p.cases) FindId(*kv.second, id, out, depth + 1);
            for (const auto& r : p.ranges) FindId(*std::get<2>(r), id, out, depth + 1);
            if (p.deflt) FindId(*p.deflt, id, out, depth + 1);
            break;
        case PType::Repeat:
        case PType::Opt:
        case PType::Window:
            if (p.body) FindId(*p.body, id, out, depth + 1);
            break;
        default: break;
    }
}

// The arm a case key names: the exact key, else a "lo..hi" range holding it.
const Pattern* ArmOfKey(const Pattern& p, const std::string& key) {
    if (auto it = p.cases.find(key); it != p.cases.end()) return it->second.get();
    char* end = nullptr;
    long long k = std::strtoll(key.c_str(), &end, 10);
    if (key.empty() || !end || *end != 0) return nullptr;
    for (const auto& [lo, hi, arm] : p.ranges)
        if (k >= lo && k <= hi) return arm.get();
    return nullptr;
}

void WalkPath(const Pattern& p, const std::vector<PathTok>& toks, const std::string& id, std::vector<PathTarget>* out, int depth,
              const std::string& rt = "", std::vector<std::string>* selectors = nullptr) {
    if (depth > 64) return;
    auto rest = [&](size_t from, std::optional<size_t> idx) {
        std::vector<PathTok> r;
        if (idx) r.push_back({"", idx});
        r.insert(r.end(), toks.begin() + static_cast<std::ptrdiff_t>(from), toks.end());
        return r;
    };
    const PathTok* t = toks.empty() ? nullptr : &toks[0];
    switch (p.type) {
        case PType::Opt:
            if (t && t->name == "opt") WalkPath(*p.body, rest(1, t->index), id, out, depth + 1, rt, selectors);
            else WalkPath(*p.body, toks, id, out, depth + 1, rt, selectors);
            return;
        case PType::Window: WalkPath(*p.body, toks, id, out, depth + 1, rt, selectors); return;
        case PType::Union: {
            std::vector<const Pattern*> arms;
            bool consumed = false;
            if (t && t->name == "default") {
                if (p.deflt) arms.push_back(p.deflt.get());
                consumed = true;
            } else if (t && t->name == "case*") {
                for (const auto& kv : p.cases) arms.push_back(kv.second.get());
                for (const auto& r : p.ranges) arms.push_back(std::get<2>(r).get());
                consumed = true;
            } else if (t && t->name.size() > 6 && t->name.compare(0, 5, "case(") == 0 && t->name.back() == ')') {
                // case(a|b|c): those arms
                const std::string list = t->name.substr(5, t->name.size() - 6);
                for (size_t q = 0; q <= list.size();) {
                    size_t bar = list.find('|', q);
                    if (bar == std::string::npos) bar = list.size();
                    if (const Pattern* arm = ArmOfKey(p, list.substr(q, bar - q))) arms.push_back(arm);
                    q = bar + 1;
                }
                std::sort(arms.begin(), arms.end());
                arms.erase(std::unique(arms.begin(), arms.end()), arms.end());
                consumed = true;
            } else if (t && t->name.size() > 4 && t->name.compare(0, 4, "case") == 0) {
                if (const Pattern* arm = ArmOfKey(p, t->name.substr(4))) arms.push_back(arm);
                consumed = true;
            } else {
                for (const auto& kv : p.cases) arms.push_back(kv.second.get());
                for (const auto& r : p.ranges) arms.push_back(std::get<2>(r).get());
                if (p.deflt) arms.push_back(p.deflt.get());
            }
            if (!rt.empty() && p.on == "$@RT") {
                // Only the record type's own arm can be taken.
                const Pattern* own = ArmOfKey(p, rt);
                if (!own) own = p.deflt.get();
                std::vector<const Pattern*> keep;
                for (const Pattern* a : arms)
                    if (a == own) keep.push_back(a);
                arms = keep;
            }
            // The union's selector, when the path names its arms (the default arm takes every unnamed key: not recorded).
            if (selectors && consumed && t->name != "default" && t->name != "case*") selectors->push_back(p.on);
            const std::vector<PathTok> next = consumed ? rest(1, t->index) : toks;
            for (const Pattern* a : arms) WalkPath(*a, next, id, out, depth + 1, rt, selectors);
            return;
        }
        case PType::Repeat:
            if (t && t->name == "#count") {
                out->push_back({&p, true});
                return;
            }
            if (t && t->name == "repeat") WalkPath(*p.body, rest(1, t->index), id, out, depth + 1, rt, selectors);
            else WalkPath(*p.body, toks, id, out, depth + 1, rt, selectors);
            return;
        case PType::Seq:
        case PType::Packed:
            if (t && (t->name.empty() || t->name == "seq") && t->index) {
                if (*t->index >= p.items.size()) return;
                const auto& item = p.items[*t->index];
                // The path ends on a member with an id of its own that is not the rule's: the layout has moved
                // (unless the rule's id names something inside it).
                if (toks.size() == 1 && !id.empty() && item.second && *item.second != id) {
                    std::vector<PathTarget> inside;
                    FindId(*item.first, id, &inside, depth + 1);
                    if (inside.empty()) return;
                }
                WalkPath(*item.first, rest(1, std::nullopt), id, out, depth + 1, rt, selectors);
                return;
            }
            if (t) return;  // a token that names no part of a seq
            if (!id.empty()) {
                const size_t before = out->size();
                FindId(p, id, out, depth);
                if (out->size() == before) out->push_back({&p, false});  // the id names this structure itself
                return;
            }
            out->push_back({&p, false});
            return;
        default:
            // A leaf: the path ends here (a leaf's own "[0]" too).
            if (toks.empty() || (toks.size() == 1 && toks[0].name.empty() && toks[0].index == 0u)) out->push_back({&p, false});
            return;
    }
}

}  // namespace

namespace {
// The id of the member that binds `var` ("as") anywhere in the pattern, or "".
std::string BinderId(const Pattern& p, const std::string& var, int depth) {
    if (depth > 64) return "";
    for (const auto& [item, iid] : p.items) {
        if (item->bindAs && *item->bindAs == var && iid) return *iid;
        std::string r = BinderId(*item, var, depth + 1);
        if (!r.empty()) return r;
    }
    if (p.body) return BinderId(*p.body, var, depth + 1);
    for (const auto& kv : p.cases) {
        std::string r = BinderId(*kv.second, var, depth + 1);
        if (!r.empty()) return r;
    }
    return p.deflt ? BinderId(*p.deflt, var, depth + 1) : "";
}
}  // namespace

std::vector<std::string> PathArmSelectors(const Pattern& root, const std::string& path) {
    std::vector<std::string> on, ids;
    std::vector<PathTarget> ignored;
    WalkPath(root, PathTokens(path), "", &ignored, 0, "", &on);
    for (const std::string& v : on) {
        if (v.size() < 2 || v[0] != '$') continue;
        std::string id = BinderId(root, v.substr(1), 0);
        if (!id.empty() && std::find(ids.begin(), ids.end(), id) == ids.end()) ids.push_back(id);
    }
    return ids;
}

std::vector<PathTarget> ResolvePatternPath(const Pattern& root, const std::string& path, const std::string& id, bool whole, bool* byId,
                                           const std::string& rt) {
    std::vector<PathTarget> out;
    if (byId) *byId = false;
    if (whole && path.empty() && id.empty()) {
        out.push_back({&root, false});
        return out;
    }
    WalkPath(root, PathTokens(path), id, &out, 0, rt);
    if (out.empty() && !rt.empty()) {
        std::vector<PathTarget> anyType;
        WalkPath(root, PathTokens(path), id, &anyType, 0);
        if (!anyType.empty()) return out;  // the path fits, but only through another record type's arm
    }
    if (out.empty() && !id.empty()) {
        // The path no longer fits the pattern (the catalog's layout changed): the member by its id, when one
        // member has it (or, for a path through any arm, every arm's member of that id).
        std::vector<PathTarget> found;
        FindId(root, id, &found, 0);
        if (found.size() == 1 || (!found.empty() && path.find("case") != std::string::npos)) {
            out = found;
            if (byId) *byId = true;
        }
    }
    std::vector<PathTarget> uniq;
    for (const auto& t : out) {
        bool seen = false;
        for (const auto& u : uniq) seen = seen || (u.node == t.node && u.count == t.count);
        if (!seen) uniq.push_back(t);
    }
    return uniq;
}

Value TraceSubrecord(const Pattern& pattern, const uint8_t* data, size_t size, const DecodeContext& ctx,
                     std::vector<TraceLeaf>* leaves) {
    Cursor cur{data, 0, size};
    Scope scope(ctx);
    scope.trace = leaves;
    std::optional<Value> v = Exec(pattern, cur, scope);
    return v ? std::move(*v) : Value();
}

UnknownLayoutScope::UnknownLayoutScope(std::vector<UnknownLayout>* sink) : previous_(g_unknownLayouts) { g_unknownLayouts = sink; }
UnknownLayoutScope::~UnknownLayoutScope() { g_unknownLayouts = previous_; }

// ---- encoding one leaf -------------------------------------------------------

namespace {

bool Fail(std::string* err, std::string why) {
    *err = std::move(why);
    return false;
}

bool EqualsNoCase(const std::string& a, const std::string& b) {
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) {
               return std::tolower(static_cast<unsigned char>(x)) == std::tolower(static_cast<unsigned char>(y));
           });
}

bool ToDouble(const Value& v, double* out) {
    switch (v.kind()) {
        case Value::Kind::Int: *out = static_cast<double>(v.AsInt()); return true;
        case Value::Kind::Float: *out = v.AsFloat(); return true;
        case Value::Kind::Bool: *out = v.AsBool() ? 1 : 0; return true;
        case Value::Kind::String: {
            char* end = nullptr;
            const std::string& s = v.AsString();
            double d = strtod(s.c_str(), &end);
            if (s.empty() || *end) return false;
            *out = d;
            return true;
        }
        default: return false;
    }
}

bool ToInteger(const Value& v, int64_t* out) {
    if (v.ToInt(out)) return true;
    if (v.IsString()) {
        const std::string& s = v.AsString();
        char* end = nullptr;
        long long i = strtoll(s.c_str(), &end, 0);  // decimal or 0x...
        if (s.empty() || *end) return false;
        *out = i;
        return true;
    }
    return false;
}

void PutLE(uint64_t v, int width, std::vector<uint8_t>* out) {
    for (int i = 0; i < width; ++i) out->push_back(static_cast<uint8_t>(v >> (8 * i)));
}

bool PutInt(const Value& in, int width, bool isSigned, std::vector<uint8_t>* out, std::string* err) {
    int64_t i;
    if (!ToInteger(in, &i)) return Fail(err, "expected an integer");
    int64_t lo = isSigned ? -(int64_t{1} << (width * 8 - 1)) : 0;
    int64_t hi = isSigned ? (int64_t{1} << (width * 8 - 1)) - 1 : (int64_t{1} << (width * 8)) - 1;
    if (i < lo || i > hi) return Fail(err, std::to_string(i) + " does not fit " + std::to_string(width) + " bytes");
    PutLE(static_cast<uint64_t>(i), width, out);
    return true;
}

bool PutRounded(double d, int width, bool isSigned, std::vector<uint8_t>* out, std::string* err) {
    if (std::isnan(d) || std::isinf(d)) return Fail(err, "not a finite number");
    return PutInt(Value::Int(static_cast<int64_t>(std::llround(d))), width, isSigned, out, err);
}

void PutFloat(double d, std::vector<uint8_t>* out) {
    float f = static_cast<float>(d);
    uint32_t u;
    std::memcpy(&u, &f, 4);
    PutLE(u, 4, out);
}

// UTF-8 -> what a plugin stores: the encoding the old text was in when that
// shows (non-ASCII bytes that are valid UTF-8 stay UTF-8), otherwise
// Windows-1252 when every character has a place there (what the game's English
// text uses), otherwise UTF-8.
std::string TextToFile(const std::string& utf8, const uint8_t* old, size_t oldSize) {
    if (std::all_of(utf8.begin(), utf8.end(), [](char c) { return static_cast<unsigned char>(c) < 0x80; })) return utf8;
    if (old && std::any_of(old, old + oldSize, [](uint8_t b) { return b >= 0x80; }) &&
        IsValidUtf8(old, oldSize)) {
        return utf8;
    }
    std::string out;
    for (size_t i = 0; i < utf8.size();) {
        unsigned char c = static_cast<unsigned char>(utf8[i]);
        size_t n = c < 0x80 ? 1 : c >> 5 == 6 ? 2 : c >> 4 == 14 ? 3 : c >> 3 == 30 ? 4 : 0;
        if (!n || i + n > utf8.size()) return utf8;
        uint32_t cp = n == 1 ? c : n == 2 ? c & 0x1Fu : n == 3 ? c & 0x0Fu : c & 0x07u;
        for (size_t k = 1; k < n; ++k) cp = (cp << 6) | (static_cast<unsigned char>(utf8[i + k]) & 0x3Fu);
        i += n;
        if (cp < 0x80 || (cp >= 0xA0 && cp <= 0xFF)) {
            out.push_back(static_cast<char>(cp));
            continue;
        }
        size_t slot = 32;
        for (size_t k = 0; k < 32; ++k)
            if (kCp1252High[k] == cp) slot = k;
        if (slot == 32) return utf8;
        out.push_back(static_cast<char>(0x80 + slot));
    }
    return out;
}

// The stored text of a field (a length prefix of `prefix` bytes, the text, a NUL when `nul`) when it reads as `utf8`
// (stored as Windows-1252 or UTF-8): setting a field to what it shows keeps its bytes.
bool StoredReads(const std::string& utf8, const uint8_t* cur, size_t curSize, size_t prefix, bool nul, std::string* kept) {
    if (!cur || curSize < prefix) return false;
    size_t len = curSize - prefix;
    if (nul && len > 0 && cur[curSize - 1] == 0) --len;
    const uint8_t* text = cur + prefix;
    if (std::find(text, text + len, uint8_t{0}) != text + len) return false;
    if (prefix) {
        size_t declared = 0;
        for (size_t k = 0; k < prefix; ++k) declared |= static_cast<size_t>(cur[k]) << (8 * k);
        if (declared != len) return false;
    }
    if (TextToUtf8(text, len) != utf8) return false;
    kept->assign(reinterpret_cast<const char*>(text), len);
    return true;
}

// Input text that is no UTF-8 (an ops file saved in an ANSI code page) or holds a NUL is refused, never written as it is.
bool CheckInputText(const std::string& in, std::string* err) {
    if (in.find('\0') != std::string::npos) return Fail(err, "text holds a NUL character, which would end it there");
    if (!IsValidUtf8(reinterpret_cast<const uint8_t*>(in.data()), in.size())) return Fail(err, "not UTF-8 text (save the ops file as UTF-8)");
    return true;
}

bool FromHex(const std::string& s, std::vector<uint8_t>* out) {
    if (s.size() % 2) return false;
    auto nib = [](char c) {
        return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
    };
    for (size_t i = 0; i < s.size(); i += 2) {
        int a = nib(s[i]), b = nib(s[i + 1]);
        if (a < 0 || b < 0) return false;
        out->push_back(static_cast<uint8_t>(a << 4 | b));
    }
    return true;
}

}  // namespace

bool TextTo1252(const std::string& utf8, std::string* out, std::string* why) {
    out->clear();
    for (size_t i = 0; i < utf8.size();) {
        unsigned char c = static_cast<unsigned char>(utf8[i]);
        size_t n = c < 0x80 ? 1 : c >> 5 == 6 ? 2 : c >> 4 == 14 ? 3 : c >> 3 == 30 ? 4 : 0;
        if (!n || i + n > utf8.size()) return Fail(why, "not UTF-8 text (save the ops file as UTF-8)");
        uint32_t cp = n == 1 ? c : n == 2 ? c & 0x1Fu : n == 3 ? c & 0x0Fu : c & 0x07u;
        for (size_t k = 1; k < n; ++k) cp = (cp << 6) | (static_cast<unsigned char>(utf8[i + k]) & 0x3Fu);
        i += n;
        if (cp < 0x80 || (cp >= 0xA0 && cp <= 0xFF)) {
            out->push_back(static_cast<char>(cp));
            continue;
        }
        size_t slot = 32;
        for (size_t k = 0; k < 32; ++k)
            if (kCp1252High[k] == cp && cp != 0x81 && cp != 0x8D && cp != 0x8F && cp != 0x90 && cp != 0x9D) slot = k;
        if (slot == 32) {
            char hex[16];
            snprintf(hex, sizeof(hex), "U+%04X", cp);
            return Fail(why, std::string("a character (") + hex + ") has no Windows-1252 code: this text is read in the system code page, not as UTF-8");
        }
        out->push_back(static_cast<char>(0x80 + slot));
    }
    if (out->find('\0') != std::string::npos) return Fail(why, "text holds a NUL character, which would end it there");
    return true;
}

bool TranslatableZstring(const std::string& rt, const std::string& sig) {
    // The zstring fields xEdit marks translatable (its definitions: TES4 Author and Description, QUST's object window
    // filter); the other zstrings are paths and identifiers. (PERK's EPFD case 6 is an animation variable name: not.)
    return (rt == "TES4" && (sig == "CNAM" || sig == "SNAM")) || (rt == "QUST" && sig == "FLTR");
}

bool EncodeLeaf(const Pattern& p, const Value& in, const uint8_t* cur, size_t curSize, bool localized,
                std::vector<uint8_t>* out, std::string* err, bool utf8Text, bool translatable) {
    out->clear();
    if (in.IsString() && in.AsString().rfind("raw:", 0) == 0) {
        if (!FromHex(in.AsString().substr(4), out)) return Fail(err, "raw: needs hex digits");
        return true;
    }
    // true / false is a bool's value only: never 1 / 0 for a number, flags or a FormID.
    if (in.kind() == Value::Kind::Bool &&
        !(p.type == PType::Prim && (p.prim == Prim::Bool || p.prim == Prim::Bool32 || p.prim == Prim::PackedBool))) {
        return Fail(err, "true / false is only for a bool value; give a number");
    }
    if (p.type == PType::Bytes) {
        if (!in.IsString() || !FromHex(in.AsString(), out)) return Fail(err, "expected hex digits");
        return true;
    }
    if (p.type == PType::Bitfield) {
        uint32_t raw = 0;
        for (size_t i = 0; i < curSize && i < 4; ++i) raw |= static_cast<uint32_t>(cur[i]) << (8 * i);
        auto bitOf = [&p](const std::string& name, uint32_t* bit) {
            for (const auto& b : p.bits) {
                if (b.second == name && b.first < 32) {
                    *bit = 1u << b.first;
                    return true;
                }
            }
            return false;
        };
        auto apply = [&](const Value& list, bool set) {
            for (const auto& n : list.Items()) {
                uint32_t bit = 0;
                if (!n.IsString() || !bitOf(n.AsString(), &bit)) {
                    return Fail(err, "no flag named " + (n.IsString() ? n.AsString() : std::string("?")));
                }
                raw = set ? raw | bit : raw & ~bit;
            }
            return true;
        };
        if (in.kind() == Value::Kind::Map) {  // {"add":[...], "remove":[...]}
            if (const Value* a = in.Find("add"); a && !apply(*a, true)) return false;
            if (const Value* r = in.Find("remove"); r && !apply(*r, false)) return false;
        } else if (in.kind() == Value::Kind::List) {  // the named bits become exactly these; unnamed bits stay
            for (const auto& b : p.bits)
                if (b.first < 32) raw &= ~(1u << b.first);
            if (!apply(in, true)) return false;
        } else {
            int64_t i;
            if (!ToInteger(in, &i)) return Fail(err, "expected flag names or an integer");
            if (i < 0 || i >= (int64_t{1} << (p.size * 8))) return Fail(err, "value does not fit the flags");
            raw = static_cast<uint32_t>(i);
        }
        PutLE(raw, p.size, out);
        return true;
    }
    if (p.type == PType::Packed) {  // the whole integer from {"member": value, ...}; members not given keep their bits
        uint32_t raw = 0;
        for (size_t i = 0; i < curSize && i < 4; ++i) raw |= static_cast<uint32_t>(cur[i]) << (8 * i);
        if (in.kind() != Value::Kind::Map) {
            int64_t i;
            if (!ToInteger(in, &i)) return Fail(err, "expected the members as an object, or an integer");
            if (i < 0 || i >= (int64_t{1} << (p.size * 8))) return Fail(err, "value does not fit " + std::to_string(p.size) + " bytes");
            PutLE(static_cast<uint64_t>(i), p.size, out);
            return true;
        }
        for (const auto& m : in.Members()) {
            if (m.second.IsNull()) continue;  // not given (a database cell that is empty)
            if (m.first == kUnnamedBits) {    // the bits no member names, as they sit in the integer
                int64_t rest;
                if (!ToInteger(m.second, &rest) || rest < 0 || (static_cast<uint64_t>(rest) & ~uint64_t{Unnamed(p, 0xFFFFFFFFu)})) {
                    return Fail(err, std::string(kUnnamedBits) + ": only bits no member names");
                }
                raw = (raw & ~Unnamed(p, 0xFFFFFFFFu)) | static_cast<uint32_t>(rest);
                continue;
            }
            const Pattern* member = nullptr;
            for (const auto& item : p.items)
                if (item.second && *item.second == m.first) member = item.first.get();
            if (!member) return Fail(err, "no member named " + m.first);
            std::vector<uint8_t> word;
            uint8_t curWord[4];
            for (int k = 0; k < 4; ++k) curWord[k] = static_cast<uint8_t>(raw >> (8 * k));
            if (!EncodeLeaf(*member, m.second, curWord, p.size, localized, &word, err)) return Fail(err, m.first + ": " + *err);
            raw = 0;
            for (size_t k = 0; k < word.size(); ++k) raw |= static_cast<uint32_t>(word[k]) << (8 * k);
        }
        PutLE(raw, p.size, out);
        return true;
    }
    if (p.type != PType::Prim) return Fail(err, "not a single value");
    if (p.prim == Prim::PackedRest) {  // the bits no member names, as they sit in the integer; the members' bits stay
        uint32_t raw = 0;
        for (size_t i = 0; i < curSize && i < 4; ++i) raw |= static_cast<uint32_t>(cur[i]) << (8 * i);
        const uint32_t width = p.size >= 4 ? 0xFFFFFFFFu : (1u << (8 * p.size)) - 1;
        const uint32_t free = width & ~p.covered;
        int64_t i;
        if (!ToInteger(in, &i) || i < 0 || (static_cast<uint64_t>(i) & ~uint64_t{free})) {
            return Fail(err, "only bits no member names (mask " + std::to_string(free) + ")");
        }
        PutLE((raw & ~free) | static_cast<uint32_t>(i), p.size, out);
        return true;
    }
    if (p.prim == Prim::PackedUint || p.prim == Prim::PackedInt || p.prim == Prim::PackedBool) {
        // One member: the integer it sits in, with only its bits replaced.
        uint32_t raw = 0;
        for (size_t i = 0; i < curSize && i < 4; ++i) raw |= static_cast<uint32_t>(cur[i]) << (8 * i);
        const uint32_t mask = p.bitWidth >= 32 ? 0xFFFFFFFFu : (1u << p.bitWidth) - 1;
        int64_t i;
        if (p.prim == Prim::PackedBool && in.kind() == Value::Kind::Bool) {
            i = in.AsBool() ? 1 : 0;
        } else if (!ToInteger(in, &i)) {
            return Fail(err, p.prim == Prim::PackedBool ? "expected true / false" : "expected an integer");
        }
        const int64_t lo = p.prim == Prim::PackedInt ? -(int64_t{1} << (p.bitWidth - 1)) : 0;
        const int64_t hi = p.prim == Prim::PackedInt ? (int64_t{1} << (p.bitWidth - 1)) - 1 : static_cast<int64_t>(mask);
        if (i < lo || i > hi) return Fail(err, std::to_string(i) + " does not fit " + std::to_string(p.bitWidth) + " bits");
        raw = (raw & ~(mask << p.bitLo)) | ((static_cast<uint32_t>(i) & mask) << p.bitLo);
        PutLE(raw, p.size, out);
        return true;
    }
    double d = 0;
    auto needNumber = [&]() { return ToDouble(in, &d) || Fail(err, "expected a number"); };
    auto putText = [&](bool zero) {
        if (!in.IsString()) return Fail(err, "expected text");
        std::string t;
        if (!utf8Text) {
            t = TextToFile(in.AsString(), cur, curSize);
        } else if (!CheckInputText(in.AsString(), err)) {
            return false;
        } else if (StoredReads(in.AsString(), cur, curSize, 0, zero, &t)) {
            // the text it already shows: its bytes stay
        } else if (p.prim == Prim::Lstring || translatable) {
            t = in.AsString();  // translatable text: UTF-8
        } else if (!TextTo1252(in.AsString(), &t, err)) {
            return false;  // a path, an identifier or another zstring: Windows-1252, as xEdit writes it
        }
        out->insert(out->end(), t.begin(), t.end());
        if (zero) out->push_back(0);
        return true;
    };
    // Degrees to radians: exact in double, rounded once to float32.
    const auto radians = [](double deg) { return deg * 3.14159265358979323846 / 180.0; };
    switch (p.prim) {
        case Prim::U8: return PutInt(in, 1, false, out, err);
        case Prim::U16: return PutInt(in, 2, false, out, err);
        case Prim::U32: return PutInt(in, 4, false, out, err);
        case Prim::I8: return PutInt(in, 1, true, out, err);
        case Prim::I16: return PutInt(in, 2, true, out, err);
        case Prim::I32: return PutInt(in, 4, true, out, err);
        case Prim::F32:
            if (!needNumber()) return false;
            PutFloat(d, out);
            return true;
        case Prim::FloatRad2Deg:
            if (!needNumber()) return false;
            PutFloat(radians(d), out);
            return true;
        case Prim::FloatDefault:
        case Prim::FloatDefaultRad2Deg:
            if (in.IsString() && in.AsString() == "Default") {
                PutLE(0x7F7FFFFF, 4, out);
                return true;
            }
            if (!needNumber()) return false;
            PutFloat(p.prim == Prim::FloatDefault ? d : radians(d), out);
            return true;
        case Prim::FloatColor255:
            if (!needNumber()) return false;
            PutFloat(d / 255.0, out);
            return true;
        case Prim::Bool:
            if (in.kind() == Value::Kind::Bool) {
                out->push_back(in.AsBool() ? 1 : 0);
                return true;
            }
            return PutInt(in, 1, false, out, err);  // a number is written as it is (what a byte other than 0 / 1 reads as)
        case Prim::Bool32:
            if (in.kind() == Value::Kind::Bool) {
                PutLE(in.AsBool() ? 1 : 0, 4, out);
                return true;
            }
            return PutInt(in, 4, false, out, err);  // a number is written as it is (what a value other than 0 / 1 reads as)
        case Prim::U64: {
            // Decimal digits or 0x and hex digits, as text (what export shows) or a JSON number. A JSON number
            // above 2^53 is not exact once read, so it must come as text.
            uint64_t u = 0;
            if (in.kind() == Value::Kind::Int) {
                if (in.AsInt() < 0) return Fail(err, "a uint64 is not negative");
                u = static_cast<uint64_t>(in.AsInt());
            } else if (in.kind() == Value::Kind::Float) {
                const double f = in.AsFloat();
                if (!(f >= 0) || f != std::floor(f) || f > 9007199254740992.0) {
                    return Fail(err, "a uint64 above 2^53 (or with a fraction) must be given as text, e.g. \"18446744073709551615\"");
                }
                u = static_cast<uint64_t>(f);
            } else if (in.IsString()) {
                const std::string& s = in.AsString();
                const bool hex = s.size() > 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X');
                const size_t from = hex ? 2 : 0;
                if (s.size() == from || s.size() - from > (hex ? 16u : 20u)) return Fail(err, "expected an unsigned integer");
                for (size_t k = from; k < s.size(); ++k) {
                    const char c = s[k];
                    const int d = c >= '0' && c <= '9' ? c - '0' : hex && c >= 'a' && c <= 'f' ? c - 'a' + 10
                                : hex && c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
                    if (d < 0) return Fail(err, "expected an unsigned integer: decimal digits, or 0x and hex digits");
                    const uint64_t base = hex ? 16 : 10;
                    if (u > (UINT64_MAX - static_cast<uint64_t>(d)) / base) return Fail(err, "does not fit 64 bits");
                    u = u * base + static_cast<uint64_t>(d);
                }
            } else {
                return Fail(err, "expected an integer");
            }
            PutLE(u, 8, out);
            return true;
        }
        case Prim::PackedUint:
        case Prim::PackedInt:
        case Prim::PackedBool:
        case Prim::PackedRest:
            return Fail(err, "a packed member");  // handled above
        case Prim::HexU8: return PutInt(in, 1, false, out, err);
        case Prim::EmptyMarker: return true;
        case Prim::Lstring:
            if (!localized) return putText(true);
            if (in.IsString() && in.AsString().rfind("[LSTRING:0x", 0) == 0) {
                PutLE(strtoul(in.AsString().c_str() + 11, nullptr, 16), 4, out);
                return true;
            }
            if (in.IsString() && !ToDouble(in, &d)) return Fail(err, "this plugin is localized: give a string ID, not text");
            return PutInt(in, 4, false, out, err);
        case Prim::Formid:
            if (in.IsString() && in.AsString().size() == 10 && in.AsString()[0] == '[') {
                PutLE(strtoul(in.AsString().c_str() + 1, nullptr, 16), 4, out);
                return true;
            }
            return PutInt(in, 4, false, out, err);
        case Prim::I32Div100: return needNumber() && PutRounded(d * 100, 4, true, out, err);
        case Prim::I16Div100: return needNumber() && PutRounded(d * 100, 2, true, out, err);
        case Prim::U16Div65535: return needNumber() && PutRounded(d * 65535, 2, false, out, err);
        case Prim::U8Div100: return needNumber() && PutRounded(d * 100, 1, false, out, err);
        case Prim::U16Div100: return needNumber() && PutRounded(d * 100, 2, false, out, err);
        case Prim::U32Div100: return needNumber() && PutRounded(d * 100, 4, false, out, err);
        case Prim::F32Div100:
            if (!needNumber()) return false;
            PutFloat(d * 100, out);
            return true;
        case Prim::Fourcc: {
            if (!in.IsString()) return Fail(err, "expected four characters");
            std::string c = in.AsString();
            if (!c.empty() && c.size() != 4) return Fail(err, "expected four characters");
            if (c.find('\0') != std::string::npos) return Fail(err, "text holds a NUL character, which would end it there");
            c.resize(4, '\0');
            out->insert(out->end(), c.begin(), c.end());
            return true;
        }
        case Prim::Scaled: {
            if (!needNumber()) return false;
            double raw = d * (p.scaledDivisor != 0.0 ? p.scaledDivisor : 1.0) + p.scaledOffset;
            const std::string& r = p.scaledRead;
            if (r == "float32") {
                PutFloat(raw, out);
                return true;
            }
            int width = r == "uint8" || r == "int8" ? 1 : r == "uint16" || r == "int16" ? 2 : 4;
            return PutRounded(raw, width, r[0] == 'i', out, err);
        }
        case Prim::ColorRgb:
        case Prim::ColorRgba: {
            size_t n = p.prim == Prim::ColorRgb ? 3 : 4;
            if (in.kind() != Value::Kind::List || in.Items().size() != n) return Fail(err, "expected " + std::to_string(n) + " numbers");
            for (const auto& c : in.Items())
                if (!PutInt(c, 1, false, out, err)) return false;
            return true;
        }
        case Prim::Zstring: return putText(true);
        case Prim::Str8:
        case Prim::Str16:
        case Prim::Str32: {
            if (!in.IsString()) return Fail(err, "expected text");
            int width = p.prim == Prim::Str8 ? 1 : p.prim == Prim::Str16 ? 2 : 4;
            std::string t;
            if (!utf8Text) {
                t = TextToFile(in.AsString(), cur, curSize);
            } else if (!CheckInputText(in.AsString(), err)) {
                return false;
            } else if (StoredReads(in.AsString(), cur, curSize, static_cast<size_t>(width), false, &t)) {
                // the text it already shows: its bytes stay
            } else if (p.vmadString) {
                t = in.AsString();  // a VMAD String property value: UTF-8
            } else if (!TextTo1252(in.AsString(), &t, err)) {
                return false;  // a name, a file name, a 3D name: Windows-1252
            }
            if (width < 4 && t.size() >= (size_t{1} << (width * 8))) return Fail(err, "text too long for its length prefix");
            PutLE(t.size(), width, out);
            out->insert(out->end(), t.begin(), t.end());
            return true;
        }
        case Prim::EnumU8:
        case Prim::EnumU16:
        case Prim::EnumU32: {
            int width = p.prim == Prim::EnumU8 ? 1 : p.prim == Prim::EnumU16 ? 2 : 4;
            if (in.IsString() && p.enumMap) {
                // A name in its own spelling first, then in any case.
                const std::string& name = in.AsString();
                for (const auto& e : *p.enumMap)
                    if (e.second == name) return PutInt(Value::Str(e.first), width, false, out, err);
                std::string match;
                for (const auto& e : *p.enumMap) {
                    if (!EqualsNoCase(e.second, name)) continue;
                    if (!match.empty() && match != e.first) return Fail(err, name + " matches several names here: give the exact case");
                    match = e.first;
                }
                if (!match.empty()) return PutInt(Value::Str(match), width, false, out, err);
                for (const auto& a : p.enumAliases)
                    if (EqualsNoCase(a.first, name)) return PutInt(Value::Int(a.second), width, false, out, err);
                int64_t number;
                if (!ToInteger(in, &number)) {
                    std::vector<std::pair<int64_t, std::string>> names;
                    for (const auto& e : *p.enumMap) names.emplace_back(strtoll(e.first.c_str(), nullptr, 0), e.second);
                    std::sort(names.begin(), names.end());
                    std::string list;
                    for (const auto& n : names) list += (list.empty() ? "" : ", ") + n.second;
                    return Fail(err, "no name " + name + " here; the names are " + list + " (or give a number)");
                }
            }
            return PutInt(in, width, false, out, err);
        }
        case Prim::ValueRef: return Fail(err, "a computed value has no bytes of its own");
    }
    return Fail(err, "unknown type");
}

// ---- what a value can't say, and writing a whole field back -------------------

namespace {

struct Recorder {
    const FormIdCanon* canon = nullptr;
    FieldCapture* out = nullptr;
    uint32_t next = 0;
};

void AddEvent(Recorder* r, uint32_t site, FieldEventKind k, std::string data = {}) {
    r->out->events.push_back({site, k, std::move(data)});
}

std::string Slice(const uint8_t* p, size_t n) { return std::string(reinterpret_cast<const char*>(p), n); }

// After Resolve this reads as nothing, so no column would hold it.
bool ReadsAsNull(const Value& v) {
    switch (v.kind()) {
        case Value::Kind::Null: return true;
        case Value::Kind::String: return v.AsString() == "[00000000]";
        case Value::Kind::Float: return !std::isfinite(v.AsFloat());
        case Value::Kind::List:
            if (v.Items().empty()) return false;
            for (const auto& x : v.Items())
                if (!ReadsAsNull(x)) return false;
            return true;
        case Value::Kind::Map:
            if (v.Members().empty()) return false;
            for (const auto& m : v.Members())
                if (!ReadsAsNull(m.second)) return false;
            return true;
        default: return false;
    }
}

uint32_t RecSite(Scope& scope) { return scope.rec->next++; }

RecMark RecordMark(Scope& scope) { return {scope.rec->out->events.size(), scope.rec->next}; }

void RecordRollback(Scope& scope, RecMark m) {
    scope.rec->out->events.resize(m.events);
    scope.rec->next = m.site;
}

void RecordPeekFloat(uint32_t site, Scope& scope) { AddEvent(scope.rec, site, FieldEventKind::PeekFloat); }

void RecordOpt(uint32_t site, const Value& v, Scope& scope) {
    if (ReadsAsNull(v)) AddEvent(scope.rec, site, FieldEventKind::OptNull);
}

void RecordGap(const Pattern&, uint32_t site, const uint8_t* start, size_t n, Scope& scope) {
    if (std::any_of(start, start + n, [](uint8_t b) { return b != 0; }))
        AddEvent(scope.rec, site, FieldEventKind::Gap, Slice(start, n));
}

void RecordPad(uint32_t site, const uint8_t* start, size_t n, Scope& scope) {
    AddEvent(scope.rec, site, FieldEventKind::WindowPad, Slice(start, n));
}

void RecordLeaf(const Pattern& p, uint32_t site, const uint8_t* start, size_t n, const Value& v, Scope& scope) {
    Recorder* rec = scope.rec;
    if (v.kind() == Value::Kind::Float && !std::isfinite(v.AsFloat())) {
        AddEvent(rec, site, FieldEventKind::LeafRaw, Slice(start, n));
        return;
    }
    if (v.kind() == Value::Kind::Float && v.AsFloat() == 0.0 && std::signbit(v.AsFloat())) {
        if (p.type == PType::Prim && p.prim == Prim::F32) AddEvent(rec, site, FieldEventKind::NegZero);
        else AddEvent(rec, site, FieldEventKind::LeafRaw, Slice(start, n));
        return;
    }
    const Value* loc = scope.Lookup("@Localized");
    const bool localized = loc && loc->kind() == Value::Kind::Bool ? loc->AsBool() : true;
    std::string err;
    std::vector<uint8_t> tmp;
    auto rawMatches = [&] { return tmp.size() == n && (n == 0 || memcmp(tmp.data(), start, n) == 0); };
    if (p.type == PType::Bitfield || p.type == PType::Packed) {  // bits no name or member covers
        if (!EncodeLeaf(p, v, nullptr, 0, localized, &tmp, &err) || !rawMatches())
            AddEvent(rec, site, FieldEventKind::LeafRaw, Slice(start, n));
        return;
    }
    switch (p.prim) {
        case Prim::U8: case Prim::U16: case Prim::U32: case Prim::I8: case Prim::I16: case Prim::I32:
        case Prim::F32: case Prim::EmptyMarker: case Prim::ValueRef: case Prim::ColorRgb: case Prim::ColorRgba:
            return;
        case Prim::Formid: {
            uint32_t stored = 0;
            memcpy(&stored, start, 4);
            if (stored != 0 && !(*rec->canon)(stored)) AddEvent(rec, site, FieldEventKind::LeafRaw, Slice(start, n));
            return;
        }
        case Prim::Lstring:
            if (localized) {
                uint32_t id = 0;
                memcpy(&id, start, 4);
                if (id != 0) AddEvent(rec, site, FieldEventKind::LString, Slice(start, 4));
                return;
            }
            [[fallthrough]];
        case Prim::Zstring:
        case Prim::Str8:
        case Prim::Str16:
        case Prim::Str32: {
            const bool z = p.prim == Prim::Lstring || p.prim == Prim::Zstring;
            size_t prefix = z ? 0 : p.prim == Prim::Str8 ? 1 : p.prim == Prim::Str16 ? 2 : 4;
            const bool hadNul = z && n > 0 && start[n - 1] == 0;
            size_t textLen = n - prefix - (hadNul ? 1 : 0);
            const uint8_t* text = start + prefix;
            std::string canonical = TextToFile(v.AsString(), nullptr, 0);
            const bool sameCanonical = canonical.size() == textLen && memcmp(canonical.data(), text, textLen) == 0;
            const bool sameUtf8 = v.AsString().size() == textLen && memcmp(v.AsString().data(), text, textLen) == 0;
            if (!sameCanonical && !sameUtf8) {
                AddEvent(rec, site, FieldEventKind::LeafRaw, Slice(start, n));
                return;
            }
            if (!sameCanonical) AddEvent(rec, site, FieldEventKind::TextUtf8);
            if (z && !hadNul) AddEvent(rec, site, FieldEventKind::TextNoNul);
            return;
        }
        default:
            break;
    }
    if (!EncodeLeaf(p, v, nullptr, 0, localized, &tmp, &err) || !rawMatches())
        AddEvent(rec, site, FieldEventKind::LeafRaw, Slice(start, n));
}

}  // namespace

Value CaptureSubrecord(const Pattern& pattern, const uint8_t* data, size_t size, const DecodeContext& ctx,
                       const FormIdCanon& canon, FieldCapture* capture) {
    Recorder rec;
    rec.canon = &canon;
    rec.out = capture;
    Cursor cur{data, 0, size};
    Scope scope(ctx);
    scope.rec = &rec;
    std::optional<Value> v = Exec(pattern, cur, scope);
    if (cur.pos < size) capture->tail = Slice(data + cur.pos, size - cur.pos);
    std::stable_sort(capture->events.begin(), capture->events.end(),
                     [](const FieldEvent& a, const FieldEvent& b) { return a.ordinal < b.ordinal; });
    capture->hasSize = pattern.usesRemaining;
    capture->size = static_cast<uint32_t>(size);
    return v ? std::move(*v) : Value();
}

namespace {

struct Encoder {
    const std::vector<FieldEvent>* events;
    size_t next = 0;
    uint32_t site = 0;
    const std::function<bool(int64_t, uint32_t*)>* formKey;
    std::vector<uint8_t>* out;
    bool hasEnd = false;
    size_t end = 0;  // the field's size, or a window's end

    const FieldEvent* Find(uint32_t s, FieldEventKind k) const {
        for (size_t i = next; i < events->size() && (*events)[i].ordinal <= s; ++i)
            if ((*events)[i].ordinal == s && (*events)[i].kind == k) return &(*events)[i];
        return nullptr;
    }
    void Advance(uint32_t s) {
        while (next < events->size() && (*events)[next].ordinal <= s) ++next;
    }
    Cursor CursorNow() const { return Cursor{out->data(), out->size(), hasEnd ? end : out->size()}; }
    void Append(const std::string& b) { out->insert(out->end(), b.begin(), b.end()); }
};

[[noreturn]] void EncFail(const std::string& why) { throw PatternError(false, "encode: " + why); }

bool Encode(const Pattern& p, const Value& v, Encoder& e, Scope& scope);

void EncodePrim(const Pattern& p, const Value& v, Encoder& e, Scope& scope) {
    const uint32_t site = e.site++;
    std::vector<uint8_t>& out = *e.out;
    const size_t start = out.size();
    const Value* loc = scope.Lookup("@Localized");
    const bool localized = loc && loc->kind() == Value::Kind::Bool ? loc->AsBool() : true;
    std::string err;
    std::vector<uint8_t> tmp;
    auto putLeaf = [&](const Value& value) {
        if (!EncodeLeaf(p, value, nullptr, 0, localized, &tmp, &err)) EncFail(err);
        out.insert(out.end(), tmp.begin(), tmp.end());
    };
    auto putText = [&] {
        if (!v.IsString()) EncFail("expected text");
        const bool z = p.prim == Prim::Lstring || p.prim == Prim::Zstring;
        if (e.Find(site, FieldEventKind::TextUtf8)) {
            const std::string& t = v.AsString();
            if (!z) PutLE(t.size(), p.prim == Prim::Str8 ? 1 : p.prim == Prim::Str16 ? 2 : 4, &out);
            out.insert(out.end(), t.begin(), t.end());
            if (z) out.push_back(0);
        } else {
            putLeaf(v);
        }
        if (z && e.Find(site, FieldEventKind::TextNoNul)) out.pop_back();
    };

    if (const FieldEvent* raw = e.Find(site, FieldEventKind::LeafRaw)) {
        e.Append(raw->data);
    } else if (e.Find(site, FieldEventKind::NegZero)) {
        PutLE(0x80000000u, 4, &out);
    } else {
        switch (p.prim) {
            case Prim::EmptyMarker:
            case Prim::ValueRef:
                break;
            case Prim::Lstring:
                if (localized) {
                    if (const FieldEvent* id = e.Find(site, FieldEventKind::LString)) {
                        e.Append(id->data);
                    } else if (v.IsNull() || (v.IsString() && v.AsString().empty())) {
                        PutLE(0, 4, &out);
                    } else {
                        putLeaf(v);  // "[LSTRING:0x...]": no strings file had it
                    }
                } else {
                    putText();
                }
                break;
            case Prim::Zstring:
            case Prim::Str8:
            case Prim::Str16:
            case Prim::Str32:
                putText();
                break;
            case Prim::Formid: {
                uint32_t stored = 0;
                if (v.kind() == Value::Kind::Int) {
                    if (!(*e.formKey)(v.AsInt(), &stored)) EncFail("no such master for a FormID");
                } else if (!v.IsNull()) {
                    EncFail("expected a FormID");
                }
                PutLE(stored, 4, &out);
                break;
            }
            default:
                if (v.IsNull()) EncFail("a value is missing");
                putLeaf(v);
                break;
        }
    }
    e.Advance(site);
    if (p.bindAs) {
        Cursor c{out.data(), start, out.size()};
        ExecPrim(p, c, scope);
    }
}

bool Encode(const Pattern& p, const Value& v, Encoder& e, Scope& scope) {
    std::vector<uint8_t>& out = *e.out;
    switch (p.type) {
        case PType::Prim:
            EncodePrim(p, v, e, scope);
            return true;

        case PType::Seq: {
            bool labeled = false;
            int yielding = 0;
            for (const auto& item : p.items) {
                if (item.second || Spliced(item)) labeled = true;
                if (item.first->type != PType::Skip) ++yielding;
            }
            const bool single = !labeled && p.unwrap && yielding == 1;
            if (!labeled && !single && !v.IsNull() && v.kind() != Value::Kind::List) EncFail("a list was expected");
            if (labeled && !v.IsNull() && v.kind() != Value::Kind::Map) EncFail("an object was expected");
            size_t i = 0;
            static const Value kNull;
            for (const auto& item : p.items) {
                const Value* child = &kNull;
                if (Spliced(item)) {  // its members are this structure's: it picks them out by name
                    Value members = Value::Map();
                    if (v.kind() == Value::Kind::Map) {
                        for (const auto& mi : item.first->items)
                            if (const Value* f = v.Find(*mi.second)) members.Set(*mi.second, *f);
                        if (const Value* f = v.Find(kUnnamedBits)) members.Set(kUnnamedBits, *f);
                    }
                    Encode(*item.first, members, e, scope);
                    i += item.first->items.size();
                    continue;
                }
                if (single) {
                    child = &v;
                } else if (labeled && v.kind() == Value::Kind::Map) {
                    std::string key = item.second ? *item.second : "_" + std::to_string(i);
                    if (const Value* m = v.Find(key)) child = m;
                } else if (!labeled && v.kind() == Value::Kind::List && i < v.Items().size()) {
                    child = &v.Items()[i];
                }
                if (Encode(*item.first, *child, e, scope)) ++i;
            }
            return true;
        }

        case PType::Repeat: {
            static const std::vector<Value> kEmpty;
            if (v.kind() != Value::Kind::List && !v.IsNull()) EncFail("a list was expected");
            const std::vector<Value>& items = v.IsNull() ? kEmpty : v.Items();
            if (p.nPfx) PutLE(items.size(), p.nPfx, &out);
            for (const auto& it : items) {
                scope.Push();
                try {
                    Encode(*p.body, it, e, scope);
                } catch (...) {
                    scope.Pop();
                    throw;
                }
                scope.Pop();
            }
            return true;
        }

        case PType::Union: {
            const bool peek = p.on.rfind("$_peek", 0) == 0;
            if (!peek) {
                Cursor c = e.CursorNow();
                if (p.on == "$_remaining" && !e.hasEnd) EncFail("the field's size is not known");
                Value on = scope.Resolve(Value::Str(p.on), c);
                if (p.mask) {
                    int64_t i;
                    if (!on.ToInt(&i)) EncFail("union mask on a value that is not an integer");
                    on = Value::Int(i & *p.mask);
                }
                const Pattern* arm = PickCase(p, on);
                if (!arm) EncFail("union has no arm for " + on.LookupKey());
                return Encode(*arm, v, e, scope);
            }
            // The decoder read ahead to pick an arm: try each one and keep the
            // one whose bytes pick it.
            const uint32_t peekSite = e.site++;
            const bool floatArm = e.Find(peekSite, FieldEventKind::PeekFloat) != nullptr;
            e.Advance(peekSite);
            const int width = p.on == "$_peek_u8" ? 1 : p.on == "$_peek_u16" ? 2 : 4;
            std::vector<const Pattern*> arms;
            for (const auto& c : p.cases) arms.push_back(c.second.get());
            for (const auto& r : p.ranges) arms.push_back(std::get<2>(r).get());
            if (p.deflt) arms.push_back(p.deflt.get());
            std::string firstFailure;
            const size_t startSize = out.size();
            const size_t startNext = e.next;
            const uint32_t startSite = e.site;
            const auto mark = scope.Mark();
            for (size_t a = 0; a < arms.size(); ++a) {
                bool produced = false, ok = true;
                if (floatArm && !(arms[a]->type == PType::Prim && arms[a]->prim == Prim::F32)) continue;
                try {
                    produced = Encode(*arms[a], v, e, scope);
                } catch (const PatternError& err) {
                    if (firstFailure.empty()) firstFailure = err.what();
                    ok = false;
                }
                if (ok && out.size() >= startSize + width) {
                    Cursor c{out.data(), startSize, out.size()};
                    int64_t got = c.ReadUint(width);
                    if (p.mask) got &= *p.mask;
                    ok = PickCase(p, Value::Int(got)) == arms[a];  // its bytes pick this arm
                }
                if (ok) return produced;
                out.resize(startSize);
                e.next = startNext;
                e.site = startSite;
                scope.Restore(mark);
            }
            EncFail("no arm of a read-ahead union fits: " + firstFailure);
        }

        case PType::Opt: {
            const uint32_t site = e.site++;
            const bool present = e.Find(site, FieldEventKind::OptNull) != nullptr;
            e.Advance(site);
            if (v.IsNull() && !present) return true;
            return Encode(*p.body, v, e, scope);
        }

        case PType::Skip: {
            const uint32_t site = e.site++;
            if (const FieldEvent* gap = e.Find(site, FieldEventKind::Gap)) {
                e.Append(gap->data);
            } else {
                Cursor c = e.CursorNow();
                if (p.n->IsString() && p.n->AsString() == "$_remaining" && !e.hasEnd)
                    EncFail("the field's size is not known");
                int64_t n = ResolveCount(*p.n, scope, c, "skip");
                out.resize(out.size() + static_cast<size_t>(n), 0);
            }
            e.Advance(site);
            return false;
        }

        case PType::Bytes: {
            ++e.site;
            if (v.IsNull()) return true;
            if (!v.IsString()) EncFail("bytes expected");
            std::string err;
            std::vector<uint8_t> tmp;
            if (!EncodeLeaf(p, v, nullptr, 0, true, &tmp, &err)) EncFail(err);
            out.insert(out.end(), tmp.begin(), tmp.end());
            return true;
        }

        case PType::Window: {
            size_t prefixAt = out.size();
            if (p.nPfx) out.resize(out.size() + p.nPfx, 0);
            const size_t bodyStart = out.size();
            size_t target = 0;
            bool fixed = false;
            const bool savedHas = e.hasEnd;
            const size_t savedEnd = e.end;
            if (p.n && !p.nPfx) {
                Cursor c = e.CursorNow();
                target = static_cast<size_t>(ResolveCount(*p.n, scope, c, "window"));
                fixed = true;
                e.hasEnd = true;
                e.end = bodyStart + target;
            } else if (p.nPfx) {
                e.hasEnd = false;
            }
            Encode(*p.body, v, e, scope);
            const uint32_t site = e.site++;
            e.hasEnd = savedHas;
            e.end = savedEnd;
            if (const FieldEvent* pad = e.Find(site, FieldEventKind::WindowPad)) e.Append(pad->data);
            e.Advance(site);
            if (fixed) {
                if (out.size() - bodyStart > target) EncFail("a window's contents outgrew it");
                out.resize(bodyStart + target, 0);
            }
            if (p.nPfx) {
                std::vector<uint8_t> len;
                PutLE(out.size() - bodyStart, p.nPfx, &len);
                memcpy(out.data() + prefixAt, len.data(), len.size());
            }
            return true;
        }

        case PType::Bitfield: {
            const uint32_t site = e.site++;
            size_t start = out.size();
            if (const FieldEvent* raw = e.Find(site, FieldEventKind::LeafRaw)) {
                e.Append(raw->data);
            } else {
                static const Value kNoFlags = Value::List();
                std::string err;
                std::vector<uint8_t> tmp;
                if (!EncodeLeaf(p, v.IsNull() ? kNoFlags : v, nullptr, 0, true, &tmp, &err)) EncFail(err);
                out.insert(out.end(), tmp.begin(), tmp.end());
            }
            e.Advance(site);
            if (p.bindAs) {
                Cursor c{out.data(), start, out.size()};
                scope.Bind(*p.bindAs, Value::Int(c.ReadUint(p.size)));
            }
            return true;
        }

        case PType::Packed: {
            const uint32_t site = e.site++;
            size_t start = out.size();
            if (const FieldEvent* raw = e.Find(site, FieldEventKind::LeafRaw)) {
                e.Append(raw->data);
            } else {
                static const Value kNone = Value::Map();
                std::string err;
                std::vector<uint8_t> tmp;
                if (!EncodeLeaf(p, v.IsNull() ? kNone : v, nullptr, 0, true, &tmp, &err)) EncFail(err);
                out.insert(out.end(), tmp.begin(), tmp.end());
            }
            e.Advance(site);
            Cursor c{out.data(), start, out.size()};
            uint32_t raw = c.ReadUint(p.size);
            if (p.bindAs) scope.Bind(*p.bindAs, Value::Int(raw));
            for (const auto& item : p.items)
                if (item.first->bindAs) scope.Bind(*item.first->bindAs, MemberValue(*item.first, raw));
            return true;
        }
    }
    return true;
}

}  // namespace

bool EncodeSubrecord(const Pattern& pattern, const Value& value, const DecodeContext& ctx,
                     const std::vector<FieldEvent>& events, const std::function<bool(int64_t, uint32_t*)>& formKey,
                     std::optional<uint32_t> size, std::vector<uint8_t>* out, std::string* err) {
    out->clear();
    Encoder e{&events, 0, 0, &formKey, out, size.has_value(), size.value_or(0)};
    Scope scope(ctx);
    try {
        Encode(pattern, value, e, scope);
    } catch (const std::exception& ex) {
        *err = ex.what();
        return false;
    }
    return true;
}

bool LeafIsFormId(const Pattern& p) { return p.type == PType::Prim && p.prim == Prim::Formid; }
bool LeafIsByteRun(const Pattern& p) { return p.type == PType::Bytes; }
bool LeafHasFixedSize(const Pattern& p) {
    if (p.type == PType::Bytes) return p.n && p.n->kind() == Value::Kind::Int;
    if (p.type == PType::Bitfield || p.type == PType::Packed) return true;
    if (p.type != PType::Prim) return false;
    switch (p.prim) {
        case Prim::EmptyMarker:
        case Prim::Lstring:
        case Prim::ValueRef:
        case Prim::Zstring:
        case Prim::Str8:
        case Prim::Str16:
        case Prim::Str32:
            return false;
        default:
            return true;
    }
}
bool IsEnumAlias(const Pattern& p, const Value& in) {
    if (p.type != PType::Prim || p.enumAliases.empty() || !in.IsString()) return false;
    if (p.enumMap)
        for (const auto& e : *p.enumMap)
            if (EqualsNoCase(e.second, in.AsString())) return false;
    for (const auto& a : p.enumAliases)
        if (EqualsNoCase(a.first, in.AsString())) return true;
    return false;
}
std::string LeafDisplay(const Pattern& p) { return p.disp; }
std::string LeafTypeName(const Pattern& p) {
    if (p.type == PType::Bytes) return "bytes";
    if (p.type == PType::Bitfield) return "flags";
    if (p.type == PType::Packed) return "packed";
    if (p.type != PType::Prim) return "structure";
    if (p.prim == Prim::PackedUint) return "packed_uint";
    if (p.prim == Prim::PackedInt) return "packed_int";
    if (p.prim == Prim::PackedBool) return "packed_bool";
    if (p.prim == Prim::PackedRest) return "packed_rest";
    for (const auto& e : PrimNames())
        if (e.second == p.prim && e.first != "float32_disp_rad2deg") return e.first;
    return "?";
}
bool PatternIsLeaf(const Pattern& p) { return p.type == PType::Prim || p.type == PType::Bytes || p.type == PType::Bitfield; }

bool PatternIsFormIdList(const Pattern& p) {
    return p.type == PType::Repeat && !p.n && p.nPfx == 0 && p.body && p.body->type == PType::Prim && p.body->prim == Prim::Formid;
}

LeafFacts FactsOfLeaf(const Pattern& p) {
    LeafFacts f;
    f.type = LeafTypeName(p);
    f.disp = p.disp;
    auto ints = [&f](int width, bool isSigned) {
        f.width = width;
        f.isSigned = isSigned;
        f.hasRange = f.integral = true;
        const double span = std::ldexp(1.0, width * 8);
        f.lo = isSigned ? -span / 2 : 0;
        f.hi = isSigned ? span / 2 - 1 : span - 1;
    };
    auto reals = [&f](int width, double lo, double hi) {
        f.width = width;
        f.isSigned = lo < 0;
        f.hasRange = true;
        f.lo = lo;
        f.hi = hi;
    };
    const double fmax = static_cast<double>(std::numeric_limits<float>::max());
    if (p.type == PType::Bitfield) {
        ints(p.size, false);
        for (const auto& b : p.bits)
            if (b.first < 32) f.flagNames.emplace_back(b.first, b.second);
        return f;
    }
    if (p.type == PType::Bytes) return f;
    if (p.type != PType::Prim) return f;
    switch (p.prim) {
        case Prim::U8: case Prim::HexU8: case Prim::Bool: ints(1, false); break;
        case Prim::U16: ints(2, false); break;
        case Prim::U32: case Prim::Bool32: ints(4, false); break;
        case Prim::I8: ints(1, true); break;
        case Prim::I16: ints(2, true); break;
        case Prim::I32: ints(4, true); break;
        case Prim::U64: f.width = 8; f.hasRange = f.integral = true; f.lo = 0; f.hi = 18446744073709551615.0; break;
        case Prim::EnumU8: ints(1, false); break;
        case Prim::EnumU16: ints(2, false); break;
        case Prim::EnumU32: ints(4, false); break;
        case Prim::F32: case Prim::FloatDefault: reals(4, -fmax, fmax); break;
        // Degrees as given, -360 to 360 (not normalised: stored as the radians of those degrees); a colour channel 0 to 255.
        case Prim::FloatRad2Deg: case Prim::FloatDefaultRad2Deg: reals(4, -360.0, 360.0); break;
        case Prim::FloatColor255: reals(4, 0.0, 255.0); break;
        case Prim::F32Div100: reals(4, -fmax / 100, fmax / 100); break;
        case Prim::I32Div100: reals(4, -2147483648.0 / 100, 2147483647.0 / 100); break;
        case Prim::I16Div100: reals(2, -32768.0 / 100, 32767.0 / 100); break;
        case Prim::U8Div100: reals(1, 0, 255.0 / 100); break;
        case Prim::U16Div100: reals(2, 0, 65535.0 / 100); break;
        case Prim::U32Div100: reals(4, 0, 4294967295.0 / 100); break;
        case Prim::U16Div65535: reals(2, 0, 1); break;
        case Prim::Scaled: {
            const std::string& r = p.scaledRead;
            if (r == "float32") {
                f.width = 4;
                break;
            }
            const int width = r == "uint8" || r == "int8" ? 1 : r == "uint16" || r == "int16" ? 2 : 4;
            const double span = std::ldexp(1.0, width * 8);
            double a = r[0] == 'i' ? -span / 2 : 0, b = r[0] == 'i' ? span / 2 - 1 : span - 1;
            const double div = p.scaledDivisor != 0.0 ? p.scaledDivisor : 1.0;
            a = (a - p.scaledOffset) / div;
            b = (b - p.scaledOffset) / div;
            reals(width, std::min(a, b), std::max(a, b));
            break;
        }
        case Prim::PackedUint:
        case Prim::PackedInt:
        case Prim::PackedBool: {
            f.width = p.size;
            f.bitLo = p.bitLo;
            f.bitWidth = p.bitWidth;
            f.hasRange = f.integral = true;
            const double span = std::ldexp(1.0, p.bitWidth);
            f.isSigned = p.prim == Prim::PackedInt;
            f.lo = f.isSigned ? -span / 2 : 0;
            f.hi = f.isSigned ? span / 2 - 1 : span - 1;
            break;
        }
        case Prim::PackedRest: {
            f.width = p.size;
            const uint32_t width = p.size >= 4 ? 0xFFFFFFFFu : (1u << (8 * p.size)) - 1;
            f.freeBits = width & ~p.covered;
            break;
        }
        case Prim::Formid: case Prim::Lstring: f.width = 4; break;
        case Prim::Fourcc: f.width = 4; break;
        case Prim::ColorRgb: f.width = 3; break;
        case Prim::ColorRgba: f.width = 4; break;
        default: break;
    }
    if (p.enumMap) {
        for (const auto& e : *p.enumMap) f.enumNames.emplace_back(strtoll(e.first.c_str(), nullptr, 0), e.second);
        std::sort(f.enumNames.begin(), f.enumNames.end());
    }
    for (const auto& a : p.enumAliases) f.enumAliases.emplace_back(a.first, a.second);
    return f;
}

namespace {

// false: the pattern is a skip (an enclosing seq drops it, as Exec does).
bool StaticWalk(const Pattern& p, std::vector<std::pair<std::string, const Pattern*>>* out, const std::string& rt) {
    auto prefix = [](std::vector<std::pair<std::string, const Pattern*>>* v, size_t from, const std::string& seg) {
        for (size_t i = from; i < v->size(); ++i) {
            std::string& path = (*v)[i].first;
            if (path.empty()) path = seg;
            else if (path[0] == '[') path = seg + path;
            else path = seg + "." + path;
        }
    };
    switch (p.type) {
        case PType::Prim:
        case PType::Bytes:
        case PType::Bitfield:
            out->emplace_back("", &p);
            return true;
        case PType::Packed:
            for (const auto& mi : p.items) out->emplace_back(*mi.second, mi.first.get());
            if (p.rest) out->emplace_back(kUnnamedBits, p.rest.get());
            return true;
        case PType::Skip: return false;
        case PType::Opt:
        case PType::Window:
            if (!p.body || !StaticWalk(*p.body, out, rt)) return p.type == PType::Window;
            return true;
        case PType::Repeat: {
            size_t mark = out->size();
            if (p.body) StaticWalk(*p.body, out, rt);
            prefix(out, mark, "[n]");
            return true;
        }
        case PType::Union: {
            std::vector<std::pair<std::string, const Pattern*>> all;
            bool any = false;
            auto add = [&](const Pattern& c) {
                std::vector<std::pair<std::string, const Pattern*>> arm;
                if (!StaticWalk(c, &arm, rt)) return;
                any = true;
                // One entry per path and type: arms that hold another kind of value at the same path list it too.
                for (auto& l : arm)
                    if (std::none_of(all.begin(), all.end(), [&](const auto& x) {
                            return x.first == l.first && LeafTypeName(*x.second) == LeafTypeName(*l.second);
                        }))
                        all.push_back(l);
            };
            if (!rt.empty() && p.on == "$@RT") {
                // Only the record type's own arm (or the default) can be taken.
                const Pattern* own = ArmOfKey(p, rt);
                if (!own) own = p.deflt.get();
                if (own) add(*own);
                out->insert(out->end(), all.begin(), all.end());
                return any;
            }
            for (const auto& c : p.cases) add(*c.second);
            for (const auto& r : p.ranges) add(*std::get<2>(r));
            if (p.deflt) add(*p.deflt);
            out->insert(out->end(), all.begin(), all.end());
            return any;
        }
        case PType::Seq: {
            struct Part {
                std::vector<std::pair<std::string, const Pattern*>> leaves;
                std::string seg;
                bool spliced = false;
            };
            std::vector<Part> parts;
            bool labeled = false;
            size_t next = 0;
            for (const auto& item : p.items) {
                Part part;
                if (Spliced(item)) {
                    StaticWalk(*item.first, &part.leaves, rt);
                    part.spliced = labeled = true;
                    next += item.first->items.size();
                    parts.push_back(std::move(part));
                    continue;
                }
                if (!StaticWalk(*item.first, &part.leaves, rt)) continue;
                if (item.second) labeled = true;
                part.seg = item.second ? *item.second : "_" + std::to_string(next);
                ++next;
                parts.push_back(std::move(part));
            }
            const bool prefixed = labeled || !p.unwrap || parts.size() != 1;
            for (size_t i = 0; i < parts.size(); ++i) {
                size_t mark = out->size();
                out->insert(out->end(), parts[i].leaves.begin(), parts[i].leaves.end());
                if (prefixed && !parts[i].spliced) prefix(out, mark, labeled ? parts[i].seg : "[" + std::to_string(i) + "]");
            }
            return true;
        }
    }
    return true;
}

}  // namespace

void StaticLeaves(const Pattern& pattern, std::vector<std::pair<std::string, const Pattern*>>* out, const std::string& rt) {
    out->clear();
    StaticWalk(pattern, out, rt);
}

namespace {

// A repeat's count variable: "n":"$name" (a name the pattern binds earlier), not a $_... / $@... reader.
bool CountVarOf(const Pattern& p, std::string* name) {
    if (p.type != PType::Repeat || !p.n || !p.n->IsString()) return false;
    const std::string& t = p.n->AsString();
    if (t.size() < 2 || t[0] != '$' || t[1] == '_' || t[1] == '@') return false;
    *name = t.substr(1);
    return true;
}

void CountWalk(const Pattern& p, const std::string& id, std::set<std::string>* vars,
               std::vector<std::pair<const Pattern*, std::string>>* bound, bool* prefixed) {
    if (p.type == PType::Prim && p.bindAs) bound->push_back({&p, id.empty() ? *p.bindAs : id});
    std::string var;
    if (CountVarOf(p, &var)) vars->insert(var);
    if (p.type == PType::Repeat && p.nPfx) *prefixed = true;
    for (const auto& item : p.items)
        if (item.first) CountWalk(*item.first, item.second ? *item.second : std::string(), vars, bound, prefixed);
    if (p.body) CountWalk(*p.body, "", vars, bound, prefixed);
    for (const auto& c : p.cases)
        if (c.second) CountWalk(*c.second, "", vars, bound, prefixed);
    for (const auto& r : p.ranges)
        if (std::get<2>(r)) CountWalk(*std::get<2>(r), "", vars, bound, prefixed);
    if (p.deflt) CountWalk(*p.deflt, "", vars, bound, prefixed);
}

}  // namespace

PatternCounts CountsOfPattern(const Pattern& pattern) {
    std::set<std::string> vars;
    std::vector<std::pair<const Pattern*, std::string>> bound;
    PatternCounts out;
    CountWalk(pattern, "", &vars, &bound, &out.prefixed);
    for (const auto& b : bound) {
        if (!b.first->bindAs || !vars.count(*b.first->bindAs)) continue;
        out.leaves.push_back(b.first);
        out.names.push_back(b.second);
    }
    return out;
}

bool ValidDisplay(const std::string& disp, std::string* why) {
    Pattern p;
    return ParseDisplay(disp, &p.dispSteps, &p.dispIfField, &p.dispIf, why);
}

bool ApplyDisplay(const std::string& disp, const Value& raw, const std::function<const Value*(const std::string&)>& sibling,
                  Value* out) {
    *out = raw;
    Pattern p;
    if (!ParseDisplay(disp, &p.dispSteps, &p.dispIfField, &p.dispIf, nullptr)) return false;
    if (!p.dispIfField.empty()) {
        const Value* s = sibling ? sibling(p.dispIfField) : nullptr;
        int64_t sv;
        if (!s || !s->ToInt(&sv) || std::find(p.dispIf.begin(), p.dispIf.end(), sv) == p.dispIf.end()) return false;
    }
    return DisplayNumber(p, raw, out);
}

// ---- record context -----------------------------------------------------------

RecordContext::RecordContext(const std::string& rt, int64_t formVersion, bool localized) {
    ctx_.rt = rt;
    ctx_.formVersion = formVersion;
    ctx_.localized = localized;
}

const DecodeContext& RecordContext::Begin(const std::string& fs) {
    if (!pending_.empty()) ctx_.prior += pending_;
    pending_ = fs.size() == 4 ? fs : (fs + "    ").substr(0, 4);
    ctx_.fsig = fs;
    if (ctx_.rt == "PERK") {
        if (fs == "PRKE") lastEpft_ = 0;
        ctx_.epft = lastEpft_;
    }
    return ctx_;
}

void RecordContext::Seen(const uint8_t* data, size_t size) {
    const std::string& fs = ctx_.fsig;
    if (ctx_.rt == "PERK" && fs == "EPFT" && size) {
        lastEpft_ = data[0];
        ctx_.epft = lastEpft_;
    }
    if (ctx_.rt == "GMST" && fs == "EDID" && size) ctx_.edidPrefix = std::string(1, static_cast<char>(tolower(data[0])));
    if (ctx_.rt == "PACK" && fs == "ANAM") {
        ctx_.lastAnam.assign(reinterpret_cast<const char*>(data), strnlen(reinterpret_cast<const char*>(data), size));
    }
}

bool PatternCatalog::Load(const std::string& jsonText, std::string* error) {
    Value root;
    if (!ParseJson(jsonText, &root, error)) return false;
    if (root.kind() != Value::Kind::Map) {
        if (error) *error = "patterns file is not a JSON object";
        return false;
    }
    byKey_.clear();
    compiledByText_.clear();
    lstringClass_.clear();
    lstringTypes_.clear();
    display_.clear();
    names_.clear();
    multi_.clear();
    for (const auto& [key, val] : root.Members()) {
        if (key == "_multi" && val.kind() == Value::Kind::List) {
            for (const auto& m : val.Items())
                if (m.IsString()) multi_.insert(m.AsString());
            continue;
        }
        if (key == "_names" && val.kind() == Value::Kind::Map) {
            for (const auto& entry : val.Members()) {
                if (entry.second.kind() != Value::Kind::Map) continue;
                for (const auto& where : entry.second.Members()) {
                    if (where.second.kind() != Value::Kind::List) continue;
                    auto& list = names_[entry.first][where.first];
                    for (const auto& n : where.second.Items()) list.push_back(n.IsString() ? n.AsString() : "");
                }
            }
            continue;
        }
        if (key == "_display" && val.kind() == Value::Kind::Map) {
            for (const auto& m : val.Members())
                if (m.second.IsString()) display_[m.first] = m.second.AsString();
            continue;
        }
        if (key == "_lstrings" && val.kind() == Value::Kind::Map) {
            for (const auto& m : val.Members()) {
                if (!m.second.IsString()) continue;
                lstringClass_[m.first] = m.second.AsString();
                lstringTypes_.insert(m.first.substr(0, m.first.find('.')));
            }
            continue;
        }
        if (!key.empty() && key[0] == '_') continue;
        if (!val.IsString()) continue;
        if (!Override(key, val.AsString(), error)) return false;
    }
    return true;
}

bool PatternCatalog::Override(const std::string& key, const std::string& json, std::string* error) {
    // Equal pattern texts share one compiled pattern (a compiled pattern is not
    // changed after CompilePattern): patterns.json repeats 338 distinct texts over
    // 2,036 keys, and compiling every key was most of the load time.
    if (auto it = compiledByText_.find(json); it != compiledByText_.end()) {
        byKey_[key] = it->second;
        return true;
    }
    // The value is itself JSON; when it does not parse it is a bare
    // primitive name such as formid.
    Value tree;
    if (!ParseJson(json, &tree, nullptr)) tree = Value::Str(json);
    try {
        byKey_[key] = compiledByText_[json] = CompilePattern(tree);
    } catch (const PatternError& e) {
        if (error) *error = key + ": " + e.what();
        return false;
    }
    return true;
}

const Pattern* PatternCatalog::Find(const std::string& rt, const std::string& fs) const {
    auto it = byKey_.find(rt + "." + fs);
    return it == byKey_.end() ? nullptr : it->second.get();
}

std::string PatternCatalog::LstringClass(const std::string& rt, const std::string& fs) const {
    auto it = lstringClass_.find(rt + "." + fs);
    return it == lstringClass_.end() ? std::string() : it->second;
}

std::vector<std::string> PatternCatalog::Keys() const {
    std::vector<std::string> keys;
    for (const auto& k : byKey_) keys.push_back(k.first);
    std::sort(keys.begin(), keys.end());
    return keys;
}

bool PatternCatalog::IsMulti(const std::string& rt, const std::string& fs) const {
    return multi_.count(rt + "." + fs) != 0;
}

const std::vector<std::string>* PatternCatalog::Names(const std::string& rt, const std::string& fs,
                                                      const std::string& where) const {
    for (const std::string& key : {rt + "." + fs, "*." + fs}) {
        auto it = names_.find(key);
        if (it == names_.end()) continue;
        auto w = it->second.find(where);
        if (w != it->second.end()) return &w->second;
    }
    return nullptr;
}

std::string PatternCatalog::Display(const std::string& rt, const std::string& fs) const {
    auto it = display_.find(rt + "." + fs);
    return it == display_.end() ? std::string() : it->second;
}

// ---- shapes -----------------------------------------------------------------

namespace {

using K = Shape::Kind;

Shape Leaf(K k) {
    Shape s;
    s.kind = k;
    return s;
}

// One shape that holds what either does (union arms).
Shape Merge(const Shape& a, const Shape& b) {
    if (a.kind == b.kind) {
        Shape m = a;
        if (a.disp != b.disp) m.disp.clear();
        if (a.kind == K::Map) {
            for (const auto& f : b.fields) {
                auto it = std::find_if(m.fields.begin(), m.fields.end(),
                                       [&](const auto& x) { return x.first == f.first; });
                if (it == m.fields.end()) m.fields.push_back(f);
                else it->second = Merge(it->second, f.second);
            }
        } else if (a.kind == K::Tuple) {
            for (size_t i = 0; i < b.fields.size(); ++i) {
                if (i < m.fields.size()) m.fields[i].second = Merge(m.fields[i].second, b.fields[i].second);
                else m.fields.push_back(b.fields[i]);
            }
        } else if (a.kind == K::List) {
            m.elem = {Merge(a.elem[0], b.elem[0])};
        }
        return m;
    }
    if ((a.kind == K::Int && b.kind == K::Real) || (a.kind == K::Real && b.kind == K::Int)) return Leaf(K::Real);
    return Leaf(K::Unknown);
}

std::optional<Shape> WalkLeaf(const Pattern& p);

// nullopt = a skip, which an enclosing seq drops (as Exec does).
std::optional<Shape> Walk(const Pattern& p) {
    std::optional<Shape> s = WalkLeaf(p);
    if (s && p.type == PType::Prim) s->disp = p.disp;
    return s;
}

std::optional<Shape> WalkLeaf(const Pattern& p) {
    switch (p.type) {
        case PType::Prim:
            switch (p.prim) {
                case Prim::Bool32: case Prim::PackedBool: return Leaf(K::Bool);
                case Prim::U64: return Leaf(K::Uint64);  // decimal text: all 64 bits
                case Prim::PackedUint: case Prim::PackedInt: case Prim::PackedRest: return Leaf(K::Int);
                case Prim::U8: case Prim::U16: case Prim::U32: case Prim::I8: case Prim::I16: case Prim::I32:
                case Prim::FloatColor255:
                    return Leaf(K::Int);
                case Prim::F32: case Prim::FloatRad2Deg: case Prim::FloatDefault: case Prim::FloatDefaultRad2Deg:
                case Prim::I32Div100: case Prim::I16Div100: case Prim::U16Div65535: case Prim::U8Div100: case Prim::U16Div100:
                case Prim::F32Div100: case Prim::U32Div100: case Prim::Scaled:
                    return Leaf(K::Real);
                case Prim::Bool: return Leaf(K::Bool);
                case Prim::HexU8: case Prim::Zstring: case Prim::Str8: case Prim::Str16: case Prim::Str32: case Prim::Fourcc:
                    return Leaf(K::Text);
                case Prim::EmptyMarker: return Leaf(K::Marker);
                case Prim::Lstring: return Leaf(K::LString);
                case Prim::Formid: return Leaf(K::FormId);
                case Prim::ValueRef: return Leaf(p.refAsFormid ? K::FormId : K::Int);
                case Prim::ColorRgb:
                case Prim::ColorRgba: {
                    Shape t = Leaf(K::Tuple);
                    const char* names[4] = {"r", "g", "b", "a"};
                    for (int i = 0; i < (p.prim == Prim::ColorRgb ? 3 : 4); ++i) t.fields.emplace_back(names[i], Leaf(K::Int));
                    return t;
                }
                case Prim::EnumU8: case Prim::EnumU16: case Prim::EnumU32:
                    return Leaf(p.enumMap ? K::Text : K::Int);
            }
            return Leaf(K::Unknown);
        case PType::Seq: {
            std::vector<std::pair<Shape, std::string>> items;  // name "" = no id: "_n" by position
            std::vector<size_t> pos;
            size_t next = 0;
            bool labeled = false;
            for (const auto& item : p.items) {
                if (Spliced(item)) {  // the members join this structure (the unnamed bits too: they do not count)
                    Shape packed = *Walk(*item.first);
                    for (auto& f : packed.fields) {
                        const bool counted = f.first != kUnnamedBits;
                        items.emplace_back(std::move(f.second), f.first);
                        pos.push_back(next);
                        if (counted) ++next;
                    }
                    labeled = true;
                    continue;
                }
                std::optional<Shape> s = Walk(*item.first);
                if (!s) continue;
                items.emplace_back(std::move(*s), item.second ? *item.second : std::string());
                pos.push_back(next++);
                if (item.second) labeled = true;
            }
            if (!labeled && p.unwrap && items.size() == 1) return items[0].first;
            Shape s = Leaf(labeled ? K::Map : K::Tuple);
            for (size_t i = 0; i < items.size(); ++i)
                s.fields.emplace_back(!items[i].second.empty() ? items[i].second : "_" + std::to_string(pos[i]), items[i].first);
            return s;
        }
        case PType::Repeat: {
            Shape s = Leaf(K::List);
            std::optional<Shape> e = Walk(*p.body);
            s.elem = {e ? *e : Leaf(K::Unknown)};
            return s;
        }
        case PType::Union: {
            std::optional<Shape> m;
            bool anySkip = false;
            auto add = [&](const Pattern& c) {
                std::optional<Shape> s = Walk(c);
                if (!s) anySkip = true;
                else m = m ? Merge(*m, *s) : *s;
            };
            for (const auto& c : p.cases) add(*c.second);
            for (const auto& r : p.ranges) add(*std::get<2>(r));
            if (p.deflt) add(*p.deflt);
            if (!m && anySkip) return std::nullopt;
            return m ? *m : Leaf(K::Unknown);
        }
        case PType::Opt:
        case PType::Window: {
            std::optional<Shape> s = Walk(*p.body);
            return s ? *s : Leaf(K::Unknown);
        }
        case PType::Skip: return std::nullopt;
        case PType::Bytes: return Leaf(K::Bytes);
        case PType::Bitfield: return Leaf(K::Flags);
        case PType::Packed: {
            Shape s = Leaf(K::Map);
            for (const auto& mi : p.items) s.fields.emplace_back(*mi.second, *Walk(*mi.first));
            if (Unnamed(p, 0xFFFFFFFFu)) s.fields.emplace_back(kUnnamedBits, Leaf(K::Int));  // set only when not 0
            return s;
        }
    }
    return Leaf(K::Unknown);
}

}  // namespace

Shape ShapeOf(const Pattern& pattern) {
    std::optional<Shape> s = Walk(pattern);
    return s ? *s : Leaf(K::Unknown);
}

}  // namespace skqe
