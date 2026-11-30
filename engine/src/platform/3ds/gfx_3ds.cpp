#include "../gfx.h"

#include <3ds.h>
#include <citro3d.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "../platform.h"
#include "sprite_shbin.h"
#include "sys3ds.h"
#include "../crumb.h"

extern "C" {
extern u32 __ctru_linear_heap;
extern u32 __ctru_linear_heap_size;
}

namespace gfx {

struct Texture {
    int w = 0;
    int h = 0;
    int tw = 0;
    int th = 0;
    C3D_Tex tex{};
    uint32_t* data = nullptr;
    size_t bytes = 0;
    bool vram = false;
    uint32_t drawn = 0;
    C3D_RenderTarget* rt = nullptr;
    C3D_Mtx proj;
};

struct Vtx {
    float x, y, u, v;
    uint32_t color;
};

enum class Env : uint8_t { None, Tex, Fill };

constexpr size_t VTX_BYTES = 768u << 10;
constexpr int VTX_MAX = (int)(VTX_BYTES / sizeof(Vtx));
constexpr int CMDBUF_BYTES = 512 << 10;
constexpr int TEX_LIMIT = 1024;
constexpr Blend COPY{F_ONE, F_ZERO};
constexpr float UV_BIAS = 1.0f / 64.0f;
constexpr u32 DISPLAY_FLAGS = GX_TRANSFER_FLIP_VERT(0) | GX_TRANSFER_OUT_TILED(0) | GX_TRANSFER_RAW_COPY(0) |
                              GX_TRANSFER_IN_FORMAT(GX_TRANSFER_FMT_RGBA8) | GX_TRANSFER_OUT_FORMAT(GX_TRANSFER_FMT_RGB8) |
                              GX_TRANSFER_SCALING(GX_TRANSFER_SCALE_NO);

static LightLock g_alloc_lock = 1;

static C3D_RenderTarget* g_top = nullptr;
static Texture g_screen;
static Texture* g_cur = &g_screen;
static Texture* g_bound_target = nullptr;

static DVLB_s* g_dvlb = nullptr;
static shaderProgram_s g_program;
static int g_loc_proj = -1;
static int g_loc_scale = -1;
static C3D_Mtx g_top_proj;

static Vtx* g_vtx = nullptr;
static int g_vtx_used = 0;
static int g_vtx_flushed = 0;
static int g_batch_start = 0;
static int g_count = 0;

static bool g_in_frame = false;
static uint32_t g_serial = 1;
static Texture* g_tex = nullptr;
static Blend g_blend = NORMAL;
static bool g_smooth = false;

static Texture* g_bound_tex = nullptr;
static bool g_bound_smooth = false;
static Env g_bound_env = Env::None;
static int g_bound_blend = -1;
static float g_bound_scale[2] = {0, 0};

static int g_sc[4] = {0, 0, SCREEN_W, SCREEN_H};
static bool g_sc_empty = false;
static int g_mask = GPU_WRITE_COLOR;

static std::vector<Texture*> g_garbage;
static std::vector<uint32_t> g_frame_px;
static Texture* g_bottom_tex = nullptr;
static C3D_RenderTarget* g_bottom = nullptr;
static C3D_Mtx g_bottom_proj;
static bool g_bottom_linked = false;
static int g_bottom_clears = 0;
static uint32_t* g_staging = nullptr;
static size_t g_staging_bytes = 0;

static uint8_t g_morton_x[64];
static uint8_t g_morton_y[64];

static inline bool in_linear(const void* p) {
    uintptr_t a = (uintptr_t)p;
    return a >= __ctru_linear_heap && a < __ctru_linear_heap + __ctru_linear_heap_size;
}

void* alloc(size_t bytes) {
    LightLock_Lock(&g_alloc_lock);
    void* p = linearMemAlign(bytes ? bytes : 16, 128);
    LightLock_Unlock(&g_alloc_lock);
    return p;
}

void release(void* p) {
    if (!p) return;
    if (in_linear(p)) {
        LightLock_Lock(&g_alloc_lock);
        linearFree(p);
        LightLock_Unlock(&g_alloc_lock);
    } else {
        std::free(p);
    }
}

size_t arena_free_bytes() {
    LightLock_Lock(&g_alloc_lock);
    size_t n = linearSpaceFree();
    LightLock_Unlock(&g_alloc_lock);
    return n;
}

size_t arena_largest_block() {
    LightLock_Lock(&g_alloc_lock);
    size_t lo = 0, hi = linearSpaceFree();
    while (hi - lo > (64u << 10)) {
        size_t mid = (lo + (hi - lo) / 2) & ~(size_t)4095;
        if (mid <= lo) break;
        void* p = linearMemAlign(mid, 128);
        if (p) {
            linearFree(p);
            lo = mid;
        } else {
            hi = mid;
        }
    }
    LightLock_Unlock(&g_alloc_lock);
    return lo;
}

void* arena_try_alloc(size_t bytes) {
    if (LightLock_TryLock(&g_alloc_lock) != 0) return nullptr;
    void* p = linearMemAlign(bytes ? bytes : 16, 128);
    LightLock_Unlock(&g_alloc_lock);
    return p;
}

static int pow2(int n) {
    int p = 8;
    while (p < n) p <<= 1;
    return p;
}

static inline uint32_t to_pica(uint32_t c) { return __builtin_bswap32(c); }

static inline size_t tile_index(int x, int row, int tw) { return ((size_t)(row >> 3) * (size_t)(tw >> 3) + (size_t)(x >> 3)) * 64; }

static inline size_t tiled_index(int x, int y, int tw, int th) {
    int row = th - 1 - y;
    int m = 0;
    for (int i = 0; i < 3; i++) m |= ((x >> i) & 1) << (2 * i) | ((row >> i) & 1) << (2 * i + 1);
    return tile_index(x, row, tw) + (size_t)m;
}

static void tex_setup(Texture* t, uint32_t* data, int tw, int th) {
    std::memset(&t->tex, 0, sizeof(t->tex));
    t->tex.data = data;
    t->tex.width = (u16)tw;
    t->tex.height = (u16)th;
    t->tex.fmt = GPU_RGBA8;
    t->tex.size = (u32)tw * th * 4;
    t->tex.param = GPU_TEXTURE_MODE(GPU_TEX_2D) | GPU_TEXTURE_MAG_FILTER(GPU_NEAREST) | GPU_TEXTURE_MIN_FILTER(GPU_NEAREST) |
                   GPU_TEXTURE_WRAP_S(GPU_CLAMP_TO_EDGE) | GPU_TEXTURE_WRAP_T(GPU_CLAMP_TO_EDGE);
    t->tw = tw;
    t->th = th;
    t->data = data;
}

static void tile_from(uint32_t* dst, int tw, int th, int w, int h, const uint32_t* src) {
    for (int tr = 0; tr < th; tr += 8) {
        for (int tc = 0; tc < tw; tc += 8) {
            uint32_t* out = dst + tile_index(tc, tr, tw);
            for (int i = 0; i < 64; i++) {
                int x = std::min(tc + g_morton_x[i], w - 1);
                int y = std::clamp(th - 1 - (tr + g_morton_y[i]), 0, h - 1);
                out[i] = to_pica(src[(size_t)y * w + x]);
            }
        }
    }
}

static void flush_cache(const void* p, size_t bytes) {
    if (p && bytes) GSPGPU_FlushDataCache(p, bytes);
}

static void free_memory(Texture* t) {
    if (t->vram) C3D_TexDelete(&t->tex);
    else release(t->data);
    t->data = nullptr;
}

Texture* texture_create(int w, int h, int stride, int rows, Format, void* pixels, uint32_t* palette) {
    release(palette);
    if (!pixels || stride != pow2(stride) || rows != pow2(rows) || stride > TEX_LIMIT || rows > TEX_LIMIT) {
        release(pixels);
        return nullptr;
    }
    Texture* t = new Texture();
    t->w = w;
    t->h = h;
    tex_setup(t, (uint32_t*)pixels, stride, rows);
    t->bytes = (size_t)stride * rows * 4;
    flush_cache(pixels, t->bytes);
    return t;
}

Texture* texture_rgba(int w, int h, const uint32_t* px) {
    int iw = std::max(1, w), ih = std::max(1, h);
    int tw = pow2(iw), th = pow2(ih);
    if (tw > TEX_LIMIT || th > TEX_LIMIT) return nullptr;
    uint32_t* data = (uint32_t*)alloc((size_t)tw * th * 4);
    if (!data) return nullptr;
    Texture* t = new Texture();
    t->w = iw;
    t->h = ih;
    tex_setup(t, data, tw, th);
    t->bytes = (size_t)tw * th * 4;
    if (w > 0 && h > 0) tile_from(data, tw, th, w, h, px);
    else std::memset(data, 0, t->bytes);
    flush_cache(data, t->bytes);
    return t;
}

static void gpu_fill(C3D_RenderTarget* rt, uint32_t color) {
    if (g_in_frame) {
        C3D_RenderTargetClear(rt, C3D_CLEAR_COLOR, color, 0);
        return;
    }
    C3D_FrameBegin(0);
    C3D_RenderTargetClear(rt, C3D_CLEAR_COLOR, color, 0);
    C3D_FrameEnd(0);
}

static bool setup_target(Texture* t, int w, int h, uint32_t fill) {
    int tw = pow2(w), th = pow2(h);
    if (tw > TEX_LIMIT || th > TEX_LIMIT) return false;
    if (!C3D_TexInitVRAM(&t->tex, (u16)tw, (u16)th, GPU_RGBA8)) return false;
    t->w = w;
    t->h = h;
    t->vram = true;
    t->data = (uint32_t*)t->tex.data;
    t->tw = tw;
    t->th = th;
    t->bytes = (size_t)tw * th * 4;
    t->rt = C3D_RenderTargetCreateFromTex(&t->tex, GPU_TEXFACE_2D, 0, C3D_DEPTHTYPE(-1));
    if (!t->rt) {
        free_memory(t);
        return false;
    }
    gpu_fill(t->rt, fill);
    Mtx_Ortho(&t->proj, 0.0f, (float)tw, 0.0f, (float)th, -1.0f, 1.0f, true);
    return true;
}

Texture* target_create(int w, int h) {
    Texture* t = new Texture();
    if (!setup_target(t, std::max(1, w), std::max(1, h), 0)) {
        plat::log("gfx: out of target memory for %dx%d", w, h);
        delete t;
        return nullptr;
    }
    return t;
}

static void flush();

void texture_destroy(Texture* t) {
    if (!t || t == &g_screen) return;
    if (g_cur == t) set_target(nullptr);
    if (g_tex == t) flush();
    g_garbage.push_back(t);
}

size_t texture_bytes(const Texture* t) { return t ? t->bytes : 0; }
int texture_width(const Texture* t) { return t ? t->w : 0; }
int texture_height(const Texture* t) { return t ? t->h : 0; }
bool texture_lost(const Texture*) { return false; }

static void set_env(Env e) {
    if (g_bound_env == e) return;
    C3D_TexEnv* e0 = C3D_GetTexEnv(0);
    C3D_TexEnvInit(e0);
    if (e == Env::Tex) {
        C3D_TexEnvSrc(e0, C3D_Both, GPU_TEXTURE0, GPU_PRIMARY_COLOR, GPU_PRIMARY_COLOR);
        C3D_TexEnvFunc(e0, C3D_Both, GPU_MODULATE);
    } else {
        C3D_TexEnvSrc(e0, C3D_Both, GPU_PRIMARY_COLOR, GPU_PRIMARY_COLOR, GPU_PRIMARY_COLOR);
        C3D_TexEnvFunc(e0, C3D_Both, GPU_REPLACE);
    }
    g_bound_env = e;
}

static GPU_BLENDFACTOR blend_factor(uint8_t f) {
    switch (f) {
        case F_ZERO: return GPU_ZERO;
        case F_ONE: return GPU_ONE;
        case F_SRC_COLOR: return GPU_SRC_COLOR;
        case F_INV_SRC_COLOR: return GPU_ONE_MINUS_SRC_COLOR;
        case F_SRC_ALPHA: return GPU_SRC_ALPHA;
        case F_INV_SRC_ALPHA: return GPU_ONE_MINUS_SRC_ALPHA;
        case F_DST_ALPHA: return GPU_DST_ALPHA;
        case F_INV_DST_ALPHA: return GPU_ONE_MINUS_DST_ALPHA;
        case F_DST_COLOR: return GPU_DST_COLOR;
        case F_INV_DST_COLOR: return GPU_ONE_MINUS_DST_COLOR;
        case F_SRC_ALPHA_SAT: return GPU_SRC_ALPHA_SATURATE;
    }
    return GPU_ONE;
}

static void apply_blend(Blend b) {
    int key = b.src | (b.dst << 4);
    if (key == g_bound_blend) return;
    g_bound_blend = key;
    GPU_BLENDFACTOR s = blend_factor(b.src), d = blend_factor(b.dst);
    C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, s, d, s, d);
}

static void apply_mask(int mask) { C3D_DepthTest(false, GPU_ALWAYS, (GPU_WRITEMASK)mask); }

static void apply_scissor() {
    if (!g_sc_empty) C3D_SetScissor(GPU_SCISSOR_NORMAL, (u32)g_sc[0], (u32)g_sc[1], (u32)g_sc[2], (u32)g_sc[3]);
}

static void reset_bound() {
    g_bound_target = nullptr;
    g_bound_tex = nullptr;
    g_bound_env = Env::None;
    g_bound_blend = -1;
    g_bound_scale[0] = g_bound_scale[1] = 0;
}

static void drop_targets() {
    for (Texture* t : g_garbage) {
        if (!t->rt) continue;
        C3D_RenderTargetDelete(t->rt);
        t->rt = nullptr;
    }
}

static void free_garbage() {
    if (!g_garbage.empty()) C3D_TexBind(0, nullptr);
    for (Texture* t : g_garbage) {
        if (g_tex == t) g_tex = nullptr;
        free_memory(t);
        delete t;
    }
    g_garbage.clear();
}

static void frame_begin(u8 flags) {
    crumb::Scope at("gpu: begin frame");
    drop_targets();
    C3D_FrameBegin(flags);
    g_in_frame = true;
    g_serial++;
    g_vtx_used = g_vtx_flushed = 0;
    g_batch_start = 0;
    g_count = 0;
    free_garbage();
    reset_bound();
    apply_mask(g_mask);
}

static void open_frame() {
    if (!g_in_frame) frame_begin(C3D_FRAME_SYNCDRAW);
}

static void flush_vertices() {
    if (g_vtx_used > g_vtx_flushed) {
        flush_cache(g_vtx + g_vtx_flushed, (size_t)(g_vtx_used - g_vtx_flushed) * sizeof(Vtx));
        g_vtx_flushed = g_vtx_used;
    }
}

static void sync_gpu() {
    if (!g_in_frame) return;
    crumb::Scope at("gpu: sync");
    flush();
    flush_vertices();
    C3D_FrameEnd(GX_CMDLIST_FLUSH);
    g_in_frame = false;
    frame_begin(0);
}

static void bind_target() {
    C3D_FrameDrawOn(g_cur->rt);
    C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER, g_loc_proj, &g_cur->proj);
    apply_scissor();
    apply_mask(g_mask);
    g_bound_target = g_cur;
    g_bound_tex = nullptr;
}

static void flush() {
    if (!g_count) return;
    int count = g_count;
    int start = g_batch_start;
    g_count = 0;
    g_batch_start = g_vtx_used;
    if (g_sc_empty) return;
    Texture* t = g_tex;
    if (t) {
        if (g_bound_tex != t || g_bound_smooth != g_smooth) {
            GPU_TEXTURE_FILTER_PARAM f = g_smooth ? GPU_LINEAR : GPU_NEAREST;
            C3D_TexSetFilter(&t->tex, f, f);
            C3D_TexSetWrap(&t->tex, GPU_CLAMP_TO_EDGE, GPU_CLAMP_TO_EDGE);
            C3D_TexBind(0, &t->tex);
            g_bound_tex = t;
            g_bound_smooth = g_smooth;
        }
        float sx = 1.0f / t->tw, sy = 1.0f / t->th;
        if (g_bound_scale[0] != sx || g_bound_scale[1] != sy) {
            C3D_FVUnifSet(GPU_VERTEX_SHADER, g_loc_scale, sx, sy, 1.0f, 1.0f);
            g_bound_scale[0] = sx;
            g_bound_scale[1] = sy;
        }
        set_env(Env::Tex);
    } else {
        set_env(Env::Fill);
    }
    apply_blend(g_blend);
    C3D_DrawArrays(GPU_TRIANGLES, start, count);
    g_cur->drawn = g_serial;
    if (gpuCmdBufOffset + 1024 > gpuCmdBufSize) sync_gpu();
}

static Vtx* prepare(Texture* tex, Blend blend, bool smooth, int verts) {
    open_frame();
    if (g_count && (g_tex != tex || g_blend != blend || g_smooth != smooth)) flush();
    if (g_vtx_used + verts > VTX_MAX) {
        flush();
        sync_gpu();
    }
    if (g_bound_target != g_cur) bind_target();
    g_tex = tex;
    g_blend = blend;
    g_smooth = smooth;
    if (!g_count) g_batch_start = g_vtx_used;
    Vtx* v = g_vtx + g_vtx_used;
    g_vtx_used += verts;
    g_count += verts;
    return v;
}

static void init_morton() {
    for (int y = 0; y < 8; y++) {
        for (int x = 0; x < 8; x++) {
            size_t m = tiled_index(x, 7 - y, 8, 8);
            g_morton_x[m] = (uint8_t)x;
            g_morton_y[m] = (uint8_t)y;
        }
    }
}

void init() {
    init_morton();
    gfxInitDefault();
    gfxSet3D(false);
    C3D_Init(CMDBUF_BYTES);
    g_top = C3D_RenderTargetCreate(240, 400, GPU_RB_RGBA8, C3D_DEPTHTYPE(-1));
    C3D_RenderTargetSetOutput(g_top, GFX_TOP, GFX_LEFT, DISPLAY_FLAGS);
    if (!setup_target(&g_screen, SCREEN_W, SCREEN_H, 0x000000FFu)) plat::log("gfx: no memory for the screen");
    Mtx_OrthoTilt(&g_top_proj, 0.0f, 400.0f, 240.0f, 0.0f, -1.0f, 1.0f, true);
    g_dvlb = DVLB_ParseFile((u32*)sprite_shbin, sprite_shbin_size);
    shaderProgramInit(&g_program);
    shaderProgramSetVsh(&g_program, &g_dvlb->DVLE[0]);
    C3D_BindProgram(&g_program);
    g_loc_proj = shaderInstanceGetUniformLocation(g_program.vertexShader, "projection");
    g_loc_scale = shaderInstanceGetUniformLocation(g_program.vertexShader, "texscale");
    C3D_AttrInfo* ai = C3D_GetAttrInfo();
    AttrInfo_Init(ai);
    AttrInfo_AddLoader(ai, 0, GPU_FLOAT, 2);
    AttrInfo_AddLoader(ai, 1, GPU_FLOAT, 2);
    AttrInfo_AddLoader(ai, 2, GPU_UNSIGNED_BYTE, 4);
    g_vtx = (Vtx*)alloc(VTX_BYTES);
    C3D_BufInfo* bi = C3D_GetBufInfo();
    BufInfo_Init(bi);
    BufInfo_Add(bi, g_vtx, sizeof(Vtx), 3, 0x210);
    for (int i = 0; i < 6; i++) C3D_TexEnvInit(C3D_GetTexEnv(i));
    C3D_CullFace(GPU_CULL_NONE);
    C3D_EarlyDepthTest(false, GPU_EARLYDEPTH_GREATER, 0);
    C3D_StencilTest(false, GPU_ALWAYS, 0, 0xFF, 0);
    C3D_AlphaTest(false, GPU_ALWAYS, 0);
    apply_mask(g_mask);
    C3D_FVUnifSet(GPU_VERTEX_SHADER, g_loc_scale, 1.0f, 1.0f, 1.0f, 1.0f);
    C3D_FrameBegin(0);
    C3D_RenderTargetClear(g_top, C3D_CLEAR_COLOR, 0x000000FF, 0);
    C3D_FrameEnd(0);
    for (int i = 0; i < 2; i++) {
        u16 fw = 0, fh = 0;
        u8* fb = gfxGetFramebuffer(GFX_BOTTOM, GFX_LEFT, &fw, &fh);
        if (fb) std::memset(fb, 0, (size_t)fw * fh * 3);
        gfxFlushBuffers();
        gfxScreenSwapBuffers(GFX_BOTTOM, false);
        gspWaitForVBlank();
    }
    g_cur = &g_screen;
    reset_scissor();
}

void shutdown() {
    if (g_in_frame) {
        flush();
        flush_vertices();
        C3D_FrameEnd(0);
        g_in_frame = false;
    }
    drop_targets();
    if (g_screen.rt) C3D_RenderTargetDelete(g_screen.rt);
    g_screen.rt = nullptr;
    free_garbage();
    free_memory(&g_screen);
    if (g_bottom_linked) C3D_RenderTargetSetOutput(nullptr, GFX_BOTTOM, GFX_LEFT, 0);
    if (g_bottom) C3D_RenderTargetDelete(g_bottom);
    g_bottom = nullptr;
    g_bottom_linked = false;
    if (g_top) C3D_RenderTargetDelete(g_top);
    release(g_vtx);
    release(g_staging);
    g_staging = nullptr;
    g_staging_bytes = 0;
    shaderProgramFree(&g_program);
    if (g_dvlb) DVLB_Free(g_dvlb);
    C3D_Fini();
    gfxExit();
}

static inline void put_quad(Vtx* v, float x0, float y0, float x1, float y1, float u0, float v0, float u1, float v1, uint32_t c) {
    v[0] = {x0, y0, u0, v0, c};
    v[1] = {x1, y0, u1, v0, c};
    v[2] = {x0, y1, u0, v1, c};
    v[3] = {x0, y1, u0, v1, c};
    v[4] = {x1, y0, u1, v0, c};
    v[5] = {x1, y1, u1, v1, c};
}

void begin_frame() {
    open_frame();
    set_target(nullptr);
    clear(0xFF000000u);
}

static void present() {
    if (g_vtx_used + 6 > VTX_MAX) sync_gpu();
    C3D_FrameDrawOn(g_top);
    C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER, g_loc_proj, &g_top_proj);
    C3D_SetScissor(GPU_SCISSOR_DISABLE, 0, 0, 0, 0);
    apply_mask(GPU_WRITE_COLOR);
    apply_blend(COPY);
    set_env(Env::Tex);
    Texture* s = &g_screen;
    bool stretch = plat::fullscreen() && profile::OFFSET_X > 0;
    GPU_TEXTURE_FILTER_PARAM filter = stretch ? GPU_LINEAR : GPU_NEAREST;
    C3D_TexSetFilter(&s->tex, filter, filter);
    C3D_TexSetWrap(&s->tex, GPU_CLAMP_TO_EDGE, GPU_CLAMP_TO_EDGE);
    C3D_TexBind(0, &s->tex);
    C3D_FVUnifSet(GPU_VERTEX_SHADER, g_loc_scale, 1.0f / s->tw, 1.0f / s->th, 1.0f, 1.0f);
    Vtx* v = g_vtx + g_vtx_used;
    float u0 = stretch ? (float)profile::OFFSET_X : 0.0f, u1 = stretch ? (float)(SCREEN_W - profile::OFFSET_X) : (float)SCREEN_W;
    put_quad(v, 0, 0, (float)SCREEN_W, (float)SCREEN_H, u0, 0, u1, (float)SCREEN_H, 0xFFFFFFFFu);
    C3D_DrawArrays(GPU_TRIANGLES, g_vtx_used, 6);
    g_vtx_used += 6;
    g_batch_start = g_vtx_used;
    reset_bound();
    apply_mask(g_mask);
}

void set_bottom(Texture* t) { g_bottom_tex = t; }

static void present_bottom() {
    if (!g_bottom_tex) {
        if (g_bottom_linked) {
            C3D_RenderTargetSetOutput(nullptr, GFX_BOTTOM, GFX_LEFT, 0);
            g_bottom_linked = false;
            g_bottom_clears = 2;
        }
        return;
    }
    if (!g_bottom) {
        g_bottom = C3D_RenderTargetCreate(240, 320, GPU_RB_RGBA8, C3D_DEPTHTYPE(-1));
        if (!g_bottom) {
            plat::log("gfx: no vram for the bottom screen menu");
            g_bottom_tex = nullptr;
            return;
        }
        Mtx_OrthoTilt(&g_bottom_proj, 0.0f, 320.0f, 240.0f, 0.0f, -1.0f, 1.0f, true);
    }
    if (!g_bottom_linked) {
        loading::block(true);
        C3D_RenderTargetSetOutput(g_bottom, GFX_BOTTOM, GFX_LEFT, DISPLAY_FLAGS);
        g_bottom_linked = true;
    }
    if (g_vtx_used + 6 > VTX_MAX) sync_gpu();
    C3D_FrameDrawOn(g_bottom);
    C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER, g_loc_proj, &g_bottom_proj);
    C3D_SetScissor(GPU_SCISSOR_DISABLE, 0, 0, 0, 0);
    apply_mask(GPU_WRITE_COLOR);
    apply_blend(COPY);
    set_env(Env::Tex);
    Texture* s = g_bottom_tex;
    C3D_TexSetFilter(&s->tex, GPU_NEAREST, GPU_NEAREST);
    C3D_TexSetWrap(&s->tex, GPU_CLAMP_TO_EDGE, GPU_CLAMP_TO_EDGE);
    C3D_TexBind(0, &s->tex);
    C3D_FVUnifSet(GPU_VERTEX_SHADER, g_loc_scale, 1.0f / s->tw, 1.0f / s->th, 1.0f, 1.0f);
    Vtx* v = g_vtx + g_vtx_used;
    put_quad(v, 0, 0, 320.0f, 240.0f, 0, 0, 320.0f, 240.0f, 0xFFFFFFFFu);
    C3D_DrawArrays(GPU_TRIANGLES, g_vtx_used, 6);
    g_vtx_used += 6;
    g_batch_start = g_vtx_used;
    reset_bound();
    apply_mask(g_mask);
}

static void clear_bottom() {
    if (!g_bottom_clears) return;
    u16 fw = 0, fh = 0;
    u8* fb = gfxGetFramebuffer(GFX_BOTTOM, GFX_LEFT, &fw, &fh);
    if (fb) {
        std::memset(fb, 0, (size_t)fw * fh * 3);
        GSPGPU_FlushDataCache(fb, (u32)fw * fh * 3);
        gfxScreenSwapBuffers(GFX_BOTTOM, false);
    }
    if (--g_bottom_clears == 0) loading::block(false);
}

void end_frame() {
    crumb::Scope at("gpu: end frame");
    open_frame();
    flush();
    present();
    present_bottom();
    flush_vertices();
    C3D_FrameEnd(GX_CMDLIST_FLUSH);
    g_in_frame = false;
    clear_bottom();
}

const uint32_t* framebuffer() {
    g_frame_px.resize((size_t)SCREEN_W * SCREEN_H);
    if (!read_pixels(nullptr, 0, 0, SCREEN_W, SCREEN_H, g_frame_px.data())) return nullptr;
    return g_frame_px.data();
}

static uint32_t* staging(size_t bytes) {
    if (bytes <= g_staging_bytes) return g_staging;
    release(g_staging);
    g_staging = (uint32_t*)alloc(bytes);
    g_staging_bytes = g_staging ? bytes : 0;
    return g_staging;
}

bool read_pixels(Texture* target, int x, int y, int w, int h, uint32_t* out) {
    Texture* t = target ? target : &g_screen;
    if (!t->data || w <= 0 || h <= 0) return false;
    crumb::Scope at("gpu: read pixels");
    int y0 = std::clamp(y, 0, t->h - 1), y1 = std::clamp(y + h - 1, 0, t->h - 1);
    int r0 = (t->th - 1 - y1) >> 3, r1 = (t->th - 1 - y0) >> 3;
    size_t row_bytes = (size_t)t->tw * 8 * 4;
    size_t bytes = (size_t)(r1 - r0 + 1) * row_bytes;
    uint32_t* buf = staging(bytes);
    if (!buf) return false;
    bool reopen = g_in_frame;
    if (g_in_frame) {
        flush();
        flush_vertices();
        C3D_FrameEnd(GX_CMDLIST_FLUSH);
        g_in_frame = false;
    }
    GSPGPU_FlushDataCache(buf, bytes);
    u32 dim = GX_BUFFER_DIM((u32)(row_bytes >> 4), 0);
    C3D_SyncTextureCopy((u32*)((uint8_t*)t->data + (size_t)r0 * row_bytes), dim, (u32*)buf, dim, (u32)bytes, GX_TRANSFER_RAW_COPY(1));
    GSPGPU_InvalidateDataCache(buf, bytes);
    if (reopen) frame_begin(0);
    size_t base = (size_t)r0 * (t->tw >> 3) * 64;
    for (int j = 0; j < h; j++) {
        for (int i = 0; i < w; i++) {
            int sx = x + i, sy = y + j;
            out[(size_t)j * w + i] = (sx >= 0 && sy >= 0 && sx < t->w && sy < t->h) ? to_pica(buf[tiled_index(sx, sy, t->tw, t->th) - base]) : 0;
        }
    }
    return true;
}

void set_target(Texture* t) {
    Texture* to = t ? t : &g_screen;
    if (to != g_cur) {
        flush();
        g_cur = to;
        g_bound_target = nullptr;
    }
    reset_scissor();
}

Texture* current_target() { return g_cur == &g_screen ? nullptr : g_cur; }

void clear(uint32_t color) {
    flush();
    if (g_sc_empty) return;
    Vtx* v = prepare(nullptr, COPY, false, 6);
    put_quad(v, (float)g_sc[0], (float)g_sc[1], (float)g_sc[2], (float)g_sc[3], 0, 0, 0, 0, color);
    apply_mask(GPU_WRITE_COLOR);
    flush();
    apply_mask(g_mask);
}

void set_scissor(int x, int y, int w, int h) {
    flush();
    g_sc[0] = std::clamp(x, 0, g_cur->w);
    g_sc[1] = std::clamp(y, 0, g_cur->h);
    g_sc[2] = std::clamp(x + w, g_sc[0], g_cur->w);
    g_sc[3] = std::clamp(y + h, g_sc[1], g_cur->h);
    g_sc_empty = g_sc[2] <= g_sc[0] || g_sc[3] <= g_sc[1];
    apply_scissor();
}

void reset_scissor() {
    flush();
    g_sc[0] = 0;
    g_sc[1] = 0;
    g_sc[2] = g_cur->w;
    g_sc[3] = g_cur->h;
    g_sc_empty = false;
    apply_scissor();
}

void set_mask(bool r, bool g, bool b, bool a) {
    int m = (r ? GPU_WRITE_RED : 0) | (g ? GPU_WRITE_GREEN : 0) | (b ? GPU_WRITE_BLUE : 0) | (a ? GPU_WRITE_ALPHA : 0);
    if (m == g_mask) return;
    flush();
    g_mask = m;
    apply_mask(g_mask);
}

static inline void clamp_uv(const Texture* t, bool smooth, float& u, float& v) {
    if (!t || !smooth) return;
    float mu = (float)t->w - 0.5f, mv = (float)t->h - 0.5f;
    if (u > mu) u = mu;
    if (v > mv) v = mv;
}

void quad(Texture* tex, float u0, float v0, float u1, float v1, float x0, float y0, float x1, float y1, uint32_t color, Blend blend, bool smooth) {
    if (tex && tex == g_cur) return;
    clamp_uv(tex, smooth, u0, v0);
    clamp_uv(tex, smooth, u1, v1);
    put_quad(prepare(tex, blend, smooth, 6), x0, y0, x1, y1, u0 + UV_BIAS, v0 + UV_BIAS, u1 + UV_BIAS, v1 + UV_BIAS, color);
}

void draw(Texture* tex, const Vertex* v, int count, Blend blend, bool smooth) {
    if (tex && tex == g_cur) return;
    count -= count % 3;
    int done = 0;
    while (done < count) {
        int n = std::min(count - done, 3072);
        Vtx* out = prepare(tex, blend, smooth, n);
        for (int i = 0; i < n; i++) {
            const Vertex& s = v[done + i];
            float tu = s.u, tv = s.v;
            clamp_uv(tex, smooth, tu, tv);
            out[i] = {s.x, s.y, tu + UV_BIAS, tv + UV_BIAS, s.color};
        }
        done += n;
    }
}

}
