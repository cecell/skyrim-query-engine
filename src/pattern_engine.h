// Decodes Skyrim SE subrecords into named fields using the pattern DSL of
// working_patterns.json. A C++ port of the Rust pattern-engine crate the
// reference database is built with; its output values match that engine's
// ParsedValue exactly (formids as "[XXXXXXXX]", localized strings as
// "[LSTRING:0xXXXXXXXX]", byte runs as upper-case hex).
#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "pattern_value.h"

namespace skqe {

class PatternError : public std::runtime_error {
public:
    // Overread is the one error an open-ended repeat treats as its end.
    PatternError(bool overread, const std::string& what) : std::runtime_error(what), overread_(overread) {}
    bool overread() const { return overread_; }

private:
    bool overread_;
};

struct Pattern;

// One decode's context, bound at the root scope as $@RT, $@FSIG, ...
struct DecodeContext {
    std::string rt;       // record signature
    std::string fsig;     // subrecord signature, or "Record Header"
    int64_t formVersion = 0;
    bool localized = true;
    std::optional<int64_t> epft;  // PERK only: first byte of the last EPFT
    std::string edidPrefix;       // GMST only: first letter of the EDID, lower case
    std::string lastAnam;         // PACK only: text of the ANAM before this subrecord
    // The signatures of the record's subrecords before this one, in file order,
    // 4 characters each (XXXX size markers left out): $@PREV and $@LAST:A,B read it.
    std::string prior;
    // Apply each leaf's display transform ("disp") to the value. Off for every
    // reader that writes or compares: a displayed value need not give the bytes back.
    bool display = false;
};

// Keeps a DecodeContext while a record's subrecords are walked in file order, so
// every reader picks union arms the same way. Next() before decoding a subrecord
// (its bytes known); an encoder, which knows the bytes only afterwards, calls
// Begin() before and Seen() after.
class RecordContext {
public:
    RecordContext(const std::string& rt, int64_t formVersion, bool localized);
    const DecodeContext& Next(const std::string& fs, const uint8_t* data, size_t size) {
        Begin(fs);
        Seen(data, size);
        return ctx_;
    }
    const DecodeContext& Begin(const std::string& fs);
    void Seen(const uint8_t* data, size_t size);
    const DecodeContext& ctx() const { return ctx_; }
    DecodeContext& ctx() { return ctx_; }

private:
    DecodeContext ctx_;
    std::string pending_;  // the subrecord Begin named, added to `prior` at the next Begin
    int64_t lastEpft_ = 0;
};

// Compiles a pattern from its JSON form. Throws PatternError on a bad shape.
std::shared_ptr<const Pattern> CompilePattern(const Value& json);

// Decodes one subrecord payload. Throws PatternError when the bytes do not
// fit the pattern.
Value DecodeSubrecord(const Pattern& pattern, const uint8_t* data, size_t size, const DecodeContext& ctx);

// One decoded value and where its bytes are. `path` follows the decoded value
// the way Select does ("damage", "[2].level", "" for the value itself).
struct TraceLeaf {
    std::string path;
    size_t offset = 0;
    size_t size = 0;
    const Pattern* pattern = nullptr;  // null for a list's count prefix ("#count")
    Value value;
    bool bound = false;  // kept under a name later nodes can read: changing it can change their layout
    size_t slot = 0;     // a value that is the whole body of a fixed-length window: the window's length (else 0)
};

// DecodeSubrecord, also reporting every value's byte range. The same code does
// both, so the two cannot disagree. Bytes a `skip` passes and bytes past the
// end of the pattern belong to no leaf.
Value TraceSubrecord(const Pattern& pattern, const uint8_t* data, size_t size, const DecodeContext& ctx,
                     std::vector<TraceLeaf>* leaves);

// The validation layer's view of a pattern. A catalog path names nodes by the pattern's own structure:
// "[3]/default/repeat/seq[1]/case*" (seq items by index; union arms by name: default, caseN, case* = every
// case, case(a|b) those cases; repeat and opt by name; "#count" a list's element count). `id` names a member below where the path
// ends (or an "as" name). Without a path or id: a list's elements, or with `whole` the subrecord's value.
struct PathTarget {
    const Pattern* node = nullptr;
    bool count = false;  // the number of elements of the list `node`
};
// A path that no longer fits the pattern falls back to the member `id` names when one member has it (any
// number for a path through union arms); *byId says so.
// With `rt`, a union on the record type ($@RT) takes only that type's arm: a path naming another arm resolves to
// nothing.
std::vector<PathTarget> ResolvePatternPath(const Pattern& root, const std::string& path, const std::string& id, bool whole,
                                           bool* byId = nullptr, const std::string& rt = "");

// The members whose values select the union arms a path names explicitly (caseN, case(a|b)): the ids of the
// members bound to those unions' selectors ("as"). A default or case* arm adds none.
std::vector<std::string> PathArmSelectors(const Pattern& root, const std::string& path);

// One value a wanted node decoded, as stored: the number behind an enum, flags or a FormID (formId set), a
// bool as 0 / 1, a "Default" float as the largest float; a structure as DecodeSubrecord gives it.
struct NodeHit {
    const Pattern* node = nullptr;
    Value value;
    bool formId = false;
    bool f32 = false;  // a float32 leaf (compare as the decimal the Creation Kit shows)
};
// DecodeSubrecord that also reports, in decode order, every value one of `want`'s nodes decodes (a list's
// element node once per element; only the union arm the data selects).
Value CollectSubrecord(const Pattern& pattern, const uint8_t* data, size_t size, const DecodeContext& ctx,
                       const std::unordered_set<const Pattern*>& want, std::vector<NodeHit>* hits);

// What a decoded value cannot say, recorded per field when a database is built
// for rebuilding (build-db --with rebuild) and used by EncodeSubrecord. `ordinal`
// numbers the pattern's steps in decode order, so a rebuild applies each event at
// the step it came from.
enum class FieldEventKind : uint8_t {
    LeafRaw = 1,    // the value does not give these exact bytes back (rounded, unnamed flag bits, NaN, odd FormID...)
    LString = 2,    // the string ID (u32) behind a localized text
    TextUtf8 = 3,   // text stored as UTF-8 rather than the default Windows-1252
    TextNoNul = 4,  // a zero-terminated text with no terminator
    Gap = 5,        // non-zero bytes of a skip
    OptNull = 6,    // an optional part that is present though its value reads as null
    WindowPad = 7,  // bytes of a window its contents do not reach
    NegZero = 8,    // a float that is -0.0: SQLite stores it as 0.0
    PeekFloat = 9,  // a read-ahead union took its float arm for a whole number
};

struct FieldEvent {
    uint32_t ordinal = 0;
    FieldEventKind kind = FieldEventKind::LeafRaw;
    std::string data;
};

struct FieldCapture {
    std::vector<FieldEvent> events;  // in ordinal order
    std::string tail;                // bytes past the end of the pattern
    bool hasSize = false;            // the pattern reads $_remaining: the field's size is needed to pick arms
    uint32_t size = 0;
};

// Whether a stored FormID comes back exactly from its database key.
using FormIdCanon = std::function<bool(uint32_t stored)>;

// DecodeSubrecord that also fills `capture`.
Value CaptureSubrecord(const Pattern& pattern, const uint8_t* data, size_t size, const DecodeContext& ctx,
                       const FormIdCanon& canon, FieldCapture* capture);

// A union with explicit cases whose default is the catalogue's raw bytes under the reserved id "unexpected_size": a layout the catalogue does not
// know. `selector` is what picks the arm ("$_remaining": the field's size in bytes), `cases` the keys it knows.
struct UnknownLayout {
    const Pattern* pattern = nullptr;
    std::string selector;
    std::vector<std::string> cases;
};

// While one of these lives, every decode on this thread that takes such a default adds one entry (per union) to
// *sink. Wrap a CaptureSubrecord / TraceSubrecord / DecodeSubrecord call in it.
class UnknownLayoutScope {
public:
    explicit UnknownLayoutScope(std::vector<UnknownLayout>* sink);
    ~UnknownLayoutScope();
    UnknownLayoutScope(const UnknownLayoutScope&) = delete;
    UnknownLayoutScope& operator=(const UnknownLayoutScope&) = delete;

private:
    std::vector<UnknownLayout>* previous_;
};

// The bytes of a whole field from its value and its events: the inverse of
// CaptureSubrecord. `value` is as build-db stores it (FormIDs as form keys,
// localized strings as text). `formKey` turns a key back into the stored
// number; `size` is the field's size when known. False with *err when the value
// doesn't fit the pattern.
bool EncodeSubrecord(const Pattern& pattern, const Value& value, const DecodeContext& ctx,
                     const std::vector<FieldEvent>& events, const std::function<bool(int64_t, uint32_t*)>& formKey,
                     std::optional<uint32_t> size, std::vector<uint8_t>* out, std::string* err);

// The bytes for a new value of one leaf. `cur` is what the leaf holds now
// (flags keep the bits nobody named). Inputs, by type: numbers (also in a
// string, decimal or 0x...), text as UTF-8, enum names, flag names as a list or
// {"add":[...],"remove":[...]}, hex for byte runs; any type takes "raw:<hex>"
// for exact bytes. False with *err when the value does not fit. A FormID is the
// stored number: resolving Owner.esm:XXXXXX is the caller's.
// Text keeps the encoding the old text shows (Windows-1252 where every
// character has a place there, else UTF-8). With utf8Text (the editing ops), as xEdit splits it: translatable text (an
// lstring leaf, or a zstring `translatable` marks) and a VMAD String property value are UTF-8; every other text (a zstring
// or counted string: file paths, identifiers, VMAD names, 3D names, condition strings) is Windows-1252, refused when a
// character has no code there; input that is no UTF-8, or holds a NUL, is refused. Text the field already holds and that
// reads as the input
// keeps its stored bytes.
bool EncodeLeaf(const Pattern& leaf, const Value& input, const uint8_t* cur, size_t curSize, bool localized,
                std::vector<uint8_t>* out, std::string* err, bool utf8Text = false, bool translatable = false);
// The zstring fields xEdit treats as translatable text (UTF-8 with the editing ops): TES4 CNAM / SNAM, QUST FLTR.
bool TranslatableZstring(const std::string& rt, const std::string& sig);
// UTF-8 text as Windows-1252 (every character must have a code there: no best fit, no '?'); false with *why otherwise.
bool TextTo1252(const std::string& utf8, std::string* out, std::string* why);
bool LeafIsFormId(const Pattern& leaf);
bool LeafIsByteRun(const Pattern& leaf);
// The leaf always takes the same number of bytes (a number, flags, a byte run of a set length): a write of
// another length is not a value of it.
bool LeafHasFixedSize(const Pattern& leaf);
// The input names one of an enum leaf's "aliases" (an earlier name it still takes), not one of its names.
bool IsEnumAlias(const Pattern& leaf, const Value& input);
// The leaf's type, as the catalog names it: "uint32", "formid", "flags", "bytes"...
// A member of a packed integer is "packed_uint", "packed_int" or "packed_bool";
// its leaf covers the whole integer and EncodeLeaf changes only its bits.
std::string LeafTypeName(const Pattern& leaf);
// The leaf's display transform ("x255", "1/x", "/24 if:type=1,3", ...), or "".
std::string LeafDisplay(const Pattern& leaf);
// A display transform applied to a raw number. `sibling` looks up another
// member of the same structure by name (for an "if:" condition); it may be
// null. False when the transform does not apply (the condition fails, or the
// value is not a number): *out is then the raw value.
bool ApplyDisplay(const std::string& disp, const Value& raw, const std::function<const Value*(const std::string&)>& sibling,
                  Value* out);
// The transform text is well formed (what the catalog loader checks).
bool ValidDisplay(const std::string& disp, std::string* why);
// The pattern is one value, not a structure: a whole subrecord can be encoded from it.
bool PatternIsLeaf(const Pattern& pattern);
// The pattern is a list of FormIDs and nothing else, as long as the subrecord: no fixed count, no count prefix.
bool PatternIsFormIdList(const Pattern& pattern);

// What one leaf pattern says about the values it takes, from the pattern alone: what describing a field and reading
// an edit's input need. Numbers in the units the value is given in (a *_div100 leaf's range is its shown range).
struct LeafFacts {
    std::string type;    // LeafTypeName
    int width = 0;       // bytes it is stored in (a packed member: its integer's); 0 when it varies
    int bitLo = 0;       // a packed member: its bits
    int bitWidth = 0;
    bool isSigned = false;
    bool hasRange = false;
    bool integral = false;   // the range is of integers
    double lo = 0, hi = 0;   // the range, when hasRange
    std::vector<std::pair<int64_t, std::string>> enumNames;    // an enum's names, by value
    std::vector<std::pair<std::string, int64_t>> enumAliases;  // earlier names it still takes
    std::vector<std::pair<int, std::string>> flagNames;        // a bitfield's named bits
    uint32_t freeBits = 0;   // a packed integer's bits no member names (its _unnamed_bits leaf)
    std::string disp;        // the display transform, if any
};
LeafFacts FactsOfLeaf(const Pattern& leaf);
// Every leaf a pattern can give, with the path a trace would give it ("[n]" for any item of a list), every union
// arm's (one per path and value type: arms that hold different kinds of value at one path list each). In pattern
// order. With rt, a union on the record type ($@RT) gives only that type's own arm (or its default).
void StaticLeaves(const Pattern& pattern, std::vector<std::pair<std::string, const Pattern*>>* out, const std::string& rt = "");

// The counts a subrecord keeps for its own lists: the leaves whose value says how many elements a repeat of the same
// pattern reads ("n":"$var"; `names` the leaf's id), and whether a repeat carries a count prefix of its own. A subrecord
// whose pattern has either reads to its end exactly when its counts match its lists.
struct PatternCounts {
    std::vector<const Pattern*> leaves;
    std::vector<std::string> names;
    bool prefixed = false;
    bool any() const { return !leaves.empty() || prefixed; }
    bool IsCountLeaf(const Pattern* leaf) const {
        for (const Pattern* p : leaves)
            if (p == leaf) return true;
        return false;
    }
};
PatternCounts CountsOfPattern(const Pattern& pattern);

// The shape of what a pattern decodes to, worked out from the pattern alone
// (the decoder's output rules applied statically). build-db generates its
// tables from it.
struct Shape {
    enum class Kind {
        Unknown,  // a union whose arms disagree: any value
        Int, Real, Text, Bool,
        FormId,   // "[XXXXXXXX]"
        LString,  // "[LSTRING:0x...]", or text when not localized
        Marker,   // empty_marker: present or not
        Flags,    // bitfield: list of set flag names
        Bytes,    // raw byte run (hex text in exports)
        Uint64,   // uint64: decimal text in exports
        List,     // repeat: elem[0] is the element shape
        Map,      // labeled seq: fields by name
        Tuple,    // unlabeled seq / colour: a list, fields by position
    };
    Kind kind = Kind::Unknown;
    std::vector<std::pair<std::string, Shape>> fields;
    std::vector<Shape> elem;
    std::string disp;  // a leaf's display transform, or "" (arms of a union that disagree: "")
};
Shape ShapeOf(const Pattern& pattern);

// The pattern catalog: "<RT>.<SUBRECORD>" -> compiled pattern, plus the
// "<RT>.Record Header" pseudo-keys.
class PatternCatalog {
public:
    // Loads working_patterns.json: an object of key -> string, each string
    // itself JSON (or a bare primitive name). Keys starting with "_" are
    // skipped.
    bool Load(const std::string& jsonText, std::string* error);
    const Pattern* Find(const std::string& rt, const std::string& fs) const;
    size_t size() const { return byKey_.size(); }
    // Replaces (or adds) one pattern; `json` as in the file.
    bool Override(const std::string& key, const std::string& json, std::string* error);
    // "strings", "dlstrings" or "ilstrings" for a localized field (from the
    // optional "_lstrings" object), or empty.
    std::string LstringClass(const std::string& rt, const std::string& fs) const;
    // Whether any field of the record type is localized text.
    bool HasLstrings(const std::string& rt) const { return lstringTypes_.count(rt) != 0; }
    // Every "<RT>.<SUBRECORD>" key, sorted.
    std::vector<std::string> Keys() const;
    // From the optional "_multi" list: the subrecord can occur more than once
    // in one record.
    bool IsMulti(const std::string& rt, const std::string& fs) const;
    // From the optional "_display" object: xEdit's name for it, or empty.
    std::string Display(const std::string& rt, const std::string& fs) const;
    // From the optional "_names" object: names for the items of an unlabeled
    // tuple at `where` in the subrecord's value ("" the value itself, "[]"
    // each list element), for "RT.FS" or else "*.FS". nullptr = none.
    const std::vector<std::string>* Names(const std::string& rt, const std::string& fs, const std::string& where) const;

private:
    std::unordered_map<std::string, std::shared_ptr<const Pattern>> byKey_;
    std::unordered_map<std::string, std::shared_ptr<const Pattern>> compiledByText_;  // pattern text -> its compiled pattern, shared by equal texts
    std::unordered_map<std::string, std::string> lstringClass_;
    std::set<std::string> lstringTypes_;
    std::unordered_map<std::string, std::string> display_;
    std::unordered_map<std::string, std::unordered_map<std::string, std::vector<std::string>>> names_;
    std::set<std::string> multi_;
};

}  // namespace skqe
