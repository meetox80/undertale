#include "../gfx.h"

#include <malloc.h>
#include <xenos/edram.h>
#include <xenos/xe.h>
#include <xenos/xenos.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "../platform.h"
#include "common/embedded_shaders.h"

extern "C" {
void Xe_pSetState(struct XenosDevice* xe);
void Xe_pStuff(struct XenosDevice* xe);
void Xe_pSetIndexOffset(struct XenosDevice* xe, int offset);
void Xe_pDrawNonIndexed(struct XenosDevice* xe, int num_points, int primtype);
void Xe_pSyncToDevice(struct XenosDevice* xe, volatile void* data, int len);
void Xe_pSyncFromDevice(struct XenosDevice* xe, volatile void* data, int len);
void Xe_pInvalidateGpuCache(struct XenosDevice* xe, int base, int size);
}

namespace gfx {

constexpr int MAX_VTX = 4096;
constexpr size_t RING_BYTES = 8u << 20;
constexpr size_t RING_SLACK = 8192;
constexpr int TEX_FORMAT = XE_FMT_8888 | XE_FMT_ARGB;
constexpr int FB_FORMAT = XE_FMT_8888 | XE_FMT_BGRA;
constexpr int EDRAM_TILES = 2048;
constexpr int TILE_W = 80;
constexpr int TILE_H = 16;
constexpr int KICK_DWORDS = 0x8000;
constexpr int SYNC_WPTR = 0x70000;
constexpr u32 MASK_ALL = 15;
constexpr uint64_t FLIP_GUARD_US = 4000;
constexpr u32 REG_COHER_DEST_BASE_1 = 0x2007;
constexpr u32 REG_SCREEN_SCISSOR_TL = 0x200e;
constexpr u32 REG_COLOR_MASK = 0x2104;

struct Texture {
    XenosSurface s;
    int w = 0;
    int h = 0;
    size_t bytes = 0;
    bool target = false;
    bool dirty = false;
    bool stale = true;
    uint32_t read = 0;
};

struct Vtx {
    float x, y, u, v;
    uint32_t color;
    float e[4];
};

enum Program { PROG_COLOR, PROG_TEXTURE, PROG_PRESENT, PROG_COUNT };

static const char* const PIXEL_NAMES[PROG_COUNT] = {"color_f", "texture_f", "present_f"};

static const XenosVBFFormat VBF = {4,
                                   {{XE_USAGE_POSITION, 0, XE_TYPE_FLOAT2},
                                    {XE_USAGE_TEXCOORD, 0, XE_TYPE_FLOAT2},
                                    {XE_USAGE_COLOR, 0, XE_TYPE_UBYTE4},
                                    {XE_USAGE_TEXCOORD, 1, XE_TYPE_FLOAT4}}};

static XenosDevice g_device;
static XenosDevice* g_xe = nullptr;
static bool g_ready = false;
static XenosShader* g_vs = nullptr;
static XenosShader* g_ps[PROG_COUNT] = {};
static XenosVertexBuffer* g_vb = nullptr;
static size_t g_ring_used = 0;
static float g_ps_consts[5][4];

static Texture g_screen;
static Texture* g_cur = &g_screen;
static XenosSurface g_fb[2];
static int g_back = 0;
static int g_display_w = 0, g_display_h = 0;
static float g_display_aspect = 4.0f / 3.0f;
static bool g_overscan = false;
static int g_band_h = 0, g_band_pitch = 0, g_band_depth = 0;
static uint64_t g_last_flip = 0;

static uint32_t g_serial = 0;
static uint32_t g_synced_serial = 0;
static uint32_t g_sync_id = 1;

static Vtx g_batch[MAX_VTX];
static int g_count = 0;
static bool g_quads = true;
static Texture* g_tex = nullptr;
static Blend g_blend = NORMAL;
static bool g_smooth = false;
static int g_applied_blend[4] = {-1, -1, -1, -1};
static u32 g_mask = MASK_ALL;
static int g_sx0 = 0, g_sy0 = 0, g_sx1 = SCREEN_W, g_sy1 = SCREEN_H;
static std::vector<Texture*> g_garbage;

void* alloc(size_t bytes) { return memalign(64, bytes ? bytes : 64); }

void release(void* p) { std::free(p); }

static inline uint32_t to_argb(uint32_t c) { return ((c >> 24) << 24) | ((c & 255) << 16) | (((c >> 8) & 255) << 8) | ((c >> 16) & 255); }

static inline uint32_t from_argb(uint32_t v) { return rgba((int)((v >> 16) & 255), (int)((v >> 8) & 255), (int)(v & 255), (int)(v >> 24)); }

static inline size_t tiled_texel(int x, int y, int pitch) {
    return (size_t)((((y >> 5) * 32 * pitch + ((x >> 5) << 10) + (x & 3) + ((y & 1) << 2) + (((x & 31) >> 2) << 3) + (((y & 31) >> 1) << 6)) ^
                     ((y & 8) << 2)));
}

static inline void put(u32 v) { ((volatile u32*)g_xe->rb_secondary)[g_xe->rb_secondary_wptr++] = v; }

static void write_reg(u32 reg, u32 v) {
    put(reg);
    put(v);
}

static int tiles_per_line(int w) { return ((w + TILE_W - 1) / TILE_W + 1) & ~1; }
static int tile_rows(int h) { return (h + TILE_H - 1) / TILE_H; }

static size_t surface_bytes(const XenosSurface& s) { return (size_t)s.wpitch * (size_t)s.hpitch; }

static bool surface_alloc(XenosSurface& s, int w, int h, int format, bool tiled) {
    std::memset(&s, 0, sizeof(s));
    s.width = w;
    s.height = h;
    s.wpitch = (w * 4 + 127) & ~127;
    s.hpitch = (h + 31) & ~31;
    s.tiled = tiled ? 1 : 0;
    s.format = format;
    s.bypp = 4;
    s.u_addressing = XE_TEXADDR_CLAMP;
    s.v_addressing = XE_TEXADDR_CLAMP;
    s.base = memalign(4096, surface_bytes(s));
    if (!s.base) return false;
    s.ptr = (u32)(uintptr_t)s.base & ~0x80000000u;
    return true;
}

static void surface_free(XenosSurface& s) {
    std::free(s.base);
    s.base = nullptr;
}

static void upload_range(const XenosSurface& s, size_t offset, size_t bytes) {
    Xe_pSyncToDevice(g_xe, (uint8_t*)s.base + offset, (int)bytes);
    size_t start = (s.ptr + offset) & ~(size_t)4095;
    size_t end = (s.ptr + offset + bytes + 4095) & ~(size_t)4095;
    Xe_pInvalidateGpuCache(g_xe, (int)start, (int)(end - start));
    g_serial++;
}

static void upload(const XenosSurface& s) { upload_range(s, 0, surface_bytes(s)); }

static void sync_gpu() {
    Xe_Sync(g_xe);
    g_ring_used = 0;
    g_synced_serial = g_serial;
    g_sync_id++;
}

static void submit(bool force) {
    if (!force && g_xe->rb_secondary_wptr - g_xe->last_wptr < KICK_DWORDS) return;
    if (g_xe->rb_secondary_wptr > SYNC_WPTR) {
        sync_gpu();
        return;
    }
    Xe_Execute(g_xe);
}

static void collect_garbage() {
    for (Texture* t : g_garbage) {
        if (g_tex == t) g_tex = nullptr;
        surface_free(t->s);
        delete t;
    }
    g_garbage.clear();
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
        case Format::RGBA8888: return (uint32_t)p[1] | ((uint32_t)p[2] << 8) | ((uint32_t)p[3] << 16) | ((uint32_t)p[0] << 24);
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

static uint32_t* row_of(const XenosSurface& s, int y) { return (uint32_t*)((uint8_t*)s.base + (size_t)y * s.wpitch); }

static void flush();

static Texture* new_texture(int w, int h, bool tiled) {
    Texture* t = new Texture();
    if (!g_ready || !surface_alloc(t->s, w, h, TEX_FORMAT, tiled)) {
        plat::log("gfx: out of memory for a %dx%d texture", w, h);
        delete t;
        return nullptr;
    }
    t->w = w;
    t->h = h;
    t->bytes = surface_bytes(t->s);
    return t;
}

Texture* texture_create(int w, int h, int stride, int rows, Format fmt, void* pixels, uint32_t* palette) {
    (void)rows;
    Texture* t = new_texture(w, h, false);
    if (t) {
        const uint8_t* src = (const uint8_t*)pixels;
        if (fmt == Format::RGBA8888) {
            for (int y = 0; y < h; y++) std::memcpy(row_of(t->s, y), src + (size_t)y * stride * 4, (size_t)w * 4);
        } else {
            int bpp = bpp_of(fmt);
            for (int y = 0; y < h; y++) {
                uint32_t* row = row_of(t->s, y);
                for (int x = 0; x < w; x++) row[x] = to_argb(expand(fmt, src + ((size_t)y * stride + x) * bpp, palette));
            }
        }
        upload_range(t->s, 0, (size_t)h * t->s.wpitch);
    }
    release(pixels);
    release(palette);
    return t;
}

Texture* texture_rgba(int w, int h, const uint32_t* px) {
    Texture* t = new_texture(std::max(1, w), std::max(1, h), false);
    if (!t) return nullptr;
    std::memset(t->s.base, 0, t->bytes);
    for (int y = 0; y < h; y++) {
        uint32_t* row = row_of(t->s, y);
        for (int x = 0; x < w; x++) row[x] = to_argb(px[(size_t)y * w + x]);
    }
    upload(t->s);
    return t;
}

static bool fits_edram(int w, int h) { return 2 * tiles_per_line(w) * tile_rows(h) <= EDRAM_TILES; }

static bool make_target(Texture* t, int w, int h) {
    if (!surface_alloc(t->s, w, h, TEX_FORMAT, true)) return false;
    t->w = w;
    t->h = h;
    t->bytes = surface_bytes(t->s);
    t->target = true;
    t->dirty = false;
    t->stale = true;
    return true;
}

Texture* target_create(int w, int h) {
    w = std::max(1, w);
    h = std::max(1, h);
    if (!g_ready || !fits_edram(w, h)) {
        plat::log("gfx: a %dx%d target does not fit in edram", w, h);
        return nullptr;
    }
    Texture* t = new Texture();
    if (!make_target(t, w, h)) {
        plat::log("gfx: out of memory for a %dx%d target", w, h);
        delete t;
        return nullptr;
    }
    std::memset(t->s.base, 0, t->bytes);
    upload(t->s);
    return t;
}

void texture_destroy(Texture* t) {
    if (!t || t == &g_screen) return;
    if (g_tex == t) flush();
    if (g_cur == t) {
        t->dirty = false;
        set_target(nullptr);
    }
    g_garbage.push_back(t);
}

size_t texture_bytes(const Texture* t) { return t ? t->bytes : 0; }
int texture_width(const Texture* t) { return t ? t->w : 0; }
int texture_height(const Texture* t) { return t ? t->h : 0; }
bool texture_lost(const Texture*) { return false; }

static XenosShader* load_shader(const char* name, bool vertex) {
    const EmbeddedShader* e = embedded_shader(name);
    if (!e) return nullptr;
    XenosShader* sh = Xe_LoadShaderFromMemory(g_xe, (void*)e->data);
    if (!sh) return nullptr;
    Xe_InstantiateShader(g_xe, sh, 0);
    if (vertex) Xe_ShaderApplyVFetchPatches(g_xe, sh, 0, &VBF);
    return sh;
}

static bool setup_programs() {
    g_vs = load_shader("sprite_v", true);
    if (!g_vs) return false;
    for (int p = 0; p < PROG_COUNT; p++) {
        g_ps[p] = load_shader(PIXEL_NAMES[p], false);
        if (!g_ps[p]) return false;
    }
    return true;
}

static void use_layout(int w, int h, int pitch, int color_base, int depth_base, XenosSurface* rt) {
    g_xe->rt = rt;
    g_xe->vp_xres = w;
    g_xe->vp_yres = h;
    g_xe->msaa_samples = 0;
    g_xe->edram_colorformat = 0;
    g_xe->edram_pitch = pitch;
    g_xe->edram_hizpitch = pitch;
    g_xe->edram_color0base = color_base;
    g_xe->edram_depthbase = depth_base;
    g_xe->dirty |= DIRTY_MISC;
}

static void use_target(Texture* t) {
    int tpl = tiles_per_line(t->w);
    use_layout(t->w, t->h, tpl * TILE_W, 0, tpl * tile_rows(t->h), &t->s);
}

static bool scissor_empty() { return g_sx1 <= g_sx0 || g_sy1 <= g_sy0; }

static void apply_scissor() {
    if (!scissor_empty()) Xe_SetScissor(g_xe, 1, g_sx0, g_sy0, g_sx1, g_sy1);
}

static void after_resolve() {
    g_xe->alu_dirty = ~0u;
    g_xe->fetch_dirty = ~0u;
    g_xe->dirty = ~0;
    std::fill(g_applied_blend, g_applied_blend + 4, -1);
    g_serial++;
}

static void resolve_target(Texture* t) {
    if (!t->dirty) return;
    use_target(t);
    Xe_ResolveInto(g_xe, &t->s, XE_SOURCE_COLOR, 0);
    after_resolve();
    t->dirty = false;
    use_target(g_cur);
    apply_scissor();
    submit(false);
}

static void choose_display() {
    XenosSurface* def = Xe_GetFramebufferSurface(g_xe);
    g_display_w = def->width;
    g_display_h = def->height;
    g_display_aspect = g_display_h <= 576 ? 4.0f / 3.0f : (float)g_display_w / (float)g_display_h;
    g_overscan = xenos_is_overscan() != 0;
    int tpl = tiles_per_line(g_display_w);
    int band = (EDRAM_TILES / (2 * tpl)) * TILE_H;
    band &= ~31;
    g_band_h = std::min(band, g_display_h);
    g_band_pitch = tpl * TILE_W;
    g_band_depth = tpl * tile_rows(g_band_h);
}

static void set_ps_const(int index, float x, float y, float z, float w) {
    g_ps_consts[index][0] = x;
    g_ps_consts[index][1] = y;
    g_ps_consts[index][2] = z;
    g_ps_consts[index][3] = w;
    Xe_SetPixelShaderConstantF(g_xe, index, g_ps_consts[index], 1);
}

void init() {
    xenos_init(VIDEO_MODE_AUTO);
    g_xe = &g_device;
    Xe_Init(g_xe);
    Xe_SetRenderTarget(g_xe, Xe_GetFramebufferSurface(g_xe));
    choose_display();
    if (!setup_programs()) {
        plat::log("gfx: shader setup failed");
        return;
    }
    g_vb = Xe_CreateVertexBuffer(g_xe, (int)(RING_BYTES + RING_SLACK));
    for (int i = 0; i < 2; i++) {
        if (!surface_alloc(g_fb[i], g_display_w, g_display_h, FB_FORMAT, true)) {
            plat::log("gfx: out of memory for the display");
            return;
        }
        std::memset(g_fb[i].base, 0, surface_bytes(g_fb[i]));
        Xe_pSyncToDevice(g_xe, g_fb[i].base, (int)surface_bytes(g_fb[i]));
    }
    if (!make_target(&g_screen, SCREEN_W, SCREEN_H)) {
        plat::log("gfx: out of memory for the screen");
        return;
    }
    uint32_t* p = (uint32_t*)g_screen.s.base;
    size_t n = g_screen.bytes / 4;
    for (size_t i = 0; i < n; i++) p[i] = 0xFF000000u;
    upload(g_screen.s);
    edram_init(g_xe);
    Xe_InvalidateState(g_xe);
    Xe_SetZEnable(g_xe, 0);
    Xe_SetZWrite(g_xe, 0);
    Xe_SetCullMode(g_xe, XE_CULL_NONE);
    Xe_SetStencilEnable(g_xe, 0);
    set_ps_const(3, (float)SCREEN_W, (float)SCREEN_H, 1.0f / SCREEN_W, 1.0f / SCREEN_H);
    set_ps_const(4, 1.0f, 0.0f, 0.5f, 1.0f);
    put(0x00010000 | REG_SCREEN_SCISSOR_TL);
    put(0);
    put(8192u | (8192u << 16));
    g_cur = &g_screen;
    use_target(g_cur);
    Xe_SetScissor(g_xe, 1, 0, 0, SCREEN_W, SCREEN_H);
    sync_gpu();
    while (!Xe_IsVBlank(g_xe)) {
    }
    Xe_SetFrameBufferSurface(g_xe, &g_fb[0]);
    g_last_flip = plat::time_us();
    g_back = 1;
    g_ready = true;
    reset_scissor();
}

static int factor(uint8_t f, bool alpha) {
    switch (f) {
        case F_ZERO: return XE_BLEND_ZERO;
        case F_ONE: return XE_BLEND_ONE;
        case F_SRC_COLOR: return XE_BLEND_SRCCOLOR;
        case F_INV_SRC_COLOR: return XE_BLEND_INVSRCCOLOR;
        case F_SRC_ALPHA: return XE_BLEND_SRCALPHA;
        case F_INV_SRC_ALPHA: return XE_BLEND_INVSRCALPHA;
        case F_DST_ALPHA: return XE_BLEND_DESTALPHA;
        case F_INV_DST_ALPHA: return XE_BLEND_INVDESTALPHA;
        case F_DST_COLOR: return XE_BLEND_DESTCOLOR;
        case F_INV_DST_COLOR: return XE_BLEND_INVDESTCOLOR;
        case F_SRC_ALPHA_SAT: return alpha ? XE_BLEND_ONE : XE_BLEND_SRCALPHASAT;
    }
    return XE_BLEND_ONE;
}

static void apply_blend(bool blending, Blend b) {
    int f[4] = {XE_BLEND_ONE, XE_BLEND_ZERO, XE_BLEND_ONE, XE_BLEND_ZERO};
    if (blending) {
        f[0] = factor(b.src, false);
        f[1] = factor(b.dst, false);
        f[2] = factor(b.src, true);
        f[3] = factor(b.dst, true);
    }
    if (std::equal(f, f + 4, g_applied_blend)) return;
    std::copy(f, f + 4, g_applied_blend);
    Xe_SetBlendControl(g_xe, f[0], XE_BLENDOP_ADD, f[1], f[2], XE_BLENDOP_ADD, f[3]);
}

static void set_fetch(int slot, const XenosSurface& s, bool smooth) {
    u32* d = g_xe->fetch_constants + slot * 6;
    u32 addr = XE_TEXADDR_CLAMP;
    u32 filter = smooth ? 1 : 0;
    d[0] = 2u | (addr << 10) | (addr << 13) | ((u32)(s.wpitch / 128) << 22) | ((u32)s.tiled << 31);
    d[1] = s.ptr | (u32)s.format;
    d[2] = ((u32)(s.height - 1) << 13) | (u32)(s.width - 1);
    d[3] = 0xc14u | (filter << 19) | (filter << 21) | (2u << 23);
    d[4] = 0;
    d[5] = 0x200u;
    Xe_DirtyFetch(g_xe, slot * 3, 3);
}

static void emit(Program prog, const Texture* tex, bool smooth, bool blending, Blend blend, u32 mask, const Vtx* v, int n, bool quads, int w, int h, int y0,
                 bool mark) {
    if (n <= 0) return;
    size_t bytes = (size_t)n * sizeof(Vtx);
    size_t at = (g_ring_used + 31) & ~(size_t)31;
    if (at + bytes > RING_BYTES) {
        sync_gpu();
        at = 0;
    }
    g_ring_used = at + bytes;
    void* dst = Xe_VB_Lock(g_xe, g_vb, (int)at, (int)bytes, XE_LOCK_WRITE);
    std::memcpy(dst, v, bytes);
    Xe_VB_Unlock(g_xe, g_vb);
    Xe_SetStreamSource(g_xe, 0, g_vb, (int)at, (int)sizeof(Vtx));
    Xe_SetShader(g_xe, SHADER_TYPE_VERTEX, g_vs, 0);
    Xe_SetShader(g_xe, SHADER_TYPE_PIXEL, g_ps[prog], 0);
    const float xf[8] = {2.0f / w, -2.0f / h, 1.0f, 1.0f, -1.0f - 1.0f / w, 1.0f + (2.0f * y0 + 1.0f) / h, 0.0f, 0.0f};
    Xe_SetVertexShaderConstantF(g_xe, 0, xf, 2);
    apply_blend(blending, blend);
    if (tex) set_fetch(0, tex->s, smooth);
    Xe_pStuff(g_xe);
    Xe_pSetState(g_xe);
    write_reg(REG_COHER_DEST_BASE_1, 0);
    write_reg(REG_COLOR_MASK, mask);
    Xe_pSetIndexOffset(g_xe, 0);
    Xe_pDrawNonIndexed(g_xe, n, quads ? XE_PRIMTYPE_QUADLIST : XE_PRIMTYPE_TRIANGLELIST);
    g_serial++;
    if (mark) g_cur->dirty = true;
    submit(false);
}

static inline Vtx vtx(float x, float y, float u, float v, uint32_t c) {
    Vtx o;
    o.x = x;
    o.y = y;
    o.u = u;
    o.v = v;
    o.color = c;
    o.e[0] = o.e[1] = o.e[2] = o.e[3] = 0.0f;
    return o;
}

static void full_quad(Vtx q[4], float w, float h, uint32_t color) {
    q[0] = vtx(0, 0, 0, 0, color);
    q[1] = vtx(w, 0, 1, 0, color);
    q[2] = vtx(w, h, 1, 1, color);
    q[3] = vtx(0, h, 0, 1, color);
}

static void restore_target() {
    if (!g_cur->stale) return;
    g_cur->stale = false;
    Vtx q[4];
    full_quad(q, (float)g_cur->w, (float)g_cur->h, 0xFFFFFFFFu);
    Xe_SetScissor(g_xe, 1, 0, 0, g_cur->w, g_cur->h);
    emit(PROG_TEXTURE, g_cur, false, false, NORMAL, MASK_ALL, q, 4, true, g_cur->w, g_cur->h, 0, false);
    apply_scissor();
}

static void draw_now(Program prog, const Texture* tex, bool blending, Blend blend, bool smooth, u32 mask, const Vtx* v, int n, bool quads) {
    if (n <= 0) return;
    restore_target();
    emit(prog, tex, smooth, blending, blend, mask, v, n, quads, g_cur->w, g_cur->h, 0, true);
}

static void flush() {
    if (!g_count) return;
    int n = g_count;
    g_count = 0;
    if (scissor_empty()) return;
    draw_now(g_tex ? PROG_TEXTURE : PROG_COLOR, g_tex, true, g_blend, g_smooth, g_mask, g_batch, n, g_quads);
}

static void prepare(Texture* tex, Blend blend, bool smooth, bool quads, int verts) {
    if (!tex) smooth = false;
    if (g_count && (g_tex != tex || g_blend != blend || g_smooth != smooth || g_quads != quads || g_count + verts > MAX_VTX)) flush();
    g_tex = tex;
    g_blend = blend;
    g_smooth = smooth;
    g_quads = quads;
}

static void wait_flip() {
    if (Xe_IsVBlank(g_xe) && plat::time_us() - g_last_flip >= FLIP_GUARD_US) return;
    while (Xe_IsVBlank(g_xe)) {
    }
    while (!Xe_IsVBlank(g_xe)) {
    }
}

struct PresentRect {
    float x0, y0, w, h;
};

static PresentRect present_rect() {
    float aw = (float)g_display_w, ah = (float)g_display_h, ax = 0.0f, ay = 0.0f;
    if (g_overscan) {
        ax = (float)(g_display_w / 28);
        ay = (float)(g_display_h / 28);
        aw -= 2.0f * ax;
        ah -= 2.0f * ay;
    }
    float pixel_aspect = g_display_aspect / ((float)g_display_w / (float)g_display_h);
    float h = ah;
    float w = h * (4.0f / 3.0f) / pixel_aspect;
    if (w > aw) {
        w = aw;
        h = w * pixel_aspect * 0.75f;
    }
    return {ax + (aw - w) * 0.5f, ay + (ah - h) * 0.5f, w, h};
}

static void present_frame() {
    resolve_target(g_cur);
    PresentRect r = present_rect();
    float scale = std::max(1.0f, r.h / SCREEN_H);
    set_ps_const(4, scale, 0.5f - 0.5f / scale, 0.5f, 1.0f);
    Vtx q[4] = {vtx(r.x0, r.y0, 0, 0, 0xFFFFFFFFu), vtx(r.x0 + r.w, r.y0, 1, 0, 0xFFFFFFFFu), vtx(r.x0 + r.w, r.y0 + r.h, 1, 1, 0xFFFFFFFFu),
                vtx(r.x0, r.y0 + r.h, 0, 1, 0xFFFFFFFFu)};
    XenosSurface& fb = g_fb[g_back];
    for (int y = 0; y < g_display_h; y += g_band_h) {
        int bh = std::min(g_band_h, g_display_h - y);
        use_layout(g_display_w, bh, g_band_pitch, 0, g_band_depth, &fb);
        Xe_SetScissor(g_xe, 1, 0, 0, g_display_w, bh);
        Vtx black[4] = {vtx(0, (float)y, 0, 0, 0xFF000000u), vtx((float)g_display_w, (float)y, 0, 0, 0xFF000000u),
                        vtx((float)g_display_w, (float)(y + bh), 0, 0, 0xFF000000u), vtx(0, (float)(y + bh), 0, 0, 0xFF000000u)};
        emit(PROG_COLOR, nullptr, false, false, NORMAL, MASK_ALL, black, 4, true, g_display_w, bh, y, false);
        emit(PROG_PRESENT, &g_screen, true, false, NORMAL, MASK_ALL, q, 4, true, g_display_w, bh, y, false);
        XenosSurface band = fb;
        band.height = bh;
        band.ptr = fb.ptr + (u32)(y * fb.wpitch);
        band.base = (uint8_t*)fb.base + (size_t)y * fb.wpitch;
        Xe_ResolveInto(g_xe, &band, XE_SOURCE_COLOR, 0);
        after_resolve();
    }
    sync_gpu();
    collect_garbage();
    wait_flip();
    Xe_SetFrameBufferSurface(g_xe, &fb);
    g_last_flip = plat::time_us();
    g_back ^= 1;
    g_cur->stale = true;
    use_target(g_cur);
    Xe_SetScissor(g_xe, 1, 0, 0, g_cur->w, g_cur->h);
    apply_scissor();
}

void shutdown() {
    if (!g_ready) return;
    flush();
    sync_gpu();
    g_ready = false;
}

void begin_frame() {
    if (!g_ready) return;
    set_target(nullptr);
    g_screen.stale = false;
    Vtx q[4];
    full_quad(q, (float)SCREEN_W, (float)SCREEN_H, 0xFF000000u);
    emit(PROG_COLOR, nullptr, false, false, NORMAL, MASK_ALL, q, 4, true, SCREEN_W, SCREEN_H, 0, true);
}

void end_frame() {
    if (!g_ready) return;
    flush();
    present_frame();
}

const uint32_t* framebuffer() { return nullptr; }

bool read_pixels(Texture* target, int x, int y, int w, int h, uint32_t* out) {
    if (!g_ready) return false;
    Texture* t = target ? target : &g_screen;
    flush();
    resolve_target(t);
    if (g_synced_serial != g_serial) sync_gpu();
    if (t->read != g_sync_id) {
        Xe_pSyncFromDevice(g_xe, t->s.base, (int)t->bytes);
        t->read = g_sync_id;
    }
    const uint32_t* px = (const uint32_t*)t->s.base;
    int pitch = t->s.wpitch / 4;
    for (int j = 0; j < h; j++) {
        for (int i = 0; i < w; i++) {
            int sx = x + i, sy = y + j;
            uint32_t v = 0;
            if (sx >= 0 && sy >= 0 && sx < t->w && sy < t->h) v = from_argb(t->target ? px[tiled_texel(sx, sy, pitch)] : px[(size_t)sy * pitch + sx]);
            out[(size_t)j * w + i] = v;
        }
    }
    return true;
}

void set_target(Texture* t) {
    if (!g_ready) return;
    flush();
    Texture* next = t ? t : &g_screen;
    if (next != g_cur) {
        resolve_target(g_cur);
        g_cur = next;
        g_cur->stale = true;
    }
    use_target(g_cur);
    reset_scissor();
}

Texture* current_target() { return g_cur == &g_screen ? nullptr : g_cur; }

void clear(uint32_t color) {
    if (!g_ready) return;
    flush();
    if (scissor_empty()) return;
    float w = (float)g_cur->w, h = (float)g_cur->h;
    Vtx q[4] = {vtx(0, 0, 0, 0, color), vtx(w, 0, 0, 0, color), vtx(w, h, 0, 0, color), vtx(0, h, 0, 0, color)};
    draw_now(PROG_COLOR, nullptr, false, NORMAL, false, MASK_ALL, q, 4, true);
}

void set_scissor(int x, int y, int w, int h) {
    flush();
    g_sx0 = std::clamp(x, 0, g_cur->w);
    g_sy0 = std::clamp(y, 0, g_cur->h);
    g_sx1 = std::clamp(x + w, g_sx0, g_cur->w);
    g_sy1 = std::clamp(y + h, g_sy0, g_cur->h);
    if (g_ready) apply_scissor();
}

void reset_scissor() { set_scissor(0, 0, g_cur->w, g_cur->h); }

void set_mask(bool r, bool g, bool b, bool a) {
    flush();
    g_mask = (r ? 1u : 0u) | (g ? 2u : 0u) | (b ? 4u : 0u) | (a ? 8u : 0u);
}

static inline float nu(const Texture* t, float u) { return t ? u / (float)t->w : 0.0f; }
static inline float nv(const Texture* t, float v) { return t ? v / (float)t->h : 0.0f; }

void quad(Texture* tex, float u0, float v0, float u1, float v1, float x0, float y0, float x1, float y1, uint32_t color, Blend blend, bool smooth) {
    if (!g_ready || (tex && tex == g_cur)) return;
    prepare(tex, blend, smooth, true, 4);
    Vtx* v = &g_batch[g_count];
    v[0] = vtx(x0, y0, nu(tex, u0), nv(tex, v0), color);
    v[1] = vtx(x1, y0, nu(tex, u1), nv(tex, v0), color);
    v[2] = vtx(x1, y1, nu(tex, u1), nv(tex, v1), color);
    v[3] = vtx(x0, y1, nu(tex, u0), nv(tex, v1), color);
    g_count += 4;
}

void draw(Texture* tex, const Vertex* v, int count, Blend blend, bool smooth) {
    if (!g_ready || (tex && tex == g_cur)) return;
    count -= count % 3;
    for (int i = 0; i < count; i += 3) {
        prepare(tex, blend, smooth, false, 3);
        for (int k = 0; k < 3; k++) g_batch[g_count++] = vtx(v[i + k].x, v[i + k].y, nu(tex, v[i + k].u), nv(tex, v[i + k].v), v[i + k].color);
    }
}

}
