#include "../platform.h"

#include <nds.h>

#include <algorithm>
#include <cstring>
#include <string>

#include "loading_nds.h"

namespace {

constexpr int COLS = 15;
constexpr int ROWS = 8;
constexpr int ROW_TILES = 3;
constexpr int MARGIN_TILES = 1;
constexpr int BLOCK_SHIFT = -4;
constexpr int FIRST_CHAR = 32;
constexpr int CHAR_COUNT = 95;
constexpr int GLYPH_TILE = 256;
constexpr int BLANK_TILE = GLYPH_TILE + CHAR_COUNT * 4;
constexpr int MAP_BASE = 15;
constexpr u16 CNT = BG_32x32 | BG_COLOR_16 | BG_PRIORITY(2) | BG_MAP_BASE(MAP_BASE) | BG_TILE_BASE(0);
constexpr u16 BANK = VRAM_ENABLE | VRAM_H_SUB_BG;

std::string g_rows[ROWS];
bool g_ready = false;
bool g_visible = false;

u16* map() { return (u16*)BG_MAP_RAM_SUB(MAP_BASE); }

bool owned() { return g_ready && REG_BG0CNT_SUB == CNT && VRAM_H_CR == BANK; }

u32 widen(u32 four) {
    u32 out = 0;
    for (int i = 0; i < 4; i++) {
        u32 v = (four >> (4 * i)) & 15;
        out |= (v ? 1u : 0u) << (8 * i);
        out |= (v ? 1u : 0u) << (8 * i + 4);
    }
    return out;
}

void build_font() {
    u32* src = (u32*)BG_TILE_RAM_SUB(0);
    u32* dst = (u32*)BG_TILE_RAM_SUB(0);
    for (int c = 0; c < CHAR_COUNT; c++) {
        const u32* glyph = src + (FIRST_CHAR + c) * 8;
        u32* quad = dst + (GLYPH_TILE + c * 4) * 8;
        for (int r = 0; r < 8; r++) {
            u32 left = widen(glyph[r] & 0xFFFF);
            u32 right = widen(glyph[r] >> 16);
            for (int d = 0; d < 2; d++) {
                int y = r * 2 + d;
                int half = y >> 3;
                int ty = y & 7;
                quad[(half * 2) * 8 + ty] = left;
                quad[(half * 2 + 1) * 8 + ty] = right;
            }
        }
    }
    std::memset(dst + BLANK_TILE * 8, 0, 32);
}

void clear_map() {
    u16* m = map();
    for (int i = 0; i < 32 * 32; i++) m[i] = (u16)BLANK_TILE;
    for (int r = 0; r < ROWS; r++) g_rows[r].clear();
}

void setup_screen() {
    static PrintConsole console;
    videoSetModeSub(MODE_0_2D);
    vramSetBankH(VRAM_H_SUB_BG);
    consoleInit(&console, 0, BgType_Text4bpp, BgSize_T_256x256, MAP_BASE, 0, false, true);
    build_font();
    BG_PALETTE_SUB[0] = RGB15(0, 0, 0);
    BG_PALETTE_SUB[1] = RGB15(31, 31, 31);
    clear_map();
    REG_BG0CNT_SUB = CNT;
    REG_BG0HOFS_SUB = 0;
    REG_BG0VOFS_SUB = BLOCK_SHIFT;
    g_ready = true;
    g_visible = false;
}

void wrap(const std::string* lines, int count, std::string* out) {
    std::string rows[64];
    int n = 0;
    for (int i = 0; i < count && n < 64; i++) {
        const std::string& line = lines[i];
        std::string indent = line.compare(0, 2, "* ") == 0 ? "  " : "";
        size_t pos = 0;
        bool first = true;
        while (pos < line.size() && n < 64) {
            size_t limit = (size_t)COLS - (first ? 0 : indent.size());
            size_t end = std::min(line.size(), pos + limit);
            if (end < line.size()) {
                size_t space = line.rfind(' ', end);
                if (space != std::string::npos && space > pos) end = space;
            }
            std::string piece = line.substr(pos, end - pos);
            rows[n++] = (first ? "" : indent) + piece;
            pos = end;
            while (pos < line.size() && line[pos] == ' ') pos++;
            first = false;
        }
    }
    int from = std::max(0, n - ROWS);
    for (int r = 0; r < ROWS; r++) out[r] = from + r < n ? rows[from + r] : std::string();
}

void draw_row(int r, const std::string& text) {
    u16* m = map();
    int ty = r * ROW_TILES;
    for (int c = 0; c < COLS; c++) {
        int ch = c < (int)text.size() ? (unsigned char)text[c] : FIRST_CHAR;
        if (ch < FIRST_CHAR || ch >= FIRST_CHAR + CHAR_COUNT) ch = '?';
        int tile = ch == FIRST_CHAR ? BLANK_TILE : GLYPH_TILE + (ch - FIRST_CHAR) * 4;
        int tx = MARGIN_TILES + c * 2;
        m[ty * 32 + tx] = (u16)tile;
        m[ty * 32 + tx + 1] = (u16)(tile + 1);
        m[(ty + 1) * 32 + tx] = (u16)(tile + 2);
        m[(ty + 1) * 32 + tx + 1] = (u16)(tile + 3);
    }
}

}

namespace plat {

void bottom_text(const std::string* lines, int count) {
#if !defined(PORT_CONSOLE)
    if (loading::busy()) return;
    if (count <= 0) {
        if (owned() && g_visible) videoSetModeSub(MODE_0_2D);
        g_visible = false;
        return;
    }
    if (!owned()) setup_screen();
    std::string rows[ROWS];
    wrap(lines, count, rows);
    for (int r = 0; r < ROWS; r++) {
        if (rows[r] == g_rows[r]) continue;
        draw_row(r, rows[r]);
        g_rows[r] = rows[r];
    }
    if (!g_visible) {
        videoSetModeSub(MODE_0_2D | DISPLAY_BG0_ACTIVE);
        g_visible = true;
    }
#else
    (void)lines;
    (void)count;
#endif
}

}
