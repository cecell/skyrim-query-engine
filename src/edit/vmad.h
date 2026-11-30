// A VMAD subrecord (scripts, properties, fragments) as a structure that writes back to the same bytes. Every
// byte the layout holds has a place here, unknown ones included, so an edit changes only what it changes.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "edit/document.h"

namespace skqe::edit::vmad {

// Property types (the type byte).
enum : uint8_t {
    kNone = 0, kObject = 1, kString = 2, kInt32 = 3, kFloat = 4, kBool = 5,
    kArrayObject = 11, kArrayString = 12, kArrayInt32 = 13, kArrayFloat = 14, kArrayBool = 15
};
bool IsArray(uint8_t type);
uint8_t ElementType(uint8_t type);  // an array's element type; a scalar's own
const char* TypeName(uint8_t type);  // "Object", "Int", "Int[]", ...; null for an unknown byte
bool TypeFromName(const std::string& name, uint8_t* type);

struct Property {
    std::string name;  // as stored (UTF-8 for new text; older plugins hold Windows-1252)
    uint8_t type = 0;
    bool hasStatus = false;
    uint8_t status = 1;
    bool hasValue = true;      // false: the layout holds no value (type 0, an unknown type, an array before version 5)
    std::vector<Bytes> items;  // each value's bytes: one for a scalar, one per element for an array
};

struct Script {
    std::string name;
    bool hasFlags = false;
    uint8_t flags = 0;
    std::vector<Property> props;
};

struct Entry {  // INFO, PACK, SCEN begin / end fragments, one per set flag bit in bit order
    uint8_t unknown = 1;
    std::string script, fragment;
};
struct PerkEntry {
    uint32_t index = 0;
    uint8_t unknown = 1;
    std::string script, fragment;
};
struct QuestEntry {
    uint32_t stageWord = 0;  // stage (low 16 bits) and an unknown 16 bits
    uint32_t log = 0;
    uint8_t unknown = 1;
    std::string script, fragment;
};
struct PhaseEntry {
    uint8_t kind = 1;  // 0 Action, 1 OnStart, 2 OnCompletion
    uint32_t index = 0;
    uint8_t unknown = 1;
    std::string script, fragment;
};
struct Alias {
    Bytes object;  // 8 bytes, in the VMAD's object format
    uint16_t version = 5;
    uint16_t format = 2;
    std::vector<Script> scripts;  // version 2 and later
};

struct Fragments {
    bool present = false;
    uint8_t unknown = 2;   // the first byte (QUST: the fragment version)
    uint8_t flags = 0;     // INFO, PACK, SCEN
    std::string file;
    std::vector<Entry> entries;
    std::vector<PerkEntry> perk;
    std::vector<QuestEntry> quest;
    std::vector<Alias> aliases;  // QUST, fragment version 2 and later
    std::vector<PhaseEntry> phases;
};

struct Vmad {
    std::string rt;  // the record type: decides the fragment layout
    uint16_t version = 5;
    uint16_t format = 2;
    std::vector<Script> scripts;
    Fragments frag;
    Bytes tail;  // bytes past what the layout reads, kept
};

// Types whose VMAD may end with a fragment section.
bool HasFragmentLayout(const std::string& rt);

// False with a reason when the bytes don't follow the layout. Versions 2 to 5 are read.
bool Parse(const std::string& rt, const uint8_t* data, size_t size, Vmad* out, std::string* why);
Bytes Write(const Vmad& v);

// One value's bytes, in the given object format (1: FormID first, 2: FormID last).
Bytes ObjectBytes(uint32_t formId, uint16_t alias, uint16_t unused, uint16_t format);
bool ObjectOf(const Bytes& b, uint16_t format, uint32_t* formId, uint16_t* alias, uint16_t* unused);
Bytes Str16(const std::string& s);

}  // namespace skqe::edit::vmad
