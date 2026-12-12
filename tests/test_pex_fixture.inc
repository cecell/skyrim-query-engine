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

// One instruction of a function body.
struct Op {
    char kind;          // 'k' a static call, 'a' Assign dest src, 'c' Cast dest src, 'j' Jmp offset
    std::string dest;
    CallArg src;
    int32_t offset = 0;
    StaticCall call;
};
inline Op Call(StaticCall c) { return {'k', "", {}, 0, std::move(c)}; }
inline Op Assign(const char* dest, CallArg src) { return {'a', dest, std::move(src), 0, {}}; }
inline Op Cast(const char* dest, CallArg src) { return {'c', dest, std::move(src), 0, {}}; }
inline Op Jmp(int32_t offset) { return {'j', "", {}, offset, {}}; }
// A function of a state ('' = the default one); or, with `getter`, the get accessor of the property `name`.
struct Fn {
    std::string name;
    std::vector<Op> code;
    std::string state = "";
    bool getter = false;
};
// A script variable with an integer initial value; `::<Prop>_var` is the hidden variable of the auto property <Prop>.
struct Var {
    std::string name;
    uint32_t initial;
};

// A compiled script named `name` with these variables and functions; `parent` is the script it extends.
inline std::string ScriptWith(const char* name, const std::vector<Var>& vars, const std::vector<Fn>& functions, const char* parent = "") {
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
    auto value = [&](const CallArg& a) {
        return a.kind == 's' ? pex::Value::string(str(a.text)) : a.kind == 'i' ? pex::Value::integer(a.number) : pex::Value::identifier(str(a.text));
    };
    for (const Var& v : vars) {
        pex::Variable var;
        var.name = str(v.name);
        var.type = str("Int");
        var.initial = pex::Value::integer(static_cast<int32_t>(v.initial));
        o.variables.push_back(var);
        if (v.name.size() > 6 && v.name.compare(0, 2, "::") == 0) {
            pex::Property p;
            p.name = str(v.name.substr(2, v.name.size() - 6));
            p.type = str("Int");
            p.docString = empty;
            p.flags = pex::kPropRead | pex::kPropWrite | pex::kPropAutoVar;
            p.autoVar = var.name;
            o.properties.push_back(p);
        }
    }
    for (const Fn& f : functions) {
        pex::Function body;
        body.returnType = str(f.getter ? "Int" : "None");
        body.docString = empty;
        for (const Op& op : f.code) {
            pex::Instruction ins;
            if (op.kind == 'k') {
                ins.op = pex::Opcode::CallStatic;
                ins.args = {pex::Value::identifier(str(op.call.cls)), pex::Value::identifier(str(op.call.fn)), pex::Value::identifier(str("::temp0"))};
                for (const CallArg& a : op.call.args) ins.args.push_back(value(a));
            } else if (op.kind == 'j') {
                ins.op = pex::Opcode::Jmp;
                ins.args = {pex::Value::integer(op.offset)};
            } else {
                ins.op = op.kind == 'a' ? pex::Opcode::Assign : pex::Opcode::Cast;
                ins.args = {pex::Value::identifier(str(op.dest)), value(op.src)};
            }
            body.code.push_back(ins);
        }
        if (f.getter) {
            pex::Property p;
            p.name = str(f.name);
            p.type = str("Int");
            p.docString = empty;
            p.flags = pex::kPropRead;
            p.getter = body;
            o.properties.push_back(p);
            continue;
        }
        const pex::StrIdx stateName = str(f.state);
        size_t s = 0;
        while (s < o.states.size() && o.states[s].name != stateName) ++s;
        if (s == o.states.size()) {
            o.states.push_back({});
            o.states[s].name = stateName;
        }
        pex::NamedFunction nf;
        nf.name = str(f.name);
        nf.body = body;
        o.states[s].functions.push_back(nf);
    }
    sc.objects.push_back(o);
    std::vector<uint8_t> bytes;
    std::string err;
    CHECK(pex::write(sc, bytes, &err) == pex::Status::Ok);
    return std::string(bytes.begin(), bytes.end());
}

// A compiled script named `name` whose OnInit makes the given calls (Class.Function(arguments)).
inline std::string ScriptOf(const char* name, const std::vector<StaticCall>& calls, const char* parent = "") {
    Fn f{"OnInit", {}};
    for (const StaticCall& c : calls) f.code.push_back(Call(c));
    return ScriptWith(name, {}, {f}, parent);
}

inline CallArg S(const char* t) { return {'s', t, 0}; }
inline CallArg N(uint32_t v) { return {'i', "", static_cast<int32_t>(v)}; }
inline CallArg V(const char* t) { return {'v', t, 0}; }

}  // namespace pexfx
