#include <algorithm>
#include <cmath>
#include <cstring>

#include "shader.h"

namespace gm {
namespace glsl {

namespace {

constexpr int NEST = 16;
constexpr int MAX_ITERATIONS = 4096;

struct IfFrame {
    uint8_t parent[LANES];
    uint8_t cond[LANES];
};

struct LoopFrame {
    uint8_t parent[LANES];
    uint8_t live[LANES];
    uint8_t cont[LANES];
    int iterations;
};

struct FnFrame {
    uint8_t parent[LANES];
    uint8_t done[LANES];
};

template <class F>
inline void un(float* d, const float* a, F f) {
    for (int i = 0; i < LANES; i++) d[i] = f(a[i]);
}

template <class F>
inline void bi(float* d, const float* a, const float* b, F f) {
    for (int i = 0; i < LANES; i++) d[i] = f(a[i], b[i]);
}

template <class F>
inline void tri(float* d, const float* a, const float* b, const float* c, F f) {
    for (int i = 0; i < LANES; i++) d[i] = f(a[i], b[i], c[i]);
}

inline float clamp01(float x) { return x < 0 ? 0 : x > 1 ? 1 : x; }

uint32_t nearest_word(const Sampler& s, float u, float v) {
    int w = s.w, h = s.h;
    if (s.repeat) {
        u -= std::floor(u);
        v -= std::floor(v);
    }
    int x = (int)std::floor(u * (float)w);
    int y = (int)std::floor(v * (float)h);
    x = x < 0 ? 0 : x >= w ? w - 1 : x;
    y = y < 0 ? 0 : y >= h ? h - 1 : y;
    return s.at(x, y);
}

void fetch_nearest(const Sampler& s, float u, float v, float* out) {
    uint32_t p = nearest_word(s, u, v);
    const float k = 1.0f / 255.0f;
    out[0] = (float)(p & 255) * k;
    out[1] = (float)((p >> 8) & 255) * k;
    out[2] = (float)((p >> 16) & 255) * k;
    out[3] = (float)(p >> 24) * k;
}

void fetch_linear(const Sampler& s, float u, float v, float* out) {
    int w = s.w, h = s.h;
    float fx = u * (float)w - 0.5f;
    float fy = v * (float)h - 0.5f;
    float x0f = std::floor(fx), y0f = std::floor(fy);
    float tx = fx - x0f, ty = fy - y0f;
    int x0 = (int)x0f, y0 = (int)y0f;
    int xs[2] = {x0, x0 + 1}, ys[2] = {y0, y0 + 1};
    for (int i = 0; i < 2; i++) {
        if (s.repeat) {
            xs[i] = ((xs[i] % w) + w) % w;
            ys[i] = ((ys[i] % h) + h) % h;
        } else {
            xs[i] = xs[i] < 0 ? 0 : xs[i] >= w ? w - 1 : xs[i];
            ys[i] = ys[i] < 0 ? 0 : ys[i] >= h ? h - 1 : ys[i];
        }
    }
    const float k = 1.0f / 255.0f;
    float acc[4] = {0, 0, 0, 0};
    for (int j = 0; j < 2; j++) {
        for (int i = 0; i < 2; i++) {
            float wgt = (i ? tx : 1 - tx) * (j ? ty : 1 - ty);
            uint32_t p = s.at(xs[i], ys[j]);
            acc[0] += wgt * (float)(p & 255) * k;
            acc[1] += wgt * (float)((p >> 8) & 255) * k;
            acc[2] += wgt * (float)((p >> 16) & 255) * k;
            acc[3] += wgt * (float)(p >> 24) * k;
        }
    }
    std::memcpy(out, acc, sizeof acc);
}

inline bool any(const uint8_t* m) {
    for (int i = 0; i < LANES; i++) {
        if (m[i]) return true;
    }
    return false;
}

}

float fold(int code, float a, float b, float c) {
    switch (code) {
        case OP_ADD: return a + b;
        case OP_SUB: return a - b;
        case OP_MUL: return a * b;
        case OP_DIV: return a / b;
        case OP_IDIV: return b == 0 ? 0.0f : std::trunc(a / b);
        case OP_NEG: return -a;
        case OP_MIN: return b < a ? b : a;
        case OP_MAX: return a < b ? b : a;
        case OP_MOD: return a - b * std::floor(a / b);
        case OP_POW: return std::pow(a, b);
        case OP_ATAN2: return std::atan2(a, b);
        case OP_STEP: return b < a ? 0.0f : 1.0f;
        case OP_CLAMP: return std::fmin(std::fmax(a, b), c);
        case OP_MIX: return a * (1.0f - c) + b * c;
        case OP_SSTEP: {
            float t = clamp01((c - a) / (b - a));
            return t * t * (3.0f - 2.0f * t);
        }
        case OP_SEL: return a != 0 ? b : c;
        case OP_ABS: return std::fabs(a);
        case OP_SIGN: return a > 0 ? 1.0f : a < 0 ? -1.0f : 0.0f;
        case OP_FLOOR: return std::floor(a);
        case OP_CEIL: return std::ceil(a);
        case OP_FRACT: return a - std::floor(a);
        case OP_TRUNC: return std::trunc(a);
        case OP_SQRT: return std::sqrt(a);
        case OP_RSQ: return 1.0f / std::sqrt(a);
        case OP_EXP: return std::exp(a);
        case OP_EXP2: return std::exp2(a);
        case OP_LOG: return std::log(a);
        case OP_LOG2: return std::log2(a);
        case OP_SIN: return std::sin(a);
        case OP_COS: return std::cos(a);
        case OP_TAN: return std::tan(a);
        case OP_ASIN: return std::asin(a);
        case OP_ACOS: return std::acos(a);
        case OP_ATAN: return std::atan(a);
        case OP_LT: return a < b ? 1.0f : 0.0f;
        case OP_LE: return a <= b ? 1.0f : 0.0f;
        case OP_EQ: return a == b ? 1.0f : 0.0f;
        case OP_NE: return a != b ? 1.0f : 0.0f;
        case OP_AND: return a != 0 && b != 0 ? 1.0f : 0.0f;
        case OP_OR: return a != 0 || b != 0 ? 1.0f : 0.0f;
        case OP_XOR: return (a != 0) != (b != 0) ? 1.0f : 0.0f;
        case OP_NOT: return a == 0 ? 1.0f : 0.0f;
    }
    return 0.0f;
}

void Machine::load(const Program& p, const Stage& s) {
    size_t need = (size_t)s.regs * LANES;
    if (regs.size() < need) regs.resize(need);
    std::fill(regs.begin(), regs.begin() + (std::ptrdiff_t)need, 0.0f);
    for (const auto& k : s.consts) std::fill(reg(k.first), reg(k.first) + LANES, k.second);
    for (const Bind& b : s.binds) {
        const Uniform& u = p.uniforms[b.uniform];
        for (int i = 0; i < b.count; i++) std::fill(reg(b.reg + i), reg(b.reg + i) + LANES, i < (int)u.value.size() ? u.value[i] : 0.0f);
    }
}

void Machine::run(const Stage& s, const Sampler* samplers, int nsamplers) {
    uint8_t cur[LANES];
    std::memcpy(cur, enable, LANES);
    std::memset(dead, 0, LANES);
    IfFrame ifs[NEST];
    LoopFrame loops[NEST];
    FnFrame fns[NEST];
    int ni = 0, nl = 0, nf = 0;

    auto restore = [&](const uint8_t* parent) {
        for (int i = 0; i < LANES; i++) {
            bool m = parent[i] && !dead[i];
            if (nf) m = m && !fns[nf - 1].done[i];
            if (nl) m = m && loops[nl - 1].live[i] && !loops[nl - 1].cont[i];
            cur[i] = m;
        }
    };

    const std::vector<Op>& ops = s.ops;
    size_t pc = 0;
    size_t count = ops.size();
    while (pc < count) {
        const Op& o = ops[pc++];
        float* d = reg(o.d);
        const float* a = reg(o.a);
        const float* b = reg(o.b);
        const float* c = reg(o.c);
        switch (o.code) {
            case OP_MOV: std::memcpy(d, a, sizeof(float) * LANES); break;
            case OP_MSEL:
                for (int i = 0; i < LANES; i++) d[i] = cur[i] ? a[i] : d[i];
                break;
            case OP_ADD: bi(d, a, b, [](float x, float y) { return x + y; }); break;
            case OP_SUB: bi(d, a, b, [](float x, float y) { return x - y; }); break;
            case OP_MUL: bi(d, a, b, [](float x, float y) { return x * y; }); break;
            case OP_DIV: bi(d, a, b, [](float x, float y) { return x / y; }); break;
            case OP_NEG: un(d, a, [](float x) { return -x; }); break;
            case OP_MIN: bi(d, a, b, [](float x, float y) { return y < x ? y : x; }); break;
            case OP_MAX: bi(d, a, b, [](float x, float y) { return x < y ? y : x; }); break;
            case OP_CLAMP: tri(d, a, b, c, [](float x, float lo, float hi) { return std::fmin(std::fmax(x, lo), hi); }); break;
            case OP_MIX: tri(d, a, b, c, [](float x, float y, float t) { return x * (1.0f - t) + y * t; }); break;
            case OP_SEL: tri(d, a, b, c, [](float k, float x, float y) { return k != 0 ? x : y; }); break;
            case OP_ABS: un(d, a, [](float x) { return std::fabs(x); }); break;
            case OP_FLOOR: un(d, a, [](float x) { return std::floor(x); }); break;
            case OP_FRACT: un(d, a, [](float x) { return x - std::floor(x); }); break;
            case OP_SQRT: un(d, a, [](float x) { return std::sqrt(x); }); break;
            case OP_LT: bi(d, a, b, [](float x, float y) { return x < y ? 1.0f : 0.0f; }); break;
            case OP_LE: bi(d, a, b, [](float x, float y) { return x <= y ? 1.0f : 0.0f; }); break;
            case OP_AND: bi(d, a, b, [](float x, float y) { return x != 0 && y != 0 ? 1.0f : 0.0f; }); break;
            case OP_OR: bi(d, a, b, [](float x, float y) { return x != 0 || y != 0 ? 1.0f : 0.0f; }); break;
            case OP_NOT: un(d, a, [](float x) { return x == 0 ? 1.0f : 0.0f; }); break;
            case OP_IDIV: bi(d, a, b, [](float x, float y) { return y == 0 ? 0.0f : std::trunc(x / y); }); break;
            case OP_MOD: bi(d, a, b, [](float x, float y) { return x - y * std::floor(x / y); }); break;
            case OP_POW: bi(d, a, b, [](float x, float y) { return std::pow(x, y); }); break;
            case OP_ATAN2: bi(d, a, b, [](float x, float y) { return std::atan2(x, y); }); break;
            case OP_STEP: bi(d, a, b, [](float x, float y) { return y < x ? 0.0f : 1.0f; }); break;
            case OP_EQ: bi(d, a, b, [](float x, float y) { return x == y ? 1.0f : 0.0f; }); break;
            case OP_NE: bi(d, a, b, [](float x, float y) { return x != y ? 1.0f : 0.0f; }); break;
            case OP_XOR: bi(d, a, b, [](float x, float y) { return (x != 0) != (y != 0) ? 1.0f : 0.0f; }); break;
            case OP_SSTEP:
                tri(d, a, b, c, [](float e0, float e1, float x) {
                    float t = clamp01((x - e0) / (e1 - e0));
                    return t * t * (3.0f - 2.0f * t);
                });
                break;
            case OP_SIGN: un(d, a, [](float x) { return x > 0 ? 1.0f : x < 0 ? -1.0f : 0.0f; }); break;
            case OP_CEIL: un(d, a, [](float x) { return std::ceil(x); }); break;
            case OP_TRUNC: un(d, a, [](float x) { return std::trunc(x); }); break;
            case OP_RSQ: un(d, a, [](float x) { return 1.0f / std::sqrt(x); }); break;
            case OP_EXP: un(d, a, [](float x) { return std::exp(x); }); break;
            case OP_EXP2: un(d, a, [](float x) { return std::exp2(x); }); break;
            case OP_LOG: un(d, a, [](float x) { return std::log(x); }); break;
            case OP_LOG2: un(d, a, [](float x) { return std::log2(x); }); break;
            case OP_SIN: un(d, a, [](float x) { return std::sin(x); }); break;
            case OP_COS: un(d, a, [](float x) { return std::cos(x); }); break;
            case OP_TAN: un(d, a, [](float x) { return std::tan(x); }); break;
            case OP_ASIN: un(d, a, [](float x) { return std::asin(x); }); break;
            case OP_ACOS: un(d, a, [](float x) { return std::acos(x); }); break;
            case OP_ATAN: un(d, a, [](float x) { return std::atan(x); }); break;
            case OP_TEX: {
                const Sampler* smp = o.aux < nsamplers ? &samplers[o.aux] : nullptr;
                float* g = d + LANES;
                float* bl = d + 2 * LANES;
                float* al = d + 3 * LANES;
                for (int i = 0; i < LANES; i++) {
                    if (!cur[i]) continue;
                    float rgba[4] = {1, 1, 1, 1};
                    if (smp && smp->valid()) {
                        if (smp->smooth) fetch_linear(*smp, a[i], b[i], rgba);
                        else fetch_nearest(*smp, a[i], b[i], rgba);
                    }
                    d[i] = rgba[0];
                    g[i] = rgba[1];
                    bl[i] = rgba[2];
                    al[i] = rgba[3];
                }
                break;
            }
            case OP_IF: {
                if (ni >= NEST) return;
                IfFrame& f = ifs[ni++];
                std::memcpy(f.parent, cur, LANES);
                for (int i = 0; i < LANES; i++) {
                    f.cond[i] = a[i] != 0;
                    cur[i] = cur[i] && f.cond[i];
                }
                if (!any(cur)) pc = (size_t)o.t;
                break;
            }
            case OP_ELSE: {
                IfFrame& f = ifs[ni - 1];
                uint8_t flip[LANES];
                for (int i = 0; i < LANES; i++) flip[i] = f.parent[i] && !f.cond[i];
                restore(flip);
                if (!any(cur)) pc = (size_t)o.t;
                break;
            }
            case OP_ENDIF: {
                restore(ifs[ni - 1].parent);
                ni--;
                break;
            }
            case OP_LOOP: {
                if (nl >= NEST) return;
                LoopFrame& f = loops[nl++];
                std::memcpy(f.parent, cur, LANES);
                std::memcpy(f.live, cur, LANES);
                std::memset(f.cont, 0, LANES);
                f.iterations = 0;
                break;
            }
            case OP_TEST: {
                LoopFrame& f = loops[nl - 1];
                bool over = ++f.iterations > MAX_ITERATIONS;
                for (int i = 0; i < LANES; i++) {
                    bool m = f.live[i] && a[i] != 0 && !dead[i] && !over;
                    if (nf) m = m && !fns[nf - 1].done[i];
                    f.live[i] = m;
                }
                if (!any(f.live)) {
                    pc = (size_t)o.t;
                } else {
                    std::memcpy(cur, f.live, LANES);
                }
                break;
            }
            case OP_RESUME: {
                LoopFrame& f = loops[nl - 1];
                std::memset(f.cont, 0, LANES);
                for (int i = 0; i < LANES; i++) {
                    bool m = f.live[i] && !dead[i];
                    if (nf) m = m && !fns[nf - 1].done[i];
                    cur[i] = m;
                }
                break;
            }
            case OP_JMP: pc = (size_t)o.t; break;
            case OP_ENDLOOP: {
                nl--;
                restore(loops[nl].parent);
                break;
            }
            case OP_BREAK: {
                LoopFrame& f = loops[nl - 1];
                for (int i = 0; i < LANES; i++) {
                    if (cur[i]) f.live[i] = 0;
                }
                std::memset(cur, 0, LANES);
                break;
            }
            case OP_CONT: {
                LoopFrame& f = loops[nl - 1];
                for (int i = 0; i < LANES; i++) {
                    if (cur[i]) f.cont[i] = 1;
                }
                std::memset(cur, 0, LANES);
                break;
            }
            case OP_FUNC: {
                if (nf >= NEST) return;
                FnFrame& f = fns[nf++];
                std::memcpy(f.parent, cur, LANES);
                std::memset(f.done, 0, LANES);
                break;
            }
            case OP_RET: {
                FnFrame& f = fns[nf - 1];
                for (int i = 0; i < LANES; i++) {
                    if (cur[i]) f.done[i] = 1;
                }
                std::memset(cur, 0, LANES);
                break;
            }
            case OP_ENDFUNC: {
                nf--;
                restore(fns[nf].parent);
                break;
            }
            case OP_DISCARD: {
                for (int i = 0; i < LANES; i++) {
                    if (cur[i]) dead[i] = 1;
                }
                std::memset(cur, 0, LANES);
                break;
            }
            default: break;
        }
    }
}

namespace {

struct Link {
    int fs_reg;
    int vs_reg;
    int comps;
    int offset;
    int use;
};

struct Edge {
    float x, y;
};

inline float edge(const Edge& a, const Edge& b, float px, float py) { return (b.x - a.x) * (py - a.y) - (b.y - a.y) * (px - a.x); }

const Port* find_port(const std::vector<Port>& list, const std::string& name) {
    for (const Port& p : list) {
        if (p.name == name) return &p;
    }
    return nullptr;
}

void put_input(Machine& m, const Stage& s, const char* name, int lane, const float* v, int n) {
    const Port* p = find_port(s.inputs, name);
    if (!p) return;
    for (int k = 0; k < p->comps && k < n; k++) m.reg(p->reg + k)[lane] = v[k];
}

void build_links(const Program& pr, std::vector<Link>& links, int& vary) {
    links.clear();
    vary = 0;
    for (size_t i = 0; i < pr.fs.inputs.size(); i++) {
        const Port& in = pr.fs.inputs[i];
        if (in.name == "gl_FragCoord") continue;
        const Port* out = find_port(pr.vs.outputs, in.name);
        if (!out) continue;
        int comps = std::min<int>(in.comps, out->comps);
        links.push_back({in.reg, out->reg, comps, vary, i < pr.fs.use.size() ? pr.fs.use[i] : 2});
        vary += comps;
    }
}

void vertex_stage(const Pass& p, std::vector<Link>& links, std::vector<float>& values, int& vary, int& stride) {
    Program& pr = *p.prog;
    build_links(pr, links, vary);
    stride = std::max(vary, 1);
    values.assign((size_t)p.n * stride, 0.0f);
    static Machine vm;
    vm.load(pr, pr.vs);
    for (int base = 0; base < p.n; base += LANES) {
        int cnt = std::min(LANES, p.n - base);
        std::memset(vm.enable, 0, LANES);
        std::memset(vm.enable, 1, (size_t)cnt);
        for (int i = 0; i < cnt; i++) {
            const Vert& v = p.v[base + i];
            float pos[3] = {v.rx, v.ry, 0.0f};
            float col[4] = {(float)(v.color & 255) / 255.0f, (float)((v.color >> 8) & 255) / 255.0f, (float)((v.color >> 16) & 255) / 255.0f,
                            (float)(v.color >> 24) / 255.0f};
            float uv[2] = {v.u / p.tw, v.v / p.th};
            float nrm[3] = {0, 0, 1};
            put_input(vm, pr.vs, "in_Position", i, pos, 3);
            put_input(vm, pr.vs, "in_Colour", i, col, 4);
            put_input(vm, pr.vs, "in_TextureCoord", i, uv, 2);
            put_input(vm, pr.vs, "in_Normal", i, nrm, 3);
        }
        vm.run(pr.vs, p.samplers, p.nsamplers);
        for (int i = 0; i < cnt; i++) {
            float* at = &values[(size_t)(base + i) * stride];
            for (const Link& l : links) {
                for (int k = 0; k < l.comps; k++) *at++ = vm.reg(l.vs_reg + k)[i];
            }
        }
    }
}

struct Memo {
    int words = 0;
    int count = 0;
    std::vector<uint32_t> keys;
    std::vector<int32_t> slot;

    void init(int w) {
        words = w;
        count = 0;
        keys.clear();
        slot.assign(4096, -1);
    }

    static uint32_t hash(const uint32_t* k, int n) {
        uint32_t h = 2166136261u;
        for (int i = 0; i < n; i++) {
            h ^= k[i];
            h *= 16777619u;
            h ^= h >> 15;
        }
        return h;
    }

    int find(const uint32_t* k, bool& added) {
        added = false;
        size_t mask = slot.size() - 1;
        size_t at = hash(k, words) & mask;
        while (slot[at] >= 0) {
            if (std::memcmp(&keys[(size_t)slot[at] * words], k, sizeof(uint32_t) * words) == 0) return slot[at];
            at = (at + 1) & mask;
        }
        slot[at] = count;
        keys.insert(keys.end(), k, k + words);
        added = true;
        if ((size_t)(count + 1) * 2 > slot.size()) grow();
        return count++;
    }

    void grow() {
        std::vector<int32_t> next(slot.size() * 2, -1);
        size_t mask = next.size() - 1;
        for (int i = 0; i <= count; i++) {
            size_t at = hash(&keys[(size_t)i * words], words) & mask;
            while (next[at] >= 0) at = (at + 1) & mask;
            next[at] = i;
        }
        slot.swap(next);
    }
};

int floor_to(int v, int step) {
    int r = v % step;
    if (r < 0) r += step;
    return v - r;
}

struct Setup {
    Edge a, b, c;
    float inv;
    int x0, x1, y0, y1;
    const float* va;
    const float* vb;
    const float* vc;
};

bool triangle(const Pass& p, int t, int stride, const std::vector<float>& values, int cx0, int cy0, int cx1, int cy1, Setup& s) {
    const Vert& a = p.v[t];
    const Vert& b = p.v[t + 1];
    const Vert& c = p.v[t + 2];
    s.a = {a.x, a.y};
    s.b = {b.x, b.y};
    s.c = {c.x, c.y};
    float area = edge(s.a, s.b, c.x, c.y);
    if (std::fabs(area) < 1e-6f) return false;
    s.inv = 1.0f / area;
    s.x0 = std::max((int)std::floor(std::min({a.x, b.x, c.x})), cx0);
    s.x1 = std::min((int)std::ceil(std::max({a.x, b.x, c.x})), cx1);
    s.y0 = std::max((int)std::floor(std::min({a.y, b.y, c.y})), cy0);
    s.y1 = std::min((int)std::ceil(std::max({a.y, b.y, c.y})), cy1);
    s.va = &values[(size_t)t * stride];
    s.vb = s.va + stride;
    s.vc = s.vb + stride;
    return s.x1 > s.x0 && s.y1 > s.y0;
}

struct Cells {
    int lo_x, hi_x, lo_y, hi_y;
};

Cells cells_of(const Setup& s, const Canvas& cv) {
    int k = cv.scale;
    return {(s.x0 - cv.x0) / k, (s.x1 - cv.x0 + k - 1) / k, (s.y0 - cv.y0) / k, (s.y1 - cv.y0 + k - 1) / k};
}

bool run_unique(const Pass& p, const std::vector<Link>& links, const std::vector<float>& reps, int count, int vary, std::vector<uint32_t>& out) {
    Program& pr = *p.prog;
    static Machine fm;
    fm.load(pr, pr.fs);
    const Port* color = find_port(pr.fs.outputs, "gl_FragColor");
    if (!color) return false;
    out.assign((size_t)count, 0);
    for (int g = 0; g < count; g += LANES) {
        int cnt = std::min(LANES, count - g);
        std::memset(fm.enable, 0, LANES);
        std::memset(fm.enable, 1, (size_t)cnt);
        for (const Link& l : links) {
            for (int k = 0; k < l.comps; k++) {
                float* r = fm.reg(l.fs_reg + k);
                for (int i = 0; i < cnt; i++) r[i] = reps[(size_t)(g + i) * vary + l.offset + k];
            }
        }
        fm.run(pr.fs, p.samplers, p.nsamplers);
        for (int i = 0; i < cnt; i++) {
            if (fm.dead[i]) continue;
            float r = clamp01(fm.reg(color->reg)[i]), gg = clamp01(fm.reg(color->reg + 1)[i]);
            float bl = clamp01(fm.reg(color->reg + 2)[i]), al = clamp01(fm.reg(color->reg + 3)[i]);
            uint32_t alpha = p.opaque ? 255u : (uint32_t)(al * 255.0f + 0.5f);
            out[(size_t)(g + i)] = (uint32_t)(r * 255.0f + 0.5f) | ((uint32_t)(gg * 255.0f + 0.5f) << 8) | ((uint32_t)(bl * 255.0f + 0.5f) << 16) | (alpha << 24);
        }
    }
    return true;
}

bool shade_memo(Pass& p, const std::vector<Link>& links, const std::vector<float>& values, int stride, int vary, int x0, int y0, int x1, int y1) {
    const Sampler& base = p.samplers[0];
    Canvas& cv = *p.out;
    int words = 0;
    for (const Link& l : links) words += l.use == 1 ? 1 : l.use == 2 ? l.comps : 0;
    int step = cv.scale;
    std::vector<int32_t> ids((size_t)cv.w * cv.h, -1);
    std::vector<float> reps;
    Memo memo;
    memo.init(words);
    std::vector<uint32_t> key((size_t)std::max(words, 1));
    std::vector<float> vals((size_t)std::max(vary, 1));
    size_t seen = 0;
    for (int t = 0; t + 2 < p.n; t += 3) {
        Setup s;
        if (!triangle(p, t, stride, values, x0, y0, x1, y1, s)) continue;
        Cells c = cells_of(s, cv);
        for (int j = c.lo_y; j < c.hi_y; j++) {
            float py = (float)(cv.y0 + j * step) + (float)step * 0.5f;
            for (int i = c.lo_x; i < c.hi_x; i++) {
                float px = (float)(cv.x0 + i * step) + (float)step * 0.5f;
                float l0 = edge(s.b, s.c, px, py) * s.inv, l1 = edge(s.c, s.a, px, py) * s.inv, l2 = edge(s.a, s.b, px, py) * s.inv;
                if (l0 < -1e-4f || l1 < -1e-4f || l2 < -1e-4f) continue;
                for (int k = 0; k < vary; k++) vals[k] = l0 * s.va[k] + l1 * s.vb[k] + l2 * s.vc[k];
                int w = 0;
                for (const Link& l : links) {
                    if (l.use == 1) {
                        key[w++] = nearest_word(base, vals[l.offset], vals[l.offset + 1]);
                    } else if (l.use == 2) {
                        for (int k = 0; k < l.comps; k++) std::memcpy(&key[w++], &vals[l.offset + k], sizeof(uint32_t));
                    }
                }
                bool added;
                int id = memo.find(key.data(), added);
                if (added) reps.insert(reps.end(), vals.begin(), vals.begin() + vary);
                ids[(size_t)j * cv.w + i] = id;
                seen++;
            }
        }
        if (seen >= 4096 && (size_t)memo.count * 5 > seen * 2) return false;
    }
    std::vector<uint32_t> out;
    if (!run_unique(p, links, reps, memo.count, vary, out)) return false;
    for (size_t i = 0; i < ids.size(); i++) {
        if (ids[i] >= 0) cv.px[i] = out[(size_t)ids[i]];
    }
    return true;
}

}

bool shade(Pass& p) {
    Program& pr = *p.prog;
    if (p.n < 3 || !p.out) return false;
    float fx0 = p.v[0].x, fy0 = p.v[0].y, fx1 = fx0, fy1 = fy0;
    for (int i = 1; i < p.n; i++) {
        fx0 = std::min(fx0, p.v[i].x);
        fy0 = std::min(fy0, p.v[i].y);
        fx1 = std::max(fx1, p.v[i].x);
        fy1 = std::max(fy1, p.v[i].y);
    }
    int x0 = std::max((int)std::floor(fx0), p.clip[0]), y0 = std::max((int)std::floor(fy0), p.clip[1]);
    int x1 = std::min((int)std::ceil(fx1), p.clip[0] + p.clip[2]), y1 = std::min((int)std::ceil(fy1), p.clip[1] + p.clip[3]);
    if (x1 <= x0 || y1 <= y0) return false;
    Canvas& cv = *p.out;
    int step = std::max(1, p.step);
    cv.scale = step;
    cv.x0 = floor_to(x0, step);
    cv.y0 = floor_to(y0, step);
    cv.w = (x1 - cv.x0 + step - 1) / step;
    cv.h = (y1 - cv.y0 + step - 1) / step;
    cv.px.assign((size_t)cv.w * cv.h, 0);

    std::vector<Link> links;
    std::vector<float> values;
    int vary = 0, stride = 1;
    vertex_stage(p, links, values, vary, stride);

    const Sampler* base = p.nsamplers > 0 ? &p.samplers[0] : nullptr;
    bool memo = pr.fs.memo && base && base->valid() && !base->smooth;
    if (memo && shade_memo(p, links, values, stride, vary, x0, y0, x1, y1)) return true;

    static Machine fm;
    fm.load(pr, pr.fs);
    const Port* color = find_port(pr.fs.outputs, "gl_FragColor");
    const Port* coord = find_port(pr.fs.inputs, "gl_FragCoord");
    if (!color) return false;
    for (int t = 0; t + 2 < p.n; t += 3) {
        Setup s;
        if (!triangle(p, t, stride, values, x0, y0, x1, y1, s)) continue;
        Cells c = cells_of(s, cv);
        for (int j = c.lo_y; j < c.hi_y; j++) {
            float py = (float)(cv.y0 + j * step) + (float)step * 0.5f;
            for (int si = c.lo_x; si < c.hi_x; si += LANES) {
                int cnt = std::min(LANES, c.hi_x - si);
                float w0[LANES], w1[LANES], w2[LANES];
                bool hit = false;
                std::memset(fm.enable, 0, LANES);
                for (int i = 0; i < cnt; i++) {
                    float px = (float)(cv.x0 + (si + i) * step) + (float)step * 0.5f;
                    float l0 = edge(s.b, s.c, px, py) * s.inv, l1 = edge(s.c, s.a, px, py) * s.inv, l2 = edge(s.a, s.b, px, py) * s.inv;
                    w0[i] = l0;
                    w1[i] = l1;
                    w2[i] = l2;
                    if (l0 >= -1e-4f && l1 >= -1e-4f && l2 >= -1e-4f) {
                        fm.enable[i] = 1;
                        hit = true;
                    }
                }
                if (!hit) continue;
                for (const Link& l : links) {
                    for (int k = 0; k < l.comps; k++) {
                        float* r = fm.reg(l.fs_reg + k);
                        int at = l.offset + k;
                        for (int i = 0; i < cnt; i++) r[i] = w0[i] * s.va[at] + w1[i] * s.vb[at] + w2[i] * s.vc[at];
                    }
                }
                if (coord) {
                    for (int i = 0; i < cnt; i++) {
                        fm.reg(coord->reg)[i] = ((float)(cv.x0 + (si + i) * step) + (float)step * 0.5f - p.ox) / p.k;
                        fm.reg(coord->reg + 1)[i] = (py - p.oy) / p.k;
                        fm.reg(coord->reg + 2)[i] = 0.5f;
                        fm.reg(coord->reg + 3)[i] = 1.0f;
                    }
                }
                fm.run(pr.fs, p.samplers, p.nsamplers);
                for (int i = 0; i < cnt; i++) {
                    if (!fm.enable[i] || fm.dead[i]) continue;
                    float r = clamp01(fm.reg(color->reg)[i]), g = clamp01(fm.reg(color->reg + 1)[i]);
                    float bl = clamp01(fm.reg(color->reg + 2)[i]), al = clamp01(fm.reg(color->reg + 3)[i]);
                    uint32_t alpha = p.opaque ? 255u : (uint32_t)(al * 255.0f + 0.5f);
                    uint32_t value = (uint32_t)(r * 255.0f + 0.5f) | ((uint32_t)(g * 255.0f + 0.5f) << 8) | ((uint32_t)(bl * 255.0f + 0.5f) << 16) | (alpha << 24);
                    cv.px[(size_t)j * cv.w + si + i] = value;
                }
            }
        }
    }
    return true;
}

}
}
