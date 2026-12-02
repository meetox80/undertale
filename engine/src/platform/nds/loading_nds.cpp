#include "loading_nds.h"

#include "../platform.h"

#include <nds.h>
#include <calico.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace loading {

static constexpr int W = 256;
static constexpr int H = 192;
static constexpr u32 SHOW_AFTER_MS = 500;
static constexpr u32 MIN_SHOWN_MS = 400;
static constexpr u32 RESUMED_MS = 100;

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
static constexpr int HEART_SCALE = 3;
static constexpr int HEART_CY = 72;

static constexpr int BAR_W = 160;
static constexpr int BAR_H = 12;
static constexpr int BAR_Y = 120;
static constexpr int BAR_LINE = 2;
static constexpr int BAR_GAP = 2;

static constexpr int MAP_BASE = 15;
static constexpr int PULSE_MAP_BASE = 14;
static constexpr int PULSE_TILE = 768;
static constexpr int BLANK_TILE = 830;
static constexpr u8 BLACK = 0, WHITE = 1, RED = 2;

static TickTask g_task;
static volatile u32 g_last = 0;
static volatile bool g_running = false;
static bool g_shown = false;
static u32 g_shown_at = 0;
static bool g_owner = false;
static int g_drawn_fill = -1;
static u32 g_note_until = 0;
static float g_eased = -1.0f;

static u32 now_ms() { return (u32)(tickGetCount() / (TICK_FREQ / 1000)); }

static u16* tiles() { return (u16*)BG_TILE_RAM_SUB(0); }

static u8 heart_at(int x, int y, int s) {
    int hx = (W - HEART_W * s) / 2, hy = HEART_CY - HEART_H * s / 2;
    int col = x - hx, row = y - hy;
    if (col < 0 || row < 0 || col >= HEART_W * s || row >= HEART_H * s) return BLACK;
    return HEART[row / s][col / s] == '#' ? RED : BLACK;
}

static u8 bar_at(int x, int y, int fill) {
    int bx = (W - BAR_W) / 2;
    int cx = x - bx, cy = y - BAR_Y;
    if (cx < 0 || cy < 0 || cx >= BAR_W || cy >= BAR_H) return BLACK;
    if (cx < BAR_LINE || cy < BAR_LINE || cx >= BAR_W - BAR_LINE || cy >= BAR_H - BAR_LINE) return WHITE;
    int inner = BAR_LINE + BAR_GAP;
    if (cx < inner || cy < inner || cy >= BAR_H - inner) return BLACK;
    return cx - inner < fill ? WHITE : BLACK;
}

template <typename F>
static void paint(int x0, int y0, int x1, int y1, F color) {
    u16* t = tiles();
    for (int ty = y0 / 8; ty <= (y1 - 1) / 8; ty++) {
        for (int tx = x0 / 8; tx <= (x1 - 1) / 8; tx++) {
            u16* tile = t + (ty * 32 + tx) * 16;
            for (int py = 0; py < 8; py++) {
                for (int px = 0; px < 8; px += 4) {
                    int x = tx * 8 + px, y = ty * 8 + py;
                    tile[py * 2 + px / 4] = (u16)(color(x, y) | (color(x + 1, y) << 4) | (color(x + 2, y) << 8) | (color(x + 3, y) << 12));
                }
            }
        }
    }
}

static constexpr u16 BG0_CNT = BG_32x32 | BG_COLOR_16 | BG_PRIORITY(1) | BG_MAP_BASE(MAP_BASE) | BG_TILE_BASE(0);
static constexpr u16 BG1_CNT = BG_32x32 | BG_COLOR_16 | BG_PRIORITY(0) | BG_MAP_BASE(PULSE_MAP_BASE) | BG_TILE_BASE(0);

static void heart_box(int s, int& x0, int& y0, int& x1, int& y1) {
    int hx = (W - HEART_W * s) / 2, hy = HEART_CY - HEART_H * s / 2;
    x0 = hx & ~7;
    y0 = hy & ~7;
    x1 = std::min(W, (hx + HEART_W * s + 7) & ~7);
    y1 = std::min(H, (hy + HEART_H * s + 7) & ~7);
}

static void pulse_tiles() {
    int x0, y0, x1, y1;
    heart_box(HEART_SCALE + 1, x0, y0, x1, y1);
    u16* t = tiles();
    u16* map = (u16*)BG_MAP_RAM_SUB(PULSE_MAP_BASE);
    for (int i = 0; i < 32 * 32; i++) map[i] = BLANK_TILE;
    for (int i = 0; i < 16; i++) t[BLANK_TILE * 16 + i] = 0;
    int next = PULSE_TILE;
    for (int ty = y0 / 8; ty < y1 / 8; ty++) {
        for (int tx = x0 / 8; tx < x1 / 8; tx++, next++) {
            u16* tile = t + next * 16;
            for (int py = 0; py < 8; py++) {
                for (int px = 0; px < 8; px += 4) {
                    int x = tx * 8 + px, y = ty * 8 + py;
                    auto c = [&](int dx) { return heart_at(x + dx, y, HEART_SCALE + 1); };
                    tile[py * 2 + px / 4] = (u16)(c(0) | (c(1) << 4) | (c(2) << 8) | (c(3) << 12));
                }
            }
            map[ty * 32 + tx] = (u16)next;
        }
    }
}

static void show() {
    videoSetModeSub(MODE_0_2D);
    vramSetBankH(VRAM_H_SUB_BG);
    BG_PALETTE_SUB[BLACK] = RGB15(0, 0, 0);
    BG_PALETTE_SUB[WHITE] = RGB15(31, 31, 31);
    BG_PALETTE_SUB[RED] = RGB15(31, 0, 0);
    u32* t = (u32*)tiles();
    for (int i = 0; i < 32 * 24 * 32 / 4; i++) t[i] = 0;
    u16* map = (u16*)BG_MAP_RAM_SUB(MAP_BASE);
    for (int i = 0; i < 32 * 32; i++) map[i] = (u16)(i < 32 * 24 ? i : BLANK_TILE);
    pulse_tiles();
    int x0, y0, x1, y1;
    heart_box(HEART_SCALE, x0, y0, x1, y1);
    paint(x0, y0, x1, y1, [](int x, int y) { return heart_at(x, y, HEART_SCALE); });
    REG_BG0CNT_SUB = BG0_CNT;
    REG_BG1CNT_SUB = BG1_CNT;
    REG_BG0HOFS_SUB = 0;
    REG_BG0VOFS_SUB = 0;
    REG_BG1HOFS_SUB = 0;
    REG_BG1VOFS_SUB = 0;
    videoSetModeSub(MODE_0_2D | DISPLAY_BG0_ACTIVE);
    g_owner = true;
    g_drawn_fill = -1;
    g_eased = -1.0f;
}

static bool still_ours() { return g_owner && REG_BG0CNT_SUB == BG0_CNT && REG_BG1CNT_SUB == BG1_CNT && VRAM_H_CR == (VRAM_ENABLE | VRAM_H_SUB_BG); }

static void release() {
    if (VRAM_H_CR == (VRAM_ENABLE | VRAM_H_SUB_BG)) VRAM_H_CR = 0;
    g_owner = false;
}

static void hide() {
    if (still_ours()) videoSetModeSub(MODE_0_2D);
    release();
}

static void draw(u32 ms) {
    double t = ms / 1000.0;
    double beat = std::fmod(t, 1.1);
    bool pulse = beat < 0.12 || (beat > 0.2 && beat < 0.3);
    videoSetModeSub(MODE_0_2D | DISPLAY_BG0_ACTIVE | (pulse ? DISPLAY_BG1_ACTIVE : 0));
    float target = plat::progress();
    if (target < 0) {
        g_eased = -1.0f;
    } else if (g_eased < 0 || target < g_eased) {
        g_eased = target;
    } else {
        g_eased += (target - g_eased) * 0.35f;
    }
    int inner = BAR_LINE + BAR_GAP;
    int fill = g_eased < 0 ? -1 : (int)std::lround((BAR_W - 2 * inner) * std::clamp(g_eased, 0.0f, 1.0f));
    if (fill != g_drawn_fill) {
        int bx = (W - BAR_W) / 2;
        if (fill < 0) paint(bx & ~7, BAR_Y & ~7, bx + BAR_W + 8, BAR_Y + BAR_H + 8, [](int, int) { return BLACK; });
        else paint(bx & ~7, BAR_Y & ~7, bx + BAR_W + 8, BAR_Y + BAR_H + 8, [fill](int x, int y) { return bar_at(x, y, fill); });
        g_drawn_fill = fill;
    }
}

static void tick(TickTask*) {
    if (!g_running) return;
    u32 now = now_ms();
    u32 idle = now - g_last;
    if (!g_shown && idle >= SHOW_AFTER_MS) {
        g_shown = true;
        g_shown_at = now;
        show();
    } else if (g_shown && idle < RESUMED_MS && now - g_shown_at >= MIN_SHOWN_MS) {
        g_shown = false;
        hide();
        return;
    }
    if (g_shown && !still_ours()) {
        release();
        g_running = false;
        return;
    }
    if (g_shown) draw(now - g_shown_at);
}

bool busy() { return g_shown; }

void start() {
#if !defined(PORT_CONSOLE)
    g_last = now_ms();
    g_running = true;
    tickTaskStart(&g_task, tick, ticksFromHz(30), ticksFromHz(30));
#endif
}

static void text_screen() {
    static PrintConsole console;
    videoSetModeSub(MODE_0_2D);
    vramSetBankH(VRAM_H_SUB_BG);
    consoleInit(&console, 0, BgType_Text4bpp, BgSize_T_256x256, 15, 0, false, true);
    consoleSelect(&console);
    consoleClear();
}

void note(const char* text) {
    if (g_shown) return;
    text_screen();
    std::printf("\x1b[11;%dH%s", (int)(32 - std::strlen(text)) / 2, text);
    g_note_until = now_ms() + 1500;
}

void frame() {
    g_last = now_ms();
    if (g_note_until && g_last >= g_note_until) {
        g_note_until = 0;
        if (!g_shown) {
            videoSetModeSub(MODE_0_2D);
            VRAM_H_CR = 0;
        }
    }
    plat::progress_clear();
}

void fatal(const char* what) {
    g_running = false;
    g_owner = false;
    tickTaskStop(&g_task);
    text_screen();
    bool memory = what && std::strstr(what, "bad_alloc");
    std::printf("\x1b[9;0H");
    if (memory) {
        std::printf("   There isn't enough memory\n");
        std::printf("     to load this game on\n");
        std::printf("         this system.\n");
    } else {
        std::printf("    The game stopped because\n");
        std::printf("       of an error:\n\n");
        std::printf("  %.28s\n", what ? what : "unknown");
    }
    std::printf("\n   Details are in log.txt in\n");
    std::printf("     the undertale folder.\n");
}

}
