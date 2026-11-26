#include <algorithm>
#include <cstring>
#include <map>

#include "shader.h"
#include "shader_lex.h"

namespace gm {
namespace glsl {

namespace {

constexpr uint16_t TAG_VAR = 0;
constexpr uint16_t TAG_CONST = 0x4000;
constexpr uint16_t TAG_TEMP = 0x8000;
constexpr uint16_t TAG_MASK = 0xC000;

constexpr const char* FRAGMENT_PRELUDE =
    "uniform sampler2D gm_BaseTexture;\n"
    "uniform bool gm_AlphaTestEnabled;\n"
    "uniform float gm_AlphaRefValue;\n"
    "void DoAlphaTest(vec4 SrcColour) { if (gm_AlphaTestEnabled) { if (SrcColour.a <= gm_AlphaRefValue) { discard; } } }\n";

struct Fail {
    std::string text;
};

struct S {
    bool k = true;
    float c = 0;
    uint16_t r = 0;
};

struct Val {
    Type t;
    S s[16];
    bool lv = false;
};

struct Sym {
    std::string name;
    Type t;
    std::vector<S> s;
    bool lv = false;
};

struct Param {
    std::string name;
    Type t;
    bool out = false;
};

struct Fn {
    std::string name;
    Type ret;
    std::vector<Param> params;
    size_t open = 0;
    size_t close = 0;
    bool body = false;
};

struct Frame {
    Val ret;
    Type type;
    bool nested = false;
};

Type make_type(Base b, int rows, int cols) {
    Type t;
    t.base = b;
    t.rows = (uint8_t)rows;
    t.cols = (uint8_t)cols;
    return t;
}

bool type_named(const std::string& n, Type& t) {
    static const struct {
        const char* name;
        Base base;
        int rows, cols;
    } table[] = {
        {"void", T_VOID, 1, 1},   {"float", T_FLOAT, 1, 1}, {"int", T_INT, 1, 1},     {"bool", T_BOOL, 1, 1},   {"vec2", T_FLOAT, 2, 1},
        {"vec3", T_FLOAT, 3, 1},  {"vec4", T_FLOAT, 4, 1},  {"ivec2", T_INT, 2, 1},   {"ivec3", T_INT, 3, 1},   {"ivec4", T_INT, 4, 1},
        {"bvec2", T_BOOL, 2, 1},  {"bvec3", T_BOOL, 3, 1},  {"bvec4", T_BOOL, 4, 1},  {"mat2", T_FLOAT, 2, 2},   {"mat3", T_FLOAT, 3, 3},
        {"mat4", T_FLOAT, 4, 4},  {"sampler2D", T_SAMPLER, 1, 1},
    };
    for (const auto& e : table) {
        if (n == e.name) {
            t = make_type(e.base, e.rows, e.cols);
            return true;
        }
    }
    return false;
}

bool qualifier(const std::string& n) {
    static const char* const names[] = {"const", "uniform", "varying", "attribute", "in", "out", "inout", "highp", "mediump", "lowp", "invariant"};
    for (const char* q : names) {
        if (n == q) return true;
    }
    return false;
}

struct Compiler {
    Program& prog;
    Stage& st;
    bool vertex;
    std::vector<Tok> toks;
    size_t pos = 0;
    std::vector<Sym> globals;
    std::vector<Sym> locals;
    std::vector<size_t> scopes;
    std::vector<Fn> fns;
    std::vector<Frame> frames;
    std::map<uint32_t, uint16_t> kmap;
    std::vector<float> kvals;
    int nvar = 0;
    int ntmp = 0;
    int tmax = 0;
    int divergent = 0;
    int depth = 0;

    Compiler(Program& p, Stage& s, bool v) : prog(p), st(s), vertex(v) {}

    [[noreturn]] void fail(const std::string& why) const { throw Fail{"line " + std::to_string(toks[std::min(pos, toks.size() - 1)].line) + ": " + why}; }

    const Tok& peek(size_t k = 0) const { return toks[std::min(pos + k, toks.size() - 1)]; }
    bool is(const char* p, size_t k = 0) const { return peek(k).kind == Tok::PUNCT && peek(k).text == p; }
    bool word(const char* s, size_t k = 0) const { return peek(k).kind == Tok::ID && peek(k).text == s; }
    bool accept(const char* p) {
        if (!is(p)) return false;
        pos++;
        return true;
    }
    void expect(const char* p) {
        if (!accept(p)) fail(std::string("expected '") + p + "' but found '" + peek().text + "'");
    }
    std::string ident() {
        if (peek().kind != Tok::ID) fail("expected a name but found '" + peek().text + "'");
        return toks[pos++].text;
    }

    uint16_t alloc_tmp(int n) {
        uint16_t r = (uint16_t)(TAG_TEMP | ntmp);
        ntmp += n;
        tmax = std::max(tmax, ntmp);
        if (ntmp >= 0x3FFF) fail("shader needs too many registers");
        return r;
    }

    uint16_t alloc_var(int n) {
        uint16_t r = (uint16_t)(TAG_VAR | nvar);
        nvar += n;
        if (nvar >= 0x3FFF) fail("shader needs too many registers");
        return r;
    }

    uint16_t konst(float v) {
        uint32_t bits;
        std::memcpy(&bits, &v, 4);
        auto it = kmap.find(bits);
        if (it != kmap.end()) return it->second;
        if (kvals.size() >= 0x3FFF) fail("shader needs too many constants");
        uint16_t r = (uint16_t)(TAG_CONST | kvals.size());
        kvals.push_back(v);
        kmap[bits] = r;
        return r;
    }

    uint16_t reg(const S& s) { return s.k ? konst(s.c) : s.r; }

    S number(float v) const {
        S s;
        s.c = v;
        return s;
    }

    S temp() {
        S s;
        s.k = false;
        s.r = alloc_tmp(1);
        return s;
    }

    void emit(uint8_t code, uint16_t d, uint16_t a = 0, uint16_t b = 0, uint16_t c = 0, uint8_t aux = 0, int t = 0) {
        Op o;
        o.code = code;
        o.aux = aux;
        o.d = d;
        o.a = a;
        o.b = b;
        o.c = c;
        o.t = t;
        st.ops.push_back(o);
    }

    S op1(Code code, S a) {
        if (a.k) return number(fold(code, a.c, 0, 0));
        S d = temp();
        emit(code, d.r, a.r);
        return d;
    }

    S op2(Code code, S a, S b) {
        if (a.k && b.k) return number(fold(code, a.c, b.c, 0));
        S d = temp();
        emit(code, d.r, reg(a), reg(b));
        return d;
    }

    S op3(Code code, S a, S b, S c) {
        if (a.k && b.k && c.k) return number(fold(code, a.c, b.c, c.c));
        S d = temp();
        emit(code, d.r, reg(a), reg(b), reg(c));
        return d;
    }

    Val scalar(Base b, S s) const {
        Val v;
        v.t = make_type(b, 1, 1);
        v.s[0] = s;
        return v;
    }

    Val fresh(Type t) {
        Val v;
        v.t = t;
        for (int i = 0; i < t.comps(); i++) v.s[i] = temp();
        return v;
    }

    int comps(const Val& v) const { return v.t.comps(); }

    void need_numeric(const Val& v) const {
        if (v.t.base == T_VOID || v.t.base == T_SAMPLER || v.t.array) fail("operand is not a number");
    }

    Val lookup_val(const std::string& name, bool& found) {
        found = true;
        for (size_t i = locals.size(); i-- > 0;) {
            if (locals[i].name == name) return sym_val(locals[i]);
        }
        for (size_t i = globals.size(); i-- > 0;) {
            if (globals[i].name == name) return sym_val(globals[i]);
        }
        found = false;
        return Val();
    }

    Sym* sym_named(const std::string& name) {
        for (size_t i = locals.size(); i-- > 0;) {
            if (locals[i].name == name) return &locals[i];
        }
        for (size_t i = globals.size(); i-- > 0;) {
            if (globals[i].name == name) return &globals[i];
        }
        return nullptr;
    }

    Val sym_val(const Sym& s) const {
        Val v;
        v.t = s.t;
        v.lv = s.lv;
        int n = std::min<int>(s.t.comps(), 16);
        if (s.t.array) return v;
        for (int i = 0; i < n; i++) v.s[i] = s.s[i];
        return v;
    }

    Fn* fn_named(const std::string& name) {
        for (size_t i = fns.size(); i-- > 0;) {
            if (fns[i].name == name && fns[i].body) return &fns[i];
        }
        return nullptr;
    }

    S conv(S s, Base from, Base to) {
        if (from == to) return s;
        if (to == T_BOOL) return op2(OP_NE, s, number(0));
        if (to == T_INT && from == T_FLOAT) return op1(OP_TRUNC, s);
        return s;
    }

    Val convert(const Val& v, Type to) {
        if (v.t.base == T_SAMPLER || to.base == T_SAMPLER) {
            if (v.t.base != to.base) fail("cannot convert to or from a sampler");
            return v;
        }
        if (v.t.rows != to.rows || v.t.cols != to.cols) fail("type mismatch in conversion");
        Val r = v;
        r.t = to;
        r.lv = false;
        for (int i = 0; i < to.comps(); i++) r.s[i] = conv(v.s[i], v.t.base, to.base);
        return r;
    }

    Val broadcast(const Val& v, Type shape) const {
        Val r;
        r.t = shape;
        r.t.base = v.t.base;
        for (int i = 0; i < shape.comps(); i++) r.s[i] = v.s[0];
        return r;
    }

    Type shape_of(const Val& a, const Val& b) const {
        if (a.t.scalar()) return b.t;
        if (b.t.scalar()) return a.t;
        if (a.t.rows != b.t.rows || a.t.cols != b.t.cols) fail("operand sizes do not match");
        return a.t;
    }

    Val map1(Code code, const Val& a, bool keep_base = false) {
        need_numeric(a);
        Val r;
        r.t = a.t;
        if (!keep_base) r.t.base = T_FLOAT;
        for (int i = 0; i < comps(a); i++) r.s[i] = op1(code, a.s[i]);
        return r;
    }

    Val map2(Code code, const Val& a, const Val& b, bool keep_base = false) {
        need_numeric(a);
        need_numeric(b);
        Type shape = shape_of(a, b);
        Val r;
        r.t = shape;
        r.t.base = keep_base && a.t.base == T_INT && b.t.base == T_INT ? T_INT : T_FLOAT;
        for (int i = 0; i < shape.comps(); i++) r.s[i] = op2(code, a.s[a.t.scalar() ? 0 : i], b.s[b.t.scalar() ? 0 : i]);
        return r;
    }

    Val map3(Code code, const Val& a, const Val& b, const Val& c) {
        need_numeric(a);
        need_numeric(b);
        need_numeric(c);
        Type shape = a.t.scalar() ? (b.t.scalar() ? c.t : b.t) : a.t;
        Val r;
        r.t = shape;
        r.t.base = T_FLOAT;
        for (int i = 0; i < shape.comps(); i++) {
            r.s[i] = op3(code, a.s[a.t.scalar() ? 0 : i], b.s[b.t.scalar() ? 0 : i], c.s[c.t.scalar() ? 0 : i]);
        }
        return r;
    }

    S sum_products(const S* a, const S* b, int n, int stride_a, int stride_b) {
        S acc = op2(OP_MUL, a[0], b[0]);
        for (int i = 1; i < n; i++) acc = op2(OP_ADD, acc, op2(OP_MUL, a[i * stride_a], b[i * stride_b]));
        return acc;
    }

    Val dot_val(const Val& a, const Val& b) {
        if (a.t.rows != b.t.rows || a.t.cols != 1 || b.t.cols != 1) fail("dot needs vectors of one size");
        return scalar(T_FLOAT, sum_products(a.s, b.s, a.t.rows, 1, 1));
    }

    Val matmul(const Val& a, const Val& b) {
        if (a.t.cols > 1 && b.t.cols == 1 && a.t.cols == b.t.rows) {
            Val r;
            r.t = make_type(T_FLOAT, a.t.rows, 1);
            int n = a.t.cols;
            for (int row = 0; row < a.t.rows; row++) {
                S acc = op2(OP_MUL, a.s[row], b.s[0]);
                for (int j = 1; j < n; j++) acc = op2(OP_ADD, acc, op2(OP_MUL, a.s[j * a.t.rows + row], b.s[j]));
                r.s[row] = acc;
            }
            return r;
        }
        if (a.t.cols == 1 && b.t.cols > 1 && a.t.rows == b.t.rows) {
            Val r;
            r.t = make_type(T_FLOAT, b.t.cols, 1);
            for (int col = 0; col < b.t.cols; col++) r.s[col] = sum_products(a.s, &b.s[col * b.t.rows], a.t.rows, 1, 1);
            return r;
        }
        if (a.t.cols > 1 && b.t.cols > 1 && a.t.cols == b.t.rows) {
            Val r;
            r.t = make_type(T_FLOAT, a.t.rows, b.t.cols);
            for (int col = 0; col < b.t.cols; col++) {
                for (int row = 0; row < a.t.rows; row++) {
                    S acc = op2(OP_MUL, a.s[row], b.s[col * b.t.rows]);
                    for (int k = 1; k < a.t.cols; k++) acc = op2(OP_ADD, acc, op2(OP_MUL, a.s[k * a.t.rows + row], b.s[col * b.t.rows + k]));
                    r.s[col * a.t.rows + row] = acc;
                }
            }
            return r;
        }
        fail("matrix sizes do not match");
    }

    Val arith(char op, const Val& a, const Val& b) {
        need_numeric(a);
        need_numeric(b);
        if (op == '*' && (a.t.cols > 1 || b.t.cols > 1) && !a.t.scalar() && !b.t.scalar()) return matmul(a, b);
        Code code = op == '+' ? OP_ADD : op == '-' ? OP_SUB : op == '*' ? OP_MUL : OP_DIV;
        bool ints = a.t.base == T_INT && b.t.base == T_INT;
        if (ints && op == '/') code = OP_IDIV;
        Type shape = shape_of(a, b);
        Val r;
        r.t = shape;
        r.t.base = ints ? T_INT : T_FLOAT;
        for (int i = 0; i < shape.comps(); i++) r.s[i] = op2(code, a.s[a.t.scalar() ? 0 : i], b.s[b.t.scalar() ? 0 : i]);
        return r;
    }

    Val binary_op(const std::string& op, const Val& a, const Val& b) {
        if (op == "&&" || op == "||" || op == "^^") {
            if (!a.t.scalar() || !b.t.scalar()) fail("logic operators need single values");
            Code code = op == "&&" ? OP_AND : op == "||" ? OP_OR : OP_XOR;
            return scalar(T_BOOL, op2(code, conv(a.s[0], a.t.base, T_BOOL), conv(b.s[0], b.t.base, T_BOOL)));
        }
        if (op == "==" || op == "!=") {
            if (a.t.rows != b.t.rows || a.t.cols != b.t.cols) fail("cannot compare values of different sizes");
            Val r;
            r.t = make_type(T_BOOL, 1, 1);
            S acc = op2(op == "==" ? OP_EQ : OP_NE, a.s[0], b.s[0]);
            for (int i = 1; i < comps(a); i++) acc = op2(op == "==" ? OP_AND : OP_OR, acc, op2(op == "==" ? OP_EQ : OP_NE, a.s[i], b.s[i]));
            r.s[0] = acc;
            return r;
        }
        if (op == "<" || op == "<=" || op == ">" || op == ">=") {
            if (!a.t.scalar() || !b.t.scalar()) fail("comparison needs single values");
            S x = a.s[0], y = b.s[0];
            if (op == ">" || op == ">=") std::swap(x, y);
            return scalar(T_BOOL, op2(op == "<" || op == ">" ? OP_LT : OP_LE, x, y));
        }
        if (op == "%") {
            if (a.t.base != T_INT || b.t.base != T_INT) fail("% needs integers");
            return map2(OP_MOD, a, b, true);
        }
        return arith(op[0], a, b);
    }

    Val negate(const Val& a) {
        need_numeric(a);
        Val r;
        r.t = a.t;
        for (int i = 0; i < comps(a); i++) r.s[i] = op1(OP_NEG, a.s[i]);
        return r;
    }

    Val select(const Val& c, const Val& a, const Val& b) {
        if (!c.t.scalar()) fail("condition must be a single value");
        if (a.t.base == T_SAMPLER) fail("cannot select between samplers");
        Val bb = b;
        if (a.t.base != b.t.base) bb = convert(b, make_type(a.t.base, b.t.rows, b.t.cols));
        if (a.t.rows != bb.t.rows || a.t.cols != bb.t.cols) fail("branches of ?: differ in size");
        Val r;
        r.t = a.t;
        S cond = conv(c.s[0], c.t.base, T_BOOL);
        for (int i = 0; i < comps(a); i++) r.s[i] = op3(OP_SEL, cond, a.s[i], bb.s[i]);
        return r;
    }

    Val snapshot(const Val& v) {
        Val r = v;
        r.lv = false;
        for (int i = 0; i < comps(v); i++) {
            if (v.s[i].k) continue;
            S t = temp();
            emit(OP_MOV, t.r, v.s[i].r);
            r.s[i] = t;
        }
        return r;
    }

    void store(const Val& dst, const Val& value) {
        if (!dst.lv) fail("left side is not assignable");
        Val v = convert(value, dst.t);
        bool alias = false;
        for (int i = 0; i < comps(dst) && !alias; i++) {
            for (int j = 0; j < comps(dst); j++) {
                if (!v.s[j].k && v.s[j].r == dst.s[i].r && i != j) alias = true;
            }
        }
        if (alias) v = snapshot(v);
        for (int i = 0; i < comps(dst); i++) {
            if (!v.s[i].k && v.s[i].r == dst.s[i].r) continue;
            emit(divergent ? OP_MSEL : OP_MOV, dst.s[i].r, reg(v.s[i]));
        }
    }

    Val construct(Type t, std::vector<Val>& args) {
        if (t.base == T_SAMPLER || t.base == T_VOID) fail("cannot construct this type");
        if (args.empty()) fail("constructor needs arguments");
        std::vector<S> in;
        std::vector<Base> kinds;
        for (const Val& a : args) {
            if (a.t.base == T_SAMPLER) fail("cannot construct from a sampler");
            for (int i = 0; i < comps(a); i++) {
                in.push_back(a.s[i]);
                kinds.push_back(a.t.base);
            }
        }
        int n = t.comps();
        Val r;
        r.t = t;
        if (t.cols > 1 && args.size() == 1 && args[0].t.scalar()) {
            for (int c = 0; c < t.cols; c++) {
                for (int row = 0; row < t.rows; row++) r.s[c * t.rows + row] = row == c ? conv(in[0], kinds[0], T_FLOAT) : number(0);
            }
            return r;
        }
        if (t.cols > 1 && args.size() == 1 && args[0].t.cols > 1) {
            const Val& a = args[0];
            for (int c = 0; c < t.cols; c++) {
                for (int row = 0; row < t.rows; row++) {
                    bool inside = c < a.t.cols && row < a.t.rows;
                    r.s[c * t.rows + row] = inside ? a.s[c * a.t.rows + row] : number(row == c ? 1.0f : 0.0f);
                }
            }
            return r;
        }
        if (in.size() == 1) {
            for (int i = 0; i < n; i++) r.s[i] = conv(in[0], kinds[0], t.base);
            return r;
        }
        if ((int)in.size() < n) fail("constructor has too few components");
        for (int i = 0; i < n; i++) r.s[i] = conv(in[i], kinds[i], t.base);
        return r;
    }

    Val swizzle(const Val& v, const std::string& f) {
        if (v.t.cols > 1 || v.t.base == T_SAMPLER || v.t.array) fail("cannot swizzle this value");
        if (f.empty() || f.size() > 4) fail("bad swizzle '" + f + "'");
        static const char* const sets[] = {"xyzw", "rgba", "stpq"};
        const char* set = nullptr;
        for (const char* s : sets) {
            if (std::strchr(s, f[0])) set = s;
        }
        if (!set) fail("unknown field '" + f + "'");
        Val r;
        r.t = make_type(v.t.base, (int)f.size(), 1);
        r.lv = v.lv;
        bool seen[4] = {};
        for (size_t i = 0; i < f.size(); i++) {
            const char* at = std::strchr(set, f[i]);
            if (!at) fail("mixed swizzle '" + f + "'");
            int k = (int)(at - set);
            if (k >= v.t.rows) fail("swizzle '" + f + "' is out of range");
            if (seen[k]) r.lv = false;
            seen[k] = true;
            r.s[i] = v.s[k];
        }
        return r;
    }

    int const_index(const Val& i) const {
        if (!i.t.scalar() || !i.s[0].k) fail("index must be a constant");
        return (int)i.s[0].c;
    }

    Val index_val(const Val& v, int i) {
        if (v.t.cols > 1) {
            if (i < 0 || i >= v.t.cols) fail("matrix index out of range");
            Val r;
            r.t = make_type(v.t.base, v.t.rows, 1);
            r.lv = v.lv;
            for (int k = 0; k < v.t.rows; k++) r.s[k] = v.s[i * v.t.rows + k];
            return r;
        }
        if (v.t.rows > 1) {
            if (i < 0 || i >= v.t.rows) fail("vector index out of range");
            Val r;
            r.t = make_type(v.t.base, 1, 1);
            r.lv = v.lv;
            r.s[0] = v.s[i];
            return r;
        }
        fail("cannot index this value");
    }

    Val texture_val(const Val& sampler, const Val& uv) {
        if (sampler.t.base != T_SAMPLER) fail("texture2D needs a sampler");
        if (uv.t.rows != 2 || uv.t.cols != 1) fail("texture2D needs a vec2");
        Val r;
        r.t = make_type(T_FLOAT, 4, 1);
        uint16_t first = alloc_tmp(4);
        for (int i = 0; i < 4; i++) {
            r.s[i].k = false;
            r.s[i].r = (uint16_t)(first + i);
        }
        emit(OP_TEX, first, reg(uv.s[0]), reg(uv.s[1]), 0, (uint8_t)sampler.s[0].c);
        return r;
    }

    Val builtin(const std::string& n, std::vector<Val>& a, bool& found) {
        found = true;
        auto need = [&](size_t count) {
            if (a.size() != count) fail(n + " takes " + std::to_string(count) + " arguments");
        };
        struct Unary {
            const char* name;
            Code code;
            bool keep;
        };
        static const Unary unary[] = {
            {"abs", OP_ABS, true},   {"sign", OP_SIGN, true},  {"floor", OP_FLOOR, false}, {"ceil", OP_CEIL, false}, {"fract", OP_FRACT, false},
            {"sqrt", OP_SQRT, false}, {"inversesqrt", OP_RSQ, false}, {"exp", OP_EXP, false}, {"exp2", OP_EXP2, false}, {"log", OP_LOG, false},
            {"log2", OP_LOG2, false}, {"sin", OP_SIN, false},   {"cos", OP_COS, false},   {"tan", OP_TAN, false},   {"asin", OP_ASIN, false},
            {"acos", OP_ACOS, false},
        };
        for (const Unary& u : unary) {
            if (n == u.name) {
                need(1);
                return map1(u.code, a[0], u.keep);
            }
        }
        if (n == "atan") {
            if (a.size() == 1) return map1(OP_ATAN, a[0]);
            need(2);
            return map2(OP_ATAN2, a[0], a[1]);
        }
        if (n == "radians" || n == "degrees") {
            need(1);
            float k = n == "radians" ? 3.14159265358979f / 180.0f : 180.0f / 3.14159265358979f;
            return arith('*', a[0], scalar(T_FLOAT, number(k)));
        }
        if (n == "min" || n == "max") {
            need(2);
            return map2(n == "min" ? OP_MIN : OP_MAX, a[0], a[1], true);
        }
        if (n == "mod") {
            need(2);
            return map2(OP_MOD, a[0], a[1]);
        }
        if (n == "pow") {
            need(2);
            return map2(OP_POW, a[0], a[1]);
        }
        if (n == "step") {
            need(2);
            Val r = map2(OP_STEP, a[0], a[1]);
            return r;
        }
        if (n == "clamp") {
            need(3);
            Val r = map3(OP_CLAMP, a[0], a[1], a[2]);
            if (a[0].t.base == T_INT) r.t.base = T_INT;
            return r;
        }
        if (n == "mix") {
            need(3);
            Type shape = a[0].t.scalar() ? a[1].t : a[0].t;
            if (a[0].t.scalar() && !a[1].t.scalar()) fail("mix arguments differ in size");
            Val x = a[0].t.scalar() && !shape.scalar() ? broadcast(a[0], shape) : a[0];
            Val y = a[1].t.scalar() && !shape.scalar() ? broadcast(a[1], shape) : a[1];
            return map3(OP_MIX, x, y, a[2]);
        }
        if (n == "smoothstep") {
            need(3);
            Type shape = a[2].t;
            Val e0 = a[0].t.scalar() && !shape.scalar() ? broadcast(a[0], shape) : a[0];
            Val e1 = a[1].t.scalar() && !shape.scalar() ? broadcast(a[1], shape) : a[1];
            return map3(OP_SSTEP, e0, e1, a[2]);
        }
        if (n == "dot") {
            need(2);
            return dot_val(a[0], a[1]);
        }
        if (n == "length") {
            need(1);
            return scalar(T_FLOAT, op1(OP_SQRT, dot_val(a[0], a[0]).s[0]));
        }
        if (n == "distance") {
            need(2);
            Val d = arith('-', a[0], a[1]);
            return scalar(T_FLOAT, op1(OP_SQRT, dot_val(d, d).s[0]));
        }
        if (n == "normalize") {
            need(1);
            S k = op1(OP_RSQ, dot_val(a[0], a[0]).s[0]);
            return arith('*', a[0], scalar(T_FLOAT, k));
        }
        if (n == "cross") {
            need(2);
            if (a[0].t.rows != 3 || a[1].t.rows != 3) fail("cross needs vec3");
            Val r;
            r.t = make_type(T_FLOAT, 3, 1);
            for (int i = 0; i < 3; i++) {
                int j = (i + 1) % 3, k = (i + 2) % 3;
                r.s[i] = op2(OP_SUB, op2(OP_MUL, a[0].s[j], a[1].s[k]), op2(OP_MUL, a[0].s[k], a[1].s[j]));
            }
            return r;
        }
        if (n == "reflect") {
            need(2);
            Val d = dot_val(a[1], a[0]);
            Val twice = arith('*', d, scalar(T_FLOAT, number(2)));
            return arith('-', a[0], arith('*', a[1], twice));
        }
        if (n == "texture2D") {
            if (a.size() < 2) fail("texture2D takes a sampler and coordinates");
            return texture_val(a[0], a[1]);
        }
        found = false;
        return Val();
    }

    void skip_block(size_t& at) const {
        int d = 0;
        for (;;) {
            if (toks[at].kind == Tok::END) throw Fail{"unbalanced braces"};
            if (toks[at].kind == Tok::PUNCT && toks[at].text == "{") d++;
            if (toks[at].kind == Tok::PUNCT && toks[at].text == "}" && --d == 0) return;
            at++;
        }
    }

    bool writes_name(const Fn& f, const std::string& name) const {
        for (size_t i = f.open; i < f.close; i++) {
            const Tok& t = toks[i];
            if (t.kind != Tok::ID || t.text != name) continue;
            if (i > f.open && toks[i - 1].kind == Tok::PUNCT && (toks[i - 1].text == "++" || toks[i - 1].text == "--")) return true;
            size_t j = i + 1;
            while (j < f.close) {
                if (toks[j].kind == Tok::PUNCT && toks[j].text == ".") {
                    j += 2;
                } else if (toks[j].kind == Tok::PUNCT && toks[j].text == "[") {
                    int d = 0;
                    while (j < f.close) {
                        if (toks[j].text == "[") d++;
                        if (toks[j].text == "]" && --d == 0) break;
                        j++;
                    }
                    j++;
                } else {
                    break;
                }
            }
            if (j < f.close && toks[j].kind == Tok::PUNCT) {
                const std::string& p = toks[j].text;
                if (p == "=" || p == "+=" || p == "-=" || p == "*=" || p == "/=" || p == "++" || p == "--") return true;
            }
        }
        return false;
    }

    bool nested_return(const Fn& f) const {
        int returns = 0;
        int d = 0;
        size_t last = 0;
        bool deep = false;
        for (size_t i = f.open + 1; i < f.close; i++) {
            const Tok& t = toks[i];
            if (t.kind == Tok::PUNCT && t.text == "{") d++;
            if (t.kind == Tok::PUNCT && t.text == "}") d--;
            if (t.kind == Tok::ID && t.text == "return") {
                returns++;
                last = i;
                if (d != 0) deep = true;
            }
        }
        if (returns == 0) return false;
        if (returns > 1 || deep) return true;
        size_t i = last;
        while (i < f.close && !(toks[i].kind == Tok::PUNCT && toks[i].text == ";")) i++;
        return i + 1 != f.close;
    }

    Val call_user(Fn& f, std::vector<Val>& args) {
        if (depth >= 12) fail("function " + f.name + " is called too deeply");
        if (args.size() != f.params.size()) fail(f.name + " takes " + std::to_string(f.params.size()) + " arguments");
        std::vector<Sym> saved;
        saved.swap(locals);
        size_t saved_pos = pos;
        std::vector<size_t> saved_scopes;
        saved_scopes.swap(scopes);
        for (size_t i = 0; i < args.size(); i++) {
            const Param& p = f.params[i];
            if (p.out) fail("out parameters are not supported");
            Val v = convert(args[i], p.t);
            Sym s;
            s.name = p.name;
            s.t = p.t;
            if (p.t.base != T_SAMPLER && writes_name(f, p.name)) {
                s.lv = true;
                uint16_t base = alloc_var(p.t.comps());
                for (int k = 0; k < p.t.comps(); k++) {
                    S x;
                    x.k = false;
                    x.r = (uint16_t)(base + k);
                    s.s.push_back(x);
                    emit(OP_MOV, x.r, reg(v.s[k]));
                }
            } else {
                for (int k = 0; k < p.t.comps(); k++) s.s.push_back(v.s[k]);
            }
            locals.push_back(s);
        }
        Frame fr;
        fr.type = f.ret;
        fr.nested = nested_return(f);
        if (f.ret.base != T_VOID) {
            fr.ret = fresh(f.ret);
            fr.ret.lv = true;
        }
        frames.push_back(fr);
        depth++;
        if (fr.nested) {
            emit(OP_FUNC, 0);
            divergent++;
        }
        pos = f.open + 1;
        scopes.push_back(locals.size());
        while (!is("}")) statement();
        scopes.pop_back();
        if (fr.nested) {
            divergent--;
            emit(OP_ENDFUNC, 0);
        }
        depth--;
        Val result = frames.back().ret;
        frames.pop_back();
        locals.swap(saved);
        scopes.swap(saved_scopes);
        pos = saved_pos;
        result.lv = false;
        return result;
    }

    std::vector<Val> arguments() {
        std::vector<Val> a;
        expect("(");
        if (!is(")")) {
            do {
                a.push_back(assignment());
            } while (accept(","));
        }
        expect(")");
        return a;
    }

    Val primary() {
        const Tok& t = peek();
        if (t.kind == Tok::NUM) {
            pos++;
            return scalar(t.is_int ? T_INT : T_FLOAT, number((float)t.num));
        }
        if (is("(")) {
            pos++;
            Val v = expression();
            expect(")");
            return v;
        }
        if (t.kind != Tok::ID) fail("unexpected '" + t.text + "'");
        std::string name = t.text;
        pos++;
        if (name == "true" || name == "false") return scalar(T_BOOL, number(name == "true" ? 1.0f : 0.0f));
        Type ty;
        if (type_named(name, ty) && is("(")) {
            std::vector<Val> a = arguments();
            return construct(ty, a);
        }
        if (is("(")) {
            std::vector<Val> a = arguments();
            bool found;
            Val r = builtin(name, a, found);
            if (found) return r;
            Fn* f = fn_named(name);
            if (!f) fail("unknown function '" + name + "'");
            return call_user(*f, a);
        }
        Sym* sym = sym_named(name);
        if (!sym) fail("undeclared name '" + name + "'");
        if (sym->t.array) {
            expect("[");
            Val i = ternary();
            expect("]");
            int at = const_index(i);
            if (at < 0 || at >= sym->t.array) fail("array index out of range");
            Val r;
            r.t = sym->t;
            r.t.array = 0;
            r.lv = sym->lv;
            for (int k = 0; k < r.t.comps(); k++) r.s[k] = sym->s[at * r.t.comps() + k];
            return r;
        }
        return sym_val(*sym);
    }

    Val postfix() {
        Val v = primary();
        for (;;) {
            if (accept(".")) {
                v = swizzle(v, ident());
            } else if (is("[")) {
                pos++;
                Val i = expression();
                expect("]");
                v = index_val(v, const_index(i));
            } else if (is("++") || is("--")) {
                bool up = is("++");
                pos++;
                Val old = snapshot(v);
                step_value(v, up);
                v = old;
            } else {
                return v;
            }
        }
    }

    void step_value(const Val& v, bool up) {
        need_numeric(v);
        Val one = scalar(v.t.base == T_INT ? T_INT : T_FLOAT, number(1));
        store(v, arith(up ? '+' : '-', v, one));
    }

    Val unary() {
        if (accept("-")) return negate(unary());
        if (accept("+")) return unary();
        if (accept("!")) {
            Val v = unary();
            if (!v.t.scalar()) fail("! needs a single value");
            return scalar(T_BOOL, op1(OP_NOT, conv(v.s[0], v.t.base, T_BOOL)));
        }
        if (is("++") || is("--")) {
            bool up = is("++");
            pos++;
            Val v = unary();
            step_value(v, up);
            return v;
        }
        return postfix();
    }

    const char* match(int level) {
        static const char* const table[][5] = {
            {"||", nullptr}, {"^^", nullptr}, {"&&", nullptr}, {"==", "!=", nullptr}, {"<", ">", "<=", ">=", nullptr}, {"+", "-", nullptr}, {"*", "/", "%", nullptr},
        };
        for (int i = 0; table[level][i]; i++) {
            if (is(table[level][i])) return table[level][i];
        }
        return nullptr;
    }

    Val binary(int level) {
        if (level > 6) return unary();
        Val a = binary(level + 1);
        while (const char* op = match(level)) {
            pos++;
            Val b = binary(level + 1);
            a = binary_op(op, a, b);
        }
        return a;
    }

    Val ternary() {
        Val c = binary(0);
        if (!accept("?")) return c;
        Val a = assignment();
        expect(":");
        Val b = assignment();
        return select(c, a, b);
    }

    Val assignment() {
        Val lhs = ternary();
        static const char* const ops[] = {"=", "+=", "-=", "*=", "/="};
        for (const char* op : ops) {
            if (!is(op)) continue;
            pos++;
            Val rhs = assignment();
            if (op[0] != '=') rhs = arith(op[0], lhs, rhs);
            store(lhs, rhs);
            return lhs;
        }
        return lhs;
    }

    Val expression() {
        Val v = assignment();
        while (accept(",")) v = assignment();
        return v;
    }

    Val bool_value(const Val& v) {
        if (!v.t.scalar() || v.t.base == T_SAMPLER) fail("condition must be a single value");
        return scalar(T_BOOL, conv(v.s[0], v.t.base, T_BOOL));
    }

    bool type_ahead(Type& t) {
        size_t k = 0;
        while (peek(k).kind == Tok::ID && qualifier(peek(k).text)) k++;
        if (peek(k).kind != Tok::ID || !type_named(peek(k).text, t)) return false;
        return peek(k + 1).kind == Tok::ID;
    }

    bool read_type(Type& t, bool& is_const) {
        is_const = false;
        while (peek().kind == Tok::ID && qualifier(peek().text)) {
            if (peek().text == "const") is_const = true;
            pos++;
        }
        if (peek().kind != Tok::ID || !type_named(peek().text, t)) return false;
        pos++;
        return true;
    }

    void declare_local(Type t, bool is_const) {
        do {
            std::string name = ident();
            Type vt = t;
            if (accept("[")) {
                Val n = ternary();
                expect("]");
                vt.array = (uint16_t)const_index(n);
            }
            Sym s;
            s.name = name;
            s.t = vt;
            if (accept("=")) {
                Val init = convert(assignment(), vt);
                if (is_const && std::all_of(init.s, init.s + vt.comps(), [](const S& x) { return x.k; })) {
                    for (int i = 0; i < vt.comps(); i++) s.s.push_back(init.s[i]);
                    locals.push_back(s);
                    continue;
                }
                uint16_t base = alloc_var(vt.comps());
                for (int i = 0; i < vt.comps(); i++) {
                    S x;
                    x.k = false;
                    x.r = (uint16_t)(base + i);
                    s.s.push_back(x);
                    emit(OP_MOV, x.r, reg(init.s[i]));
                }
                s.lv = true;
                locals.push_back(s);
                continue;
            }
            uint16_t base = alloc_var(vt.size());
            for (int i = 0; i < vt.size(); i++) {
                S x;
                x.k = false;
                x.r = (uint16_t)(base + i);
                s.s.push_back(x);
                emit(OP_MOV, x.r, konst(0));
            }
            s.lv = true;
            locals.push_back(s);
        } while (accept(","));
        expect(";");
    }

    void scope_open() { scopes.push_back(locals.size()); }
    void scope_close() {
        locals.resize(scopes.back());
        scopes.pop_back();
    }

    void block() {
        expect("{");
        scope_open();
        while (!is("}")) {
            if (peek().kind == Tok::END) fail("missing '}'");
            statement();
        }
        pos++;
        scope_close();
    }

    void body() {
        scope_open();
        if (is("{")) {
            block();
        } else {
            statement();
        }
        scope_close();
    }

    void statement_if() {
        expect("(");
        Val c = bool_value(expression());
        expect(")");
        size_t at = st.ops.size();
        emit(OP_IF, 0, reg(c.s[0]));
        divergent++;
        body();
        if (word("else")) {
            pos++;
            size_t els = st.ops.size();
            emit(OP_ELSE, 0);
            st.ops[at].t = (int)els;
            body();
            st.ops[els].t = (int)st.ops.size();
        } else {
            st.ops[at].t = (int)st.ops.size();
        }
        divergent--;
        emit(OP_ENDIF, 0);
    }

    void loop(bool is_for) {
        expect("(");
        scope_open();
        if (is_for) {
            if (!accept(";")) {
                Type t;
                bool c;
                size_t save = pos;
                if (type_ahead(t) && read_type(t, c)) {
                    declare_local(t, c);
                } else {
                    pos = save;
                    expression();
                    expect(";");
                }
            }
        }
        emit(OP_LOOP, 0);
        divergent++;
        size_t top = st.ops.size();
        S cond = number(1);
        if (is_for) {
            if (!is(";")) cond = bool_value(expression()).s[0];
            expect(";");
        } else {
            cond = bool_value(expression()).s[0];
        }
        size_t test = st.ops.size();
        emit(OP_TEST, 0, reg(cond));
        size_t step_begin = pos;
        if (is_for) {
            int d = 0;
            while (!(d == 0 && is(")"))) {
                if (peek().kind == Tok::END) fail("missing ')'");
                if (is("(")) d++;
                if (is(")")) d--;
                pos++;
            }
        }
        size_t step_end = pos;
        expect(")");
        body();
        emit(OP_RESUME, 0);
        if (is_for && step_end > step_begin) {
            size_t after = pos;
            pos = step_begin;
            int mark = ntmp;
            expression();
            ntmp = mark;
            pos = after;
        }
        emit(OP_JMP, 0, 0, 0, 0, 0, (int)top);
        st.ops[test].t = (int)st.ops.size();
        emit(OP_ENDLOOP, 0);
        divergent--;
        scope_close();
    }

    void statement() {
        int mark = ntmp;
        statement_inner();
        ntmp = mark;
    }

    void statement_inner() {
        if (is("{")) {
            block();
            return;
        }
        if (accept(";")) return;
        if (word("if")) {
            pos++;
            statement_if();
            return;
        }
        if (word("for")) {
            pos++;
            loop(true);
            return;
        }
        if (word("while")) {
            pos++;
            loop(false);
            return;
        }
        if (word("do")) fail("do-while loops are not supported");
        if (word("break")) {
            pos++;
            expect(";");
            emit(OP_BREAK, 0);
            return;
        }
        if (word("continue")) {
            pos++;
            expect(";");
            emit(OP_CONT, 0);
            return;
        }
        if (word("discard")) {
            pos++;
            expect(";");
            emit(OP_DISCARD, 0);
            st.discards = true;
            return;
        }
        if (word("return")) {
            pos++;
            if (frames.empty()) fail("return outside a function");
            Frame& fr = frames.back();
            if (!is(";")) {
                Val v = convert(expression(), fr.type);
                if (fr.type.base == T_VOID) fail("void function returns a value");
                Val dst = frames.back().ret;
                for (int i = 0; i < fr.type.comps(); i++) emit(divergent ? OP_MSEL : OP_MOV, dst.s[i].r, reg(v.s[i]));
            }
            expect(";");
            if (frames.back().nested) emit(OP_RET, 0);
            return;
        }
        if (word("precision")) {
            while (!accept(";")) pos++;
            return;
        }
        Type t;
        if (type_ahead(t)) {
            bool c;
            read_type(t, c);
            declare_local(t, c);
            return;
        }
        expression();
        expect(";");
    }

    int define_uniform(const std::string& name, Type t) {
        int idx = prog.find(name);
        if (idx >= 0) {
            if (prog.uniforms[idx].type != t) fail("uniform '" + name + "' is declared twice with different types");
            return idx;
        }
        Uniform u;
        u.name = name;
        u.type = t;
        u.value.assign((size_t)std::max(t.size(), 1), 0.0f);
        if (t.base == T_SAMPLER) {
            u.sampler = prog.sampler(name);
            if (u.sampler < 0) {
                prog.samplers.push_back(name);
                u.sampler = (int)prog.samplers.size() - 1;
            }
        }
        prog.uniforms.push_back(std::move(u));
        return (int)prog.uniforms.size() - 1;
    }

    Sym make_global(const std::string& name, Type t, bool lv) {
        Sym s;
        s.name = name;
        s.t = t;
        s.lv = lv;
        uint16_t base = alloc_var(t.size());
        for (int i = 0; i < t.size(); i++) {
            S x;
            x.k = false;
            x.r = (uint16_t)(base + i);
            s.s.push_back(x);
        }
        return s;
    }

    void add_port(std::vector<Port>& list, const std::string& name, const Sym& s) {
        Port p;
        p.name = name;
        p.reg = s.s[0].r;
        p.comps = (uint8_t)s.t.comps();
        list.push_back(p);
    }

    void declare_global(Type t, bool is_const, const std::string& storage) {
        do {
            std::string name = ident();
            Type vt = t;
            if (accept("[")) {
                Val n = ternary();
                expect("]");
                vt.array = (uint16_t)const_index(n);
            }
            Sym* existing = nullptr;
            for (Sym& g : globals) {
                if (g.name == name) existing = &g;
            }
            if (storage == "uniform") {
                if (existing && existing->t == vt) continue;
                int idx = define_uniform(name, vt);
                Sym s;
                s.name = name;
                s.t = vt;
                if (vt.base == T_SAMPLER) {
                    S x;
                    x.c = (float)prog.uniforms[idx].sampler;
                    s.s.push_back(x);
                } else {
                    s = make_global(name, vt, false);
                    Bind b;
                    b.uniform = idx;
                    b.reg = s.s[0].r;
                    b.count = (uint16_t)vt.size();
                    st.binds.push_back(b);
                }
                globals.push_back(s);
                continue;
            }
            if (storage == "varying") {
                if (existing) continue;
                Sym s = make_global(name, vt, vertex);
                add_port(vertex ? st.outputs : st.inputs, name, s);
                globals.push_back(s);
                continue;
            }
            if (storage == "attribute") {
                if (existing) continue;
                if (!vertex) fail("attributes belong in the vertex shader");
                Sym s = make_global(name, vt, false);
                add_port(st.inputs, name, s);
                globals.push_back(s);
                continue;
            }
            Sym s;
            s.name = name;
            s.t = vt;
            if (accept("=")) {
                Val init = convert(assignment(), vt);
                if (is_const && std::all_of(init.s, init.s + vt.comps(), [](const S& x) { return x.k; })) {
                    for (int i = 0; i < vt.comps(); i++) s.s.push_back(init.s[i]);
                    globals.push_back(s);
                    continue;
                }
                s = make_global(name, vt, true);
                for (int i = 0; i < vt.comps(); i++) emit(OP_MOV, s.s[i].r, reg(init.s[i]));
                globals.push_back(s);
                continue;
            }
            s = make_global(name, vt, true);
            globals.push_back(s);
        } while (accept(","));
        expect(";");
    }

    void declare_function(Type ret, const std::string& name) {
        Fn f;
        f.name = name;
        f.ret = ret;
        expect("(");
        if (word("void") && is(")", 1)) pos++;
        if (!is(")")) {
            do {
                Param p;
                while (peek().kind == Tok::ID && qualifier(peek().text)) {
                    if (peek().text == "out" || peek().text == "inout") p.out = true;
                    pos++;
                }
                if (peek().kind != Tok::ID || !type_named(peek().text, p.t)) fail("expected a parameter type");
                pos++;
                if (peek().kind == Tok::ID) p.name = ident();
                f.params.push_back(p);
            } while (accept(","));
        }
        expect(")");
        if (accept(";")) {
            return;
        }
        if (!is("{")) fail("expected a function body");
        f.open = pos;
        size_t at = pos;
        skip_block(at);
        f.close = at;
        f.body = true;
        pos = at + 1;
        fns.push_back(std::move(f));
    }

    void top_level() {
        while (peek().kind != Tok::END) {
            if (word("precision")) {
                while (!accept(";")) {
                    if (peek().kind == Tok::END) fail("missing ';'");
                    pos++;
                }
                continue;
            }
            std::string storage;
            bool is_const = false;
            while (peek().kind == Tok::ID && qualifier(peek().text)) {
                const std::string& q = peek().text;
                if (q == "const") is_const = true;
                if (q == "uniform" || q == "varying" || q == "attribute") storage = q;
                pos++;
            }
            Type t;
            if (peek().kind != Tok::ID || !type_named(peek().text, t)) fail("unexpected '" + peek().text + "' at top level");
            pos++;
            if (peek(1).kind == Tok::PUNCT && peek(1).text == "(" && peek().kind == Tok::ID) {
                std::string name = ident();
                declare_function(t, name);
                continue;
            }
            declare_global(t, is_const, storage);
        }
    }

    void predeclare() {
        if (vertex) {
            Sym p = make_global("gl_Position", make_type(T_FLOAT, 4, 1), true);
            add_port(st.outputs, "gl_Position", p);
            globals.push_back(p);
        } else {
            Sym c = make_global("gl_FragCoord", make_type(T_FLOAT, 4, 1), false);
            add_port(st.inputs, "gl_FragCoord", c);
            globals.push_back(c);
            Sym o = make_global("gl_FragColor", make_type(T_FLOAT, 4, 1), true);
            add_port(st.outputs, "gl_FragColor", o);
            globals.push_back(o);
            for (int i = 0; i < 4; i++) emit(OP_MOV, o.s[i].r, konst(0));
        }
    }

    void relocate() {
        int kbase = nvar;
        int tbase = nvar + (int)kvals.size();
        auto fix = [&](uint16_t r) -> uint16_t {
            switch (r & TAG_MASK) {
                case TAG_VAR: return r;
                case TAG_CONST: return (uint16_t)(kbase + (r & ~TAG_MASK));
                default: return (uint16_t)(tbase + (r & ~TAG_MASK));
            }
        };
        for (Op& o : st.ops) {
            switch (o.code) {
                case OP_MOV: case OP_MSEL: case OP_NEG: case OP_ABS: case OP_SIGN: case OP_FLOOR: case OP_CEIL: case OP_FRACT: case OP_TRUNC:
                case OP_SQRT: case OP_RSQ: case OP_EXP: case OP_EXP2: case OP_LOG: case OP_LOG2: case OP_SIN: case OP_COS: case OP_TAN:
                case OP_ASIN: case OP_ACOS: case OP_ATAN: case OP_NOT:
                    o.d = fix(o.d);
                    o.a = fix(o.a);
                    break;
                case OP_IF: case OP_TEST:
                    o.a = fix(o.a);
                    break;
                case OP_CLAMP: case OP_MIX: case OP_SSTEP: case OP_SEL:
                    o.d = fix(o.d);
                    o.a = fix(o.a);
                    o.b = fix(o.b);
                    o.c = fix(o.c);
                    break;
                case OP_ELSE: case OP_ENDIF: case OP_LOOP: case OP_RESUME: case OP_JMP: case OP_ENDLOOP: case OP_BREAK: case OP_CONT:
                case OP_FUNC: case OP_ENDFUNC: case OP_RET: case OP_DISCARD:
                    break;
                default:
                    o.d = fix(o.d);
                    o.a = fix(o.a);
                    o.b = fix(o.b);
                    break;
            }
        }
        for (size_t i = 0; i < kvals.size(); i++) st.consts.push_back({(uint16_t)(kbase + (int)i), kvals[i]});
        st.regs = tbase + tmax;
    }

    void run(const std::string& source) {
        std::string error;
        std::string text = vertex ? source : std::string(FRAGMENT_PRELUDE) + source;
        if (!tokenize(text, toks, error)) throw Fail{error};
        predeclare();
        top_level();
        Fn* m = fn_named("main");
        if (!m) fail("no main function");
        std::vector<Val> none;
        call_user(*m, none);
        relocate();
    }
};

}

namespace {

struct Access {
    uint16_t reads[4];
    int nreads = 0;
    uint16_t write = 0;
    int nwrites = 0;
};

Access access_of(const Op& o) {
    Access a;
    switch (o.code) {
        case OP_MOV: case OP_NEG: case OP_ABS: case OP_SIGN: case OP_FLOOR: case OP_CEIL: case OP_FRACT: case OP_TRUNC: case OP_SQRT: case OP_RSQ:
        case OP_EXP: case OP_EXP2: case OP_LOG: case OP_LOG2: case OP_SIN: case OP_COS: case OP_TAN: case OP_ASIN: case OP_ACOS: case OP_ATAN: case OP_NOT:
            a.reads[a.nreads++] = o.a;
            a.write = o.d;
            a.nwrites = 1;
            break;
        case OP_MSEL:
            a.reads[a.nreads++] = o.a;
            a.reads[a.nreads++] = o.d;
            a.write = o.d;
            a.nwrites = 1;
            break;
        case OP_IF: case OP_TEST:
            a.reads[a.nreads++] = o.a;
            break;
        case OP_CLAMP: case OP_MIX: case OP_SSTEP: case OP_SEL:
            a.reads[a.nreads++] = o.a;
            a.reads[a.nreads++] = o.b;
            a.reads[a.nreads++] = o.c;
            a.write = o.d;
            a.nwrites = 1;
            break;
        case OP_TEX:
            a.reads[a.nreads++] = o.a;
            a.reads[a.nreads++] = o.b;
            a.write = o.d;
            a.nwrites = 4;
            break;
        case OP_ELSE: case OP_ENDIF: case OP_LOOP: case OP_RESUME: case OP_JMP: case OP_ENDLOOP: case OP_BREAK: case OP_CONT: case OP_FUNC:
        case OP_ENDFUNC: case OP_RET: case OP_DISCARD:
            break;
        default:
            a.reads[a.nreads++] = o.a;
            a.reads[a.nreads++] = o.b;
            a.write = o.d;
            a.nwrites = 1;
            break;
    }
    return a;
}

constexpr int MEMO_MIN_COST = 55;
constexpr int COST_UNIT = 32;

void classify_inputs(Stage& s) {
    s.use.assign(s.inputs.size(), 0);
    s.memo = false;
    int direct = 0;
    bool frag = false;
    for (size_t i = 0; i < s.inputs.size(); i++) {
        const Port& port = s.inputs[i];
        int lo = port.reg, hi = port.reg + port.comps;
        bool read = false, only_texel = true, touched = false;
        for (const Op& o : s.ops) {
            Access a = access_of(o);
            for (int k = 0; k < a.nreads; k++) {
                if (a.reads[k] < lo || a.reads[k] >= hi) continue;
                read = true;
                bool sample = o.code == OP_TEX && o.aux == 0 && port.comps >= 2 && o.a == lo && o.b == lo + 1;
                if (!sample) only_texel = false;
            }
            if (a.nwrites && a.write < hi && a.write + a.nwrites > lo) touched = true;
        }
        if (port.name == "gl_FragCoord") {
            frag = read || touched;
            s.use[i] = read || touched ? 2 : 0;
            continue;
        }
        if (touched) only_texel = false;
        if (!read && !touched) s.use[i] = 0;
        else if (only_texel && direct < 2) {
            s.use[i] = 1;
            direct++;
        } else {
            s.use[i] = 2;
        }
    }
    int cost = (int)s.ops.size();
    bool loops = false;
    for (const Op& o : s.ops) {
        if (o.code == OP_TEX) cost += 8;
        loops = loops || o.code == OP_LOOP;
    }
    s.memo = direct > 0 && !frag && (loops || cost >= MEMO_MIN_COST);
    s.cost = s.memo ? 1 : std::max(1, cost / COST_UNIT);
}

}

int Program::find(const std::string& name) const {
    for (size_t i = 0; i < uniforms.size(); i++) {
        if (uniforms[i].name == name) return (int)i;
    }
    return -1;
}

int Program::sampler(const std::string& name) const {
    for (size_t i = 0; i < samplers.size(); i++) {
        if (samplers[i] == name) return (int)i;
    }
    return -1;
}

void Program::set(int uniform, const float* v, int n) {
    if (uniform < 0 || uniform >= (int)uniforms.size()) return;
    Uniform& u = uniforms[uniform];
    for (int i = 0; i < n && i < (int)u.value.size(); i++) u.value[i] = v[i];
}

bool compile(Program& p, const std::string& vertex, const std::string& fragment) {
    p = Program();
    p.samplers.push_back("gm_BaseTexture");
    try {
        Compiler vs(p, p.vs, true);
        vs.run(vertex);
    } catch (const Fail& f) {
        p.error = "vertex shader: " + f.text;
        return false;
    }
    try {
        Compiler fs(p, p.fs, false);
        fs.run(fragment);
    } catch (const Fail& f) {
        p.error = "fragment shader: " + f.text;
        return false;
    }
    classify_inputs(p.fs);
    return true;
}

}
}
