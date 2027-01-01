#include "../gfx.h"

#include <coreinit/cache.h>
#include <gx2/context.h>
#include <gx2/draw.h>
#include <gx2/event.h>
#include <gx2/mem.h>
#include <gx2/registers.h>
#include <gx2/sampler.h>
#include <gx2/shaders.h>
#include <gx2/state.h>
#include <gx2/surface.h>
#include <gx2/texture.h>
#include <gx2/utils.h>
#include <malloc.h>
#include <whb/gfx.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "../platform.h"
#include "common/embedded_shaders.h"

namespace gfx {

constexpr int MAX_VTX = 4096;
constexpr size_t RING_BYTES = 8u << 20;
constexpr uint32_t MAP_BYTES = GX2_COMP_MAP(GX2_SQ_SEL_R, GX2_SQ_SEL_G, GX2_SQ_SEL_B, GX2_SQ_SEL_A);
constexpr uint32_t MAP_WORDS = GX2_COMP_MAP(GX2_SQ_SEL_A, GX2_SQ_SEL_B, GX2_SQ_SEL_G, GX2_SQ_SEL_R);
constexpr GX2SurfaceFormat COLOR_FORMAT = GX2_SURFACE_FORMAT_UNORM_R8_G8_B8_A8;
constexpr uint32_t MASK_RGBA = GX2_CHANNEL_MASK_RGBA;
constexpr Blend COPY{F_ONE, F_ZERO};

struct Texture {
    GX2Texture t;
    GX2ColorBuffer cb;
    GX2ColorBuffer rb;
    int w = 0;
    int h = 0;
    size_t bytes = 0;
    bool target = false;
    bool dirty = false;
    bool staged = false;
    uint32_t version = 0;
    uint32_t staging_version = 0;
};

struct Vtx {
    float x, y, u, v;
    uint32_t color;
};

enum Program { PROG_COLOR, PROG_TEXTURE, PROG_PRESENT, PROG_COUNT };

static const char* const PIXEL_NAMES[PROG_COUNT] = {"color_f", "texture_f", "present_f"};

static bool g_ready = false;
static GX2ContextState* g_ctx = nullptr;
static GX2VertexShader* g_vs = nullptr;
static GX2PixelShader* g_ps[PROG_COUNT] = {};
static GX2FetchShader g_fetch;
static uint8_t* g_fetch_prog = nullptr;
static GX2Sampler g_sampler[2];
static uint8_t* g_ring = nullptr;
static size_t g_ring_used = 0;
static bool g_gpu_busy = false;
static float g_present_size[8] = {(float)SCREEN_W, (float)SCREEN_H, 1.0f / SCREEN_W, 1.0f / SCREEN_H, 1.0f, 0.0f, 0.5f, 1.0f};

static Texture g_screen;
static Texture* g_cur = &g_screen;
static int g_sx0 = 0, g_sy0 = 0, g_sx1 = SCREEN_W, g_sy1 = SCREEN_H;
static uint32_t g_mask = MASK_RGBA;

static Vtx g_batch[MAX_VTX];
static int g_count = 0;
static bool g_quads = true;
static Texture* g_tex = nullptr;
static Blend g_blend;
static bool g_smooth = false;

static int g_applied_blend = -1;
static int g_applied_mask = -1;
static const GX2PixelShader* g_applied_ps = nullptr;
static bool g_applied_vs = false;
static std::vector<Texture*> g_garbage;

void* alloc(size_t bytes) { return memalign(64, bytes ? bytes : 64); }

void release(void* p) { std::free(p); }

static bool surface_alloc(GX2Surface& s, int w, int h, GX2SurfaceUse use, GX2TileMode tile) {
    std::memset(&s, 0, sizeof(s));
    s.dim = GX2_SURFACE_DIM_TEXTURE_2D;
    s.width = (uint32_t)w;
    s.height = (uint32_t)h;
    s.depth = 1;
    s.mipLevels = 1;
    s.format = COLOR_FORMAT;
    s.aa = GX2_AA_MODE1X;
    s.use = use;
    s.tileMode = tile;
    GX2CalcSurfaceSizeAndAlignment(&s);
    s.image = memalign(std::max<uint32_t>(s.alignment, 64), s.imageSize);
    return s.image != nullptr;
}

static void surface_free(GX2Surface& s) {
    std::free(s.image);
    s.image = nullptr;
}

static bool texture_alloc(Texture* t, int w, int h, bool words, bool target) {
    GX2SurfaceUse use = target ? (GX2SurfaceUse)(GX2_SURFACE_USE_TEXTURE | GX2_SURFACE_USE_COLOR_BUFFER) : GX2_SURFACE_USE_TEXTURE;
    if (!surface_alloc(t->t.surface, w, h, use, target ? GX2_TILE_MODE_DEFAULT : GX2_TILE_MODE_LINEAR_ALIGNED)) return false;
    t->t.viewFirstMip = 0;
    t->t.viewNumMips = 1;
    t->t.viewFirstSlice = 0;
    t->t.viewNumSlices = 1;
    t->t.compMap = words ? MAP_WORDS : MAP_BYTES;
    GX2InitTextureRegs(&t->t);
    t->w = w;
    t->h = h;
    t->bytes = t->t.surface.imageSize;
    t->target = target;
    if (target) {
        std::memset(t->t.surface.image, 0, t->t.surface.imageSize);
        GX2Invalidate((GX2InvalidateMode)(GX2_INVALIDATE_MODE_CPU_TEXTURE | GX2_INVALIDATE_MODE_COLOR_BUFFER), t->t.surface.image, t->t.surface.imageSize);
        t->cb.surface = t->t.surface;
        t->cb.viewNumSlices = 1;
        GX2InitColorBufferRegs(&t->cb);
    }
    return true;
}

static uint32_t* row_of(const Texture* t, int y) { return (uint32_t*)t->t.surface.image + (size_t)y * t->t.surface.pitch; }

static void upload(Texture* t) { GX2Invalidate(GX2_INVALIDATE_MODE_CPU_TEXTURE, t->t.surface.image, t->t.surface.imageSize); }

static void collect_garbage() {
    for (Texture* t : g_garbage) {
        if (t->staged) surface_free(t->rb.surface);
        surface_free(t->t.surface);
        delete t;
    }
    g_garbage.clear();
}

static void wait_gpu() {
    if (!g_gpu_busy) return;
    GX2DrawDone();
    g_gpu_busy = false;
}

static int bpp_of(Format f) {
    switch (f) {
        case Format::RGBA8888: return 4;
        case Format::T8: return 1;
        default: return 2;
    }
}

static uint32_t expand(Format f, const uint8_t* p, const uint32_t* pal) {
    switch (f) {
        case Format::RGBA8888: return rgba(p[0], p[1], p[2], p[3]);
        case Format::T8: return pal ? pal[p[0]] : 0;
        case Format::T16: break;
        case Format::RGBA4444: {
            int v = p[0] | (p[1] << 8);
            return rgba((v & 15) * 17, ((v >> 4) & 15) * 17, ((v >> 8) & 15) * 17, ((v >> 12) & 15) * 17);
        }
        case Format::RGB565: {
            int v = p[0] | (p[1] << 8);
            return rgba((v & 31) * 255 / 31, ((v >> 5) & 63) * 255 / 63, ((v >> 11) & 31) * 255 / 31, 255);
        }
        case Format::RGBA5551: {
            int v = p[0] | (p[1] << 8);
            return rgba((v & 31) * 255 / 31, ((v >> 5) & 31) * 255 / 31, ((v >> 10) & 31) * 255 / 31, (v >> 15) ? 255 : 0);
        }
    }
    return 0;
}

Texture* texture_create(int w, int h, int stride, int, Format fmt, void* pixels, uint32_t* palette) {
    Texture* t = new Texture();
    bool bytes = fmt == Format::RGBA8888;
    if (!g_ready || !texture_alloc(t, w, h, !bytes, false)) {
        plat::log("gfx: out of memory for a %dx%d texture", w, h);
        release(pixels);
        release(palette);
        delete t;
        return nullptr;
    }
    const uint8_t* src = (const uint8_t*)pixels;
    if (bytes) {
        for (int y = 0; y < h; y++) std::memcpy(row_of(t, y), src + (size_t)y * stride * 4, (size_t)w * 4);
    } else {
        int bpp = bpp_of(fmt);
        for (int y = 0; y < h; y++) {
            uint32_t* row = row_of(t, y);
            for (int x = 0; x < w; x++) row[x] = expand(fmt, src + ((size_t)y * stride + x) * bpp, palette);
        }
    }
    upload(t);
    release(pixels);
    release(palette);
    return t;
}

Texture* texture_rgba(int w, int h, const uint32_t* px) {
    Texture* t = new Texture();
    if (!g_ready || !texture_alloc(t, std::max(1, w), std::max(1, h), true, false)) {
        plat::log("gfx: out of memory for a %dx%d texture", w, h);
        delete t;
        return nullptr;
    }
    if (w > 0 && h > 0) {
        for (int y = 0; y < h; y++) std::memcpy(row_of(t, y), px + (size_t)y * w, (size_t)w * 4);
    } else {
        row_of(t, 0)[0] = 0;
    }
    upload(t);
    return t;
}

Texture* target_create(int w, int h) {
    Texture* t = new Texture();
    if (!g_ready || !texture_alloc(t, std::max(1, w), std::max(1, h), false, true)) {
        plat::log("gfx: out of memory for a %dx%d target", w, h);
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

static bool setup_programs() {
    const EmbeddedShader* vs = embedded_shader("sprite_v");
    if (!vs || !(g_vs = WHBGfxLoadGFDVertexShader(0, vs->data))) return false;
    for (int p = 0; p < PROG_COUNT; p++) {
        const EmbeddedShader* ps = embedded_shader(PIXEL_NAMES[p]);
        if (!ps || !(g_ps[p] = WHBGfxLoadGFDPixelShader(0, ps->data))) return false;
    }
    const uint32_t vec2 = GX2_SEL_MASK(GX2_SQ_SEL_X, GX2_SQ_SEL_Y, GX2_SQ_SEL_0, GX2_SQ_SEL_1);
    const uint32_t vec4 = GX2_SEL_MASK(GX2_SQ_SEL_X, GX2_SQ_SEL_Y, GX2_SQ_SEL_Z, GX2_SQ_SEL_W);
    GX2AttribStream attribs[3] = {
        {0, 0, offsetof(Vtx, x), GX2_ATTRIB_FORMAT_FLOAT_32_32, GX2_ATTRIB_INDEX_PER_VERTEX, 0, vec2, GX2_ENDIAN_SWAP_DEFAULT},
        {1, 0, offsetof(Vtx, u), GX2_ATTRIB_FORMAT_FLOAT_32_32, GX2_ATTRIB_INDEX_PER_VERTEX, 0, vec2, GX2_ENDIAN_SWAP_DEFAULT},
        {2, 0, offsetof(Vtx, color), GX2_ATTRIB_FORMAT_UNORM_8_8_8_8, GX2_ATTRIB_INDEX_PER_VERTEX, 0, vec4, GX2_ENDIAN_SWAP_8_IN_32},
    };
    uint32_t size = GX2CalcFetchShaderSizeEx(3, GX2_FETCH_SHADER_TESSELLATION_NONE, GX2_TESSELLATION_MODE_DISCRETE);
    g_fetch_prog = (uint8_t*)memalign(GX2_SHADER_PROGRAM_ALIGNMENT, size);
    if (!g_fetch_prog) return false;
    GX2InitFetchShaderEx(&g_fetch, g_fetch_prog, 3, attribs, GX2_FETCH_SHADER_TESSELLATION_NONE, GX2_TESSELLATION_MODE_DISCRETE);
    GX2Invalidate(GX2_INVALIDATE_MODE_CPU_SHADER, g_fetch_prog, size);
    return true;
}

static void forget_state() {
    g_applied_blend = -1;
    g_applied_mask = -1;
    g_applied_ps = nullptr;
    g_applied_vs = false;
}

static bool scissor_empty() { return g_sx1 <= g_sx0 || g_sy1 <= g_sy0; }

static void scissor_now() {
    if (!scissor_empty()) GX2SetScissor((uint32_t)g_sx0, (uint32_t)g_sy0, (uint32_t)(g_sx1 - g_sx0), (uint32_t)(g_sy1 - g_sy0));
}

static void bind_target(Texture* t) {
    GX2SetColorBuffer(&t->cb, GX2_RENDER_TARGET_0);
    GX2SetViewport(0.0f, 0.0f, (float)t->w, (float)t->h, 0.0f, 1.0f);
    scissor_now();
}

static void base_state() {
    GX2SetShaderMode(GX2_SHADER_MODE_UNIFORM_REGISTER);
    GX2SetCullOnlyControl(GX2_FRONT_FACE_CCW, FALSE, FALSE);
    GX2SetDepthOnlyControl(FALSE, FALSE, GX2_COMPARE_FUNC_ALWAYS);
    GX2SetAlphaTest(FALSE, GX2_COMPARE_FUNC_ALWAYS, 0.0f);
    GX2SetColorControl(GX2_LOGIC_OP_COPY, 1, FALSE, TRUE);
    forget_state();
}

static void restore_context() {
    GX2SetContextState(g_ctx);
    base_state();
    bind_target(g_cur);
}

void init() {
    if (!WHBGfxInit()) {
        plat::log("gfx: WHBGfxInit failed");
        return;
    }
    g_ctx = (GX2ContextState*)memalign(GX2_CONTEXT_STATE_ALIGNMENT, sizeof(GX2ContextState));
    if (!g_ctx) {
        plat::log("gfx: out of memory for the context state");
        return;
    }
    GX2SetupContextStateEx(g_ctx, TRUE);
    GX2SetContextState(g_ctx);
    if (!setup_programs()) {
        plat::log("gfx: shader setup failed");
        return;
    }
    GX2InitSampler(&g_sampler[0], GX2_TEX_CLAMP_MODE_CLAMP, GX2_TEX_XY_FILTER_MODE_POINT);
    GX2InitSampler(&g_sampler[1], GX2_TEX_CLAMP_MODE_CLAMP, GX2_TEX_XY_FILTER_MODE_LINEAR);
    g_ring = (uint8_t*)memalign(GX2_VERTEX_BUFFER_ALIGNMENT, RING_BYTES);
    if (!g_ring || !texture_alloc(&g_screen, SCREEN_W, SCREEN_H, false, true)) {
        plat::log("gfx: out of memory for the vertex ring and screen");
        return;
    }
    g_cur = &g_screen;
    reset_scissor();
    restore_context();
    g_ready = true;
}

static GX2BlendMode blend_mode(uint8_t f) {
    switch (f) {
        case F_ZERO: return GX2_BLEND_MODE_ZERO;
        case F_ONE: return GX2_BLEND_MODE_ONE;
        case F_SRC_COLOR: return GX2_BLEND_MODE_SRC_COLOR;
        case F_INV_SRC_COLOR: return GX2_BLEND_MODE_INV_SRC_COLOR;
        case F_SRC_ALPHA: return GX2_BLEND_MODE_SRC_ALPHA;
        case F_INV_SRC_ALPHA: return GX2_BLEND_MODE_INV_SRC_ALPHA;
        case F_DST_ALPHA: return GX2_BLEND_MODE_DST_ALPHA;
        case F_INV_DST_ALPHA: return GX2_BLEND_MODE_INV_DST_ALPHA;
        case F_DST_COLOR: return GX2_BLEND_MODE_DST_COLOR;
        case F_INV_DST_COLOR: return GX2_BLEND_MODE_INV_DST_COLOR;
        case F_SRC_ALPHA_SAT: return GX2_BLEND_MODE_SRC_ALPHA_SAT;
    }
    return GX2_BLEND_MODE_ONE;
}

static void apply_blend(Blend b) {
    int key = (b.src << 8) | b.dst;
    if (key == g_applied_blend) return;
    g_applied_blend = key;
    GX2BlendMode src = blend_mode(b.src), dst = blend_mode(b.dst);
    GX2SetBlendControl(GX2_RENDER_TARGET_0, src, dst, GX2_BLEND_COMBINE_MODE_ADD, TRUE, src, dst, GX2_BLEND_COMBINE_MODE_ADD);
}

static void apply_mask(uint32_t mask) {
    if ((int)mask == g_applied_mask) return;
    g_applied_mask = (int)mask;
    GX2SetTargetChannelMasks((GX2ChannelMask)mask, (GX2ChannelMask)0, (GX2ChannelMask)0, (GX2ChannelMask)0, (GX2ChannelMask)0, (GX2ChannelMask)0,
                             (GX2ChannelMask)0, (GX2ChannelMask)0);
}

static void prepare_sample(Texture* t) {
    if (!t || !t->dirty) return;
    GX2Invalidate((GX2InvalidateMode)(GX2_INVALIDATE_MODE_COLOR_BUFFER | GX2_INVALIDATE_MODE_TEXTURE), t->t.surface.image, t->t.surface.imageSize);
    t->dirty = false;
}

static void emit(Program prog, Texture* tex, bool smooth, Blend blend, uint32_t mask, const Vtx* v, int n, bool quads, int w, int h) {
    if (n <= 0) return;
    prepare_sample(tex);
    size_t bytes = (size_t)n * sizeof(Vtx);
    size_t at = (g_ring_used + 63) & ~(size_t)63;
    if (at + bytes > RING_BYTES) {
        wait_gpu();
        at = 0;
    }
    g_ring_used = at + bytes;
    uint8_t* dst = g_ring + at;
    std::memcpy(dst, v, bytes);
    GX2Invalidate(GX2_INVALIDATE_MODE_CPU_ATTRIBUTE_BUFFER, dst, bytes);
    if (!g_applied_vs) {
        GX2SetFetchShader(&g_fetch);
        GX2SetVertexShader(g_vs);
        g_applied_vs = true;
    }
    if (g_applied_ps != g_ps[prog]) {
        GX2SetPixelShader(g_ps[prog]);
        g_applied_ps = g_ps[prog];
    }
    const float xf[4] = {2.0f / w, -2.0f / h, -1.0f, 1.0f};
    GX2SetVertexUniformReg(0, 4, xf);
    if (prog == PROG_PRESENT) GX2SetPixelUniformReg(0, 8, g_present_size);
    apply_blend(blend);
    apply_mask(mask);
    if (tex) {
        GX2SetPixelTexture(&tex->t, 0);
        GX2SetPixelSampler(&g_sampler[smooth ? 1 : 0], 0);
    }
    GX2SetAttribBuffer(0, bytes, sizeof(Vtx), dst);
    GX2DrawEx(quads ? GX2_PRIMITIVE_MODE_QUADS : GX2_PRIMITIVE_MODE_TRIANGLES, (uint32_t)n, 0, 1);
    g_gpu_busy = true;
}

static inline Vtx vtx(float x, float y, float u, float v, uint32_t c) { return Vtx{x, y, u, v, c}; }

static void rect(Vtx* q, float x0, float y0, float x1, float y1, float u0, float v0, float u1, float v1, uint32_t c) {
    q[0] = vtx(x0, y0, u0, v0, c);
    q[1] = vtx(x1, y0, u1, v0, c);
    q[2] = vtx(x1, y1, u1, v1, c);
    q[3] = vtx(x0, y1, u0, v1, c);
}

static void draw_now(Program prog, Texture* tex, Blend blend, bool smooth, uint32_t mask, const Vtx* v, int n, bool quads) {
    emit(prog, tex, smooth, blend, mask, v, n, quads, g_cur->w, g_cur->h);
    g_cur->dirty = true;
    g_cur->version++;
}

static void flush() {
    if (!g_count) return;
    int n = g_count;
    g_count = 0;
    if (!g_ready || scissor_empty()) return;
    draw_now(g_tex ? PROG_TEXTURE : PROG_COLOR, g_tex, g_blend, g_smooth, g_mask, g_batch, n, g_quads);
}

static void prepare(Texture* tex, Blend blend, bool smooth, bool quads, int verts) {
    if (g_count && (g_tex != tex || g_blend != blend || g_smooth != smooth || g_quads != quads || g_count + verts > MAX_VTX)) flush();
    g_tex = tex;
    g_blend = blend;
    g_smooth = smooth;
    g_quads = quads;
}

static void present_to(bool tv) {
    GX2ColorBuffer* cb = tv ? WHBGfxGetTVColourBuffer() : WHBGfxGetDRCColourBuffer();
    if (tv) WHBGfxBeginRenderTV();
    else WHBGfxBeginRenderDRC();
    WHBGfxClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    base_state();
    int dw = (int)cb->surface.width, dh = (int)cb->surface.height;
    float h = (float)dh, w = h * (4.0f / 3.0f);
    if (w > dw) {
        w = (float)dw;
        h = w * 0.75f;
    }
    float x0 = std::floor((dw - w) * 0.5f), y0 = std::floor((dh - h) * 0.5f);
    float scale = std::max(1.0f, h / SCREEN_H);
    g_present_size[4] = scale;
    g_present_size[5] = 0.5f - 0.5f / scale;
    GX2SetViewport(0.0f, 0.0f, (float)dw, (float)dh, 0.0f, 1.0f);
    GX2SetScissor(0, 0, (uint32_t)dw, (uint32_t)dh);
    Vtx q[4];
    rect(q, x0, y0, x0 + w, y0 + h, 0, 0, 1, 1, 0xFFFFFFFFu);
    emit(PROG_PRESENT, &g_screen, true, COPY, MASK_RGBA, q, 4, true, dw, dh);
    if (tv) WHBGfxFinishRenderTV();
    else WHBGfxFinishRenderDRC();
}

void shutdown() {
    if (!g_ready) return;
    flush();
    wait_gpu();
    g_ready = false;
}

void begin_frame() {
    set_target(nullptr);
    clear(0xFF000000u);
}

void end_frame() {
    if (!g_ready) return;
    flush();
    WHBGfxBeginRender();
    present_to(true);
    present_to(false);
    WHBGfxFinishRender();
    g_gpu_busy = false;
    g_ring_used = 0;
    collect_garbage();
    restore_context();
}

const uint32_t* framebuffer() { return nullptr; }

static const uint8_t* staged(Texture* t) {
    GX2Surface& s = t->rb.surface;
    if (!t->staged) {
        if (!surface_alloc(s, t->w, t->h, (GX2SurfaceUse)(GX2_SURFACE_USE_TEXTURE | GX2_SURFACE_USE_COLOR_BUFFER), GX2_TILE_MODE_LINEAR_ALIGNED)) return nullptr;
        t->rb.viewNumSlices = 1;
        GX2InitColorBufferRegs(&t->rb);
        t->staged = true;
        t->staging_version = t->version - 1;
    }
    if (t->staging_version != t->version) {
        GX2SetColorBuffer(&t->rb, GX2_RENDER_TARGET_0);
        GX2SetViewport(0.0f, 0.0f, (float)t->w, (float)t->h, 0.0f, 1.0f);
        GX2SetScissor(0, 0, (uint32_t)t->w, (uint32_t)t->h);
        Vtx q[4];
        rect(q, 0, 0, (float)t->w, (float)t->h, 0, 0, 1, 1, 0xFFFFFFFFu);
        emit(PROG_TEXTURE, t, false, COPY, MASK_RGBA, q, 4, true, t->w, t->h);
        GX2Invalidate(GX2_INVALIDATE_MODE_COLOR_BUFFER, s.image, s.imageSize);
        GX2DrawDone();
        g_gpu_busy = false;
        DCInvalidateRange(s.image, s.imageSize);
        bind_target(g_cur);
        t->staging_version = t->version;
    }
    return (const uint8_t*)s.image;
}

bool read_pixels(Texture* target, int x, int y, int w, int h, uint32_t* out) {
    Texture* t = target ? target : &g_screen;
    if (!g_ready || !t->target) return false;
    flush();
    const uint8_t* px = staged(t);
    if (!px) return false;
    size_t pitch = t->rb.surface.pitch;
    for (int j = 0; j < h; j++) {
        for (int i = 0; i < w; i++) {
            int sx = x + i, sy = y + j;
            uint32_t c = 0;
            if (sx >= 0 && sy >= 0 && sx < t->w && sy < t->h) {
                const uint8_t* p = px + ((size_t)sy * pitch + sx) * 4;
                c = rgba(p[0], p[1], p[2], p[3]);
            }
            out[(size_t)j * w + i] = c;
        }
    }
    return true;
}

void set_target(Texture* t) {
    flush();
    g_cur = t ? t : &g_screen;
    g_sx0 = 0;
    g_sy0 = 0;
    g_sx1 = g_cur->w;
    g_sy1 = g_cur->h;
    if (g_ready) bind_target(g_cur);
}

Texture* current_target() { return g_cur == &g_screen ? nullptr : g_cur; }

void clear(uint32_t color) {
    flush();
    if (!g_ready || scissor_empty()) return;
    Vtx q[4];
    rect(q, (float)g_sx0, (float)g_sy0, (float)g_sx1, (float)g_sy1, 0, 0, 0, 0, color);
    draw_now(PROG_COLOR, nullptr, COPY, false, MASK_RGBA, q, 4, true);
}

void set_scissor(int x, int y, int w, int h) {
    flush();
    g_sx0 = std::clamp(x, 0, g_cur->w);
    g_sy0 = std::clamp(y, 0, g_cur->h);
    g_sx1 = std::clamp(x + w, g_sx0, g_cur->w);
    g_sy1 = std::clamp(y + h, g_sy0, g_cur->h);
    if (g_ready) scissor_now();
}

void reset_scissor() {
    flush();
    g_sx0 = 0;
    g_sy0 = 0;
    g_sx1 = g_cur->w;
    g_sy1 = g_cur->h;
    if (g_ready) scissor_now();
}

void set_mask(bool r, bool g, bool b, bool a) {
    flush();
    g_mask = (r ? GX2_CHANNEL_MASK_R : 0) | (g ? GX2_CHANNEL_MASK_G : 0) | (b ? GX2_CHANNEL_MASK_B : 0) | (a ? GX2_CHANNEL_MASK_A : 0);
}

static inline float nu(const Texture* t, float u) { return t ? u / (float)t->w : 0.0f; }
static inline float nv(const Texture* t, float v) { return t ? v / (float)t->h : 0.0f; }

void quad(Texture* tex, float u0, float v0, float u1, float v1, float x0, float y0, float x1, float y1, uint32_t color, Blend blend, bool smooth) {
    if (tex && tex == g_cur) return;
    prepare(tex, blend, smooth, true, 4);
    rect(&g_batch[g_count], x0, y0, x1, y1, nu(tex, u0), nv(tex, v0), nu(tex, u1), nv(tex, v1), color);
    g_count += 4;
}

void draw(Texture* tex, const Vertex* v, int count, Blend blend, bool smooth) {
    if (tex && tex == g_cur) return;
    count -= count % 3;
    for (int i = 0; i < count; i += 3) {
        prepare(tex, blend, smooth, false, 3);
        for (int k = 0; k < 3; k++) g_batch[g_count++] = vtx(v[i + k].x, v[i + k].y, nu(tex, v[i + k].u), nv(tex, v[i + k].v), v[i + k].color);
    }
}

}
