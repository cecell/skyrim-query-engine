// The validation layer of `skqe-w check`. See validation.h.
#include "edit/nav_scan.h"
#include "edit/crash_rules.h"
#include "edit/persistence.h"
#include "edit/validation.h"
#include "edit/counts.h"
#include "edit/nav_geometry.h"
#include "edit/cycles.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <set>
#include <thread>
#include <unordered_map>
#include <unordered_set>

#include "edit/record_body.h"

namespace skqe::edit {

// ---- values ------------------------------------------------------------------

namespace {

struct EV {
    enum K : uint8_t { None, Bool, Int, Float, Str, List } k = None;
    int64_t i = 0;
    double d = 0;
    std::string s;
    std::vector<EV> l;
    bool fid = false;  // Int: a FormID as stored
    bool hex = false;  // Str: a byte run in hex

    static EV MakeNone() { return EV{}; }
    static EV MakeBool(bool b) {
        EV e;
        e.k = Bool;
        e.i = b ? 1 : 0;
        return e;
    }
    static EV MakeInt(int64_t v) {
        EV e;
        e.k = Int;
        e.i = v;
        return e;
    }
    static EV MakeFloat(double v) {
        EV e;
        e.k = Float;
        e.d = v;
        return e;
    }
    static EV MakeStr(std::string v) {
        EV e;
        e.k = Str;
        e.s = std::move(v);
        return e;
    }
    static EV MakeList(std::vector<EV> v) {
        EV e;
        e.k = List;
        e.l = std::move(v);
        return e;
    }
    bool num() const { return k == Bool || k == Int || k == Float; }
    bool integral() const { return k == Bool || k == Int; }
    double asD() const { return k == Float ? d : static_cast<double>(i); }
};

enum class Cause { Other, NoRecord, Unreadable };

struct Unjudged {
    std::string why;
    Cause cause = Cause::Other;
};

[[noreturn]] void Cannot(const std::string& why, Cause cause = Cause::Other) { throw Unjudged{why, cause}; }

// int64 arithmetic that leaves int64 (Python has no limit) goes on as a float.
bool AddOverflows(int64_t a, int64_t b, int64_t* r) {
    if ((b > 0 && a > INT64_MAX - b) || (b < 0 && a < INT64_MIN - b)) return true;
    *r = a + b;
    return false;
}
bool SubOverflows(int64_t a, int64_t b, int64_t* r) {
    if ((b < 0 && a > INT64_MAX + b) || (b > 0 && a < INT64_MIN + b)) return true;
    *r = a - b;
    return false;
}
bool MulOverflows(int64_t a, int64_t b, int64_t* r) {
    if (a == 0 || b == 0) {
        *r = 0;
        return false;
    }
    if ((a == -1 && b == INT64_MIN) || (b == -1 && a == INT64_MIN)) return true;
    if (a > 0) {
        if (b > 0 ? a > INT64_MAX / b : b < INT64_MIN / a) return true;
    } else {
        if (b > 0 ? a < INT64_MIN / b : b < INT64_MAX / a) return true;
    }
    *r = a * b;
    return false;
}

bool Truth(const EV& e) {
    switch (e.k) {
        case EV::None: return false;
        case EV::Bool:
        case EV::Int: return e.i != 0;
        case EV::Float: return e.d != 0;
        case EV::Str: return !e.s.empty();
        case EV::List: return !e.l.empty();
    }
    return false;
}

bool Equal(const EV& a, const EV& b) {
    if (a.num() && b.num()) {
        if (a.integral() && b.integral()) return a.i == b.i;
        return a.asD() == b.asD();
    }
    if (a.k != b.k) return false;
    if (a.k == EV::None) return true;
    if (a.k == EV::Str) return a.s == b.s;
    if (a.k == EV::List) {
        if (a.l.size() != b.l.size()) return false;
        for (size_t i = 0; i < a.l.size(); ++i)
            if (!Equal(a.l[i], b.l[i])) return false;
        return true;
    }
    return false;
}

int Order(const EV& a, const EV& b) {
    if (a.num() && b.num()) {
        if (a.integral() && b.integral()) return a.i < b.i ? -1 : a.i > b.i ? 1 : 0;
        double x = a.asD(), y = b.asD();
        if (std::isnan(x) || std::isnan(y)) return 2;  // unordered: every ordering comparison is false
        return x < y ? -1 : x > y ? 1 : 0;
    }
    if (a.k == EV::Str && b.k == EV::Str) return a.s < b.s ? -1 : a.s > b.s ? 1 : 0;
    Cannot("values that do not compare");
}

// The decimal the Creation Kit shows for a float32 (0.01f is 0.0099999998 as a double; it shows 0.01).
double ShownFloat(double d) {
    if (!std::isfinite(d) || std::fabs(d) > 1e37) return d;  // the largest float stays exact (a "none" marker)
    const float f = static_cast<float>(d);
    char buf[48];
    for (int prec = 6; prec <= 9; ++prec) {
        snprintf(buf, sizeof(buf), "%.*g", prec, static_cast<double>(f));
        double back = std::strtod(buf, nullptr);
        if (static_cast<float>(back) == f) return back;
    }
    return d;
}

std::string FormatNumber(double d) {
    if (std::isnan(d)) return "NaN";
    if (std::isinf(d)) return d > 0 ? "inf" : "-inf";
    char buf[48];
    for (int prec = 6; prec <= 17; ++prec) {
        snprintf(buf, sizeof(buf), "%.*g", prec, d);
        if (std::strtod(buf, nullptr) == d) break;
    }
    return buf;
}

// A decoded value as an expression value: "[XXXXXXXX]" a FormID (0: none), a map its members in order.
EV FromValue(const Value& v) {
    switch (v.kind()) {
        case Value::Kind::Null: return EV::MakeNone();
        case Value::Kind::Bool: return EV::MakeBool(v.AsBool());
        case Value::Kind::Int: return EV::MakeInt(v.AsInt());
        case Value::Kind::Float: return EV::MakeFloat(v.AsFloat());
        case Value::Kind::String: {
            const std::string& s = v.AsString();
            if (s.size() == 10 && s.front() == '[' && s.back() == ']') {
                bool hex = true;
                for (size_t i = 1; i < 9; ++i) hex = hex && std::isxdigit(static_cast<unsigned char>(s[i]));
                if (hex) {
                    uint32_t x = static_cast<uint32_t>(std::strtoul(s.substr(1, 8).c_str(), nullptr, 16));
                    if (x == 0) return EV::MakeNone();
                    EV e = EV::MakeInt(x);
                    e.fid = true;
                    return e;
                }
            }
            return EV::MakeStr(s);
        }
        case Value::Kind::List: {
            std::vector<EV> l;
            for (const auto& x : v.Items()) l.push_back(FromValue(x));
            return EV::MakeList(std::move(l));
        }
        case Value::Kind::Map: {
            std::vector<EV> l;
            for (const auto& m : v.Members()) l.push_back(FromValue(m.second));
            return EV::MakeList(std::move(l));
        }
    }
    return EV::MakeNone();
}

// A byte run of up to 8 bytes as the little-endian number it holds (a rule compares it with numbers).
EV BytesAsNumber(const std::string& hex) {
    uint64_t x = 0;
    for (size_t i = 0; i + 1 < hex.size(); i += 2) x |= static_cast<uint64_t>(std::strtoul(hex.substr(i, 2).c_str(), nullptr, 16)) << (4 * i);
    return EV::MakeInt(static_cast<int64_t>(x));
}

EV FromHit(const NodeHit& h, bool count) {
    if (count) return EV::MakeInt(h.value.kind() == Value::Kind::List ? static_cast<int64_t>(h.value.Items().size()) : 0);
    if (h.formId) {
        int64_t x = h.value.AsInt();
        if (x == 0) return EV::MakeNone();
        EV e = EV::MakeInt(x);
        e.fid = true;
        return e;
    }
    EV e = FromValue(h.value);
    if (h.f32 && e.k == EV::Float) e.d = ShownFloat(e.d);
    if (e.k == EV::Str && h.node && LeafIsByteRun(*h.node)) e.hex = true;
    return e;
}

}  // namespace

// ---- expressions ---------------------------------------------------------------

struct ValidationExpr {
    enum class K { Lit, Name, Call, Unary, Bin, And, Or, Not, Cmp, IfElse, List, Index, Slice };
    K k = K::Lit;
    EV lit;
    std::string name;               // Name, Call (function), Unary / Bin (operator)
    std::vector<std::string> cmps;  // Cmp: the operators between kids
    std::vector<std::unique_ptr<ValidationExpr>> kids;
};

namespace {

using ExprPtr = std::unique_ptr<ValidationExpr>;

struct Tok {
    enum T { End, Num, Str, Name, Op } t = End;
    std::string text;
    EV num;
};

const std::set<std::string> kFunctions = {"f", "has", "count", "size", "n", "target_type", "isfinite", "isnan", "int", "abs",
                                          "round", "sum", "len", "min", "max", "all", "any"};

bool Lex(const std::string& s, std::vector<Tok>* out, std::string* err) {
    size_t i = 0;
    while (i < s.size()) {
        char c = s[i];
        if (c == ' ' || c == '\t') {
            ++i;
            continue;
        }
        Tok t;
        if (std::isdigit(static_cast<unsigned char>(c)) || (c == '.' && i + 1 < s.size() && std::isdigit(static_cast<unsigned char>(s[i + 1])))) {
            size_t j = i;
            if (c == '0' && i + 1 < s.size() && (s[i + 1] == 'x' || s[i + 1] == 'X')) {
                j = i + 2;
                while (j < s.size() && std::isxdigit(static_cast<unsigned char>(s[j]))) ++j;
                const std::string digits = s.substr(i + 2, j - i - 2);
                if (digits.empty()) {
                    *err = "0x without digits";
                    return false;
                }
                const uint64_t u = std::strtoull(digits.c_str(), nullptr, 16);
                const bool big = digits.size() > 16 || u > static_cast<uint64_t>(INT64_MAX);
                t.num = big ? EV::MakeFloat(std::strtod(("0x" + digits).c_str(), nullptr)) : EV::MakeInt(static_cast<int64_t>(u));
            } else {
                bool real = false;
                int dots = 0;
                while (j < s.size() && (std::isdigit(static_cast<unsigned char>(s[j])) || s[j] == '.')) {
                    if (s[j] == '.') ++dots;
                    real = real || s[j] == '.';
                    ++j;
                }
                if (dots > 1) {
                    *err = "a number with two decimal points";
                    return false;
                }
                if (j < s.size() && (s[j] == 'e' || s[j] == 'E')) {
                    real = true;
                    ++j;
                    if (j < s.size() && (s[j] == '+' || s[j] == '-')) ++j;
                    const size_t exp = j;
                    while (j < s.size() && std::isdigit(static_cast<unsigned char>(s[j]))) ++j;
                    if (j == exp) {
                        *err = "an exponent without digits";
                        return false;
                    }
                }
                std::string text = s.substr(i, j - i);
                if (!real) {
                    errno = 0;
                    long long x = std::strtoll(text.c_str(), nullptr, 10);
                    if (errno == ERANGE) t.num = EV::MakeFloat(std::strtod(text.c_str(), nullptr));  // past int64: a float
                    else t.num = EV::MakeInt(x);
                } else {
                    t.num = EV::MakeFloat(std::strtod(text.c_str(), nullptr));
                }
            }
            t.t = Tok::Num;
            i = j;
        } else if (c == '\'' || c == '"') {
            std::string v;
            size_t j = i + 1;
            while (j < s.size() && s[j] != c) {
                if (s[j] == '\\' && j + 1 < s.size()) {
                    char e = s[j + 1];
                    if (e == 'x') {
                        if (j + 3 >= s.size() || !std::isxdigit(static_cast<unsigned char>(s[j + 2])) ||
                            !std::isxdigit(static_cast<unsigned char>(s[j + 3]))) {
                            *err = "\\x needs two hex digits";
                            return false;
                        }
                        v += static_cast<char>(std::strtoul(s.substr(j + 2, 2).c_str(), nullptr, 16));
                        j += 4;
                        continue;
                    }
                    v += e == 'n' ? '\n' : e == 't' ? '\t' : e == '0' ? '\0' : e;
                    j += 2;
                    continue;
                }
                v += s[j++];
            }
            if (j >= s.size()) {
                *err = "unterminated text";
                return false;
            }
            t.t = Tok::Str;
            t.text = v;
            i = j + 1;
        } else if (std::isalpha(static_cast<unsigned char>(c)) || c == '_') {
            size_t j = i;
            while (j < s.size() && (std::isalnum(static_cast<unsigned char>(s[j])) || s[j] == '_')) ++j;
            t.t = Tok::Name;
            t.text = s.substr(i, j - i);
            i = j;
        } else {
            static const char* two[] = {"<=", ">=", "==", "!=", "//", "**", "<<", ">>"};
            t.t = Tok::Op;
            for (const char* o : two)
                if (s.compare(i, 2, o) == 0) t.text = o;
            if (t.text.empty()) {
                if (std::strchr("<>+-*/%&|^~()[]{},:", c) == nullptr) {
                    *err = std::string("unexpected character '") + c + "'";
                    return false;
                }
                t.text = std::string(1, c);
            }
            i += t.text.size();
        }
        out->push_back(std::move(t));
    }
    out->push_back(Tok{});
    return true;
}

class Parser {
public:
    explicit Parser(std::vector<Tok> toks) : t_(std::move(toks)) {}
    static constexpr size_t kMaxTokens = 1000;  // a rule's expression; more is refused
    static constexpr int kMaxDepth = 64;        // nesting (brackets, unary operators); deeper is refused
    ExprPtr Parse() {
        ExprPtr e = Test();
        if (t_[p_].t != Tok::End) Fail("unexpected '" + t_[p_].text + "'");
        return e;
    }

private:
    struct ParseError {
        std::string why;
    };
    [[noreturn]] void Fail(const std::string& why) { throw ParseError{why}; }
    bool IsOp(const char* o) const { return t_[p_].t == Tok::Op && t_[p_].text == o; }
    bool IsKw(const char* k) const { return t_[p_].t == Tok::Name && t_[p_].text == k; }
    void Expect(const char* o) {
        if (!IsOp(o)) Fail(std::string("expected '") + o + "'");
        ++p_;
    }
    static ExprPtr Node(ValidationExpr::K k, std::string name = {}) {
        auto e = std::make_unique<ValidationExpr>();
        e->k = k;
        e->name = std::move(name);
        return e;
    }
    struct Deeper {
        Parser& p;
        explicit Deeper(Parser& q) : p(q) {
            if (++p.depth_ > kMaxDepth) p.Fail("nested too deep (more than 64 levels)");
        }
        ~Deeper() { --p.depth_; }
    };
    ExprPtr Test() {
        Deeper d(*this);
        ExprPtr a = OrTest();
        if (IsKw("if")) {
            ++p_;
            ExprPtr c = OrTest();
            if (!IsKw("else")) Fail("expected 'else'");
            ++p_;
            ExprPtr b = Test();
            ExprPtr e = Node(ValidationExpr::K::IfElse);
            e->kids.push_back(std::move(c));
            e->kids.push_back(std::move(a));
            e->kids.push_back(std::move(b));
            return e;
        }
        return a;
    }
    ExprPtr OrTest() {
        ExprPtr a = AndTest();
        if (!IsKw("or")) return a;
        ExprPtr e = Node(ValidationExpr::K::Or);
        e->kids.push_back(std::move(a));
        while (IsKw("or")) {
            ++p_;
            e->kids.push_back(AndTest());
        }
        return e;
    }
    ExprPtr AndTest() {
        ExprPtr a = NotTest();
        if (!IsKw("and")) return a;
        ExprPtr e = Node(ValidationExpr::K::And);
        e->kids.push_back(std::move(a));
        while (IsKw("and")) {
            ++p_;
            e->kids.push_back(NotTest());
        }
        return e;
    }
    ExprPtr NotTest() {
        if (IsKw("not")) {
            ++p_;
            ExprPtr e = Node(ValidationExpr::K::Not);
            e->kids.push_back(NotTest());
            return e;
        }
        return Comparison();
    }
    bool CmpOp(std::string* op) {
        if (t_[p_].t == Tok::Op) {
            const std::string& o = t_[p_].text;
            if (o == "<" || o == ">" || o == "==" || o == ">=" || o == "<=" || o == "!=") {
                *op = o;
                ++p_;
                return true;
            }
            return false;
        }
        if (IsKw("in")) {
            ++p_;
            *op = "in";
            return true;
        }
        if (IsKw("not") && t_[p_ + 1].t == Tok::Name && t_[p_ + 1].text == "in") {
            p_ += 2;
            *op = "not in";
            return true;
        }
        if (IsKw("is")) {
            ++p_;
            if (IsKw("not")) {
                ++p_;
                *op = "is not";
            } else {
                *op = "is";
            }
            return true;
        }
        return false;
    }
    ExprPtr Comparison() {
        ExprPtr a = BitOr();
        std::string op;
        if (!CmpOp(&op)) return a;
        ExprPtr e = Node(ValidationExpr::K::Cmp);
        e->kids.push_back(std::move(a));
        do {
            e->cmps.push_back(op);
            e->kids.push_back(BitOr());
        } while (CmpOp(&op));
        return e;
    }
    ExprPtr Binary(ExprPtr (Parser::*next)(), std::initializer_list<const char*> ops) {
        ExprPtr a = (this->*next)();
        for (;;) {
            const char* hit = nullptr;
            for (const char* o : ops)
                if (IsOp(o)) hit = o;
            if (!hit) return a;
            ++p_;
            ExprPtr e = Node(ValidationExpr::K::Bin, hit);
            e->kids.push_back(std::move(a));
            e->kids.push_back((this->*next)());
            a = std::move(e);
        }
    }
    ExprPtr BitOr() { return Binary(&Parser::BitXor, {"|"}); }
    ExprPtr BitXor() { return Binary(&Parser::BitAnd, {"^"}); }
    ExprPtr BitAnd() { return Binary(&Parser::Shift, {"&"}); }
    ExprPtr Shift() { return Binary(&Parser::Arith, {"<<", ">>"}); }
    ExprPtr Arith() { return Binary(&Parser::Term, {"+", "-"}); }
    ExprPtr Term() { return Binary(&Parser::Factor, {"*", "/", "//", "%"}); }
    ExprPtr Factor() {
        Deeper d(*this);
        if (IsOp("-") || IsOp("+") || IsOp("~")) {
            std::string o = t_[p_++].text;
            ExprPtr e = Node(ValidationExpr::K::Unary, o);
            e->kids.push_back(Factor());
            return e;
        }
        return Power();
    }
    ExprPtr Power() {
        ExprPtr a = AtomExpr();
        if (IsOp("**")) {
            ++p_;
            ExprPtr e = Node(ValidationExpr::K::Bin, "**");
            e->kids.push_back(std::move(a));
            e->kids.push_back(Factor());
            return e;
        }
        return a;
    }
    ExprPtr AtomExpr() {
        ExprPtr a = Atom();
        for (;;) {
            if (IsOp("(")) {
                if (a->k != ValidationExpr::K::Name || !kFunctions.count(a->name)) Fail("only the known functions can be called");
                ++p_;
                ExprPtr e = Node(ValidationExpr::K::Call, a->name);
                if (!IsOp(")")) {
                    e->kids.push_back(Test());
                    while (IsOp(",")) {
                        ++p_;
                        e->kids.push_back(Test());
                    }
                }
                Expect(")");
                a = std::move(e);
            } else if (IsOp("[")) {
                ++p_;
                ExprPtr lo, hi;
                bool slice = false;
                if (!IsOp(":")) lo = Test();
                if (IsOp(":")) {
                    slice = true;
                    ++p_;
                    if (!IsOp("]")) hi = Test();
                }
                Expect("]");
                ExprPtr e = Node(slice ? ValidationExpr::K::Slice : ValidationExpr::K::Index);
                e->kids.push_back(std::move(a));
                if (slice) {
                    e->kids.push_back(lo ? std::move(lo) : nullptr);
                    e->kids.push_back(hi ? std::move(hi) : nullptr);
                } else {
                    e->kids.push_back(std::move(lo));
                }
                a = std::move(e);
            } else {
                return a;
            }
        }
    }
    ExprPtr Seq(const char* close) {
        ExprPtr e = Node(ValidationExpr::K::List);
        while (!IsOp(close)) {
            e->kids.push_back(Test());
            if (!IsOp(",")) break;
            ++p_;
        }
        Expect(close);
        return e;
    }
    ExprPtr Atom() {
        const Tok& t = t_[p_];
        if (t.t == Tok::Num) {
            ++p_;
            ExprPtr e = Node(ValidationExpr::K::Lit);
            e->lit = t.num;
            return e;
        }
        if (t.t == Tok::Str) {
            ++p_;
            ExprPtr e = Node(ValidationExpr::K::Lit);
            e->lit = EV::MakeStr(t.text);
            return e;
        }
        if (t.t == Tok::Name) {
            ++p_;
            if (t.text == "None" || t.text == "True" || t.text == "False") {
                ExprPtr e = Node(ValidationExpr::K::Lit);
                e->lit = t.text == "None" ? EV::MakeNone() : EV::MakeBool(t.text == "True");
                return e;
            }
            if (t.text != "v" && !kFunctions.count(t.text)) Fail("unknown name '" + t.text + "'");
            return Node(ValidationExpr::K::Name, t.text);
        }
        if (IsOp("(")) {
            ++p_;
            ExprPtr first = Test();
            if (IsOp(")")) {
                ++p_;
                return first;
            }
            ExprPtr e = Node(ValidationExpr::K::List);
            e->kids.push_back(std::move(first));
            while (IsOp(",")) {
                ++p_;
                if (IsOp(")")) break;
                e->kids.push_back(Test());
            }
            Expect(")");
            return e;
        }
        if (IsOp("[")) {
            ++p_;
            return Seq("]");
        }
        if (IsOp("{")) {
            ++p_;
            return Seq("}");
        }
        Fail(t.t == Tok::End ? "unexpected end" : "unexpected '" + t.text + "'");
    }

    std::vector<Tok> t_;
    size_t p_ = 0;
    int depth_ = 0;

public:
    static ExprPtr ParseText(const std::string& text, std::string* err) {
        std::vector<Tok> toks;
        if (!Lex(text, &toks, err)) return nullptr;
        if (toks.size() > kMaxTokens) {
            *err = "longer than " + std::to_string(kMaxTokens) + " tokens";
            return nullptr;
        }
        try {
            Parser p(std::move(toks));
            return p.Parse();
        } catch (const ParseError& e) {
            *err = e.why;
            return nullptr;
        }
    }
};

// What an expression reads from its record.
struct EvalCtx {
    EV v;
    virtual ~EvalCtx() = default;
    virtual EV F(const std::string& spec) = 0;
    virtual int64_t Count(const std::string& sig) = 0;
    virtual int64_t Size(const std::string& sig) = 0;  // bytes of the field (the occurrence f() would read); -1 none
    virtual EV TargetType(uint32_t stored) = 0;
};

int64_t AsInt(const EV& e) {
    if (e.integral()) return e.i;
    if (e.k == EV::Float && std::isfinite(e.d) && std::trunc(e.d) == e.d && std::fabs(e.d) < 9.2e18) return static_cast<int64_t>(e.d);
    Cannot("not a whole number");
}

int64_t Length(const EV& x, bool bytes) {
    switch (x.k) {
        case EV::None: return 0;
        case EV::Str: return bytes && x.hex ? static_cast<int64_t>(x.s.size() / 2) : static_cast<int64_t>(x.s.size());
        case EV::List: return static_cast<int64_t>(x.l.size());
        default: return 1;
    }
}

EV Eval(const ValidationExpr& e, EvalCtx& c);

EV Arith(const std::string& op, const EV& a, const EV& b) {
    if (!a.num() || !b.num()) {
        if (op == "+" && a.k == EV::Str && b.k == EV::Str) return EV::MakeStr(a.s + b.s);
        Cannot("arithmetic on a value that is not a number");
    }
    const bool ints = a.integral() && b.integral();
    if (op == "&" || op == "|" || op == "^" || op == "<<" || op == ">>") {
        int64_t x = AsInt(a), y = AsInt(b);
        if (op == "&") return EV::MakeInt(x & y);
        if (op == "|") return EV::MakeInt(x | y);
        if (op == "^") return EV::MakeInt(x ^ y);
        if (y < 0 || y > 62) Cannot("shift out of range");
        if (op == ">>") return EV::MakeInt(x >> y);
        if (x != 0 && (std::llabs(x == INT64_MIN ? INT64_MAX : x) >> (62 - y)) != 0) return EV::MakeFloat(std::ldexp(static_cast<double>(x), static_cast<int>(y)));
        return EV::MakeInt(x << y);
    }
    if (op == "/") {
        if (b.asD() == 0) Cannot("division by zero");
        return EV::MakeFloat(a.asD() / b.asD());
    }
    if (op == "//" || op == "%") {
        if (ints) {
            if (b.i == 0) Cannot("division by zero");
            if (a.i == INT64_MIN && b.i == -1) return op == "//" ? EV::MakeFloat(9223372036854775808.0) : EV::MakeInt(0);
            int64_t q = a.i / b.i, r = a.i % b.i;
            if (r != 0 && ((r < 0) != (b.i < 0))) {
                --q;
                r += b.i;
            }
            return EV::MakeInt(op == "//" ? q : r);
        }
        double y = b.asD();
        if (y == 0) Cannot("division by zero");
        double q = std::floor(a.asD() / y);
        return EV::MakeFloat(op == "//" ? q : a.asD() - q * y);
    }
    if (op == "**") {
        if (ints && b.i >= 0) {
            // Bases whose powers never grow: by the exponent alone (a long exponent must not loop).
            if (a.i == 0) return EV::MakeInt(b.i == 0 ? 1 : 0);
            if (a.i == 1) return EV::MakeInt(1);
            if (a.i == -1) return EV::MakeInt(b.i % 2 ? -1 : 1);
            int64_t r = 1;
            for (int64_t k = 0; k < b.i; ++k) {  // |a| >= 2: overflows within 63 steps
                int64_t n;
                if (MulOverflows(r, a.i, &n)) return EV::MakeFloat(std::pow(a.asD(), b.asD()));
                r = n;
            }
            return EV::MakeInt(r);
        }
        return EV::MakeFloat(std::pow(a.asD(), b.asD()));
    }
    if (ints) {
        int64_t r;
        if (op == "+") return AddOverflows(a.i, b.i, &r) ? EV::MakeFloat(a.asD() + b.asD()) : EV::MakeInt(r);
        if (op == "-") return SubOverflows(a.i, b.i, &r) ? EV::MakeFloat(a.asD() - b.asD()) : EV::MakeInt(r);
        if (op == "*") return MulOverflows(a.i, b.i, &r) ? EV::MakeFloat(a.asD() * b.asD()) : EV::MakeInt(r);
    }
    if (op == "+") return EV::MakeFloat(a.asD() + b.asD());
    if (op == "-") return EV::MakeFloat(a.asD() - b.asD());
    if (op == "*") return EV::MakeFloat(a.asD() * b.asD());
    Cannot("unknown operator " + op);
}

bool Compare(const std::string& op, const EV& a, const EV& b) {
    if (op == "==") return Equal(a, b);
    if (op == "!=") return !Equal(a, b);
    if (op == "is") return a.k == EV::None || b.k == EV::None ? a.k == b.k : (a.integral() == b.integral() && Equal(a, b));
    if (op == "is not") return !Compare("is", a, b);
    if (op == "in" || op == "not in") {
        bool in = false;
        if (b.k == EV::List) {
            for (const EV& x : b.l) in = in || Equal(a, x);
        } else if (b.k == EV::Str && a.k == EV::Str) {
            in = b.s.find(a.s) != std::string::npos;
        } else {
            Cannot("'in' on a value that is not a collection");
        }
        return op == "in" ? in : !in;
    }
    int o = Order(a, b);
    if (o == 2) return false;  // NaN
    if (op == "<") return o < 0;
    if (op == "<=") return o <= 0;
    if (op == ">") return o > 0;
    if (op == ">=") return o >= 0;
    Cannot("unknown comparison " + op);
}

EV Call(const ValidationExpr& e, EvalCtx& c) {
    const std::string& fn = e.name;
    std::vector<EV> a;
    for (const auto& k : e.kids) a.push_back(Eval(*k, c));
    auto need = [&](size_t n) {
        if (a.size() < n) Cannot(fn + ": too few arguments");
    };
    if (fn == "f") {
        need(1);
        if (a[0].k != EV::Str) Cannot("f: not a field name");
        return c.F(a[0].s);
    }
    if (fn == "has" || fn == "count") {
        need(1);
        if (a[0].k != EV::Str) Cannot(fn + ": not a signature");
        int64_t n = c.Count(a[0].s);
        return fn == "has" ? EV::MakeBool(n > 0) : EV::MakeInt(n);
    }
    if (fn == "size") {
        need(1);
        if (a[0].k != EV::Str) Cannot("size: not a signature");
        int64_t n = c.Size(a[0].s);
        return n < 0 ? EV::MakeNone() : EV::MakeInt(n);
    }
    if (fn == "n" || fn == "len") {
        need(1);
        return EV::MakeInt(Length(a[0], fn == "n"));
    }
    if (fn == "target_type") {
        need(1);
        if (a[0].k == EV::None) return EV::MakeNone();
        if (!a[0].integral()) Cannot("target_type: not a FormID");
        return c.TargetType(static_cast<uint32_t>(a[0].i));
    }
    if (fn == "isfinite" || fn == "isnan") {
        need(1);
        if (a[0].k == EV::None) return EV::MakeBool(false);
        if (!a[0].num()) Cannot(fn + ": not a number");
        double d = a[0].asD();
        return EV::MakeBool(fn == "isfinite" ? std::isfinite(d) : std::isnan(d));
    }
    if (fn == "int") {
        need(1);
        if (a[0].integral()) return EV::MakeInt(a[0].i);
        if (a[0].k == EV::Float) {
            if (!std::isfinite(a[0].d)) Cannot("int: not finite");
            if (std::fabs(a[0].d) >= 9.2e18) return EV::MakeFloat(std::trunc(a[0].d));  // beyond int64: still whole
            return EV::MakeInt(static_cast<int64_t>(std::trunc(a[0].d)));
        }
        if (a[0].k == EV::Str) {
            const char* t = a[0].s.c_str();
            char* end = nullptr;
            long long x = std::strtoll(t, &end, 10);  // base 10, as Python's int()
            if (end == t || *end != 0) Cannot("int: not a number");
            return EV::MakeInt(x);
        }
        Cannot("int: not a number");
    }
    if (fn == "abs") {
        need(1);
        if (a[0].integral()) return a[0].i == INT64_MIN ? EV::MakeFloat(9223372036854775808.0) : EV::MakeInt(a[0].i < 0 ? -a[0].i : a[0].i);
        if (a[0].k == EV::Float) return EV::MakeFloat(std::fabs(a[0].d));
        Cannot("abs: not a number");
    }
    if (fn == "round") {
        need(1);
        if (!a[0].num()) Cannot("round: not a number");
        if (a.size() > 1) {
            double m = std::pow(10.0, static_cast<double>(AsInt(a[1])));
            return EV::MakeFloat(std::nearbyint(a[0].asD() * m) / m);
        }
        if (a[0].integral()) return a[0];
        double r = std::nearbyint(a[0].asD());
        if (!std::isfinite(r)) Cannot("round: not finite");
        return EV::MakeInt(static_cast<int64_t>(r));
    }
    if (fn == "sum") {
        need(1);
        if (a[0].k != EV::List) Cannot("sum: not a list");
        EV s = EV::MakeInt(0);
        for (const EV& x : a[0].l) s = Arith("+", s, x);
        return s;
    }
    if (fn == "min" || fn == "max") {
        std::vector<EV> xs = a.size() == 1 && a[0].k == EV::List ? a[0].l : a;
        if (xs.empty()) Cannot(fn + ": nothing to compare");
        EV best = xs[0];
        for (const EV& x : xs) {
            int o = Order(x, best);
            if (o == 2) continue;
            if ((fn == "min" && o < 0) || (fn == "max" && o > 0)) best = x;
        }
        return best;
    }
    if (fn == "all" || fn == "any") {
        need(1);
        if (a[0].k != EV::List) Cannot(fn + ": not a list");
        bool all = true, any = false;
        for (const EV& x : a[0].l) {
            all = all && Truth(x);
            any = any || Truth(x);
        }
        return EV::MakeBool(fn == "all" ? all : any);
    }
    Cannot("unknown function " + fn);
}

EV Eval(const ValidationExpr& e, EvalCtx& c) {
    using K = ValidationExpr::K;
    switch (e.k) {
        case K::Lit: return e.lit;
        case K::Name:
            if (e.name == "v") return c.v;
            Cannot("a function used as a value");
        case K::Call: return Call(e, c);
        case K::Unary: {
            EV x = Eval(*e.kids[0], c);
            if (!x.num()) Cannot("arithmetic on a value that is not a number");
            if (e.name == "~") return EV::MakeInt(~AsInt(x));
            if (e.name == "-") return x.integral() ? (x.i == INT64_MIN ? EV::MakeFloat(9223372036854775808.0) : EV::MakeInt(-x.i)) : EV::MakeFloat(-x.d);
            return x.k == EV::Bool ? EV::MakeInt(x.i) : x;
        }
        case K::Bin: return Arith(e.name, Eval(*e.kids[0], c), Eval(*e.kids[1], c));
        case K::And: {
            EV x;
            for (const auto& k : e.kids) {
                x = Eval(*k, c);
                if (!Truth(x)) return x;
            }
            return x;
        }
        case K::Or: {
            EV x;
            for (const auto& k : e.kids) {
                x = Eval(*k, c);
                if (Truth(x)) return x;
            }
            return x;
        }
        case K::Not: return EV::MakeBool(!Truth(Eval(*e.kids[0], c)));
        case K::Cmp: {
            EV left = Eval(*e.kids[0], c);
            for (size_t i = 0; i < e.cmps.size(); ++i) {
                EV right = Eval(*e.kids[i + 1], c);
                if (!Compare(e.cmps[i], left, right)) return EV::MakeBool(false);
                left = std::move(right);
            }
            return EV::MakeBool(true);
        }
        case K::IfElse: return Truth(Eval(*e.kids[0], c)) ? Eval(*e.kids[1], c) : Eval(*e.kids[2], c);
        case K::List: {
            std::vector<EV> l;
            for (const auto& k : e.kids) l.push_back(Eval(*k, c));
            return EV::MakeList(std::move(l));
        }
        case K::Index: {
            EV x = Eval(*e.kids[0], c);
            int64_t i = AsInt(Eval(*e.kids[1], c));
            int64_t n = Length(x, false);
            if (i < 0) i += n;
            if (i < 0 || i >= n) Cannot("index out of range");
            if (x.k == EV::List) return x.l[static_cast<size_t>(i)];
            if (x.k == EV::Str) return EV::MakeStr(x.s.substr(static_cast<size_t>(i), 1));
            Cannot("index on a value that is not a list");
        }
        case K::Slice: {
            EV x = Eval(*e.kids[0], c);
            int64_t n = Length(x, false);
            int64_t lo = e.kids[1] ? AsInt(Eval(*e.kids[1], c)) : 0;
            int64_t hi = e.kids[2] ? AsInt(Eval(*e.kids[2], c)) : n;
            if (lo < 0) lo += n;
            if (hi < 0) hi += n;
            lo = std::clamp<int64_t>(lo, 0, n);
            hi = std::clamp<int64_t>(hi, lo, n);
            if (x.k == EV::Str) return EV::MakeStr(x.s.substr(static_cast<size_t>(lo), static_cast<size_t>(hi - lo)));
            if (x.k == EV::List) return EV::MakeList(std::vector<EV>(x.l.begin() + lo, x.l.begin() + hi));
            if (x.k == EV::None) return EV::MakeStr("");
            Cannot("slice of a value that is not a list");
        }
    }
    Cannot("bad expression");
}

void CollectF(const ValidationExpr& e, std::set<std::string>* specs) {
    if (e.k == ValidationExpr::K::Call && e.name == "f" && !e.kids.empty() && e.kids[0]->k == ValidationExpr::K::Lit &&
        e.kids[0]->lit.k == EV::Str) {
        specs->insert(e.kids[0]->lit.s);
    }
    for (const auto& k : e.kids)
        if (k) CollectF(*k, specs);
}

bool UsesLengthOfV(const ValidationExpr& e) {
    if (e.k == ValidationExpr::K::Call && (e.name == "n" || e.name == "sum" || e.name == "len" || e.name == "all") && !e.kids.empty() &&
        e.kids[0]->k == ValidationExpr::K::Name && e.kids[0]->name == "v") {
        return true;
    }
    for (const auto& k : e.kids)
        if (k && UsesLengthOfV(*k)) return true;
    return false;
}

// ---- CSV -----------------------------------------------------------------------

std::vector<std::vector<std::string>> ParseCsv(const std::string& text, std::vector<size_t>* lines) {
    std::vector<std::vector<std::string>> rows;
    size_t i = 0;
    if (text.compare(0, 3, "\xEF\xBB\xBF") == 0) i = 3;  // a UTF-8 BOM (Excel, Notepad++)
    size_t line = 1;
    while (i < text.size()) {
        if (text[i] == '#') {  // a comment line
            while (i < text.size() && text[i] != '\n') ++i;
            ++i;
            ++line;
            continue;
        }
        const size_t rowLine = line;
        std::vector<std::string> row;
        std::string cell;
        bool quoted = false, any = false;
        while (i < text.size()) {
            char c = text[i];
            if (c == '\n') ++line;
            if (quoted) {
                if (c == '"') {
                    if (i + 1 < text.size() && text[i + 1] == '"') {
                        cell += '"';
                        i += 2;
                        continue;
                    }
                    quoted = false;
                    ++i;
                    continue;
                }
                cell += c;
                ++i;
                continue;
            }
            if (c == '"') {
                quoted = true;
                any = true;
                ++i;
                continue;
            }
            if (c == ',') {
                row.push_back(std::move(cell));
                cell.clear();
                ++i;
                continue;
            }
            if (c == '\r') {
                ++i;
                continue;
            }
            if (c == '\n') {
                ++i;
                break;
            }
            cell += c;
            any = true;
            ++i;
        }
        row.push_back(std::move(cell));
        if (any || row.size() > 1) {
            rows.push_back(std::move(row));
            lines->push_back(rowLine);
        }
    }
    return rows;
}

std::string Lower(std::string s) {
    for (auto& c : s) c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string Hex(uint32_t v, int digits) {
    char buf[16];
    snprintf(buf, sizeof(buf), "%0*X", digits, v);
    return buf;
}

std::string SigShown(const std::string& sig) {
    std::string s;
    for (char c : sig) {
        unsigned char u = static_cast<unsigned char>(c);
        if (u >= 0x20 && u < 0x7F) s += c;
        else s += "\\x" + Hex(u, 2);
    }
    return s;
}

}  // namespace

// ---- the rule set ----------------------------------------------------------------

// A rule placed on one key.
struct BoundRule {
    const ValidationRule* rule = nullptr;
    std::string key;
    std::vector<PathTarget> targets;
};

// f('...') of one record type, placed.
struct FSpec {
    std::string sig;         // the subrecord, or "" for the record header
    std::string header;      // header field: flags, form_version, vc1, vc2
    std::vector<PathTarget> targets;
    bool whole = false;
    bool ok = false;
};

struct RuleSet::Impl {
    const PatternCatalog* catalog = nullptr;
    // RT -> SIG -> the rules on that field
    std::unordered_map<std::string, std::unordered_map<std::string, std::vector<BoundRule>>> byType;
    // RT -> spec -> placed
    std::unordered_map<std::string, std::unordered_map<std::string, FSpec>> fspecs;
    // RT -> the signatures some f() reads, with the nodes it wants
    std::unordered_map<std::string, std::unordered_map<std::string, std::vector<const FSpec*>>> fBySig;
    std::vector<RuleCoverage> coverage;
};

RuleSet::RuleSet() : impl_(std::make_shared<Impl>()) {}
RuleSet::~RuleSet() = default;

bool RuleSet::Load(const std::string& csvText, std::string* error) {
    rules_.clear();
    issues_.clear();
    std::vector<size_t> lines;
    auto rows = ParseCsv(csvText, &lines);
    if (rows.empty()) {
        *error = "no rows";
        return false;
    }
    const auto& head = rows[0];
    auto col = [&](const char* name) -> int {
        for (size_t i = 0; i < head.size(); ++i)
            if (head[i] == name) return static_cast<int>(i);
        return -1;
    };
    const int cId = col("rule_id"), cSev = col("severity"), cKind = col("kind"), cStatus = col("status"), cKeys = col("keys"),
              cPath = col("path"), cMember = col("id"), cRule = col("rule"), cExpect = col("expect"), cWhy = col("why"), cSkip = col("skip");
    if (cId < 0 || cSev < 0 || cKind < 0 || cStatus < 0 || cKeys < 0 || cPath < 0 || cMember < 0 || cRule < 0) {
        *error = "not a rule file (missing columns)";
        return false;
    }
    auto at = [](const std::vector<std::string>& r, int c) { return c >= 0 && static_cast<size_t>(c) < r.size() ? r[c] : std::string(); };
    for (size_t i = 1; i < rows.size(); ++i) {
        const auto& r = rows[i];
        ValidationRule v;
        v.id = at(r, cId);
        if (v.id.empty()) {
            issues_.push_back({lines[i], "", "no rule id: row skipped"});
            continue;
        }
        v.severity = Lower(at(r, cSev));
        v.kind = at(r, cKind);
        v.status = Lower(at(r, cStatus));
        std::string keys = at(r, cKeys);
        for (size_t p = 0; p <= keys.size();) {
            size_t q = keys.find(';', p);
            if (q == std::string::npos) q = keys.size();
            if (q > p) v.keys.push_back(keys.substr(p, q - p));
            p = q + 1;
        }
        v.path = at(r, cPath);
        v.member = at(r, cMember);
        v.text = at(r, cRule);
        v.expect = at(r, cExpect);
        v.why = at(r, cWhy);
        v.skip = at(r, cSkip);
        if (SeverityRank(v.severity) > 2) {
            issues_.push_back({lines[i], v.id, "severity '" + at(r, cSev) + "' is not error, warning or info: rule skipped"});
            continue;
        }
        if (v.status != "expr" && v.status != "code" && v.status != "off") {
            issues_.push_back({lines[i], v.id, "status '" + at(r, cStatus) + "' is not expr, code or off: rule skipped"});
            continue;
        }
        bool dup = false;
        for (const auto& o : rules_) dup = dup || o.id == v.id;
        if (dup) {
            issues_.push_back({lines[i], v.id, "the rule id is used by an earlier row: row skipped"});
            continue;
        }
        if (v.status == "expr") {
            std::string err;
            ExprPtr e = Parser::ParseText(v.text, &err);
            if (!e) {
                v.parseError = err.empty() ? "does not parse" : err;
                issues_.push_back({lines[i], v.id, "the expression does not parse (" + v.parseError + "): rule not checked"});
            }
            else {
                v.lengthRule = UsesLengthOfV(*e);
                v.expr = std::shared_ptr<const ValidationExpr>(e.release());
            }
        }
        rules_.push_back(std::move(v));
    }
    return true;
}

const ValidationRule* RuleSet::Find(const std::string& id) const {
    for (const auto& r : rules_)
        if (r.id == id) return &r;
    return nullptr;
}

namespace {

// The arm keys a path names explicitly (caseN, case(a|b)); empty when it names none.
std::vector<std::string> PathArmKeys(const std::string& path) {
    std::vector<std::string> keys;
    for (size_t p = path.find("case"); p != std::string::npos; p = path.find("case", p + 4)) {
        size_t q = p + 4;
        if (q < path.size() && path[q] == '(') {
            size_t e = path.find(')', q);
            if (e == std::string::npos) break;
            std::string list = path.substr(q + 1, e - q - 1);
            for (size_t a = 0; a <= list.size();) {
                size_t bar = list.find('|', a);
                if (bar == std::string::npos) bar = list.size();
                keys.push_back(list.substr(a, bar - a));
                a = bar + 1;
            }
        } else if (q < path.size() && path[q] != '*') {
            size_t e = q;
            while (e < path.size() && path[e] != '/' && path[e] != '[') ++e;
            keys.push_back(path.substr(q, e - q));
        }
    }
    return keys;
}

// A rule written "f('SIG.x') != N or ..." (or "not in {..}") only judges when SIG.x is N: when SIG is the rule's
// own field and its path names union arms, one of them must be N's, or the rule can never reject anything.
std::string GuardExcluded(const ValidationExpr& e, const std::string& path, const std::string& sig, const Pattern& root) {
    if (e.k != ValidationExpr::K::Or || e.kids.empty()) return "";
    const ValidationExpr& g = *e.kids[0];
    if (g.k != ValidationExpr::K::Cmp || g.cmps.size() != 1 || (g.cmps[0] != "!=" && g.cmps[0] != "not in")) return "";
    const ValidationExpr& call = *g.kids[0];
    if (call.k != ValidationExpr::K::Call || call.name != "f" || call.kids.empty() || call.kids[0]->k != ValidationExpr::K::Lit) return "";
    const std::string spec = call.kids[0]->lit.s;
    if (spec.compare(0, sig.size(), sig) != 0 || spec.size() <= sig.size() || spec[sig.size()] != '.') return "";
    // Only a guard on the member that selects the path's union arms says which arms judge anything.
    const std::vector<std::string> selectors = PathArmSelectors(root, path);
    if (std::find(selectors.begin(), selectors.end(), spec.substr(sig.size() + 1)) == selectors.end()) return "";
    std::vector<std::string> arms = PathArmKeys(path);
    // A path through a default arm takes every key no case names: the guard's value may be one of them.
    if (arms.empty() || path.find("default") != std::string::npos) return "";
    std::vector<std::string> wanted;
    const ValidationExpr& rhs = *g.kids[1];
    auto add = [&](const EV& x) {
        if (x.integral()) wanted.push_back(std::to_string(x.i));
    };
    if (rhs.k == ValidationExpr::K::Lit) add(rhs.lit);
    else if (rhs.k == ValidationExpr::K::List)
        for (const auto& k : rhs.kids)
            if (k->k == ValidationExpr::K::Lit) add(k->lit);
    if (wanted.empty()) return "";
    for (const auto& w : wanted)
        if (std::find(arms.begin(), arms.end(), w) != arms.end()) return "";
    return "its guard (" + spec + ") selects union arms its path excludes: it could never reject a value";
}

}  // namespace

void RuleSet::Bind(const PatternCatalog& catalog) {
    Impl& im = *impl_;
    im = Impl{};
    im.catalog = &catalog;
    const std::vector<std::string> codeIds = CodeRuleIds();
    for (const ValidationRule& r : rules_) {
        if (r.status == "off") {
            for (const auto& k : r.keys) im.coverage.push_back({r.id, k, "off", r.skip});
            continue;
        }
        if (r.status == "code") {
            bool known = std::find(codeIds.begin(), codeIds.end(), r.id) != codeIds.end();
            for (const auto& k : r.keys) im.coverage.push_back({r.id, k, known ? "code" : "not placed", known ? "" : "no code check has this id"});
            continue;
        }
        if (!r.expr) {
            for (const auto& k : r.keys) im.coverage.push_back({r.id, k, "not placed", "the expression does not parse: " + r.parseError});
            continue;
        }
        std::set<std::string> specs;
        CollectF(*r.expr, &specs);
        for (const std::string& key : r.keys) {
            if (key.size() < 6 || key[4] != '.') {
                im.coverage.push_back({r.id, key, "not placed", "not a RT.SIG key"});
                continue;
            }
            const std::string rt = key.substr(0, 4), sig = key.substr(5);
            const Pattern* root = catalog.Find(rt, sig);
            if (!root) {
                im.coverage.push_back({r.id, key, "not placed", "the catalog has no pattern for it"});
                continue;
            }
            BoundRule b;
            b.rule = &r;
            b.key = key;
            bool byId = false;
            b.targets = ResolvePatternPath(*root, r.path, r.member, false, &byId, rt);
            if (b.targets.empty() && !ResolvePatternPath(*root, r.path, r.member, false, nullptr).empty()) {
                im.coverage.push_back({r.id, key, "not placed", "its path names a record-type arm " + rt + " records never take"});
                continue;
            }
            if (std::string why = GuardExcluded(*r.expr, r.path, sig, *root); !why.empty()) {
                im.coverage.push_back({r.id, key, "not placed", why});
                continue;
            }
            if (b.targets.empty()) {
                im.coverage.push_back({r.id, key, "not placed", "path " + r.path + (r.member.empty() ? "" : " member " + r.member) + " names no part of the pattern"});
                continue;
            }
            // Every f() the rule reads must be placed on this record type too.
            std::string bad;
            for (const std::string& spec : specs) {
                auto& slot = im.fspecs[rt][spec];
                if (!slot.ok && slot.sig.empty() && slot.header.empty()) {
                    FSpec fs;
                    if (spec.rfind("Record Header", 0) == 0) {
                        fs.header = spec.size() > 14 ? spec.substr(14) : "flags";
                        fs.ok = fs.header == "flags" || fs.header == "form_version" || fs.header == "vc1" || fs.header == "vc2";
                    } else {
                        size_t dot = spec.find('.'), br = spec.find('[');
                        size_t end = std::min(dot, br);
                        fs.sig = spec.substr(0, end);
                        std::string path, member;
                        if (end != std::string::npos && spec[end] == '[') {
                            size_t close = spec.find(']', end);
                            path = spec.substr(end, close == std::string::npos ? std::string::npos : close - end + 1);
                            if (close != std::string::npos && close + 1 < spec.size() && spec[close + 1] == '.') member = spec.substr(close + 2);
                        } else if (end != std::string::npos) {
                            member = spec.substr(end + 1);
                        }
                        const Pattern* fr = fs.sig.size() == 4 ? catalog.Find(rt, fs.sig) : nullptr;
                        if (fr) {
                            fs.whole = path.empty() && member.empty();
                            fs.targets = ResolvePatternPath(*fr, path, member, true);
                            fs.ok = !fs.targets.empty();
                        }
                    }
                    if (!fs.ok && fs.sig.empty() && fs.header.empty()) fs.sig = "?";
                    slot = fs;
                }
                if (!slot.ok) bad += (bad.empty() ? "" : ", ") + spec;
            }
            if (!bad.empty()) {
                im.coverage.push_back({r.id, key, "not placed", "f(" + bad + ") names no field of " + rt});
                continue;
            }
            im.coverage.push_back({r.id, key, "placed", byId ? "by member id (the path does not fit the pattern)" : ""});
            im.byType[rt][sig].push_back(std::move(b));
        }
    }
    // The signatures f() reads, per record type.
    for (auto& [rt, specs] : im.fspecs)
        for (auto& [spec, fs] : specs)
            if (fs.ok && !fs.sig.empty()) im.fBySig[rt][fs.sig].push_back(&fs);
}

std::vector<RuleCoverage> RuleSet::Coverage() const { return impl_->coverage; }

int SeverityRank(const std::string& s) { return s == "error" ? 0 : s == "warning" ? 1 : s == "info" ? 2 : 3; }

bool RuleSelected(const ValidationRule& r, const ValidationOptions& opt) {
    if (SeverityRank(r.severity) > opt.lowest) return false;
    if (opt.only.empty()) return true;
    for (const std::string& o : opt.only) {
        if (!o.empty() && o.back() == '*') {
            if (r.id.compare(0, o.size() - 1, o, 0, o.size() - 1) == 0) return true;
        } else if (r.id == o) {
            return true;
        }
    }
    return false;
}

std::string RuleReason(const ValidationRule& r) {
    if (!r.why.empty()) return r.why;
    const std::string& k = r.kind;
    const int s = SeverityRank(r.severity);
    if (k == "ck_range") {
        if (s == 0) return "The Creation Kit changes or rejects this value when it loads the plugin, so a Creation Kit save alters the record.";
        if (s == 1) return "The Creation Kit cannot enter this value and may change it when the form is edited there; the game reads it as stored.";
        return "Only the Creation Kit's display of this value is affected.";
    }
    if (k == "game_range") {
        if (s == 0) return "The game cannot read this value as written: it overflows or is taken as a different number.";
        if (s == 1) return "The game reads this value differently from what the Creation Kit shows.";
        return "The game reads this value differently from the Creation Kit; no effect of it is known.";
    }
    if (k == "sentinel") {
        if (s <= 1) return "Only the special value or the normal range has a meaning; any other value is one the Creation Kit cannot produce.";
        return "The Creation Kit shows this value differently; the game reads it as stored.";
    }
    if (k == "enum") {
        if (s == 0) return "The game has no meaning for this value: the setting is ignored or misread.";
        if (s == 1) return "The Creation Kit offers no such choice: its dialog shows no selection and may reset it when the form is saved.";
        return "The Creation Kit offers no such choice; nothing is known to read it.";
    }
    if (k == "flags_known_bits") {
        if (s == 0) return "Neither the game nor the Creation Kit expects these bits: the record is misread or dropped.";
        if (s == 1) return "No Creation Kit control sets these bits and nothing is known to read them; a Creation Kit save may clear them.";
        return "These bits have no known use; the game and the Creation Kit ignore them.";
    }
    if (k == "cross_field") {
        if (s == 0) return "These fields must agree: when they do not, the game reads the wrong entries or past the end of the data.";
        if (s == 1) return "These fields must agree: the Creation Kit corrects one of them when the form is edited.";
        return "These fields normally agree; the difference only shows in the Creation Kit.";
    }
    if (k == "cross_record") {
        if (s == 0) return "The game expects a form of that type here: a FormID that points at anything else is ignored or makes the game misbehave.";
        if (s == 1) return "The Creation Kit expects a form of that type here and does not show or keep anything else.";
        return "The Creation Kit expects a form of that type here; the game copes.";
    }
    if (k == "truncation") {
        if (s == 0) return "The value does not fit where the game or the Creation Kit keeps it, so it is cut short and read as a different number.";
        if (s == 1) return "The value does not fit where the Creation Kit keeps it; a Creation Kit save cuts it short.";
        return "The value is rounded when it is used; the extra precision has no effect.";
    }
    if (k == "assert") return "The Creation Kit stops with an error when it loads this record, and the data is lost on a Creation Kit save.";
    return "The value is not one the Creation Kit and the game expect.";
}

// ---- running the rules on records ---------------------------------------------------

namespace {

struct SubDecoded {
    bool done = false;
    bool ok = false;
    std::vector<NodeHit> hits;
};

struct Runner;

std::string FormKeyOf(const std::vector<std::string>& masters, const std::string& self, uint32_t stored) {
    uint32_t h = stored >> 24;
    return (h < masters.size() ? masters[h] : self) + ":" + Hex(stored & 0xFFFFFF, 6);
}

// One record's run: its fields, decoded where a rule or an f() needs them.
struct RecordRun : EvalCtx {
    const Runner& run;
    const Node& node;
    std::string rt;
    std::vector<SubView> subs;
    std::vector<std::string> sigs;
    std::vector<SubDecoded> dec;
    size_t cur = 0;       // the subrecord whose value is judged
    size_t curElem = 0;   // which value of its node (a list's element) is judged
    size_t curElems = 0;  // how many values that node has in the field
    std::map<std::pair<size_t, std::string>, std::vector<EV>> fcache;
    std::unordered_map<std::string, int64_t> counts;

    RecordRun(const Runner& r, const Node& n) : run(r), node(n), rt(SigText(n.sig())) {}

    EV F(const std::string& spec) override;
    int64_t Count(const std::string& sig) override {
        auto it = counts.find(sig);
        if (it != counts.end()) return it->second;
        int64_t c = 0;
        for (const auto& s : sigs) c += s == sig;
        counts[sig] = c;
        return c;
    }
    int64_t Size(const std::string& sig) override {
        size_t at = Occurrence(sig);
        return at == SIZE_MAX ? -1 : static_cast<int64_t>(subs[at].size);
    }
    // The occurrence of `sig` an f() reads: this one when it is the rule's own field, else the nearest.
    size_t Occurrence(const std::string& sig) const {
        if (cur < sigs.size() && sigs[cur] == sig) return cur;
        // The nearest one (a count before its list, a list after its count); before on a tie.
        size_t best = SIZE_MAX, dist = SIZE_MAX;
        for (size_t k = 0; k < sigs.size(); ++k) {
            if (sigs[k] != sig) continue;
            size_t d = k < cur ? cur - k : k - cur;
            if (d < dist) {
                dist = d;
                best = k;
            }
        }
        return best;
    }
    EV TargetType(uint32_t stored) override;
};

struct Runner {
    const Document& doc;
    const PatternCatalog& cat;
    const RuleSet::Impl& im;
    const ValidationOptions& opt;
    const TargetTypeFn& typeOf;
    const std::vector<std::string>& masters;
    bool localized = false;
    mutable std::atomic<uint64_t> evaluated{0}, notJudged{0}, noRecord{0}, unreadable{0}, undecodable{0};
    void Count(const Unjudged& u) const {
        ++notJudged;
        if (u.cause == Cause::NoRecord) ++noRecord;
        else if (u.cause == Cause::Unreadable) ++unreadable;
    }

    std::string FormKey(uint32_t stored) const { return FormKeyOf(masters, doc.name(), stored); }

    std::string Shown(const EV& e, const ValidationRule& r, std::string* targetType) const {
        switch (e.k) {
            case EV::None: return "none";
            case EV::Bool: return e.i ? "1" : "0";
            case EV::Int: {
                if (e.fid) {
                    std::string s = FormKey(static_cast<uint32_t>(e.i));
                    if (targetType && !targetType->empty()) s += " (" + *targetType + ")";
                    return s;
                }
                if (r.kind == "flags_known_bits" && e.i >= 0) return "0x" + Hex(static_cast<uint32_t>(e.i), 0);
                return std::to_string(e.i);
            }
            case EV::Float: return FormatNumber(e.d);
            case EV::Str: {
                std::string s = e.hex ? e.s : "'" + e.s + "'";
                if (s.size() > 60) s = s.substr(0, 57) + "...";
                return s;
            }
            case EV::List: {
                std::string s = "[";
                for (size_t i = 0; i < e.l.size() && i < 8; ++i) s += (i ? ", " : "") + Shown(e.l[i], r, nullptr);
                if (e.l.size() > 8) s += ", ... " + std::to_string(e.l.size()) + " in all";
                return s + "]";
            }
        }
        return "?";
    }

    void Decode(RecordRun& rr) const;
    void Judge(RecordRun& rr, std::vector<RuleFinding>* out);
};

EV RecordRun::F(const std::string& spec) {
    auto rtIt = run.im.fspecs.find(rt);
    if (rtIt == run.im.fspecs.end()) Cannot("f: not placed");
    auto it = rtIt->second.find(spec);
    if (it == rtIt->second.end() || !it->second.ok) Cannot("f: not placed");
    const FSpec& fs = it->second;
    if (!fs.header.empty()) {
        if (fs.header == "flags") return EV::MakeInt(node.flags());
        if (fs.header == "form_version") return EV::MakeInt(node.formVersion());
        if (fs.header == "vc1") return EV::MakeInt(node.U32At(16));
        return EV::MakeInt(node.U16At(22));
    }
    const size_t at = Occurrence(fs.sig);
    if (at == SIZE_MAX) return EV::MakeNone();
    const SubDecoded& d = dec[at];
    if (!d.ok) Cannot("f: the field does not decode");
    // The values once per field and spec (a long list stays linear); the pairing is decided on every call.
    auto key = std::make_pair(at, spec);
    auto c = fcache.find(key);
    if (c == fcache.end()) {
        std::vector<EV> vals;
        for (const NodeHit& h : d.hits)
            for (const PathTarget& t : fs.targets)
                if (t.node == h.node) vals.push_back(FromHit(h, t.count));
        c = fcache.emplace(key, std::move(vals)).first;
    }
    const std::vector<EV>& vals = c->second;
    // In the rule's own field, a member of each list element pairs with the element judged.
    if (at == cur && curElems > 1 && vals.size() == curElems) return vals[curElem];
    if (vals.size() == 1) return vals[0];
    if (vals.empty()) return EV::MakeNone();
    return EV::MakeList(vals);
}

EV RecordRun::TargetType(uint32_t stored) {
    std::string t;
    int r = run.typeOf(stored, &t);
    if (r == 1) return EV::MakeStr(t.substr(0, t.find('@')));
    if (r == 0) Cannot("the FormID names no record", Cause::NoRecord);
    Cannot("the target is in a master that can't be read", Cause::Unreadable);
}

void Runner::Decode(RecordRun& rr) const {
    auto typeRules = im.byType.find(rr.rt);
    auto typeF = im.fBySig.find(rr.rt);
    RecordContext rc(rr.rt, rr.node.formVersion(), localized);
    rr.dec.resize(rr.subs.size());
    for (size_t k = 0; k < rr.subs.size(); ++k) {
        const SubView& s = rr.subs[k];
        const std::string& sig = rr.sigs[k];
        DecodeContext headerCtx;
        const bool header = sig == "Record Header";
        if (header) {
            headerCtx.rt = rr.rt;
            headerCtx.fsig = sig;
            headerCtx.formVersion = rr.node.formVersion();
            headerCtx.localized = localized;
        }
        const DecodeContext& ctx = header ? headerCtx : rc.Next(sig, s.data, s.size);
        const std::vector<BoundRule>* rules = nullptr;
        const std::vector<const FSpec*>* fs = nullptr;
        if (typeRules != im.byType.end())
            if (auto it = typeRules->second.find(sig); it != typeRules->second.end()) rules = &it->second;
        if (typeF != im.fBySig.end())
            if (auto it = typeF->second.find(sig); it != typeF->second.end()) fs = &it->second;
        if (!rules && !fs) continue;
        const Pattern* root = cat.Find(rr.rt, sig);
        if (!root) continue;
        std::unordered_set<const Pattern*> want;
        if (rules)
            for (const BoundRule& b : *rules)
                for (const PathTarget& t : b.targets) want.insert(t.node);
        if (fs)
            for (const FSpec* f : *fs)
                for (const PathTarget& t : f->targets) want.insert(t.node);  // a whole field: its root, as stored
        SubDecoded& d = rr.dec[k];
        d.done = true;
        try {
            CollectSubrecord(*root, s.data, s.size, ctx, want, &d.hits);
            d.ok = true;
        } catch (const PatternError&) {
            d.hits.clear();
            ++undecodable;
        }
    }
}

void Runner::Judge(RecordRun& rr, std::vector<RuleFinding>* out) {
    auto typeRules = im.byType.find(rr.rt);
    if (typeRules == im.byType.end()) return;
    const std::string form = rr.node.sig() == MakeSig("TES4") ? std::string() : FormKey(rr.node.formId());
    for (size_t k = 0; k < rr.subs.size(); ++k) {
        auto it = typeRules->second.find(rr.sigs[k]);
        if (it == typeRules->second.end() || !rr.dec[k].ok) continue;
        rr.cur = k;
        for (const BoundRule& b : it->second) {
            const ValidationRule& r = *b.rule;
            if (!RuleSelected(r, opt)) continue;
            std::unordered_map<const Pattern*, size_t> seen, total;
            for (const NodeHit& h : rr.dec[k].hits) ++total[h.node];
            for (const NodeHit& h : rr.dec[k].hits) {
                const PathTarget* t = nullptr;
                for (const PathTarget& x : b.targets)
                    if (x.node == h.node) t = &x;
                if (!t) continue;
                rr.curElem = seen[h.node]++;
                rr.curElems = total[h.node];
                EV val = FromHit(h, t->count);
                if (val.k == EV::Str && val.hex && val.s.size() <= 16 && !r.lengthRule) val = BytesAsNumber(val.s);
                std::vector<EV> each;
                if (val.k == EV::List && !r.lengthRule && r.kind != "cross_field" && r.kind != "truncation") each = val.l;
                else each.push_back(std::move(val));
                for (EV& x : each) {
                    if (x.k == EV::None && r.kind != "cross_record") continue;
                    rr.v = x;
                    bool ok;
                    try {
                        ok = Truth(Eval(*r.expr, rr));
                    } catch (const Unjudged& u) {
                        Count(u);
                        continue;
                    }
                    ++evaluated;
                    if (ok) continue;
                    std::string tt;
                    if (x.fid) {
                        std::string full;
                        if (typeOf(static_cast<uint32_t>(x.i), &full) == 1) {
                            size_t at = full.find('@');
                            tt = at == std::string::npos ? full : full.substr(0, at) + ", as " + full.substr(at + 1);
                        }
                    }
                    RuleFinding f;
                    f.rule = &r;
                    f.form = form;
                    f.type = rr.rt;
                    f.field = SigShown(rr.sigs[k]) + (r.member.empty() ? "" : "." + r.member);
                    f.value = Shown(x, r, &tt);
                    f.what = f.field + " is " + f.value + "; " + r.expect;
                    out->push_back(std::move(f));
                }
            }
        }
    }
}

// ---- rules checked in code -------------------------------------------------------------

struct CodeCtx {
    Runner& run;
    RecordRun& rr;
    std::vector<RuleFinding>* out;
    const ValidationRule* rule = nullptr;

    void Report(const std::string& field, const std::string& value, const std::string& what) {
        RuleFinding f;
        f.rule = rule;
        f.form = rr.node.sig() == MakeSig("TES4") ? std::string() : run.FormKey(rr.node.formId());
        f.type = rr.rt;
        f.field = field;
        f.value = value;
        f.what = what.empty() ? field + " is " + value + "; " + rule->expect : what;
        out->push_back(std::move(f));
    }
    // A field's value, fully decoded (nothing on failure).
    bool DecodeAt(size_t k, Value* v) {
        const Pattern* p = run.cat.Find(rr.rt, rr.sigs[k]);
        if (!p) return false;
        RecordContext rc(rr.rt, rr.node.formVersion(), run.localized);
        const DecodeContext* ctx = nullptr;
        for (size_t i = 0; i <= k; ++i)
            if (rr.sigs[i] != "Record Header") ctx = &rc.Next(rr.sigs[i], rr.subs[i].data, rr.subs[i].size);
        if (!ctx) return false;
        try {
            *v = DecodeSubrecord(*p, rr.subs[k].data, rr.subs[k].size, *ctx);
            return true;
        } catch (const PatternError&) {
            return false;
        }
    }
    // A field decoded with its capture, so what trails the pattern is known (false, with *why, when it does not decode).
    bool CaptureAt(size_t k, FieldCapture* cap, std::string* why) {
        const Pattern* p = run.cat.Find(rr.rt, rr.sigs[k]);
        if (!p) return false;
        RecordContext rc(rr.rt, rr.node.formVersion(), run.localized);
        const DecodeContext* ctx = nullptr;
        for (size_t i = 0; i <= k; ++i)
            if (rr.sigs[i] != "Record Header") ctx = &rc.Next(rr.sigs[i], rr.subs[i].data, rr.subs[i].size);
        if (!ctx) return false;
        try {
            CaptureSubrecord(*p, rr.subs[k].data, rr.subs[k].size, *ctx, [](uint32_t) { return true; }, cap);
            return true;
        } catch (const std::exception& e) {
            if (why) *why = e.what();
            return false;
        }
    }
    static uint32_t U32(const uint8_t* p) { return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24; }
    static uint16_t U16(const uint8_t* p) { return static_cast<uint16_t>(p[0] | p[1] << 8); }
};

int64_t MemberInt(const Value& m, const char* id, int64_t dflt = -1) {
    const Value* v = m.kind() == Value::Kind::Map ? m.Find(id) : nullptr;
    int64_t x;
    return v && v->ToInt(&x) ? x : dflt;
}

using CodeFn = void (*)(CodeCtx&);

// The record type a code rule's keys name.
bool HasType(const ValidationRule& r, const std::string& rt) {
    for (const auto& k : r.keys)
        if (k.compare(0, 4, rt) == 0) return true;
    return false;
}

void NavmTriangles(CodeCtx& c) {
    // C-NAVM-002 / 003 / 005 / 006 share the decode: run once, under the id asked for.
    for (size_t k = 0; k < c.rr.subs.size(); ++k) {
        if (c.rr.sigs[k] != "NVNM") continue;
        Value v;
        if (!c.DecodeAt(k, &v) || v.kind() != Value::Kind::Map) continue;
        const int64_t verts = MemberInt(v, "vertex_count"), tris = MemberInt(v, "triangle_count"), links = MemberInt(v, "edge_link_count");
        const std::string& id = c.rule->id;
        size_t reported = 0;
        auto report = [&](const std::string& field, const std::string& value) {
            if (reported++ < 20) c.Report("NVNM." + field, value, "");
        };
        if (id == "C-NAVM-002" || id == "C-NAVM-003") {
            const Value* list = v.Find("triangles");
            if (!list || list->kind() != Value::Kind::List) continue;
            for (size_t t = 0; t < list->Items().size(); ++t) {
                const Value& tri = list->Items()[t];
                if (id == "C-NAVM-002") {
                    for (const char* m : {"v0", "v1", "v2"}) {
                        int64_t x = MemberInt(tri, m);
                        if (x >= 0 && x >= verts)
                            report("triangles[" + std::to_string(t) + "]." + m, std::to_string(x) + " (vertex count " + std::to_string(verts) + ")");
                    }
                } else {
                    const int64_t flags = MemberInt(tri, "flags", 0);
                    const char* names[] = {"n01", "n12", "n20"};
                    for (int i = 0; i < 3; ++i) {
                        int64_t x = MemberInt(tri, names[i]);
                        if (x < 0) continue;
                        bool ok = ((flags >> i) & 1) ? x < links : (x == 0xFFFF || x < tris);
                        if (!ok)
                            report("triangles[" + std::to_string(t) + "]." + names[i],
                                   std::to_string(x) + (((flags >> i) & 1) ? " (edge link count " + std::to_string(links) + ")"
                                                                            : " (triangle count " + std::to_string(tris) + ")"));
                    }
                }
            }
        } else if (id == "C-NAVM-005") {
            const Value* list = v.Find("cover_triangles");
            if (!list || list->kind() != Value::Kind::List) continue;
            for (size_t t = 0; t < list->Items().size(); ++t) {
                int64_t x;
                if (!list->Items()[t].ToInt(&x)) continue;
                if (x >= tris) report("cover_triangles[" + std::to_string(t) + "]", std::to_string(x) + " (triangle count " + std::to_string(tris) + ")");
            }
        } else {
            const Value* cells = v.Find("cells");
            if (!cells || cells->kind() != Value::Kind::List) continue;
            for (size_t ci = 0; ci < cells->Items().size(); ++ci) {
                const Value* ents = cells->Items()[ci].kind() == Value::Kind::Map ? cells->Items()[ci].Find("cell_entries") : nullptr;
                if (!ents || ents->kind() != Value::Kind::List) continue;
                for (size_t t = 0; t < ents->Items().size(); ++t) {
                    int64_t x;
                    if (!ents->Items()[t].ToInt(&x)) continue;
                    if (x >= tris)
                        report("cells[" + std::to_string(ci) + "].cell_entries[" + std::to_string(t) + "]",
                               std::to_string(x) + " (triangle count " + std::to_string(tris) + ")");
                }
            }
        }
        if (reported > 20) c.Report("NVNM", std::to_string(reported) + " values", "NVNM: " + std::to_string(reported - 20) + " more values like the ones above; " + c.rule->expect);
    }
}

// C-NAVM-012 / 013 / 014 / 015 / 016: the geometry itself (see nav_geometry.h): non-finite vertices, triangles that repeat
// a vertex, the grid's cell count, a missing grid, flat triangles. Run once, under the id asked for.
void NavmGeometry(CodeCtx& c) {
    for (size_t k = 0; k < c.rr.subs.size(); ++k) {
        if (c.rr.sigs[k] != "NVNM") continue;
        Value v;
        NavMesh m;
        if (!c.DecodeAt(k, &v) || !NavMeshFromValue(v, &m, nullptr)) continue;
        const std::string& id = c.rule->id;
        size_t reported = 0, found = 0;
        auto report = [&](const std::string& field, const std::string& value) {
            ++found;
            if (reported++ < 20) c.Report("NVNM." + field, value, "");
        };
        char b[160];
        if (id == "C-NAVM-012") {
            for (size_t i = 0; i < m.vertices.size(); ++i) {
                const NavVertex& p = m.vertices[i];
                if (NavFinite(p)) continue;
                snprintf(b, sizeof(b), "(%g, %g, %g)", p.x, p.y, p.z);
                report("vertices[" + std::to_string(i) + "]", b);
            }
        } else if (id == "C-NAVM-013" || id == "C-NAVM-016") {
            for (size_t t = 0; t < m.triangles.size(); ++t) {
                const NavTriangle& tr = m.triangles[t];
                if (id == "C-NAVM-013") {
                    if (tr.v[0] == tr.v[1] || tr.v[1] == tr.v[2] || tr.v[0] == tr.v[2])
                        report("triangles[" + std::to_string(t) + "]", "vertices " + std::to_string(tr.v[0]) + ", " + std::to_string(tr.v[1]) + ", " + std::to_string(tr.v[2]));
                } else if (tr.v[0] != tr.v[1] && tr.v[1] != tr.v[2] && tr.v[0] != tr.v[2] && tr.v[0] < m.vertices.size() && tr.v[1] < m.vertices.size() && tr.v[2] < m.vertices.size() &&
                           NavFlat(m.vertices[tr.v[0]], m.vertices[tr.v[1]], m.vertices[tr.v[2]])) {
                    report("triangles[" + std::to_string(t) + "]", "vertices " + std::to_string(tr.v[0]) + ", " + std::to_string(tr.v[1]) + ", " + std::to_string(tr.v[2]));
                }
            }
        } else if (id == "C-NAVM-014") {
            // The grid is divisor x divisor cells (more than 12 is C-NAVM-001's; the count is judged up to 255).
            if (m.divisor >= 0 && m.divisor <= 255 && static_cast<int64_t>(m.cellCount) != m.divisor * m.divisor)
                report("cells", std::to_string(m.cellCount) + " cells for divisor " + std::to_string(m.divisor));
        } else if (id == "C-NAVM-015") {
            if (m.divisor == 0 && !m.triangles.empty()) report("divisor", "0 with " + std::to_string(m.triangles.size()) + " triangles");
        }
        if (found > 20) c.Report("NVNM", std::to_string(found) + " values", "NVNM: " + std::to_string(found - 20) + " more values like the ones above; " + c.rule->expect);
    }
}

// S-SHARED-199: a placed reference (DATA position) or a navmesh vertex at or below z -30000. Information only: a disabled
// object, or a navmesh that cannot be deleted, moved out of sight is a long-standing modding convention. Vertices whose
// x, y and z are all about 1.07e8 in size, z -1.07e8 (the bytes CC CC CC CC read as a float) are reported apart, as probable garbage.
// A deleted record (flag 0x20) is not judged.
void LowZ(CodeCtx& c) {
    if (c.rr.node.flags() & 0x20) return;
    constexpr float kLow = -30000.0f;
    auto garbage = [](float v) { return std::fabs(v) >= 1.06e8f && std::fabs(v) <= 1.08e8f; };  // about +-1.07e8 (the sign of x and y varies: Skyrim.esm 070468 has y +1.07e8)
    auto list = [](const std::vector<size_t>& idx) {
        std::string s;
        for (size_t i = 0; i < idx.size() && i < 20; ++i) s += (i ? ", " : "") + std::to_string(idx[i]);
        if (idx.size() > 20) s += " and " + std::to_string(idx.size() - 20) + " more";
        return s;
    };
    auto vertices = [](size_t n) { return std::to_string(n) + (n == 1 ? " vertex" : " vertices"); };  // "1 vertex", "2 vertices"
    for (size_t k = 0; k < c.rr.subs.size(); ++k) {
        if (c.rr.rt == "NAVM") {
            if (c.rr.sigs[k] != "NVNM") continue;
            Value v;
            NavMesh m;
            if (!c.DecodeAt(k, &v) || !NavMeshFromValue(v, &m, nullptr)) continue;
            std::vector<size_t> low, junk;
            for (size_t i = 0; i < m.vertices.size(); ++i) {
                const NavVertex& p = m.vertices[i];
                if (garbage(p.x) && garbage(p.y) && garbage(p.z)) junk.push_back(i);
                else if (p.z <= kLow) low.push_back(i);
            }
            if (!low.empty())
                c.Report("NVNM.vertices", vertices(low.size()) + " at z <= -30000",
                         "NVNM has " + vertices(low.size()) + " at or below z -30000 (vertex " + list(low) +
                             "): the long-standing modding convention for a navmesh that cannot be deleted, moved out of sight; information only, not an error");
            if (!junk.empty())
                c.Report("NVNM.vertices", vertices(junk.size()) + " of about 1.07e8",
                         "NVNM has " + vertices(junk.size()) + " whose x, y and z are all about 1.07e8 in size (z -1.07e8: the bytes CC CC CC CC read as a float; vertex " + list(junk) +
                             "): probable garbage, not a deliberate position (7 navmeshes of Skyrim.esm have them); information only, not an error");
        } else {
            if (c.rr.sigs[k] != "DATA" || c.rr.subs[k].size < 12) continue;
            float z;
            std::memcpy(&z, c.rr.subs[k].data + 8, 4);
            if (!(z <= kLow)) continue;
            char b[32];
            snprintf(b, sizeof(b), "%g", z);
            c.Report("DATA.pos_z", b,
                     std::string("DATA.pos_z is ") + b + ", at or below -30000: the long-standing modding convention for an object that is disabled, moved out of sight; information only, not an error");
        }
    }
}

// C-NAVM-017: the NVNM decodes with the catalogue and reads to its end.
void NavmDecodes(CodeCtx& c) {
    for (size_t k = 0; k < c.rr.subs.size(); ++k) {
        if (c.rr.sigs[k] != "NVNM") continue;
        FieldCapture cap;
        std::string why;
        if (!c.CaptureAt(k, &cap, &why)) {
            c.Report("NVNM", std::to_string(c.rr.subs[k].size) + " bytes", "NVNM does not decode (" + (why.empty() ? std::string("it is shorter than its parts need") : why) + "): " + c.rule->expect);
        } else if (!cap.tail.empty()) {
            c.Report("NVNM", std::to_string(cap.tail.size()) + " bytes past its end", "NVNM has " + std::to_string(cap.tail.size()) + " byte(s) past what decodes: " + c.rule->expect);
        }
    }
}

size_t FirstOf(const RecordRun& rr, const char* sig, size_t from = 0) {
    for (size_t k = from; k < rr.sigs.size(); ++k)
        if (rr.sigs[k] == sig) return k;
    return SIZE_MAX;
}

void CellXclc(CodeCtx& c) {  // A-CELL-004
    size_t x = FirstOf(c.rr, "XCLC");
    if (x == SIZE_MAX) return;
    size_t d = FirstOf(c.rr, "DATA");
    if (d != SIZE_MAX && c.rr.subs[d].size >= 1 && (c.rr.subs[d].data[0] & 1)) c.Report("XCLC", "present", "XCLC (exterior grid position) on an interior cell");
    else if (d != SIZE_MAX && d > x) c.Report("XCLC", "before DATA", "XCLC comes before DATA");
}

void Xwcn(CodeCtx& c) {  // A-CELL-022
    for (size_t k = 0; k < c.rr.sigs.size(); ++k) {
        if (c.rr.sigs[k] != "XWCN") continue;
        if (k + 1 >= c.rr.sigs.size() || c.rr.sigs[k + 1] != "XWCU")
            c.Report("XWCN", "without XWCU after it", "XWCN (water current count) is not directly followed by XWCU");
    }
}

void AvifCnam(CodeCtx& c) {  // A-AVIF-001: the skill category is the CNAM before the first PNAM, of a skill (AVSK)
    if (FirstOf(c.rr, "AVSK") == SIZE_MAX) return;
    size_t p = FirstOf(c.rr, "PNAM");
    size_t k = FirstOf(c.rr, "CNAM");
    if (k == SIZE_MAX || (p != SIZE_MAX && k > p) || c.rr.subs[k].size < 4) return;
    uint32_t v = CodeCtx::U32(c.rr.subs[k].data);
    if (v > 3) c.Report("CNAM.skill_category", std::to_string(v), "");
}

void CollIntv(CodeCtx& c) {  // A-COLL-002
    size_t cn = FirstOf(c.rr, "CNAM");
    if (cn == SIZE_MAX) return;
    size_t in = FirstOf(c.rr, "INTV");
    if (in == SIZE_MAX) c.Report("INTV", "missing", "a collision layer with CNAM has no INTV");
    else if (in > cn) c.Report("INTV", "after CNAM", "INTV comes after CNAM");
}

void ImadOrder(CodeCtx& c) {  // B-IMAD-001
    size_t d = FirstOf(c.rr, "DNAM");
    static const std::set<std::string> curves = {"BNAM", "VNAM", "TNAM", "NAM1", "NAM2", "NAM3", "NAM4", "RNAM", "SNAM", "UNAM", "WNAM", "XNAM", "YNAM"};
    for (size_t k = 0; k < c.rr.sigs.size(); ++k) {
        const std::string& s = c.rr.sigs[k];
        bool curve = curves.count(s) || s.compare(1, 3, "IAD") == 0;
        if (!curve) continue;
        if (d == SIZE_MAX || d > k) {
            c.Report(SigShown(s), "before DNAM", "the curve " + SigShown(s) + " comes before DNAM" + (d == SIZE_MAX ? " (there is no DNAM)" : ""));
            return;
        }
    }
}

void LandVtxt(CodeCtx& c) {  // C-LAND-006
    for (size_t k = 0; k < c.rr.sigs.size(); ++k) {
        if (c.rr.sigs[k] != "VTXT") continue;
        const SubView& s = c.rr.subs[k];
        for (size_t o = 0; o + 8 <= s.size; o += 8) {
            float f;
            std::memcpy(&f, s.data + o + 4, 4);
            if (!(f <= 1.0f)) {
                c.Report("VTXT", FormatNumber(ShownFloat(f)), "VTXT entry " + std::to_string(o / 8) + " has opacity " + FormatNumber(ShownFloat(f)) + "; " + c.rule->expect);
                break;
            }
        }
    }
}

// A quest's aliases: ALST / ALLS ids in order.
std::vector<int64_t> AliasIds(const RecordRun& rr) {
    std::vector<int64_t> ids;
    for (size_t k = 0; k < rr.sigs.size(); ++k)
        if ((rr.sigs[k] == "ALST" || rr.sigs[k] == "ALLS") && rr.subs[k].size >= 4) ids.push_back(CodeCtx::U32(rr.subs[k].data));
    return ids;
}

void QustAliasUnique(CodeCtx& c) {  // D-QUST-005
    std::vector<int64_t> ids = AliasIds(c.rr);
    std::set<int64_t> seen, said;
    for (int64_t id : ids)
        if (!seen.insert(id).second && said.insert(id).second) c.Report("ALST", std::to_string(id), "alias ID " + std::to_string(id) + " is used by two aliases of the quest");
}

void QustQsta(CodeCtx& c) {  // D-QUST-006
    std::vector<int64_t> ids = AliasIds(c.rr);
    for (size_t k = 0; k < c.rr.sigs.size(); ++k) {
        if (c.rr.sigs[k] != "QSTA" || c.rr.subs[k].size < 4) continue;
        int32_t a = static_cast<int32_t>(CodeCtx::U32(c.rr.subs[k].data));
        if (a != -1 && std::find(ids.begin(), ids.end(), a) == ids.end()) c.Report("QSTA.alias", std::to_string(a), "");
    }
}

void QustLogEntries(CodeCtx& c) {  // D-QUST-008
    size_t n = 0;
    std::string stage;
    for (size_t k = 0; k < c.rr.sigs.size(); ++k) {
        if (c.rr.sigs[k] == "INDX") {
            n = 0;
            stage = c.rr.subs[k].size >= 2 ? std::to_string(CodeCtx::U16(c.rr.subs[k].data)) : "?";
        } else if (c.rr.sigs[k] == "QSDT" && ++n == 257) {
            c.Report("QSDT", "more than 256", "quest stage " + stage + " has more than 256 log entries (QSDT); entry 256 gets index 0 again");
        }
    }
}

void QustCoct(CodeCtx& c) {  // S-SHARED-105: per alias, COCT == the CNTO that follow it in that alias
    bool inAlias = false;
    int64_t coct = -1, cnto = 0;
    auto close = [&]() {
        if (coct >= 0 && coct != cnto) c.Report("COCT", std::to_string(coct), "an alias's COCT is " + std::to_string(coct) + " but it has " + std::to_string(cnto) + " CNTO");
        coct = -1;
        cnto = 0;
    };
    for (size_t k = 0; k < c.rr.sigs.size(); ++k) {
        const std::string& s = c.rr.sigs[k];
        if (s == "ALST" || s == "ALLS") {
            close();
            inAlias = true;
        } else if (s == "ALED") {
            close();
            inAlias = false;
        } else if (inAlias && s == "COCT" && c.rr.subs[k].size >= 4) {
            close();
            coct = CodeCtx::U32(c.rr.subs[k].data);
        } else if (inAlias && s == "CNTO") {
            ++cnto;
        }
    }
    close();
}

void WthrSize(CodeCtx& c) {  // E-WTHR-005
    for (size_t k = 0; k < c.rr.sigs.size(); ++k)
        if (c.rr.sigs[k] == "DATA" && c.rr.subs[k].size != 17 && c.rr.subs[k].size != 19)
            c.Report("DATA", std::to_string(c.rr.subs[k].size) + " bytes", "");
}

void ChanceSum(CodeCtx& c) {  // G-SHARED-002
    const char* sig = c.rr.rt == "CLMT" ? "WLST" : "RDWT";
    for (size_t k = 0; k < c.rr.sigs.size(); ++k) {
        if (c.rr.sigs[k] != sig) continue;
        const SubView& s = c.rr.subs[k];
        if (s.size == 0 || s.size % 12 != 0) continue;
        uint64_t sum = 0;
        for (size_t o = 0; o + 12 <= s.size; o += 12) sum += CodeCtx::U32(s.data + o + 4);
        if (sum != 100) c.Report(std::string(sig) + ".chance", std::to_string(sum) + " in all", "the weather chances of " + std::string(sig) + " add up to " + std::to_string(sum) + "; " + c.rule->expect);
    }
}

void LvloOrder(CodeCtx& c) {  // C-LVLI-006
    // A leveled list is read in level order: the game and the Creation Kit sort what they load. An entry below the highest level before it
    // grows the loader's array (R-SHARED-002 judges when that passes 255); within the limit nothing is lost and the list is saved sorted.
    // The same simulation as R-SHARED-002's: an LVLO is read the same way by both.
    std::vector<SubView> subs;
    for (size_t k = 0; k < c.rr.subs.size(); ++k)
        if (c.rr.sigs[k] != "Record Header") subs.push_back(c.rr.subs[k]);
    const LvloGrowth g = LvloGrowthOf(subs);
    if (!g.outOfOrder) return;
    const std::string n = std::to_string(g.outOfOrder), all = std::to_string(g.entries);
    c.Report("LVLO", n + " of " + all,
             g.outOfOrder == 1 ? "1 of the " + all + " entries is below the highest level before it (the loader grows its array for it)"
                               : n + " of the " + all + " entries are below the highest level before them (the loader grows its array for each)");
}

void VmadSize(CodeCtx& c) {  // S-SHARED-051
    for (size_t k = 0; k < c.rr.sigs.size(); ++k)
        if (c.rr.sigs[k] == "VMAD" && c.rr.subs[k].size > 1048576) c.Report("VMAD", std::to_string(c.rr.subs[k].size) + " bytes", "");
}

void CisOrder(CodeCtx& c) {  // S-SHARED-013
    for (size_t k = 0; k < c.rr.sigs.size(); ++k) {
        const std::string& s = c.rr.sigs[k];
        if (s != "CIS1" && s != "CIS2") continue;
        int fn = -1;
        if (k > 0 && c.rr.sigs[k - 1] == "CTDA" && c.rr.subs[k - 1].size >= 10) fn = CodeCtx::U16(c.rr.subs[k - 1].data + 8);
        bool ok = s == "CIS1" ? (fn == 447 || fn == 675) : (fn == 629 || fn == 630);
        if (!ok) c.Report(s, fn < 0 ? "not after a condition" : "after function " + std::to_string(fn), "");
    }
}

void CoedOwner(CodeCtx& c) {  // S-SHARED-151
    for (size_t k = 0; k < c.rr.sigs.size(); ++k) {
        if (c.rr.sigs[k] != "COED" || c.rr.subs[k].size < 8) continue;
        uint32_t owner = CodeCtx::U32(c.rr.subs[k].data), second = CodeCtx::U32(c.rr.subs[k].data + 4);
        if (owner == 0) continue;
        std::string t;
        if (c.run.typeOf(owner, &t) != 1) continue;
        t = t.substr(0, t.find('@'));
        if (t == "NPC_") {
            if (second == 0 || second == 0xFFFFFFFF) continue;
            std::string g;
            int r = c.run.typeOf(second, &g);
            g = g.substr(0, g.find('@'));
            if (r == 1 && g != "GLOB") c.Report("COED.global_variable_or_rank", c.run.FormKey(second) + " (" + g + ")", "");
        } else if (t == "FACT") {
            if (static_cast<int32_t>(second) < -1) c.Report("COED.global_variable_or_rank", std::to_string(static_cast<int32_t>(second)), "");
        }
    }
}

void ScenAlias(CodeCtx& c) {  // E-SCEN-001 (ALID) / E-SCEN-002 (HTID): the quest's aliases, when it is in this plugin
    size_t p = FirstOf(c.rr, "PNAM");
    if (p == SIZE_MAX || c.rr.subs[p].size < 4) return;
    uint32_t quest = CodeCtx::U32(c.rr.subs[p].data);
    const uint32_t self = static_cast<uint32_t>(c.run.masters.size());
    const uint32_t key = (quest >> 24) >= self ? (self << 24 | (quest & 0xFFFFFF)) : quest;
    const auto* found = c.run.doc.Find(key);
    if (!found || found->empty()) return;  // a master's quest: not judged
    const Node* qn = c.run.doc.At((*found)[0]);
    if (!qn || SigText(qn->sig()) != "QUST") return;
    Bytes scratch;
    const uint8_t* body;
    size_t size;
    if (!Document::PlainBody(*qn, &scratch, &body, &size)) return;
    ParsedBody pb = ParseBody(body, size);
    std::set<int64_t> ids;
    for (const SubView& s : pb.subs) {
        std::string sg = SigText(s.sig);
        if ((sg == "ALST" || sg == "ALLS") && s.size >= 4) ids.insert(CodeCtx::U32(s.data));
    }
    const char* sig = c.rule->id == "E-SCEN-001" ? "ALID" : "HTID";
    for (size_t k = 0; k < c.rr.sigs.size(); ++k) {
        if (c.rr.sigs[k] != sig || c.rr.subs[k].size < 4) continue;
        int32_t a = static_cast<int32_t>(CodeCtx::U32(c.rr.subs[k].data));
        if (a != -1 && !ids.count(a)) c.Report(std::string(sig), std::to_string(a), "");
    }
}

void ScenStartPhase(CodeCtx& c) {  // E-SCEN-009: an action's start phase (SNAM after ANAM, not after ENAM) < phases
    int64_t phases = 0;
    for (const auto& s : c.rr.sigs) phases += s == "HNAM";
    phases /= 2;
    std::string last;
    for (size_t k = 0; k < c.rr.sigs.size(); ++k) {
        const std::string& s = c.rr.sigs[k];
        if (s == "ANAM" || s == "ENAM") last = s;
        if (s != "SNAM" || last != "ANAM" || c.rr.subs[k].size != 4) continue;
        uint32_t v = CodeCtx::U32(c.rr.subs[k].data);
        if (v > 0xFFFF) continue;  // a timer float
        if (static_cast<int64_t>(v) >= phases) c.Report("SNAM", std::to_string(v) + " (" + std::to_string(phases) + " phases)", "");
    }
}

// The R- rules: record shapes the game reads by position (crash_rules.h). One function serves them all; it reports the
// issues of the rule id it was asked for.
void CrashShape(CodeCtx& c) {
    std::vector<SubView> subs;
    for (size_t k = 0; k < c.rr.subs.size(); ++k)
        if (c.rr.sigs[k] != "Record Header") subs.push_back(c.rr.subs[k]);
    for (const CrashIssue& i : CrashIssues(c.rr.rt, subs))
        if (c.rule->id == i.rule) c.Report(i.field, i.value, i.what);
}

// A rating as the file holds it, in hundredths, as text: 100000 is "1000", 34464 is "344.64".
std::string Hundredths(uint32_t raw) {
    std::string s = std::to_string(raw / 100);
    if (uint32_t f = raw % 100) {
        s += '.';
        s += static_cast<char>('0' + f / 10);
        if (f % 10) s += static_cast<char>('0' + f % 10);
    }
    return s;
}

// A-ARMO-002: ARMO DNAM is 4 bytes; the game and the Creation Kit read all 4 and use the low 2 as the rating (x 100). Bytes 3
// and 4 not zero: a 32-bit rating was written, or a condition level. The catalog keeps the layout the code reads.
void ArmoRatingWidth(CodeCtx& c) {
    for (size_t k = 0; k < c.rr.sigs.size(); ++k) {
        if (c.rr.sigs[k] != "DNAM" || c.rr.subs[k].size < 4) continue;
        const uint8_t* p = c.rr.subs[k].data;
        if (!p[2] && !p[3]) continue;
        const std::string written = Hundredths(CodeCtx::U32(p)), used = Hundredths(CodeCtx::U16(p));
        char bytes[12];
        snprintf(bytes, sizeof(bytes), "%02X %02X %02X %02X", p[0], p[1], p[2], p[3]);
        // Byte 4 zero: byte 3 alone may be the Creation Kit's condition level, so nothing is said about what was meant.
        std::string what = "DNAM is " + std::string(bytes) + ": ";
        if (p[3])
            what += "the file seems to mean an armor rating of " + written + " (all 4 bytes as one 32-bit number, /100), but the game uses " +
                    used + " (the low 2 bytes, /100)";
        else
            what += "byte 3 is not zero (a 32-bit rating of " + written + ", or a condition level); the game uses " + used;
        // The ops that clear them: set writes only the member it names, so setting the rating leaves them.
        const std::string head = "{\"op\":\"set\",\"form\":\"" + c.run.FormKey(c.rr.node.formId()) + "\",\"field\":\"DNAM.";
        std::string ops;
        if (p[2]) ops = head + "condition_level\",\"value\":0}";
        if (p[3]) ops += (ops.empty() ? "" : ",") + head + "unused\",\"value\":\"00\"}";
        what += ". To clear the extra bytes, run skqe-w apply with the ops [" + ops + "]; the rating stays " + used +
                ". If " + written + " is the rating wanted, set DNAM.armor_rating again too, to at most 655.35, the most the game holds";
        c.Report("DNAM.armor_rating", written + " (game: " + used + ")", what);
    }
}

struct CodeRule {
    const char* id;
    CodeFn fn;
};
const CodeRule kCodeRules[] = {
    {"C-NAVM-002", NavmTriangles}, {"C-NAVM-003", NavmTriangles}, {"C-NAVM-005", NavmTriangles}, {"C-NAVM-006", NavmTriangles},
    {"C-NAVM-012", NavmGeometry},  {"C-NAVM-013", NavmGeometry},  {"C-NAVM-014", NavmGeometry},  {"C-NAVM-015", NavmGeometry},
    {"C-NAVM-016", NavmGeometry},  {"C-NAVM-017", NavmDecodes},
    {"S-SHARED-199", LowZ},
    {"A-CELL-004", CellXclc},      {"A-CELL-022", Xwcn},          {"A-AVIF-001", AvifCnam},      {"A-COLL-002", CollIntv},
    {"B-IMAD-001", ImadOrder},     {"C-LAND-006", LandVtxt},      {"D-QUST-005", QustAliasUnique}, {"D-QUST-006", QustQsta},
    {"D-QUST-008", QustLogEntries}, {"S-SHARED-105", QustCoct},    {"E-WTHR-005", WthrSize},      {"G-SHARED-002", ChanceSum},
    {"A-ARMO-002", ArmoRatingWidth},
    {"C-LVLI-006", LvloOrder},     {"S-SHARED-051", VmadSize},    {"S-SHARED-013", CisOrder},    {"S-SHARED-151", CoedOwner},   {"E-SCEN-001", ScenAlias},
    {"E-SCEN-002", ScenAlias},     {"E-SCEN-009", ScenStartPhase},
    {"R-REFR-001", CrashShape},    {"R-REFR-002", CrashShape},    {"R-REFR-003", CrashShape},    {"R-REFR-004", CrashShape},
    {"R-REFR-005", CrashShape},    {"R-SHARED-001", CrashShape},  {"R-CELL-001", CrashShape},    {"R-WTHR-001", CrashShape},
    {"R-PERK-001", CrashShape},    {"R-PACK-001", CrashShape},    {"R-QUST-001", CrashShape},
    {"R-HDPT-001", CrashShape},    {"R-SCEN-001", CrashShape},    {"R-LAND-001", CrashShape},    {"R-MGEF-001", CrashShape},
    {"R-BPTD-001", CrashShape},    {"R-WEAP-001", CrashShape},    {"R-PROJ-001", CrashShape},    {"R-SHARED-002", CrashShape},
};
// Whole-file rules: A-ADDN-001, S-SHARED-011, S-TES4-002, S-TES4-006 (run in ValidateRecords).
const char* const kFileRules[] = {"A-ADDN-001", "S-SHARED-011", "S-TES4-002", "S-TES4-006"};

}  // namespace

std::vector<std::string> CodeRuleIds() {
    std::vector<std::string> ids;
    for (const CodeRule& c : kCodeRules) ids.push_back(c.id);
    for (const char* f : kFileRules) ids.push_back(f);
    // The persistence rules, run by check itself (persistence.h).
    for (const auto& p : PersistenceRuleIds()) ids.push_back(p);
    // The navmesh integrity rules, run by check itself (nav_scan.h).
    for (const auto& n : navscan::NavIntegrityRuleIds()) ids.push_back(n);
    // The cycle rules, run by check itself (cycles.h).
    for (const auto& c : CycleRuleIds()) ids.push_back(c);
    return ids;
}

void ValidateRecords(const Document& doc, const std::vector<const Node*>& records, const PatternCatalog& catalog,
                     const ValidationOptions& opt, const TargetTypeFn& targetType, const std::vector<std::string>& masters,
                     std::vector<std::vector<RuleFinding>>* perRecord, std::vector<RuleFinding>* fileFindings,
                     ValidationStats* stats) {
    perRecord->assign(records.size(), {});
    if (!opt.rules || !opt.rules->impl()) return;
    const RuleSet& rs = *opt.rules;
    Runner run{doc, catalog, *rs.impl(), opt, targetType, masters};
    run.localized = (doc.tes4()->flags() & 0x80) != 0;
    // The code rules that run, per record type.
    std::vector<std::pair<const ValidationRule*, CodeFn>> code;
    for (const CodeRule& c : kCodeRules) {
        const ValidationRule* r = rs.Find(c.id);
        if (r && r->status == "code" && RuleSelected(*r, opt)) code.emplace_back(r, c.fn);
    }
    auto one = [&](const Node& n, std::vector<RuleFinding>* out) {
        RecordRun rr(run, n);
        Bytes scratch;
        const uint8_t* body;
        size_t size;
        if (!Document::PlainBody(n, &scratch, &body, &size)) return;
        ParsedBody pb = ParseBody(body, size);
        if (pb.issue != BodyIssue::None && pb.issue != BodyIssue::TrailingBytes) return;  // DAMAGED_RECORD says it
        rr.subs = std::move(pb.subs);
        for (const SubView& s : rr.subs) rr.sigs.push_back(SigText(s.sig));
        // The record header, as a field of its own.
        const Pattern* hp = catalog.Find(rr.rt, "Record Header");
        auto typeRules = run.im.byType.find(rr.rt);
        if (hp && typeRules != run.im.byType.end() && typeRules->second.count("Record Header")) {
            SubView hv;
            hv.sig = MakeSig("XXXX");  // not used
            hv.data = n.header.data();
            hv.size = n.header.size();
            rr.subs.insert(rr.subs.begin(), hv);
            rr.sigs.insert(rr.sigs.begin(), "Record Header");
        }
        run.Decode(rr);
        run.Judge(rr, out);
        for (const auto& [r, fn] : code) {
            if (!HasType(*r, rr.rt)) continue;
            CodeCtx c{run, rr, out, r};
            fn(c);
        }
    };
    // The header first.
    std::vector<RuleFinding> head;
    one(*doc.tes4(), &head);
    unsigned threads = opt.threads ? opt.threads : std::max(1u, std::thread::hardware_concurrency());
    std::atomic<size_t> next{0};
    auto work = [&]() {
        for (size_t i; (i = next++) < records.size();) one(*records[i], &(*perRecord)[i]);
    };
    std::vector<std::thread> pool;
    for (unsigned t = 1; t < threads; ++t) pool.emplace_back(work);
    work();
    for (auto& t : pool) t.join();

    // Whole-file rules.
    const uint32_t self = static_cast<uint32_t>(masters.size());
    auto rule = [&](const char* id) -> const ValidationRule* {
        const ValidationRule* r = rs.Find(id);
        return r && r->status == "code" && RuleSelected(*r, opt) ? r : nullptr;
    };
    auto find = [&](const ValidationRule* r, const Node& n, const std::string& field, const std::string& value, const std::string& what) {
        RuleFinding f;
        f.rule = r;
        f.form = run.FormKey(n.formId());
        f.type = SigText(n.sig());
        f.field = field;
        f.value = value;
        f.what = what;
        return f;
    };
    auto subsOf = [](const Node& n, Bytes* scratch, ParsedBody* pb) {
        const uint8_t* body;
        size_t size;
        if (!Document::PlainBody(n, scratch, &body, &size)) return false;
        *pb = ParseBody(body, size);
        return true;
    };
    if (const ValidationRule* r = rule("S-SHARED-011")) {
        std::unordered_map<std::string, size_t> first;
        for (size_t i = 0; i < records.size(); ++i) {
            const Node& n = *records[i];
            if (n.flags() & 0x20) continue;  // deleted
            Bytes sc;
            ParsedBody pb;
            if (!subsOf(n, &sc, &pb) || pb.subs.empty() || SigText(pb.subs[0].sig) != "EDID") continue;
            const SubView& s = pb.subs[0];
            std::string e(reinterpret_cast<const char*>(s.data), s.size);
            while (!e.empty() && e.back() == '\0') e.pop_back();
            if (e.empty()) continue;
            auto [it, fresh] = first.emplace(Lower(e), i);
            if (!fresh)
                (*perRecord)[i].push_back(find(r, n, "EDID", "'" + e + "'",
                                               "EDID is '" + e + "', also the editor ID of " + run.FormKey(records[it->second]->formId()) + "; " + r->expect));
        }
    }
    if (const ValidationRule* r = rule("A-ADDN-001")) {
        std::unordered_map<uint32_t, size_t> first;
        for (size_t i = 0; i < records.size(); ++i) {
            const Node& n = *records[i];
            if (SigText(n.sig()) != "ADDN" || (n.flags() & 0x20)) continue;
            Bytes sc;
            ParsedBody pb;
            if (!subsOf(n, &sc, &pb)) continue;
            for (const SubView& s : pb.subs) {
                if (SigText(s.sig) != "DATA" || s.size < 4) continue;
                uint32_t idx = CodeCtx::U32(s.data);
                if (idx == 0xFFFFFFFF) break;
                auto [it, fresh] = first.emplace(idx, i);
                if (!fresh)
                    (*perRecord)[i].push_back(find(r, n, "DATA.index", std::to_string(idx),
                                                   "DATA.index is " + std::to_string(idx) + ", also the index of " + run.FormKey(records[it->second]->formId()) + "; " + r->expect));
                break;
            }
        }
    }
    const std::string lowName = Lower(doc.name());
    const bool light = (doc.tes4()->flags() & 0x200) != 0 || (lowName.size() > 4 && lowName.compare(lowName.size() - 4, 4, ".esl") == 0);
    if (const ValidationRule* r = rule("S-TES4-002"); r && light) {
        size_t n = 0;
        std::string firstForm;
        for (const Node* rec : records) {
            if ((rec->formId() >> 24) < self || (rec->formId() & 0xFFFFFF) <= 0xFFF) continue;
            if (n++ == 0) firstForm = run.FormKey(rec->formId());
        }
        if (n) {
            RuleFinding f;
            f.rule = r;
            f.type = "TES4";
            f.field = "Record Header.flags";
            f.value = "light";
            f.what = "the plugin is light (ESL) but " + std::to_string(n) + " of its own records have object IDs above FFF, first " + firstForm + "; " + r->expect;
            fileFindings->push_back(std::move(f));
        }
    }
    if (const ValidationRule* r = rule("S-TES4-006")) {
        Bytes sc;
        ParsedBody pb;
        if (subsOf(*doc.tes4(), &sc, &pb)) {
            for (const SubView& s : pb.subs) {
                if (SigText(s.sig) != "INCC" || s.size < 4) continue;
                uint32_t stored = CodeCtx::U32(s.data);
                uint32_t interiors = 0;
                for (const Node* rec : records) {
                    if (SigText(rec->sig()) != "CELL") continue;
                    Bytes c2;
                    ParsedBody p2;
                    if (!subsOf(*rec, &c2, &p2)) continue;
                    for (const SubView& d : p2.subs)
                        if (SigText(d.sig) == "DATA" && d.size >= 1) {
                            interiors += d.data[0] & 1;
                            break;
                        }
                }
                if (stored != interiors) {
                    RuleFinding f;
                    f.rule = r;
                    f.type = "TES4";
                    f.field = "INCC";
                    f.value = std::to_string(stored);
                    f.what = "INCC is " + std::to_string(stored) + ", the plugin holds " + std::to_string(interiors) + " interior cell records; " + r->expect;
                    fileFindings->push_back(std::move(f));
                }
            }
        }
    }
    for (auto& f : head) fileFindings->push_back(std::move(f));
    if (stats) {
        stats->evaluated += run.evaluated;
        stats->notJudged += run.notJudged;
        stats->noRecord += run.noRecord;
        stats->unreadable += run.unreadable;
        stats->undecodable += run.undecodable;
    }
}

std::string EvaluateForTest(const std::string& expr, double v, bool* result) {
    std::string err;
    ExprPtr e = Parser::ParseText(expr, &err);
    if (!e) return "parse: " + err;
    struct Ctx : EvalCtx {
        EV F(const std::string&) override { Cannot("no record"); }
        int64_t Count(const std::string&) override { Cannot("no record"); }
        int64_t Size(const std::string&) override { Cannot("no record"); }
        EV TargetType(uint32_t) override { Cannot("no record"); }
    } c;
    c.v = std::trunc(v) == v && std::fabs(v) < 9e18 ? EV::MakeInt(static_cast<int64_t>(v)) : EV::MakeFloat(v);
    try {
        *result = Truth(Eval(*e, c));
    } catch (const Unjudged& u) {
        return "unjudged: " + u.why;
    }
    return "";
}

}  // namespace skqe::edit
