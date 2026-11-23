#include "record_diff.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>

namespace skqe::recdiff {

namespace {

std::string Lower(std::string s) {
    for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

// Floats compare as the game stores them (float32): |x| below 1e-30 (denormal leftovers, -0) is 0, otherwise the two values are the same
// when they are at most 2 ULP apart.
bool SameFloat(double x, double y) {
    if (x != x || y != y) return x != x && y != y;
    if (std::fabs(x) < 1e-30) x = 0;
    if (std::fabs(y) < 1e-30) y = 0;
    if (x == y) return true;
    const float fx = static_cast<float>(x), fy = static_cast<float>(y);
    if (std::isinf(fx) || std::isinf(fy)) return false;
    int32_t a, b;
    std::memcpy(&a, &fx, 4);
    std::memcpy(&b, &fy, 4);
    if ((a < 0) != (b < 0)) return false;  // opposite signs (both are nonzero here)
    return std::abs(static_cast<int64_t>(a) - b) <= 2;
}

bool UnknownText(const Value& v) { return v.IsString() && v.AsString().rfind("[LSTRING:0x", 0) == 0; }

bool SameImpl(const Value& a, const Value& b, uint32_t* unknown) {
    if (UnknownText(a) || UnknownText(b)) {
        if (unknown) ++*unknown;
        return true;
    }
    if (a.kind() != b.kind()) {
        // 1 and 1.0 are one number.
        const bool an = a.kind() == Value::Kind::Int || a.kind() == Value::Kind::Float;
        const bool bn = b.kind() == Value::Kind::Int || b.kind() == Value::Kind::Float;
        if (an && bn) {
            const double x = a.kind() == Value::Kind::Int ? static_cast<double>(a.AsInt()) : a.AsFloat();
            const double y = b.kind() == Value::Kind::Int ? static_cast<double>(b.AsInt()) : b.AsFloat();
            return SameFloat(x, y);
        }
        return false;
    }
    switch (a.kind()) {
        case Value::Kind::Null: return true;
        case Value::Kind::Bool:
        case Value::Kind::Int: return a.AsInt() == b.AsInt();
        case Value::Kind::Float: return SameFloat(a.AsFloat(), b.AsFloat());
        case Value::Kind::String: return a.AsString() == b.AsString();
        case Value::Kind::List: {
            if (a.Items().size() != b.Items().size()) return false;
            for (size_t i = 0; i < a.Items().size(); ++i)
                if (!SameImpl(a.Items()[i], b.Items()[i], unknown)) return false;
            return true;
        }
        case Value::Kind::Map: {
            if (a.Members().size() != b.Members().size()) return false;
            for (const auto& m : a.Members()) {
                const Value* o = b.Find(m.first);
                if (!o || !SameImpl(m.second, *o, unknown)) return false;
            }
            return true;
        }
    }
    return false;
}

// Counts the unread localized strings the comparison leaves out, once per leaf.
void CountUnknown(const Value& a, const Value& b, uint32_t* n) {
    if (UnknownText(a) || UnknownText(b)) {
        ++*n;
        return;
    }
    if (a.kind() == Value::Kind::Map && b.kind() == Value::Kind::Map) {
        for (const auto& m : a.Members())
            if (const Value* o = b.Find(m.first)) CountUnknown(m.second, *o, n);
    } else if (a.kind() == Value::Kind::List && b.kind() == Value::Kind::List) {
        for (size_t i = 0; i < a.Items().size() && i < b.Items().size(); ++i) CountUnknown(a.Items()[i], b.Items()[i], n);
    }
}

// Collects the paths where a and b differ below `path`.
void Walk(const Value& a, const Value& b, const std::string& path, std::set<std::string>* out, uint32_t* unknown) {
    if (SameImpl(a, b, nullptr)) return;
    if (a.kind() == Value::Kind::Map && b.kind() == Value::Kind::Map) {
        std::set<std::string> keys;
        for (const auto& m : a.Members()) keys.insert(m.first);
        for (const auto& m : b.Members()) keys.insert(m.first);
        for (const auto& k : keys) {
            const Value* x = a.Find(k);
            const Value* y = b.Find(k);
            const std::string p = path + "." + k;
            if (!x || !y) out->insert(p);
            else Walk(*x, *y, p, out, unknown);
        }
        return;
    }
    if (a.kind() == Value::Kind::List && b.kind() == Value::Kind::List && a.Items().size() == b.Items().size() &&
        !a.Items().empty()) {
        bool nested = true;
        for (const auto& i : a.Items()) nested = nested && (i.kind() == Value::Kind::Map);
        for (const auto& i : b.Items()) nested = nested && (i.kind() == Value::Kind::Map);
        if (nested) {  // a list of structures: member by member, position by position
            for (size_t i = 0; i < a.Items().size(); ++i) Walk(a.Items()[i], b.Items()[i], path, out, unknown);
            return;
        }
    }
    out->insert(path);
}

}  // namespace

std::string Dump(const Value& v) {
    std::string s;
    WriteJson(v, &s);
    return s;
}

bool SameValue(const Value& a, const Value& b) { return SameImpl(a, b, nullptr); }

bool SameValues(const std::vector<Value>& a, const std::vector<Value>& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i)
        if (!SameImpl(a[i], b[i], nullptr)) return false;
    return true;
}

bool Decode(const Plugin& plugin, const Record& rec, SigMap* out) {
    out->clear();
    const Plugin::FormIdMap lower = [&plugin](uint32_t id, const std::string&) {
        std::string k = plugin.FormKey(id);
        for (auto& c : k) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return Value::Str(std::move(k));
    };
    if (rec.flags & 0x00040000u) {  // compressed: it must inflate (an uncompressed body is read in place, nothing to check)
        static thread_local std::vector<uint8_t> scratch;  // one buffer per thread, reused
        const uint8_t* body;
        size_t size;
        if (!plugin.Body(rec, &scratch, &body, &size)) return false;
    }
    for (auto& f : plugin.Fields(rec, &lower)) (*out)[f.sig].push_back(std::move(f.value));
    // The record header flags, without the compression bit, as the pseudo subrecord "<flags>".
    (*out)[kHeaderFlags].push_back(Value::Int(static_cast<int64_t>(rec.flags & ~0x00040000u)));
    // And all 32 bits, for a tag rule ("<flags32>"); a signature leaves it out (the compression bit alone is no change).
    (*out)[kHeaderFlags32].push_back(Value::Int(static_cast<int64_t>(rec.flags)));
    return true;
}

std::vector<std::string> ChangedFields(const SigMap& over, const SigMap& base, DiffStats* stats) {
    std::set<std::string> out;
    uint32_t unknown = 0;
    static const std::vector<Value> kNone;
    // The union of the two copies' signatures in order: a merge of the two sorted maps, no set built per record.
    auto io = over.begin(), ib = base.begin();
    while (io != over.end() || ib != base.end()) {
        const std::string* sigp;
        const std::vector<Value>* ap = &kNone;
        const std::vector<Value>* bp = &kNone;
        if (ib == base.end() || (io != over.end() && io->first < ib->first)) {
            sigp = &io->first, ap = &io->second;
            ++io;
        } else if (io == over.end() || ib->first < io->first) {
            sigp = &ib->first, bp = &ib->second;
            ++ib;
        } else {
            sigp = &io->first, ap = &io->second, bp = &ib->second;
            ++io, ++ib;
        }
        const std::string& sig = *sigp;
        if (sig == kHeaderFlags32) continue;
        const std::vector<Value>& a = *ap;
        const std::vector<Value>& b = *bp;
        if (a.size() != b.size()) {
            out.insert(sig);
            continue;
        }
        for (size_t i = 0; i < a.size(); ++i) {
            CountUnknown(a[i], b[i], &unknown);
            Walk(a[i], b[i], sig, &out, nullptr);
        }
    }
    if (stats) stats->unknownText += unknown;
    return {out.begin(), out.end()};
}

std::vector<std::string> Split(const std::string& s, char sep) {
    std::vector<std::string> out;
    size_t at = 0;
    while (true) {
        size_t e = s.find(sep, at);
        out.push_back(s.substr(at, e == std::string::npos ? std::string::npos : e - at));
        if (e == std::string::npos) break;
        at = e + 1;
    }
    return out;
}

namespace {

void PickOne(const SigMap& m, const std::string& spec, std::vector<Value>* out) {
    if (spec.size() < 4) return;
    const bool header = spec[0] == '<' && spec.find('>') != std::string::npos;
    const std::string sig = header ? spec.substr(0, spec.find('>') + 1) : spec.substr(0, 4);
    auto it = m.find(sig);
    if (it == m.end()) return;
    std::string rest = spec.substr(sig.size());
    // "SIG@n": only the n-th occurrence of the subrecord (0 = the first), for a subrecord that is repeated for several uses (a quest's
    // description and its objectives' texts are all NNAM).
    size_t only = SIZE_MAX;
    if (!rest.empty() && rest[0] == '@') {
        size_t e = 1;
        if (rest.compare(1, 4, "last") == 0) {
            only = it->second.empty() ? 0 : it->second.size() - 1;
            e = 5;
        } else {
            while (e < rest.size() && std::isdigit(static_cast<unsigned char>(rest[e]))) ++e;
            only = static_cast<size_t>(std::strtoul(rest.substr(1, e - 1).c_str(), nullptr, 10));
        }
        rest = rest.substr(e);
    }
    size_t at = 0;
    for (const auto& v : it->second) {
        if (only != SIZE_MAX && at++ != only) continue;
        if (rest.empty()) out->push_back(v);
        else for (auto& x : Select(v, rest)) out->push_back(std::move(x));
    }
}

}  // namespace

std::vector<Value> Pick(const SigMap& m, const std::string& spec) {
    std::vector<Value> out;
    if (spec.find('+') == std::string::npos) {
        PickOne(m, spec, &out);
        return out;
    }
    for (const auto& part : Split(spec, '+')) {
        std::vector<Value> vs;
        PickOne(m, part, &vs);
        for (auto& v : vs) out.push_back(Value::List({Value::Str(part.substr(0, 4)), std::move(v)}));
    }
    return out;
}

}  // namespace skqe::recdiff
