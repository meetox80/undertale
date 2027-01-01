#include "../gfx.h"

#include <malloc.h>
#include <rsx/rsx.h>
#include <sysutil/video.h>
#include <unistd.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "../platform.h"
#include "common/embedded_shaders.h"

extern "C" s32 rsxContextCallback(gcmContextData* context, u32 count);

namespace gfx {

constexpr int MAX_VTX = 4096;
constexpr u32 HOST_BYTES = 16u << 20;
constexpr u32 COMMAND_BYTES = 0x100000;
constexpr size_t RING_BYTES = 8u << 20;
constexpr u32 DISPLAY_ALIGN = 1u << 20;
constexpr uint64_t FLIP_WAIT_US = 100000;
constexpr u8 LABEL = 255;
constexpr u32 GROUP_WORDS = 1024;
constexpr u32 MASK_RGB = GCM_COLOR_MASK_R | GCM_COLOR_MASK_G | GCM_COLOR_MASK_B;
constexpr u32 MASK_ALL = MASK_RGB | GCM_COLOR_MASK_A;

struct Texture {
    int w = 0;
    int h = 0;
    int pitch = 0;
    uint8_t* gpu = nullptr;
    u32 offset = 0;
    size_t bytes = 0;
};

struct Vtx {
    float x, y, u, v;
    uint8_t r, g, b, a;
    float e[4];
};

enum Program { PROG_COLOR, PROG_TEXTURE, PROG_PRESENT, PROG_COUNT };

static const char* const FRAGMENT_NAMES[PROG_COUNT] = {"color_f", "texture_f", "present_f"};

struct Fragment {
    rsxFragmentProgram* program = nullptr;
    u32 offset = 0;
};

static gcmContextData* g_ctx = nullptr;
static void* g_host = nullptr;
static bool g_ready = false;
static rsxVertexProgram* g_vertex = nullptr;
static void* g_vertex_ucode = nullptr;
static rsxProgramConst* g_transform = nullptr;
static u8 g_attr_pos = 0, g_attr_uv = 8, g_attr_color = 3, g_attr_extra = 9;
static Fragment g_frag[PROG_COUNT];
static uint8_t* g_ring = nullptr;
static size_t g_ring_used = 0;
static u32 g_label = 1;

static Texture g_screen;
static Texture* g_cur = &g_screen;
static void* g_depth = nullptr;
static u32 g_depth_offset = 0, g_depth_pitch = 0;
static int g_depth_rows = 0;
static int g_display_w = 0, g_display_h = 0;
static float g_display_aspect = 16.0f / 9.0f;
static float g_display_safe = 1.0f;
static u32 g_display_pitch = 0;
static u32 g_display_offset[2] = {0, 0};
static int g_display_index = 0;
static bool g_first_flip = true;

static Vtx g_batch[MAX_VTX];
static int g_count = 0;
static bool g_quads = true;
static Texture* g_tex = nullptr;
static Blend g_blend = NORMAL;
static bool g_smooth = false;
static bool g_dirty_textures = true;
static u32 g_mask = MASK_ALL;
static int g_sx0 = 0, g_sy0 = 0, g_sx1 = SCREEN_W, g_sy1 = SCREEN_H;
static std::vector<Texture*> g_garbage;

void* alloc(size_t bytes) { return memalign(64, bytes ? bytes : 64); }

void release(void* p) { std::free(p); }

static inline uint32_t to_argb(uint32_t c) { return ((c >> 24) << 24) | ((c & 255) << 16) | (((c >> 8) & 255) << 8) | ((c >> 16) & 255); }

static inline uint32_t from_argb(uint32_t v) { return rgba((int)((v >> 16) & 255), (int)((v >> 8) & 255), (int)(v & 255), (int)(v >> 24)); }

static void room() {
    if (g_ctx->current + GROUP_WORDS > g_ctx->end) rsxContextCallback(g_ctx, GROUP_WORDS);
}

static void wait_idle() {
    room();
    rsxSetWriteBackendLabel(g_ctx, LABEL, g_label);
    rsxFlushBuffer(g_ctx);
    while (*(vu32*)gcmGetLabelAddress(LABEL) != g_label) usleep(30);
    g_label++;
}

static void collect_garbage() {
    for (Texture* t : g_garbage) {
        if (g_tex == t) g_tex = nullptr;
        if (t->gpu) rsxFree(t->gpu);
        delete t;
    }
    g_garbage.clear();
}

static void* ring_alloc(size_t bytes, size_t align) {
    size_t at = (g_ring_used + align - 1) / align * align;
    if (at + bytes > RING_BYTES) {
        wait_idle();
        at = 0;
    }
    g_ring_used = at + bytes;
    return g_ring + at;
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

static void flush();

static void* vram_alloc(size_t bytes, size_t align) {
    void* p = rsxMemalign((u32)align, (u32)bytes);
    if (p || g_garbage.empty()) return p;
    flush();
    wait_idle();
    collect_garbage();
    return rsxMemalign((u32)align, (u32)bytes);
}

static bool gpu_alloc(Texture* t, int w, int h) {
    t->w = w;
    t->h = h;
    t->pitch = ((w * 4) + 63) & ~63;
    t->bytes = (size_t)t->pitch * h;
    t->gpu = (uint8_t*)vram_alloc(t->bytes, 128);
    if (!t->gpu) return false;
    rsxAddressToOffset(t->gpu, &t->offset);
    return true;
}

static void bind_target(const Texture* t);
static void apply_scissor();

static bool ensure_depth(int w, int h) {
    u32 pitch = ((u32)w * 4 + 63) & ~63u;
    if (g_depth && pitch <= g_depth_pitch && h <= g_depth_rows) return true;
    pitch = std::max(pitch, g_depth_pitch);
    int rows = std::max(h, g_depth_rows);
    void* mem = vram_alloc((size_t)pitch * rows, 64);
    if (!mem) return false;
    if (g_depth) {
        flush();
        wait_idle();
        rsxFree(g_depth);
    }
    g_depth = mem;
    rsxAddressToOffset(g_depth, &g_depth_offset);
    g_depth_pitch = pitch;
    g_depth_rows = rows;
    if (g_ready) {
        bind_target(g_cur);
        apply_scissor();
    }
    return true;
}

static Texture* new_texture(int w, int h) {
    Texture* t = new Texture();
    if (!g_ready || !gpu_alloc(t, w, h)) {
        plat::log("gfx: out of video memory for %dx%d", w, h);
        delete t;
        return nullptr;
    }
    g_dirty_textures = true;
    return t;
}

Texture* texture_create(int w, int h, int stride, int rows, Format fmt, void* pixels, uint32_t* palette) {
    (void)rows;
    Texture* t = new_texture(w, h);
    if (t) {
        const uint8_t* src = (const uint8_t*)pixels;
        if (fmt == Format::RGBA8888) {
            for (int y = 0; y < h; y++) std::memcpy(t->gpu + (size_t)y * t->pitch, src + (size_t)y * stride * 4, (size_t)w * 4);
        } else {
            int bpp = bpp_of(fmt);
            for (int y = 0; y < h; y++) {
                uint32_t* row = (uint32_t*)(t->gpu + (size_t)y * t->pitch);
                for (int x = 0; x < w; x++) row[x] = to_argb(expand(fmt, src + ((size_t)y * stride + x) * bpp, palette));
            }
        }
    }
    release(pixels);
    release(palette);
    return t;
}

Texture* texture_rgba(int w, int h, const uint32_t* px) {
    Texture* t = new_texture(std::max(1, w), std::max(1, h));
    if (!t) return nullptr;
    std::memset(t->gpu, 0, t->bytes);
    for (int y = 0; y < h; y++) {
        uint32_t* row = (uint32_t*)(t->gpu + (size_t)y * t->pitch);
        for (int x = 0; x < w; x++) row[x] = to_argb(px[(size_t)y * w + x]);
    }
    return t;
}

Texture* target_create(int w, int h) {
    w = std::max(1, w);
    h = std::max(1, h);
    if (!g_ready || !ensure_depth(w, h)) {
        plat::log("gfx: no depth buffer for a %dx%d target", w, h);
        return nullptr;
    }
    Texture* t = new_texture(w, h);
    if (!t) return nullptr;
    std::memset(t->gpu, 0, t->bytes);
    return t;
}

void texture_destroy(Texture* t) {
    if (!t || t == &g_screen) return;
    if (g_tex == t) flush();
    if (g_cur == t) set_target(nullptr);
    g_garbage.push_back(t);
}

size_t texture_bytes(const Texture* t) { return t ? t->bytes : 0; }
int texture_width(const Texture* t) { return t ? t->w : 0; }
int texture_height(const Texture* t) { return t ? t->h : 0; }
bool texture_lost(const Texture*) { return false; }

static bool setup_programs() {
    const EmbeddedShader* vs = embedded_shader("sprite_v");
    if (!vs) return false;
    g_vertex = (rsxVertexProgram*)vs->data;
    u32 size = 0;
    rsxVertexProgramGetUCode(g_vertex, &g_vertex_ucode, &size);
    g_transform = rsxVertexProgramGetConst(g_vertex, "uTransform");
    rsxProgramAttrib* pos = rsxVertexProgramGetAttrib(g_vertex, "aPosition");
    rsxProgramAttrib* uv = rsxVertexProgramGetAttrib(g_vertex, "aTexcoord");
    rsxProgramAttrib* col = rsxVertexProgramGetAttrib(g_vertex, "aColor");
    rsxProgramAttrib* extra = rsxVertexProgramGetAttrib(g_vertex, "aExtra");
    if (!g_transform || !pos || !uv || !col || !extra) return false;
    g_attr_pos = (u8)pos->index;
    g_attr_uv = (u8)uv->index;
    g_attr_color = (u8)col->index;
    g_attr_extra = (u8)extra->index;
    for (int p = 0; p < PROG_COUNT; p++) {
        const EmbeddedShader* fs = embedded_shader(FRAGMENT_NAMES[p]);
        if (!fs) return false;
        g_frag[p].program = (rsxFragmentProgram*)fs->data;
        void* ucode = nullptr;
        u32 bytes = 0;
        rsxFragmentProgramGetUCode(g_frag[p].program, &ucode, &bytes);
        void* mem = rsxMemalign(64, bytes);
        if (!mem) return false;
        std::memcpy(mem, ucode, bytes);
        rsxAddressToOffset(mem, &g_frag[p].offset);
    }
    return true;
}

static void bind_surface(u32 color_offset, u32 color_pitch, int w, int h, bool display) {
    room();
    gcmSurface sf;
    std::memset(&sf, 0, sizeof(sf));
    sf.colorFormat = display ? GCM_SURFACE_X8R8G8B8 : GCM_SURFACE_A8R8G8B8;
    sf.colorTarget = GCM_SURFACE_TARGET_0;
    sf.colorLocation[0] = GCM_LOCATION_RSX;
    sf.colorOffset[0] = color_offset;
    sf.colorPitch[0] = color_pitch;
    for (int i = 1; i < 4; i++) {
        sf.colorLocation[i] = GCM_LOCATION_RSX;
        sf.colorOffset[i] = 0;
        sf.colorPitch[i] = 64;
    }
    sf.depthFormat = GCM_SURFACE_ZETA_Z24S8;
    sf.depthLocation = GCM_LOCATION_RSX;
    sf.depthOffset = g_depth_offset;
    sf.depthPitch = g_depth_pitch;
    sf.type = GCM_SURFACE_TYPE_LINEAR;
    sf.antiAlias = GCM_SURFACE_CENTER_1;
    sf.width = (u16)w;
    sf.height = (u16)h;
    sf.x = 0;
    sf.y = 0;
    rsxSetSurface(g_ctx, &sf);
    f32 scale[4] = {w * 0.5f, h * -0.5f, 0.5f, 0.0f};
    f32 offset[4] = {w * 0.5f, h * 0.5f, 0.5f, 0.0f};
    rsxSetViewport(g_ctx, 0, 0, (u16)w, (u16)h, 0.0f, 1.0f, scale, offset);
    for (int i = 0; i < 8; i++) rsxSetViewportClip(g_ctx, (u8)i, (u16)w, (u16)h);
    rsxSetScissor(g_ctx, 0, 0, (u16)w, (u16)h);
    rsxInvalidateTextureCache(g_ctx, GCM_INVALIDATE_TEXTURE);
}

static void bind_target(const Texture* t) { bind_surface(t->offset, (u32)t->pitch, t->w, t->h, false); }

static void choose_display() {
    static const u32 ids[] = {VIDEO_RESOLUTION_1080, VIDEO_RESOLUTION_720, VIDEO_RESOLUTION_576, VIDEO_RESOLUTION_480};
    videoResolution res;
    std::memset(&res, 0, sizeof(res));
    u32 id = VIDEO_RESOLUTION_480;
    for (u32 c : ids) {
        if (videoGetResolutionAvailability(VIDEO_PRIMARY, c, VIDEO_ASPECT_AUTO, 0) == 1 && videoGetResolution(c, &res) == 0) {
            id = c;
            break;
        }
    }
    videoGetResolution(id, &res);
    videoConfiguration config;
    std::memset(&config, 0, sizeof(config));
    config.resolution = (u8)id;
    config.format = VIDEO_BUFFER_FORMAT_XRGB;
    config.aspect = VIDEO_ASPECT_AUTO;
    config.pitch = (u32)res.width * 4;
    videoConfigure(VIDEO_PRIMARY, &config, nullptr, 0);
    videoState state;
    std::memset(&state, 0, sizeof(state));
    videoGetState(VIDEO_PRIMARY, 0, &state);
    g_display_aspect = state.displayMode.aspect == VIDEO_ASPECT_4_3 ? 4.0f / 3.0f : 16.0f / 9.0f;
    g_display_w = res.width;
    g_display_h = res.height;
    g_display_safe = id == VIDEO_RESOLUTION_480 || id == VIDEO_RESOLUTION_576 ? 0.9f : 1.0f;
}

void init() {
    g_host = memalign(1024 * 1024, HOST_BYTES);
    if (rsxInit(&g_ctx, COMMAND_BYTES, HOST_BYTES, g_host) != 0 || !g_ctx) {
        plat::log("gfx: rsxInit failed");
        return;
    }
    choose_display();
    wait_idle();
    gcmSetFlipMode(GCM_FLIP_VSYNC);
    g_display_pitch = ((u32)g_display_w * 4 + 63) & ~63u;
    for (int i = 0; i < 2; i++) {
        void* mem = rsxMemalign(DISPLAY_ALIGN, g_display_pitch * (u32)g_display_h);
        if (!mem) {
            plat::log("gfx: out of video memory for the display");
            return;
        }
        std::memset(mem, 0, (size_t)g_display_pitch * g_display_h);
        rsxAddressToOffset(mem, &g_display_offset[i]);
        gcmSetDisplayBuffer((u8)i, g_display_offset[i], g_display_pitch, (u32)g_display_w, (u32)g_display_h);
    }
    if (!setup_programs()) {
        plat::log("gfx: shader setup failed");
        return;
    }
    g_ring = (uint8_t*)rsxMemalign(128, RING_BYTES);
    if (!g_ring || !ensure_depth(std::max(g_display_w, SCREEN_W), std::max(g_display_h, SCREEN_H)) || !gpu_alloc(&g_screen, SCREEN_W, SCREEN_H)) {
        plat::log("gfx: out of video memory for the screen");
        return;
    }
    for (int y = 0; y < SCREEN_H; y++) {
        uint32_t* row = (uint32_t*)(g_screen.gpu + (size_t)y * g_screen.pitch);
        for (int x = 0; x < SCREEN_W; x++) row[x] = 0xFF000000u;
    }
    room();
    rsxSetDepthTestEnable(g_ctx, GCM_FALSE);
    rsxSetDepthWriteEnable(g_ctx, GCM_FALSE);
    rsxSetStencilTestEnable(g_ctx, GCM_FALSE);
    rsxSetAlphaTestEnable(g_ctx, GCM_FALSE);
    rsxSetCullFaceEnable(g_ctx, GCM_FALSE);
    rsxSetZMinMaxControl(g_ctx, GCM_FALSE, GCM_TRUE, GCM_FALSE);
    rsxSetUserClipPlaneControl(g_ctx, GCM_USER_CLIP_PLANE_DISABLE, GCM_USER_CLIP_PLANE_DISABLE, GCM_USER_CLIP_PLANE_DISABLE,
                               GCM_USER_CLIP_PLANE_DISABLE, GCM_USER_CLIP_PLANE_DISABLE, GCM_USER_CLIP_PLANE_DISABLE);
    g_cur = &g_screen;
    bind_target(g_cur);
    wait_idle();
    g_ready = true;
    reset_scissor();
}

static u16 factor(uint8_t f, bool alpha) {
    switch (f) {
        case F_ZERO: return GCM_ZERO;
        case F_ONE: return GCM_ONE;
        case F_SRC_COLOR: return GCM_SRC_COLOR;
        case F_INV_SRC_COLOR: return GCM_ONE_MINUS_SRC_COLOR;
        case F_SRC_ALPHA: return GCM_SRC_ALPHA;
        case F_INV_SRC_ALPHA: return GCM_ONE_MINUS_SRC_ALPHA;
        case F_DST_ALPHA: return GCM_DST_ALPHA;
        case F_INV_DST_ALPHA: return GCM_ONE_MINUS_DST_ALPHA;
        case F_DST_COLOR: return GCM_DST_COLOR;
        case F_INV_DST_COLOR: return GCM_ONE_MINUS_DST_COLOR;
        case F_SRC_ALPHA_SAT: return alpha ? GCM_ONE : GCM_SRC_ALPHA_SATURATE;
    }
    return GCM_ONE;
}

static void set_blend(bool blending, Blend b) {
    rsxSetBlendEnable(g_ctx, blending ? GCM_TRUE : GCM_FALSE);
    if (!blending) return;
    rsxSetBlendFunc(g_ctx, factor(b.src, false), factor(b.dst, false), factor(b.src, true), factor(b.dst, true));
    rsxSetBlendEquation(g_ctx, GCM_FUNC_ADD, GCM_FUNC_ADD);
}

static void bind_texture(const Texture* t, bool smooth) {
    gcmTexture tex;
    std::memset(&tex, 0, sizeof(tex));
    tex.format = GCM_TEXTURE_FORMAT_A8R8G8B8 | GCM_TEXTURE_FORMAT_LIN;
    tex.mipmap = 1;
    tex.dimension = GCM_TEXTURE_DIMS_2D;
    tex.cubemap = GCM_FALSE;
    tex.remap = ((GCM_TEXTURE_REMAP_TYPE_REMAP << GCM_TEXTURE_REMAP_TYPE_B_SHIFT) | (GCM_TEXTURE_REMAP_TYPE_REMAP << GCM_TEXTURE_REMAP_TYPE_G_SHIFT) |
                 (GCM_TEXTURE_REMAP_TYPE_REMAP << GCM_TEXTURE_REMAP_TYPE_R_SHIFT) | (GCM_TEXTURE_REMAP_TYPE_REMAP << GCM_TEXTURE_REMAP_TYPE_A_SHIFT) |
                 (GCM_TEXTURE_REMAP_COLOR_B << GCM_TEXTURE_REMAP_COLOR_B_SHIFT) | (GCM_TEXTURE_REMAP_COLOR_G << GCM_TEXTURE_REMAP_COLOR_G_SHIFT) |
                 (GCM_TEXTURE_REMAP_COLOR_R << GCM_TEXTURE_REMAP_COLOR_R_SHIFT) | (GCM_TEXTURE_REMAP_COLOR_A << GCM_TEXTURE_REMAP_COLOR_A_SHIFT));
    tex.width = (u16)t->w;
    tex.height = (u16)t->h;
    tex.depth = 1;
    tex.location = GCM_LOCATION_RSX;
    tex.pitch = (u32)t->pitch;
    tex.offset = t->offset;
    rsxLoadTexture(g_ctx, 0, &tex);
    rsxTextureControl(g_ctx, 0, GCM_TRUE, 0 << 8, 12 << 8, GCM_TEXTURE_MAX_ANISO_1);
    u8 f = smooth ? GCM_TEXTURE_LINEAR : GCM_TEXTURE_NEAREST;
    rsxTextureFilter(g_ctx, 0, 0, f, f, GCM_TEXTURE_CONVOLUTION_QUINCUNX);
    rsxTextureWrapMode(g_ctx, 0, GCM_TEXTURE_CLAMP_TO_EDGE, GCM_TEXTURE_CLAMP_TO_EDGE, GCM_TEXTURE_CLAMP_TO_EDGE, 0, GCM_TEXTURE_ZFUNC_LESS, 0);
}

static void draw_now(Program prog, const Texture* tex, bool blending, Blend blend, bool smooth, u32 mask, const Vtx* v, int n, bool quads, int w, int h) {
    if (n <= 0) return;
    room();
    if (g_dirty_textures) {
        rsxInvalidateTextureCache(g_ctx, GCM_INVALIDATE_TEXTURE);
        g_dirty_textures = false;
    }
    rsxLoadVertexProgram(g_ctx, g_vertex, g_vertex_ucode);
    const f32 xf[4] = {2.0f / w, -2.0f / h, -1.0f, 1.0f};
    rsxSetVertexProgramParameter(g_ctx, g_vertex, g_transform, xf);
    rsxLoadFragmentProgramLocation(g_ctx, g_frag[prog].program, g_frag[prog].offset, GCM_LOCATION_RSX);
    set_blend(blending, blend);
    rsxSetColorMask(g_ctx, mask);
    rsxSetColorMaskMrt(g_ctx, 0);
    if (tex) bind_texture(tex, smooth);
    Vtx* mem = (Vtx*)ring_alloc((size_t)n * sizeof(Vtx), 128);
    std::memcpy(mem, v, (size_t)n * sizeof(Vtx));
    u32 off = 0;
    rsxAddressToOffset(mem, &off);
    rsxBindVertexArrayAttrib(g_ctx, g_attr_pos, 0, off + offsetof(Vtx, x), sizeof(Vtx), 2, GCM_VERTEX_DATA_TYPE_F32, GCM_LOCATION_RSX);
    rsxBindVertexArrayAttrib(g_ctx, g_attr_uv, 0, off + offsetof(Vtx, u), sizeof(Vtx), 2, GCM_VERTEX_DATA_TYPE_F32, GCM_LOCATION_RSX);
    rsxBindVertexArrayAttrib(g_ctx, g_attr_color, 0, off + offsetof(Vtx, r), sizeof(Vtx), 4, GCM_VERTEX_DATA_TYPE_U8, GCM_LOCATION_RSX);
    rsxBindVertexArrayAttrib(g_ctx, g_attr_extra, 0, off + offsetof(Vtx, e), sizeof(Vtx), 4, GCM_VERTEX_DATA_TYPE_F32, GCM_LOCATION_RSX);
    rsxInvalidateVertexCache(g_ctx);
    rsxDrawVertexArray(g_ctx, quads ? GCM_TYPE_QUADS : GCM_TYPE_TRIANGLES, 0, (u32)n);
}

static bool scissor_empty() { return g_sx1 <= g_sx0 || g_sy1 <= g_sy0; }

static void apply_scissor() {
    if (scissor_empty()) return;
    room();
    rsxSetScissor(g_ctx, (u16)g_sx0, (u16)g_sy0, (u16)(g_sx1 - g_sx0), (u16)(g_sy1 - g_sy0));
}

static void flush() {
    if (!g_count) return;
    int n = g_count;
    g_count = 0;
    if (scissor_empty()) return;
    draw_now(g_tex ? PROG_TEXTURE : PROG_COLOR, g_tex, true, g_blend, g_smooth, g_mask, g_batch, n, g_quads, g_cur->w, g_cur->h);
}

static void prepare(Texture* tex, Blend blend, bool smooth, bool quads, int verts) {
    if (!tex) smooth = false;
    if (g_count && (g_tex != tex || g_blend != blend || g_smooth != smooth || g_quads != quads || g_count + verts > MAX_VTX)) flush();
    g_tex = tex;
    g_blend = blend;
    g_smooth = smooth;
    g_quads = quads;
}

static inline Vtx vtx(float x, float y, float u, float v, uint32_t c) {
    Vtx o;
    o.x = x;
    o.y = y;
    o.u = u;
    o.v = v;
    o.r = (uint8_t)c;
    o.g = (uint8_t)(c >> 8);
    o.b = (uint8_t)(c >> 16);
    o.a = (uint8_t)(c >> 24);
    o.e[0] = o.e[1] = o.e[2] = o.e[3] = 0.0f;
    return o;
}

static float present_width() { return (float)g_display_h * (4.0f / 3.0f) * ((float)g_display_w / (float)g_display_h) / g_display_aspect; }

static bool flip_done() {
    if (g_first_flip) return true;
    uint64_t start = plat::time_us();
    while (gcmGetFlipStatus() != 0) {
        if (plat::time_us() - start > FLIP_WAIT_US) return false;
        usleep(200);
    }
    return true;
}

static void present_frame() {
    if (!flip_done()) return;
    bind_surface(g_display_offset[g_display_index], g_display_pitch, g_display_w, g_display_h, true);
    room();
    rsxSetColorMask(g_ctx, MASK_ALL);
    rsxSetClearColor(g_ctx, 0xFF000000u);
    rsxClearSurface(g_ctx, GCM_CLEAR_R | GCM_CLEAR_G | GCM_CLEAR_B | GCM_CLEAR_A);
    float h = g_display_h * g_display_safe;
    float w = present_width() * g_display_safe;
    float x0 = (g_display_w - w) * 0.5f;
    float y0 = (g_display_h - h) * 0.5f;
    float scale = std::max(1.0f, h / SCREEN_H);
    Vtx q[4] = {vtx(x0, y0, 0, 0, 0xFFFFFFFFu), vtx(x0 + w, y0, 1, 0, 0xFFFFFFFFu), vtx(x0 + w, y0 + h, 1, 1, 0xFFFFFFFFu), vtx(x0, y0 + h, 0, 1, 0xFFFFFFFFu)};
    for (Vtx& v : q) {
        v.e[0] = (float)SCREEN_W;
        v.e[1] = (float)SCREEN_H;
        v.e[2] = scale;
    }
    draw_now(PROG_PRESENT, &g_screen, false, NORMAL, true, MASK_RGB, q, 4, true, g_display_w, g_display_h);
    gcmResetFlipStatus();
    gcmSetFlip(g_ctx, (u8)g_display_index);
    rsxFlushBuffer(g_ctx);
    g_display_index ^= 1;
    g_first_flip = false;
    bind_target(g_cur);
    apply_scissor();
}

void shutdown() {
    if (!g_ready) return;
    flush();
    flip_done();
    room();
    rsxFinish(g_ctx, 1);
    g_ready = false;
}

void begin_frame() {
    if (!g_ready) return;
    flush();
    wait_idle();
    collect_garbage();
    g_ring_used = 0;
    set_target(nullptr);
    clear(0xFF000000u);
}

void end_frame() {
    if (!g_ready) return;
    flush();
    present_frame();
}

const uint32_t* framebuffer() { return nullptr; }

bool read_pixels(Texture* target, int x, int y, int w, int h, uint32_t* out) {
    if (!g_ready) return false;
    const Texture* t = target ? target : &g_screen;
    flush();
    wait_idle();
    for (int j = 0; j < h; j++) {
        int sy = y + j;
        const uint32_t* row = sy >= 0 && sy < t->h ? (const uint32_t*)(t->gpu + (size_t)sy * t->pitch) : nullptr;
        for (int i = 0; i < w; i++) {
            int sx = x + i;
            out[(size_t)j * w + i] = row && sx >= 0 && sx < t->w ? from_argb(row[sx]) : 0;
        }
    }
    return true;
}

void set_target(Texture* t) {
    if (!g_ready) return;
    flush();
    g_cur = t ? t : &g_screen;
    bind_target(g_cur);
    g_dirty_textures = true;
    reset_scissor();
}

Texture* current_target() { return g_cur == &g_screen ? nullptr : g_cur; }

void clear(uint32_t color) {
    if (!g_ready) return;
    flush();
    if (scissor_empty()) return;
    float w = (float)g_cur->w, h = (float)g_cur->h;
    Vtx q[4] = {vtx(0, 0, 0, 0, color), vtx(w, 0, 0, 0, color), vtx(w, h, 0, 0, color), vtx(0, h, 0, 0, color)};
    draw_now(PROG_COLOR, nullptr, false, NORMAL, false, MASK_ALL, q, 4, true, g_cur->w, g_cur->h);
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
    g_mask = (r ? GCM_COLOR_MASK_R : 0) | (g ? GCM_COLOR_MASK_G : 0) | (b ? GCM_COLOR_MASK_B : 0) | (a ? GCM_COLOR_MASK_A : 0);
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
