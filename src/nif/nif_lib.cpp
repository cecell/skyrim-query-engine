#include "nif/nif_lib.h"

#include <cstdio>
#include <cstring>

#ifdef SKQE_NIF_FFI
#include "nif_api.h"
#endif

#ifndef SKQE_NIF_FFI_COMMIT
#define SKQE_NIF_FFI_COMMIT ""
#endif

namespace skqe {
namespace nif {

namespace {

#ifdef SKQE_NIF_FFI

// A buffer the library returned, freed with its own nif_free.
struct Owned {
    void* p = nullptr;
    Owned() = default;
    Owned(const Owned&) = delete;
    Owned& operator=(const Owned&) = delete;
    ~Owned() { nif_free(p); }
};

Error MakeError(int rc, char* err) {
    Owned msg;
    msg.p = err;
    Error e;
    e.code = rc;
    if (rc != kOk) e.message = err ? err : "";
    return e;
}

#endif

Error NotBuilt() {
    Error e;
    e.code = kNotBuilt;
    e.message = "NIF support not built";
    return e;
}

Error BadResult(const std::string& why) {
    Error e;
    e.code = kBadResult;
    e.message = "the NIF library's result could not be read: " + why;
    return e;
}

// A JSON number as float (the library writes raw f32 in its shortest form).
bool AsFloat(const Value* v, float* out) {
    if (!v) return false;
    if (v->kind() == Value::Kind::Float) *out = static_cast<float>(v->AsFloat());
    else if (v->kind() == Value::Kind::Int) *out = static_cast<float>(v->AsInt());
    else return false;
    return true;
}

int64_t AsInt(const Value* v, int64_t dflt = 0) {
    int64_t i = dflt;
    if (v && v->ToInt(&i)) return i;
    return dflt;
}

std::string AsText(const Value* v) { return v && v->IsString() ? v->AsString() : std::string(); }

}  // namespace

bool BoxFromJson(const Value* v, Box* out) {
    *out = Box();
    if (!v || v->kind() != Value::Kind::Map) return false;
    const Value *lo = v->Find("min"), *hi = v->Find("max");
    if (!lo || !hi || lo->kind() != Value::Kind::List || hi->kind() != Value::Kind::List || lo->Items().size() != 3 ||
        hi->Items().size() != 3)
        return false;
    for (int i = 0; i < 3; ++i) {
        if (!AsFloat(&lo->Items()[i], &out->min[i]) || !AsFloat(&hi->Items()[i], &out->max[i])) return false;
    }
    out->valid = true;
    return true;
}

const char* Error::CodeName() const {
    switch (code) {
        case kOk: return "ok";
        case kInvalidArg: return "invalid_arg";
        case kParse: return "parse";
        case kUnsupportedFormat: return "unsupported_format";
        case kPanic: return "internal";
        case kTooLarge: return "too_large";
        case kUnsupportedFlags: return "unsupported_flags";
        case kRefused: return "refused";
        case kNotRepresentable: return "not_representable";
        case kInvalidMap: return "invalid_map";
        case kInvalidOptions: return "invalid_options";
        case kNotBuilt: return "not_built";
        case kBadResult: return "bad_result";
        default: return "unknown";
    }
}

std::string Error::Describe() const {
    if (code == kOk) return "ok";
    if (code == kNotBuilt) return message;
    return std::string(CodeName()) + ": " + message;
}

bool Built() {
#ifdef SKQE_NIF_FFI
    return true;
#else
    return false;
#endif
}

const char* PinnedCommit() { return Built() ? SKQE_NIF_FFI_COMMIT : ""; }

std::string LibraryVersion() {
#ifdef SKQE_NIF_FFI
    return nif_version();
#else
    return std::string();
#endif
}

std::string VersionLine() {
    if (!Built()) return "NIF support not built";
    std::string c = PinnedCommit();
    return LibraryVersion() + (c.empty() ? "" : " (" + c.substr(0, 12) + ")");
}

bool ParseWhat(const std::string& list, uint32_t* flags, std::string* error) {
    struct Name {
        const char* name;
        uint32_t bit;
    };
    static const Name kNames[] = {{"header", kWhatHeader},       {"bounds", kWhatBounds},       {"textures", kWhatTextures},
                                  {"strings", kWhatStrings},     {"skin", kWhatSkin},           {"extra", kWhatExtraData},
                                  {"extra_data", kWhatExtraData}, {"collision", kWhatCollision}, {"all", kWhatAll}};
    uint32_t f = 0;
    size_t pos = 0;
    while (pos <= list.size()) {
        size_t comma = list.find(',', pos);
        if (comma == std::string::npos) comma = list.size();
        std::string tok = list.substr(pos, comma - pos);
        while (!tok.empty() && tok.front() == ' ') tok.erase(0, 1);
        while (!tok.empty() && tok.back() == ' ') tok.pop_back();
        pos = comma + 1;
        if (tok.empty()) continue;
        bool found = false;
        for (const Name& n : kNames) {
            if (tok == n.name) {
                f |= n.bit;
                found = true;
                break;
            }
        }
        if (!found) {
            if (error) *error = "unknown section \"" + tok + "\" (header, bounds, textures, strings, skin, extra, collision, all)";
            return false;
        }
    }
    if (!f) {
        if (error) *error = "no sections named";
        return false;
    }
    *flags = f;
    return true;
}

Error Inspect(const uint8_t* d, size_t n, uint32_t what, std::string* json) {
    if (json) json->clear();
#ifdef SKQE_NIF_FFI
    char* out = nullptr;
    char* err = nullptr;
    int rc = nif_inspect(d, n, what, &out, &err);
    Owned o;
    o.p = out;
    Error e = MakeError(rc, err);
    if (e.ok() && json) *json = out ? out : "";
    return e;
#else
    (void)d, (void)n, (void)what, (void)json;
    return NotBuilt();
#endif
}

Error InspectValue(const uint8_t* d, size_t n, uint32_t what, Value* out) {
    std::string json;
    Error e = Inspect(d, n, what, &json);
    if (!e.ok()) return e;
    std::string perr;
    if (!ParseJson(json, out, &perr)) return BadResult(perr);
    return e;
}

Error NifBounds(const uint8_t* d, size_t n, Bounds* out) {
    *out = Bounds();
    Value root;
    Error e = InspectValue(d, n, kWhatBounds, &root);
    if (!e.ok()) return e;
    const Value* b = root.Find("bounds");
    if (!b || b->kind() != Value::Kind::Map) return BadResult("no \"bounds\" object");
    BoxFromJson(b->Find("aabb"), &out->aabb);
    BoxFromJson(b->Find("aabb_visible_only"), &out->visibleOnly);
    BoxFromJson(b->Find("aabb_root_transform_applied"), &out->rootApplied);
    BoxFromJson(b->Find("aabb_active_branch_only"), &out->activeBranchOnly);
    if (const Value* sn = b->Find("switch_nodes"); sn && sn->kind() == Value::Kind::List) out->switchNodes = static_cast<int64_t>(sn->Items().size());
    if (const Value* shapes = b->Find("shapes"); shapes && shapes->kind() == Value::Kind::List) {
        for (const Value& s : shapes->Items()) {
            ShapeBox sb;
            sb.block = AsInt(s.Find("block"), -1);
            sb.name = AsText(s.Find("name"));
            sb.type = AsText(s.Find("type"));
            sb.placement = AsText(s.Find("placement"));
            sb.hidden = s.Find("hidden") && s.Find("hidden")->AsBool();
            if (const Value* ab = s.Find("active_branch"); ab && ab->kind() == Value::Kind::Bool) sb.activeBranch = ab->AsBool();
            sb.skinned = s.Find("skinned") && s.Find("skinned")->AsBool();
            sb.vertices = AsInt(s.Find("vertex_count"));
            BoxFromJson(s.Find("aabb"), &sb.box);
            out->shapes.push_back(std::move(sb));
        }
    }
    if (const Value* sk = b->Find("skipped"); sk && sk->kind() == Value::Kind::List) {
        for (const Value& s : sk->Items())
            out->skipped.push_back(AsText(s.Find("name")) + " (" + AsText(s.Find("type")) + "): " + AsText(s.Find("reason")));
    }
    return e;
}

Error NifTextures(const uint8_t* d, size_t n, std::vector<ShapeTextures>* out) {
    out->clear();
    Value root;
    Error e = InspectValue(d, n, kWhatTextures, &root);
    if (!e.ok()) return e;
    const Value* t = root.Find("textures");
    if (!t || t->kind() != Value::Kind::List) return BadResult("no \"textures\" list");
    for (const Value& s : t->Items()) {
        ShapeTextures st;
        st.shapeBlock = AsInt(s.Find("shape_block"), -1);
        st.shapeName = AsText(s.Find("shape_name"));
        st.shapeType = AsText(s.Find("shape_type"));
        st.shaderType = AsText(s.Find("shader_block_type"));
        st.materialPath = AsText(s.Find("material_path"));
        st.effectSource = AsText(s.Find("effect_source_texture"));
        st.effectGreyscale = AsText(s.Find("effect_greyscale_texture"));
        if (const Value* slots = s.Find("slots"); slots && slots->kind() == Value::Kind::List) {
            for (const Value& sl : slots->Items())
                st.slots.emplace_back(static_cast<int>(AsInt(sl.Find("slot"))), AsText(sl.Find("path")));
        }
        out->push_back(std::move(st));
    }
    return e;
}

Error NifReplaceStringsJson(const uint8_t* d, size_t n, const std::string& mapJson, std::vector<uint8_t>* out,
                            ReplaceReport* report) {
#ifdef SKQE_NIF_FFI
    out->clear();
    if (report) *report = ReplaceReport();
    uint8_t* buf = nullptr;
    size_t len = 0;
    char* rep = nullptr;
    char* err = nullptr;
    int rc = nif_replace_strings(d, n, mapJson.c_str(), &buf, &len, &rep, &err);
    Owned ob, orep;
    ob.p = buf;
    orep.p = rep;
    Error e = MakeError(rc, err);
    if (!e.ok()) return e;
    if (buf) out->assign(buf, buf + len);
    if (report) {
        *report = ReplaceReport();
        report->json = rep ? rep : "";
        Value v;
        std::string perr;
        if (!rep || !ParseJson(report->json, &v, &perr)) {
            out->clear();
            return BadResult("the replace report: " + perr);
        }
        {
            report->replaced = AsInt(v.Find("replaced_count"));
            if (const Value* r = v.Find("refused"); r && r->kind() == Value::Kind::List) report->refused = static_cast<int64_t>(r->Items().size());
            if (const Value* s = v.Find("skipped_blocks"); s && s->kind() == Value::Kind::List)
                report->skippedBlocks = static_cast<int64_t>(s->Items().size());
        }
    }
    return e;
#else
    (void)d, (void)n, (void)mapJson, (void)out, (void)report;
    return NotBuilt();
#endif
}

Error NifReplaceStrings(const uint8_t* d, size_t n, const std::vector<std::pair<std::string, std::string>>& map,
                        std::vector<uint8_t>* out, ReplaceReport* report) {
    Value m = Value::Map();
    for (const auto& kv : map) m.Set(kv.first, Value::Str(kv.second));
    std::string json;
    WriteJson(m, &json);
    return NifReplaceStringsJson(d, n, json, out, report);
}

}  // namespace nif
}  // namespace skqe
