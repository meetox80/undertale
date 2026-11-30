#include "../platform.h"
#include "sys3ds.h"

#include <3ds.h>

#include <algorithm>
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

static constexpr int BAR_W = 200;
static constexpr int BAR_H = 14;
static constexpr int BAR_Y = 150;
static constexpr int BAR_LINE = 2;
static constexpr int BAR_GAP = 2;

static LightLock g_lock = 1;
static volatile u32 g_last = 0;
static volatile bool g_quit = false;
static volatile bool g_done = true;
static bool g_paused = false;
static volatile bool g_blocked = false;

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

static void rect(u8* fb, int fw, int x, int y, int w, int h, u8 v) {
    for (int px = std::max(0, x); px < std::min(W, x + w); px++) {
        u8* col = fb + (size_t)px * fw * 3;
        for (int py = std::max(0, y); py < std::min(H, y + h); py++) {
            u8* p = col + (size_t)(fw - 1 - py) * 3;
            p[0] = p[1] = p[2] = v;
        }
    }
}

static void bar(u8* fb, int fw, float fraction) {
    int x = (W - BAR_W) / 2;
    rect(fb, fw, x, BAR_Y, BAR_W, BAR_H, 255);
    rect(fb, fw, x + BAR_LINE, BAR_Y + BAR_LINE, BAR_W - 2 * BAR_LINE, BAR_H - 2 * BAR_LINE, 0);
    int inner = BAR_LINE + BAR_GAP;
    int fill = (int)std::lround((BAR_W - 2 * inner) * std::clamp(fraction, 0.0f, 1.0f));
    rect(fb, fw, x + inner, BAR_Y + inner, fill, BAR_H - 2 * inner, 255);
}

static void draw(u8* fb, int fw, u32 ms, float fraction) {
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
    if (fraction >= 0) bar(fb, fw, fraction);
}

static void present(bool shown, u32 ms, float fraction) {
    u16 fw = 0, fh = 0;
    u8* fb = gfxGetFramebuffer(GFX_BOTTOM, GFX_LEFT, &fw, &fh);
    if (!fb || fw != H || fh != W) return;
    size_t bytes = (size_t)fw * fh * 3;
    std::memset(fb, 0, bytes);
    if (shown) draw(fb, fw, ms, fraction);
    GSPGPU_FlushDataCache(fb, (u32)bytes);
    gfxScreenSwapBuffers(GFX_BOTTOM, false);
}

static void run(void*) {
    bool shown = false;
    u32 shown_at = 0;
    float eased = -1.0f;
    int clears = 0;
    while (!g_quit) {
        LightLock_Lock(&g_lock);
        if (!g_paused && !g_blocked) {
            u32 now = now_ms();
            u32 idle = now - g_last;
            if (!shown && idle >= SHOW_AFTER_MS) {
                shown = true;
                shown_at = now;
                eased = -1.0f;
                plat::log("loading screen: shown after %u ms without a frame", (unsigned)idle);
            } else if (shown && idle < RESUMED_MS && now - shown_at >= MIN_SHOWN_MS) {
                shown = false;
                clears = 2;
                plat::log("loading screen: hidden after %u ms", (unsigned)(now - shown_at));
            }
            float target = plat::progress();
            if (target < 0) eased = -1.0f;
            else if (eased < 0 || target < eased) eased = target;
            else eased += (target - eased) * 0.35f;
            if (shown) present(true, now - shown_at, eased);
            else if (clears > 0) {
                present(false, 0, -1.0f);
                clears--;
            }
        }
        LightLock_Unlock(&g_lock);
        svcSleepThread(TICK_NS);
    }
    if (shown || clears > 0) {
        LightLock_Lock(&g_lock);
        if (!g_paused) {
            present(false, 0, -1.0f);
            svcSleepThread(TICK_NS);
            present(false, 0, -1.0f);
        }
        LightLock_Unlock(&g_lock);
    }
    g_done = true;
}

void start() {
    g_last = now_ms();
    g_quit = false;
    g_done = false;
    if (!plat::spawn(run, nullptr, 16 * 1024, plat::main_priority() - 1, false, "loading screen")) g_done = true;
}

void stop() {
    g_quit = true;
    for (int i = 0; i < 50 && !g_done; i++) svcSleepThread(10000000LL);
}

void frame() {
    g_last = now_ms();
    plat::progress_clear();
}

void block(bool blocked) {
    LightLock_Lock(&g_lock);
    g_blocked = blocked;
    g_last = now_ms();
    LightLock_Unlock(&g_lock);
}

void pause(bool paused) {
    LightLock_Lock(&g_lock);
    g_paused = paused;
    g_last = now_ms();
    LightLock_Unlock(&g_lock);
}

}
