#include "../gfx.h"
#include "../platform.h"

#include <malloc.h>
#include <pspdisplay.h>
#include <pspge.h>
#include <pspgu.h>
#include <pspkernel.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <utility>
#include <vector>

namespace gfx {

struct Texture {
    int w = 0;
    int h = 0;
    int stride = 0;
    int rows = 0;
    int tw = 0;
    int th = 0;
    int psm = GU_PSM_8888;
    bool swizzled = false;
    bool target = false;
    void* pixels = nullptr;
    uint32_t* palette = nullptr;
    size_t bytes = 0;
    int vram = -1;
    uint32_t used = 0;
};

struct Vtx {
    float u, v;
    uint32_t color;
    float x, y, z;
};

struct ClearVtx {
    uint32_t color;
    int16_t x, y, z, pad;
};

struct Box {
    int x0, y0, x1, y1;
    bool empty() const { return x1 <= x0 || y1 <= y0; }
};

enum Stencil : uint8_t { S_OFF, S_ALWAYS, S_EQUAL, S_NOTEQUAL };
enum AlphaTest : uint8_t { A_OFF, A_ANY, A_NONE };

struct Mode {
    Blend blend;
    uint8_t stencil = S_OFF;
    uint8_t ref = 0;
    uint8_t atest = A_OFF;
    bool rgb = true;
    bool operator==(const Mode& o) const { return blend == o.blend && stencil == o.stencil && ref == o.ref && atest == o.atest && rgb == o.rgb; }
    bool operator!=(const Mode& o) const { return !(*this == o); }
};

constexpr int BUF_W = 512;
constexpr int FB_BYTES = BUF_W * SCREEN_H * 4;
constexpr int POOL_BASE = FB_BYTES * 2;
constexpr int POOL_END = 2 * 1024 * 1024;
constexpr int POOL_ALIGN = 8192;
constexpr int TEX_LIMIT = 512;
constexpr int MAX_VTX = 2048;
constexpr int LIST_WORDS = 49152;
constexpr int LIST_BYTES = LIST_WORDS * 4;
constexpr int VTX_FMT = GU_TEXTURE_32BITF | GU_COLOR_8888 | GU_VERTEX_32BITF | GU_TRANSFORM_2D;
constexpr float REACH = 1700.0f;
constexpr uintptr_t UNCACHED = 0x40000000u;

static unsigned int __attribute__((aligned(64))) g_list[LIST_WORDS];
static Vtx g_batch[MAX_VTX];
static Vtx g_conv[MAX_VTX];
static int g_count = 0;
static int g_prim = GU_SPRITES;
static Texture* g_tex = nullptr;
static bool g_smooth = false;
static Mode g_mode;

static bool g_open = false;
static bool g_drawn = false;
static int g_draw_offset = 0;
static int g_disp_offset = FB_BYTES;
static Texture* g_cur = nullptr;
static bool g_target_dirty = true;
static bool g_scissor_dirty = true;
static bool g_target_ok = true;
static Box g_sc = {0, 0, SCREEN_W, SCREEN_H};
static uint32_t g_mask = 0;

static bool g_state_valid = false;
static Texture* g_bound_tex = nullptr;
static bool g_bound_textured = false;
static bool g_bound_smooth = false;
static uint32_t g_bound_pmask = 0;
static Mode g_bound_mode;

static std::vector<Texture*> g_targets;
static std::vector<std::pair<int, int>> g_free;
static std::vector<Texture*> g_garbage;
static std::vector<void*> g_ram_garbage;
static uint32_t g_stamp = 0;
static std::vector<uint32_t> g_shot;

static uint8_t* vram() { return (uint8_t*)sceGeEdramGetAddr(); }

static const uint32_t* uncached(const void* p) { return (const uint32_t*)((uintptr_t)p | UNCACHED); }

static unsigned int* list_base() { return (unsigned int*)((uintptr_t)g_list | UNCACHED); }

static int pow2(int n) {
    int p = 8;
    while (p < n) p <<= 1;
    return p;
}

void* alloc(size_t bytes) { return memalign(64, bytes ? bytes : 16); }

void release(void* p) { free(p); }

static void free_texture(Texture* t) {
    release(t->pixels);
    release(t->palette);
    delete t;
}

static void collect_garbage() {
    for (Texture* t : g_garbage) {
        if (g_bound_tex == t) g_bound_tex = nullptr;
        free_texture(t);
    }
    g_garbage.clear();
    for (void* p : g_ram_garbage) release(p);
    g_ram_garbage.clear();
}

static int pool_bytes(const Texture* t) { return (t->stride * t->h * 4 + POOL_ALIGN - 1) / POOL_ALIGN * POOL_ALIGN; }

static int pool_take(int bytes) {
    for (size_t i = 0; i < g_free.size(); i++) {
        if (g_free[i].second < bytes) continue;
        int at = g_free[i].first;
        g_free[i].first += bytes;
        g_free[i].second -= bytes;
        if (!g_free[i].second) g_free.erase(g_free.begin() + (long)i);
        return at;
    }
    return -1;
}

static void pool_give(int at, int bytes) {
    g_free.insert(std::lower_bound(g_free.begin(), g_free.end(), std::make_pair(at, 0)), {at, bytes});
    for (size_t i = 0; i + 1 < g_free.size();) {
        if (g_free[i].first + g_free[i].second == g_free[i + 1].first) {
            g_free[i].second += g_free[i + 1].second;
            g_free.erase(g_free.begin() + (long)i + 1);
        } else {
            i++;
        }
    }
}

static void open_list() {
    if (g_open) return;
    sceGuStart(GU_DIRECT, list_base());
    g_open = true;
    sceGuTexFlush();
    g_state_valid = false;
    g_target_dirty = true;
}

static void finish_list() {
    if (!g_open) return;
    sceGuFinish();
    sceGuSync(0, 0);
    g_open = false;
    collect_garbage();
}

static void room(int bytes) {
    if (g_open && sceGuCheckList() + bytes + 4096 > LIST_BYTES) finish_list();
    open_list();
}

static bool evict(Texture* t) {
    size_t bytes = (size_t)t->stride * t->h * 4;
    void* ram = memalign(64, bytes);
    if (!ram) return false;
    sceKernelDcacheWritebackInvalidateRange(ram, bytes);
    room(256);
    sceGuCopyImage(GU_PSM_8888, 0, 0, t->w, t->h, t->stride, vram() + t->vram, 0, 0, t->stride, ram);
    sceGuTexSync();
    pool_give(t->vram, pool_bytes(t));
    t->vram = -1;
    t->pixels = ram;
    if (g_bound_tex == t) g_bound_tex = nullptr;
    return true;
}

static bool resident(Texture* t) {
    if (t->vram >= 0) return true;
    int bytes = pool_bytes(t);
    int at;
    while ((at = pool_take(bytes)) < 0) {
        Texture* victim = nullptr;
        for (Texture* o : g_targets) {
            if (o != t && o != g_cur && o->vram >= 0 && (!victim || o->used < victim->used)) victim = o;
        }
        if (!victim || !evict(victim)) return false;
    }
    t->vram = at;
    if (t->pixels) {
        room(256);
        sceGuCopyImage(GU_PSM_8888, 0, 0, t->w, t->h, t->stride, t->pixels, 0, 0, t->stride, vram() + at);
        sceGuTexSync();
        g_ram_garbage.push_back(t->pixels);
        t->pixels = nullptr;
    }
    if (g_bound_tex == t) g_bound_tex = nullptr;
    return true;
}

static int target_w() { return g_cur ? g_cur->w : SCREEN_W; }
static int target_h() { return g_cur ? g_cur->h : SCREEN_H; }

static void bind() {
    open_list();
    if (g_target_dirty) {
        g_scissor_dirty = true;
        g_target_ok = !g_cur || resident(g_cur);
        if (!g_target_ok) return;
        g_target_dirty = false;
        if (g_cur) g_cur->used = ++g_stamp;
        sceGuDrawBufferList(GU_PSM_8888, (void*)(uintptr_t)(g_cur ? g_cur->vram : g_draw_offset), g_cur ? g_cur->stride : BUF_W);
        sceGuTexSync();
        sceGuTexFlush();
        g_state_valid = false;
    }
    if (g_scissor_dirty && !g_sc.empty()) {
        sceGuScissor(g_sc.x0, g_sc.y0, g_sc.x1 - g_sc.x0, g_sc.y1 - g_sc.y0);
        g_scissor_dirty = false;
    }
}

static void clear_rect(const Box& b, uint32_t color) {
    sceGuPixelMask(0);
    g_bound_pmask = 0;
    ClearVtx* v = (ClearVtx*)sceGuGetMemory(2 * sizeof(ClearVtx));
    v[0] = {color, (int16_t)b.x0, (int16_t)b.y0, 0, 0};
    v[1] = {color, (int16_t)b.x1, (int16_t)b.y1, 0, 0};
    sceGuSendCommandi(211, ((GU_COLOR_BUFFER_BIT | GU_STENCIL_BUFFER_BIT) << 8) | 1);
    sceGuDrawArray(GU_SPRITES, GU_COLOR_8888 | GU_VERTEX_16BIT | GU_TRANSFORM_2D, 2, 0, v);
    sceGuSendCommandi(211, 0);
}

static int src_factor(uint8_t f, unsigned& fix) {
    switch (f) {
        case F_ZERO:
        case F_INV_SRC_COLOR: fix = 0; return GU_FIX;
        case F_ONE:
        case F_SRC_COLOR: fix = 0xFFFFFF; return GU_FIX;
        case F_SRC_ALPHA:
        case F_SRC_ALPHA_SAT: return GU_SRC_ALPHA;
        case F_INV_SRC_ALPHA: return GU_ONE_MINUS_SRC_ALPHA;
        case F_DST_ALPHA: return GU_DST_ALPHA;
        case F_INV_DST_ALPHA: return GU_ONE_MINUS_DST_ALPHA;
        case F_DST_COLOR: return GU_OTHER_COLOR;
        case F_INV_DST_COLOR: return GU_ONE_MINUS_OTHER_COLOR;
    }
    fix = 0;
    return GU_FIX;
}

static int dst_factor(uint8_t f, unsigned& fix) {
    switch (f) {
        case F_ZERO:
        case F_INV_DST_COLOR: fix = 0; return GU_FIX;
        case F_ONE:
        case F_DST_COLOR: fix = 0xFFFFFF; return GU_FIX;
        case F_SRC_COLOR: return GU_OTHER_COLOR;
        case F_INV_SRC_COLOR: return GU_ONE_MINUS_OTHER_COLOR;
        case F_SRC_ALPHA:
        case F_SRC_ALPHA_SAT: return GU_SRC_ALPHA;
        case F_INV_SRC_ALPHA: return GU_ONE_MINUS_SRC_ALPHA;
        case F_DST_ALPHA: return GU_DST_ALPHA;
        case F_INV_DST_ALPHA: return GU_ONE_MINUS_DST_ALPHA;
    }
    fix = 0;
    return GU_FIX;
}

static void apply_blend(Blend b) {
    unsigned sf = 0, df = 0;
    int s = src_factor(b.src, sf), d = dst_factor(b.dst, df);
    sceGuBlendFunc(GU_ADD, s, d, sf, df);
}

static void* tex_addr(const Texture* t) { return t->target && t->vram >= 0 ? (void*)(vram() + t->vram) : t->pixels; }

static void apply_state() {
    bool all = !g_state_valid;
    const Mode& m = g_mode;
    if (g_tex) {
        if (all || !g_bound_textured) sceGuEnable(GU_TEXTURE_2D);
        g_bound_textured = true;
        if (all || g_bound_tex != g_tex) {
            Texture* t = g_tex;
            if (t->palette) {
                sceGuClutMode(GU_PSM_8888, 0, 0xFF, 0);
                sceGuClutLoad(256 / 8, t->palette);
            }
            sceGuTexMode(t->psm, 0, 0, t->swizzled ? 1 : 0);
            sceGuTexImage(0, t->tw, t->th, t->stride, tex_addr(t));
            g_bound_tex = t;
        }
        if (all || g_bound_smooth != g_smooth) sceGuTexFilter(g_smooth ? GU_LINEAR : GU_NEAREST, g_smooth ? GU_LINEAR : GU_NEAREST);
        g_bound_smooth = g_smooth;
        if (g_tex->target) g_tex->used = ++g_stamp;
    } else {
        if (all || g_bound_textured) sceGuDisable(GU_TEXTURE_2D);
        g_bound_textured = false;
    }
    if (all || m.blend != g_bound_mode.blend) apply_blend(m.blend);
    if (all || m.stencil != g_bound_mode.stencil || m.ref != g_bound_mode.ref) {
        if (m.stencil == S_OFF) {
            sceGuDisable(GU_STENCIL_TEST);
        } else {
            sceGuEnable(GU_STENCIL_TEST);
            sceGuStencilFunc(m.stencil == S_NOTEQUAL ? GU_NOTEQUAL : m.stencil == S_EQUAL ? GU_EQUAL : GU_ALWAYS, m.ref, m.stencil == S_ALWAYS ? 0 : 0x80);
            sceGuStencilOp(GU_KEEP, GU_KEEP, GU_REPLACE);
        }
    }
    if (all || m.atest != g_bound_mode.atest) {
        if (m.atest == A_OFF) {
            sceGuDisable(GU_ALPHA_TEST);
        } else {
            sceGuEnable(GU_ALPHA_TEST);
            sceGuAlphaFunc(m.atest == A_ANY ? GU_GREATER : GU_EQUAL, 0, 0xFF);
        }
    }
    uint32_t pmask = g_mask | (m.rgb ? 0u : 0xFFFFFFu);
    if (all || pmask != g_bound_pmask) sceGuPixelMask(pmask);
    g_bound_pmask = pmask;
    g_bound_mode = m;
    g_state_valid = true;
}

static void flush() {
    if (!g_count) return;
    int bytes = g_count * (int)sizeof(Vtx);
    if (sceGuCheckList() + bytes + 4096 > LIST_BYTES) {
        finish_list();
        bind();
    }
    apply_state();
    Vtx* mem = (Vtx*)sceGuGetMemory(bytes);
    std::memcpy(mem, g_batch, (size_t)bytes);
    sceGuDrawArray(g_prim, VTX_FMT, g_count, 0, mem);
    g_count = 0;
}

static void emit(Texture* tex, bool smooth, int prim, const Vtx* v, int n, const Mode& m) {
    if (g_count && (g_tex != tex || g_smooth != smooth || g_prim != prim || g_mode != m || g_count + n > MAX_VTX)) flush();
    g_tex = tex;
    g_smooth = smooth;
    g_prim = prim;
    g_mode = m;
    std::memcpy(&g_batch[g_count], v, (size_t)n * sizeof(Vtx));
    g_count += n;
}

static float alpha_factor(uint8_t f, float s, float d) {
    switch (f) {
        case F_ONE:
        case F_SRC_ALPHA_SAT: return 1;
        case F_SRC_COLOR:
        case F_SRC_ALPHA: return s;
        case F_INV_SRC_COLOR:
        case F_INV_SRC_ALPHA: return 1 - s;
        case F_DST_ALPHA:
        case F_DST_COLOR: return d;
        case F_INV_DST_ALPHA:
        case F_INV_DST_COLOR: return 1 - d;
    }
    return 0;
}

static int alpha_out(Blend b, int a, int ad) {
    float s = a / 255.0f, d = ad / 255.0f;
    float v = s * alpha_factor(b.src, s, d) + d * alpha_factor(b.dst, s, d);
    return std::clamp((int)std::lround(v * 255.0f), 0, 255);
}

static bool clean_at_zero(Blend b) {
    bool src = b.src == F_ZERO || b.src == F_SRC_ALPHA || b.src == F_SRC_ALPHA_SAT;
    bool dst = b.dst == F_ONE || b.dst == F_INV_SRC_ALPHA;
    return src && dst;
}

static void stamp(Texture* tex, bool smooth, int prim, const Vtx* v, int n, Mode m, uint8_t test, int lo, int hi) {
    m.atest = test;
    m.rgb = false;
    if (lo == hi) {
        m.stencil = S_ALWAYS;
        m.ref = (uint8_t)lo;
        emit(tex, smooth, prim, v, n, m);
        return;
    }
    Mode a = m, b = m;
    a.ref = (uint8_t)hi;
    a.stencil = (hi & 0x80) ? S_EQUAL : S_NOTEQUAL;
    b.ref = (uint8_t)lo;
    b.stencil = (lo & 0x80) ? S_NOTEQUAL : S_EQUAL;
    if (hi & 0x80) {
        emit(tex, smooth, prim, v, n, a);
        emit(tex, smooth, prim, v, n, b);
    } else {
        emit(tex, smooth, prim, v, n, b);
        emit(tex, smooth, prim, v, n, a);
    }
}

static void submit(Texture* tex, Blend blend, bool smooth, int prim, const Vtx* v, int n, int alpha) {
    Mode m;
    m.blend = blend;
    if (!g_cur || (g_mask & 0xFF000000u)) {
        emit(tex, smooth, prim, v, n, m);
        return;
    }
    int o0 = alpha_out(blend, alpha, 0), o1 = alpha_out(blend, alpha, 255);
    int t0 = alpha_out(blend, 0, 0), t1 = alpha_out(blend, 0, 255);
    bool keep_o = o0 == 0 && o1 == 255, keep_t = t0 == 0 && t1 == 255;
    if (keep_o && keep_t) {
        emit(tex, smooth, prim, v, n, m);
        return;
    }
    if (o0 == o1 && keep_t && clean_at_zero(blend)) {
        m.stencil = S_ALWAYS;
        m.ref = (uint8_t)o0;
        m.atest = A_ANY;
        emit(tex, smooth, prim, v, n, m);
        return;
    }
    emit(tex, smooth, prim, v, n, m);
    if (!keep_o) stamp(tex, smooth, prim, v, n, m, A_ANY, o0, o1);
    if (!keep_t) stamp(tex, smooth, prim, v, n, m, A_NONE, t0, t1);
}

static bool drawable() {
    bind();
    return g_target_ok && !g_sc.empty();
}

static Texture* make_texture(int w, int h, int stride, int rows, int psm, int bpp, void* pixels, uint32_t* palette) {
    Texture* t = new Texture();
    t->w = w;
    t->h = h;
    t->stride = stride;
    t->rows = rows;
    t->tw = pow2(w);
    t->th = pow2(h);
    t->psm = psm;
    t->swizzled = true;
    t->pixels = pixels;
    t->palette = palette;
    t->bytes = (size_t)stride * rows * bpp + (palette ? 1024 : 0);
    sceKernelDcacheWritebackRange(pixels, (unsigned int)((size_t)stride * rows * bpp));
    if (palette) sceKernelDcacheWritebackRange(palette, 1024);
    return t;
}

Texture* texture_create(int w, int h, int stride, int rows, Format fmt, void* pixels, uint32_t* palette) {
    if (!pixels || w <= 0 || h <= 0 || w > TEX_LIMIT || h > TEX_LIMIT || (fmt == Format::T8 && !palette)) {
        release(pixels);
        release(palette);
        return nullptr;
    }
    int psm = GU_PSM_8888, bpp = 4;
    switch (fmt) {
        case Format::RGBA8888: break;
        case Format::RGBA4444: psm = GU_PSM_4444, bpp = 2; break;
        case Format::RGB565: psm = GU_PSM_5650, bpp = 2; break;
        case Format::RGBA5551: psm = GU_PSM_5551, bpp = 2; break;
        case Format::T8: psm = GU_PSM_T8, bpp = 1; break;
        case Format::T16: break;
    }
    if (fmt != Format::T8) {
        release(palette);
        palette = nullptr;
    }
    return make_texture(w, h, stride, rows, psm, bpp, pixels, palette);
}

Texture* texture_rgba(int w, int h, const uint32_t* px) {
    int tw = std::max(1, w), th = std::max(1, h);
    if (tw > TEX_LIMIT || th > TEX_LIMIT) return nullptr;
    int stride = (tw + 3) & ~3, rows = (th + 7) & ~7;
    uint8_t* raw = (uint8_t*)alloc((size_t)stride * rows * 4);
    if (!raw) return nullptr;
    size_t bw = (size_t)stride * 4;
    for (int y = 0; y < rows; y++) {
        int sy = std::min(y, th - 1);
        for (int x = 0; x < stride; x++) {
            int sx = std::min(x, tw - 1);
            uint32_t c = w > 0 && h > 0 ? px[(size_t)sy * w + sx] : 0;
            size_t xb = (size_t)x * 4;
            std::memcpy(raw + ((size_t)(y / 8) * (bw / 16) + xb / 16) * 128 + (size_t)(y % 8) * 16 + xb % 16, &c, 4);
        }
    }
    return make_texture(tw, th, stride, rows, GU_PSM_8888, 4, raw, nullptr);
}

Texture* target_create(int w, int h) {
    w = std::max(1, w);
    h = std::max(1, h);
    if (w > TEX_LIMIT || h > TEX_LIMIT) return nullptr;
    Texture* t = new Texture();
    t->w = w;
    t->h = h;
    t->stride = (w + 63) & ~63;
    t->rows = h;
    t->tw = pow2(w);
    t->th = pow2(h);
    t->target = true;
    t->bytes = (size_t)t->stride * h * 4;
    flush();
    if (pool_bytes(t) > POOL_END - POOL_BASE || !resident(t)) {
        delete t;
        return nullptr;
    }
    g_targets.push_back(t);
    t->used = ++g_stamp;
    room(256);
    sceGuDrawBufferList(GU_PSM_8888, (void*)(uintptr_t)t->vram, t->stride);
    sceGuScissor(0, 0, w, h);
    clear_rect(Box{0, 0, w, h}, 0);
    g_target_dirty = true;
    return t;
}

void texture_destroy(Texture* t) {
    if (!t) return;
    if (g_count && g_tex == t) flush();
    if (g_cur == t) set_target(nullptr);
    if (t->target) {
        g_targets.erase(std::remove(g_targets.begin(), g_targets.end(), t), g_targets.end());
        if (t->vram >= 0) pool_give(t->vram, pool_bytes(t));
        t->vram = -1;
    }
    if (g_bound_tex == t) g_bound_tex = nullptr;
    if (g_tex == t) g_tex = nullptr;
    if (g_open) g_garbage.push_back(t);
    else free_texture(t);
}

size_t texture_bytes(const Texture* t) { return t ? t->bytes : 0; }
int texture_width(const Texture* t) { return t ? t->w : 0; }
int texture_height(const Texture* t) { return t ? t->h : 0; }
bool texture_lost(const Texture*) { return false; }

void init() {
    sceKernelDcacheWritebackInvalidateRange(g_list, sizeof(g_list));
    sceGuInit();
    sceGuStart(GU_DIRECT, list_base());
    g_open = true;
    sceGuDrawBuffer(GU_PSM_8888, (void*)0, BUF_W);
    sceGuDispBuffer(SCREEN_W, SCREEN_H, (void*)FB_BYTES, BUF_W);
    sceGuOffset(2048 - (SCREEN_W / 2), 2048 - (SCREEN_H / 2));
    sceGuViewport(2048, 2048, SCREEN_W, SCREEN_H);
    sceGuScissor(0, 0, SCREEN_W, SCREEN_H);
    sceGuEnable(GU_SCISSOR_TEST);
    sceGuDisable(GU_DEPTH_TEST);
    sceGuDepthMask(GU_TRUE);
    sceGuDisable(GU_CULL_FACE);
    sceGuDisable(GU_DITHER);
    sceGuShadeModel(GU_SMOOTH);
    sceGuEnable(GU_BLEND);
    sceGuTexWrap(GU_CLAMP, GU_CLAMP);
    sceGuTexFunc(GU_TFX_MODULATE, GU_TCC_RGBA);
    for (int offset : {0, FB_BYTES}) {
        room(256);
        sceGuDrawBufferList(GU_PSM_8888, (void*)(uintptr_t)offset, BUF_W);
        clear_rect(Box{0, 0, SCREEN_W, SCREEN_H}, 0xFF000000u);
    }
    finish_list();
    sceDisplayWaitVblankStart();
    sceGuDisplay(GU_TRUE);
    g_free.assign(1, {POOL_BASE, POOL_END - POOL_BASE});
    g_draw_offset = 0;
    g_disp_offset = FB_BYTES;
    g_cur = nullptr;
    g_target_dirty = true;
}

void shutdown() {
    flush();
    finish_list();
    sceGuTerm();
}

void begin_frame() {
    flush();
    g_cur = nullptr;
    g_target_dirty = true;
    g_sc = {0, 0, SCREEN_W, SCREEN_H};
    g_scissor_dirty = true;
    g_drawn = true;
    room(256);
    bind();
    clear_rect(g_sc, 0xFF000000u);
}

void end_frame() {
    flush();
    finish_list();
    sceDisplayWaitVblankStart();
    if (!g_drawn) return;
    sceDisplaySetFrameBuf(vram() + g_draw_offset, BUF_W, PSP_DISPLAY_PIXEL_FORMAT_8888, PSP_DISPLAY_SETBUF_IMMEDIATE);
    std::swap(g_draw_offset, g_disp_offset);
    g_drawn = false;
    g_target_dirty = true;
}

const uint32_t* framebuffer() {
    g_shot.resize((size_t)SCREEN_W * SCREEN_H);
    const uint32_t* src = uncached(vram() + g_disp_offset);
    for (int y = 0; y < SCREEN_H; y++) std::memcpy(&g_shot[(size_t)y * SCREEN_W], src + (size_t)y * BUF_W, SCREEN_W * 4);
    return g_shot.data();
}

bool read_pixels(Texture* target, int x, int y, int w, int h, uint32_t* out) {
    if (target && !target->target) return false;
    flush();
    finish_list();
    const uint32_t* src = nullptr;
    int stride = BUF_W, sw = SCREEN_W, sh = SCREEN_H;
    if (!target) {
        src = uncached(vram() + (g_drawn ? g_draw_offset : g_disp_offset));
    } else {
        stride = target->stride;
        sw = target->w;
        sh = target->h;
        if (target->vram >= 0) src = uncached(vram() + target->vram);
        else if (target->pixels) src = uncached(target->pixels);
        else return false;
    }
    for (int j = 0; j < h; j++) {
        for (int i = 0; i < w; i++) {
            int sx = x + i, sy = y + j;
            out[(size_t)j * w + i] = (sx >= 0 && sy >= 0 && sx < sw && sy < sh) ? src[(size_t)sy * stride + sx] : 0;
        }
    }
    return true;
}

void set_target(Texture* t) {
    flush();
    g_cur = t;
    g_target_dirty = true;
    reset_scissor();
}

Texture* current_target() { return g_cur; }

void clear(uint32_t color) {
    flush();
    room(256);
    if (!drawable()) return;
    clear_rect(g_sc, g_cur ? color : (color | 0xFF000000u));
}

void set_scissor(int x, int y, int w, int h) {
    flush();
    int tw = target_w(), th = target_h();
    g_sc.x0 = std::clamp(x, 0, tw);
    g_sc.y0 = std::clamp(y, 0, th);
    g_sc.x1 = std::clamp(x + w, g_sc.x0, tw);
    g_sc.y1 = std::clamp(y + h, g_sc.y0, th);
    g_scissor_dirty = true;
}

void reset_scissor() {
    flush();
    g_sc = {0, 0, target_w(), target_h()};
    g_scissor_dirty = true;
}

void set_mask(bool r, bool g, bool b, bool a) {
    flush();
    g_mask = (r ? 0 : 0xFFu) | (g ? 0 : 0xFF00u) | (b ? 0 : 0xFF0000u) | (a ? 0 : 0xFF000000u);
}

static bool clip_span(float& a0, float& a1, float& t0, float& t1, float lo, float hi) {
    if (a1 <= a0 || a1 <= lo || a0 >= hi) return false;
    float d = (t1 - t0) / (a1 - a0);
    if (a0 < lo) {
        t0 += (lo - a0) * d;
        a0 = lo;
    }
    if (a1 > hi) {
        t1 -= (a1 - hi) * d;
        a1 = hi;
    }
    return true;
}

static inline void clamp_uv(const Texture* t, bool smooth, float& u, float& v) {
    if (!smooth) return;
    u = std::min(u, (float)t->w - 0.5f);
    v = std::min(v, (float)t->h - 0.5f);
}

void quad(Texture* tex, float u0, float v0, float u1, float v1, float x0, float y0, float x1, float y1, uint32_t color, Blend blend, bool smooth) {
    if (tex && tex == g_cur) return;
    if (x1 < x0) {
        std::swap(x0, x1);
        std::swap(u0, u1);
    }
    if (y1 < y0) {
        std::swap(y0, y1);
        std::swap(v0, v1);
    }
    if (!drawable()) return;
    if (!clip_span(x0, x1, u0, u1, (float)g_sc.x0, (float)g_sc.x1) || !clip_span(y0, y1, v0, v1, (float)g_sc.y0, (float)g_sc.y1)) return;
    if (tex) {
        clamp_uv(tex, smooth, u0, v0);
        clamp_uv(tex, smooth, u1, v1);
    }
    Vtx v[2] = {{u0, v0, color, x0, y0, 0}, {u1, v1, color, x1, y1, 0}};
    submit(tex, blend, smooth, GU_SPRITES, v, 2, (int)(color >> 24));
}

void draw(Texture* tex, const Vertex* v, int count, Blend blend, bool smooth) {
    if (tex && tex == g_cur) return;
    if (!drawable()) return;
    float lx = (float)g_sc.x0, ly = (float)g_sc.y0, hx = (float)g_sc.x1, hy = (float)g_sc.y1;
    int n = 0;
    for (int i = 0; i + 2 < count; i += 3) {
        const Vertex* t = v + i;
        float minx = std::min({t[0].x, t[1].x, t[2].x}), maxx = std::max({t[0].x, t[1].x, t[2].x});
        float miny = std::min({t[0].y, t[1].y, t[2].y}), maxy = std::max({t[0].y, t[1].y, t[2].y});
        if (maxx <= lx || maxy <= ly || minx >= hx || miny >= hy) continue;
        if (minx < -REACH || miny < -REACH || maxx > REACH || maxy > REACH) continue;
        for (int k = 0; k < 3; k++) {
            float u = t[k].u, vv = t[k].v;
            if (tex) clamp_uv(tex, smooth, u, vv);
            g_conv[n++] = {u, vv, t[k].color, t[k].x, t[k].y, 0};
        }
        if (n + 3 > MAX_VTX) {
            submit(tex, blend, smooth, GU_TRIANGLES, g_conv, n, (int)(g_conv[0].color >> 24));
            n = 0;
        }
    }
    if (n) submit(tex, blend, smooth, GU_TRIANGLES, g_conv, n, (int)(g_conv[0].color >> 24));
}

}
