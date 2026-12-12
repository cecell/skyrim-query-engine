// Compiled test scripts for the check-assets tests (written with the Papyrus writer, skqe-papyrus-tools): one script whose OnInit makes
// the given static calls, optionally extending another script. Included by test_asset_loaded.inc (skqe_tests) and test_check_assets.inc
// (skqeedit_tests); the including file has CHECK.
#pragma once
#include <papyrus/pex.hpp>

namespace pexfx {

// One argument of a static call: a text {kind 's', text}, a number {kind 'i', n}, a variable {kind 'v', name} (a variable no code
// assigns is a computed value to the reader).
struct CallArg {
    char kind;
    std::string text;
    int32_t number = 0;
};
struct StaticCall {
    std::string cls, fn;
    std::vector<CallArg> args;
};

// A compiled script named `name` whose OnInit makes the given calls (Class.Function(arguments)); `parent` is the script it extends.
inline std::string ScriptOf(const char* name, const std::vector<StaticCall>& calls, const char* parent = "") {
    namespace pex = papyrus::pex;
    pex::Script sc;
    auto str = [&](const std::string& t) {
        pex::StrIdx i = 0;
        sc.intern(t.c_str(), i);
        return i;
    };
    const pex::StrIdx empty = str("");
    sc.header.sourceName = std::string(name) + ".psc";
    sc.header.userName = "user";
    sc.header.computerName = "machine";
    pex::Object o;
    o.name = str(name);
    o.parent = parent[0] ? str(parent) : empty;
    o.docString = empty;
    o.autoState = empty;
    pex::State st;
    st.name = empty;
    pex::NamedFunction nf;
    nf.name = str("OnInit");
    nf.body.returnType = str("None");
    nf.body.docString = empty;
    for (const StaticCall& c : calls) {
        pex::Instruction ins;
        ins.op = pex::Opcode::CallStatic;
        ins.args = {pex::Value::identifier(str(c.cls)), pex::Value::identifier(str(c.fn)), pex::Value::identifier(str("::temp0"))};
        for (const CallArg& a : c.args)
            ins.args.push_back(a.kind == 's' ? pex::Value::string(str(a.text)) : a.kind == 'i' ? pex::Value::integer(a.number) : pex::Value::identifier(str(a.text)));
        nf.body.code.push_back(ins);
    }
    st.functions.push_back(nf);
    o.states.push_back(st);
    sc.objects.push_back(o);
    std::vector<uint8_t> bytes;
    std::string err;
    CHECK(pex::write(sc, bytes, &err) == pex::Status::Ok);
    return std::string(bytes.begin(), bytes.end());
}

inline CallArg S(const char* t) { return {'s', t, 0}; }
inline CallArg N(uint32_t v) { return {'i', "", static_cast<int32_t>(v)}; }
inline CallArg V(const char* t) { return {'v', t, 0}; }

}  // namespace pexfx
