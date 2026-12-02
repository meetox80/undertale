#include "../gfx.h"
#include "../platform.h"
#include "../texel.h"
#include "diag_nds.h"

#include <nds.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <malloc.h>
#include <vector>

namespace gfx {

struct Cmd {
    Texture* tex;
    uint32_t color[4];
    int16_t x[4], y[4];
    int16_t u[4], v[4];
    uint8_t count;
    uint8_t alpha;
};

struct Texture {
    int name = 0;
    int w = 0, h = 0;
    int pw = 0, ph = 0;
    size_t bytes = 0;
    bool target = false;
    bool pending = false;
    bool cleared = false;
    uint32_t clear_color = 0;
    std::vector<Cmd> cmds;
    u16* copy = nullptr;
};

constexpr size_t SCRATCH_BYTES = 256u * 256u;
constexpr int MAX_POLYS = 2040;
constexpr int Z_START = -4000;
constexpr int CAPTURE_W = 256;
constexpr int CAPTURE_H = 192;
static u16* const CAPTURE_VRAM = (u16*)0x06860000;

static Texture* g_cur = nullptr;
static std::vector<Texture*> g_targets;
static bool g_screen_cleared = false;
static uint32_t g_clear = 0xFF000000u;
static int g_sx0 = 0, g_sy0 = 0, g_sx1 = SCREEN_W, g_sy1 = SCREEN_H;
static int g_dropped = 0;
static int g_oversize = 0;
static int g_bound = -1;

struct CmdList {
    static constexpr size_t CHUNK = 256;
    std::vector<Cmd*> chunks;
    size_t n = 0;
    Cmd& operator[](size_t i) { return chunks[i / CHUNK][i % CHUNK]; }
    size_t size() const { return n; }
    bool empty() const { return n == 0; }
    void clear() { n = 0; }
    bool grow() {
        Cmd* p = (Cmd*)std::malloc(CHUNK * sizeof(Cmd));
        if (!p) return false;
        chunks.push_back(p);
        return true;
    }
    void push(const Cmd& c) {
        if (n >= (size_t)MAX_POLYS || (n == chunks.size() * CHUNK && !grow())) {
            g_dropped++;
            return;
        }
        chunks[n / CHUNK][n % CHUNK] = c;
        n++;
    }
};

static CmdList g_screen;

void* alloc(size_t bytes) { return memalign(32, bytes ? bytes : 16); }
static void* g_scratch = nullptr;
static size_t g_scratch_bytes = 0;

void* scratch(size_t bytes) {
    if (bytes > g_scratch_bytes) {
        free(g_scratch);
        g_scratch = memalign(32, bytes);
        g_scratch_bytes = g_scratch ? bytes : 0;
    }
    return g_scratch;
}

void release(void* p) {
    if (p != g_scratch) free(p);
}

static int size_enum(int n) {
    int e = 0;
    while ((8 << e) < n && e < 7) e++;
    return e;
}

static int pow2(int n) {
    int p = 8;
    while (p < n) p <<= 1;
    return p;
}

static u16 rgb15(uint32_t c) { return (u16)(((c >> 3) & 31) | (((c >> 11) & 31) << 5) | (((c >> 19) & 31) << 10)); }

static uint32_t rgba32(u16 p) {
    uint32_t r = p & 31, g = (p >> 5) & 31, b = (p >> 10) & 31;
    return rgba((int)(r * 255 / 31), (int)(g * 255 / 31), (int)(b * 255 / 31), (p & 0x8000) ? 255 : 0);
}

static void bind(int name) {
    if (g_bound == name) return;
    glBindTexture(0, name);
    g_bound = name;
}

static bool upload_into(Texture* t, GL_TEXTURE_TYPE_ENUM type, const void* data, const u16* palette, size_t bytes) {
    if (t->name) {
        glDeleteTextures(1, &t->name);
        t->name = 0;
        g_bound = -1;
    }
    if (!glGenTextures(1, &t->name)) return false;
    glBindTexture(0, t->name);
    g_bound = t->name;
    DC_FlushRange(data, bytes);
    if (!glTexImage2D(0, 0, type, size_enum(t->pw), size_enum(t->ph), 0, TEXGEN_OFF | GL_TEXTURE_COLOR0_TRANSPARENT, data)) {
        glDeleteTextures(1, &t->name);
        t->name = 0;
        g_bound = -1;
        return false;
    }
    if (palette) {
        DC_FlushRange(palette, 256 * sizeof(u16));
        glColorTableEXT(0, 0, 256, 0, 0, palette);
    }
    t->bytes = bytes;
    return true;
}

static Texture* upload(int w, int h, int pw, int ph, GL_TEXTURE_TYPE_ENUM type, const void* data, const u16* palette, size_t bytes) {
    Texture* t = new (std::nothrow) Texture();
    if (!t) return nullptr;
    t->w = w;
    t->h = h;
    t->pw = pw;
    t->ph = ph;
    if (!upload_into(t, type, data, palette, bytes)) {
        delete t;
        return nullptr;
    }
    return t;
}

Texture* texture_create(int w, int h, int stride, int rows, Format fmt, void* pixels, uint32_t* palette) {
    if (!pixels || w <= 0 || h <= 0 || (fmt == Format::T8 && !palette)) {
        release(pixels);
        release(palette);
        return nullptr;
    }
    int pw = pow2(std::max(w, fmt == Format::T8 ? stride : w)), ph = pow2(std::max(h, fmt == Format::T8 ? rows : h));
    if (pw > 1024 || ph > 1024) {
        release(pixels);
        release(palette);
        return nullptr;
    }
    Texture* t = nullptr;
    if (fmt == Format::T8 && stride == pw && rows == ph) {
        u16 pal[256];
        for (int i = 0; i < 256; i++) pal[i] = rgb15(palette[i]);
        t = upload(w, h, pw, ph, GL_RGB256, pixels, pal, (size_t)pw * ph);
    } else {
        u16* px = (u16*)alloc((size_t)pw * ph * 2);
        if (px) {
            int bpp = bpp_of(fmt);
            uint8_t tmp[4];
            for (int y = 0; y < ph; y++) {
                for (int x = 0; x < pw; x++) {
                    uint32_t c = 0;
                    if (x < w && y < h) c = expand(fmt, stored((const uint8_t*)pixels, x, y, stride, rows, bpp, tmp), palette);
                    px[(size_t)y * pw + x] = (c >> 24) >= 128 ? (u16)(rgb15(c) | 0x8000) : 0;
                }
            }
            t = upload(w, h, pw, ph, GL_RGBA, px, nullptr, (size_t)pw * ph * 2);
            release(px);
        }
    }
    release(pixels);
    release(palette);
    return t;
}

Texture* texture_rgba(int w, int h, const uint32_t* px) {
    int tw = std::max(1, w), th = std::max(1, h);
    int pw = pow2(tw), ph = pow2(th);
    if (pw > 1024 || ph > 1024) return nullptr;
    u16* raw = (u16*)alloc((size_t)pw * ph * 2);
    if (!raw) return nullptr;
    for (int y = 0; y < ph; y++) {
        for (int x = 0; x < pw; x++) {
            uint32_t c = (w > 0 && h > 0 && x < w && y < h) ? px[(size_t)y * w + x] : 0;
            raw[(size_t)y * pw + x] = (c >> 24) >= 128 ? (u16)(rgb15(c) | 0x8000) : 0;
        }
    }
    Texture* t = upload(tw, th, pw, ph, GL_RGBA, raw, nullptr, (size_t)pw * ph * 2);
    release(raw);
    return t;
}

Texture* target_create(int w, int h) {
    w = std::max(1, w);
    h = std::max(1, h);
    if (w > CAPTURE_W || h > CAPTURE_H) {
        plat::log("gfx: render target %d x %d is larger than the %d x %d capture area, clipped", w, h, CAPTURE_W, CAPTURE_H);
        w = std::min(w, CAPTURE_W);
        h = std::min(h, CAPTURE_H);
    }
    Texture* t = new (std::nothrow) Texture();
    if (!t) return nullptr;
    t->w = w;
    t->h = h;
    t->pw = pow2(w);
    t->ph = pow2(h);
    t->target = true;
    g_targets.push_back(t);
    return t;
}

static void forget(Texture* t) {
    auto drop_refs = [&](std::vector<Cmd>& list) {
        for (Cmd& c : list) {
            if (c.tex == t) {
                c.tex = nullptr;
                c.alpha = 0;
            }
        }
    };
    for (size_t i = 0; i < g_screen.size(); i++) {
        Cmd& c = g_screen[i];
        if (c.tex == t) {
            c.tex = nullptr;
            c.alpha = 0;
        }
    }
    for (Texture* o : g_targets) drop_refs(o->cmds);
    g_targets.erase(std::remove(g_targets.begin(), g_targets.end(), t), g_targets.end());
}

void texture_destroy(Texture* t) {
    if (!t) return;
    if (g_cur == t) g_cur = nullptr;
    forget(t);
    if (t->name) {
        glDeleteTextures(1, &t->name);
        if (g_bound == t->name) g_bound = -1;
    }
    release(t->copy);
    delete t;
}

size_t texture_bytes(const Texture* t) { return t ? t->bytes : 0; }
int texture_width(const Texture* t) { return t ? t->w : 0; }
int texture_height(const Texture* t) { return t ? t->h : 0; }
bool texture_lost(const Texture*) { return false; }

static void projection(int w, int h) {
    glViewport(0, 0, 255, 191);
    glMatrixMode(GL_PROJECTION);
    (void)w;
    (void)h;
    static const m4x4 ortho = {{8192, 0, 0, 0, 0, -10923, 0, 0, 0, 0, -4096, 0, -4096, 4096, 0, 4096}};
    glLoadMatrix4x4(&ortho);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
}

void init() {
    videoSetMode(MODE_0_3D);
    vramSetBankA(VRAM_A_TEXTURE);
    vramSetBankB(VRAM_B_TEXTURE);
    vramSetBankC(VRAM_C_TEXTURE);
    vramSetBankD(VRAM_D_TEXTURE);
    vramSetBankE(VRAM_E_TEX_PALETTE);
    glInit();
    scratch(SCRATCH_BYTES);
    glEnable(GL_TEXTURE_2D | GL_BLEND);
    glDisable(GL_ANTIALIAS);
    glClearPolyID(63);
    glClearDepth(GL_MAX_DEPTH);
    projection(SCREEN_W, SCREEN_H);
    g_screen.chunks.reserve((MAX_POLYS + CmdList::CHUNK - 1) / CmdList::CHUNK);
    g_screen.grow();
    g_screen.grow();
    begin_frame();
}

void shutdown() {}

static inline void vert(int x, int y, int z) {
    GFX_VERTEX16 = (u32)((x & 0xFFFF) | ((y & 0xFFFF) << 16));
    GFX_VERTEX16 = (u32)(z & 0xFFFF);
}

static void resolve(Texture* t);

struct Emit {
    int z = Z_START;
    int polys = 0;
    int trans_id = 1;
    int cur_tex = -2;
    int prim = -1;
    u32 fmt = 0xFFFFFFFFu;
    u32 col = 0xFFFFFFFFu;
    uint32_t sent = 0;
};

PORT_HOT static void emit(Emit& e, const Cmd* list, size_t n) {
    int z = e.z;
    int polys = e.polys;
    int trans_id = e.trans_id;
    int cur_tex = e.cur_tex;
    int prim = e.prim;
    u32 fmt = e.fmt;
    u32 col = e.col;
    e.sent += (uint32_t)n;
    for (size_t i = 0; i < n; i++) {
        const Cmd& c = list[i];
        if (c.alpha == 0) continue;
        if (polys >= MAX_POLYS) {
            g_dropped++;
            continue;
        }
        int name = c.tex ? c.tex->name : 0;
        if (c.tex && !name) continue;
        if (name != cur_tex) {
            bind(name);
            cur_tex = name;
            prim = -1;
        }
        u32 id = 0;
        if (c.alpha < 31) {
            id = (u32)trans_id;
            trans_id = trans_id % 62 + 1;
        }
        u32 f = POLY_ALPHA(c.alpha) | POLY_CULL_NONE | POLY_ID(id) | POLY_MODULATION;
        if (f != fmt) {
            GFX_POLY_FORMAT = f;
            fmt = f;
            prim = -1;
        }
        int type = c.count == 4 ? GL_QUAD : GL_TRIANGLE;
        if (type != prim) {
            GFX_BEGIN = (u32)type;
            prim = type;
        }
        for (int k = 0; k < c.count; k++) {
            u32 rgb = rgb15(c.color[k]);
            if (rgb != col) {
                GFX_COLOR = rgb;
                col = rgb;
            }
            if (c.tex) GFX_TEX_COORD = (u32)(((int)c.u[k] & 0xFFFF) | (((int)c.v[k] & 0xFFFF) << 16));
            if (k == 0) vert(c.x[k], c.y[k], z);
            else GFX_VERTEX_XY = (u32)(((int)c.x[k] & 0xFFFF) | (((int)c.y[k] & 0xFFFF) << 16));
        }
        z++;
        polys++;
    }
    e.z = z;
    e.polys = polys;
    e.trans_id = trans_id;
    e.cur_tex = cur_tex;
    e.prim = prim;
    e.fmt = fmt;
    e.col = col;
}

static void submit(const std::vector<Cmd>& list) {
    Emit e;
    emit(e, list.data(), list.size());
}

static void emit_screen(Emit& e, size_t from, size_t to) {
    while (from < to) {
        size_t off = from % CmdList::CHUNK;
        size_t take = std::min(to - from, CmdList::CHUNK - off);
        emit(e, g_screen.chunks[from / CmdList::CHUNK] + off, take);
        from += take;
    }
}

struct Inline {
    size_t at;
    Texture* tex;
    const Cmd* cmds;
    size_t n;
};

static std::vector<Inline> g_inline;
static std::vector<std::vector<Cmd>> g_kept;

static void protect_inline(Texture* t) {
    for (Inline& in : g_inline) {
        if (in.tex != t || in.cmds != t->cmds.data()) continue;
        g_kept.emplace_back(t->cmds);
        in.cmds = g_kept.back().data();
    }
}

static void resolve(Texture* t) {
    if (!t || !t->target || !t->pending) return;
    protect_inline(t);
    t->pending = false;
    for (Cmd& c : t->cmds) {
        if (c.tex && c.tex != t && c.tex->target && c.tex->pending) resolve(c.tex);
    }
    std::vector<Cmd> list;
    list.reserve(t->cmds.size() + 1);
    uint32_t clear = t->cleared ? t->clear_color : 0;
    if (!t->cleared && t->name) {
        Cmd bg{};
        bg.tex = t;
        bg.count = 4;
        bg.alpha = 31;
        int16_t xs[4] = {0, 0, (int16_t)(t->w * 16), (int16_t)(t->w * 16)};
        int16_t ys[4] = {0, (int16_t)(t->h * 16), (int16_t)(t->h * 16), 0};
        for (int k = 0; k < 4; k++) {
            bg.x[k] = xs[k];
            bg.y[k] = ys[k];
            bg.u[k] = xs[k];
            bg.v[k] = ys[k];
            bg.color[k] = 0xFFFFFFFFu;
        }
        list.push_back(bg);
    }
    list.insert(list.end(), t->cmds.begin(), t->cmds.end());
    std::vector<Cmd>().swap(t->cmds);
    t->cleared = false;
#if defined(PORT_DEV)
    plat::log("gfx: resolving target %d x %d, %u commands", t->w, t->h, (unsigned)list.size());
#endif
    REG_MASTER_BRIGHT = (2u << 14) | 16u;
    glClearColor((clear & 255) >> 3, ((clear >> 8) & 255) >> 3, ((clear >> 16) & 255) >> 3, (clear >> 27) & 31);
    submit(list);
    glFlush(GL_TRANS_MANUALSORT);
    swiWaitForVBlank();
    vramSetBankD(VRAM_D_LCD);
    REG_DISPCAPCNT = DCAP_ENABLE | DCAP_MODE(DCAP_MODE_A) | DCAP_SRC_A(DCAP_SRC_A_3DONLY) | DCAP_SIZE(DCAP_SIZE_256x192) | DCAP_BANK(DCAP_BANK_VRAM_D);
    swiWaitForVBlank();
    while (REG_DISPCAPCNT & DCAP_ENABLE) swiWaitForVBlank();
    size_t bytes = (size_t)t->pw * t->ph * 2;
    if (!t->copy) {
        t->copy = (u16*)alloc(bytes);
        if (t->copy) std::memset(t->copy, 0, bytes);
    }
    if (t->copy) {
        for (int y = 0; y < t->h; y++) {
            const u16* src = CAPTURE_VRAM + (size_t)y * CAPTURE_W;
            u16* dst = t->copy + (size_t)y * t->pw;
            for (int x = 0; x < t->w; x++) dst[x] = src[x];
        }
    }
    vramSetBankD(VRAM_D_TEXTURE);
    if (!t->copy || !upload_into(t, GL_RGBA, t->copy, nullptr, bytes)) plat::log("gfx: no memory to keep a %d x %d target", t->w, t->h);
    REG_MASTER_BRIGHT = 0;
#if defined(PORT_DEV)
    plat::log("gfx: target resolved");
#endif
}

void begin_frame() {
    g_screen.clear();
    g_screen_cleared = false;
    g_cur = nullptr;
    reset_scissor();
}

static bool inline_target(const Cmd& c) {
    Texture* t = c.tex;
    if (!t || !t->target || !t->pending || !t->cleared || c.count != 4 || c.alpha != 31) return false;
    if (t->w != SCREEN_W || t->h != SCREEN_H) return false;
    for (int k = 0; k < 4; k++) {
        if ((c.color[k] & 0xFFFFFFu) != 0xFFFFFFu) return false;
        if (c.x[k] != c.u[k] || c.y[k] != c.v[k]) return false;
    }
    int16_t x0 = std::min(c.x[0], c.x[2]), x1 = std::max(c.x[0], c.x[2]), y0 = std::min(c.y[0], c.y[2]), y1 = std::max(c.y[0], c.y[2]);
    return x0 == 0 && y0 == 0 && x1 == SCREEN_W * 16 && y1 == SCREEN_H * 16;
}

void end_frame() {
    g_inline.clear();
    for (size_t i = 0; i < g_screen.size(); i++) {
        const Cmd& c = g_screen[i];
        if (c.alpha && inline_target(c)) {
            Texture* t = c.tex;
            for (const Cmd& in : t->cmds) {
                if (in.tex && in.tex->target && in.tex->pending) resolve(in.tex);
            }
            g_inline.push_back({i, t, t->cmds.data(), t->cmds.size()});
            continue;
        }
        if (c.tex && c.tex->target && c.tex->pending) resolve(c.tex);
    }
    glClearColor((g_clear & 255) >> 3, ((g_clear >> 8) & 255) >> 3, ((g_clear >> 16) & 255) >> 3, 31);
#if defined(PORT_DEV)
    uint64_t t0 = tickGetCount();
#endif
    Emit e;
    size_t from = 0;
    for (const Inline& in : g_inline) {
        emit_screen(e, from, in.at);
        if ((in.tex->clear_color >> 24) >= 128) {
            Cmd bg{};
            bg.count = 4;
            bg.alpha = 31;
            int16_t xs[4] = {0, 0, (int16_t)(SCREEN_W * 16), (int16_t)(SCREEN_W * 16)};
            int16_t ys[4] = {0, (int16_t)(SCREEN_H * 16), (int16_t)(SCREEN_H * 16), 0};
            for (int k = 0; k < 4; k++) {
                bg.x[k] = xs[k];
                bg.y[k] = ys[k];
                bg.color[k] = in.tex->clear_color | 0xFF000000u;
            }
            emit(e, &bg, 1);
        }
        emit(e, in.cmds, in.n);
        from = in.at + 1;
    }
    emit_screen(e, from, g_screen.size());
    g_inline.clear();
    g_kept.clear();
    glFlush(GL_TRANS_MANUALSORT);
#if defined(PORT_DEV)
    uint64_t t1 = tickGetCount();
#endif
    swiWaitForVBlank();
#if defined(PORT_DEV)
    diag::submit_ticks += (uint32_t)(t1 - t0);
    diag::wait_ticks += (uint32_t)(tickGetCount() - t1);
    diag::polys += e.sent;
#endif
    if (g_dropped || g_oversize) {
        plat::log("gfx: %d polygons over the frame limit", g_dropped);
        g_dropped = 0;
        g_oversize = 0;
    }
}

const uint32_t* framebuffer() { return nullptr; }

bool read_pixels(Texture* target, int x, int y, int w, int h, uint32_t* out) {
    if (!target || !target->target) return false;
    resolve(target);
    for (int j = 0; j < h; j++) {
        for (int i = 0; i < w; i++) {
            int sx = x + i, sy = y + j;
            out[(size_t)j * w + i] = (target->copy && sx >= 0 && sy >= 0 && sx < target->w && sy < target->h) ? rgba32(target->copy[(size_t)sy * target->pw + sx]) : 0;
        }
    }
    return true;
}

void set_target(Texture* t) {
    g_cur = t;
    reset_scissor();
}

Texture* current_target() { return g_cur; }

static int view_w() { return g_cur ? g_cur->w : SCREEN_W; }
static int view_h() { return g_cur ? g_cur->h : SCREEN_H; }

void set_scissor(int x, int y, int w, int h) {
    g_sx0 = std::max(0, x);
    g_sy0 = std::max(0, y);
    g_sx1 = std::min(view_w(), x + w);
    g_sy1 = std::min(view_h(), y + h);
}

void reset_scissor() {
    g_sx0 = 0;
    g_sy0 = 0;
    g_sx1 = view_w();
    g_sy1 = view_h();
}

void set_mask(bool, bool, bool, bool) {}

constexpr size_t TARGET_LIST_MAX = 1024;

static void push_cmd(const Cmd& c) {
    if (!g_cur) {
        g_screen.push(c);
        return;
    }
    if (g_cur->cmds.size() >= TARGET_LIST_MAX) resolve(g_cur);
    g_cur->pending = true;
    g_cur->cmds.push_back(c);
}

static int alpha5(uint32_t color, Blend blend) {
    int a = (int)(color >> 24);
    if (blend == ADD) a /= 2;
    if (blend == SUBTRACT) return 0;
    return a >> 3;
}

static inline int16_t fx(float v) {
    int n = (int)(v * 32.0f);
    n = (n + 1) >> 1;
    return (int16_t)std::clamp(n, -32768, 32767);
}

void clear(uint32_t color) {
    if (g_cur) {
        g_cur->cmds.clear();
        g_cur->pending = true;
        g_cur->cleared = true;
        g_cur->clear_color = color;
        return;
    }
    if (g_screen.empty()) {
        g_clear = color;
        return;
    }
    quad(nullptr, 0, 0, 0, 0, 0, 0, (float)SCREEN_W, (float)SCREEN_H, color | 0xFF000000u, NORMAL, false);
}

static inline int q8(float v) {
    uint32_t bits;
    std::memcpy(&bits, &v, 4);
    if (!(bits & 0x7F800000u)) return 0;
    bits += 8u << 23;
    std::memcpy(&v, &bits, 4);
    return (int)v;
}

static inline int16_t q4(int v) { return (int16_t)std::clamp((v + 8) >> 4, -32768, 32767); }

static inline int whole(int v) { return (v + 128) & ~255; }

PORT_HOT void quad(Texture* tex, float u0, float v0, float u1, float v1, float x0, float y0, float x1, float y1, uint32_t color, Blend blend, bool) {
    if (tex && tex == g_cur) return;
    quad_fx(tex, q8(u0), q8(v0), q8(u1), q8(v1), q8(x0), q8(y0), q8(x1), q8(y1), color, blend);
}

PORT_HOT void quad_fx(Texture* tex, int U0, int V0, int U1, int V1, int X0, int Y0, int X1, int Y1, uint32_t color, Blend blend) {
    if (tex && tex == g_cur) return;
    if (X1 < X0) {
        std::swap(X0, X1);
        std::swap(U0, U1);
    }
    if (Y1 < Y0) {
        std::swap(Y0, Y1);
        std::swap(V0, V1);
    }
    if (tex) {
        int tw = U1 - U0, th = V1 - V0;
        int aw = std::abs(tw), ah = std::abs(th);
        if (std::abs(aw - (X1 - X0)) < 192 && std::abs(ah - (Y1 - Y0)) < 192) {
            int pw = whole(aw), ph = whole(ah);
            int ex1 = X1, ey1 = Y1;
            X0 = whole(X0);
            Y0 = whole(Y0);
            X1 = X0 + pw;
            Y1 = Y0 + ph;
            if (aw >= (32 << 8)) X1 = std::clamp(whole(ex1), X1, X1 + 256);
            if (ah >= (32 << 8)) Y1 = std::clamp(whole(ey1), Y1, Y1 + 256);
            U0 = whole(U0);
            V0 = whole(V0);
            U1 = U0 + (tw < 0 ? -pw : pw);
            V1 = V0 + (th < 0 ? -ph : ph);
        }
    }
    int left = g_sx0 << 8, top = g_sy0 << 8, right = g_sx1 << 8, bottom = g_sy1 << 8;
    if (X1 <= left || Y1 <= top || X0 >= right || Y0 >= bottom || X1 <= X0 || Y1 <= Y0) return;
    if (X0 < left || X1 > right) {
        float du = (float)(U1 - U0) / (float)(X1 - X0);
        if (X0 < left) {
            U0 += (int)((float)(left - X0) * du);
            X0 = left;
        }
        if (X1 > right) {
            U1 -= (int)((float)(X1 - right) * du);
            X1 = right;
        }
    }
    if (Y0 < top || Y1 > bottom) {
        float dv = (float)(V1 - V0) / (float)(Y1 - Y0);
        if (Y0 < top) {
            V0 += (int)((float)(top - Y0) * dv);
            Y0 = top;
        }
        if (Y1 > bottom) {
            V1 -= (int)((float)(Y1 - bottom) * dv);
            Y1 = bottom;
        }
    }
    int a = alpha5(color, blend);
    if (a <= 0) return;
    if (g_cur && !tex && blend == NORMAL && (color >> 24) == 255 && X0 <= 0 && Y0 <= 0 && X1 >= (g_cur->w << 8) && Y1 >= (g_cur->h << 8)) {
        clear(color);
        return;
    }
    Cmd c;
    c.tex = tex;
    c.count = 4;
    c.alpha = (uint8_t)a;
    int16_t px0 = q4(X0), py0 = q4(Y0), px1 = q4(X1), py1 = q4(Y1);
    int16_t tu0 = q4(U0), tv0 = q4(V0), tu1 = q4(U1), tv1 = q4(V1);
    c.x[0] = px0, c.y[0] = py0, c.u[0] = tu0, c.v[0] = tv0;
    c.x[1] = px0, c.y[1] = py1, c.u[1] = tu0, c.v[1] = tv1;
    c.x[2] = px1, c.y[2] = py1, c.u[2] = tu1, c.v[2] = tv1;
    c.x[3] = px1, c.y[3] = py0, c.u[3] = tu1, c.v[3] = tv0;
    for (int k = 0; k < 4; k++) c.color[k] = color;
    push_cmd(c);
}

void draw(Texture* tex, const Vertex* v, int count, Blend blend, bool) {
    if (tex && tex == g_cur) return;
    for (int i = 0; i + 2 < count; i += 3) {
        const Vertex* t = v + i;
        float minx = std::min(t[0].x, std::min(t[1].x, t[2].x)), maxx = std::max(t[0].x, std::max(t[1].x, t[2].x));
        float miny = std::min(t[0].y, std::min(t[1].y, t[2].y)), maxy = std::max(t[0].y, std::max(t[1].y, t[2].y));
        if (maxx <= g_sx0 || maxy <= g_sy0 || minx >= g_sx1 || miny >= g_sy1) continue;
        uint32_t a = std::max(t[0].color >> 24, std::max(t[1].color >> 24, t[2].color >> 24));
        int a5 = alpha5(a << 24, blend);
        if (a5 <= 0) continue;
        Cmd c;
        c.tex = tex;
        c.count = 3;
        c.alpha = (uint8_t)a5;
        for (int k = 0; k < 3; k++) {
            c.x[k] = fx(t[k].x);
            c.y[k] = fx(t[k].y);
            c.u[k] = fx(t[k].u);
            c.v[k] = fx(t[k].v);
            c.color[k] = t[k].color;
        }
        push_cmd(c);
    }
}

}
