// libFuzzer target: every input is tried as a plugin (index + decode every
// field of every record, and the validation rules on every record), a rule
// expression, a strings file, and a zlib stream. Built only with
// -DSKQE_FUZZ=ON (MSVC /fsanitize=fuzzer,address); see the wiki page Building-from-Source (Fuzzing).
//
//   skqe_fuzz corpus_dir [-max_total_time=600]
// patterns.json, validation_rules.csv, field_order.csv and persistence_reasons.csv are read from next to the exe.
// The persistence reasons (check rules and why) run on every input too.
#include <windows.h>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <limits>
#include <sstream>

#include "inflate.h"
#include "edit/document.h"
#include "edit/ops.h"
#include "edit/persistence.h"
#include "edit/validation.h"
#include "plugin.h"
#include "string_tables.h"

using namespace skqe;

namespace {

std::string NextToExe(const wchar_t* name) {
    wchar_t exe[MAX_PATH];
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::wstring path = exe;
    path = path.substr(0, path.find_last_of(L"\\/") + 1) + name;
    std::ifstream f(path, std::ios::binary);
    std::stringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

const PatternCatalog& Catalog() {
    static PatternCatalog cat = [] {
        wchar_t exe[MAX_PATH];
        GetModuleFileNameW(nullptr, exe, MAX_PATH);
        std::wstring path = exe;
        path = path.substr(0, path.find_last_of(L"\\/") + 1) + L"patterns.json";
        std::ifstream f(path, std::ios::binary);
        std::stringstream ss;
        ss << f.rdbuf();
        PatternCatalog c;
        std::string err;
        if (!c.Load(ss.str(), &err)) abort();  // a fuzzer without patterns tests nothing
        return c;
    }();
    return cat;
}

const edit::RuleSet& Rules() {
    static edit::RuleSet rules;
    static bool loaded = [] {
        std::string err;
        if (!rules.Load(NextToExe(L"validation_rules.csv"), &err)) abort();  // no rules: the layer is not fuzzed
        rules.Bind(Catalog());
        return true;
    }();
    (void)loaded;
    return rules;
}

const edit::EditData& Data() {
    static edit::EditData data = [] {
        wchar_t exe[MAX_PATH];
        GetModuleFileNameW(nullptr, exe, MAX_PATH);
        std::wstring dir = exe;
        dir = dir.substr(0, dir.find_last_of(L"\\/") + 1);
        edit::EditData d;
        std::string err;
        if (!edit::LoadEditData(dir, &Catalog(), &d, &err) || !d.persistence) abort();
        return d;
    }();
    return data;
}

void CollectRecords(const edit::Node& n, std::vector<const edit::Node*>* out) {
    for (const auto& c : n.children) {
        if (c->isGroup) CollectRecords(*c, out);
        else out->push_back(c.get());
    }
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    std::string err;
    if (auto plugin = Plugin::FromMemory(data, size, "Fuzz.esp", Catalog(), &err)) {
        const Plugin::FormIdMap formIds = [](uint32_t stored, const std::string&) {
            return Value::Int(stored);
        };
        for (const auto& r : plugin->records()) {
            for (const auto& f : plugin->Fields(r, &formIds)) {
                std::string json;
                WriteJson(f.value, &json);
            }
        }
    }
    // The writer's model: anything it reads must write back as it came, and a
    // record it can't split must only be reported.
    if (auto doc = edit::Document::FromMemory(data, size, "Fuzz.esp", &err)) {
        edit::Bytes out;
        edit::WriteOptions rebuild;
        rebuild.rebuildGroups = rebuild.rebuildRecords = true;
        if (doc->Serialize(&out, rebuild) && (out.size() != size || memcmp(out.data(), data, size) != 0)) abort();
        // The validation layer: every rule on every record (no masters' files: their targets are not judged).
        std::vector<const edit::Node*> recs;
        CollectRecords(doc->root(), &recs);
        if (!recs.empty()) recs.erase(recs.begin());  // TES4 is judged on its own
        edit::ValidationOptions vo;
        vo.rules = &Rules();
        vo.lowest = 2;
        vo.threads = 1;
        std::vector<std::vector<edit::RuleFinding>> per;
        std::vector<edit::RuleFinding> file;
        doc->Index();
        edit::ValidateRecords(*doc, recs, Catalog(), vo, [](uint32_t, std::string*) { return -1; }, {}, &per, &file, nullptr);
        // Persistence: the check rules (every one), and why on the first placed references.
        edit::Editor ed(doc.get(), &Data());
        std::vector<edit::PersistenceFinding> pf;
        std::vector<std::string> skipped;
        edit::CheckPersistence(ed, [](const std::string&) { return true; }, &pf, &skipped);
        int asked = 0;
        for (const edit::Node* n : recs) {
            if (asked >= 4 || !edit::IsPlacedReferenceType(edit::SigText(n->sig()))) continue;
            ++asked;
            edit::PersistenceResult r = edit::PersistenceReasonsOf(ed, n->formId(), edit::PersistenceScope{});
            std::string j;
            WriteJson(edit::PersistenceJson(r), &j);
            edit::PersistenceReport(r);
            edit::PersistencePayload("make_persistent", "q", {r});
        }
    }
    // The rule evaluator: the input as an expression, judged with a few values of v.
    if (size > 0 && size <= 2048) {
        const std::string expr(reinterpret_cast<const char*>(data), size);
        static const double vs[] = {0, 1, -1, 4294967295.0, -9.3e18, 3.4028234663852886e+38, std::numeric_limits<double>::quiet_NaN()};
        bool r = false;
        for (double v : vs) edit::EvaluateForTest(expr, v, &r);
    }
    if (size > 1) {
        StringTables t;
        t.Parse(data[0] % 3, data + 1, size - 1);
    }
    if (size > 4) {
        std::vector<uint8_t> out;
        uint32_t claim = data[0] | (data[1] << 8) | (data[2] << 16) | (static_cast<uint32_t>(data[3]) << 24);
        ZlibInflate(data + 4, size - 4, claim, &out);
    }
    return 0;
}
