#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>

#include "draw.h"
#include "natives.h"
#include "shader.h"

namespace gm {

namespace {

struct Entry {
    glsl::Program prog;
    bool tried = false;
    bool ok = false;
    int alpha_on = -1, alpha_ref = -1;
    int fog_on = -1, fog_colour = -1, vs_fog = -1, fog_start = -1, fog_rcp = -1;
    int lighting = -1, matrices = -1;
};

constexpr int STAGES = 32;

std::vector<std::unique_ptr<Entry>> g_entries;
int g_current = -1;
signed char g_stage_smooth[STAGES];
signed char g_stage_repeat[STAGES];

void reset_stages() {
    std::memset(g_stage_smooth, -1, sizeof g_stage_smooth);
    std::memset(g_stage_repeat, -1, sizeof g_stage_repeat);
}

struct StageInit {
    StageInit() { reset_stages(); }
} g_stage_init;

Entry* entry(int id) {
    if (!g_game || id < 0 || id >= (int)g_game->shaders.size()) return nullptr;
    if (g_entries.size() < g_game->shaders.size()) g_entries.resize(g_game->shaders.size());
    std::unique_ptr<Entry>& e = g_entries[id];
    if (!e) e.reset(new Entry());
    if (!e->tried) {
        e->tried = true;
        const Shader& s = g_game->shaders[id];
        if (s.vertex.empty() || s.fragment.empty()) {
            log_once("shader " + s.name + " has no source");
            return e.get();
        }
        e->ok = glsl::compile(e->prog, s.vertex, s.fragment);
        if (!e->ok) {
            log_once("shader " + s.name + " does not compile: " + e->prog.error);
            return e.get();
        }
        glsl::Program& p = e->prog;
        e->alpha_on = p.find("gm_AlphaTestEnabled");
        e->alpha_ref = p.find("gm_AlphaRefValue");
        e->fog_on = p.find("gm_PS_FogEnabled");
        e->fog_colour = p.find("gm_FogColour");
        e->vs_fog = p.find("gm_VS_FogEnabled");
        e->fog_start = p.find("gm_FogStart");
        e->fog_rcp = p.find("gm_RcpFogRange");
        e->lighting = p.find("gm_LightingEnabled");
        e->matrices = p.find("gm_Matrices");
        if (e->matrices >= 0) {
            float id4[80] = {};
            for (int i = 0; i < 5; i++) {
                for (int k = 0; k < 4; k++) id4[i * 16 + k * 5] = 1.0f;
            }
            p.set(e->matrices, id4, 80);
        }
    }
    return e.get();
}

int make_handle(int shader, int uniform) { return (shader << 16) | (uniform & 0xFFFF); }

glsl::Program* program_of(int handle, int& uniform) {
    Entry* e = entry(handle >> 16);
    uniform = handle & 0xFFFF;
    if (!e || !e->ok || uniform >= (int)e->prog.uniforms.size()) return nullptr;
    return &e->prog;
}

void store(const Value* a, int argc, bool ints) {
    int u;
    glsl::Program* p = program_of(inum(a[0]), u);
    if (!p) return;
    float v[16];
    int n = 0;
    for (int i = 1; i < argc && n < 16; i++) {
        if (a[i].is_arr()) {
            for (const Value& item : array_items(a[i].a)) {
                if (n < 16) v[n++] = ints ? (float)std::trunc(item.num()) : (float)item.num();
            }
        } else {
            v[n++] = ints ? (float)std::trunc(a[i].num()) : (float)a[i].num();
        }
    }
    p->set(u, v, n);
}

void store_array(const Value& handle, const Value& arr, bool ints) {
    int u;
    glsl::Program* p = program_of(inum(handle), u);
    if (!p || !arr.is_arr()) return;
    std::vector<float> v;
    for (const Value& item : array_items(arr.a)) v.push_back(ints ? (float)std::trunc(item.num()) : (float)item.num());
    p->set(u, v.data(), (int)v.size());
}

void multiply(const double* a, const double* b, double* out) {
    for (int c = 0; c < 4; c++) {
        for (int r = 0; r < 4; r++) {
            double s = 0;
            for (int k = 0; k < 4; k++) s += a[k * 4 + r] * b[c * 4 + k];
            out[c * 4 + r] = s;
        }
    }
}

Value v_shader_set(Frame&, Value* a, int) {
    int id = inum(a[0]);
    g_current = g_game && id >= 0 && id < (int)g_game->shaders.size() ? id : -1;
    return Value(0.0);
}

Value v_shader_reset(Frame&, Value*, int) {
    g_current = -1;
    return Value(0.0);
}

Value v_shader_current(Frame&, Value*, int) { return Value((double)g_current); }

Value v_shader_is_compiled(Frame&, Value* a, int) {
    Entry* e = entry(inum(a[0]));
    return Value(e && e->ok);
}

Value v_shader_get_name(Frame&, Value* a, int) {
    int id = inum(a[0]);
    if (!g_game || id < 0 || id >= (int)g_game->shaders.size()) return Value(std::string("<undefined>"));
    return Value(g_game->shaders[id].name);
}

Value v_shader_get_uniform(Frame&, Value* a, int) {
    int id = inum(a[0]);
    Entry* e = entry(id);
    if (!e || !e->ok) return Value(-1.0);
    int u = e->prog.find(a[1].str());
    return Value(u < 0 ? -1.0 : (double)make_handle(id, u));
}

Value v_shader_get_sampler_index(Frame&, Value* a, int) {
    Entry* e = entry(inum(a[0]));
    if (!e || !e->ok) return Value(-1.0);
    return Value((double)e->prog.sampler(a[1].str()));
}

Value v_shader_set_uniform_f(Frame&, Value* a, int argc) {
    store(a, argc, false);
    return Value(0.0);
}

Value v_shader_set_uniform_i(Frame&, Value* a, int argc) {
    store(a, argc, true);
    return Value(0.0);
}

Value v_shader_set_uniform_f_array(Frame&, Value* a, int) {
    store_array(a[0], a[1], false);
    return Value(0.0);
}

Value v_shader_set_uniform_i_array(Frame&, Value* a, int) {
    store_array(a[0], a[1], true);
    return Value(0.0);
}

Value v_shader_set_uniform_matrix(Frame&, Value* a, int) {
    int u;
    glsl::Program* p = program_of(inum(a[0]), u);
    if (!p) return Value(0.0);
    double w[16], v[16], pr[16], wv[16], wvp[16];
    matrix_read(MAT_WORLD, w);
    matrix_read(MAT_VIEW, v);
    matrix_read(MAT_PROJECTION, pr);
    multiply(v, w, wv);
    multiply(pr, wv, wvp);
    float f[16];
    for (int i = 0; i < 16; i++) f[i] = (float)wvp[i];
    p->set(u, f, 16);
    return Value(0.0);
}

Value v_shader_set_uniform_matrix_array(Frame&, Value* a, int) {
    store_array(a[0], a[1], false);
    return Value(0.0);
}

Value v_gpu_set_texfilter_ext(Frame&, Value* a, int) {
    int s = inum(a[0]);
    if (s >= 0 && s < STAGES) g_stage_smooth[s] = a[1].truthy() ? 1 : 0;
    return Value(0.0);
}

Value v_gpu_set_texrepeat_ext(Frame&, Value* a, int) {
    int s = inum(a[0]);
    if (s >= 0 && s < STAGES) g_stage_repeat[s] = a[1].truthy() ? 1 : 0;
    return Value(0.0);
}

Value v_replace_sync(Frame&, Value*, int) { return Value(0.0); }

Value v_replace_init(Frame&, Value*, int) { return Value(1.0); }

Value v_replace_raw(Frame&, Value*, int) { return Value(std::string()); }

void add_shader(std::vector<Native>& out) {
    static const Native table[] = {
        {"shader_set", v_shader_set},
        {"shader_reset", v_shader_reset},
        {"shader_current", v_shader_current},
        {"shader_is_compiled", v_shader_is_compiled},
        {"shader_get_name", v_shader_get_name},
        {"shader_get_uniform", v_shader_get_uniform},
        {"shader_get_sampler_index", v_shader_get_sampler_index},
        {"shader_set_uniform_f", v_shader_set_uniform_f},
        {"shader_set_uniform_f_array", v_shader_set_uniform_f_array},
        {"shader_set_uniform_i", v_shader_set_uniform_i},
        {"shader_set_uniform_i_array", v_shader_set_uniform_i_array},
        {"shader_set_uniform_matrix", v_shader_set_uniform_matrix},
        {"shader_set_uniform_matrix_array", v_shader_set_uniform_matrix_array},
        {"shader_replace_simple_sync", v_replace_sync},
        {"shader_replace_simple_init_raw", v_replace_init},
        {"shader_replace_simple_raw", v_replace_raw},
        {"gpu_set_tex_filter_ext", v_gpu_set_texfilter_ext},
        {"gpu_set_texfilter_ext", v_gpu_set_texfilter_ext},
        {"gpu_set_tex_repeat_ext", v_gpu_set_texrepeat_ext},
        {"gpu_set_texrepeat_ext", v_gpu_set_texrepeat_ext},
    };
    out.insert(out.end(), std::begin(table), std::end(table));
}

NativeGroup g_group(add_shader);

void reset_shaders() {
    g_entries.clear();
    g_current = -1;
    reset_stages();
}

ResetHook g_reset(reset_shaders);

}

void shader_set(int shader) { g_current = shader; }

int shader_current() { return g_current; }

glsl::Program* shader_program() {
    if (g_current < 0) return nullptr;
    Entry* e = entry(g_current);
    return e && e->ok ? &e->prog : nullptr;
}

bool shader_on() { return shader_program() != nullptr; }

void shader_load_state(glsl::Program& p, bool alpha_test, float alpha_ref, bool fog, uint32_t fog_color, float fog_start, float fog_end) {
    Entry* e = entry(g_current);
    if (!e || &e->prog != &p) return;
    auto flag = [&](int u, bool on) {
        float v = on ? 1.0f : 0.0f;
        if (u >= 0) p.set(u, &v, 1);
    };
    flag(e->alpha_on, alpha_test);
    flag(e->fog_on, fog);
    flag(e->vs_fog, fog);
    flag(e->lighting, false);
    if (e->alpha_ref >= 0) p.set(e->alpha_ref, &alpha_ref, 1);
    if (e->fog_colour >= 0) {
        float c[4] = {(float)(fog_color & 255) / 255.0f, (float)((fog_color >> 8) & 255) / 255.0f, (float)((fog_color >> 16) & 255) / 255.0f, 1.0f};
        p.set(e->fog_colour, c, 4);
    }
    if (e->fog_start >= 0) p.set(e->fog_start, &fog_start, 1);
    if (e->fog_rcp >= 0) {
        float rcp = fog_end != fog_start ? 1.0f / (fog_end - fog_start) : 1.0f;
        p.set(e->fog_rcp, &rcp, 1);
    }
}

bool shader_stage_smooth(int stage, bool fallback) { return stage >= 0 && stage < STAGES && g_stage_smooth[stage] >= 0 ? g_stage_smooth[stage] != 0 : fallback; }

bool shader_stage_repeat(int stage, bool fallback) { return stage >= 0 && stage < STAGES && g_stage_repeat[stage] >= 0 ? g_stage_repeat[stage] != 0 : fallback; }

}
