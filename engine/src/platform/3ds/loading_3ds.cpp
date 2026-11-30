#include "sys3ds.h"

#include <3ds.h>

#include <cmath>
#include <cstring>

namespace loading {

static constexpr int W = 320;
static constexpr int H = 240;
static constexpr u32 SHOW_AFTER_MS = 500;
static constexpr u32 MIN_SHOWN_MS = 400;
static constexpr u32 RESUMED_MS = 100;
static constexpr s64 TICK_NS = 33000000LL;

static const char* const HEART[] = {
    "..###...###..",
    ".#####.#####.",
    "#############",
    "#############",
    "#############",
    ".###########.",
    "..#########..",
    "...#######...",
    "....#####....",
    ".....###.....",
    "......#......",
};
static constexpr int HEART_W = 13;
static constexpr int HEART_H = 11;
static constexpr int HEART_SCALE = 4;

struct Glyph {
    char c;
    const char* rows[9];
};

static const Glyph FONT[] = {
    {'L', {"#....", "#....", "#....", "#....", "#....", "#....", "#####", ".....", "....."}},
    {'o', {".....", ".....", ".###.", "#...#", "#...#", "#...#", ".###.", ".....", "....."}},
    {'a', {".....", ".....", ".###.", "....#", ".####", "#...#", ".####", ".....", "....."}},
    {'d', {"....#", "....#", ".##.#", "#..##", "#...#", "#...#", ".####", ".....", "....."}},
    {'i', {"..#..", ".....", ".##..", "..#..", "..#..", "..#..", ".###.", ".....", "....."}},
    {'n', {".....", ".....", "#.##.", "##..#", "#...#", "#...#", "#...#", ".....", "....."}},
    {'g', {".....", ".....", ".####", "#...#", "#...#", "#...#", ".####", "....#", ".###."}},
    {'.', {".....", ".....", ".....", ".....", ".....", ".....", "..#..", ".....", "....."}},
};
static constexpr int GLYPH_W = 5;
static constexpr int GLYPH_ADVANCE = 6;
static constexpr int TEXT_SCALE = 3;

static LightLock g_lock = 1;
static volatile u32 g_last = 0;
static volatile bool g_quit = false;
static volatile bool g_done = true;
static bool g_paused = false;

static u32 now_ms() { return (u32)(svcGetSystemTick() / (SYSCLOCK_ARM11 / 1000)); }

static void block(u8* fb, int fw, int x, int y, int s, u8 r, u8 g, u8 b) {
    for (int dx = 0; dx < s; dx++) {
        int px = x + dx;
        if (px < 0 || px >= W) continue;
        for (int dy = 0; dy < s; dy++) {
            int py = y + dy;
            if (py < 0 || py >= H) continue;
            u8* p = fb + ((size_t)px * fw + (size_t)(fw - 1 - py)) * 3;
            p[0] = b;
            p[1] = g;
            p[2] = r;
        }
    }
}

static const Glyph* glyph(char c) {
    for (const Glyph& g : FONT) {
        if (g.c == c) return &g;
    }
    return nullptr;
}

static void text(u8* fb, int fw, int x, int y, const char* s) {
    for (; *s; s++, x += GLYPH_ADVANCE * TEXT_SCALE) {
        const Glyph* g = glyph(*s);
        if (!g) continue;
        for (int row = 0; row < 9; row++) {
            for (int col = 0; col < GLYPH_W; col++) {
                if (g->rows[row][col] == '#') block(fb, fw, x + col * TEXT_SCALE, y + row * TEXT_SCALE, TEXT_SCALE, 255, 255, 255);
            }
        }
    }
}

static void draw(u8* fb, int fw, u32 ms) {
    double t = ms / 1000.0;
    double beat = std::fmod(t, 1.1);
    int pulse = beat < 0.12 ? 1 : (beat > 0.2 && beat < 0.3 ? 1 : 0);
    int s = HEART_SCALE + pulse;
    int hx = (W - HEART_W * s) / 2;
    int hy = 92 - HEART_H * s / 2;
    for (int row = 0; row < HEART_H; row++) {
        for (int col = 0; col < HEART_W; col++) {
            if (HEART[row][col] == '#') block(fb, fw, hx + col * s, hy + row * s, s, 255, 0, 0);
        }
    }
    static const char* const FRAMES[] = {"Loading", "Loading.", "Loading..", "Loading..."};
    int full = (int)std::strlen(FRAMES[3]) * GLYPH_ADVANCE * TEXT_SCALE - TEXT_SCALE;
    text(fb, fw, (W - full) / 2, 150, FRAMES[(ms / 400) % 4]);
}

static void present(bool shown, u32 ms) {
    u16 fw = 0, fh = 0;
    u8* fb = gfxGetFramebuffer(GFX_BOTTOM, GFX_LEFT, &fw, &fh);
    if (!fb || fw != H || fh != W) return;
    size_t bytes = (size_t)fw * fh * 3;
    std::memset(fb, 0, bytes);
    if (shown) draw(fb, fw, ms);
    GSPGPU_FlushDataCache(fb, (u32)bytes);
    gfxScreenSwapBuffers(GFX_BOTTOM, false);
}

static void run(void*) {
    bool shown = false;
    u32 shown_at = 0;
    int clears = 0;
    while (!g_quit) {
        LightLock_Lock(&g_lock);
        if (!g_paused) {
            u32 now = now_ms();
            u32 idle = now - g_last;
            if (!shown && idle >= SHOW_AFTER_MS) {
                shown = true;
                shown_at = now;
            } else if (shown && idle < RESUMED_MS && now - shown_at >= MIN_SHOWN_MS) {
                shown = false;
                clears = 2;
            }
            if (shown) present(true, now - shown_at);
            else if (clears > 0) {
                present(false, 0);
                clears--;
            }
        }
        LightLock_Unlock(&g_lock);
        svcSleepThread(TICK_NS);
    }
    if (shown || clears > 0) {
        LightLock_Lock(&g_lock);
        if (!g_paused) {
            present(false, 0);
            svcSleepThread(TICK_NS);
            present(false, 0);
        }
        LightLock_Unlock(&g_lock);
    }
    g_done = true;
}

void start() {
    g_last = now_ms();
    g_quit = false;
    g_done = false;
    if (!plat::spawn(run, nullptr, 16 * 1024, plat::main_priority() - 1, false)) g_done = true;
}

void stop() {
    g_quit = true;
    for (int i = 0; i < 50 && !g_done; i++) svcSleepThread(10000000LL);
}

void frame() { g_last = now_ms(); }

void pause(bool paused) {
    LightLock_Lock(&g_lock);
    g_paused = paused;
    g_last = now_ms();
    LightLock_Unlock(&g_lock);
}

}
