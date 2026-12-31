#include "draw.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>

#include <zlib.h>

#include "../core/bytes.h"
#include "../platform/hot.h"
#include "../platform/platform.h"
#include "../platform/texel.h"
#include "build_info.h"
#include "shader.h"

#if defined(HW_RVL)
#include "../platform/wii/wii.h"
#endif

#if defined(PORT_PNG)
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#include "stb_image.h"
#include "qoi.h"
#endif

#if !defined(__NDS__) && !defined(__3DS__)
#define USAGE_TRACE 1
#else
#define USAGE_TRACE 0
#endif

namespace gm {

DrawState g_draw;

struct TexSlot {
    gfx::Texture* tex = nullptr;
    float lw = 0, lh = 0;
    bool dynamic = false;
    uint64_t used = 0;
    uint64_t seen = 0;
    uint64_t failed = 0;
    bool doomed = false;
#if defined(HW_RVL)
    bool shrunk = false;
    uint32_t order = UINT32_MAX;
#endif
};

struct Surface {
    bool alive = false;
    gfx::Texture* tex = nullptr;
    int w = 0, h = 0;
    float scale = 1;
    float ox = 0, oy = 0;
};

struct Xform {
    float sx = 1, sy = 1;
    float ox = 0, oy = 0;
    float angle = 0;
    float cx = 0, cy = 0;
};

static std::vector<TexSlot> g_slots;
static std::vector<Surface> g_surfaces;
static std::vector<int> g_target_stack;
static Xform g_xf;
static uint64_t g_frame = 1;
#if USAGE_TRACE
static std::vector<char> g_used_items;
#endif
static size_t g_tex_bytes = 0;
static uint64_t g_stat_loads = 0;
static uint64_t g_stat_load_bytes = 0;
static uint64_t g_stat_evictions = 0;
static uint64_t g_stat_failures = 0;
#if defined(__NDS__)
static size_t g_tex_budget = 512u << 10;
#else
static size_t g_tex_budget = 256u << 20;
#endif
static float g_win_ox = 0, g_win_oy = 0;
static gfx::Texture* g_base_target = nullptr;

struct Silhouette {
    gfx::Texture* src = nullptr;
    gfx::Texture* tex = nullptr;
    int x = 0, y = 0, w = 0, h = 0;
    uint64_t used = 0;
};

struct Snapshot {
    gfx::Texture* src = nullptr;
    gfx::Texture* tex = nullptr;
    uint64_t serial = 0, frame = 0;
};

struct SpriteFont {
    int font;
    int sprite;
    bool prop;
};

struct Texels {
    gfx::Texture* tex = nullptr;
    int page = -1;
    int w = 0, h = 0;
    bool live = false;
    uint64_t used = 0, serial = 0;
    std::vector<uint32_t> px;
    std::vector<uint8_t> raw;
    uint32_t pal[256];
    bool paletted = false;
    int stride = 0, rows = 0;
    gfx::Format fmt = gfx::Format::RGBA8888;
    size_t bytes() const { return px.size() * 4 + raw.size() + (paletted ? sizeof pal : 0); }
};

static std::vector<std::unique_ptr<Texels>> g_texels;
static size_t g_texel_bytes = 0;
static uint64_t g_texel_stamp = 0;
static std::vector<gfx::Texture*> g_shaded;
constexpr int MAX_SHADER_STEP = 16;
constexpr size_t SHADED_BYTES = 8u << 20;
constexpr size_t CALIBRATE_MIN_COST = 64;
static size_t g_shaded_bytes = 0;
static double g_shader_credit = profile::SHADER_US * 8.0;
static double g_shader_ns = profile::SHADER_NS;

static std::vector<Silhouette> g_sils;
static std::vector<SpriteFont> g_sprite_fonts;
static size_t g_sil_bytes = 0;
static Snapshot g_snap;
static int g_clip[4] = {0, 0, -1, -1};
static uint64_t g_alpha_serial = 1;
static double g_world[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
static double g_view_mat[16], g_proj_mat[16], g_vp[16];
static bool g_world_on = false, g_custom_vp = false;
static double g_proj_rect[4] = {0, 0, 0, 0};
static double g_saved_rect[4] = {0, 0, 0, 0};

static void texels_forget(gfx::Texture* t) {
    for (size_t i = 0; i < g_texels.size(); i++) {
        if (g_texels[i]->page >= 0 || g_texels[i]->tex != t) continue;
        g_texel_bytes -= std::min(g_texel_bytes, g_texels[i]->bytes());
        g_texels.erase(g_texels.begin() + (std::ptrdiff_t)i);
        return;
    }
}

static void shaded_release() {
    g_texel_stamp++;
    for (gfx::Texture* t : g_shaded) gfx::texture_destroy(t);
    g_shaded.clear();
    g_shaded_bytes = 0;
    g_shader_credit = std::min(g_shader_credit + profile::SHADER_US, profile::SHADER_US * 24.0);
}

static void forget(gfx::Texture* t) {
    texels_forget(t);
    for (size_t i = 0; i < g_sils.size();) {
        if (g_sils[i].src != t) {
            i++;
            continue;
        }
        g_sil_bytes -= std::min(g_sil_bytes, gfx::texture_bytes(g_sils[i].tex));
        gfx::texture_destroy(g_sils[i].tex);
        g_sils[i] = g_sils.back();
        g_sils.pop_back();
    }
    if (g_snap.src == t) g_snap.src = nullptr;
}

static void drop(gfx::Texture* t) {
    forget(t);
    gfx::texture_destroy(t);
}

static void clip(int x, int y, int w, int h) {
    g_clip[0] = x;
    g_clip[1] = y;
    g_clip[2] = w;
    g_clip[3] = h;
    gfx::set_scissor(x, y, w, h);
}

static void unclip() {
    g_clip[2] = -1;
    gfx::reset_scissor();
}

static void bind(gfx::Texture* t) {
    gfx::set_target(t);
    g_clip[2] = -1;
}

void apply_write_mask() { gfx::set_mask(g_draw.write[0], g_draw.write[1], g_draw.write[2], g_draw.write[3]); }

template <class F>
static void offscreen(gfx::Texture* t, F fn) {
    gfx::Texture* prev = gfx::current_target();
    int saved[4] = {g_clip[0], g_clip[1], g_clip[2], g_clip[3]};
    gfx::set_target(t);
    gfx::set_mask(true, true, true, true);
    fn();
    gfx::set_target(prev);
    if (saved[2] >= 0) gfx::set_scissor(saved[0], saved[1], saved[2], saved[3]);
    apply_write_mask();
}

static void free_effects() {
    for (Silhouette& s : g_sils) gfx::texture_destroy(s.tex);
    g_sils.clear();
    g_sil_bytes = 0;
    if (g_snap.tex) gfx::texture_destroy(g_snap.tex);
    g_snap = Snapshot();
}

static uint32_t argb(uint32_t c, double a) {
    if (a >= 1.0) return (c & 0xFFFFFFu) | 0xFF000000u;
    int al = (int)std::lround(std::clamp(a, 0.0, 1.0) * 255.0);
    return (c & 0xFFFFFFu) | ((uint32_t)al << 24);
}

void reset_draw_state() {
    g_draw = DrawState();
    for (size_t i = 1; i < g_surfaces.size(); i++) surface_free((int)i);
    g_target_stack.clear();
    for (int k = 0; k < 16; k++) g_world[k] = k % 5 == 0 ? 1 : 0;
    g_world_on = false;
    g_custom_vp = false;
    apply_write_mask();
}

static size_t target_bytes() {
#if defined(__NDS__)
    size_t n = gfx::texture_bytes(g_snap.tex);
    for (const Surface& s : g_surfaces) n += gfx::texture_bytes(s.tex);
    return n;
#else
    return 0;
#endif
}

static bool over_vram(size_t need) { return g_tex_bytes + target_bytes() + need > g_tex_budget; }

static bool over_heap(size_t need) {
#if defined(HW_RVL)
    (void)need;
    return false;
#else
    size_t limit = plat::heap_limit();
    if (!limit) return false;
    return plat::heap_used() + profile::HEAP_RESERVE + need > limit;
#endif
}

static bool on_screen(const TexSlot& s) {
#if defined(__NDS__)
    return s.used + 1 >= g_frame;
#else
    return s.used == g_frame;
#endif
}

static bool g_doomed = false;
static bool g_load_deferred = false;

static void doom_shown(size_t need) {
#if defined(__NDS__)
    size_t got = 0;
    for (const TexSlot& s : g_slots) {
        if (s.doomed && s.tex) got += gfx::texture_bytes(s.tex);
    }
    while (got < need) {
        int best = -1;
        for (size_t i = 0; i < g_slots.size(); i++) {
            const TexSlot& s = g_slots[i];
            if (!s.tex || s.dynamic || s.doomed || s.used + 1 != g_frame) continue;
            if (best < 0 || gfx::texture_bytes(s.tex) > gfx::texture_bytes(g_slots[best].tex)) best = (int)i;
        }
        if (best < 0) break;
        g_slots[best].doomed = true;
        got += gfx::texture_bytes(g_slots[best].tex);
    }
    g_doomed = true;
    g_load_deferred = true;
#else
    (void)need;
#endif
}

// Set for the rest of the room once its pages do not all fit: from then on only sprites in view load theirs.
static bool g_crowded = false;
#if defined(HW_RVL)
static uint32_t g_order = 0;
static constexpr uint64_t STAY_OUT_FRAMES = 60;
static constexpr uint64_t IDLE_FRAMES = 120;
static uint64_t g_room_frame = 0;
#endif
static int g_crowded_room = -1;

static void crowded_reset() {
    int room = R ? R->room : -1;
#if defined(HW_RVL)
    g_order = 0;
#endif
    if (room == g_crowded_room) return;
#if defined(HW_RVL)
    for (TexSlot& s : g_slots) {
        s.failed = 0;
        s.order = UINT32_MAX;
    }
    g_room_frame = g_frame;
#endif
    g_crowded_room = room;
    g_crowded = false;
}

static void drop_doomed() {
    crowded_reset();
    if (!g_doomed) return;
    g_doomed = false;
    for (size_t i = 0; i < g_slots.size(); i++) {
        TexSlot& s = g_slots[i];
        if (!s.doomed) continue;
        s.doomed = false;
        if (!s.tex || on_screen(s)) continue;
        size_t bytes = gfx::texture_bytes(s.tex);
        plat::log("texture page %d evicted once off screen: %u KB", (int)i, (unsigned)(bytes >> 10));
        g_stat_evictions++;
        g_tex_bytes -= bytes;
        drop(s.tex);
        s.tex = nullptr;
    }
}

static bool evict_one(const char* why) {
    int best = -1;
    for (size_t i = 0; i < g_slots.size(); i++) {
        TexSlot& s = g_slots[i];
        if (!s.tex || s.dynamic || on_screen(s)) continue;
        if (best < 0 || s.used < g_slots[best].used) best = (int)i;
    }
    if (best < 0) return false;
    size_t bytes = gfx::texture_bytes(g_slots[best].tex);
    plat::log("texture page %d evicted for %s: %u KB, idle %u frames", best, why, (unsigned)(bytes >> 10), (unsigned)(g_frame - g_slots[best].used));
    g_stat_evictions++;
    g_tex_bytes -= bytes;
    drop(g_slots[best].tex);
    g_slots[best].tex = nullptr;
    return true;
}

static void evict(size_t vram, size_t heap) {
    while (over_vram(vram)) {
        if (!evict_one("budget")) {
            doom_shown(g_tex_bytes + target_bytes() + vram - g_tex_budget);
            break;
        }
    }
    while (over_heap(heap)) {
        size_t want = plat::heap_used() + profile::HEAP_RESERVE + heap - plat::heap_limit();
        if (memory_trim(want) > 0) continue;
#if defined(__NDS__)
        break;
#else
        if (!evict_one("memory")) break;
#endif
    }
}

static size_t evict_lru(size_t need) {
    size_t freed = memory_trim(need);
#if !defined(__NDS__)
    while (freed < need) {
        int best = -1;
        for (size_t i = 0; i < g_slots.size(); i++) {
            TexSlot& s = g_slots[i];
            if (!s.tex || s.dynamic || s.used == g_frame) continue;
            if (best < 0 || s.used < g_slots[best].used) best = (int)i;
        }
        if (best < 0) break;
        size_t bytes = gfx::texture_bytes(g_slots[best].tex);
        plat::log("texture page %d evicted for memory: %u KB, idle %u frames", best, (unsigned)(bytes >> 10), (unsigned)(g_frame - g_slots[best].used));
        g_stat_evictions++;
        g_tex_bytes -= bytes;
        freed += bytes;
        drop(g_slots[best].tex);
        g_slots[best].tex = nullptr;
    }
#endif
    return freed;
}

static bool drop_idle_texels() {
    int best = -1;
    for (size_t i = 0; i < g_texels.size(); i++) {
        if (g_texels[i]->used == g_texel_stamp || !g_texels[i]->bytes()) continue;
        if (best < 0 || g_texels[i]->used < g_texels[best]->used) best = (int)i;
    }
    if (best < 0) return false;
    g_texel_bytes -= std::min(g_texel_bytes, g_texels[best]->bytes());
    g_texels.erase(g_texels.begin() + best);
    return true;
}

// Frees something so that a block of `need` bytes may fit: first a page that has been off screen for a while and leaves
// a big enough hole, then shader copies, then a page only used outside the view, then any page this frame has not drawn.
static bool evict_for(size_t need, bool last_frame_too = true) {
#if defined(__NDS__)
    (void)need;
    (void)last_frame_too;
    return false;
#else
    auto oldest = [&](uint64_t TexSlot::*stamp, size_t least) {
        int best = -1;
        for (size_t i = 0; i < g_slots.size(); i++) {
            const TexSlot& s = g_slots[i];
            if (!s.tex || s.dynamic || s.*stamp + 1 >= g_frame || gfx::texture_bytes(s.tex) < least) continue;
            if (best < 0 || s.*stamp < g_slots[best].*stamp) best = (int)i;
        }
        return best;
    };
    int best = oldest(&TexSlot::used, need);
    if (best < 0) {
        if (drop_idle_texels()) return true;
        g_crowded = true;
        best = oldest(&TexSlot::seen, need);
        if (best < 0) best = oldest(&TexSlot::seen, 0);
        if (best < 0) return last_frame_too && evict_one("space");
    }
    size_t bytes = gfx::texture_bytes(g_slots[best].tex);
    plat::log("texture page %d evicted for space: %u KB, idle %u frames", best, (unsigned)(bytes >> 10), (unsigned)(g_frame - g_slots[best].used));
    g_stat_evictions++;
    g_tex_bytes -= bytes;
    drop(g_slots[best].tex);
    g_slots[best].tex = nullptr;
    return true;
#endif
}

#if defined(HW_RVL)
// Drops the page that has gone unused the longest, but only one this room has not drawn or not for a while. A page that was
// drawn a few frames ago is likely part of an animation, and would be read from the card again right away.
static bool evict_idle() {
    int best = -1;
    for (size_t i = 0; i < g_slots.size(); i++) {
        const TexSlot& s = g_slots[i];
        if (!s.tex || s.dynamic || s.used == g_frame || (s.used >= g_room_frame && s.used + IDLE_FRAMES >= g_frame)) continue;
        if (best < 0 || s.used < g_slots[best].used) best = (int)i;
    }
    if (best < 0) return drop_idle_texels();
    TexSlot& s = g_slots[best];
    size_t bytes = gfx::texture_bytes(s.tex);
    plat::log("texture page %d evicted for space: %u KB, idle %u frames", best, (unsigned)(bytes >> 10), (unsigned)(g_frame - s.used));
    g_stat_evictions++;
    g_tex_bytes -= bytes;
    drop(s.tex);
    s.tex = nullptr;
    return true;
}

// Packs the page that loses the least: one without soft edges if there is any, then the biggest.
static bool shrink_one() {
    int best = -1;
    size_t best_soft = 0, best_bytes = 0;
    for (size_t i = 0; i < g_slots.size(); i++) {
        const TexSlot& s = g_slots[i];
        if (!s.tex || s.dynamic || s.shrunk) continue;
        size_t soft = gfx::texture_soft(s.tex), bytes = gfx::texture_bytes(s.tex);
        if (best >= 0 && (soft > best_soft || (soft == best_soft && bytes <= best_bytes))) continue;
        best = (int)i;
        best_soft = soft;
        best_bytes = bytes;
    }
    if (best < 0) return false;
    TexSlot& s = g_slots[best];
    s.shrunk = true;
    if (gfx::texture_shrink(s.tex)) g_tex_bytes -= best_bytes - gfx::texture_bytes(s.tex);
    plat::log("texture page %d packed: %u KB", best, (unsigned)(gfx::texture_bytes(s.tex) >> 10));
    return true;
}

// When not even packed pages fit, what the frame draws last (text, faces, menus) matters more than the backdrop it draws
// first. The earliest page gives way, unless that is the one asking, and stays out for a while so pages do not keep swapping.
static bool take_earliest(size_t need, uint32_t order) {
    auto earliest = [&](size_t least) {
        int best = -1;
        for (size_t i = 0; i < g_slots.size(); i++) {
            const TexSlot& s = g_slots[i];
            if (!s.tex || s.dynamic || s.order >= order || gfx::texture_bytes(s.tex) < least) continue;
            bool shading = false;
            for (const std::unique_ptr<Texels>& e : g_texels) shading |= e->page == (int)i && e->used == g_texel_stamp;
            if (!shading && (best < 0 || s.order < g_slots[best].order)) best = (int)i;
        }
        return best;
    };
    int best = earliest(need);
    if (best < 0) best = earliest(0);
    if (best < 0) return false;
    TexSlot& s = g_slots[best];
    size_t bytes = gfx::texture_bytes(s.tex);
    plat::log("texture page %d gives way: %u KB", best, (unsigned)(bytes >> 10));
    gfx::flush();
    g_stat_evictions++;
    g_tex_bytes -= bytes;
    drop(s.tex);
    s.tex = nullptr;
    s.failed = g_frame + STAY_OUT_FRAMES;
    return true;
}

// Packing costs some colour depth once, dropping a page still in use costs a load every time it comes back.
static bool make_room(size_t need, uint32_t order = UINT32_MAX) {
    if (evict_idle()) return true;
    g_crowded = true;
    return shrink_one() || evict_for(need, false) || take_earliest(need, order);
}
#else
static bool make_room(size_t need) { return evict_for(need); }
#endif

static gfx::Texture* make_target(int w, int h) {
    gfx::Texture* t = gfx::target_create(w, h);
    if (w > profile::TEX_MAX || h > profile::TEX_MAX) return t;
    size_t need = (size_t)std::max(1, w) * std::max(1, h) * 4;
    while (!t && make_room(need)) t = gfx::target_create(w, h);
    return t;
}

template <class F>
static bool with_room(size_t need, F fn) {
    for (;;) {
        try {
            return fn();
        } catch (const std::bad_alloc&) {
            if (!make_room(need)) return false;
        }
    }
}

#if defined(HW_RVL)
static bool inflate_page(const Page& p, void* dst);

static gfx::Texture* load_compact(const Page& p, uint32_t order) {
    void* stage = (gfx::Format)p.format == gfx::Format::RGBA8888 ? gfx::staging((size_t)p.raw) : nullptr;
    if (!stage || !with_room((size_t)p.size, [&] { return inflate_page(p, stage); })) return nullptr;
    size_t bytes = gfx::texture_pack(p.stride, p.rows, stage);
    void* data = gfx::alloc(bytes);
    while (!data && make_room(bytes, order)) data = gfx::alloc(bytes);
    return data ? gfx::texture_compact(p.w, p.h, p.stride, p.rows, stage, bytes, data) : nullptr;
}
#endif

static void out_of_texture_memory(int page, size_t need) {
    size_t freed = evict_lru(need);
    plat::log("texture page %d: no memory for %u KB (textures %u KB, heap used %u KB), freed %u KB for the next frame", page, (unsigned)(need >> 10),
              (unsigned)(g_tex_bytes >> 10), (unsigned)(plat::heap_used() >> 10), (unsigned)(freed >> 10));
}

TextureStats texture_stats() {
    TextureStats s;
    s.bytes = g_tex_bytes;
    for (const TexSlot& sl : g_slots) {
        if (sl.tex && !sl.dynamic) s.resident++;
    }
    s.loads = g_stat_loads;
    s.load_bytes = g_stat_load_bytes;
    s.evictions = g_stat_evictions;
    s.failures = g_stat_failures;
    return s;
}

void texture_page_drop_all() {
    for (TexSlot& s : g_slots) {
        if (s.tex && !s.dynamic) {
            g_tex_bytes -= gfx::texture_bytes(s.tex);
            drop(s.tex);
            s.tex = nullptr;
        }
    }
}

void texture_cache_trim() { evict(0, 0); }

#if defined(HW_RVL)
// This can run while any list here or in the renderer is growing, so it never flushes draws, and for the small blocks those
// lists use it only shrinks pages.
static bool reclaim(size_t need) {
    bool large = need >= (64u << 10);
    return (large && evict_idle()) || shrink_one() || (large && evict_for(need, false));
}
#endif

void texture_slots_reset() {
#if defined(HW_RVL)
    wii::set_reclaim(reclaim);
#endif
    for (TexSlot& s : g_slots) {
        if (s.tex) {
            g_tex_bytes -= std::min(g_tex_bytes, gfx::texture_bytes(s.tex));
            drop(s.tex);
        }
    }
    g_slots.clear();
    g_texels.clear();
    g_texel_bytes = 0;
    shaded_release();
}

void draw_shutdown() {
    reset_draw_state();
    free_effects();
    g_sprite_fonts.clear();
    texture_slots_reset();
    if (!g_surfaces.empty() && g_surfaces[0].tex) drop(g_surfaces[0].tex);
    g_surfaces.clear();
    g_tex_bytes = 0;
    g_base_target = nullptr;
}

#if defined(__NDS__)
namespace {

constexpr size_t Z_ARENA = 48u << 10;
constexpr size_t Z_CHUNK = 4096;

uint8_t* g_z_arena = nullptr;
uint8_t* g_z_chunk = nullptr;
size_t g_z_at = 0;

voidpf z_alloc(voidpf, uInt items, uInt size) {
    size_t n = ((size_t)items * size + 7) & ~(size_t)7;
    if (g_z_at + n > Z_ARENA) return Z_NULL;
    void* p = g_z_arena + g_z_at;
    g_z_at += n;
    return p;
}

void z_free(voidpf, voidpf) {}

}

static bool inflate_page(const Page& p, void* dst) {
    if (!g_z_arena) {
        g_z_arena = (uint8_t*)std::malloc(Z_ARENA + Z_CHUNK);
        if (!g_z_arena) return false;
        g_z_chunk = g_z_arena + Z_ARENA;
    }
    g_z_at = 0;
    z_stream zs;
    std::memset(&zs, 0, sizeof(zs));
    zs.zalloc = z_alloc;
    zs.zfree = z_free;
    if (inflateInit(&zs) != Z_OK) return false;
    zs.next_out = (Bytef*)dst;
    zs.avail_out = (uInt)p.raw;
    int64_t at = p.at;
    int64_t left = p.size;
    int rc = Z_OK;
    while (rc == Z_OK) {
        if (zs.avail_in == 0) {
            if (left <= 0) break;
            size_t n = (size_t)std::min<int64_t>(left, (int64_t)Z_CHUNK);
            if (!read_range(*g_game, at, g_z_chunk, n)) break;
            zs.next_in = g_z_chunk;
            zs.avail_in = (uInt)n;
            at += (int64_t)n;
            left -= (int64_t)n;
        }
        rc = inflate(&zs, Z_NO_FLUSH);
    }
    bool ok = rc == Z_STREAM_END && zs.total_out == (uLong)p.raw;
    inflateEnd(&zs);
    return ok;
}
#else
static bool inflate_page(const Page& p, void* dst) {
    std::vector<uint8_t> packed((size_t)p.size);
    if (packed.empty() || !read_range(*g_game, p.at, packed.data(), packed.size())) return false;
    uLongf len = (uLongf)p.raw;
    return uncompress((Bytef*)dst, &len, packed.data(), (uLong)packed.size()) == Z_OK;
}
#endif

static bool g_vram_refused = false;
static constexpr uint64_t LOAD_RETRY_FRAMES = 6;

static gfx::Texture* load_page(int index) {
    Game& g = *g_game;
    g_vram_refused = false;
    if (index < 0 || index >= (int)g.pages.size()) return nullptr;
    const Page& p = g.pages[index];
    gfx::Texture* t = nullptr;
    if (p.png) {
#if defined(PORT_PNG)
        std::vector<uint8_t> raw((size_t)std::max<int64_t>(p.size, 0));
        if (raw.empty() || !read_range(g, p.at, raw.data(), raw.size())) return nullptr;
        int w, h;
        uint8_t* px = gm_texture_decode(raw.data(), raw.size(), &w, &h);
        if (!px) return nullptr;
        evict((size_t)w * h * 4, (size_t)w * h * 4);
        t = gfx::texture_rgba(w, h, (const uint32_t*)px);
        std::free(px);
#endif
    } else {
        const size_t stage = gfx::SCRATCH_PERSISTENT ? 0 : (size_t)p.raw;
        uint32_t* pal = nullptr;
        if (p.pal_at) {
            pal = (uint32_t*)gfx::alloc(1024);
            if (!pal) {
                out_of_texture_memory(index, stage + 1024);
                return nullptr;
            }
            if (!read_range(g, p.pal_at, pal, 1024)) {
                gfx::release(pal);
                return nullptr;
            }
            for (int k = 0; k < 256; k++) pal[k] = bytes::le32((const uint8_t*)&pal[k]);
        }
        evict((size_t)p.raw, stage + (pal ? 1024 : 0));
        void* buf = gfx::scratch((size_t)p.raw);
#if defined(HW_RVL)
        while (!buf && evict_idle()) buf = gfx::scratch((size_t)p.raw);
        if (!buf) {
            gfx::Texture* c = load_compact(p, g_slots[index].order);
            gfx::release(pal);
            if (c) g_tex_bytes += gfx::texture_bytes(c);
            return c;
        }
#else
        while (!buf && evict_for((size_t)p.raw)) buf = gfx::scratch((size_t)p.raw);
#endif
        if (!buf) {
            gfx::release(pal);
            out_of_texture_memory(index, stage + (pal ? 1024 : 0));
            return nullptr;
        }
        if (!with_room((size_t)p.size, [&] { return inflate_page(p, buf); })) {
            gfx::release(buf);
            gfx::release(pal);
            return nullptr;
        }
        t = gfx::texture_create(p.w, p.h, p.stride, p.rows, (gfx::Format)p.format, buf, pal);
        g_vram_refused = !t;
    }
    if (t) g_tex_bytes += gfx::texture_bytes(t);
    return t;
}

static TexSlot* slot(int page, bool visible = true) {
    if (g_slots.size() < g_game->pages.size()) {
        size_t old = g_slots.size();
        g_slots.resize(g_game->pages.size());
        for (size_t i = old; i < g_slots.size(); i++) {
            g_slots[i].lw = (float)g_game->pages[i].lw;
            g_slots[i].lh = (float)g_game->pages[i].lh;
        }
    }
    if (page < 0 || page >= (int)g_slots.size()) return nullptr;
    TexSlot& s = g_slots[page];
    if (!s.tex && !s.dynamic && g_frame >= s.failed) {
        double t0 = plat::time_seconds();
        g_load_deferred = false;
#if defined(HW_RVL)
        s.shrunk = false;
#endif
        s.tex = load_page(page);
#if defined(__NDS__)
        for (int tries = 0; !s.tex && g_vram_refused && tries < 8 && evict_one("fragmentation"); tries++) s.tex = load_page(page);
        if (!s.tex && g_vram_refused) doom_shown(g_game->pages[page].raw);
#else
        for (int tries = 0; !s.tex && g_vram_refused && tries < 8 && evict_for((size_t)g_game->pages[page].raw); tries++) s.tex = load_page(page);
#endif
        if (s.tex) {
            size_t bytes = gfx::texture_bytes(s.tex);
            g_stat_loads++;
            g_stat_load_bytes += bytes;
            plat::log("texture page %d loaded: %u KB in %d ms, textures now %u KB", page, (unsigned)(bytes >> 10), (int)((plat::time_seconds() - t0) * 1000),
                      (unsigned)(g_tex_bytes >> 10));
        } else {
            g_stat_failures++;
            if (g_load_deferred) {
                plat::log("texture page %d waits for pages on screen", page);
                s.failed = g_frame + 1;
            } else {
                if (g_frame > s.failed + 1) plat::log("texture page %d failed to load", page);
#if defined(HW_RVL)
                s.failed = g_frame + STAY_OUT_FRAMES;
#else
                s.failed = g_frame + LOAD_RETRY_FRAMES;
#endif
            }
        }
    }
    if (!s.tex) return nullptr;
    s.used = g_frame;
    if (visible) s.seen = g_frame;
#if defined(HW_RVL)
    if (visible) s.order = ++g_order;
#endif
    return &s;
}

void dynamic_page_free(void* tex) {
    for (size_t i = 0; i < g_slots.size(); i++) {
        if (g_slots[i].dynamic && g_slots[i].tex == tex) {
            drop(g_slots[i].tex);
            g_slots[i].tex = nullptr;
            return;
        }
    }
    drop((gfx::Texture*)tex);
}

static int add_dynamic_page(gfx::Texture* t, float lw, float lh) {
    slot(-1);
    for (size_t i = g_game->pages.size(); i < g_slots.size(); i++) {
        if (!g_slots[i].tex && g_slots[i].dynamic) {
            g_slots[i].tex = t;
            g_slots[i].lw = lw;
            g_slots[i].lh = lh;
            return (int)i;
        }
    }
    TexSlot s;
    s.tex = t;
    s.lw = lw;
    s.lh = lh;
    s.dynamic = true;
    g_slots.push_back(s);
    return (int)g_slots.size() - 1;
}

static void project(float& x, float& y) {
    const double* w = g_world;
    double wx = w[0] * x + w[4] * y + w[12], wy = w[1] * x + w[5] * y + w[13];
    if (!g_custom_vp) {
        x = (float)wx;
        y = (float)wy;
        return;
    }
    double wz = w[2] * x + w[6] * y + w[14];
    const double* m = g_vp;
    double cx = m[0] * wx + m[4] * wy + m[8] * wz + m[12];
    double cy = m[1] * wx + m[5] * wy + m[9] * wz + m[13];
    double cw = m[3] * wx + m[7] * wy + m[11] * wz + m[15];
    if (std::fabs(cw) < 1e-6) cw = cw < 0 ? -1e-6 : 1e-6;
    x = (float)(g_proj_rect[0] + (cx / cw + 1) * 0.5 * g_proj_rect[2]);
    y = (float)(g_proj_rect[1] + (cy / cw + 1) * 0.5 * g_proj_rect[3]);
}

static inline bool flat() { return g_xf.angle == 0 && !g_world_on && !g_custom_vp; }

static inline void map(float& x, float& y) {
    if (g_world_on || g_custom_vp) project(x, y);
    if (g_xf.angle != 0) {
        float dx = x - g_xf.cx, dy = y - g_xf.cy;
        float r = g_xf.angle * (float)M_PI / 180.0f;
        float c = std::cos(r), s = std::sin(r);
        x = g_xf.cx + dx * c - dy * s;
        y = g_xf.cy + dx * s + dy * c;
    }
    x = x * g_xf.sx + g_xf.ox;
    y = y * g_xf.sy + g_xf.oy;
}

static void set_window_xform() {
    g_xf = Xform();
    g_xf.sx = g_xf.sy = profile::SCALE;
    g_xf.ox = g_win_ox;
    g_xf.oy = g_win_oy;
}

static void set_view_xform(const ViewState& v) {
    g_xf = Xform();
    float kx = v.w != 0 ? (float)(v.pw / v.w) : 1.0f;
    float ky = v.h != 0 ? (float)(v.ph / v.h) : 1.0f;
    g_xf.sx = kx * profile::SCALE;
    g_xf.sy = ky * profile::SCALE;
    g_xf.ox = g_win_ox + profile::SCALE * (float)(v.px - v.x * kx);
    g_xf.oy = g_win_oy + profile::SCALE * (float)(v.py - v.y * ky);
    g_xf.angle = (float)-v.angle;
    g_xf.cx = (float)(v.x + v.w / 2);
    g_xf.cy = (float)(v.y + v.h / 2);
}

static void set_surface_xform(const Surface& s) {
    g_xf = Xform();
    g_xf.sx = g_xf.sy = s.scale;
    g_xf.ox = -s.ox * s.scale;
    g_xf.oy = -s.oy * s.scale;
}

void surface_set_origin(int id, double x, double y) {
    if (id < 0 || id >= (int)g_surfaces.size() || !g_surfaces[id].alive) return;
    g_surfaces[id].ox = (float)x;
    g_surfaces[id].oy = (float)y;
}

static gfx::Blend blend_now() { return g_draw.blend_on ? g_draw.blend : gfx::Blend{gfx::F_ONE, gfx::F_ZERO}; }

static bool live_texture(gfx::Texture* t) {
    for (const Surface& s : g_surfaces) {
        if (s.alive && s.tex == t) return true;
    }
    return false;
}

static void trim_silhouettes(size_t need) {
    const size_t budget = 1u << 20;
    while (g_sil_bytes + need > budget) {
        int best = -1;
        for (size_t i = 0; i < g_sils.size(); i++) {
            if (g_sils[i].used == g_frame) continue;
            if (best < 0 || g_sils[i].used < g_sils[best].used) best = (int)i;
        }
        if (best < 0) return;
        g_sil_bytes -= std::min(g_sil_bytes, gfx::texture_bytes(g_sils[best].tex));
        gfx::texture_destroy(g_sils[best].tex);
        g_sils[best] = g_sils.back();
        g_sils.pop_back();
    }
}

static gfx::Texture* silhouette(gfx::Texture* src, int x, int y, int w, int h) {
    Silhouette* hit = nullptr;
    for (Silhouette& s : g_sils) {
        if (s.src == src && s.x == x && s.y == y && s.w == w && s.h == h) {
            hit = &s;
            break;
        }
    }
    if (hit && !live_texture(src)) {
        hit->used = g_frame;
        return hit->tex;
    }
    if (!hit) {
        trim_silhouettes((size_t)w * h * 4);
        gfx::Texture* t = make_target(w, h);
        if (!t) return nullptr;
        g_sils.push_back({src, t, x, y, w, h, g_frame});
        g_sil_bytes += gfx::texture_bytes(t);
        hit = &g_sils.back();
    }
    hit->used = g_frame;
    gfx::Blend copy{gfx::F_ONE, gfx::F_ZERO};
    offscreen(hit->tex, [&] {
        gfx::clear(0x00FFFFFFu);
        gfx::set_mask(false, false, false, true);
        gfx::quad(src, (float)x, (float)y, (float)(x + w), (float)(y + h), 0, 0, (float)w, (float)h, 0xFFFFFFFFu, copy, false);
    });
    return hit->tex;
}

static gfx::Texture* alpha_snapshot(gfx::Texture* d) {
    if (g_snap.tex && g_snap.src == d && g_snap.serial == g_alpha_serial && g_snap.frame == g_frame) return g_snap.tex;
    int w = gfx::texture_width(d), h = gfx::texture_height(d);
    if (!g_snap.tex || gfx::texture_width(g_snap.tex) != w || gfx::texture_height(g_snap.tex) != h) {
        if (g_snap.tex) gfx::texture_destroy(g_snap.tex);
        g_snap = Snapshot();
        g_snap.tex = make_target(w, h);
        if (!g_snap.tex) return nullptr;
    }
    gfx::Blend copy{gfx::F_ONE, gfx::F_ZERO};
    offscreen(g_snap.tex, [&] { gfx::quad(d, 0, 0, (float)w, (float)h, 0, 0, (float)w, (float)h, 0xFFFFFFFFu, copy, false); });
    g_snap.src = d;
    g_snap.serial = g_alpha_serial;
    g_snap.frame = g_frame;
    return g_snap.tex;
}

static void emit(gfx::Texture* tex, const gfx::Vertex* v, int n, bool smooth) {
    g_alpha_serial++;
    gfx::Blend b = blend_now();
    if (!g_draw.sep_alpha || !g_draw.blend_on || g_draw.blend == g_draw.blend_alpha) {
        gfx::draw(tex, v, n, b, smooth);
        return;
    }
    gfx::set_mask(g_draw.write[0], g_draw.write[1], g_draw.write[2], false);
    gfx::draw(tex, v, n, b, smooth);
    gfx::set_mask(false, false, false, g_draw.write[3]);
    gfx::draw(tex, v, n, g_draw.blend_alpha, smooth);
    apply_write_mask();
}

static void masked(gfx::Texture* tex, std::vector<gfx::Vertex>& v, bool smooth) {
    gfx::Texture* d = gfx::current_target();
    gfx::Texture* m = d ? alpha_snapshot(d) : nullptr;
    if (!m) {
        emit(tex, v.data(), (int)v.size(), smooth);
        return;
    }
    float x0 = v[0].x, y0 = v[0].y, x1 = x0, y1 = y0;
    for (const gfx::Vertex& p : v) {
        x0 = std::min(x0, p.x);
        y0 = std::min(y0, p.y);
        x1 = std::max(x1, p.x);
        y1 = std::max(y1, p.y);
    }
    int w = gfx::texture_width(d), h = gfx::texture_height(d);
    int bx0 = std::clamp((int)std::floor(x0) - 1, 0, w), by0 = std::clamp((int)std::floor(y0) - 1, 0, h);
    int bx1 = std::clamp((int)std::ceil(x1) + 1, 0, w), by1 = std::clamp((int)std::ceil(y1) + 1, 0, h);
    if (bx1 <= bx0 || by1 <= by0) return;
    std::vector<gfx::Vertex> cover = v;
    for (gfx::Vertex& p : cover) p.color |= 0xFF000000u;
    gfx::set_mask(false, false, false, true);
    gfx::draw(tex, cover.data(), (int)cover.size(), gfx::Blend{gfx::F_ZERO, gfx::F_SRC_ALPHA}, smooth);
    gfx::set_mask(g_draw.write[0], g_draw.write[1], g_draw.write[2], false);
    gfx::draw(tex, v.data(), (int)v.size(), blend_now(), smooth);
    gfx::set_mask(false, false, false, true);
    gfx::quad(m, (float)bx0, (float)by0, (float)bx1, (float)by1, (float)bx0, (float)by0, (float)bx1, (float)by1, 0xFFFFFFFFu, gfx::Blend{gfx::F_ONE, gfx::F_ZERO},
              false);
    apply_write_mask();
}

static void tested(gfx::Texture* tex, const gfx::Vertex* v, int n, bool smooth) {
    uint32_t ref = (uint32_t)std::clamp(g_draw.alpha_ref, 0, 255);
    std::vector<gfx::Vertex> keep;
    keep.reserve(n);
    for (int i = 0; i + 2 < n; i += 3) {
        if ((v[i].color >> 24) <= ref && (v[i + 1].color >> 24) <= ref && (v[i + 2].color >> 24) <= ref) continue;
        keep.insert(keep.end(), v + i, v + i + 3);
    }
    if (keep.empty()) return;
    gfx::Blend b = blend_now();
    if (tex && b.src == gfx::F_DST_ALPHA && (b.dst == gfx::F_INV_DST_ALPHA || b.dst == gfx::F_ONE)) {
        masked(tex, keep, smooth);
        return;
    }
    if (tex && !g_draw.blend_on) {
        for (gfx::Vertex& p : keep) p.color |= 0xFF000000u;
        g_alpha_serial++;
        gfx::draw(tex, keep.data(), (int)keep.size(), gfx::NORMAL, smooth);
        return;
    }
    emit(tex, keep.data(), (int)keep.size(), smooth);
}

static void stage(gfx::Texture* tex, const gfx::Vertex* v, int n, bool smooth) {
    if (g_draw.alpha_test) tested(tex, v, n, smooth);
    else emit(tex, v, n, smooth);
}

static uint32_t mix_rgb(uint32_t a, uint32_t b, double t) {
    uint32_t out = a & 0xFF000000u;
    for (int s = 0; s < 24; s += 8) out |= (uint32_t)std::lround(((a >> s) & 255) * (1 - t) + ((b >> s) & 255) * t) << s;
    return out;
}

static void fogged(gfx::Texture* tex, const gfx::Vertex* v, int n, bool smooth) {
    double range = g_draw.fog_end - g_draw.fog_start;
    double f = range == 0 ? 1 : std::clamp((16000.0 - g_draw.fog_start) / range, 0.0, 1.0);
    if (f <= 0) {
        stage(tex, v, n, smooth);
        return;
    }
    uint32_t fog = g_draw.fog_color & 0xFFFFFFu;
    std::vector<gfx::Vertex> w(v, v + n);
    if (!tex) {
        for (gfx::Vertex& p : w) p.color = mix_rgb(p.color, fog, f);
        stage(nullptr, w.data(), n, smooth);
        return;
    }
    float u0 = w[0].u, v0 = w[0].v, u1 = u0, v1 = v0;
    for (const gfx::Vertex& p : w) {
        u0 = std::min(u0, p.u);
        v0 = std::min(v0, p.v);
        u1 = std::max(u1, p.u);
        v1 = std::max(v1, p.v);
    }
    int tw = gfx::texture_width(tex), th = gfx::texture_height(tex);
    int x0 = std::clamp((int)std::floor(u0), 0, tw), y0 = std::clamp((int)std::floor(v0), 0, th);
    int x1 = std::clamp((int)std::ceil(u1), 0, tw), y1 = std::clamp((int)std::ceil(v1), 0, th);
    if (x1 <= x0 || y1 <= y0) return;
    gfx::Texture* sil = silhouette(tex, x0, y0, x1 - x0, y1 - y0);
    if (!sil) {
        for (gfx::Vertex& p : w) p.color = fog | (p.color & 0xFF000000u);
        stage(tex, w.data(), n, smooth);
        return;
    }
    DrawState keep = g_draw;
    if (f < 1) {
        std::vector<gfx::Vertex> base(v, v + n);
        for (gfx::Vertex& p : base) p.color = mix_rgb(p.color, 0, f);
        stage(tex, base.data(), n, smooth);
        g_draw.blend = gfx::Blend{blend_now().src, gfx::F_ONE};
        g_draw.blend_on = true;
        g_draw.sep_alpha = false;
        g_draw.write[3] = false;
        apply_write_mask();
    }
    uint32_t tint = mix_rgb(0, fog, f);
    for (gfx::Vertex& p : w) {
        p.u -= (float)x0;
        p.v -= (float)y0;
        p.color = tint | (p.color & 0xFF000000u);
    }
    stage(sil, w.data(), n, smooth);
    if (f < 1) {
        g_draw = keep;
        apply_write_mask();
    }
}

#if !defined(HW_RVL)
static bool decode_page(int index, Texels& out) {
    Game& g = *g_game;
    if (index < 0 || index >= (int)g.pages.size()) return false;
    const Page& p = g.pages[index];
    std::vector<uint8_t> packed((size_t)std::max<int64_t>(p.size, 0));
    if (packed.empty() || !read_range(g, p.at, packed.data(), packed.size())) return false;
    if (p.png) {
#if defined(PORT_PNG)
        int w, h;
        uint8_t* px = gm_texture_decode(packed.data(), packed.size(), &w, &h);
        if (!px) return false;
        out.w = w;
        out.h = h;
        out.px.assign((const uint32_t*)px, (const uint32_t*)px + (size_t)w * h);
        std::free(px);
        return true;
#else
        return false;
#endif
    }
    out.raw.resize((size_t)p.raw);
    uLongf len = (uLongf)p.raw;
    if (out.raw.empty() || uncompress((Bytef*)out.raw.data(), &len, packed.data(), (uLong)packed.size()) != Z_OK) return false;
    out.paletted = p.pal_at != 0;
    if (out.paletted) {
        if (!read_range(g, p.pal_at, out.pal, sizeof out.pal)) return false;
        for (int k = 0; k < 256; k++) out.pal[k] = bytes::le32((const uint8_t*)&out.pal[k]);
    }
    out.fmt = (gfx::Format)p.format;
    out.stride = p.stride;
    out.rows = p.rows;
    out.w = p.w;
    out.h = p.h;
    return true;
}
#endif

static uint32_t texel_fetch(const void* ctx, int x, int y) {
    const Texels* t = (const Texels*)ctx;
    uint8_t tmp[4];
    return gfx::expand(t->fmt, gfx::stored(t->raw.data(), x, y, t->stride, t->rows, gfx::bpp_of(t->fmt), tmp), t->paletted ? t->pal : nullptr);
}

#if defined(HW_RVL)
static uint32_t page_fetch(const void* ctx, int x, int y) { return gfx::texture_texel(((const Texels*)ctx)->tex, x, y); }
#endif

static glsl::Sampler sampler_of(const Texels* t, bool smooth, bool repeat) {
    glsl::Sampler s;
    s.w = t->w;
    s.h = t->h;
    s.smooth = smooth;
    s.repeat = repeat;
#if defined(HW_RVL)
    if (t->page >= 0) {
        s.fetch = page_fetch;
        s.ctx = t;
        return s;
    }
#endif
    if (t->raw.empty()) {
        s.px = t->px.data();
    } else {
        s.fetch = texel_fetch;
        s.ctx = t;
    }
    return s;
}

static bool read_target(gfx::Texture* t, Texels& out) {
    out.w = gfx::texture_width(t);
    out.h = gfx::texture_height(t);
    out.px.resize((size_t)out.w * out.h);
    return gfx::read_pixels(t, 0, 0, out.w, out.h, out.px.data());
}

static void texels_make_room(size_t need) {
    while (g_texel_bytes + need > profile::TEXEL_CACHE && drop_idle_texels()) {
    }
}

static const Texels* texels_keep(std::unique_ptr<Texels> e) {
    texels_make_room(e->bytes());
    e->used = g_texel_stamp;
    g_texel_bytes += e->bytes();
    g_texels.push_back(std::move(e));
    return g_texels.back().get();
}

#if defined(HW_RVL)
// The CPU can read a loaded page, so shaders need no copy of it.
static const Texels* texels_page(int page) {
    TexSlot* s = slot(page);
    if (!s) return nullptr;
    Texels* t = nullptr;
    for (const std::unique_ptr<Texels>& e : g_texels) {
        if (e->page == page) t = e.get();
    }
    if (!t) {
        g_texels.emplace_back(new Texels());
        t = g_texels.back().get();
        t->page = page;
    }
    t->tex = s->tex;
    t->w = gfx::texture_width(s->tex);
    t->h = gfx::texture_height(s->tex);
    t->used = g_texel_stamp;
    return t;
}
#else
static const Texels* texels_page(int page) {
    for (const std::unique_ptr<Texels>& e : g_texels) {
        if (e->page != page) continue;
        e->used = g_texel_stamp;
        return e.get();
    }
    std::unique_ptr<Texels> e(new Texels());
    e->page = page;
    size_t need = page < (int)g_game->pages.size() ? (size_t)g_game->pages[page].raw : 0;
    if (!with_room(need, [&] { return decode_page(page, *e); })) return nullptr;
    return texels_keep(std::move(e));
}
#endif

static const Texels* texels_target(gfx::Texture* t) {
    if (!t) return nullptr;
    bool live = live_texture(t);
    for (const std::unique_ptr<Texels>& e : g_texels) {
        if (e->page >= 0 || e->tex != t) continue;
        if (live && e->serial != g_alpha_serial) {
            e->used = g_texel_stamp;
            if (!with_room(gfx::texture_bytes(t), [&] { return read_target(t, *e); })) return nullptr;
            e->serial = g_alpha_serial;
        }
        e->used = g_texel_stamp;
        return e.get();
    }
    std::unique_ptr<Texels> e(new Texels());
    e->tex = t;
    e->live = live;
    e->serial = g_alpha_serial;
    if (!with_room(gfx::texture_bytes(t), [&] { return read_target(t, *e); })) return nullptr;
    return texels_keep(std::move(e));
}

static const Texels* texels_of(gfx::Texture* t) {
    if (!t) return nullptr;
    for (size_t i = 0; i < g_slots.size(); i++) {
        if (g_slots[i].tex == t && !g_slots[i].dynamic) return texels_page((int)i);
    }
    return texels_target(t);
}

constexpr int TEX_PAGE = 0x10000000, TEX_SURF = 0x20000000, TEX_INDEX = 0x0FFFFFFF;

static gfx::Texture* texture_of(int h);

static const Texels* texels_handle(int h) {
    if ((h & ~TEX_INDEX) == TEX_PAGE) {
        int page = h & TEX_INDEX;
        slot(-1);
        if (page >= 0 && page < (int)g_game->pages.size()) return texels_page(page);
    }
    gfx::Texture* t = texture_of(h);
    return t ? texels_of(t) : nullptr;
}

static void unmap(float& x, float& y) {
    x = (x - g_xf.ox) / g_xf.sx;
    y = (y - g_xf.oy) / g_xf.sy;
    if (g_xf.angle == 0) return;
    float dx = x - g_xf.cx, dy = y - g_xf.cy;
    float r = -g_xf.angle * (float)M_PI / 180.0f;
    float c = std::cos(r), s = std::sin(r);
    x = g_xf.cx + dx * c - dy * s;
    y = g_xf.cy + dx * s + dy * c;
}

static bool shaded(gfx::Texture* tex, const gfx::Vertex* v, int n, bool smooth) {
    glsl::Program* prog = shader_program();
    if (!prog || n < 3) return false;
    g_texel_stamp++;
    std::vector<glsl::Sampler> samplers(prog->samplers.size());
    float tw = 1, th = 1;
    if (tex) {
        const Texels* t = texels_of(tex);
        if (!t) {
            log_once("shader: base texture cannot be read");
            return false;
        }
        samplers[0] = sampler_of(t, shader_stage_smooth(0, smooth), shader_stage_repeat(0, g_draw.repeat));
        tw = (float)t->w;
        th = (float)t->h;
    }
    for (size_t k = 1; k < samplers.size(); k++) {
        int handle = texture_stage((int)k);
        if (handle == -1) continue;
        const Texels* t = texels_handle(handle);
        if (!t) {
            log_once("shader: texture on stage " + std::to_string(k) + " cannot be read");
            return false;
        }
        samplers[k] = sampler_of(t, shader_stage_smooth((int)k, g_draw.smooth), shader_stage_repeat((int)k, g_draw.repeat));
    }
    gfx::Texture* dst = gfx::current_target();
    int dw = dst ? gfx::texture_width(dst) : gfx::SCREEN_W, dh = dst ? gfx::texture_height(dst) : gfx::SCREEN_H;
    int cx0 = 0, cy0 = 0, cx1 = dw, cy1 = dh;
    if (g_clip[2] >= 0) {
        cx0 = std::max(cx0, g_clip[0]);
        cy0 = std::max(cy0, g_clip[1]);
        cx1 = std::min(cx1, g_clip[0] + g_clip[2]);
        cy1 = std::min(cy1, g_clip[1] + g_clip[3]);
    }
    float bx0 = v[0].x, by0 = v[0].y, bx1 = bx0, by1 = by0;
    std::vector<glsl::Vert> gv((size_t)n);
    for (int i = 0; i < n; i++) {
        float rx = v[i].x, ry = v[i].y;
        unmap(rx, ry);
        gv[i] = {v[i].x, v[i].y, v[i].u, v[i].v, v[i].color, rx, ry};
        bx0 = std::min(bx0, v[i].x);
        by0 = std::min(by0, v[i].y);
        bx1 = std::max(bx1, v[i].x);
        by1 = std::max(by1, v[i].y);
    }
    int ix0 = std::max((int)std::floor(bx0), cx0), iy0 = std::max((int)std::floor(by0), cy0);
    int ix1 = std::min((int)std::ceil(bx1), cx1), iy1 = std::min((int)std::ceil(by1), cy1);
    if (ix1 <= ix0 || iy1 <= iy0) return true;
    size_t area = (size_t)(ix1 - ix0) * (iy1 - iy0);
    size_t weight = area * (size_t)prog->fs.cost;
    bool steady = plat::options().headless;
    double ns = steady ? plat::options().shader_ns : g_shader_ns;
    size_t left = g_shader_credit > 0 ? (size_t)(g_shader_credit * 1000.0 / ns) : 0;
    int step = 1;
    for (;;) {
        size_t cells = (weight + (size_t)step * step - 1) / ((size_t)step * step);
        size_t bytes = (size_t)((ix1 - ix0 + step - 1) / step) * (size_t)((iy1 - iy0 + step - 1) / step) * 4;
        if (step >= MAX_SHADER_STEP || (cells <= left && g_shaded_bytes + bytes <= SHADED_BYTES)) break;
        step++;
    }
    size_t cost = (weight + (size_t)step * step - 1) / ((size_t)step * step);
    shader_load_state(*prog, g_draw.alpha_test, (float)g_draw.alpha_ref / 255.0f, g_draw.fog, g_draw.fog_color, (float)g_draw.fog_start, (float)g_draw.fog_end);
    glsl::Canvas cv;
    glsl::Pass pass;
    pass.prog = prog;
    pass.v = gv.data();
    pass.n = n;
    pass.samplers = samplers.data();
    pass.nsamplers = (int)samplers.size();
    pass.tw = tw;
    pass.th = th;
    pass.clip[0] = cx0;
    pass.clip[1] = cy0;
    pass.clip[2] = cx1 - cx0;
    pass.clip[3] = cy1 - cy0;
    pass.ox = g_xf.ox;
    pass.oy = g_xf.oy;
    pass.k = g_xf.sx;
    gfx::Blend b = blend_now();
    pass.step = step;
    pass.opaque = !g_draw.blend_on || (b.src == gfx::F_ONE && b.dst == gfx::F_ZERO);
    pass.out = &cv;
    double began = plat::time_seconds();
    bool drawn = false, ran = false;
    with_room(area * 4 / ((size_t)step * step), [&] {
        drawn = glsl::shade(pass);
        return ran = true;
    });
    if (!ran) return false;
    double spent = steady ? (double)cost * ns / 1000.0 : (plat::time_seconds() - began) * 1e6;
    g_shader_credit -= spent;
    if (!steady && cost >= CALIBRATE_MIN_COST) g_shader_ns = g_shader_ns * 0.7 + spent * 1000.0 / (double)cost * 0.3;
    if (!drawn || cv.w <= 0 || cv.h <= 0) return true;
    gfx::Texture* ct = gfx::texture_rgba(cv.w, cv.h, cv.px.data());
    size_t need = (size_t)cv.w * cv.h * 4;
    while (!ct && cv.w <= profile::TEX_MAX && cv.h <= profile::TEX_MAX && make_room(need)) ct = gfx::texture_rgba(cv.w, cv.h, cv.px.data());
    if (!ct) return false;
    g_shaded.push_back(ct);
    g_shaded_bytes += (size_t)cv.w * cv.h * 4;
    float x0 = (float)cv.x0, y0 = (float)cv.y0, x1 = x0 + (float)(cv.w * cv.scale), y1 = y0 + (float)(cv.h * cv.scale);
    float tu = (float)gfx::texture_width(ct), tv = (float)gfx::texture_height(ct);
    uint32_t white = 0xFFFFFFFFu;
    gfx::Vertex q[6] = {{x0, y0, 0, 0, white}, {x1, y0, tu, 0, white}, {x1, y1, tu, tv, white}, {x0, y0, 0, 0, white}, {x1, y1, tu, tv, white}, {x0, y1, 0, tv, white}};
    if (pass.opaque) {
        DrawState keep = g_draw;
        g_draw.blend_on = true;
        g_draw.blend = gfx::NORMAL;
        g_draw.sep_alpha = false;
        emit(ct, q, 6, false);
        g_draw = keep;
    } else {
        emit(ct, q, 6, false);
    }
    return true;
}

static void put(gfx::Texture* tex, const gfx::Vertex* v, int n, bool smooth) {
    if (n < 3) return;
    if (shader_on() && shaded(tex, v, n, smooth)) return;
    if (g_draw.fog) fogged(tex, v, n, smooth);
    else stage(tex, v, n, smooth);
}

PORT_HOT static void put_quad(gfx::Texture* tex, float u0, float v0, float u1, float v1, float x0, float y0, float x1, float y1, uint32_t c, bool smooth) {
    if (!g_draw.fog && !g_draw.alpha_test && !g_draw.sep_alpha && !shader_on()) {
        g_alpha_serial++;
        gfx::quad(tex, u0, v0, u1, v1, x0, y0, x1, y1, c, blend_now(), smooth);
        return;
    }
    gfx::Vertex q[6] = {{x0, y0, u0, v0, c}, {x1, y0, u1, v0, c}, {x1, y1, u1, v1, c}, {x0, y0, u0, v0, c}, {x1, y1, u1, v1, c}, {x0, y1, u0, v1, c}};
    put(tex, q, 6, smooth);
}

struct Ratio {
    int tw = 0, th = 0;
    float lw = 0, lh = 0, pu = 1, pv = 1;
};

static Ratio g_ratio;

#if defined(__NDS__) || defined(UT_TILE_FIXED)
static bool textured_fx(TexSlot* s, float u0, float v0, float u1, float v1, float lx0, float ly0, float lx1, float ly1, float x, float y, float xs, float ys,
                        uint32_t color);
#endif

PORT_HOT static void textured(TexSlot* s, float u0, float v0, float u1, float v1, float lx0, float ly0, float lx1, float ly1, float x, float y, float xs,
                              float ys, float angle, uint32_t color) {
#if defined(__NDS__) || defined(UT_TILE_FIXED)
    if (angle == 0 && flat() && !g_draw.fog && !g_draw.alpha_test && !g_draw.sep_alpha && !shader_on()) {
        if (textured_fx(s, u0, v0, u1, v1, lx0, ly0, lx1, ly1, x, y, xs, ys, color)) return;
    }
#endif
    int tw = gfx::texture_width(s->tex), th = gfx::texture_height(s->tex);
    if (tw != g_ratio.tw || th != g_ratio.th || s->lw != g_ratio.lw || s->lh != g_ratio.lh) g_ratio = {tw, th, s->lw, s->lh, (float)tw / s->lw, (float)th / s->lh};
    u0 *= g_ratio.pu;
    u1 *= g_ratio.pu;
    v0 *= g_ratio.pv;
    v1 *= g_ratio.pv;
    float ax = lx0 * xs, bx = lx1 * xs;
    float ay = ly0 * ys, by = ly1 * ys;
    bool smooth = g_draw.smooth;
    if (angle == 0 && flat()) {
        float x0 = x + ax, y0 = y + ay, x1 = x + bx, y1 = y + by;
        map(x0, y0);
        map(x1, y1);
        put_quad(s->tex, u0, v0, u1, v1, x0, y0, x1, y1, color, smooth);
        return;
    }
    float r = (float)(-angle * M_PI / 180.0);
    float c = std::cos(r), sn = std::sin(r);
    float px[4] = {ax, bx, bx, ax}, py[4] = {ay, ay, by, by};
    float pu4[4] = {u0, u1, u1, u0}, pv4[4] = {v0, v0, v1, v1};
    gfx::Vertex q[4];
    for (int k = 0; k < 4; k++) {
        float X = x + px[k] * c - py[k] * sn;
        float Y = y + px[k] * sn + py[k] * c;
        map(X, Y);
        q[k] = {X, Y, pu4[k], pv4[k], color};
    }
    gfx::Vertex tri[6] = {q[0], q[1], q[2], q[0], q[2], q[3]};
    put(s->tex, tri, 6, smooth);
}

#if USAGE_TRACE
static void usage_mark(const TexItem* t) {
    size_t i = (size_t)(t - g_game->items.data());
    if (g_used_items.size() != g_game->items.size()) g_used_items.assign(g_game->items.size(), 0);
    g_used_items[i] = 1;
}

void usage_flush(const char* room) {
    const std::string& path = plat::options().usage;
    if (path.empty() || g_used_items.size() != g_game->items.size()) return;
    for (const Sprite& sp : g_game->sprites) {
        bool any = false;
        for (int f : sp.frames) any = any || (f >= 0 && f < (int)g_used_items.size() && g_used_items[(size_t)f]);
        if (!any) continue;
        for (int f : sp.frames) {
            if (f >= 0 && f < (int)g_used_items.size()) g_used_items[(size_t)f] = 1;
        }
    }
    std::string line = room;
    for (size_t i = 0; i < g_used_items.size(); i++) {
        if (g_used_items[i]) line += " " + std::to_string(i);
    }
    line += "\n";
    if (std::FILE* f = std::fopen(path.c_str(), "ab")) {
        std::fwrite(line.data(), 1, line.size(), f);
        std::fclose(f);
    }
    g_used_items.assign(g_used_items.size(), 0);
}
#else
void usage_flush(const char*) {}
#endif

static const TexItem* item(int index) {
    if (index < 0 || index >= (int)g_game->items.size()) return nullptr;
    return &g_game->items[index];
}

// The slot to draw a part of a page with, or null if it lands outside the target.
static TexSlot* visible_slot(int page, float lx0, float ly0, float lx1, float ly1, float x, float y, float xs, float ys, float angle) {
#if !defined(__NDS__)
    bool shown = page >= 0 && page < (int)g_slots.size() && g_slots[page].seen == g_frame;
    if (!shown && !g_custom_vp) {
        float px[4] = {lx0 * xs, lx1 * xs, lx1 * xs, lx0 * xs}, py[4] = {ly0 * ys, ly0 * ys, ly1 * ys, ly1 * ys};
        float c = 1, sn = 0;
        if (angle != 0) {
            float r = (float)(-angle * M_PI / 180.0);
            c = std::cos(r);
            sn = std::sin(r);
        }
        float bx0 = 1e9f, by0 = 1e9f, bx1 = -1e9f, by1 = -1e9f;
        for (int k = 0; k < 4; k++) {
            float X = x + px[k] * c - py[k] * sn, Y = y + px[k] * sn + py[k] * c;
            map(X, Y);
            bx0 = std::min(bx0, X);
            by0 = std::min(by0, Y);
            bx1 = std::max(bx1, X);
            by1 = std::max(by1, Y);
        }
        gfx::Texture* d = gfx::current_target();
        float cx0 = 0, cy0 = 0, cx1 = (float)(d ? gfx::texture_width(d) : gfx::SCREEN_W), cy1 = (float)(d ? gfx::texture_height(d) : gfx::SCREEN_H);
        if (g_clip[2] >= 0) {
            cx0 = (float)g_clip[0];
            cy0 = (float)g_clip[1];
            cx1 = cx0 + (float)g_clip[2];
            cy1 = cy0 + (float)g_clip[3];
        }
        if (bx1 < cx0 - 1 || by1 < cy0 - 1 || bx0 > cx1 + 1 || by0 > cy1 + 1) {
            if (!g_crowded) slot(page, false);
            return nullptr;
        }
    }
#endif
    return slot(page);
}

PORT_HOT static void draw_region(const TexItem* t, float ix0, float iy0, float ix1, float iy1, float lx0, float ly0, float lx1, float ly1, float x, float y,
                                 float xs, float ys, float angle, uint32_t color) {
    if (ix1 <= ix0 || iy1 <= iy0) return;
#if USAGE_TRACE
    usage_mark(t);
#endif
    if (t->page >= 0) {
        TexSlot* s = visible_slot(t->page, lx0, ly0, lx1, ly1, x, y, xs, ys, angle);
        if (s) textured(s, t->sx + ix0, t->sy + iy0, t->sx + ix1, t->sy + iy1, lx0, ly0, lx1, ly1, x, y, xs, ys, angle, color);
        return;
    }
    int split = -t->page - 1;
    if (split >= (int)g_game->splits.size()) return;
    float kx = (lx1 - lx0) / (ix1 - ix0), ky = (ly1 - ly0) / (iy1 - iy0);
    int fx0 = (int)ix0, fy0 = (int)iy0, cx1 = (int)ix1, cy1 = (int)iy1;
    if ((float)fx0 > ix0) fx0--;
    if ((float)fy0 > iy0) fy0--;
    if ((float)cx1 < ix1) cx1++;
    if ((float)cy1 < iy1) cy1++;
    for (const Piece& p : g_game->splits[split]) {
        if (p.x >= cx1 || p.y >= cy1 || p.x + p.w <= fx0 || p.y + p.h <= fy0) continue;
        float a0 = std::max(ix0, (float)p.x), b0 = std::max(iy0, (float)p.y);
        float a1 = std::min(ix1, (float)(p.x + p.w)), b1 = std::min(iy1, (float)(p.y + p.h));
        if (a1 <= a0 || b1 <= b0) continue;
        TexSlot* s = visible_slot(p.page, lx0 + (a0 - ix0) * kx, ly0 + (b0 - iy0) * ky, lx0 + (a1 - ix0) * kx, ly0 + (b1 - iy0) * ky, x, y, xs, ys, angle);
        if (!s) continue;
        textured(s, p.sx + (a0 - p.x), p.sy + (b0 - p.y), p.sx + (a1 - p.x), p.sy + (b1 - p.y), lx0 + (a0 - ix0) * kx, ly0 + (b0 - iy0) * ky,
                 lx0 + (a1 - ix0) * kx, ly0 + (b1 - iy0) * ky, x, y, xs, ys, angle, color);
    }
}

static void draw_whole(const TexItem* t, float lx0, float ly0, double x, double y, double xs, double ys, double angle, uint32_t color) {
    draw_region(t, 0, 0, t->sw, t->sh, lx0, ly0, lx0 + t->tw, ly0 + t->th, x, y, xs, ys, angle, color);
}

static void draw_part(const TexItem* t, double l, double t0, double w, double h, double x, double y, double xs, double ys, uint32_t color) {
    double x0 = std::max(l, (double)t->tx), y0 = std::max(t0, (double)t->ty);
    double x1 = std::min(l + w, (double)(t->tx + t->tw)), y1 = std::min(t0 + h, (double)(t->ty + t->th));
    if (x1 <= x0 || y1 <= y0) return;
    float kx = t->tw ? (float)t->sw / t->tw : 1, ky = t->th ? (float)t->sh / t->th : 1;
    draw_region(t, (float)(x0 - t->tx) * kx, (float)(y0 - t->ty) * ky, (float)(x1 - t->tx) * kx, (float)(y1 - t->ty) * ky, (float)(x0 - l), (float)(y0 - t0),
                (float)(x1 - l), (float)(y1 - t0), x, y, xs, ys, 0, color);
}

static int frame_of(const Sprite& s, double frame) {
    int n = (int)s.frames.size();
    if (n <= 0) return -1;
    int f = (int)std::floor(frame);
    f %= n;
    if (f < 0) f += n;
    return f;
}

static const TexItem* sprite_item(int sprite, double frame) {
    if (sprite < 0 || sprite >= (int)g_game->sprites.size()) return nullptr;
    const Sprite& sp = g_game->sprites[sprite];
    int f = frame_of(sp, frame);
    if (f < 0) return nullptr;
    return item(sp.frames[f]);
}

static const TexItem* sprite_item_i(int sprite, int frame) {
    if (sprite < 0 || sprite >= (int)g_game->sprites.size()) return nullptr;
    const Sprite& sp = g_game->sprites[sprite];
    int n = (int)sp.frames.size();
    if (n <= 0) return nullptr;
    int f = frame % n;
    if (f < 0) f += n;
    return item(sp.frames[f]);
}

struct RatioMemo {
    uint32_t key;
    float value;
};

static RatioMemo g_ratio_memo[256];

static float item_ratio(unsigned stored, unsigned logical) {
    if (!logical || stored == logical) return 1.0f;
    uint32_t key = (stored << 16) | logical;
    RatioMemo& m = g_ratio_memo[(stored * 37u + logical) & 255u];
    if (m.key != key) {
        m.key = key;
        m.value = (float)stored / (float)logical;
    }
    return m.value;
}

static void draw_clipped(const TexItem* it, float l, float t, float w, float h, float x, float y, float xs, float ys, float angle, uint32_t color) {
    float x0 = std::max(l, (float)it->tx), y0 = std::max(t, (float)it->ty);
    float x1 = std::min(l + w, (float)(it->tx + it->tw)), y1 = std::min(t + h, (float)(it->ty + it->th));
    if (x1 <= x0 || y1 <= y0) return;
    float kx = item_ratio(it->sw, it->tw), ky = item_ratio(it->sh, it->th);
    draw_region(it, (x0 - it->tx) * kx, (y0 - it->ty) * ky, (x1 - it->tx) * kx, (y1 - it->ty) * ky, x0 - l, y0 - t, x1 - l, y1 - t, x, y, xs, ys, angle, color);
}

void draw_tile(int sprite, int l, int t, int w, int h, float x, float y, float xs, float ys, uint32_t color, double alpha) {
    const TexItem* it = sprite_item_i(sprite, 0);
    if (!it) return;
    int x0 = std::max(l, (int)it->tx), y0 = std::max(t, (int)it->ty);
    int x1 = std::min(l + w, (int)it->tx + (int)it->tw), y1 = std::min(t + h, (int)it->ty + (int)it->th);
    if (x1 <= x0 || y1 <= y0) return;
    float kx = item_ratio(it->sw, it->tw), ky = item_ratio(it->sh, it->th);
    draw_region(it, (float)(x0 - it->tx) * kx, (float)(y0 - it->ty) * ky, (float)(x1 - it->tx) * kx, (float)(y1 - it->ty) * ky, (float)(x0 - l), (float)(y0 - t),
                (float)(x1 - l), (float)(y1 - t), x, y, xs, ys, 0, argb(color, alpha));
}

static double g_view_rect[4] = {0, 0, 0, 0};

bool draw_cullable() { return flat(); }

#if defined(__NDS__) || defined(UT_TILE_FIXED)
static inline bool fx8(double d, int& out) {
    uint64_t b;
    std::memcpy(&b, &d, 8);
    uint32_t hi = (uint32_t)(b >> 32);
    int e = (int)((hi >> 20) & 0x7FFu) - 1023;
    if (e < -9) {
        out = 0;
        return true;
    }
    if (e > 22) return false;
    uint64_t m = ((uint64_t)((hi & 0xFFFFFu) | 0x100000u) << 32) | (uint32_t)b;
    int v = (int)(m >> (44 - e));
    out = (hi >> 31) ? -v : v;
    return true;
}

struct Ratio16 {
    uint32_t key;
    int value;
};

static Ratio16 g_ratio16[256];

static int ratio16(unsigned stored, unsigned logical) {
    if (!logical || stored == logical) return 65536;
    uint32_t key = (stored << 16) | logical;
    Ratio16& m = g_ratio16[(stored * 37u + logical) & 255u];
    if (m.key != key) {
        m.key = key;
        m.value = (int)(((stored << 16) + logical / 2) / logical);
    }
    return m.value;
}

struct PageFx {
    const TexSlot* slot = nullptr;
    const gfx::Texture* tex = nullptr;
    int tw = 0, th = 0;
    uint32_t lw = 0, lh = 0;
    int pu = 65536, pv = 65536;
};

static PageFx g_page_fx[8];

PORT_HOT static const PageFx& page_fx(const TexSlot* s) {
    int tw = gfx::texture_width(s->tex), th = gfx::texture_height(s->tex);
    uint32_t lw, lh;
    std::memcpy(&lw, &s->lw, 4);
    std::memcpy(&lh, &s->lh, 4);
    PageFx& m = g_page_fx[((uintptr_t)s / sizeof(TexSlot)) & 7u];
    if (m.slot != s || m.tex != s->tex || m.tw != tw || m.th != th || m.lw != lw || m.lh != lh) {
        m.slot = s;
        m.tex = s->tex;
        m.tw = tw;
        m.th = th;
        m.lw = lw;
        m.lh = lh;
        m.pu = (int)std::lround((double)tw / (double)s->lw * 65536.0);
        m.pv = (int)std::lround((double)th / (double)s->lh * 65536.0);
    }
    return m;
}

static PORT_HOT_INLINE bool fxf(float v, int frac, int& out) {
    uint32_t b;
    std::memcpy(&b, &v, 4);
    int e = (int)((b >> 23) & 0xFFu) - 127;
    int sh = e - 23 + frac;
    uint32_t m = (b & 0x7FFFFFu) | 0x800000u;
    int r;
    if (sh >= 0) {
        if (sh > 7) return false;
        r = (int)(m << sh);
    } else {
        r = -sh >= 25 ? 0 : (int)(m >> -sh);
    }
    out = (b >> 31) ? -r : r;
    return true;
}

PORT_HOT static bool textured_fx(TexSlot* s, float u0, float v0, float u1, float v1, float lx0, float ly0, float lx1, float ly1, float x, float y, float xs, float ys,
                                 uint32_t color) {
    int U0, V0, U1, V1, A0, B0, A1, B1, X, Y, XS, YS, AX, AY, OX, OY;
    if (!fxf(u0, 8, U0) || !fxf(v0, 8, V0) || !fxf(u1, 8, U1) || !fxf(v1, 8, V1)) return false;
    if (!fxf(lx0, 8, A0) || !fxf(ly0, 8, B0) || !fxf(lx1, 8, A1) || !fxf(ly1, 8, B1)) return false;
    if (!fxf(x, 8, X) || !fxf(y, 8, Y) || !fxf(xs, 16, XS) || !fxf(ys, 16, YS)) return false;
    if (!fxf(g_xf.sx, 16, AX) || !fxf(g_xf.sy, 16, AY) || !fxf(g_xf.ox, 8, OX) || !fxf(g_xf.oy, 8, OY)) return false;
    const PageFx& pg = page_fx(s);
    if (pg.pu != 65536) {
        U0 = (int)(((int64_t)U0 * pg.pu) >> 16);
        U1 = (int)(((int64_t)U1 * pg.pu) >> 16);
    }
    if (pg.pv != 65536) {
        V0 = (int)(((int64_t)V0 * pg.pv) >> 16);
        V1 = (int)(((int64_t)V1 * pg.pv) >> 16);
    }
    int X0 = (int)(((int64_t)(X + (int)(((int64_t)A0 * XS) >> 16)) * AX) >> 16) + OX;
    int X1 = (int)(((int64_t)(X + (int)(((int64_t)A1 * XS) >> 16)) * AX) >> 16) + OX;
    int Y0 = (int)(((int64_t)(Y + (int)(((int64_t)B0 * YS) >> 16)) * AY) >> 16) + OY;
    int Y1 = (int)(((int64_t)(Y + (int)(((int64_t)B1 * YS) >> 16)) * AY) >> 16) + OY;
    g_alpha_serial++;
    gfx::quad_fx(s->tex, U0, V0, U1, V1, X0, Y0, X1, Y1, color, blend_now());
    return true;
}

bool tile_pass_begin(TilePass& p, const Layer& l) {
    p.on = false;
    if (!flat() || g_draw.fog || g_draw.alpha_test || g_draw.sep_alpha || shader_on()) return false;
    float sx = g_xf.sx, sy = g_xf.sy;
    if (!(std::fabs(sx) < 30000.0f && std::fabs(sy) < 30000.0f && std::fabs(g_xf.ox) < 4.0e6f && std::fabs(g_xf.oy) < 4.0e6f)) return false;
    p.ax = (int)std::lround((double)sx * 65536.0);
    p.ay = (int)std::lround((double)sy * 65536.0);
    p.ox = (int)std::lround((double)g_xf.ox * 256.0);
    p.oy = (int)std::lround((double)g_xf.oy * 256.0);
    int vw, vh;
    if (!fx8(g_view_rect[0], p.vx0) || !fx8(g_view_rect[1], p.vy0) || !fx8(g_view_rect[2], vw) || !fx8(g_view_rect[3], vh)) return false;
    p.vx1 = p.vx0 + vw;
    p.vy1 = p.vy0 + vh;
    if (!fx8(l.x, p.lx) || !fx8(l.y, p.ly)) return false;
    p.lxd = l.x;
    p.lyd = l.y;
    p.on = true;
    return true;
}

void tile_pass_draw(const TilePass& p, const Element& e) {
    int ex, ey, xs, ys;
    if (!fx8(e.x, ex) || !fx8(e.y, ey) || !fx8(e.xscale, xs) || !fx8(e.yscale, ys)) {
        draw_tile(e.asset, e.sx, e.sy, e.w, e.h, (float)(p.lxd + e.x), (float)(p.lyd + e.y), (float)e.xscale, (float)e.yscale, e.blend, e.alpha);
        return;
    }
    int x8 = p.lx + ex, y8 = p.ly + ey;
    int ex8 = x8 + e.w * xs, ey8 = y8 + e.h * ys;
    int minx = x8 < ex8 ? x8 : ex8, maxx = x8 < ex8 ? ex8 : x8;
    int miny = y8 < ey8 ? y8 : ey8, maxy = y8 < ey8 ? ey8 : y8;
    if (maxx <= p.vx0 || minx >= p.vx1 || maxy <= p.vy0 || miny >= p.vy1) return;
    const TexItem* it = sprite_item_i(e.asset, 0);
    if (!it) return;
    if (it->page < 0) {
        draw_tile(e.asset, e.sx, e.sy, e.w, e.h, (float)(p.lxd + e.x), (float)(p.lyd + e.y), (float)e.xscale, (float)e.yscale, e.blend, e.alpha);
        return;
    }
    int l = e.sx, t = e.sy;
    int x0 = std::max(l, (int)it->tx), y0 = std::max(t, (int)it->ty);
    int x1 = std::min(l + e.w, (int)it->tx + (int)it->tw), y1 = std::min(t + e.h, (int)it->ty + (int)it->th);
    if (x1 <= x0 || y1 <= y0) return;
    TexSlot* s = slot(it->page);
    if (!s) return;
    uint64_t ab;
    std::memcpy(&ab, &e.alpha, 8);
    uint32_t color = ab == 0x3FF0000000000000ull ? ((e.blend & 0xFFFFFFu) | 0xFF000000u) : argb(e.blend, e.alpha);
    const PageFx& pg = page_fx(s);
    int kx = ratio16(it->sw, it->tw), ky = ratio16(it->sh, it->th);
    int U0 = (((x0 - it->tx) * kx) >> 8) + ((int)it->sx << 8), V0 = (((y0 - it->ty) * ky) >> 8) + ((int)it->sy << 8);
    int U1 = (((x1 - it->tx) * kx) >> 8) + ((int)it->sx << 8), V1 = (((y1 - it->ty) * ky) >> 8) + ((int)it->sy << 8);
    if (pg.pu != 65536) {
        U0 = (int)(((int64_t)U0 * pg.pu) >> 16);
        U1 = (int)(((int64_t)U1 * pg.pu) >> 16);
    }
    if (pg.pv != 65536) {
        V0 = (int)(((int64_t)V0 * pg.pv) >> 16);
        V1 = (int)(((int64_t)V1 * pg.pv) >> 16);
    }
    int X0 = (int)(((int64_t)(x8 + (x0 - l) * xs) * p.ax) >> 16) + p.ox;
    int X1 = (int)(((int64_t)(x8 + (x1 - l) * xs) * p.ax) >> 16) + p.ox;
    int Y0 = (int)(((int64_t)(y8 + (y0 - t) * ys) * p.ay) >> 16) + p.oy;
    int Y1 = (int)(((int64_t)(y8 + (y1 - t) * ys) * p.ay) >> 16) + p.oy;
    g_alpha_serial++;
    gfx::quad_fx(s->tex, U0, V0, U1, V1, X0, Y0, X1, Y1, color, blend_now());
}

static std::unordered_map<int, TileBake> g_bakes;
static uint32_t g_bakes_gen = 0;
static size_t g_bake_bytes = 0;
static int g_bake_depth = 0;
static const size_t BAKE_BUDGET = 160 * 1024;
static const unsigned BAKE_MIN_TILES = 24;

void tile_bake_enter() {
    if (g_bake_depth++ == 0 && g_bakes_gen != g_tile_gen) {
        g_bakes.clear();
        g_bake_bytes = 0;
        g_bakes_gen = g_tile_gen;
    }
}

void tile_bake_leave() { g_bake_depth--; }

void tile_bake_purge() {
    if (g_bake_depth) return;
    std::unordered_map<int, TileBake>().swap(g_bakes);
    g_bake_bytes = 0;
    g_bakes_gen = g_tile_gen;
}

size_t tile_bake_trim() {
    if (g_bake_depth) return 0;
    size_t freed = g_bake_bytes;
    tile_bake_purge();
    return freed;
}

bool tile_bake_stale(const TileBake& b, const Layer& l) { return b.gen != g_tile_gen || b.lgen != l.tgen || b.count != l.elements.size(); }

static int bake_tile(const Element& e, BakedEnt& be) {
    int ex, ey, xs, ys;
    if (!fx8(e.x, ex) || !fx8(e.y, ey) || !fx8(e.xscale, xs) || !fx8(e.yscale, ys)) return 2;
    const TexItem* it = sprite_item_i(e.asset, 0);
    if (!it) return 0;
    if (it->page < 0) return 2;
    int l = e.sx, t = e.sy;
    int x0 = std::max(l, (int)it->tx), y0 = std::max(t, (int)it->ty);
    int x1 = std::min(l + e.w, (int)it->tx + (int)it->tw), y1 = std::min(t + e.h, (int)it->ty + (int)it->th);
    if (x1 <= x0 || y1 <= y0) return 0;
    uint64_t ab;
    std::memcpy(&ab, &e.alpha, 8);
    be.color = ab == 0x3FF0000000000000ull ? ((e.blend & 0xFFFFFFu) | 0xFF000000u) : argb(e.blend, e.alpha);
    int kx = ratio16(it->sw, it->tw), ky = ratio16(it->sh, it->th);
    be.u0 = (((x0 - it->tx) * kx) >> 8) + ((int)it->sx << 8);
    be.v0 = (((y0 - it->ty) * ky) >> 8) + ((int)it->sy << 8);
    be.u1 = (((x1 - it->tx) * kx) >> 8) + ((int)it->sx << 8);
    be.v1 = (((y1 - it->ty) * ky) >> 8) + ((int)it->sy << 8);
    be.x0 = ex + (x0 - l) * xs;
    be.x1 = ex + (x1 - l) * xs;
    be.y0 = ey + (y0 - t) * ys;
    be.y1 = ey + (y1 - t) * ys;
    be.page = it->page;
    return 1;
}

static void bake_build(TileBake& b, const Layer& l) {
    g_bake_bytes -= b.ents.size() * sizeof(BakedEnt);
    b.ents = BakedList();
    b.built = true;
    b.usable = false;
    b.gen = g_tile_gen;
    b.lgen = l.tgen;
    b.count = (uint32_t)l.elements.size();
    if (l.elements.size() < BAKE_MIN_TILES) return;
    size_t cap = l.elements.size();
    if (g_bake_bytes + cap * sizeof(BakedEnt) > BAKE_BUDGET) return;
    BakedList ents;
    ents.p = (BakedEnt*)std::malloc(cap * sizeof(BakedEnt));
    if (!ents.p) return;
    unsigned tiles = 0;
    for (int eid : l.elements) {
        const Element* e = element_by_id(eid);
        if (!e || e->layer != l.id) continue;
        BakedEnt be;
        std::memset(&be, 0, sizeof(be));
        be.id = eid;
        be.page = -1;
        if (e->type == EL_TILE) {
            if (!e->visible) continue;
            int r = bake_tile(*e, be);
            if (r == 0) continue;
            if (r == 1) tiles++;
            else be.page = -1;
        }
        ents.p[ents.n++] = be;
    }
    if (tiles < BAKE_MIN_TILES) return;
    if (ents.n < cap) {
        if (void* q = std::realloc(ents.p, ents.n * sizeof(BakedEnt))) ents.p = (BakedEnt*)q;
    }
    g_bake_bytes += ents.n * sizeof(BakedEnt);
    b.ents = std::move(ents);
    b.usable = true;
}

TileBake* tile_bake_get(const TilePass& p, const Layer& l) {
    if (!p.on) return nullptr;
    TileBake& b = g_bakes[l.id];
    if (b.busy) return nullptr;
    if (!b.built || tile_bake_stale(b, l)) bake_build(b, l);
    return b.usable ? &b : nullptr;
}

PORT_HOT size_t tile_bake_run(const TilePass& p, const TileBake& b, size_t i) {
    const BakedEnt* a = b.ents.data();
    size_t n = b.ents.size();
    int page = -2;
    TexSlot* s = nullptr;
    int pu = 65536, pv = 65536;
    gfx::Blend bl = blend_now();
    for (; i < n && a[i].page >= 0; i++) {
        const BakedEnt& t = a[i];
        int ax0 = p.lx + t.x0, ax1 = p.lx + t.x1, ay0 = p.ly + t.y0, ay1 = p.ly + t.y1;
        int minx = ax0 < ax1 ? ax0 : ax1, maxx = ax0 < ax1 ? ax1 : ax0;
        int miny = ay0 < ay1 ? ay0 : ay1, maxy = ay0 < ay1 ? ay1 : ay0;
        if (maxx <= p.vx0 || minx >= p.vx1 || maxy <= p.vy0 || miny >= p.vy1) continue;
        if (t.page != page) {
            page = t.page;
            s = slot(page);
            if (s) {
                const PageFx& pg = page_fx(s);
                pu = pg.pu;
                pv = pg.pv;
            }
        }
        if (!s) continue;
        int U0 = t.u0, V0 = t.v0, U1 = t.u1, V1 = t.v1;
        if (pu != 65536) {
            U0 = (int)(((int64_t)U0 * pu) >> 16);
            U1 = (int)(((int64_t)U1 * pu) >> 16);
        }
        if (pv != 65536) {
            V0 = (int)(((int64_t)V0 * pv) >> 16);
            V1 = (int)(((int64_t)V1 * pv) >> 16);
        }
        int X0 = (int)(((int64_t)ax0 * p.ax) >> 16) + p.ox;
        int X1 = (int)(((int64_t)ax1 * p.ax) >> 16) + p.ox;
        int Y0 = (int)(((int64_t)ay0 * p.ay) >> 16) + p.oy;
        int Y1 = (int)(((int64_t)ay1 * p.ay) >> 16) + p.oy;
        g_alpha_serial++;
        gfx::quad_fx(s->tex, U0, V0, U1, V1, X0, Y0, X1, Y1, t.color, bl);
    }
    return i;
}
#else
bool tile_pass_begin(TilePass& p, const Layer&) {
    p.on = false;
    return false;
}

void tile_pass_draw(const TilePass&, const Element&) {}

void tile_bake_enter() {}
void tile_bake_leave() {}
void tile_bake_purge() {}
size_t tile_bake_trim() { return 0; }
TileBake* tile_bake_get(const TilePass&, const Layer&) { return nullptr; }
bool tile_bake_stale(const TileBake&, const Layer&) { return true; }
size_t tile_bake_run(const TilePass&, const TileBake&, size_t i) { return i; }
#endif

void draw_sprite(int sprite, int frame, double x, double y, double xs, double ys, double angle, uint32_t color, double alpha) {
    const TexItem* t = sprite_item(sprite, frame);
    if (!t) return;
    const Sprite& sp = g_game->sprites[sprite];
    draw_whole(t, (float)t->tx - sp.ox, (float)t->ty - sp.oy, x, y, xs, ys, angle, argb(color, alpha));
}

void draw_sprite_part(int sprite, int frame, double l, double t0, double w, double h, double x, double y, double xs, double ys, uint32_t color, double alpha) {
    const TexItem* t = sprite_item(sprite, frame);
    if (t) draw_part(t, l, t0, w, h, x, y, xs, ys, argb(color, alpha));
}

void draw_sprite_stretched(int sprite, int frame, double x, double y, double w, double h, uint32_t color, double alpha) {
    const TexItem* t = sprite_item(sprite, frame);
    if (!t) return;
    const Sprite& sp = g_game->sprites[sprite];
    if (sp.w <= 0 || sp.h <= 0) return;
    draw_whole(t, t->tx, t->ty, x, y, w / sp.w, h / sp.h, 0, argb(color, alpha));
}

void draw_self(Instance* i) {
    if (i->sprite < 0) return;
    draw_sprite(i->sprite, (int)std::floor(i->image_index), i->x, i->y, i->image_xscale, i->image_yscale, i->image_angle, i->image_blend, i->image_alpha);
}

static const TexItem* bg_item(int bg) {
    if (bg < 0 || bg >= (int)g_game->backgrounds.size()) return nullptr;
    return item(g_game->backgrounds[bg].tex);
}

void draw_background(int bg, double x, double y, double xs, double ys, double angle, uint32_t color, double alpha) {
    const TexItem* t = bg_item(bg);
    if (t) draw_whole(t, t->tx, t->ty, x, y, xs, ys, angle, argb(color, alpha));
}

void draw_background_part(int bg, double l, double t0, double w, double h, double x, double y, double xs, double ys, uint32_t color, double alpha) {
    const TexItem* t = bg_item(bg);
    if (t) draw_part(t, l, t0, w, h, x, y, xs, ys, argb(color, alpha));
}

void draw_background_stretched(int bg, double x, double y, double w, double h, uint32_t color, double alpha) {
    const TexItem* t = bg_item(bg);
    if (!t || t->bw == 0 || t->bh == 0) return;
    draw_whole(t, t->tx, t->ty, x, y, w / t->bw, h / t->bh, 0, argb(color, alpha));
}

void view_bounds(double& x0, double& y0, double& x1, double& y1) {
    x0 = g_view_rect[0];
    y0 = g_view_rect[1];
    x1 = g_view_rect[0] + g_view_rect[2];
    y1 = g_view_rect[1] + g_view_rect[3];
}

void draw_background_general(int bg, double l, double t, double w, double h, double x, double y, double xs, double ys, double angle, uint32_t color, double alpha) {
    const TexItem* it = bg_item(bg);
    if (it) draw_clipped(it, (float)l, (float)t, (float)w, (float)h, (float)x, (float)y, (float)xs, (float)ys, (float)angle, argb(color, alpha));
}

void draw_sprite_general(int sprite, int frame, double l, double t, double w, double h, double x, double y, double xs, double ys, double angle, uint32_t color, double alpha) {
    const TexItem* it = sprite_item_i(sprite, frame);
    if (it) draw_clipped(it, (float)l, (float)t, (float)w, (float)h, (float)x, (float)y, (float)xs, (float)ys, (float)angle, argb(color, alpha));
}

void view_bounds_f(float& x0, float& y0, float& x1, float& y1) {
    x0 = (float)g_view_rect[0];
    y0 = (float)g_view_rect[1];
    x1 = (float)(g_view_rect[0] + g_view_rect[2]);
    y1 = (float)(g_view_rect[1] + g_view_rect[3]);
}

void draw_sprite_tiled(int sprite, int frame, double x, double y, double xs, double ys, bool ht, bool vt, uint32_t color, double alpha) {
    if (sprite < 0 || sprite >= (int)g_game->sprites.size()) return;
    const Sprite& sp = g_game->sprites[sprite];
    double w = sp.w * xs, h = sp.h * ys;
    if (w <= 0 || h <= 0) return;
    double vx0, vy0, vx1, vy1;
    view_bounds(vx0, vy0, vx1, vy1);
    double sx = x, sy = y;
    if (ht) sx = x - std::ceil((x - vx0) / w) * w;
    if (vt) sy = y - std::ceil((y - vy0) / h) * h;
    for (double yy = sy; yy < vy1; yy += h) {
        for (double xx = sx; xx < vx1; xx += w) {
            draw_sprite(sprite, frame, xx + sp.ox * xs, yy + sp.oy * ys, xs, ys, 0, color, alpha);
            if (!ht) break;
        }
        if (!vt) break;
    }
}

void draw_background_tiled(int bg, double x, double y, double xs, double ys, bool ht, bool vt, uint32_t color, double alpha) {
    const TexItem* t = bg_item(bg);
    if (!t) return;
    double w = t->bw * xs, h = t->bh * ys;
    if (w <= 0 || h <= 0) return;
    double vx0, vy0, vx1, vy1;
    view_bounds(vx0, vy0, vx1, vy1);
    double sx = x, sy = y;
    if (ht) sx = x - std::ceil((x - vx0) / w) * w;
    if (vt) sy = y - std::ceil((y - vy0) / h) * h;
    for (double yy = sy; yy < vy1; yy += h) {
        for (double xx = sx; xx < vx1; xx += w) {
            draw_background(bg, xx, yy, xs, ys, 0, color, alpha);
            if (!ht) break;
        }
        if (!vt) break;
    }
}

static void fill_vertices(gfx::Vertex* v, int n) {
    for (int k = 0; k < n; k++) map(v[k].x, v[k].y);
    put(nullptr, v, n, false);
}

void draw_rect_alpha(double x1, double y1, double x2, double y2, uint32_t color, double alpha) {
    float ax = (float)x1, ay = (float)y1, bx = (float)x2, by = (float)y2;
    map(ax, ay);
    map(bx, by);
    if (flat()) {
        put_quad(nullptr, 0, 0, 0, 0, std::min(ax, bx), std::min(ay, by), std::max(ax, bx), std::max(ay, by), argb(color, alpha), false);
        return;
    }
    uint32_t c = argb(color, alpha);
    gfx::Vertex v[6] = {{(float)x1, (float)y1, 0, 0, c}, {(float)x2, (float)y1, 0, 0, c}, {(float)x2, (float)y2, 0, 0, c},
                        {(float)x1, (float)y1, 0, 0, c}, {(float)x2, (float)y2, 0, 0, c}, {(float)x1, (float)y2, 0, 0, c}};
    for (auto& p : v) map(p.x, p.y);
    put(nullptr, v, 6, false);
}

void draw_rect(double x1, double y1, double x2, double y2, uint32_t c1, uint32_t c2, uint32_t c3, uint32_t c4, bool outline) {
    uint32_t a = argb(0, g_draw.alpha) & 0xFF000000u;
    c1 = (c1 & 0xFFFFFF) | a;
    c2 = (c2 & 0xFFFFFF) | a;
    c3 = (c3 & 0xFFFFFF) | a;
    c4 = (c4 & 0xFFFFFF) | a;
    if (x2 < x1) std::swap(x1, x2);
    if (y2 < y1) std::swap(y1, y2);
    if (outline) {
        draw_line(x1, y1 + 0.5, x2 + 1, y1 + 0.5, 1, c1, c2);
        draw_line(x2 + 0.5, y1, x2 + 0.5, y2 + 1, 1, c2, c3);
        draw_line(x1, y2 + 0.5, x2 + 1, y2 + 0.5, 1, c4, c3);
        draw_line(x1 + 0.5, y1, x1 + 0.5, y2 + 1, 1, c1, c4);
        return;
    }
    if (c1 == c2 && c2 == c3 && c3 == c4 && flat()) {
        float X0 = (float)x1, Y0 = (float)y1, X1 = (float)x2 + 1, Y1 = (float)y2 + 1;
        map(X0, Y0);
        map(X1, Y1);
        put_quad(nullptr, 0, 0, 0, 0, X0, Y0, X1, Y1, c1, false);
        return;
    }
    float X0 = (float)x1, Y0 = (float)y1, X1 = (float)x2 + 1, Y1 = (float)y2 + 1;
    gfx::Vertex v[6] = {{X0, Y0, 0, 0, c1}, {X1, Y0, 0, 0, c2}, {X1, Y1, 0, 0, c3}, {X0, Y0, 0, 0, c1}, {X1, Y1, 0, 0, c3}, {X0, Y1, 0, 0, c4}};
    fill_vertices(v, 6);
}

void draw_line(double x1, double y1, double x2, double y2, double w, uint32_t c1, uint32_t c2) {
    if ((c1 >> 24) == 0 && (c2 >> 24) == 0) {
        uint32_t a = argb(0, g_draw.alpha) & 0xFF000000u;
        c1 |= a;
        c2 |= a;
    }
    double dx = x2 - x1, dy = y2 - y1;
    double len = std::sqrt(dx * dx + dy * dy);
    if (len < 1e-9) {
        draw_rect(x1, y1, x1 + w - 1, y1 + w - 1, c1, c1, c1, c1, false);
        return;
    }
    double nx = -dy / len * w / 2, ny = dx / len * w / 2;
    float ax = (float)(x1 + nx), ay = (float)(y1 + ny), bx = (float)(x2 + nx), by = (float)(y2 + ny);
    float cx = (float)(x2 - nx), cy = (float)(y2 - ny), ex = (float)(x1 - nx), ey = (float)(y1 - ny);
    gfx::Vertex v[6] = {{ax, ay, 0, 0, c1}, {bx, by, 0, 0, c2}, {cx, cy, 0, 0, c2}, {ax, ay, 0, 0, c1}, {cx, cy, 0, 0, c2}, {ex, ey, 0, 0, c1}};
    fill_vertices(v, 6);
}

void draw_triangle(double x1, double y1, double x2, double y2, double x3, double y3, uint32_t c1, uint32_t c2, uint32_t c3, bool outline) {
    uint32_t a = argb(0, g_draw.alpha) & 0xFF000000u;
    c1 = (c1 & 0xFFFFFF) | a;
    c2 = (c2 & 0xFFFFFF) | a;
    c3 = (c3 & 0xFFFFFF) | a;
    if (outline) {
        draw_line(x1, y1, x2, y2, 1, c1, c2);
        draw_line(x2, y2, x3, y3, 1, c2, c3);
        draw_line(x3, y3, x1, y1, 1, c3, c1);
        return;
    }
    gfx::Vertex v[3] = {{(float)x1, (float)y1, 0, 0, c1}, {(float)x2, (float)y2, 0, 0, c2}, {(float)x3, (float)y3, 0, 0, c3}};
    fill_vertices(v, 3);
}

void draw_ellipse(double x1, double y1, double x2, double y2, uint32_t c1, uint32_t c2, bool outline) {
    uint32_t a = argb(0, g_draw.alpha) & 0xFF000000u;
    c1 = (c1 & 0xFFFFFF) | a;
    c2 = (c2 & 0xFFFFFF) | a;
    double cx = (x1 + x2) / 2, cy = (y1 + y2) / 2, rx = std::fabs(x2 - x1) / 2, ry = std::fabs(y2 - y1) / 2;
    int n = std::max(4, g_draw.circle_precision);
    std::vector<gfx::Vertex> v;
    for (int k = 0; k < n; k++) {
        double t0 = 2 * M_PI * k / n, t1 = 2 * M_PI * (k + 1) / n;
        float ax = (float)(cx + rx * std::cos(t0)), ay = (float)(cy + ry * std::sin(t0));
        float bx = (float)(cx + rx * std::cos(t1)), by = (float)(cy + ry * std::sin(t1));
        if (outline) {
            draw_line(ax, ay, bx, by, 1, c2, c2);
        } else {
            v.push_back({(float)cx, (float)cy, 0, 0, c1});
            v.push_back({ax, ay, 0, 0, c2});
            v.push_back({bx, by, 0, 0, c2});
        }
    }
    if (!v.empty()) fill_vertices(v.data(), (int)v.size());
}

void draw_circle(double x, double y, double r, uint32_t c1, uint32_t c2, bool outline) { draw_ellipse(x - r, y - r, x + r, y + r, c1, c2, outline); }

void draw_roundrect(double x1, double y1, double x2, double y2, uint32_t c1, uint32_t c2, bool outline) {
    if (x2 < x1) std::swap(x1, x2);
    if (y2 < y1) std::swap(y1, y2);
    double r = std::min(std::min(x2 - x1, y2 - y1) / 2, 8.0);
    if (outline) {
        draw_line(x1 + r, y1, x2 - r, y1, 1, c2, c2);
        draw_line(x1 + r, y2, x2 - r, y2, 1, c2, c2);
        draw_line(x1, y1 + r, x1, y2 - r, 1, c2, c2);
        draw_line(x2, y1 + r, x2, y2 - r, 1, c2, c2);
    } else {
        draw_rect(x1 + r, y1, x2 - r, y2, c1, c1, c1, c1, false);
        draw_rect(x1, y1 + r, x1 + r, y2 - r, c1, c1, c1, c1, false);
        draw_rect(x2 - r, y1 + r, x2, y2 - r, c1, c1, c1, c1, false);
    }
    double corners[4][2] = {{x1 + r, y1 + r}, {x2 - r, y1 + r}, {x2 - r, y2 - r}, {x1 + r, y2 - r}};
    for (auto& c : corners) {
        if (!outline) draw_circle(c[0], c[1], r, c1, c1, false);
    }
}

void draw_point(double x, double y, uint32_t c) { draw_rect(x, y, x, y, c, c, c, c, false); }

static bool newline_hash() { return !g_game->gms2(); }

static uint32_t next_char(const std::string& s, size_t& i) {
    unsigned char c = (unsigned char)s[i++];
    if (c < 0x80) return c;
    int extra = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
    uint32_t cp = c & (0x3F >> extra);
    for (int k = 0; k < extra && i < s.size(); k++) cp = (cp << 6) | ((unsigned char)s[i++] & 0x3F);
    return cp;
}

static const Font* cur_font() {
    int f = g_draw.font;
    if (f < 0 || f >= (int)g_game->fonts.size()) f = 0;
    if (f >= (int)g_game->fonts.size()) return nullptr;
    return &g_game->fonts[f];
}

static const SpriteFont* sprite_font(const Font* f) {
    for (const SpriteFont& s : g_sprite_fonts) {
        if (s.font >= 0 && s.font < (int)g_game->fonts.size() && &g_game->fonts[s.font] == f) return &s;
    }
    return nullptr;
}

static double line_height(const Font* f) {
    if (!f) return 12;
    if (g_game->gms2()) {
        if (f->line_height > 0) return f->line_height * f->sy;
        if (f->tallest < 0) {
            int h = 0;
            for (const Glyph& g : f->glyph_list()) h = std::max(h, (int)g.h);
            f->tallest = h;
        }
        return f->tallest * f->sy;
    }
    const Glyph* g = f->find('M');
    if (!g && !f->glyph_list().empty()) g = &f->glyph_list()[0];
    return g ? g->h * f->sy : 12;
}

static double glyph_advance(const Font* f, uint32_t ch) {
    const Glyph* g = f->find(ch);
    if (!g) g = f->find(' ');
    return g ? g->shift * f->sx : 0;
}

static std::vector<std::u32string> split_lines(const std::string& s, double sep_w, const Font* f) {
    std::vector<std::u32string> lines;
    std::u32string cur;
    bool hash = newline_hash();
    for (size_t i = 0; i < s.size();) {
        uint32_t ch = next_char(s, i);
        if (ch == '\\' && hash && i < s.size() && s[i] == '#') {
            i++;
            cur.push_back('#');
            continue;
        }
        if ((ch == '#' && hash) || ch == '\n') {
            lines.push_back(cur);
            cur.clear();
            continue;
        }
        if (ch == '\r') {
            if (i < s.size() && s[i] == '\n') i++;
            lines.push_back(cur);
            cur.clear();
            continue;
        }
        cur.push_back(ch);
    }
    lines.push_back(cur);
    if (sep_w <= 0 || !f) return lines;
    std::vector<std::u32string> out;
    for (const std::u32string& line : lines) {
        std::u32string row;
        double width = 0;
        size_t i = 0;
        while (i < line.size()) {
            size_t j = i;
            while (j < line.size() && line[j] != ' ') j++;
            double ww = 0;
            for (size_t k = i; k < j; k++) ww += glyph_advance(f, line[k]);
            double space = row.empty() ? 0 : glyph_advance(f, ' ');
            if (!row.empty() && width + space + ww > sep_w) {
                out.push_back(row);
                row.clear();
                width = 0;
                space = 0;
            }
            if (!row.empty()) row.push_back(' ');
            row.append(line, i, j - i);
            width += space + ww;
            i = j < line.size() ? j + 1 : j;
            if (j < line.size() && j + 1 == line.size()) row.push_back(' ');
        }
        out.push_back(row);
    }
    return out;
}

static bool lone_char(const std::string& s, std::u32string& out) {
    if (s.empty() || s.size() > 4) return false;
    size_t i = 0;
    uint32_t ch = next_char(s, i);
    if (i != s.size() || ch == '\n' || ch == '\r' || (ch == '#' && newline_hash())) return false;
    out.assign(1, ch);
    return true;
}

static double u32_width(const Font* f, const std::u32string& s) {
    if (!f) return 0;
    int units = 0;
    for (uint32_t ch : s) {
        const Glyph* g = f->find(ch);
        if (!g) g = f->find(' ');
        if (g) units += g->shift;
    }
    return units * f->sx;
}

double text_width(const std::string& s, double sep, double w) {
    const Font* f = cur_font();
    if (!f) return 0;
    double best = 0;
    for (const auto& line : split_lines(s, w, f)) best = std::max(best, u32_width(f, line));
    return best;
}

double text_height(const std::string& s, double sep, double w) {
    const Font* f = cur_font();
    double lh = sep < 0 ? line_height(f) : sep;
    double n = (double)split_lines(s, w, f).size();
    if (g_game->gms2()) return lh * (n - 1) + line_height(f);
    return lh * n;
}

static uint32_t lerp_color(uint32_t a, uint32_t b, double t) {
    uint32_t out = 0;
    for (int s = 0; s < 32; s += 8) {
        double x = (a >> s) & 255, y = (b >> s) & 255;
        out |= (uint32_t)std::lround(x + (y - x) * t) << s;
    }
    return out;
}

static bool room_in(std::initializer_list<const char*> names) {
    if (!R || R->room < 0 || R->room >= (int)g_game->rooms.size()) return false;
    const std::string& room = g_game->rooms[R->room].name;
    return std::any_of(names.begin(), names.end(), [&](const char* name) { return room == name; });
}

static bool tiny_text_room() {
    static const void* game = nullptr;
    static int room = -2;
    static bool value = false;
    int now = R ? R->room : -1;
    if ((const void*)g_game == game && now == room) return value;
    game = g_game;
    room = now;
    value = room_in({"room_introimage", "PLACE_CHAPTER_SELECT", "PLACE_CHAPTER_SELECT_2x"});
    return value;
}

void draw_text(double x, double y, const std::string& s, double sep, double w, double xs, double ys, double angle, uint32_t c1, uint32_t c2, uint32_t c3,
               uint32_t c4, double alpha) {
    const Font* f = cur_font();
    if (!f) return;
    const SpriteFont* sf = sprite_font(f);
    const TexItem* t = item(f->tex);
    if (!t && !sf) return;
    if (profile::SCALE < 0.5f && tiny_text_room()) {
        constexpr double MIN_LINE_PX = 8.0;
        double px = line_height(f) * std::fabs(ys) * std::fabs(g_xf.sy);
        if (px > 0 && px < MIN_LINE_PX) {
            double k = std::ceil(MIN_LINE_PX / px);
            xs *= k;
            ys *= k;
        }
    }
    std::u32string lone;
    std::vector<std::u32string> split;
    const std::u32string* lines = &lone;
    size_t count = 1;
    if (!lone_char(s, lone)) {
        split = split_lines(s, w, f);
        lines = split.data();
        count = split.size();
    }
    double asc = g_game->gms2() ? f->ascender_offset : 0;
    bool grad = !(c1 == c2 && c2 == c3 && c3 == c4);
    bool measured = count > 1 || g_draw.valign != 0 || grad;
    double lh = !measured ? 0 : sep < 0 ? line_height(f) : sep;
    double total_h = measured ? lh * (double)count : 0;
    double max_w = 0;
    if (grad) {
        for (size_t n = 0; n < count; n++) max_w = std::max(max_w, u32_width(f, lines[n]));
    }
    double oy = 0;
    if (g_draw.valign == 1) oy = -total_h / 2;
    else if (g_draw.valign == 2) oy = -total_h;
    bool plain = angle == 0;
    double ca = 1, sa = 0;
    if (!plain) {
        double r = -angle * M_PI / 180.0;
        ca = std::cos(r);
        sa = std::sin(r);
    }
    float left_x = (float)x, wide = (float)xs, tall = (float)ys, font_x = f->sx, font_y = f->sy;
    uint32_t base = argb(c1, alpha);
    double ly = oy - asc;
    for (size_t n = 0; n < count; n++) {
        const std::u32string& line = lines[n];
        float lx = 0;
        if (g_draw.halign == 1) lx = (float)-std::floor(u32_width(f, line) / 2);
        else if (g_draw.halign == 2) lx = (float)-u32_width(f, line);
        float row = (float)ly, row_y = ly == 0 ? (float)y : (float)(y + ly * ys);
        for (uint32_t ch : line) {
            const Glyph* g = f->find(ch);
            if (!g) {
                lx += (float)glyph_advance(f, ch);
                continue;
            }
            if (g->w > 0 && g->h > 0) {
                float gx = lx + (float)g->offset * font_x;
                float px, py;
                if (plain) {
                    px = left_x + gx * wide;
                    py = row_y;
                } else {
                    px = (float)(x + (gx * ca - row * sa) * xs);
                    py = (float)(y + (gx * sa + row * ca) * ys);
                }
                uint32_t col = base;
                if (grad && max_w > 0) {
                    double left = g_draw.halign == 1 ? -max_w / 2 : (g_draw.halign == 2 ? -max_w : 0);
                    double tx = (gx - left) / max_w;
                    double ty = total_h > 0 ? (ly + asc - oy) / total_h : 0;
                    uint32_t top = lerp_color(c1, c2, std::clamp(tx, 0.0, 1.0)), bot = lerp_color(c4, c3, std::clamp(tx, 0.0, 1.0));
                    col = argb(lerp_color(top, bot, std::clamp(ty, 0.0, 1.0)), alpha);
                }
                if (sf) {
                    const TexItem* it = sprite_item(sf->sprite, g->x);
                    if (it) {
                        const Sprite& sp = g_game->sprites[sf->sprite];
                        float ox = sf->prop ? 0.0f : (float)(it->tx - sp.ox), oy2 = (float)(it->ty - sp.oy);
                        draw_region(it, 0, 0, it->sw, it->sh, ox, oy2, ox + it->tw, oy2 + it->th, px, py, wide, tall, (float)angle, col);
                    }
                } else {
                    draw_region(t, g->x, g->y, (float)(g->x + g->w), (float)(g->y + g->h), 0, 0, (float)g->w * font_x, (float)g->h * font_y, px, py, wide, tall,
                                (float)angle, col);
                }
            }
            lx += (float)g->shift * font_x;
        }
        ly += lh;
    }
}

void draw_clear(uint32_t color, double alpha) {
    g_alpha_serial++;
    gfx::set_mask(true, true, true, true);
    gfx::clear(argb(color, alpha));
    apply_write_mask();
}

uint32_t get_pixel(double x, double y) {
    float X = (float)x, Y = (float)y;
    map(X, Y);
    uint32_t px = 0;
    gfx::read_pixels(gfx::current_target(), (int)X, (int)Y, 1, 1, &px);
    return px & 0xFFFFFF;
}

int application_surface_id() { return 0; }

static bool make_surface(Surface& s, int w, int h, float scale) {
    s.alive = true;
    s.w = std::max(1, w);
    s.h = std::max(1, h);
    s.scale = scale;
    s.tex = make_target((int)std::ceil(s.w * s.scale), (int)std::ceil(s.h * s.scale));
    if (!s.tex) {
        s = Surface();
        return false;
    }
    gfx::Texture* prev = gfx::current_target();
    bind(s.tex);
    gfx::clear(0);
    bind(prev);
    return true;
}

int surface_create_scaled(int w, int h, float scale) {
    if (g_surfaces.empty()) g_surfaces.resize(1);
    Surface s;
    if (!make_surface(s, w, h, scale)) return -1;
    for (size_t i = 1; i < g_surfaces.size(); i++) {
        if (!g_surfaces[i].alive) {
            g_surfaces[i] = s;
            return (int)i;
        }
    }
    g_surfaces.push_back(s);
    return (int)g_surfaces.size() - 1;
}

int surface_create(int w, int h) { return surface_create_scaled(w, h, profile::SCALE); }

static Surface* surf(int id) {
    if (id < 0 || id >= (int)g_surfaces.size() || !g_surfaces[id].alive) return nullptr;
    return &g_surfaces[id];
}

bool surface_resize(int id, int w, int h) {
    Surface* s = surf(id);
    if (!s) return false;
    if (s->w == w && s->h == h) return true;
    // Games resize application_surface while it is being drawn to, so whatever pointed at the old one has to follow.
    bool base = g_base_target == s->tex, bound = gfx::current_target() == s->tex;
    drop(s->tex);
    bool made = make_surface(*s, w, h, s->scale);
    if (base) g_base_target = s->tex;
    if (bound) bind(s->tex);
    return made;
}

static Surface* app_surface() {
    if (g_surfaces.empty()) g_surfaces.resize(1);
    Surface& s = g_surfaces[0];
    int w = R->app_w > 0 ? R->app_w : g_game->window_w, h = R->app_h > 0 ? R->app_h : g_game->window_h;
    if (!s.alive || gfx::texture_lost(s.tex)) {
        if (s.tex) drop(s.tex);
        if (!make_surface(s, w, h, profile::SCALE)) return nullptr;
    }
    return &s;
}

void surface_free(int id) {
    Surface* s = surf(id);
    if (!s || id == 0) return;
    if (g_base_target == s->tex) g_base_target = nullptr;
    drop(s->tex);
    *s = Surface();
}

bool surface_exists(int id) { return id == 0 || surf(id) != nullptr; }

int surface_width(int id) {
    Surface* s = surf(id);
    if (id == 0 && !s) return g_game->window_w;
    return s ? s->w : -1;
}

int surface_height(int id) {
    Surface* s = surf(id);
    if (id == 0 && !s) return g_game->window_h;
    return s ? s->h : -1;
}

int surface_target() { return g_target_stack.empty() ? -1 : g_target_stack.back(); }

static Xform g_saved_xf;

static void surface_rect(const Surface& s) {
    g_view_rect[0] = g_proj_rect[0] = 0;
    g_view_rect[1] = g_proj_rect[1] = 0;
    g_view_rect[2] = g_proj_rect[2] = s.w;
    g_view_rect[3] = g_proj_rect[3] = s.h;
    g_custom_vp = false;
}

static void restore_rect() {
    for (int k = 0; k < 4; k++) g_view_rect[k] = g_proj_rect[k] = g_saved_rect[k];
    g_custom_vp = false;
}

bool surface_set_target(int id) {
    Surface* s = surf(id);
    if (!s) return false;
    if (g_target_stack.empty()) {
        g_saved_xf = g_xf;
        for (int k = 0; k < 4; k++) g_saved_rect[k] = g_view_rect[k];
    }
    g_target_stack.push_back(id);
    bind(s->tex);
    set_surface_xform(*s);
    surface_rect(*s);
    return true;
}

void surface_reset_target() {
    if (g_target_stack.empty()) return;
    g_target_stack.pop_back();
    if (g_target_stack.empty()) {
        bind(g_base_target);
        g_xf = g_saved_xf;
        restore_rect();
        return;
    }
    Surface* s = surf(g_target_stack.back());
    if (!s) {
        bind(g_base_target);
        g_xf = g_saved_xf;
        restore_rect();
        return;
    }
    bind(s->tex);
    set_surface_xform(*s);
    surface_rect(*s);
}

void draw_surface(int id, double x, double y, double xs, double ys, double angle, uint32_t color, double alpha) {
    Surface* s = surf(id);
    if (!s) return;
    TexSlot tmp;
    tmp.tex = s->tex;
    tmp.lw = (float)s->w;
    tmp.lh = (float)s->h;
    textured(&tmp, 0, 0, (float)s->w, (float)s->h, 0, 0, (float)s->w, (float)s->h, x, y, xs, ys, angle, argb(color, alpha));
}

void draw_surface_screen(int id, float u0, float v0, float u1, float v1, float x, float y, float w, float h, uint32_t color) {
    Surface* s = surf(id);
    if (!s) return;
    float k = s->scale;
    gfx::quad(s->tex, u0 * k, v0 * k, u1 * k, v1 * k, x, y, x + w, y + h, color, gfx::NORMAL, false);
}

bool surface_visible_bounds(int id, int& l, int& t, int& r, int& b) {
    Surface* s = surf(id);
    if (!s) return false;
    int pw = gfx::texture_width(s->tex), ph = gfx::texture_height(s->tex);
    std::vector<uint32_t> px((size_t)pw * ph);
    if (!gfx::read_pixels(s->tex, 0, 0, pw, ph, px.data())) return false;
    int x0 = pw, y0 = ph, x1 = -1, y1 = -1;
    for (int y = 0; y < ph; y++) {
        for (int x = 0; x < pw; x++) {
            uint32_t c = px[(size_t)y * pw + x];
            int a = (int)(c >> 24), lum = (int)((c & 255) + ((c >> 8) & 255) + ((c >> 16) & 255));
            if (a < 16 || lum < 48) continue;
            x0 = std::min(x0, x);
            y0 = std::min(y0, y);
            x1 = std::max(x1, x);
            y1 = std::max(y1, y);
        }
    }
    if (x1 < 0) return false;
    l = (int)std::floor(x0 / s->scale);
    t = (int)std::floor(y0 / s->scale);
    r = (int)std::ceil((x1 + 1) / s->scale);
    b = (int)std::ceil((y1 + 1) / s->scale);
    return true;
}

void draw_begin_offscreen() {
    g_xf = Xform();
    g_target_stack.clear();
    g_base_target = nullptr;
}

void draw_surface_part(int id, double l, double t, double w, double h, double x, double y, double xs, double ys, uint32_t color, double alpha) {
    Surface* s = surf(id);
    if (!s) return;
    TexSlot tmp;
    tmp.tex = s->tex;
    tmp.lw = (float)s->w;
    tmp.lh = (float)s->h;
    textured(&tmp, (float)l, (float)t, (float)(l + w), (float)(t + h), 0, 0, (float)w, (float)h, x, y, xs, ys, 0, argb(color, alpha));
}

int sprite_from_surface(int id, double x, double y, double w, double h, bool remove_back, bool smooth, double ox, double oy) {
    gfx::Texture* src = nullptr;
    float scale = profile::SCALE;
    float sx0 = (float)x, sy0 = (float)y;
    if (id == 0) {
        sx0 = g_win_ox + (float)x * scale;
        sy0 = g_win_oy + (float)y * scale;
    } else {
        Surface* s = surf(id);
        if (!s) return -1;
        src = s->tex;
        scale = s->scale;
        sx0 = (float)x * scale;
        sy0 = (float)y * scale;
    }
    int pw = std::max(1, (int)std::ceil(w * scale)), ph = std::max(1, (int)std::ceil(h * scale));
    std::vector<uint32_t> px((size_t)pw * ph);
    gfx::read_pixels(src, (int)sx0, (int)sy0, pw, ph, px.data());
    if (id == 0) {
        for (auto& p : px) p |= 0xFF000000u;
    }
    if (remove_back) {
        uint32_t key = px[(size_t)(ph - 1) * pw] & 0xFFFFFF;
        for (auto& p : px) {
            if ((p & 0xFFFFFF) == key) p = 0;
        }
    }
    gfx::Texture* t = gfx::texture_rgba(pw, ph, px.data());
    if (!t) return -1;
    int page = add_dynamic_page(t, (float)w, (float)h);
    TexItem ti{};
    ti.sx = 0;
    ti.sy = 0;
    ti.sw = (uint16_t)w;
    ti.sh = (uint16_t)h;
    ti.tw = (uint16_t)w;
    ti.th = (uint16_t)h;
    ti.bw = (uint16_t)w;
    ti.bh = (uint16_t)h;
    ti.page = (int16_t)page;
    g_game->items.push_back(ti);
    Sprite sp;
    sp.name = "__surface";
    sp.w = (int)w;
    sp.h = (int)h;
    sp.right = (int)w - 1;
    sp.bottom = (int)h - 1;
    sp.ox = (int)ox;
    sp.oy = (int)oy;
    sp.smooth = smooth;
    sp.dynamic = true;
    sp.masks_loaded = true;
    sp.frames.push_back((int)g_game->items.size() - 1);
    sp.owned.push_back(t);
    g_game->sprites.push_back(sp);
    return (int)g_game->sprites.size() - 1;
}

bool sprite_replace_file(int sprite, const std::string& path, int frames, bool remove_back, bool smooth, int ox, int oy) {
    if (sprite < 0 || sprite >= (int)g_game->sprites.size()) return false;
    std::vector<uint8_t> raw;
    std::string full = g_game->dir.empty() ? path : g_game->dir + "/" + path;
    if (!fs::read(full, raw)) return false;
#if defined(PORT_PNG)
    int w, h, n;
    uint8_t* px = stbi_load_from_memory(raw.data(), (int)raw.size(), &w, &h, &n, 4);
    if (!px) return false;
    frames = std::max(1, frames);
    int fw = w / frames;
    Sprite& sp = g_game->sprites[sprite];
    for (void* t : sp.owned) dynamic_page_free(t);
    sp.owned.clear();
    sp.frames.clear();
    std::vector<uint32_t> buf((size_t)fw * h);
    for (int f = 0; f < frames; f++) {
        for (int y = 0; y < h; y++) std::memcpy(&buf[(size_t)y * fw], px + ((size_t)y * w + (size_t)f * fw) * 4, (size_t)fw * 4);
        if (remove_back) {
            uint32_t key = buf[(size_t)(h - 1) * fw] & 0xFFFFFF;
            for (auto& p : buf) {
                if ((p & 0xFFFFFF) == key) p = 0;
            }
        }
        gfx::Texture* t = gfx::texture_rgba(fw, h, buf.data());
        int page = add_dynamic_page(t, (float)fw, (float)h);
        TexItem ti{};
        ti.sw = ti.tw = ti.bw = (uint16_t)fw;
        ti.sh = ti.th = ti.bh = (uint16_t)h;
        ti.page = (int16_t)page;
        g_game->items.push_back(ti);
        sp.frames.push_back((int)g_game->items.size() - 1);
        sp.owned.push_back(t);
    }
    stbi_image_free(px);
    sp.w = fw;
    sp.h = h;
    sp.ox = ox;
    sp.oy = oy;
    sp.left = 0;
    sp.top = 0;
    sp.right = fw - 1;
    sp.bottom = h - 1;
    sp.smooth = smooth;
    sp.dynamic = true;
    sp.masks.clear();
    sp.masks_loaded = true;
    return true;
#else
    return false;
#endif
}

static gfx::Texture* texture_of(int h) {
    if ((h & ~TEX_INDEX) == TEX_PAGE) {
        TexSlot* s = slot(h & TEX_INDEX);
        return s ? s->tex : nullptr;
    }
    if ((h & ~TEX_INDEX) == TEX_SURF) {
        Surface* s = surf(h & TEX_INDEX);
        return s ? s->tex : nullptr;
    }
    return nullptr;
}

static gfx::Vertex lerp_vertex(const gfx::Vertex& a, const gfx::Vertex& b, float t) {
    gfx::Vertex o;
    o.x = a.x + (b.x - a.x) * t;
    o.y = a.y + (b.y - a.y) * t;
    o.u = a.u + (b.u - a.u) * t;
    o.v = a.v + (b.v - a.v) * t;
    o.color = lerp_color(a.color, b.color, t);
    return o;
}

static float cell_side(const gfx::Vertex& p, int edge, float cu, float cv) {
    switch (edge) {
        case 0: return p.u - cu;
        case 1: return cu + 1 - p.u;
        case 2: return p.v - cv;
        default: return cv + 1 - p.v;
    }
}

static void clip_cell(const gfx::Vertex* tri, float cu, float cv, std::vector<gfx::Vertex>& out) {
    std::vector<gfx::Vertex> poly(tri, tri + 3), next;
    for (int e = 0; e < 4 && poly.size() >= 3; e++) {
        next.clear();
        for (size_t i = 0; i < poly.size(); i++) {
            const gfx::Vertex& a = poly[i];
            const gfx::Vertex& b = poly[(i + 1) % poly.size()];
            float da = cell_side(a, e, cu, cv), db = cell_side(b, e, cu, cv);
            if (da >= 0) next.push_back(a);
            if ((da >= 0) != (db >= 0)) next.push_back(lerp_vertex(a, b, da / (da - db)));
        }
        poly.swap(next);
    }
    if (poly.size() < 3) return;
    for (gfx::Vertex& p : poly) {
        p.u -= cu;
        p.v -= cv;
    }
    for (size_t i = 1; i + 1 < poly.size(); i++) {
        out.push_back(poly[0]);
        out.push_back(poly[i]);
        out.push_back(poly[i + 1]);
    }
}

static void wrap_uvs(std::vector<gfx::Vertex>& v) {
    std::vector<gfx::Vertex> out;
    for (size_t i = 0; i + 2 < v.size(); i += 3) {
        float u0 = std::min({v[i].u, v[i + 1].u, v[i + 2].u}), u1 = std::max({v[i].u, v[i + 1].u, v[i + 2].u});
        float v0 = std::min({v[i].v, v[i + 1].v, v[i + 2].v}), v1 = std::max({v[i].v, v[i + 1].v, v[i + 2].v});
        int cu0 = (int)std::floor(u0), cv0 = (int)std::floor(v0);
        int cu1 = std::max(cu0, (int)std::ceil(u1) - 1), cv1 = std::max(cv0, (int)std::ceil(v1) - 1);
        if ((cu1 - cu0 + 1) * (cv1 - cv0 + 1) > 4096) continue;
        for (int cv = cv0; cv <= cv1; cv++) {
            for (int cu = cu0; cu <= cu1; cu++) clip_cell(&v[i], (float)cu, (float)cv, out);
        }
    }
    v.swap(out);
}

void draw_vertices(int tex, std::vector<gfx::Vertex>& v) {
    gfx::Texture* t = nullptr;
    if (tex != -1) {
        t = texture_of(tex);
        if (!t) return;
    }
    if (t && g_draw.repeat) wrap_uvs(v);
    float tw = t ? (float)gfx::texture_width(t) : 0, th = t ? (float)gfx::texture_height(t) : 0;
    for (gfx::Vertex& p : v) {
        map(p.x, p.y);
        p.u *= tw;
        p.v *= th;
    }
    put(t, v.data(), (int)v.size(), g_draw.smooth);
}

static void corner_mix(const double* px, const double* py, const uint32_t* col, double fx, double fy, gfx::Vertex& o) {
    double w[4] = {(1 - fx) * (1 - fy), fx * (1 - fy), fx * fy, (1 - fx) * fy};
    double x = 0, y = 0, c[4] = {0, 0, 0, 0};
    for (int k = 0; k < 4; k++) {
        x += px[k] * w[k];
        y += py[k] * w[k];
        for (int s = 0; s < 4; s++) c[s] += ((col[k] >> (s * 8)) & 255) * w[k];
    }
    float X = (float)x, Y = (float)y;
    map(X, Y);
    o.x = X;
    o.y = Y;
    o.color = 0;
    for (int s = 0; s < 4; s++) o.color |= (uint32_t)std::clamp((int)std::lround(c[s]), 0, 255) << (s * 8);
}

static void quad_piece(gfx::Texture* tex, float u0, float v0, float u1, float v1, double fx0, double fy0, double fx1, double fy1, const double* px, const double* py,
                       const uint32_t* col) {
    gfx::Vertex q[4];
    double fx[4] = {fx0, fx1, fx1, fx0}, fy[4] = {fy0, fy0, fy1, fy1};
    float us[4] = {u0, u1, u1, u0}, vs[4] = {v0, v0, v1, v1};
    for (int k = 0; k < 4; k++) {
        corner_mix(px, py, col, fx[k], fy[k], q[k]);
        q[k].u = us[k];
        q[k].v = vs[k];
    }
    gfx::Vertex tri[6] = {q[0], q[1], q[2], q[0], q[2], q[3]};
    put(tex, tri, 6, g_draw.smooth);
}

void draw_sprite_quad(int sprite, int frame, double l, double t, double w, double h, const double* px, const double* py, const uint32_t* col) {
    const TexItem* it = sprite_item(sprite, frame);
    if (!it || w == 0 || h == 0) return;
    double x0 = std::max(l, (double)it->tx), y0 = std::max(t, (double)it->ty);
    double x1 = std::min(l + w, (double)(it->tx + it->tw)), y1 = std::min(t + h, (double)(it->ty + it->th));
    if (x1 <= x0 || y1 <= y0) return;
    double kx = it->tw ? (double)it->sw / it->tw : 1, ky = it->th ? (double)it->sh / it->th : 1;
    double ix0 = (x0 - it->tx) * kx, iy0 = (y0 - it->ty) * ky, ix1 = (x1 - it->tx) * kx, iy1 = (y1 - it->ty) * ky;
    auto piece = [&](int page, double a0, double b0, double a1, double b1, double ox, double oy) {
        TexSlot* s = slot(page);
        if (!s || a1 <= a0 || b1 <= b0) return;
        float pu = (float)gfx::texture_width(s->tex) / s->lw, pv = (float)gfx::texture_height(s->tex) / s->lh;
        double fx0 = (it->tx + a0 / kx - l) / w, fx1 = (it->tx + a1 / kx - l) / w;
        double fy0 = (it->ty + b0 / ky - t) / h, fy1 = (it->ty + b1 / ky - t) / h;
        quad_piece(s->tex, (float)(ox + a0) * pu, (float)(oy + b0) * pv, (float)(ox + a1) * pu, (float)(oy + b1) * pv, fx0, fy0, fx1, fy1, px, py, col);
    };
    if (it->page >= 0) {
        piece(it->page, ix0, iy0, ix1, iy1, it->sx, it->sy);
        return;
    }
    int split = -it->page - 1;
    if (split >= (int)g_game->splits.size()) return;
    for (const Piece& p : g_game->splits[split]) {
        double a0 = std::max(ix0, (double)p.x), b0 = std::max(iy0, (double)p.y);
        double a1 = std::min(ix1, (double)(p.x + p.w)), b1 = std::min(iy1, (double)(p.y + p.h));
        piece(p.page, a0, b0, a1, b1, (double)p.sx - p.x, (double)p.sy - p.y);
    }
}

void draw_surface_quad(int id, double l, double t, double w, double h, const double* px, const double* py, const uint32_t* col) {
    Surface* s = surf(id);
    if (!s || w == 0 || h == 0) return;
    double x0 = std::max(l, 0.0), y0 = std::max(t, 0.0), x1 = std::min(l + w, (double)s->w), y1 = std::min(t + h, (double)s->h);
    if (x1 <= x0 || y1 <= y0) return;
    float k = s->scale;
    quad_piece(s->tex, (float)x0 * k, (float)y0 * k, (float)x1 * k, (float)y1 * k, (x0 - l) / w, (y0 - t) / h, (x1 - l) / w, (y1 - t) / h, px, py, col);
}

static int item_page(const TexItem* it) {
    if (it->page >= 0) return it->page;
    int split = -it->page - 1;
    if (split >= (int)g_game->splits.size() || g_game->splits[split].empty()) return -1;
    return g_game->splits[split][0].page;
}

static bool page_size(int page, double& w, double& h) {
    slot(-1);
    if (page < 0 || page >= (int)g_slots.size()) return false;
    w = g_slots[page].lw;
    h = g_slots[page].lh;
    return w > 0 && h > 0;
}

int sprite_texture(int sprite, int frame) {
    const TexItem* it = sprite_item(sprite, frame);
    int page = it ? item_page(it) : -1;
    return page < 0 ? -1 : TEX_PAGE | page;
}

bool sprite_uvs(int sprite, int frame, double* out) {
    const TexItem* it = sprite_item(sprite, frame);
    double lw, lh;
    if (!it) return false;
    double sx = it->sx, sy = it->sy;
    int page = item_page(it);
    if (it->page < 0 && page >= 0) {
        const Piece& p = g_game->splits[-it->page - 1][0];
        sx = p.sx - p.x;
        sy = p.sy - p.y;
    }
    if (!page_size(page, lw, lh)) return false;
    out[0] = sx / lw;
    out[1] = sy / lh;
    out[2] = (sx + it->sw) / lw;
    out[3] = (sy + it->sh) / lh;
    out[4] = it->tx;
    out[5] = it->ty;
    out[6] = it->bw ? (double)it->tw / it->bw : 1;
    out[7] = it->bh ? (double)it->th / it->bh : 1;
    return true;
}

int surface_texture(int id) { return surf(id) ? TEX_SURF | id : -1; }

int page_texture(int page) { return page < 0 ? -1 : TEX_PAGE | page; }

bool texture_size(int tex, double& w, double& h) {
    if ((tex & ~TEX_INDEX) == TEX_PAGE) return page_size(tex & TEX_INDEX, w, h);
    if ((tex & ~TEX_INDEX) == TEX_SURF) {
        Surface* s = surf(tex & TEX_INDEX);
        if (!s) return false;
        w = s->w;
        h = s->h;
        return true;
    }
    return false;
}

bool texture_ready(int tex) {
    if ((tex & ~TEX_INDEX) == TEX_SURF) return surf(tex & TEX_INDEX) != nullptr;
    if ((tex & ~TEX_INDEX) != TEX_PAGE) return false;
    int page = tex & TEX_INDEX;
    slot(-1);
#if defined(__NDS__)
    return page < (int)g_slots.size();
#else
    return page < (int)g_slots.size() && g_slots[page].tex != nullptr;
#endif
}

void texture_fetch(int tex) {
#if defined(__NDS__)
    (void)tex;
#else
    if ((tex & ~TEX_INDEX) == TEX_PAGE) slot(tex & TEX_INDEX);
#endif
}

gfx::Texture* surface_gfx(int id) {
    Surface* s = surf(id);
    return s ? s->tex : nullptr;
}

int surface_current() {
    if (!g_target_stack.empty()) return g_target_stack.back();
    if (!g_base_target) return -1;
    for (size_t i = 0; i < g_surfaces.size(); i++) {
        if (g_surfaces[i].alive && g_surfaces[i].tex == g_base_target) return (int)i;
    }
    return -1;
}

bool surface_copy_rect(int dst, int x, int y, int src, int sx, int sy, int w, int h) {
    Surface* d = surf(dst);
    Surface* s = surf(src);
    if (!d || !s || d == s || w <= 0 || h <= 0) return false;
    float k = s->scale, kd = d->scale;
    gfx::Blend copy{gfx::F_ONE, gfx::F_ZERO};
    offscreen(d->tex, [&] {
        gfx::quad(s->tex, sx * k, sy * k, (sx + w) * k, (sy + h) * k, x * kd, y * kd, (x + w) * kd, (y + h) * kd, 0xFFFFFFFFu, copy, false);
    });
    g_alpha_serial++;
    return true;
}

bool surface_read(int id, int x, int y, int w, int h, std::vector<uint32_t>& out) {
    if (w <= 0 || h <= 0) return false;
    gfx::Texture* tex = nullptr;
    float k = profile::SCALE, ox = g_win_ox, oy = g_win_oy;
    if (id >= 0) {
        Surface* s = surf(id);
        if (!s) return false;
        tex = s->tex;
        k = s->scale;
        ox = oy = 0;
    }
    int dx0 = (int)std::floor(ox + x * k), dy0 = (int)std::floor(oy + y * k);
    int dw = (int)std::ceil(w * k) + 1, dh = (int)std::ceil(h * k) + 1;
    std::vector<uint32_t> dev((size_t)dw * dh);
    if (!gfx::read_pixels(tex, dx0, dy0, dw, dh, dev.data())) return false;
    out.resize((size_t)w * h);
    for (int j = 0; j < h; j++) {
        int sy = std::clamp((int)std::floor(oy + (y + j + 0.5f) * k) - dy0, 0, dh - 1);
        for (int i = 0; i < w; i++) {
            int sx = std::clamp((int)std::floor(ox + (x + i + 0.5f) * k) - dx0, 0, dw - 1);
            out[(size_t)j * w + i] = dev[(size_t)sy * dw + sx];
        }
    }
    return true;
}

bool surface_write_scaled(int id, const uint32_t* px, int pw, int ph) {
    Surface* s = surf(id);
    if (!s) return false;
    gfx::Texture* t = gfx::texture_rgba(pw, ph, px);
    if (!t) return false;
    float tw = (float)gfx::texture_width(s->tex), th = (float)gfx::texture_height(s->tex);
    gfx::Blend copy{gfx::F_ONE, gfx::F_ZERO};
    offscreen(s->tex, [&] { gfx::quad(t, 0, 0, tw, th, 0, 0, (float)pw, (float)ph, 0xFFFFFFFFu, copy, false); });
    gfx::texture_destroy(t);
    g_alpha_serial++;
    return true;
}

bool surface_write(int id, const uint32_t* px) {
    Surface* s = surf(id);
    return s && surface_write_scaled(id, px, s->w, s->h);
}

int font_from_sprite(int sprite, const std::string& map, bool prop, int sep) {
    if (sprite < 0 || sprite >= (int)g_game->sprites.size()) return -1;
    const Sprite& sp = g_game->sprites[sprite];
    if (sp.frames.empty()) return -1;
    Font f;
    f.name = f.display = "sprite_font: " + sp.name;
    int widest = 0, tallest = 0;
    for (int frame : sp.frames) {
        const TexItem* it = item(frame);
        if (!it) continue;
        widest = std::max(widest, (int)(prop ? it->tw : it->bw));
        tallest = std::max(tallest, (int)it->bh);
    }
    int n = 0;
    for (size_t i = 0; i < map.size() && n < (int)sp.frames.size();) {
        uint32_t ch = next_char(map, i);
        const TexItem* it = item(sp.frames[n]);
        int w = it ? (prop ? it->tw : it->bw) : 0;
        if (ch <= 0xFFFF) f.glyphs.push_back({(uint16_t)ch, (uint16_t)n, 0, (uint16_t)w, (uint16_t)tallest, (int16_t)(sep + w), 0});
        n++;
    }
    std::sort(f.glyphs.begin(), f.glyphs.end(), [](const Glyph& a, const Glyph& b) { return a.ch < b.ch; });
    if (!f.find(' ')) {
        f.glyphs.push_back({(uint16_t)' ', 0, 0, 0, 0, (int16_t)(sep + widest), 0});
        std::sort(f.glyphs.begin(), f.glyphs.end(), [](const Glyph& a, const Glyph& b) { return a.ch < b.ch; });
    }
    f.size = (float)tallest;
    f.line_height = tallest;
    f.first = f.glyphs.front().ch;
    f.last = f.glyphs.back().ch;
    g_game->fonts.push_back(std::move(f));
    int id = (int)g_game->fonts.size() - 1;
    g_sprite_fonts.push_back({id, sprite, prop});
    return id;
}

static void default_view(double* m) {
    for (int k = 0; k < 16; k++) m[k] = k % 5 == 0 ? 1 : 0;
    m[12] = -(g_proj_rect[0] + g_proj_rect[2] / 2);
    m[13] = -(g_proj_rect[1] + g_proj_rect[3] / 2);
    m[14] = 16000;
}

static void default_projection(double* m) {
    for (int k = 0; k < 16; k++) m[k] = 0;
    m[0] = g_proj_rect[2] != 0 ? 2 / g_proj_rect[2] : 1;
    m[5] = g_proj_rect[3] != 0 ? 2 / g_proj_rect[3] : 1;
    m[10] = 1.0 / (32000 - 1);
    m[14] = 1.0 / (1 - 32000);
    m[15] = 1;
}

void matrix_read(int kind, double* m) {
    if (kind == MAT_WORLD) {
        std::copy(g_world, g_world + 16, m);
    } else if (g_custom_vp) {
        std::copy(kind == MAT_VIEW ? g_view_mat : g_proj_mat, (kind == MAT_VIEW ? g_view_mat : g_proj_mat) + 16, m);
    } else if (kind == MAT_VIEW) {
        default_view(m);
    } else {
        default_projection(m);
    }
}

void matrix_write(int kind, const double* m) {
    if (kind == MAT_WORLD) {
        std::copy(m, m + 16, g_world);
        g_world_on = false;
        for (int k = 0; k < 16; k++) {
            if (m[k] != (k % 5 == 0 ? 1 : 0)) g_world_on = true;
        }
        return;
    }
    if (!g_custom_vp) {
        default_view(g_view_mat);
        default_projection(g_proj_mat);
    }
    std::copy(m, m + 16, kind == MAT_VIEW ? g_view_mat : g_proj_mat);
    for (int r = 0; r < 4; r++) {
        for (int c = 0; c < 4; c++) {
            double sum = 0;
            for (int k = 0; k < 4; k++) sum += g_view_mat[r * 4 + k] * g_proj_mat[k * 4 + c];
            g_vp[r * 4 + c] = sum;
        }
    }
    g_custom_vp = true;
}

struct DrawItem {
    double depth;
    int kind;
    int index;
};

static void draw_backgrounds(bool foreground) {
    for (auto& b : R->bgs) {
        if (!b.visible || b.foreground != foreground || b.index < 0) continue;
        if (b.stretch) {
            draw_background_stretched(b.index, 0, 0, R->room_w, R->room_h, b.blend, b.alpha);
        } else {
            draw_background_tiled(b.index, b.x, b.y, b.xscale, b.yscale, b.htiled, b.vtiled, b.blend, b.alpha);
        }
    }
}

static void draw_tile(const TileState& t) {
    if (!t.visible) return;
    draw_background_part(t.bg, t.sx, t.sy, t.w, t.h, t.x, t.y, t.xscale, t.yscale, t.blend, t.alpha);
}

static void sorted_event(int sub) {
    std::vector<Instance*> list;
    for (Instance* i : R->insts) {
        if (i->dead || !i->active || !i->visible || !layer_drawable(i)) continue;
        if (find_event(i->object, EV_DRAW, sub) < 0) continue;
        list.push_back(i);
    }
    std::stable_sort(list.begin(), list.end(), [](Instance* a, Instance* b) { return a->depth > b->depth; });
    for (Instance* i : list) {
        if (!i->dead && i->active) perform_event(i, i, EV_DRAW, sub);
    }
}

static void set_view_rect(double x, double y, double w, double h) {
    g_view_rect[0] = g_proj_rect[0] = x;
    g_view_rect[1] = g_proj_rect[1] = y;
    g_view_rect[2] = g_proj_rect[2] = w;
    g_view_rect[3] = g_proj_rect[3] = h;
    g_custom_vp = false;
}

static void draw_view() {
    sorted_event(72);
    draw_backgrounds(false);
    std::vector<DrawItem> items;
    for (size_t k = 0; k < R->tiles.size(); k++) items.push_back({R->tiles[k].depth, 0, (int)k});
    std::vector<Instance*> list;
    for (Instance* i : R->insts) {
        if (i->dead || !i->active || !i->visible) continue;
        items.push_back({i->depth, 1, (int)list.size()});
        list.push_back(i);
    }
    std::stable_sort(items.begin(), items.end(), [](const DrawItem& a, const DrawItem& b) {
        if (a.depth != b.depth) return a.depth > b.depth;
        return a.kind < b.kind;
    });
    for (const DrawItem& it : items) {
        if (it.kind == 0) {
            if (it.index < (int)R->tiles.size()) draw_tile(R->tiles[it.index]);
        } else {
            Instance* i = list[it.index];
            if (!i->dead && i->active && i->visible) perform_event(i, i, EV_DRAW, 0);
        }
    }
    draw_backgrounds(true);
    sorted_event(73);
}

static void view_xform(double x, double y, double w, double h, double angle, double px, double py, double pw, double ph, float scale, float offx, float offy) {
    g_xf = Xform();
    float kx = w != 0 ? (float)(pw / w) : 1.0f;
    float ky = h != 0 ? (float)(ph / h) : 1.0f;
    g_xf.sx = kx * scale;
    g_xf.sy = ky * scale;
    g_xf.ox = offx + scale * (float)(px - x * kx);
    g_xf.oy = offy + scale * (float)(py - y * ky);
    g_xf.angle = (float)-angle;
    g_xf.cx = (float)(x + w / 2);
    g_xf.cy = (float)(y + h / 2);
}

void apply_camera(int cam) {
    Camera* c = camera_get(cam);
    if (!c) return;
    double tw = g_game->window_w, th = g_game->window_h;
    float scale = profile::SCALE, offx = 0, offy = 0;
    if (!g_target_stack.empty()) {
        if (Surface* s = surf(g_target_stack.back())) {
            tw = s->w;
            th = s->h;
            scale = s->scale;
        }
    } else if (!g_base_target) {
        offx = g_win_ox;
        offy = g_win_oy;
    } else if (Surface* s = surf(0)) {
        tw = s->w;
        th = s->h;
        scale = s->scale;
    }
    view_xform(c->x, c->y, c->w, c->h, c->angle, 0, 0, tw, th, scale, offx, offy);
    set_view_rect(c->x, c->y, c->w, c->h);
}

static void gui_xform() {
    g_xf = Xform();
    double gw = R->gui_w > 0 ? R->gui_w : g_game->window_w, gh = R->gui_h > 0 ? R->gui_h : g_game->window_h;
    g_xf.sx = (float)(g_game->window_w / gw) * profile::SCALE;
    g_xf.sy = (float)(g_game->window_h / gh) * profile::SCALE;
    g_xf.ox = g_win_ox;
    g_xf.oy = g_win_oy;
}

static void draw_view_layers() {
    sorted_event(72);
    draw_layers();
    sorted_event(73);
}

static void draw_port_credit() {
    if (!room_in({"room_introimage", "PLACE_CHAPTER_SELECT", "PLACE_CHAPTER_SELECT_2x", "PLACE_MENU"})) return;
    bool small = profile::SCALE < 0.5f;
    const char* face = g_game->gms2() ? (small ? "fnt_main" : "fnt_mainbig") : "fnt_maintext";
    double size = g_game->gms2() && !small ? 1 : 2;
    int font = -1;
    for (size_t i = 0; i < g_game->fonts.size(); i++) {
        if (g_game->fonts[i].name == face) font = (int)i;
    }
    if (font < 0) return;
    DrawState saved = g_draw;
    g_draw = DrawState();
    g_draw.font = font;
    g_draw.halign = 2;
    set_window_xform();
    double right = g_game->window_w - 8;
    const std::string lines[] = {std::string("v") + PORT_VERSION, "ported by kotwicha"};
    double y = 4;
    for (const std::string& line : lines) {
        draw_text(right, y, line, -1, -1, size, size, 0, 0xFFFFFF, 0xFFFFFF, 0xFFFFFF, 0xFFFFFF, 0.8);
        y += text_height(line, -1, -1) * size;
    }
    g_draw = saved;
}

static void draw_frame_layers() {
    g_frame++;
    drop_doomed();
    g_win_ox = std::floor((gfx::SCREEN_W - g_game->window_w * profile::SCALE) / 2);
    g_win_oy = std::floor((gfx::SCREEN_H - g_game->window_h * profile::SCALE) / 2);
    gfx::begin_frame();
    shaded_release();
    g_target_stack.clear();
    g_base_target = nullptr;
    set_window_xform();
    float wx0 = g_win_ox, wy0 = g_win_oy;
    float wx1 = wx0 + g_game->window_w * profile::SCALE, wy1 = wy0 + g_game->window_h * profile::SCALE;
    gfx::quad(nullptr, 0, 0, 0, 0, wx0, wy0, wx1, wy1, 0xFF000000u, gfx::NORMAL, false);
    sorted_event(76);
    Surface* app = R->app_surface ? app_surface() : nullptr;
    float scale = profile::SCALE, offx = wx0, offy = wy0;
    double tw = g_game->window_w, th = g_game->window_h;
    if (app) {
        g_base_target = app->tex;
        bind(app->tex);
        unclip();
        if (R->room_draw_color) gfx::clear((R->room_color & 0xFFFFFF) | 0xFF000000u);
        scale = app->scale;
        offx = offy = 0;
        tw = app->w;
        th = app->h;
    }
    double ew = R->views_enabled && R->port_w > 0 ? R->port_w : g_game->window_w;
    double eh = R->views_enabled && R->port_h > 0 ? R->port_h : g_game->window_h;
    double kx = tw / ew, ky = th / eh;
    bool any = false;
    if (R->views_enabled) {
        for (int v = 0; v < 8; v++) {
            ViewState& vs = R->views[v];
            if (!vs.visible) continue;
            Camera* c = camera_get(vs.camera);
            double cx = c ? c->x : vs.x, cy = c ? c->y : vs.y, cw = c ? c->w : vs.w, ch = c ? c->h : vs.h, ca = c ? c->angle : vs.angle;
            R->view_current = v;
            any = true;
            Surface* vsurf = vs.surface > 0 ? surf(vs.surface) : nullptr;
            if (vsurf) {
                bind(vsurf->tex);
                unclip();
                view_xform(cx, cy, cw, ch, ca, 0, 0, vsurf->w, vsurf->h, vsurf->scale, 0, 0);
                g_base_target = vsurf->tex;
            } else {
                double px = vs.px * kx, py = vs.py * ky, pw = vs.pw * kx, ph = vs.ph * ky;
                view_xform(cx, cy, cw, ch, ca, px, py, pw, ph, scale, offx, offy);
                clip((int)std::floor(offx + px * scale), (int)std::floor(offy + py * scale), (int)std::ceil(pw * scale), (int)std::ceil(ph * scale));
            }
            set_view_rect(cx, cy, cw, ch);
            draw_view_layers();
            g_target_stack.clear();
            app = R->app_surface ? app_surface() : nullptr;
            g_base_target = app ? app->tex : nullptr;
            bind(g_base_target);
            unclip();
        }
    }
    if (!any) {
        R->view_current = 0;
        view_xform(0, 0, R->room_w, R->room_h, 0, 0, 0, tw, th, scale, offx, offy);
        set_view_rect(0, 0, R->room_w, R->room_h);
        draw_view_layers();
        app = R->app_surface ? app_surface() : nullptr;
        g_target_stack.clear();
    }
    R->view_current = 0;
    g_base_target = nullptr;
    bind(nullptr);
    unclip();
    set_window_xform();
    if (app && R->app_surface_draw) {
        gfx::Blend opaque{gfx::F_ONE, gfx::F_ZERO};
        gfx::quad(app->tex, 0, 0, (float)gfx::texture_width(app->tex), (float)gfx::texture_height(app->tex), wx0, wy0, wx1, wy1, 0xFFFFFFFFu, opaque, false);
    }
    sorted_event(77);
    g_target_stack.clear();
    bind(nullptr);
    gui_xform();
    sorted_event(74);
    sorted_event(64);
    sorted_event(75);
    g_target_stack.clear();
    bind(nullptr);
    unclip();
    draw_port_credit();
}

void draw_frame() {
    if (g_game->gms2()) {
        draw_frame_layers();
        return;
    }
    g_frame++;
    drop_doomed();
    g_win_ox = std::floor((gfx::SCREEN_W - g_game->window_w * profile::SCALE) / 2);
    g_win_oy = std::floor((gfx::SCREEN_H - g_game->window_h * profile::SCALE) / 2);
    gfx::begin_frame();
    shaded_release();
    g_target_stack.clear();
    set_window_xform();
    float wx0 = g_win_ox, wy0 = g_win_oy;
    float wx1 = wx0 + g_game->window_w * profile::SCALE, wy1 = wy0 + g_game->window_h * profile::SCALE;
    if (R->room_draw_color) gfx::quad(nullptr, 0, 0, 0, 0, wx0, wy0, wx1, wy1, (R->room_color & 0xFFFFFF) | 0xFF000000u, gfx::NORMAL, false);
    sorted_event(76);
    if (R->views_enabled) {
        for (int v = 0; v < 8; v++) {
            const ViewState& vs = R->views[v];
            if (!vs.visible) continue;
            R->view_current = v;
            set_view_xform(vs);
            set_view_rect(vs.x, vs.y, vs.w, vs.h);
            float x0 = g_win_ox + (float)vs.px * profile::SCALE, y0 = g_win_oy + (float)vs.py * profile::SCALE;
            clip((int)std::floor(x0), (int)std::floor(y0), (int)std::ceil(vs.pw * profile::SCALE), (int)std::ceil(vs.ph * profile::SCALE));
            draw_view();
            bind(nullptr);
            g_target_stack.clear();
        }
        R->view_current = 0;
    } else {
        R->view_current = 0;
        set_window_xform();
        set_view_rect(0, 0, R->room_w, R->room_h);
        clip((int)wx0, (int)wy0, (int)(wx1 - wx0), (int)(wy1 - wy0));
        draw_view();
        bind(nullptr);
        g_target_stack.clear();
    }
    unclip();
    set_window_xform();
    sorted_event(77);
    sorted_event(74);
    sorted_event(64);
    sorted_event(75);
    bind(nullptr);
    unclip();
    draw_port_credit();
}

}
