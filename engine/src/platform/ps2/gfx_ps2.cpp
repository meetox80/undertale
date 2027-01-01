#include "../gfx.h"
#include "ps2.h"

#include <dma.h>
#include <dma_tags.h>
#include <gif_tags.h>
#include <graph.h>
#include <gs_gp.h>
#include <gs_privileged.h>
#include <gs_psm.h>
#include <kernel.h>
#include <malloc.h>
#include <screenshot.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <unordered_map>
#include <utility>
#include <vector>

namespace ps2 {

static volatile uint32_t g_vcount = 0;
static int g_hz = 60;
static int g_vsync_sema = -1;
static volatile int g_vsync_waiting = 0;

uint32_t vsync_count() { return g_vcount; }
int refresh_hz() { return g_hz; }

void wait_vsync() {
    g_vsync_waiting = 1;
    WaitSema(g_vsync_sema);
}

}

namespace gfx {

constexpr int PAGES = 512;
constexpr int FULL_FBW = (SCREEN_W + 63) / 64;
constexpr int FULL_PAGES = FULL_FBW * ((SCREEN_H + 31) / 32);
constexpr int P_SCREEN0 = 0;
constexpr int P_SCREEN1 = FULL_PAGES;
constexpr int P_TEX = 2 * FULL_PAGES;
constexpr int RING_MIN = 160;
constexpr int P_TARGETS = P_TEX + RING_MIN;
constexpr int TEX_LIMIT = 512;
constexpr int CHAIN_QW = 8192;
constexpr int OFS = 2048 * 16;
constexpr float REACH = 1900.0f;
constexpr uint64_t Q_ONE = (uint64_t)0x3F800000u << 32;
constexpr uint32_t RGB_MASK = 0x00FFFFFFu;
constexpr uint64_t CSR_FINISH = 2;
constexpr int READBACK_PIXELS = 16384;

constexpr int AT_NEVER = 0, AT_ALWAYS = 1, AT_LESS = 2, AT_GEQUAL = 5;
constexpr int AF_KEEP = 0, AF_RGB = 3;

static_assert(P_TARGETS + FULL_PAGES <= PAGES, "VRAM layout leaves no room for render targets");
static_assert(TEX_LIMIT / 64 * (TEX_LIMIT / 32) + 1 <= RING_MIN, "texture ring cannot hold the largest texture");

struct Texture {
    int w = 0;
    int h = 0;
    int stride = 0;
    int rows = 0;
    int psm = GS_PSM_32;
    int tbw = 1;
    int tw = 0;
    int th = 0;
    int pages = 0;
    uint8_t* pixels = nullptr;
    uint32_t* clut = nullptr;
    size_t bytes = 0;
    int ring = -1;
    int home = -1;
    int fbw = 1;
    int home_pages = 0;
    uint32_t used = 0;
    bool target = false;
};

enum Kind : uint8_t { K_NONE, K_TSPR, K_FSPR, K_TTRI, K_FTRI };

struct Regs {
    uint64_t frame, zbuf, test, alpha, scissor, xyoffset, tex0, tex1, clamp, prim;
};

struct Box {
    int x0, y0, x1, y1;
    bool empty() const { return x1 <= x0 || y1 <= y0; }
};

struct PVert {
    float x, y, u, v;
    uint32_t color;
};

struct Pass {
    uint64_t alpha;
    uint64_t test;
    uint32_t mask;
    bool abe;
    int8_t over;
};

struct Geo {
    bool sprites;
    Texture* tex;
    bool smooth;
    Blend blend;
    const PVert* v;
    int n;
};

static uint64_t g_chain[2][CHAIN_QW * 2] __attribute__((aligned(64)));
static int g_cur_chain = 0;
static uint64_t* g_q = nullptr;
static uint64_t* g_qbase = nullptr;
static uint64_t* g_qend = nullptr;
static uint64_t* g_cnt = nullptr;
static uint32_t g_gs_serial = 0;

static uint64_t* g_tag = nullptr;
static int g_tag_count = 0;
static int g_tag_nreg = 0;
static uint64_t g_tag_regs = 0;
static Kind g_kind = K_NONE;

static Regs g_want;
static Regs g_sent;
static bool g_sent_valid = false;
static bool g_force_tex0 = false;
static bool g_drawn_since_flush = true;

static Texture* g_owner[PAGES];
static bool g_reserved[PAGES];
static uint32_t g_stamp = 1;
static std::vector<Texture*> g_garbage;
static std::vector<void*> g_ram_garbage;
static std::vector<Texture*> g_targets;

static int g_screen_page[2] = {P_SCREEN0, P_SCREEN1};
static int g_back = 1;
static int g_shown = 0;
static bool g_drawn = false;
static uint32_t g_ticks = 0;
static uint32_t g_vbase = 0;

static Texture* g_cur = nullptr;
static Box g_sc = {0, 0, SCREEN_W, SCREEN_H};
static uint32_t g_mask = 0;
static bool g_target_ok = true;

static uint32_t g_readback[READBACK_PIXELS] __attribute__((aligned(64)));
static int g_readback_page = -1, g_readback_fbw = 0, g_readback_y = 0, g_readback_rows = 0;
static uint32_t g_readback_serial = 0;
static std::vector<uint32_t> g_shot;
static std::vector<PVert> g_conv;

void* alloc(size_t bytes) { return memalign(64, bytes ? (bytes + 63) & ~(size_t)63 : 64); }

void release(void* p) { std::free(p); }

static uint32_t phys(const void* p) { return (uint32_t)(uintptr_t)p & 0x0FFFFFFFu; }

static int log2_ceil(int n) {
    int l = 0;
    while ((1 << l) < n) l++;
    return l;
}

static inline int clut_slot(int i) { return (i & 0xE7) | ((i & 0x08) << 1) | ((i & 0x10) >> 1); }

static inline uint32_t gs_alpha(uint32_t a) { return (a * 128 + 127) / 255; }

static inline uint32_t rgba_from_gs(uint32_t v) {
    uint32_t a = v >> 24;
    a = a >= 128 ? 255 : (a * 255 + 64) / 128;
    return (v & 0x00FFFFFFu) | (a << 24);
}

static inline uint32_t gs_from_rgba(uint32_t c) { return (c & 0x00FFFFFFu) | (gs_alpha(c >> 24) << 24); }

static void chain_reset() {
    g_qbase = g_chain[g_cur_chain];
    g_q = g_qbase;
    g_qend = g_qbase + CHAIN_QW * 2;
    g_cnt = nullptr;
}

static void cnt_open() {
    if (g_cnt) return;
    g_cnt = g_q;
    g_q += 2;
}

static void cnt_close() {
    if (!g_cnt) return;
    uint32_t qwc = (uint32_t)((g_q - g_cnt - 2) / 2);
    g_cnt[0] = DMATAG(qwc, 0, DMA_TAG_CNT, 0, 0, 0);
    g_cnt[1] = 0;
    g_cnt = nullptr;
}

static void close_prims() {
    if (!g_tag) return;
    int words = g_tag_count * g_tag_nreg;
    if (words & 1) *g_q++ = 0;
    g_tag[0] = GIF_SET_TAG(g_tag_count, 1, 0, 0, GIF_FLG_REGLIST, g_tag_nreg);
    g_tag[1] = g_tag_regs;
    g_tag = nullptr;
    g_tag_count = 0;
}

static void kick() {
    close_prims();
    cnt_close();
    if (g_q == g_qbase) return;
    g_gs_serial++;
    g_q[0] = DMATAG(0, 0, DMA_TAG_END, 0, 0, 0);
    g_q[1] = 0;
    g_q += 2;
    int qwc = (int)((g_q - g_qbase) / 2);
    dma_channel_wait(DMA_CHANNEL_GIF, 0);
    dma_channel_send_chain(DMA_CHANNEL_GIF, g_qbase, qwc, 0, 0);
    g_cur_chain ^= 1;
    chain_reset();
    g_kind = K_NONE;
}

static void drain() {
    kick();
    dma_channel_wait(DMA_CHANNEL_GIF, 0);
}

static void need(int qw) {
    if (g_q + (qw + 4) * 2 > g_qend) kick();
}

static void ad_begin(int n) {
    close_prims();
    g_kind = K_NONE;
    need(n + 1);
    cnt_open();
    g_q[0] = GIF_SET_TAG(n, 1, 0, 0, GIF_FLG_PACKED, 1);
    g_q[1] = GIF_REG_AD;
    g_q += 2;
}

static void ad(int reg, uint64_t value) {
    g_q[0] = value;
    g_q[1] = (uint64_t)reg;
    g_q += 2;
}

static void ref(const void* data, int qwc) {
    cnt_close();
    g_q[0] = DMATAG(qwc, 0, DMA_TAG_REF, 0, phys(data), 0);
    g_q[1] = 0;
    g_q += 2;
}

static void image_ref(const void* data, int qwc) {
    const uint8_t* p = (const uint8_t*)data;
    while (qwc > 0) {
        int n = std::min(qwc, GIF_BLOCK_SIZE);
        need(4);
        cnt_open();
        g_q[0] = GIF_SET_TAG(n, 1, 0, 0, GIF_FLG_IMAGE, 0);
        g_q[1] = 0;
        g_q += 2;
        ref(p, n);
        p += (size_t)n * 16;
        qwc -= n;
    }
}

static void texflush() {
    ad_begin(1);
    ad(GS_REG_TEXFLUSH, 0);
    g_drawn_since_flush = false;
}

static uint64_t frame_reg(int page, int fbw, uint32_t mask) { return GS_SET_FRAME(page, fbw, GS_PSM_32, mask); }

static uint64_t scissor_reg(const Box& b) {
    if (b.empty()) return GS_SET_SCISSOR(1, 0, 1, 0);
    return GS_SET_SCISSOR(b.x0, b.x1 - 1, b.y0, b.y1 - 1);
}

static uint64_t zbuf_reg() { return GS_SET_ZBUF(0, GS_PSMZ_24 & 0xF, 1); }

static uint64_t test_reg(int ate, int atst, int aref, int afail, int date, int datm) { return GS_SET_TEST(ate, atst, aref, afail, date, datm, 1, 1); }

static const uint64_t T_PLAIN = GS_SET_TEST(0, AT_ALWAYS, 0, AF_KEEP, 0, 0, 1, 1);
static const uint64_t T_RGB = GS_SET_TEST(1, AT_NEVER, 0, AF_RGB, 0, 0, 1, 1);
static const uint64_t T_WRITE = GS_SET_TEST(1, AT_GEQUAL, 1, AF_RGB, 0, 0, 1, 1);

static void sync_regs() {
    uint64_t* want = &g_want.frame;
    uint64_t* sent = &g_sent.frame;
    static const int ids[10] = {GS_REG_FRAME_1, GS_REG_ZBUF_1, GS_REG_TEST_1, GS_REG_ALPHA_1, GS_REG_SCISSOR_1, GS_REG_XYOFFSET_1,
                                GS_REG_TEX0_1,  GS_REG_TEX1_1, GS_REG_CLAMP_1, GS_REG_PRIM};
    int n = 0;
    for (int i = 0; i < 10; i++) {
        if (!g_sent_valid || want[i] != sent[i] || (i == 6 && g_force_tex0)) n++;
    }
    if (!n) return;
    ad_begin(n);
    for (int i = 0; i < 10; i++) {
        if (g_sent_valid && want[i] == sent[i] && !(i == 6 && g_force_tex0)) continue;
        ad(ids[i], want[i]);
        sent[i] = want[i];
    }
    g_sent_valid = true;
    g_force_tex0 = false;
}

static void open_prims(Kind kind) {
    static const uint64_t T_SPR = (uint64_t)GIF_REG_RGBAQ | ((uint64_t)GIF_REG_UV << 4) | ((uint64_t)GIF_REG_XYZ2 << 8) | ((uint64_t)GIF_REG_UV << 12) |
                                  ((uint64_t)GIF_REG_XYZ2 << 16);
    static const uint64_t F_SPR = (uint64_t)GIF_REG_RGBAQ | ((uint64_t)GIF_REG_XYZ2 << 4) | ((uint64_t)GIF_REG_XYZ2 << 8);
    static const uint64_t T_TRI = (uint64_t)GIF_REG_RGBAQ | ((uint64_t)GIF_REG_UV << 4) | ((uint64_t)GIF_REG_XYZ2 << 8);
    static const uint64_t F_TRI = (uint64_t)GIF_REG_RGBAQ | ((uint64_t)GIF_REG_XYZ2 << 4);
    need(4);
    cnt_open();
    g_tag = g_q;
    g_q += 2;
    g_tag_count = 0;
    switch (kind) {
        case K_TSPR:
            g_tag_nreg = 5;
            g_tag_regs = T_SPR;
            break;
        case K_FSPR:
            g_tag_nreg = 3;
            g_tag_regs = F_SPR;
            break;
        case K_TTRI:
            g_tag_nreg = 3;
            g_tag_regs = T_TRI;
            break;
        default:
            g_tag_nreg = 2;
            g_tag_regs = F_TRI;
            break;
    }
    g_kind = kind;
}

static void begin_prims(Kind kind) {
    sync_regs();
    if (g_tag && g_kind == kind) return;
    close_prims();
    open_prims(kind);
}

static void prim_space(int words) {
    if (g_q + words + 16 <= g_qend && g_tag_count < 32000) return;
    Kind kind = g_kind;
    close_prims();
    kick();
    sync_regs();
    open_prims(kind);
}

static inline uint64_t uv(int u, int v) { return GS_SET_UV(u, v); }
static inline uint64_t xyz(int x, int y) { return GS_SET_XYZ(x, y, 0); }
static inline int fx(float x) { return (int)((x + 2047.5f) * 16.0f + 0.5f); }
static inline int fuv(float u) { return std::clamp((int)(u * 16.0f + 0.5f), 0, 16383); }

static void ring_evict(Texture* t) {
    if (t->ring < 0) return;
    int n = t->pages + (t->clut ? 1 : 0);
    for (int i = t->ring; i < t->ring + n && i < PAGES; i++) {
        if (g_owner[i] == t) g_owner[i] = nullptr;
    }
    t->ring = -1;
}

static int ring_alloc(int n, Texture* t) {
    int p = -1;
    uint32_t best_age = UINT32_MAX;
    int best_taken = PAGES;
    for (int at = P_TEX; at + n <= PAGES; at++) {
        uint32_t age = 0;
        int taken = 0;
        bool blocked = false;
        for (int i = at; i < at + n; i++) {
            if (g_reserved[i]) {
                blocked = true;
                break;
            }
            Texture* o = g_owner[i];
            if (!o) continue;
            taken++;
            age = std::max(age, o->used == g_stamp ? UINT32_MAX - 1 : o->used + 1);
        }
        if (blocked) continue;
        if (p < 0 || age < best_age || (age == best_age && taken < best_taken)) {
            p = at;
            best_age = age;
            best_taken = taken;
            if (!age) break;
        }
    }
    if (p < 0) return -1;
    for (int i = p; i < p + n; i++) {
        if (g_owner[i]) ring_evict(g_owner[i]);
    }
    for (int i = p; i < p + n; i++) g_owner[i] = t;
    return p;
}

static void blit_image(int dbp, int dbw, int psm, int w, int h) {
    ad_begin(4);
    ad(GS_REG_BITBLTBUF, GS_SET_BITBLTBUF(0, 0, 0, dbp, dbw, psm));
    ad(GS_REG_TRXPOS, GS_SET_TRXPOS(0, 0, 0, 0, 0));
    ad(GS_REG_TRXREG, GS_SET_TRXREG(w, h));
    ad(GS_REG_TRXDIR, GS_SET_TRXDIR(0));
}

static void upload(Texture* t) {
    int n = t->pages + (t->clut ? 1 : 0);
    t->ring = ring_alloc(n, t);
    if (t->ring < 0) return;
    int bpp = t->psm == GS_PSM_8 ? 1 : 4;
    blit_image(t->ring * 32, t->tbw, t->psm, t->stride, t->rows);
    image_ref(t->pixels, (int)((size_t)t->stride * t->rows * bpp / 16));
    if (t->clut) {
        blit_image((t->ring + t->pages) * 32, 1, GS_PSM_32, 16, 16);
        image_ref(t->clut, 64);
    }
    texflush();
    g_force_tex0 = true;
}

static void finish_texture(Texture* t, int psm, int stride, int rows) {
    t->psm = psm;
    t->stride = stride;
    t->rows = rows;
    if (psm == GS_PSM_8) {
        t->tbw = ((stride + 127) / 128) * 2;
        t->pages = (t->tbw / 2) * ((rows + 63) / 64);
    } else {
        t->tbw = std::max(1, (stride + 63) / 64);
        t->pages = t->tbw * ((rows + 31) / 32);
    }
    t->tw = log2_ceil(t->w);
    t->th = log2_ceil(t->h);
    t->bytes = (size_t)stride * rows * (psm == GS_PSM_8 ? 1 : 4) + (t->clut ? 1024 : 0);
    SyncDCache(t->pixels, t->pixels + (size_t)stride * rows * (psm == GS_PSM_8 ? 1 : 4));
    if (t->clut) SyncDCache(t->clut, t->clut + 256);
}

static bool make_indexed(Texture* t, const uint32_t* px, int stride) {
    std::unordered_map<uint32_t, int> index;
    index.reserve(512);
    uint32_t pal[256];
    int count = 0;
    uint32_t seen = ~0u;
    for (int y = 0; y < t->h; y++) {
        const uint32_t* row = px + (size_t)y * stride;
        for (int x = 0; x < t->w; x++) {
            uint32_t c = row[x] >> 24 ? row[x] : 0;
            if (c == seen) continue;
            seen = c;
            if (index.count(c)) continue;
            if (count == 256) return false;
            index.emplace(c, count);
            pal[count++] = c;
        }
    }
    int s16 = (t->w + 15) & ~15;
    uint8_t* out = (uint8_t*)alloc((size_t)s16 * t->h);
    uint32_t* clut = (uint32_t*)alloc(1024);
    if (!out || !clut) {
        release(out);
        release(clut);
        return false;
    }
    uint32_t last = ~0u;
    int last_i = 0;
    for (int y = 0; y < t->h; y++) {
        const uint32_t* row = px + (size_t)y * stride;
        uint8_t* d = out + (size_t)y * s16;
        for (int x = 0; x < t->w; x++) {
            uint32_t c = row[x] >> 24 ? row[x] : 0;
            if (c != last) {
                last = c;
                last_i = index[c];
            }
            d[x] = (uint8_t)last_i;
        }
        std::memset(d + t->w, d[t->w - 1], (size_t)(s16 - t->w));
    }
    std::memset(clut, 0, 1024);
    for (int i = 0; i < count; i++) clut[clut_slot(i)] = pal[i];
    t->pixels = out;
    t->clut = clut;
    finish_texture(t, GS_PSM_8, s16, t->h);
    return true;
}

static uint32_t expand(Format f, const uint8_t* p, const uint32_t* pal) {
    switch (f) {
        case Format::RGBA8888: return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
        case Format::T8: return pal ? gs_from_rgba(pal[p[0]]) : 0;
        case Format::T16: break;
        case Format::RGBA4444: {
            int v = p[0] | (p[1] << 8);
            return gs_from_rgba(rgba((v & 15) * 17, ((v >> 4) & 15) * 17, ((v >> 8) & 15) * 17, ((v >> 12) & 15) * 17));
        }
        case Format::RGB565: {
            int v = p[0] | (p[1] << 8);
            return gs_from_rgba(rgba((v & 31) * 255 / 31, ((v >> 5) & 63) * 255 / 63, ((v >> 11) & 31) * 255 / 31, 255));
        }
        case Format::RGBA5551: {
            int v = p[0] | (p[1] << 8);
            return gs_from_rgba(rgba((v & 31) * 255 / 31, ((v >> 5) & 31) * 255 / 31, ((v >> 10) & 31) * 255 / 31, (v >> 15) ? 255 : 0));
        }
    }
    return 0;
}

static Texture* build(int w, int h, const uint32_t* px, int stride, uint32_t* own) {
    Texture* t = new Texture();
    t->w = w;
    t->h = h;
    if (make_indexed(t, px, stride)) {
        release(own);
        return t;
    }
    int s4 = (w + 3) & ~3;
    if (own && stride == s4) {
        t->pixels = (uint8_t*)own;
    } else {
        uint32_t* out = (uint32_t*)alloc((size_t)s4 * h * 4);
        if (!out) {
            release(own);
            delete t;
            return nullptr;
        }
        for (int y = 0; y < h; y++) {
            std::memcpy(out + (size_t)y * s4, px + (size_t)y * stride, (size_t)w * 4);
            for (int x = w; x < s4; x++) out[(size_t)y * s4 + x] = out[(size_t)y * s4 + w - 1];
        }
        release(own);
        t->pixels = (uint8_t*)out;
    }
    finish_texture(t, GS_PSM_32, s4, h);
    return t;
}

Texture* texture_create(int w, int h, int stride, int rows, Format fmt, void* pixels, uint32_t* palette) {
    if (!pixels || w <= 0 || h <= 0 || w > TEX_LIMIT || h > TEX_LIMIT || rows < h || stride < w) {
        release(pixels);
        release(palette);
        return nullptr;
    }
    if (fmt == Format::RGBA8888 && ((uintptr_t)pixels & 15) == 0) {
        release(palette);
        return build(w, h, (const uint32_t*)pixels, stride, (uint32_t*)pixels);
    }
    uint32_t* out = (uint32_t*)alloc((size_t)w * h * 4);
    if (!out) {
        release(pixels);
        release(palette);
        return nullptr;
    }
    int bpp = fmt == Format::RGBA8888 ? 4 : fmt == Format::T8 ? 1 : 2;
    const uint8_t* src = (const uint8_t*)pixels;
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) out[(size_t)y * w + x] = expand(fmt, src + ((size_t)y * stride + x) * bpp, palette);
    }
    release(pixels);
    release(palette);
    return build(w, h, out, w, out);
}

Texture* texture_rgba(int w, int h, const uint32_t* px) {
    int tw = std::max(1, w), th = std::max(1, h);
    if (tw > TEX_LIMIT || th > TEX_LIMIT) return nullptr;
    uint32_t* out = (uint32_t*)alloc((size_t)tw * th * 4);
    if (!out) return nullptr;
    for (size_t i = 0; i < (size_t)tw * th; i++) out[i] = w > 0 && h > 0 ? gs_from_rgba(px[i]) : 0;
    return build(tw, th, out, tw, out);
}

static void home_free(Texture* t) {
    if (t->home < 0) return;
    for (int i = t->home; i < t->home + t->home_pages; i++) g_reserved[i] = false;
    t->home = -1;
}

static int home_find(int n) {
    for (int at = PAGES - n; at >= P_TARGETS; at--) {
        bool ok = true;
        for (int i = at; i < at + n; i++) {
            if (g_reserved[i]) {
                ok = false;
                at = i - n + 1;
                break;
            }
        }
        if (ok) return at;
    }
    return -1;
}

static const uint32_t* readback_row(int page, int fbw, int y, int height) {
    drain();
    bool hit = page == g_readback_page && fbw == g_readback_fbw && g_readback_serial == g_gs_serial && y >= g_readback_y &&
               y < g_readback_y + g_readback_rows;
    if (!hit) {
        int rows = std::max(1, std::min(READBACK_PIXELS / (fbw * 64), height - y));
        ps2_screenshot(g_readback, (unsigned)(page * 32), 0, (unsigned)y, (unsigned)(fbw * 64), (unsigned)rows, GS_PSM_32);
        g_readback_page = page;
        g_readback_fbw = fbw;
        g_readback_y = y;
        g_readback_rows = rows;
        g_readback_serial = g_gs_serial;
    }
    return g_readback + (size_t)(y - g_readback_y) * fbw * 64;
}

static bool evict_target(Texture* t) {
    size_t row = (size_t)t->fbw * 64;
    uint32_t* ram = (uint32_t*)alloc(row * t->h * 4);
    if (!ram) return false;
    drain();
    for (int y = 0; y < t->h; y++) std::memcpy(ram + row * y, readback_row(t->home, t->fbw, y, t->h), row * 4);
    t->pixels = (uint8_t*)ram;
    finish_texture(t, GS_PSM_32, (int)row, t->h);
    home_free(t);
    return true;
}

static bool resident(Texture* t) {
    if (t->home >= 0) return true;
    int at;
    while ((at = home_find(t->home_pages)) < 0) {
        Texture* victim = nullptr;
        for (Texture* o : g_targets) {
            if (o != t && o != g_cur && o->home >= 0 && (!victim || o->used < victim->used)) victim = o;
        }
        if (!victim || !evict_target(victim)) return false;
    }
    for (int i = at; i < at + t->home_pages; i++) {
        if (g_owner[i]) ring_evict(g_owner[i]);
        g_reserved[i] = true;
    }
    t->home = at;
    ring_evict(t);
    if (t->pixels) {
        blit_image(at * 32, t->fbw, GS_PSM_32, t->fbw * 64, t->h);
        image_ref(t->pixels, t->fbw * 64 * t->h / 4);
        g_ram_garbage.push_back(t->pixels);
        t->pixels = nullptr;
        g_drawn_since_flush = true;
    }
    return true;
}

static void collect_garbage() {
    for (Texture* t : g_garbage) {
        ring_evict(t);
        release(t->pixels);
        release(t->clut);
        delete t;
    }
    g_garbage.clear();
    for (void* p : g_ram_garbage) release(p);
    g_ram_garbage.clear();
}

static void base_regs() {
    g_want.zbuf = zbuf_reg();
    g_want.xyoffset = GS_SET_XYOFFSET(OFS, OFS);
    g_want.tex1 = GS_SET_TEX1(0, 0, 0, 0, 0, 0, 0);
    g_want.clamp = GS_SET_CLAMP(1, 1, 0, 0, 0, 0);
}

static int cur_page() { return g_cur ? g_cur->home : g_screen_page[g_back]; }
static int cur_fbw() { return g_cur ? g_cur->fbw : FULL_FBW; }
static int target_w() { return g_cur ? g_cur->w : SCREEN_W; }
static int target_h() { return g_cur ? g_cur->h : SCREEN_H; }

static void fill_rect(int page, int fbw, const Box& b, uint32_t color) {
    if (b.empty()) return;
    base_regs();
    g_want.frame = frame_reg(page, fbw, 0);
    g_want.scissor = scissor_reg(b);
    g_want.test = T_PLAIN;
    g_want.prim = GS_SET_PRIM(GS_PRIM_SPRITE, 0, 0, 0, 0, 0, 1, 0, 0);
    begin_prims(K_FSPR);
    prim_space(4);
    g_q[0] = GS_SET_RGBAQ(color & 255, (color >> 8) & 255, (color >> 16) & 255, color >> 24, 0) | Q_ONE;
    g_q[1] = xyz(OFS + b.x0 * 16, OFS + b.y0 * 16);
    g_q[2] = xyz(OFS + b.x1 * 16, OFS + b.y1 * 16);
    g_q += 3;
    g_tag_count++;
    g_drawn_since_flush = true;
}

static int vsync_handler(int) {
    ps2::g_vcount = ps2::g_vcount + 1;
    if (ps2::g_vsync_waiting) {
        ps2::g_vsync_waiting = 0;
        iSignalSema(ps2::g_vsync_sema);
    }
    ExitHandler();
    return 0;
}

void init() {
    int region = graph_get_region();
    bool pal = region == GRAPH_MODE_PAL;
    ps2::g_hz = pal ? 50 : 60;
    graph_set_mode(GRAPH_MODE_INTERLACED, region, GRAPH_MODE_FIELD, GRAPH_DISABLE);
    int dx = pal ? 680 : 652;
    int top = pal ? 37 : 26;
    int lines = pal ? 512 : 448;
    int dy = (top - 1) * 2 + (lines - SCREEN_H * 2) / 2;
    *GS_REG_DISPLAY1 = GS_SET_DISPLAY(dx, dy, 2560 / SCREEN_W - 1, 1, 2559, SCREEN_H * 2 - 1);
    graph_set_bgcolor(0, 0, 0);
    graph_set_framebuffer(0, P_SCREEN0 * 2048, SCREEN_W, GS_PSM_32, 0, 0);
    graph_set_output(GRAPH_ENABLE, GRAPH_DISABLE, 1, 0, 1, 0xFF);
    dma_channel_initialize(DMA_CHANNEL_GIF, nullptr, 0);
    dma_channel_fast_waits(DMA_CHANNEL_GIF);
    std::memset(g_owner, 0, sizeof(g_owner));
    std::memset(g_reserved, 0, sizeof(g_reserved));
    ee_sema_t s{};
    s.init_count = 0;
    s.max_count = 1;
    ps2::g_vsync_sema = CreateSema(&s);
    DIntr();
    AddIntcHandler(INTC_VBLANK_S, vsync_handler, 0);
    EnableIntc(INTC_VBLANK_S);
    EIntr();
    g_cur_chain = 0;
    chain_reset();
    ad_begin(7);
    ad(GS_REG_PRMODECONT, GS_SET_PRMODECONT(1));
    ad(GS_REG_COLCLAMP, GS_SET_COLCLAMP(1));
    ad(GS_REG_DTHE, GS_SET_DTHE(0));
    ad(GS_REG_PABE, GS_SET_PABE(0));
    ad(GS_REG_FBA_1, GS_SET_FBA(0));
    ad(GS_REG_TEXA, GS_SET_TEXA(0x80, 0, 0x80));
    ad(GS_REG_TEXCLUT, GS_SET_TEXCLUT(1, 0, 0));
    g_sent_valid = false;
    base_regs();
    g_want.alpha = GS_SET_ALPHA(0, 1, 0, 1, 0);
    g_want.tex0 = 0;
    for (int p : {P_SCREEN0, P_SCREEN1}) fill_rect(p, FULL_FBW, Box{0, 0, SCREEN_W, SCREEN_H}, 0x80000000u);
    drain();
    g_back = 1;
    g_shown = 0;
    g_vbase = ps2::g_vcount;
    g_ticks = 0;
}

void shutdown() {
    drain();
    DisableIntc(INTC_VBLANK_S);
    graph_shutdown();
}

static bool drawable() {
    if (!g_target_ok) {
        g_target_ok = !g_cur || resident(g_cur);
        if (g_cur && g_target_ok) g_drawn_since_flush = true;
    }
    return g_target_ok && !g_sc.empty();
}

void set_target(Texture* t) {
    g_cur = t;
    g_target_ok = !t || resident(t);
    if (t) t->used = g_stamp;
    g_sc = {0, 0, target_w(), target_h()};
    g_drawn_since_flush = true;
}

Texture* current_target() { return g_cur; }

Texture* target_create(int w, int h) {
    w = std::max(1, w);
    h = std::max(1, h);
    if (w > TEX_LIMIT || h > TEX_LIMIT) return nullptr;
    Texture* t = new Texture();
    t->w = w;
    t->h = h;
    t->target = true;
    t->fbw = (w + 63) / 64;
    t->home_pages = t->fbw * ((h + 31) / 32);
    t->tbw = t->fbw;
    t->tw = log2_ceil(w);
    t->th = log2_ceil(h);
    t->bytes = (size_t)t->fbw * 64 * h * 4;
    if (t->home_pages > PAGES - P_TARGETS || !resident(t)) {
        delete t;
        return nullptr;
    }
    t->used = g_stamp;
    g_targets.push_back(t);
    fill_rect(t->home, t->fbw, Box{0, 0, w, h}, 0);
    return t;
}

void texture_destroy(Texture* t) {
    if (!t) return;
    if (g_cur == t) set_target(nullptr);
    if (t->target) {
        g_targets.erase(std::remove(g_targets.begin(), g_targets.end(), t), g_targets.end());
        home_free(t);
    }
    g_garbage.push_back(t);
}

size_t texture_bytes(const Texture* t) { return t ? t->bytes : 0; }
int texture_width(const Texture* t) { return t ? t->w : 0; }
int texture_height(const Texture* t) { return t ? t->h : 0; }
bool texture_lost(const Texture*) { return false; }

void begin_frame() {
    g_stamp++;
    g_drawn = true;
    set_target(nullptr);
    fill_rect(g_screen_page[g_back], FULL_FBW, Box{0, 0, SCREEN_W, SCREEN_H}, 0x80000000u);
}

void end_frame() {
    if (g_drawn) {
        *GS_REG_CSR = CSR_FINISH;
        ad_begin(1);
        ad(GS_REG_FINISH, 0);
        drain();
        while (!(*GS_REG_CSR & CSR_FINISH)) {
        }
        *GS_REG_CSR = CSR_FINISH;
    } else {
        drain();
    }
    collect_garbage();
    g_ticks++;
    uint32_t due = g_vbase + (uint32_t)((uint64_t)g_ticks * (uint32_t)ps2::g_hz / 60);
    if ((int32_t)(ps2::g_vcount - due) > ps2::g_hz / 4) {
        g_vbase = ps2::g_vcount;
        g_ticks = 0;
        due = g_vbase;
    }
    while ((int32_t)(ps2::g_vcount - due) < 0) ps2::wait_vsync();
    if (!g_drawn) return;
    *GS_REG_DISPFB1 = GS_SET_DISPFB(g_screen_page[g_back], FULL_FBW, GS_PSM_32, 0, 0);
    g_shown = g_back;
    g_back ^= 1;
    g_drawn = false;
}

const uint32_t* framebuffer() {
    g_shot.resize((size_t)SCREEN_W * SCREEN_H);
    for (int y = 0; y < SCREEN_H; y++) {
        const uint32_t* row = readback_row(g_screen_page[g_shown], FULL_FBW, y, SCREEN_H);
        for (int x = 0; x < SCREEN_W; x++) g_shot[(size_t)y * SCREEN_W + x] = row[x] | 0xFF000000u;
    }
    return g_shot.data();
}

bool read_pixels(Texture* target, int x, int y, int w, int h, uint32_t* out) {
    if (target && !target->target) return false;
    int page = g_screen_page[g_drawn ? g_back : g_shown], fbw = FULL_FBW, sw = SCREEN_W, sh = SCREEN_H;
    const uint32_t* ram = nullptr;
    if (target) {
        sw = target->w;
        sh = target->h;
        fbw = target->fbw;
        page = target->home;
        if (page < 0) {
            if (!target->pixels) return false;
            ram = (const uint32_t*)target->pixels;
        }
    }
    for (int j = 0; j < h; j++) {
        int sy = y + j;
        const uint32_t* row = nullptr;
        if (sy >= 0 && sy < sh) row = ram ? ram + (size_t)sy * fbw * 64 : readback_row(page, fbw, sy, sh);
        for (int i = 0; i < w; i++) {
            int sx = x + i;
            out[(size_t)j * w + i] = row && sx >= 0 && sx < sw ? rgba_from_gs(row[sx]) : 0;
        }
    }
    return true;
}

void clear(uint32_t color) {
    if (!drawable()) return;
    uint32_t c = (color & 0x00FFFFFFu) | ((g_cur ? gs_alpha(color >> 24) : 128u) << 24);
    fill_rect(cur_page(), cur_fbw(), g_sc, c);
}

void set_scissor(int x, int y, int w, int h) {
    int tw = target_w(), th = target_h();
    g_sc.x0 = std::clamp(x, 0, tw);
    g_sc.y0 = std::clamp(y, 0, th);
    g_sc.x1 = std::clamp(x + w, g_sc.x0, tw);
    g_sc.y1 = std::clamp(y + h, g_sc.y0, th);
}

void reset_scissor() { g_sc = {0, 0, target_w(), target_h()}; }

void set_mask(bool r, bool g, bool b, bool a) { g_mask = (r ? 0 : 0xFFu) | (g ? 0 : 0xFF00u) | (b ? 0 : 0xFF0000u) | (a ? 0 : 0xFF000000u); }

static bool bind_texture(Texture* t, bool smooth) {
    t->used = g_stamp;
    int base;
    if (t->target && t->home >= 0) {
        if (g_drawn_since_flush) texflush();
        base = t->home;
    } else {
        if (t->ring < 0) upload(t);
        if (t->ring < 0) return false;
        base = t->ring;
    }
    int cbp = 0, cld = 0;
    if (t->clut) {
        cld = 1;
        cbp = (base + t->pages) * 32;
    }
    g_want.tex0 = GS_SET_TEX0(base * 32, t->tbw, t->psm, t->tw, t->th, 1, 0, cbp, 0, 0, 0, cld);
    g_want.tex1 = GS_SET_TEX1(0, 0, smooth ? 1 : 0, smooth ? 1 : 0, 0, 0, 0);
    g_want.clamp = GS_SET_CLAMP(2, 2, 0, t->w - 1, 0, t->h - 1);
    if (cld) g_force_tex0 = true;
    return true;
}

enum FacKind : uint8_t { FK_ZERO, FK_ONE, FK_C, FK_INV };

struct Fac {
    uint8_t kind;
    uint8_t c;
};

static Fac src_fac(uint8_t f) {
    switch (f) {
        case F_ONE:
        case F_SRC_COLOR:
        case F_DST_COLOR: return {FK_ONE, 0};
        case F_SRC_ALPHA:
        case F_SRC_ALPHA_SAT: return {FK_C, 0};
        case F_INV_SRC_ALPHA: return {FK_INV, 0};
        case F_DST_ALPHA: return {FK_C, 1};
        case F_INV_DST_ALPHA: return {FK_INV, 1};
    }
    return {FK_ZERO, 0};
}

static Fac dst_fac(uint8_t f) {
    switch (f) {
        case F_ONE:
        case F_DST_COLOR: return {FK_ONE, 0};
        case F_SRC_COLOR:
        case F_SRC_ALPHA:
        case F_SRC_ALPHA_SAT: return {FK_C, 0};
        case F_INV_SRC_COLOR:
        case F_INV_SRC_ALPHA: return {FK_INV, 0};
        case F_DST_ALPHA: return {FK_C, 1};
        case F_INV_DST_ALPHA: return {FK_INV, 1};
    }
    return {FK_ZERO, 0};
}

static int color_passes(Blend b, uint64_t* out) {
    if (b.src == F_ZERO && b.dst == F_INV_SRC_COLOR) {
        out[0] = GS_SET_ALPHA(2, 0, 0, 1, 0);
        return 1;
    }
    if (b.src == F_SRC_ALPHA && b.dst == F_INV_SRC_COLOR) {
        out[0] = GS_SET_ALPHA(0, 2, 0, 1, 0);
        return 1;
    }
    Fac s = src_fac(b.src), d = dst_fac(b.dst);
    if (s.kind == FK_ZERO && d.kind == FK_ONE) {
        out[0] = GS_SET_ALPHA(1, 1, 0, 1, 0);
        return 1;
    }
    if (d.kind == FK_ZERO) {
        if (s.kind == FK_ZERO) out[0] = GS_SET_ALPHA(0, 0, 0, 2, 0);
        else if (s.kind == FK_ONE) out[0] = GS_SET_ALPHA(0, 2, 2, 2, 0x80);
        else if (s.kind == FK_C) out[0] = GS_SET_ALPHA(0, 2, s.c, 2, 0);
        else out[0] = GS_SET_ALPHA(2, 0, s.c, 0, 0);
        return 1;
    }
    if (d.kind == FK_ONE && s.kind != FK_INV) {
        out[0] = s.kind == FK_ONE ? GS_SET_ALPHA(0, 2, 2, 1, 0x80) : GS_SET_ALPHA(0, 2, s.c, 1, 0);
        return 1;
    }
    if (s.kind == FK_ZERO) {
        out[0] = d.kind == FK_C ? GS_SET_ALPHA(1, 2, d.c, 2, 0) : GS_SET_ALPHA(2, 1, d.c, 1, 0);
        return 1;
    }
    if (s.kind == FK_ONE && d.kind == FK_C) {
        out[0] = GS_SET_ALPHA(1, 2, d.c, 0, 0);
        return 1;
    }
    if (s.kind == FK_C && d.kind == FK_INV && s.c == d.c) {
        out[0] = GS_SET_ALPHA(0, 1, s.c, 1, 0);
        return 1;
    }
    if (s.kind == FK_INV && d.kind == FK_C && s.c == d.c) {
        out[0] = GS_SET_ALPHA(1, 0, s.c, 0, 0);
        return 1;
    }
    int n = 0;
    if (d.kind == FK_C) out[n++] = GS_SET_ALPHA(1, 2, d.c, 2, 0);
    else if (d.kind == FK_INV) out[n++] = GS_SET_ALPHA(2, 1, d.c, 1, 0);
    if (s.kind == FK_ONE) {
        out[n++] = GS_SET_ALPHA(0, 2, 2, 1, 0x80);
    } else if (s.kind == FK_C) {
        out[n++] = GS_SET_ALPHA(0, 2, s.c, 1, 0);
    } else {
        out[n++] = GS_SET_ALPHA(0, 2, 2, 1, 0x80);
        out[n++] = GS_SET_ALPHA(2, 0, s.c, 1, 0);
    }
    return n;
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

static uint64_t vertex_color(const Geo& g, const Pass& p, uint32_t c) {
    uint32_t a = c >> 24;
    if (p.over >= 0) {
        a = gs_alpha((uint32_t)alpha_out(g.blend, (int)a, p.over ? 255 : 0));
        if (g.tex && !a) a = 1;
    } else {
        a = gs_alpha(a);
    }
    uint32_t r = c & 255, gr = (c >> 8) & 255, b = (c >> 16) & 255;
    if (g.tex) {
        r = (r * 128 + 127) / 255;
        gr = (gr * 128 + 127) / 255;
        b = (b * 128 + 127) / 255;
    }
    return GS_SET_RGBAQ(r, gr, b, a, 0) | Q_ONE;
}

static void put_prim(const Geo& g, int i, const Pass& p) {
    bool tme = g.tex != nullptr;
    if (g.sprites) {
        const PVert& a = g.v[i];
        const PVert& b = g.v[i + 1];
        if (tme) {
            prim_space(6);
            g_q[0] = vertex_color(g, p, a.color);
            g_q[1] = uv(fuv(a.u), fuv(a.v));
            g_q[2] = xyz(fx(a.x), fx(a.y));
            g_q[3] = uv(fuv(b.u), fuv(b.v));
            g_q[4] = xyz(fx(b.x), fx(b.y));
            g_q += 5;
        } else {
            prim_space(4);
            g_q[0] = vertex_color(g, p, a.color);
            g_q[1] = xyz(fx(a.x), fx(a.y));
            g_q[2] = xyz(fx(b.x), fx(b.y));
            g_q += 3;
        }
        g_tag_count++;
        return;
    }
    for (int k = 0; k < 3; k++) {
        const PVert& a = g.v[i + k];
        if (tme) {
            prim_space(4);
            g_q[0] = vertex_color(g, p, a.color);
            g_q[1] = uv(fuv(a.u), fuv(a.v));
            g_q[2] = xyz(fx(a.x), fx(a.y));
            g_q += 3;
        } else {
            prim_space(3);
            g_q[0] = vertex_color(g, p, a.color);
            g_q[1] = xyz(fx(a.x), fx(a.y));
            g_q += 2;
        }
        g_tag_count++;
    }
}

static void emit(const Geo& g, const Pass* passes, int np) {
    bool tme = g.tex != nullptr;
    if (tme && !bind_texture(g.tex, g.smooth)) return;
    Kind kind = g.sprites ? (tme ? K_TSPR : K_FSPR) : (tme ? K_TTRI : K_FTRI);
    int per = g.sprites ? 2 : 3;
    g_want.scissor = scissor_reg(g_sc);
    g_want.xyoffset = GS_SET_XYOFFSET(OFS, OFS);
    g_want.zbuf = zbuf_reg();
    auto setp = [&](const Pass& p) {
        g_want.frame = frame_reg(cur_page(), cur_fbw(), g_mask | p.mask);
        g_want.alpha = p.alpha;
        g_want.test = p.test;
        g_want.prim = GS_SET_PRIM(g.sprites ? GS_PRIM_SPRITE : GS_PRIM_TRIANGLE, g.sprites ? 0 : 1, tme ? 1 : 0, 0, p.abe ? 1 : 0, 0, 1, 0, 0);
        begin_prims(kind);
    };
    if (np == 1) {
        setp(passes[0]);
        for (int i = 0; i + per <= g.n; i += per) put_prim(g, i, passes[0]);
    } else {
        for (int i = 0; i + per <= g.n; i += per) {
            for (int k = 0; k < np; k++) {
                setp(passes[k]);
                put_prim(g, i, passes[k]);
            }
        }
    }
    g_drawn_since_flush = true;
}

static void submit(const Geo& g) {
    if (g.n <= 0) return;
    uint64_t col[3];
    int nc = color_passes(g.blend, col);
    Pass passes[8];
    int np = 0;
    for (int i = 0; i < nc; i++) passes[np++] = {col[i], T_RGB, 0, true, -1};
    if (!g_cur || (g_mask & 0xFF000000u)) {
        emit(g, passes, np);
        return;
    }
    int a = (int)(g.v[0].color >> 24);
    bool uniform = true;
    for (int i = 1; i < g.n; i++) uniform = uniform && (int)(g.v[i].color >> 24) == a;
    int o0 = alpha_out(g.blend, a, 0), o1 = alpha_out(g.blend, a, 255);
    int t0 = alpha_out(g.blend, 0, 0), t1 = alpha_out(g.blend, 0, 255);
    bool keep_o = uniform && o0 == 0 && o1 == 255, keep_t = t0 == 0 && t1 == 255;
    if (keep_o && keep_t) {
        emit(g, passes, np);
        return;
    }
    if (uniform && o0 == o1 && o0 == a && keep_t) {
        passes[np - 1].test = T_WRITE;
        emit(g, passes, np);
        return;
    }
    if (!keep_o) {
        bool tme = g.tex != nullptr;
        auto t = [&](int date, int datm) { return tme ? test_reg(1, AT_GEQUAL, 1, AF_KEEP, date, datm) : test_reg(0, AT_ALWAYS, 0, AF_KEEP, date, datm); };
        if (uniform && o0 == o1) {
            passes[np++] = {0, t(0, 0), RGB_MASK, false, 0};
        } else {
            Pass hi = {0, t(1, 1), RGB_MASK, false, 1}, lo = {0, t(1, 0), RGB_MASK, false, 0};
            if (o1 == 255) {
                passes[np++] = hi;
                passes[np++] = lo;
            } else {
                passes[np++] = lo;
                passes[np++] = hi;
            }
        }
    }
    if (!keep_t && g.tex && t0 == 0 && t1 == 0) passes[np++] = {0, test_reg(1, AT_LESS, 1, AF_KEEP, 0, 0), RGB_MASK, false, -1};
    emit(g, passes, np);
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
    PVert v[2] = {{x0, y0, u0, v0, color}, {x1, y1, u1, v1, color}};
    submit(Geo{true, tex, smooth, blend, v, 2});
}

void draw(Texture* tex, const Vertex* v, int count, Blend blend, bool smooth) {
    if (tex && tex == g_cur) return;
    if (!drawable()) return;
    float lx = (float)g_sc.x0, ly = (float)g_sc.y0, hx = (float)g_sc.x1, hy = (float)g_sc.y1;
    g_conv.clear();
    for (int i = 0; i + 2 < count; i += 3) {
        const Vertex* t = v + i;
        float minx = std::min({t[0].x, t[1].x, t[2].x}), maxx = std::max({t[0].x, t[1].x, t[2].x});
        float miny = std::min({t[0].y, t[1].y, t[2].y}), maxy = std::max({t[0].y, t[1].y, t[2].y});
        if (maxx <= lx || maxy <= ly || minx >= hx || miny >= hy) continue;
        if (minx < -REACH || miny < -REACH || maxx > REACH || maxy > REACH) continue;
        for (int k = 0; k < 3; k++) g_conv.push_back({t[k].x, t[k].y, t[k].u, t[k].v, t[k].color});
    }
    if (g_conv.empty()) return;
    submit(Geo{false, tex, smooth, blend, g_conv.data(), (int)g_conv.size()});
}

}
