#include "edit/vmad.h"

#include <cctype>
#include <cstring>

namespace skqe::edit::vmad {
namespace {

struct Reader {
    const uint8_t* p;
    size_t n, at = 0;
    bool ok = true;
    bool Need(size_t k) {
        if (!ok || n - at < k) ok = false;
        return ok;
    }
    uint8_t U8() { return Need(1) ? p[at++] : 0; }
    uint16_t U16() {
        if (!Need(2)) return 0;
        uint16_t v = static_cast<uint16_t>(p[at] | p[at + 1] << 8);
        at += 2;
        return v;
    }
    uint32_t U32() {
        if (!Need(4)) return 0;
        uint32_t v = static_cast<uint32_t>(p[at]) | static_cast<uint32_t>(p[at + 1]) << 8 |
                     static_cast<uint32_t>(p[at + 2]) << 16 | static_cast<uint32_t>(p[at + 3]) << 24;
        at += 4;
        return v;
    }
    std::string Str() {
        uint16_t len = U16();
        if (!Need(len)) return {};
        std::string s(reinterpret_cast<const char*>(p + at), len);
        at += len;
        return s;
    }
    Bytes Take(size_t k) {
        if (!Need(k)) return {};
        Bytes b(p + at, p + at + k);
        at += k;
        return b;
    }
};

void Put8(Bytes* b, uint8_t v) { b->push_back(v); }
void Put16(Bytes* b, uint16_t v) {
    b->push_back(static_cast<uint8_t>(v));
    b->push_back(static_cast<uint8_t>(v >> 8));
}
void Put32(Bytes* b, uint32_t v) {
    for (int i = 0; i < 4; ++i) b->push_back(static_cast<uint8_t>(v >> (8 * i)));
}
void PutStr(Bytes* b, const std::string& s) {
    Put16(b, static_cast<uint16_t>(s.size()));
    b->insert(b->end(), s.begin(), s.end());
}

int Popcount(uint8_t v) {
    int n = 0;
    for (; v; v &= v - 1) ++n;
    return n;
}

bool ReadValue(Reader& r, uint8_t type, Bytes* out) {
    switch (type) {
        case kObject: *out = r.Take(8); break;
        case kString: {
            uint16_t len = r.U16();
            r.at -= r.ok ? 2 : 0;
            *out = r.Take(2 + static_cast<size_t>(len));
            break;
        }
        case kInt32:
        case kFloat: *out = r.Take(4); break;
        case kBool: *out = r.Take(1); break;
        default: return false;
    }
    return r.ok;
}

bool ReadScripts(Reader& r, uint16_t version, uint16_t format, std::vector<Script>* out) {
    (void)format;
    uint16_t count = r.U16();
    for (uint16_t i = 0; i < count && r.ok; ++i) {
        Script s;
        s.name = r.Str();
        if (version >= 4) {
            s.hasFlags = true;
            s.flags = r.U8();
        }
        uint16_t props = r.U16();
        for (uint16_t k = 0; k < props && r.ok; ++k) {
            Property p;
            p.name = r.Str();
            p.type = r.U8();
            if (version >= 4) {
                p.hasStatus = true;
                p.status = r.U8();
            }
            if (p.type == kObject || p.type == kString || p.type == kInt32 || p.type == kFloat || p.type == kBool) {
                Bytes v;
                ReadValue(r, p.type, &v);
                p.items.push_back(std::move(v));
            } else if (IsArray(p.type) && version >= 5) {
                uint32_t n = r.U32();
                if (n > r.n) r.ok = false;  // more elements than bytes: not this layout
                for (uint32_t e = 0; e < n && r.ok; ++e) {
                    Bytes v;
                    ReadValue(r, ElementType(p.type), &v);
                    p.items.push_back(std::move(v));
                }
            } else {
                p.hasValue = false;
            }
            s.props.push_back(std::move(p));
        }
        out->push_back(std::move(s));
    }
    return r.ok;
}

void WriteScripts(Bytes* b, const std::vector<Script>& scripts) {
    Put16(b, static_cast<uint16_t>(scripts.size()));
    for (const Script& s : scripts) {
        PutStr(b, s.name);
        if (s.hasFlags) Put8(b, s.flags);
        Put16(b, static_cast<uint16_t>(s.props.size()));
        for (const Property& p : s.props) {
            PutStr(b, p.name);
            Put8(b, p.type);
            if (p.hasStatus) Put8(b, p.status);
            if (!p.hasValue) continue;
            if (IsArray(p.type)) Put32(b, static_cast<uint32_t>(p.items.size()));
            for (const Bytes& v : p.items) b->insert(b->end(), v.begin(), v.end());
        }
    }
}

}  // namespace

bool IsArray(uint8_t type) { return type >= kArrayObject && type <= kArrayBool; }
uint8_t ElementType(uint8_t type) { return IsArray(type) ? static_cast<uint8_t>(type - 10) : type; }

const char* TypeName(uint8_t type) {
    switch (type) {
        case kObject: return "Object";
        case kString: return "String";
        case kInt32: return "Int";
        case kFloat: return "Float";
        case kBool: return "Bool";
        case kArrayObject: return "Object[]";
        case kArrayString: return "String[]";
        case kArrayInt32: return "Int[]";
        case kArrayFloat: return "Float[]";
        case kArrayBool: return "Bool[]";
        default: return nullptr;
    }
}

bool TypeFromName(const std::string& name, uint8_t* type) {
    // The earlier names ("Int32", "Array of Int32") are still taken.
    static const char* const kOld[] = {"Int32", "Array of Object", "Array of String", "Array of Int32", "Array of Float", "Array of Bool"};
    static const uint8_t kOldType[] = {kInt32, kArrayObject, kArrayString, kArrayInt32, kArrayFloat, kArrayBool};
    for (size_t i = 0; i < 6; ++i) {
        std::string n = kOld[i];
        bool same = n.size() == name.size();
        for (size_t k = 0; same && k < n.size(); ++k)
            same = std::tolower(static_cast<unsigned char>(n[k])) == std::tolower(static_cast<unsigned char>(name[k]));
        if (same) {
            *type = kOldType[i];
            return true;
        }
    }
    for (uint8_t t : {kObject, kString, kInt32, kFloat, kBool, kArrayObject, kArrayString, kArrayInt32, kArrayFloat, kArrayBool}) {
        std::string n = TypeName(t);
        if (n.size() != name.size()) continue;
        bool same = true;
        for (size_t i = 0; i < n.size(); ++i) same = same && std::tolower(static_cast<unsigned char>(n[i])) == std::tolower(static_cast<unsigned char>(name[i]));
        if (same) {
            *type = t;
            return true;
        }
    }
    return false;
}

bool HasFragmentLayout(const std::string& rt) { return rt == "INFO" || rt == "PACK" || rt == "PERK" || rt == "QUST" || rt == "SCEN"; }

bool Parse(const std::string& rt, const uint8_t* data, size_t size, Vmad* out, std::string* why) {
    Reader r{data, size};
    Vmad v;
    v.rt = rt;
    v.version = r.U16();
    if (!r.ok || v.version < 2 || v.version > 5) {
        *why = "VMAD version " + std::to_string(v.version) + " (only 2 to 5 are read)";
        return false;
    }
    v.format = r.U16();
    if (!ReadScripts(r, v.version, v.format, &v.scripts)) {
        *why = "the scripts don't fit the subrecord";
        return false;
    }
    if (r.at < size && HasFragmentLayout(rt) && v.version >= 3) {
        Fragments& f = v.frag;
        f.present = true;
        f.unknown = r.U8();
        if (rt == "INFO" || rt == "PACK" || rt == "SCEN") {
            f.flags = r.U8();
            f.file = r.Str();
            for (int i = 0; i < Popcount(f.flags) && r.ok; ++i) {
                Entry e;
                e.unknown = r.U8();
                e.script = r.Str();
                e.fragment = r.Str();
                f.entries.push_back(e);
            }
            if (rt == "SCEN") {
                uint16_t n = r.U16();
                for (uint16_t i = 0; i < n && r.ok; ++i) {
                    PhaseEntry e;
                    e.kind = r.U8();
                    e.index = r.U32();
                    e.unknown = r.U8();
                    e.script = r.Str();
                    e.fragment = r.Str();
                    f.phases.push_back(e);
                }
            }
        } else if (rt == "PERK") {
            f.file = r.Str();
            uint16_t n = r.U16();
            for (uint16_t i = 0; i < n && r.ok; ++i) {
                PerkEntry e;
                e.index = r.U32();
                e.unknown = r.U8();
                e.script = r.Str();
                e.fragment = r.Str();
                f.perk.push_back(e);
            }
        } else {  // QUST
            uint16_t n = r.U16();
            f.file = r.Str();
            for (uint16_t i = 0; i < n && r.ok; ++i) {
                QuestEntry e;
                e.stageWord = r.U32();
                e.log = r.U32();
                e.unknown = r.U8();
                e.script = r.Str();
                e.fragment = r.Str();
                f.quest.push_back(e);
            }
            if (f.unknown >= 2) {
                uint16_t na = r.U16();
                for (uint16_t i = 0; i < na && r.ok; ++i) {
                    Alias a;
                    a.object = r.Take(8);
                    a.version = r.U16();
                    if (a.version >= 2) {
                        a.format = r.U16();
                        ReadScripts(r, a.version, a.format, &a.scripts);
                    }
                    f.aliases.push_back(std::move(a));
                }
            }
        }
        if (!r.ok) {
            *why = "the fragment section doesn't fit the subrecord";
            return false;
        }
    }
    if (!r.ok) {
        *why = "the subrecord is shorter than its layout";
        return false;
    }
    v.tail.assign(data + r.at, data + size);
    *out = std::move(v);
    return true;
}

Bytes Write(const Vmad& v) {
    Bytes b;
    Put16(&b, v.version);
    Put16(&b, v.format);
    WriteScripts(&b, v.scripts);
    const Fragments& f = v.frag;
    if (f.present) {
        Put8(&b, f.unknown);
        if (v.rt == "INFO" || v.rt == "PACK" || v.rt == "SCEN") {
            Put8(&b, f.flags);
            PutStr(&b, f.file);
            for (const Entry& e : f.entries) {
                Put8(&b, e.unknown);
                PutStr(&b, e.script);
                PutStr(&b, e.fragment);
            }
            if (v.rt == "SCEN") {
                Put16(&b, static_cast<uint16_t>(f.phases.size()));
                for (const PhaseEntry& e : f.phases) {
                    Put8(&b, e.kind);
                    Put32(&b, e.index);
                    Put8(&b, e.unknown);
                    PutStr(&b, e.script);
                    PutStr(&b, e.fragment);
                }
            }
        } else if (v.rt == "PERK") {
            PutStr(&b, f.file);
            Put16(&b, static_cast<uint16_t>(f.perk.size()));
            for (const PerkEntry& e : f.perk) {
                Put32(&b, e.index);
                Put8(&b, e.unknown);
                PutStr(&b, e.script);
                PutStr(&b, e.fragment);
            }
        } else {
            Put16(&b, static_cast<uint16_t>(f.quest.size()));
            PutStr(&b, f.file);
            for (const QuestEntry& e : f.quest) {
                Put32(&b, e.stageWord);
                Put32(&b, e.log);
                Put8(&b, e.unknown);
                PutStr(&b, e.script);
                PutStr(&b, e.fragment);
            }
            if (f.unknown >= 2) {
                Put16(&b, static_cast<uint16_t>(f.aliases.size()));
                for (const Alias& a : f.aliases) {
                    b.insert(b.end(), a.object.begin(), a.object.end());
                    Put16(&b, a.version);
                    if (a.version >= 2) {
                        Put16(&b, a.format);
                        WriteScripts(&b, a.scripts);
                    }
                }
            }
        }
    }
    b.insert(b.end(), v.tail.begin(), v.tail.end());
    return b;
}

Bytes ObjectBytes(uint32_t formId, uint16_t alias, uint16_t unused, uint16_t format) {
    Bytes b;
    if (format == 2) {
        Put16(&b, unused);
        Put16(&b, alias);
        Put32(&b, formId);
    } else {
        Put32(&b, formId);
        Put16(&b, alias);
        Put16(&b, unused);
    }
    return b;
}

bool ObjectOf(const Bytes& b, uint16_t format, uint32_t* formId, uint16_t* alias, uint16_t* unused) {
    if (b.size() != 8) return false;
    auto u16 = [&](size_t i) { return static_cast<uint16_t>(b[i] | b[i + 1] << 8); };
    auto u32 = [&](size_t i) {
        return static_cast<uint32_t>(b[i]) | static_cast<uint32_t>(b[i + 1]) << 8 | static_cast<uint32_t>(b[i + 2]) << 16 |
               static_cast<uint32_t>(b[i + 3]) << 24;
    };
    if (format == 2) {
        *unused = u16(0);
        *alias = u16(2);
        *formId = u32(4);
    } else {
        *formId = u32(0);
        *alias = u16(4);
        *unused = u16(6);
    }
    return true;
}

Bytes Str16(const std::string& s) {
    Bytes b;
    PutStr(&b, s);
    return b;
}

}  // namespace skqe::edit::vmad
