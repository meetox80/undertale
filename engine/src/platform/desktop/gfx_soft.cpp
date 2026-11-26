#include "../gfx.h"
#include "../texel.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace gfx {

struct Texture {
    int w = 0;
    int h = 0;
    size_t bytes = 0;
    bool target = false;
    std::vector<uint32_t> px;
};

static Texture g_screen;
static Texture* g_cur = &g_screen;
static int g_sx0 = 0, g_sy0 = 0, g_sx1 = SCREEN_W, g_sy1 = SCREEN_H;
static uint32_t g_keep = 0;

void* alloc(size_t bytes) {
    void* p = nullptr;
    if (posix_memalign(&p, 64, bytes ? bytes : 16) != 0) return nullptr;
    return p;
}

void release(void* p) { free(p); }

Texture* texture_create(int w, int h, int stride, int rows, Format fmt, void* pixels, uint32_t* palette) {
    Texture* t = new Texture();
    t->w = w;
    t->h = h;
    int bpp = bpp_of(fmt);
    t->bytes = (size_t)stride * bpp * rows + (palette ? 1024 : 0);
    t->px.resize((size_t)w * h);
    const uint8_t* src = (const uint8_t*)pixels;
    uint8_t tmp[4];
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) t->px[(size_t)y * w + x] = expand(fmt, stored(src, x, y, stride, rows, bpp, tmp), palette);
    }
    release(pixels);
    release(palette);
    return t;
}

Texture* texture_rgba(int w, int h, const uint32_t* px) {
    Texture* t = new Texture();
    t->w = std::max(1, w);
    t->h = std::max(1, h);
    t->bytes = (size_t)t->w * t->h * 4;
    t->px.assign(px, px + (size_t)w * h);
    return t;
}

Texture* target_create(int w, int h) {
    Texture* t = new Texture();
    t->w = std::max(1, w);
    t->h = std::max(1, h);
    t->target = true;
    t->bytes = (size_t)t->w * t->h * 4;
    t->px.assign((size_t)t->w * t->h, 0);
    return t;
}

void texture_destroy(Texture* t) {
    if (!t || t == &g_screen) return;
    if (g_cur == t) set_target(nullptr);
    delete t;
}

size_t texture_bytes(const Texture* t) { return t ? t->bytes : 0; }
int texture_width(const Texture* t) { return t ? t->w : 0; }
int texture_height(const Texture* t) { return t ? t->h : 0; }
bool texture_lost(const Texture*) { return false; }

void init() {
    g_screen.w = SCREEN_W;
    g_screen.h = SCREEN_H;
    g_screen.target = true;
    g_screen.px.assign((size_t)SCREEN_W * SCREEN_H, 0xFF000000u);
    g_cur = &g_screen;
    reset_scissor();
}

void shutdown() { g_screen.px.clear(); }

void begin_frame() {
    set_target(nullptr);
    std::fill(g_screen.px.begin(), g_screen.px.end(), 0xFF000000u);
}

void end_frame() {}

const uint32_t* framebuffer() { return g_screen.px.data(); }

bool read_pixels(Texture* target, int x, int y, int w, int h, uint32_t* out) {
    Texture* t = target ? target : &g_screen;
    for (int j = 0; j < h; j++) {
        for (int i = 0; i < w; i++) {
            int sx = x + i, sy = y + j;
            out[(size_t)j * w + i] = (sx >= 0 && sy >= 0 && sx < t->w && sy < t->h) ? t->px[(size_t)sy * t->w + sx] : 0;
        }
    }
    return true;
}

void set_target(Texture* t) {
    g_cur = t ? t : &g_screen;
    reset_scissor();
}

Texture* current_target() { return g_cur == &g_screen ? nullptr : g_cur; }

void clear(uint32_t color) {
    for (int y = g_sy0; y < g_sy1; y++) std::fill(&g_cur->px[(size_t)y * g_cur->w + g_sx0], &g_cur->px[(size_t)y * g_cur->w + g_sx1], color);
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

void set_mask(bool r, bool g, bool b, bool a) { g_keep = (r ? 0 : 0xFFu) | (g ? 0 : 0xFF00u) | (b ? 0 : 0xFF0000u) | (a ? 0 : 0xFF000000u); }

static inline int factor(uint8_t f, int sc, int sa, int dc, int da, bool alpha) {
    switch (f) {
        case F_ZERO: return 0;
        case F_ONE: return 255;
        case F_SRC_COLOR: return sc;
        case F_INV_SRC_COLOR: return 255 - sc;
        case F_SRC_ALPHA: return sa;
        case F_INV_SRC_ALPHA: return 255 - sa;
        case F_DST_ALPHA: return da;
        case F_INV_DST_ALPHA: return 255 - da;
        case F_DST_COLOR: return dc;
        case F_INV_DST_COLOR: return 255 - dc;
        case F_SRC_ALPHA_SAT: return alpha ? 255 : std::min(sa, 255 - da);
    }
    return 0;
}

static inline void put(int x, int y, uint32_t s, Blend b) {
    uint32_t& d = g_cur->px[(size_t)y * g_cur->w + x];
    int sa = s >> 24;
    uint32_t out;
    if (b == NORMAL) {
        if (sa == 0) return;
        if (sa == 255) {
            out = s;
        } else {
            int da = d >> 24;
            out = 0;
            for (int sh = 0; sh < 24; sh += 8) {
                int sc = (s >> sh) & 255, dc = (d >> sh) & 255;
                out |= (uint32_t)((sc * sa + dc * (255 - sa) + 127) / 255) << sh;
            }
            out |= (uint32_t)std::min(255, (sa * sa + da * (255 - sa) + 127) / 255) << 24;
        }
    } else {
        int da = d >> 24;
        out = 0;
        for (int sh = 0; sh < 32; sh += 8) {
            bool alpha = sh == 24;
            int sc = (s >> sh) & 255, dc = (d >> sh) & 255;
            int fs = factor(b.src, sc, sa, dc, da, alpha), fd = factor(b.dst, sc, sa, dc, da, alpha);
            int r = (sc * fs + dc * fd + 127) / 255;
            out |= (uint32_t)std::clamp(r, 0, 255) << sh;
        }
    }
    if (g_keep) out = (out & ~g_keep) | (d & g_keep);
    d = out;
}

static inline uint32_t texel(const Texture* t, int x, int y) {
    x = std::clamp(x, 0, t->w - 1);
    y = std::clamp(y, 0, t->h - 1);
    return t->px[(size_t)y * t->w + x];
}

static inline uint32_t sample(const Texture* t, float u, float v, bool smooth) {
    if (!smooth) return texel(t, (int)std::floor(u), (int)std::floor(v));
    float fu = u - 0.5f, fv = v - 0.5f;
    int x0 = (int)std::floor(fu), y0 = (int)std::floor(fv);
    int wx = (int)((fu - x0) * 256.0f), wy = (int)((fv - y0) * 256.0f);
    uint32_t c00 = texel(t, x0, y0), c10 = texel(t, x0 + 1, y0), c01 = texel(t, x0, y0 + 1), c11 = texel(t, x0 + 1, y0 + 1);
    uint32_t out = 0;
    for (int s = 0; s < 32; s += 8) {
        int top = (int)((c00 >> s) & 255) * (256 - wx) + (int)((c10 >> s) & 255) * wx;
        int bot = (int)((c01 >> s) & 255) * (256 - wx) + (int)((c11 >> s) & 255) * wx;
        out |= (uint32_t)std::clamp((top * (256 - wy) + bot * wy) >> 16, 0, 255) << s;
    }
    return out;
}

static inline uint32_t modulate(uint32_t c, uint32_t m) {
    if (m == 0xFFFFFFFFu) return c;
    uint32_t out = 0;
    for (int s = 0; s < 32; s += 8) out |= (uint32_t)(((int)((c >> s) & 255) * (int)((m >> s) & 255) + 127) / 255) << s;
    return out;
}

void quad(Texture* tex, float u0, float v0, float u1, float v1, float x0, float y0, float x1, float y1, uint32_t color, Blend blend, bool smooth) {
    if (x1 < x0) {
        std::swap(x0, x1);
        std::swap(u0, u1);
    }
    if (y1 < y0) {
        std::swap(y0, y1);
        std::swap(v0, v1);
    }
    int ix0 = std::max(g_sx0, (int)std::ceil(x0 - 0.5f));
    int iy0 = std::max(g_sy0, (int)std::ceil(y0 - 0.5f));
    int ix1 = std::min(g_sx1, (int)std::ceil(x1 - 0.5f));
    int iy1 = std::min(g_sy1, (int)std::ceil(y1 - 0.5f));
    if (ix0 >= ix1 || iy0 >= iy1) return;
    if (!tex) {
        for (int y = iy0; y < iy1; y++) {
            for (int x = ix0; x < ix1; x++) put(x, y, color, blend);
        }
        return;
    }
    if (tex == g_cur) return;
    float du = (u1 - u0) / (x1 - x0), dv = (v1 - v0) / (y1 - y0);
    for (int y = iy0; y < iy1; y++) {
        float v = v0 + (y + 0.5f - y0) * dv;
        for (int x = ix0; x < ix1; x++) {
            float u = u0 + (x + 0.5f - x0) * du;
            put(x, y, modulate(sample(tex, u, v, smooth), color), blend);
        }
    }
}

static inline float edge(float ax, float ay, float bx, float by, float px, float py) { return (bx - ax) * (py - ay) - (by - ay) * (px - ax); }

static inline bool top_left(float ax, float ay, float bx, float by) { return (ay == by && bx < ax) || by < ay; }

static void triangle(Texture* tex, const Vertex& a0, const Vertex& b0, const Vertex& c0, Blend blend, bool smooth) {
    const Vertex* a = &a0;
    const Vertex* b = &b0;
    const Vertex* c = &c0;
    float area = edge(a->x, a->y, b->x, b->y, c->x, c->y);
    if (std::fabs(area) < 1e-9f) return;
    if (area < 0) {
        std::swap(b, c);
        area = -area;
    }
    float minx = std::min(a->x, std::min(b->x, c->x)), maxx = std::max(a->x, std::max(b->x, c->x));
    float miny = std::min(a->y, std::min(b->y, c->y)), maxy = std::max(a->y, std::max(b->y, c->y));
    int ix0 = std::max(g_sx0, (int)std::floor(minx)), ix1 = std::min(g_sx1, (int)std::ceil(maxx) + 1);
    int iy0 = std::max(g_sy0, (int)std::floor(miny)), iy1 = std::min(g_sy1, (int)std::ceil(maxy) + 1);
    bool tl0 = top_left(b->x, b->y, c->x, c->y), tl1 = top_left(c->x, c->y, a->x, a->y), tl2 = top_left(a->x, a->y, b->x, b->y);
    bool flat = a->color == b->color && b->color == c->color;
    float ca[4], cb[4], cc[4];
    for (int k = 0; k < 4; k++) {
        ca[k] = (float)((a->color >> (k * 8)) & 255);
        cb[k] = (float)((b->color >> (k * 8)) & 255);
        cc[k] = (float)((c->color >> (k * 8)) & 255);
    }
    for (int y = iy0; y < iy1; y++) {
        float py = y + 0.5f;
        for (int x = ix0; x < ix1; x++) {
            float px = x + 0.5f;
            float w0 = edge(b->x, b->y, c->x, c->y, px, py);
            float w1 = edge(c->x, c->y, a->x, a->y, px, py);
            float w2 = edge(a->x, a->y, b->x, b->y, px, py);
            if (w0 < 0 || w1 < 0 || w2 < 0) continue;
            if ((w0 == 0 && !tl0) || (w1 == 0 && !tl1) || (w2 == 0 && !tl2)) continue;
            float l0 = w0 / area, l1 = w1 / area, l2 = w2 / area;
            uint32_t col = a->color;
            if (!flat) {
                col = 0;
                for (int k = 0; k < 4; k++) col |= (uint32_t)std::clamp((int)std::lround(ca[k] * l0 + cb[k] * l1 + cc[k] * l2), 0, 255) << (k * 8);
            }
            if (tex) {
                float u = a->u * l0 + b->u * l1 + c->u * l2;
                float v = a->v * l0 + b->v * l1 + c->v * l2;
                put(x, y, modulate(sample(tex, u, v, smooth), col), blend);
            } else {
                put(x, y, col, blend);
            }
        }
    }
}

void draw(Texture* tex, const Vertex* v, int count, Blend blend, bool smooth) {
    if (tex && tex == g_cur) return;
    for (int i = 0; i + 2 < count; i += 3) triangle(tex, v[i], v[i + 1], v[i + 2], blend, smooth);
}

}
