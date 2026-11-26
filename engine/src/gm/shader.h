#pragma once
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace gm {
namespace glsl {

constexpr int LANES = 32;

enum Base : uint8_t { T_VOID, T_FLOAT, T_INT, T_BOOL, T_SAMPLER };

struct Type {
    Base base = T_VOID;
    uint8_t rows = 1;
    uint8_t cols = 1;
    uint16_t array = 0;
    int comps() const { return rows * cols; }
    int size() const { return comps() * (array ? array : 1); }
    bool scalar() const { return rows == 1 && cols == 1 && !array; }
    bool operator==(const Type& o) const { return base == o.base && rows == o.rows && cols == o.cols && array == o.array; }
    bool operator!=(const Type& o) const { return !(*this == o); }
};

enum Code : uint8_t {
    OP_MOV, OP_MSEL,
    OP_ADD, OP_SUB, OP_MUL, OP_DIV, OP_IDIV, OP_NEG,
    OP_MIN, OP_MAX, OP_MOD, OP_POW, OP_ATAN2, OP_STEP,
    OP_CLAMP, OP_MIX, OP_SSTEP, OP_SEL,
    OP_ABS, OP_SIGN, OP_FLOOR, OP_CEIL, OP_FRACT, OP_TRUNC, OP_SQRT, OP_RSQ,
    OP_EXP, OP_EXP2, OP_LOG, OP_LOG2, OP_SIN, OP_COS, OP_TAN, OP_ASIN, OP_ACOS, OP_ATAN,
    OP_LT, OP_LE, OP_EQ, OP_NE, OP_AND, OP_OR, OP_XOR, OP_NOT,
    OP_TEX,
    OP_IF, OP_ELSE, OP_ENDIF, OP_LOOP, OP_TEST, OP_RESUME, OP_JMP, OP_ENDLOOP,
    OP_BREAK, OP_CONT, OP_FUNC, OP_ENDFUNC, OP_RET, OP_DISCARD,
};

struct Op {
    uint8_t code = 0;
    uint8_t aux = 0;
    uint16_t d = 0, a = 0, b = 0, c = 0;
    int32_t t = 0;
};

struct Port {
    std::string name;
    uint16_t reg = 0;
    uint8_t comps = 0;
};

struct Bind {
    int uniform = 0;
    uint16_t reg = 0;
    uint16_t count = 0;
};

struct Stage {
    std::vector<Op> ops;
    std::vector<std::pair<uint16_t, float>> consts;
    std::vector<Port> inputs, outputs;
    std::vector<Bind> binds;
    std::vector<uint8_t> use;
    int regs = 0;
    int depth = 1;
    int cost = 1;
    bool discards = false;
    bool memo = false;
};

struct Uniform {
    std::string name;
    Type type;
    int sampler = -1;
    std::vector<float> value;
};

struct Program {
    Stage vs, fs;
    std::vector<Uniform> uniforms;
    std::vector<std::string> samplers;
    std::string error;
    int find(const std::string& name) const;
    int sampler(const std::string& name) const;
    void set(int uniform, const float* v, int n);
};

bool compile(Program& p, const std::string& vertex, const std::string& fragment);
float fold(int code, float a, float b, float c);

struct Sampler {
    const uint32_t* px = nullptr;
    uint32_t (*fetch)(const void* ctx, int x, int y) = nullptr;
    const void* ctx = nullptr;
    int w = 0, h = 0;
    bool smooth = false;
    bool repeat = false;
    bool valid() const { return (px || fetch) && w > 0 && h > 0; }
    uint32_t at(int x, int y) const { return px ? px[(size_t)y * w + x] : fetch(ctx, x, y); }
};

struct Machine {
    std::vector<float> regs;
    uint8_t enable[LANES];
    uint8_t dead[LANES];
    float* reg(int r) { return &regs[(size_t)r * LANES]; }
    void load(const Program& p, const Stage& s);
    void run(const Stage& s, const Sampler* samplers, int nsamplers);
};

struct Vert {
    float x, y;
    float u, v;
    uint32_t color;
    float rx, ry;
};

struct Canvas {
    std::vector<uint32_t> px;
    int x0 = 0, y0 = 0, w = 0, h = 0;
    int scale = 1;
};

struct Pass {
    Program* prog = nullptr;
    const Vert* v = nullptr;
    int n = 0;
    const Sampler* samplers = nullptr;
    int nsamplers = 0;
    float tw = 1, th = 1;
    int clip[4] = {0, 0, 0, 0};
    float ox = 0, oy = 0, k = 1;
    bool opaque = false;
    int step = 1;
    Canvas* out = nullptr;
};

bool shade(Pass& p);

}

void shader_set(int shader);
int shader_current();
bool shader_on();
glsl::Program* shader_program();
void shader_load_state(glsl::Program& p, bool alpha_test, float alpha_ref, bool fog, uint32_t fog_color, float fog_start, float fog_end);
bool shader_stage_smooth(int stage, bool fallback);
bool shader_stage_repeat(int stage, bool fallback);

}
