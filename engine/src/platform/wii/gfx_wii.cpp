#include "../gfx.h"
#include "wii.h"

#include <gccore.h>
#include <malloc.h>
#include <ogc/conf.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "../platform.h"

namespace gfx {

constexpr size_t FIFO_BYTES = 512 * 1024;
constexpr int EFB_W = 640;
constexpr int EFB_H = 528;
constexpr size_t CHUNK = 65532;
constexpr uint8_t MASK_RGB = 7;
constexpr uint8_t MASK_A = 8;
constexpr uint32_t WHITE = 0xFFFFFFFFu;
constexpr Blend COPY{F_ONE, F_ZERO};

struct Texture {
    int w = 0;
    int h = 0;
    int tw = 0;
    int th = 0;
    uint8_t* data = nullptr;
    size_t bytes = 0;
    bool target = false;
    bool compact = false;
    bool indexed = false;
    int soft = -1;
    GXTexObj obj;
};

struct Vtx {
    float x, y, u, v;
    uint32_t color;
};

struct Cmd {
    Texture* tex;
    Blend blend;
    bool smooth;
    bool quads;
    bool clear;
    uint8_t mask;
    int sx0, sy0, sx1, sy1;
    size_t first;
    size_t count;
};

enum class Tev : uint8_t { Color, Texture, Replace, Konst, Keep };

static GXRModeObj* g_mode = nullptr;
static void* g_xfb[2] = {nullptr, nullptr};
static int g_xfb_index = 0;
static void* g_fifo = nullptr;
static bool g_wide = false;
static bool g_alpha = false;
static bool g_invalidate = false;
static bool g_busy = false;
static bool g_drawn = false;
static Texture g_screen;
static Texture g_scratch;
static uint8_t* g_staging = nullptr;
constexpr size_t STAGING_BYTES = (size_t)profile::TEX_MAX * profile::TEX_MAX * 4;
static Texture* g_cur = &g_screen;
static int g_sx0 = 0, g_sy0 = 0, g_sx1 = SCREEN_W, g_sy1 = SCREEN_H;
static uint8_t g_mask = MASK_RGB | MASK_A;
static std::vector<Cmd> g_cmds;
static std::vector<Vtx> g_verts;
static std::vector<Texture*> g_garbage;

constexpr size_t ARENA_KEEP = 2u << 20;
constexpr uint32_t ARENA_PAGE = 512u << 10;
constexpr size_t ARENA_MIN_BLOCK = 32u << 10;
constexpr uint32_t ARENA_UNIT = 32;
constexpr size_t ARENA_MAX_BLOCKS = 4096;

struct ArenaBlock {
    uint32_t at;
    uint32_t len;
    bool used;
    Texture* owner = nullptr;
};

struct Arena {
    uint8_t* base = nullptr;
    uint32_t size = 0;
    uint32_t free_bytes = 0;
    ArenaBlock blocks[ARENA_MAX_BLOCKS];
    size_t count = 0;
    mutex_t lock = LWP_MUTEX_NULL;
};

static Arena g_arena;

static void arena_init() {
    if (g_arena.base) return;
    u32 level = IRQ_Disable();
    uintptr_t lo = (uintptr_t)SYS_GetArena2Lo(), hi = (uintptr_t)SYS_GetArena2Hi() & ~(uintptr_t)(ARENA_UNIT - 1);
    size_t bytes = hi > lo + ARENA_KEEP ? (hi - lo - ARENA_KEEP) & ~(size_t)(ARENA_UNIT - 1) : 0;
    if (bytes) SYS_SetArena2Hi((void*)(hi - bytes));
    IRQ_Restore(level);
    if (!bytes) return;
    g_arena.base = (uint8_t*)(hi - bytes);
    g_arena.size = (uint32_t)bytes;
    g_arena.free_bytes = (uint32_t)bytes;
    g_arena.blocks[0] = {0, (uint32_t)bytes, false};
    g_arena.count = 1;
    LWP_MutexInit(&g_arena.lock, false);
}

static void* arena_alloc(size_t bytes) {
    if (!g_arena.base) return nullptr;
    uint32_t need = (uint32_t)((bytes + ARENA_UNIT - 1) / ARENA_UNIT * ARENA_UNIT);
    if (need == 0) need = ARENA_UNIT;
    LWP_MutexLock(g_arena.lock);
    size_t best = g_arena.count;
    for (size_t i = 0; i < g_arena.count; i++) {
        const ArenaBlock& b = g_arena.blocks[i];
        if (b.used || b.len < need) continue;
        if (best == g_arena.count || b.len < g_arena.blocks[best].len || (need < ARENA_PAGE && b.len == g_arena.blocks[best].len)) best = i;
        if (b.len == need) break;
    }
    // Pages fill the arena from the bottom and smaller blocks from the top, so the holes pages leave stay whole.
    bool top = need < ARENA_PAGE;
    void* out = nullptr;
    if (best < g_arena.count) {
        ArenaBlock& b = g_arena.blocks[best];
        if (b.len > need && g_arena.count < ARENA_MAX_BLOCKS) {
            std::memmove(&g_arena.blocks[best + 2], &g_arena.blocks[best + 1], (g_arena.count - best - 1) * sizeof(ArenaBlock));
            g_arena.count++;
            if (top) {
                g_arena.blocks[best + 1] = {b.at + b.len - need, need, false};
                b.len -= need;
                best++;
            } else {
                g_arena.blocks[best + 1] = {b.at + need, b.len - need, false};
                b.len = need;
            }
        }
        ArenaBlock& taken = g_arena.blocks[best];
        taken.used = true;
        taken.owner = nullptr;
        g_arena.free_bytes -= taken.len;
        out = g_arena.base + taken.at;
    }
    LWP_MutexUnlock(g_arena.lock);
    return out;
}

static bool arena_owns(const void* p) { return g_arena.base && p >= g_arena.base && p < g_arena.base + g_arena.size; }

static void arena_release(void* p) {
    uint32_t at = (uint32_t)((uint8_t*)p - g_arena.base);
    LWP_MutexLock(g_arena.lock);
    ArenaBlock* blocks = g_arena.blocks;
    size_t i = (size_t)(std::lower_bound(blocks, blocks + g_arena.count, at, [](const ArenaBlock& b, uint32_t v) { return b.at < v; }) - blocks);
    if (i < g_arena.count && blocks[i].at == at && blocks[i].used) {
        blocks[i].used = false;
        blocks[i].owner = nullptr;
        g_arena.free_bytes += blocks[i].len;
        size_t first = i > 0 && !blocks[i - 1].used ? i - 1 : i;
        size_t last = i + 1 < g_arena.count && !blocks[i + 1].used ? i + 1 : i;
        for (size_t k = first + 1; k <= last; k++) blocks[first].len += blocks[k].len;
        std::memmove(&blocks[first + 1], &blocks[last + 1], (g_arena.count - last - 1) * sizeof(ArenaBlock));
        g_arena.count -= last - first;
    }
    LWP_MutexUnlock(g_arena.lock);
}

static bool arena_shrink(void* p, size_t bytes) {
    uint32_t at = (uint32_t)((uint8_t*)p - g_arena.base), keep = (uint32_t)((bytes + ARENA_UNIT - 1) / ARENA_UNIT * ARENA_UNIT);
    LWP_MutexLock(g_arena.lock);
    ArenaBlock* blocks = g_arena.blocks;
    size_t i = (size_t)(std::lower_bound(blocks, blocks + g_arena.count, at, [](const ArenaBlock& b, uint32_t v) { return b.at < v; }) - blocks);
    bool ok = i < g_arena.count && blocks[i].at == at && blocks[i].used && blocks[i].len > keep;
    uint32_t cut = ok ? blocks[i].len - keep : 0;
    if (ok && i + 1 < g_arena.count && !blocks[i + 1].used) {
        blocks[i + 1].at -= cut;
        blocks[i + 1].len += cut;
    } else if (ok && g_arena.count < ARENA_MAX_BLOCKS) {
        std::memmove(&blocks[i + 2], &blocks[i + 1], (g_arena.count - i - 1) * sizeof(ArenaBlock));
        blocks[i + 1] = {at + keep, cut, false};
        g_arena.count++;
    } else {
        ok = false;
    }
    if (ok) {
        blocks[i].len = keep;
        g_arena.free_bytes += cut;
    }
    LWP_MutexUnlock(g_arena.lock);
    return ok;
}

static void arena_own(Texture* t) {
    if (t == &g_screen || t == &g_scratch || !arena_owns(t->data)) return;
    uint32_t at = (uint32_t)(t->data - g_arena.base);
    LWP_MutexLock(g_arena.lock);
    ArenaBlock* blocks = g_arena.blocks;
    size_t i = (size_t)(std::lower_bound(blocks, blocks + g_arena.count, at, [](const ArenaBlock& b, uint32_t v) { return b.at < v; }) - blocks);
    if (i < g_arena.count && blocks[i].at == at && blocks[i].used) blocks[i].owner = t;
    LWP_MutexUnlock(g_arena.lock);
}

static void idle();
static void init_obj(Texture* t, int tw, int th);

// Joins free blocks into one of at least `need` bytes by sliding the textures between them down, choosing the stretch with
// the least to move. Blocks without an owner stay put, as pointers to them are held elsewhere.
static bool arena_compact(size_t need) {
    if (!g_arena.base || g_arena.free_bytes < need) return false;
    idle();
    LWP_MutexLock(g_arena.lock);
    ArenaBlock* blocks = g_arena.blocks;
    size_t from = 0, first = 0, last = 0;
    uint32_t space = 0, moved = 0, least = UINT32_MAX;
    for (size_t i = 0; i < g_arena.count; i++) {
        const ArenaBlock& b = blocks[i];
        if (b.used && !b.owner) {
            from = i + 1;
            space = moved = 0;
            continue;
        }
        (b.used ? moved : space) += b.len;
        while (from < i && (blocks[from].used || space - blocks[from].len >= need)) {
            (blocks[from].used ? moved : space) -= blocks[from].len;
            from++;
        }
        if (space >= need && moved < least) {
            least = moved;
            first = from;
            last = i;
        }
    }
    bool ok = least != UINT32_MAX;
    if (ok) {
        uint32_t at = blocks[first].at, end = blocks[last].at + blocks[last].len;
        size_t n = first;
        for (size_t i = first; i <= last; i++) {
            if (!blocks[i].used) continue;
            ArenaBlock b = blocks[i];
            Texture* t = b.owner;
            if (b.at != at) {
                if (t->target) DCInvalidateRange(t->data, t->bytes);
                std::memmove(g_arena.base + at, t->data, t->bytes);
                t->data = g_arena.base + at;
                DCFlushRange(t->data, t->bytes);
                init_obj(t, t->tw, t->th);
                b.at = at;
            }
            blocks[n++] = b;
            at += b.len;
        }
        blocks[n++] = {at, end - at, false};
        std::memmove(&blocks[n], &blocks[last + 1], (g_arena.count - last - 1) * sizeof(ArenaBlock));
        g_arena.count -= last + 1 - n;
        g_invalidate = true;
    }
    LWP_MutexUnlock(g_arena.lock);
    return ok;
}

void* alloc(size_t bytes) {
    size_t n = bytes ? (bytes + 31) & ~(size_t)31 : 32;
    if (n >= ARENA_MIN_BLOCK) {
        if (void* p = arena_alloc(n)) return p;
        if (n >= ARENA_PAGE && arena_compact(n)) {
            if (void* p = arena_alloc(n)) return p;
        }
        if (n >= ARENA_PAGE && g_arena.base) return nullptr;
    }
    return memalign(32, n);
}

void release(void* p) {
    if (!p) return;
    if (arena_owns(p)) arena_release(p);
    else std::free(p);
}

static inline size_t tile_at(int tw, int x, int y) { return ((size_t)(y >> 2) * (size_t)(tw >> 2) + (size_t)(x >> 2)) * 64 + (size_t)((y & 3) * 4 + (x & 3)) * 2; }

static inline void put_texel(uint8_t* data, int tw, int x, int y, uint32_t c) {
    size_t at = tile_at(tw, x, y);
    data[at] = (uint8_t)(c >> 24);
    data[at + 1] = (uint8_t)c;
    data[at + 32] = (uint8_t)(c >> 8);
    data[at + 33] = (uint8_t)(c >> 16);
}

static inline uint32_t get_texel(const uint8_t* data, int tw, int x, int y) {
    size_t at = tile_at(tw, x, y);
    return rgba(data[at + 1], data[at + 32], data[at + 33], data[at]);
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

static void init_obj(Texture* t, int tw, int th) {
    if (t->indexed) GX_InitTexObjCI(&t->obj, t->data, (u16)tw, (u16)th, GX_TF_CI8, GX_CLAMP, GX_CLAMP, GX_FALSE, GX_TLUT0);
    else GX_InitTexObj(&t->obj, t->data, (u16)tw, (u16)th, t->compact ? GX_TF_RGB5A3 : GX_TF_RGBA8, GX_CLAMP, GX_CLAMP, GX_FALSE);
    GX_InitTexObjLOD(&t->obj, GX_NEAR, GX_NEAR, 0.0f, 0.0f, 0.0f, GX_FALSE, GX_FALSE, GX_ANISO_1);
}

static bool texture_alloc(Texture* t, int w, int h) {
    t->w = w;
    t->h = h;
    t->tw = (w + 3) & ~3;
    t->th = (h + 3) & ~3;
    t->bytes = (size_t)t->tw * t->th * 4;
    t->data = (uint8_t*)alloc(t->bytes);
    return t->data != nullptr;
}

static void texture_ready(Texture* t) {
    arena_own(t);
    DCFlushRange(t->data, t->bytes);
    g_invalidate = true;
    init_obj(t, t->tw, t->th);
}

Texture* texture_create(int w, int h, int stride, int rows, Format fmt, void* pixels, uint32_t* palette) {
    Texture* t = new Texture();
    if (fmt == Format::RGBA8888) {
        t->w = w;
        t->h = h;
        t->tw = stride;
        t->th = rows;
        t->bytes = (size_t)stride * rows * 4;
        t->data = (uint8_t*)pixels;
        release(palette);
    } else {
        if (!texture_alloc(t, w, h)) {
            plat::log("gfx: out of memory for a %dx%d texture", w, h);
            release(pixels);
            release(palette);
            delete t;
            return nullptr;
        }
        const uint8_t* src = (const uint8_t*)pixels;
        int bpp = bpp_of(fmt);
        for (int y = 0; y < t->th; y++) {
            int sy = std::min(y, h - 1);
            for (int x = 0; x < t->tw; x++) put_texel(t->data, t->tw, x, y, expand(fmt, src + ((size_t)sy * stride + std::min(x, w - 1)) * bpp, palette));
        }
        release(pixels);
        release(palette);
    }
    texture_ready(t);
    return t;
}

Texture* texture_rgba(int w, int h, const uint32_t* px) {
    Texture* t = new Texture();
    if (!texture_alloc(t, std::max(1, w), std::max(1, h))) {
        plat::log("gfx: out of memory for a %dx%d texture", w, h);
        delete t;
        return nullptr;
    }
    for (int y = 0; y < t->th; y++) {
        for (int x = 0; x < t->tw; x++) put_texel(t->data, t->tw, x, y, w > 0 && h > 0 ? px[(size_t)std::min(y, h - 1) * w + std::min(x, w - 1)] : 0);
    }
    texture_ready(t);
    return t;
}

Texture* target_create(int w, int h) {
    w = std::max(1, w);
    h = std::max(1, h);
    if (w > profile::TEX_MAX || h > profile::TEX_MAX) {
        plat::log("gfx: a %dx%d target is larger than GX textures allow", w, h);
        return nullptr;
    }
    Texture* t = new Texture();
    if (!texture_alloc(t, w, h)) {
        plat::log("gfx: out of memory for a %dx%d target", w, h);
        delete t;
        return nullptr;
    }
    std::memset(t->data, 0, t->bytes);
    t->target = true;
    texture_ready(t);
    return t;
}

static inline uint16_t pack_texel(int r, int g, int b, int a) {
    if (a >= 248) return (uint16_t)(0x8000 | ((r * 31 + 127) / 255) << 10 | ((g * 31 + 127) / 255) << 5 | (b * 31 + 127) / 255);
    return (uint16_t)(((a * 7 + 127) / 255) << 12 | ((r * 15 + 127) / 255) << 8 | ((g * 15 + 127) / 255) << 4 | (b * 15 + 127) / 255);
}

// Both formats store 4x4 tiles in the same order and the 16-bit ones are half as big, so src and dst may be the same.
static void pack_tiles(const uint8_t* src, uint8_t* dst, size_t tiles) {
    for (size_t n = 0; n < tiles; n++) {
        uint8_t s[64];
        std::memcpy(s, src + n * 64, 64);
        uint16_t* d = (uint16_t*)(dst + n * 32);
        for (int k = 0; k < 16; k++) d[k] = pack_texel(s[k * 2 + 1], s[k * 2 + 32], s[k * 2 + 33], s[k * 2]);
    }
}

constexpr int PALETTE = 256;

// Turns 16-bit texels into palette indices followed by the palette, in place. Leaves them alone if there are too many colours.
static bool index_tiles(uint8_t* data, int stride, int rows) {
    if (stride % 8 || rows % 4) return false;
    size_t count = (size_t)stride * rows;
    const uint16_t* texels = (const uint16_t*)data;
    uint16_t pal[PALETTE] = {}, keys[1024];
    int16_t at[1024];
    std::fill(at, at + 1024, (int16_t)-1);
    int used = 0;
    auto find = [&](uint16_t v) {
        uint32_t h = (v * 40503u >> 6) & 1023;
        while (at[h] >= 0 && keys[h] != v) h = (h + 1) & 1023;
        return h;
    };
    for (size_t i = 0; i < count; i++) {
        if (i && texels[i] == texels[i - 1]) continue;
        uint32_t h = find(texels[i]);
        if (at[h] >= 0) continue;
        if (used == PALETTE) return false;
        keys[h] = texels[i];
        at[h] = (int16_t)used;
        pal[used++] = texels[i];
    }
    // One 8x4 tile of indices comes from two 4x4 tiles of texels next to each other.
    for (size_t n = 0; n < count / 32; n++) {
        uint16_t s[32];
        std::memcpy(s, data + n * 64, 64);
        uint8_t* d = data + n * 32;
        for (int k = 0; k < 16; k++) {
            int to = (k >> 2) * 8 + (k & 3);
            d[to] = (uint8_t)at[find(s[k])];
            d[to + 4] = (uint8_t)at[find(s[k + 16])];
        }
    }
    std::memcpy(data + count, pal, sizeof(pal));
    return true;
}

static size_t indexed_bytes(int stride, int rows) { return (size_t)stride * rows + PALETTE * 2; }

void* staging(size_t bytes) { return bytes <= STAGING_BYTES ? g_staging : nullptr; }

size_t texture_pack(int stride, int rows, void* pixels) {
    uint8_t* p = (uint8_t*)pixels;
    pack_tiles(p, p, (size_t)stride * rows / 16);
    return index_tiles(p, stride, rows) ? indexed_bytes(stride, rows) : (size_t)stride * rows * 2;
}

Texture* texture_compact(int w, int h, int stride, int rows, const void* packed, size_t bytes, void* data) {
    Texture* t = new Texture();
    t->w = w;
    t->h = h;
    t->tw = stride;
    t->th = rows;
    t->bytes = bytes;
    t->data = (uint8_t*)data;
    t->compact = true;
    t->indexed = bytes == indexed_bytes(stride, rows);
    std::memcpy(t->data, packed, bytes);
    texture_ready(t);
    return t;
}

size_t texture_soft(Texture* t) {
    if (t->soft >= 0) return (size_t)t->soft;
    int n = 0;
    size_t tiles = t->compact || t->target ? 0 : t->bytes / 64;
    for (size_t i = 0; i < tiles; i++) {
        const uint8_t* tile = t->data + i * 64;
        for (int k = 0; k < 32; k += 2) n += tile[k] > 0 && tile[k] < 248;
    }
    t->soft = n;
    return (size_t)n;
}

uint32_t texture_texel(const Texture* t, int x, int y) {
    if (!t->compact) return get_texel(t->data, t->tw, x, y);
    int v;
    if (t->indexed) {
        size_t at = ((size_t)(y >> 2) * (size_t)(t->tw >> 3) + (size_t)(x >> 3)) * 32 + (size_t)((y & 3) * 8 + (x & 7));
        v = ((const uint16_t*)(t->data + (size_t)t->tw * t->th))[t->data[at]];
    } else {
        size_t at = ((size_t)(y >> 2) * (size_t)(t->tw >> 2) + (size_t)(x >> 2)) * 16 + (size_t)((y & 3) * 4 + (x & 3));
        v = ((const uint16_t*)t->data)[at];
    }
    if (v & 0x8000) return rgba(((v >> 10) & 31) * 255 / 31, ((v >> 5) & 31) * 255 / 31, (v & 31) * 255 / 31, 255);
    return rgba(((v >> 8) & 15) * 17, ((v >> 4) & 15) * 17, (v & 15) * 17, ((v >> 12) & 7) * 255 / 7);
}

static bool referenced(const Texture* t) {
    for (const Cmd& c : g_cmds) {
        if (c.tex == t) return true;
    }
    return false;
}

static void idle() {
    if (!g_busy) return;
    GX_DrawDone();
    g_busy = false;
}

// Draws already queued for the page read the new format when they run, so only draws the GPU is busy with matter.
bool texture_shrink(Texture* t) {
    if (!t || t->target || t->compact || !arena_owns(t->data)) return false;
    idle();
    t->bytes = texture_pack(t->tw, t->th, t->data);
    t->compact = true;
    t->indexed = t->bytes == indexed_bytes(t->tw, t->th);
    texture_ready(t);
    arena_shrink(t->data, t->bytes);
    return true;
}

void texture_destroy(Texture* t) {
    if (!t || t == &g_screen) return;
    if (g_cur == t) set_target(nullptr);
    if (referenced(t)) {
        g_garbage.push_back(t);
        return;
    }
    idle();
    release(t->data);
    delete t;
}

static void collect_garbage() {
    if (g_garbage.empty()) return;
    idle();
    size_t keep = 0;
    for (Texture* t : g_garbage) {
        if (referenced(t)) {
            g_garbage[keep++] = t;
            continue;
        }
        release(t->data);
        delete t;
    }
    g_garbage.resize(keep);
}

size_t texture_bytes(const Texture* t) { return t ? t->bytes : 0; }
int texture_width(const Texture* t) { return t ? t->w : 0; }
int texture_height(const Texture* t) { return t ? t->h : 0; }
bool texture_lost(const Texture*) { return false; }

static void project(int ox, int oy, int w, int h) {
    Mtx44 m;
    guOrtho(m, (f32)oy, (f32)(oy + h), (f32)ox, (f32)(ox + w), 0.0f, 1.0f);
    GX_LoadProjectionMtx(m, GX_ORTHOGRAPHIC);
    GX_SetViewport(0.0f, 0.0f, (f32)w, (f32)h, 0.0f, 1.0f);
}

static void set_format(bool alpha) {
    if (alpha == g_alpha) return;
    GX_SetPixelFmt(alpha ? GX_PF_RGBA6_Z24 : GX_PF_RGB8_Z24, GX_ZC_LINEAR);
    g_alpha = alpha;
}

static void stage(u8 n, bool textured) {
    if (textured) GX_SetTevOrder(n, GX_TEXCOORD0, GX_TEXMAP0, GX_COLOR0A0);
    else GX_SetTevOrder(n, GX_TEXCOORDNULL, GX_TEXMAP_NULL, GX_COLOR0A0);
    GX_SetTevColorOp(n, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
    GX_SetTevAlphaOp(n, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
}

static void setup_tev(Tev kind, int shape, bool shape_alpha) {
    stage(GX_TEVSTAGE0, kind != Tev::Color && kind != Tev::Konst);
    switch (kind) {
        case Tev::Color:
            GX_SetTevColorIn(GX_TEVSTAGE0, GX_CC_ZERO, GX_CC_ZERO, GX_CC_ZERO, GX_CC_RASC);
            GX_SetTevAlphaIn(GX_TEVSTAGE0, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_RASA);
            break;
        case Tev::Texture:
            GX_SetTevColorIn(GX_TEVSTAGE0, GX_CC_ZERO, GX_CC_TEXC, GX_CC_RASC, GX_CC_ZERO);
            GX_SetTevAlphaIn(GX_TEVSTAGE0, GX_CA_ZERO, GX_CA_TEXA, GX_CA_RASA, GX_CA_ZERO);
            break;
        case Tev::Replace:
            GX_SetTevColorIn(GX_TEVSTAGE0, GX_CC_ZERO, GX_CC_ZERO, GX_CC_ZERO, GX_CC_TEXC);
            GX_SetTevAlphaIn(GX_TEVSTAGE0, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_TEXA);
            break;
        case Tev::Konst:
            GX_SetTevColorIn(GX_TEVSTAGE0, GX_CC_ZERO, GX_CC_ZERO, GX_CC_ZERO, GX_CC_KONST);
            GX_SetTevAlphaIn(GX_TEVSTAGE0, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO);
            break;
        case Tev::Keep:
            GX_SetTevColorIn(GX_TEVSTAGE0, GX_CC_ZERO, GX_CC_TEXC, GX_CC_KONST, GX_CC_ZERO);
            GX_SetTevAlphaIn(GX_TEVSTAGE0, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO);
            break;
    }
    if (!shape) {
        GX_SetNumTevStages(1);
        return;
    }
    stage(GX_TEVSTAGE1, false);
    if (shape == 1) GX_SetTevColorIn(GX_TEVSTAGE1, GX_CC_ZERO, GX_CC_CPREV, GX_CC_CPREV, GX_CC_ZERO);
    else GX_SetTevColorIn(GX_TEVSTAGE1, GX_CC_CPREV, GX_CC_ZERO, GX_CC_CPREV, GX_CC_ZERO);
    if (!shape_alpha) GX_SetTevAlphaIn(GX_TEVSTAGE1, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_APREV);
    else if (shape == 1) GX_SetTevAlphaIn(GX_TEVSTAGE1, GX_CA_ZERO, GX_CA_APREV, GX_CA_APREV, GX_CA_ZERO);
    else GX_SetTevAlphaIn(GX_TEVSTAGE1, GX_CA_APREV, GX_CA_ZERO, GX_CA_APREV, GX_CA_ZERO);
    GX_SetNumTevStages(2);
}

static u8 src_factor(uint8_t f) {
    switch (f) {
        case F_ZERO: return GX_BL_ZERO;
        case F_SRC_ALPHA: return GX_BL_SRCALPHA;
        case F_SRC_ALPHA_SAT: return g_alpha ? GX_BL_SRCALPHA : GX_BL_ZERO;
        case F_INV_SRC_ALPHA: return GX_BL_INVSRCALPHA;
        case F_DST_ALPHA: return g_alpha ? GX_BL_DSTALPHA : GX_BL_ONE;
        case F_INV_DST_ALPHA: return g_alpha ? GX_BL_INVDSTALPHA : GX_BL_ZERO;
        case F_DST_COLOR: return GX_BL_DSTCLR;
        case F_INV_DST_COLOR: return GX_BL_INVDSTCLR;
        default: return GX_BL_ONE;
    }
}

static u8 dst_factor(uint8_t f) {
    switch (f) {
        case F_ONE:
        case F_DST_COLOR: return GX_BL_ONE;
        case F_SRC_COLOR: return GX_BL_SRCCLR;
        case F_INV_SRC_COLOR: return GX_BL_INVSRCCLR;
        case F_SRC_ALPHA: return GX_BL_SRCALPHA;
        case F_SRC_ALPHA_SAT: return g_alpha ? GX_BL_SRCALPHA : GX_BL_ZERO;
        case F_INV_SRC_ALPHA: return GX_BL_INVSRCALPHA;
        case F_DST_ALPHA: return g_alpha ? GX_BL_DSTALPHA : GX_BL_ONE;
        case F_INV_DST_ALPHA: return g_alpha ? GX_BL_INVDSTALPHA : GX_BL_ZERO;
        default: return GX_BL_ZERO;
    }
}

static bool reads_src(uint8_t f) { return f == F_SRC_COLOR || f == F_INV_SRC_COLOR || f == F_SRC_ALPHA || f == F_INV_SRC_ALPHA || f == F_SRC_ALPHA_SAT; }

static void apply_blend(Blend b) {
    if (b == COPY) GX_SetBlendMode(GX_BM_NONE, GX_BL_ONE, GX_BL_ZERO, GX_LO_CLEAR);
    else GX_SetBlendMode(GX_BM_BLEND, src_factor(b.src), dst_factor(b.dst), GX_LO_CLEAR);
}

static void bind(Texture* t, bool smooth) {
    if (g_invalidate) {
        GX_InvalidateTexAll();
        g_invalidate = false;
    }
    GX_InitTexObjFilterMode(&t->obj, smooth ? GX_LINEAR : GX_NEAR, smooth ? GX_LINEAR : GX_NEAR);
    if (t->indexed) {
        GXTlutObj pal;
        GX_InitTlutObj(&pal, t->data + (size_t)t->tw * t->th, GX_TL_RGB5A3, PALETTE);
        GX_LoadTlut(&pal, GX_TLUT0);
    }
    GX_LoadTexObj(&t->obj, GX_TEXMAP0);
}

static void emit(const Vtx* v, size_t n, bool quads) {
    g_busy = true;
    while (n) {
        size_t k = std::min(n, CHUNK);
        GX_Begin(quads ? GX_QUADS : GX_TRIANGLES, GX_VTXFMT0, (u16)k);
        for (size_t i = 0; i < k; i++) {
            GX_Position3f32(v[i].x, v[i].y, -0.5f);
            uint32_t c = v[i].color;
            GX_Color4u8((u8)c, (u8)(c >> 8), (u8)(c >> 16), (u8)(c >> 24));
            GX_TexCoord2f32(v[i].u, v[i].v);
        }
        GX_End();
        v += k;
        n -= k;
    }
}

static void rect(Vtx* q, float x0, float y0, float x1, float y1, float u0, float v0, float u1, float v1, uint32_t c) {
    q[0] = {x0, y0, u0, v0, c};
    q[1] = {x1, y0, u1, v0, c};
    q[2] = {x1, y1, u1, v1, c};
    q[3] = {x0, y1, u0, v1, c};
}

static void copy_efb(void* dst, int w, int h) {
    GX_SetTexCopySrc(0, 0, (u16)w, (u16)h);
    GX_SetTexCopyDst((u16)w, (u16)h, GX_TF_RGBA8, GX_FALSE);
    GX_CopyTex(dst, GX_FALSE);
    GX_PixModeSync();
    g_busy = true;
    g_invalidate = true;
}

static void load(Texture* t, int ox, int oy, int w, int h) {
    GX_SetScissor(0, 0, (u32)w, (u32)h);
    GX_SetColorUpdate(GX_TRUE);
    GX_SetAlphaUpdate(g_alpha ? GX_TRUE : GX_FALSE);
    setup_tev(Tev::Replace, 0, false);
    apply_blend(COPY);
    bind(t, false);
    Vtx q[4];
    float tw = (float)t->tw, th = (float)t->th;
    rect(q, (float)ox, (float)oy, (float)(ox + w), (float)(oy + h), ox / tw, oy / th, (ox + w) / tw, (oy + h) / th, WHITE);
    emit(q, 4, true);
}

static void store(Texture* t, int ox, int oy, int w, int h) {
    if (w == t->tw && h == t->th) {
        copy_efb(t->data, w, h);
        return;
    }
    copy_efb(g_scratch.data, w, h);
    idle();
    DCInvalidateRange(g_scratch.data, (size_t)w * h * 4);
    size_t row = (size_t)(w >> 2) * 64;
    for (int r = 0; r < (h >> 2); r++) {
        uint8_t* dst = t->data + ((size_t)((oy >> 2) + r) * (size_t)(t->tw >> 2) + (size_t)(ox >> 2)) * 64;
        std::memcpy(dst, g_scratch.data + (size_t)r * row, row);
        DCFlushRange(dst, row);
    }
    g_invalidate = true;
}

static void restore(uint8_t rgb, int ox, int oy, int x0, int y0, int x1, int y1, int w, int h) {
    GXColor keep = {(u8)((rgb & 1) ? 0 : 255), (u8)((rgb & 2) ? 0 : 255), (u8)((rgb & 4) ? 0 : 255), 0};
    GX_SetTevKColor(GX_KCOLOR0, keep);
    GX_SetColorUpdate(GX_TRUE);
    GX_SetAlphaUpdate(GX_FALSE);
    Vtx q[4];
    rect(q, (float)(ox + x0), (float)(oy + y0), (float)(ox + x1), (float)(oy + y1), (float)x0 / w, (float)y0 / h, (float)x1 / w, (float)y1 / h, WHITE);
    setup_tev(Tev::Konst, 0, false);
    GX_SetBlendMode(GX_BM_BLEND, GX_BL_ZERO, GX_BL_INVSRCCLR, GX_LO_CLEAR);
    emit(q, 4, true);
    setup_tev(Tev::Keep, 0, false);
    GX_SetBlendMode(GX_BM_BLEND, GX_BL_ONE, GX_BL_ONE, GX_LO_CLEAR);
    bind(&g_scratch, false);
    emit(q, 4, true);
}

static void run(const Cmd& c, int ox, int oy, int w, int h) {
    int x0 = std::max(c.sx0 - ox, 0), y0 = std::max(c.sy0 - oy, 0);
    int x1 = std::min(c.sx1 - ox, w), y1 = std::min(c.sy1 - oy, h);
    if (x1 <= x0 || y1 <= y0) return;
    GX_SetScissor((u32)x0, (u32)y0, (u32)(x1 - x0), (u32)(y1 - y0));
    const Vtx* v = &g_verts[c.first];
    if (c.clear) {
        GX_SetColorUpdate(GX_TRUE);
        GX_SetAlphaUpdate(g_alpha ? GX_TRUE : GX_FALSE);
        setup_tev(Tev::Color, 0, false);
        apply_blend(COPY);
        emit(v, c.count, true);
        return;
    }
    uint8_t rgb = c.mask & MASK_RGB;
    bool alpha = g_alpha && (c.mask & MASK_A);
    if (!rgb && !alpha) return;
    bool partial = rgb && rgb != MASK_RGB;
    if (partial) {
        copy_efb(g_scratch.data, w, h);
        init_obj(&g_scratch, w, h);
    }
    int shape = c.blend.src == F_SRC_COLOR ? 1 : c.blend.src == F_INV_SRC_COLOR ? 2 : 0;
    setup_tev(c.tex ? Tev::Texture : Tev::Color, shape, shape && !reads_src(c.blend.dst));
    apply_blend(c.blend);
    GX_SetColorUpdate(rgb ? GX_TRUE : GX_FALSE);
    GX_SetAlphaUpdate(alpha ? GX_TRUE : GX_FALSE);
    if (c.tex) bind(c.tex, c.smooth);
    emit(v, c.count, c.quads);
    if (partial) restore(rgb, ox, oy, x0, y0, x1, y1, w, h);
}

static bool covers(const Cmd& c, const Texture* t) { return c.clear && c.sx0 <= 0 && c.sy0 <= 0 && c.sx1 >= t->w && c.sy1 >= t->h; }

static void resolve() {
    if (g_cmds.empty()) return;
    Texture* t = g_cur;
    bool keep = !covers(g_cmds.front(), t);
    set_format(t != &g_screen);
    for (int oy = 0; oy < t->th; oy += EFB_H) {
        for (int ox = 0; ox < t->tw; ox += EFB_W) {
            int w = std::min(EFB_W, t->tw - ox), h = std::min(EFB_H, t->th - oy);
            project(ox, oy, w, h);
            if (keep) load(t, ox, oy, w, h);
            for (const Cmd& c : g_cmds) run(c, ox, oy, w, h);
            store(t, ox, oy, w, h);
        }
    }
    g_cmds.clear();
    g_verts.clear();
}

void flush() {
    if (g_mode) resolve();
}

static void present() {
    set_format(false);
    project(0, 0, SCREEN_W, SCREEN_H);
    GX_SetScissor(0, 0, SCREEN_W, SCREEN_H);
    GX_SetColorUpdate(GX_TRUE);
    GX_SetAlphaUpdate(GX_FALSE);
    apply_blend(COPY);
    Vtx q[4];
    if (g_wide) {
        rect(q, 0, 0, (float)SCREEN_W, (float)SCREEN_H, 0, 0, 0, 0, 0xFF000000u);
        setup_tev(Tev::Color, 0, false);
        emit(q, 4, true);
        float w = SCREEN_W * 0.75f, x0 = (SCREEN_W - w) * 0.5f;
        rect(q, x0, 0, x0 + w, (float)SCREEN_H, 0, 0, 1, 1, WHITE);
    } else {
        rect(q, 0, 0, (float)SCREEN_W, (float)SCREEN_H, 0, 0, 1, 1, WHITE);
    }
    setup_tev(Tev::Replace, 0, false);
    bind(&g_screen, g_wide);
    emit(q, 4, true);
    GX_SetCopyFilter(g_mode->aa, g_mode->sample_pattern, GX_TRUE, g_mode->vfilter);
    GX_CopyDisp(g_xfb[g_xfb_index], GX_TRUE);
    GX_SetCopyFilter(GX_FALSE, nullptr, GX_FALSE, nullptr);
    idle();
    VIDEO_SetNextFramebuffer(g_xfb[g_xfb_index]);
    VIDEO_Flush();
    g_xfb_index ^= 1;
}

void init() {
    arena_init();
    VIDEO_Init();
    g_mode = VIDEO_GetPreferredMode(nullptr);
    g_wide = CONF_GetAspectRatio() == CONF_ASPECT_16_9;
    VIDEO_Configure(g_mode);
    for (auto& x : g_xfb) {
        x = MEM_K0_TO_K1(SYS_AllocateFramebuffer(g_mode));
        VIDEO_ClearFrameBuffer(g_mode, x, COLOR_BLACK);
    }
    VIDEO_SetNextFramebuffer(g_xfb[0]);
    VIDEO_SetBlack(FALSE);
    VIDEO_Flush();
    VIDEO_WaitVSync();
    if (g_mode->viTVMode & VI_NON_INTERLACE) VIDEO_WaitVSync();
    g_fifo = memalign(32, FIFO_BYTES);
    std::memset(g_fifo, 0, FIFO_BYTES);
    GX_Init(g_fifo, FIFO_BYTES);
    GXColor black = {0, 0, 0, 255};
    GX_SetCopyClear(black, GX_MAX_Z24);
    GX_SetPixelFmt(GX_PF_RGB8_Z24, GX_ZC_LINEAR);
    g_alpha = false;
    GX_SetDither(GX_DISABLE);
    GX_SetDispCopySrc(0, 0, SCREEN_W, SCREEN_H);
    u32 xfb_h = GX_SetDispCopyYScale(GX_GetYScaleFactor(SCREEN_H, g_mode->xfbHeight));
    GX_SetDispCopyDst(g_mode->fbWidth, (u16)xfb_h);
    GX_SetCopyFilter(GX_FALSE, nullptr, GX_FALSE, nullptr);
    GX_SetFieldMode(g_mode->field_rendering, (g_mode->viHeight == 2 * g_mode->xfbHeight) ? GX_ENABLE : GX_DISABLE);
    GX_SetDispCopyGamma(GX_GM_1_0);
    GX_ClearVtxDesc();
    GX_SetVtxDesc(GX_VA_POS, GX_DIRECT);
    GX_SetVtxDesc(GX_VA_CLR0, GX_DIRECT);
    GX_SetVtxDesc(GX_VA_TEX0, GX_DIRECT);
    GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_POS, GX_POS_XYZ, GX_F32, 0);
    GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_CLR0, GX_CLR_RGBA, GX_RGBA8, 0);
    GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_TEX0, GX_TEX_ST, GX_F32, 0);
    GX_SetNumChans(1);
    GX_SetChanCtrl(GX_COLOR0A0, GX_DISABLE, GX_SRC_REG, GX_SRC_VTX, GX_LIGHTNULL, GX_DF_NONE, GX_AF_NONE);
    GX_SetNumTexGens(1);
    GX_SetTexCoordGen(GX_TEXCOORD0, GX_TG_MTX2x4, GX_TG_TEX0, GX_IDENTITY);
    GX_SetCullMode(GX_CULL_NONE);
    GX_SetClipMode(GX_CLIP_ENABLE);
    GX_SetAlphaUpdate(GX_FALSE);
    GX_SetColorUpdate(GX_TRUE);
    GX_SetTevSwapModeTable(GX_TEV_SWAP0, GX_CH_RED, GX_CH_GREEN, GX_CH_BLUE, GX_CH_ALPHA);
    for (u8 n = GX_TEVSTAGE0; n <= GX_TEVSTAGE1; n++) {
        GX_SetTevSwapMode(n, GX_TEV_SWAP0, GX_TEV_SWAP0);
        GX_SetTevKColorSel(n, GX_TEV_KCSEL_K0);
    }
    Mtx mv;
    guMtxIdentity(mv);
    GX_LoadPosMtxImm(mv, GX_PNMTX0);
    GX_SetCurrentMtx(GX_PNMTX0);
    GX_SetZMode(GX_FALSE, GX_ALWAYS, GX_FALSE);
    GX_SetZCompLoc(GX_TRUE);
    GX_SetAlphaCompare(GX_ALWAYS, 0, GX_AOP_AND, GX_ALWAYS, 0);
    if (!texture_alloc(&g_screen, SCREEN_W, SCREEN_H) || !texture_alloc(&g_scratch, EFB_W, EFB_H)) {
        plat::log("gfx: out of memory for the screen");
        g_mode = nullptr;
        return;
    }
    g_staging = (uint8_t*)alloc(STAGING_BYTES);
    std::memset(g_screen.data, 0, g_screen.bytes);
    g_screen.target = true;
    texture_ready(&g_screen);
    texture_ready(&g_scratch);
    g_cur = &g_screen;
    reset_scissor();
}

void shutdown() {
    if (!g_mode) return;
    GX_DrawDone();
    GX_AbortFrame();
    VIDEO_SetBlack(TRUE);
    VIDEO_Flush();
    VIDEO_WaitVSync();
}

void begin_frame() {
    set_target(nullptr);
    g_drawn = true;
    clear(0xFF000000u);
}

void end_frame() {
    if (!g_mode) return;
    if (g_drawn) {
        set_target(nullptr);
        resolve();
        present();
        g_drawn = false;
    }
    collect_garbage();
}

const uint32_t* framebuffer() { return nullptr; }

bool read_pixels(Texture* target, int x, int y, int w, int h, uint32_t* out) {
    Texture* t = target ? target : &g_screen;
    if (!g_mode || !t->data) return false;
    if (t == g_cur) resolve();
    idle();
    DCInvalidateRange(t->data, t->bytes);
    for (int j = 0; j < h; j++) {
        for (int i = 0; i < w; i++) {
            int sx = x + i, sy = y + j;
            out[(size_t)j * w + i] = (sx >= 0 && sy >= 0 && sx < t->w && sy < t->h) ? get_texel(t->data, t->tw, sx, sy) : 0;
        }
    }
    return true;
}

void set_target(Texture* t) {
    Texture* next = t ? t : &g_screen;
    if (next != g_cur) {
        if (g_mode) resolve();
        g_cmds.clear();
        g_verts.clear();
        g_cur = next;
    }
    reset_scissor();
}

Texture* current_target() { return g_cur == &g_screen ? nullptr : g_cur; }

static bool scissor_empty() { return g_sx1 <= g_sx0 || g_sy1 <= g_sy0; }

static void record(Texture* tex, Blend blend, bool smooth, bool quads, size_t count) {
    if (!g_cmds.empty()) {
        Cmd& c = g_cmds.back();
        if (!c.clear && c.tex == tex && c.blend == blend && c.smooth == smooth && c.quads == quads && c.mask == g_mask && c.sx0 == g_sx0 && c.sy0 == g_sy0 &&
            c.sx1 == g_sx1 && c.sy1 == g_sy1) {
            c.count += count;
            return;
        }
    }
    g_cmds.push_back(Cmd{tex, blend, smooth, quads, false, g_mask, g_sx0, g_sy0, g_sx1, g_sy1, g_verts.size(), count});
}

static void push_rect(float x0, float y0, float x1, float y1, float u0, float v0, float u1, float v1, uint32_t c) {
    size_t at = g_verts.size();
    g_verts.resize(at + 4);
    rect(&g_verts[at], x0, y0, x1, y1, u0, v0, u1, v1, c);
}

void clear(uint32_t color) {
    if (scissor_empty()) return;
    int x0 = g_sx0, y0 = g_sy0, x1 = g_sx1, y1 = g_sy1;
    if (x0 == 0 && y0 == 0 && x1 == g_cur->w && y1 == g_cur->h) {
        g_cmds.clear();
        g_verts.clear();
        x1 = g_cur->tw;
        y1 = g_cur->th;
    }
    g_cmds.push_back(Cmd{nullptr, COPY, false, true, true, g_mask, x0, y0, x1, y1, g_verts.size(), 4});
    push_rect((float)x0, (float)y0, (float)x1, (float)y1, 0, 0, 0, 0, color);
}

void set_scissor(int x, int y, int w, int h) {
    g_sx0 = std::clamp(x, 0, g_cur->w);
    g_sy0 = std::clamp(y, 0, g_cur->h);
    g_sx1 = std::clamp(x + w, g_sx0, g_cur->w);
    g_sy1 = std::clamp(y + h, g_sy0, g_cur->h);
}

void reset_scissor() {
    g_sx0 = 0;
    g_sy0 = 0;
    g_sx1 = g_cur->w;
    g_sy1 = g_cur->h;
}

void set_mask(bool r, bool g, bool b, bool a) { g_mask = (r ? 1 : 0) | (g ? 2 : 0) | (b ? 4 : 0) | (a ? MASK_A : 0); }

static inline float nu(const Texture* t, float u) { return t ? u / (float)t->tw : 0.0f; }
static inline float nv(const Texture* t, float v) { return t ? v / (float)t->th : 0.0f; }

void quad(Texture* tex, float u0, float v0, float u1, float v1, float x0, float y0, float x1, float y1, uint32_t color, Blend blend, bool smooth) {
    if ((tex && tex == g_cur) || scissor_empty()) return;
    record(tex, blend, smooth, true, 4);
    push_rect(x0, y0, x1, y1, nu(tex, u0), nv(tex, v0), nu(tex, u1), nv(tex, v1), color);
}

void draw(Texture* tex, const Vertex* v, int count, Blend blend, bool smooth) {
    count -= count % 3;
    if ((tex && tex == g_cur) || scissor_empty() || count <= 0) return;
    record(tex, blend, smooth, false, (size_t)count);
    for (int i = 0; i < count; i++) g_verts.push_back(Vtx{v[i].x, v[i].y, nu(tex, v[i].u), nv(tex, v[i].v), v[i].color});
}

}

namespace wii {

size_t arena_free() { return gfx::g_arena.free_bytes; }

void* arena_alloc(size_t bytes) { return gfx::arena_alloc(bytes); }

}
