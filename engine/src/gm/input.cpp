#include "input.h"

#include <cstdint>
#include <cstring>

#include "../platform/platform.h"

namespace gm {

static bool g_down[256];
static bool g_prev[256];
static bool g_forced[256];
static bool g_cleared[256];
static uint32_t g_latched = 0;
static int g_last = 0;
static bool g_hold = false;

struct Map {
    uint32_t button;
    int keys[2];
};

constexpr int PAD_BASE = 32769;
constexpr int PAD_COUNT = 20;

struct PadMap {
    uint32_t button;
    int code;
};

static bool g_pad[PAD_COUNT];
static bool g_pad_prev[PAD_COUNT];

static const PadMap PAD[] = {
    {BTN_UP, 32781},
    {BTN_DOWN, 32782},
    {BTN_LEFT, 32783},
    {BTN_RIGHT, 32784},
    {BTN_OK, 32769},
    {BTN_CANCEL, 32770},
    {BTN_MENU, 32772},
    {BTN_START, 32778},
};

static const Map MAP[] = {
    {BTN_UP, {38, 0}},
    {BTN_DOWN, {40, 0}},
    {BTN_LEFT, {37, 0}},
    {BTN_RIGHT, {39, 0}},
    {BTN_OK, {90, 13}},
    {BTN_CANCEL, {88, 16}},
    {BTN_MENU, {67, 17}},
    {BTN_START, {67, 17}},
};

void input_frame() { g_latched |= plat::buttons(); }

void input_inject(uint32_t buttons) { g_latched |= buttons; }

void input_hold(bool on) { g_hold = on; }

static void pad_update(uint32_t b) {
    static const bool swap = plat::circle_confirms();
    std::memcpy(g_pad_prev, g_pad, sizeof g_pad);
    std::memset(g_pad, 0, sizeof g_pad);
    for (const PadMap& m : PAD) {
        if (!(b & m.button)) continue;
        int code = m.code;
        if (swap && (code == 32769 || code == 32770)) code ^= 3;
        g_pad[code - PAD_BASE] = true;
    }
}

bool pad_down(int button) { return button >= PAD_BASE && button < PAD_BASE + PAD_COUNT && g_pad[button - PAD_BASE]; }

bool pad_pressed(int button) { return button >= PAD_BASE && button < PAD_BASE + PAD_COUNT && g_pad[button - PAD_BASE] && !g_pad_prev[button - PAD_BASE]; }

bool pad_released(int button) { return button >= PAD_BASE && button < PAD_BASE + PAD_COUNT && !g_pad[button - PAD_BASE] && g_pad_prev[button - PAD_BASE]; }

void input_update() {
    std::memcpy(g_prev, g_down, sizeof g_down);
    uint32_t b = g_hold ? 0 : (plat::buttons() | g_latched);
    g_latched = 0;
    pad_update(b);
    bool now[256] = {};
    for (const Map& m : MAP) {
        if (!(b & m.button)) continue;
        for (int k : m.keys) {
            if (k) now[k] = true;
        }
    }
    for (int k = 0; k < 256; k++) {
        if (g_cleared[k] && now[k]) now[k] = false;
        else g_cleared[k] = false;
        if (g_forced[k]) now[k] = true;
        if (now[k] && !g_down[k]) g_last = k;
        g_down[k] = now[k];
    }
}

bool input_changed() { return std::memcmp(g_down, g_prev, sizeof g_down) || std::memcmp(g_pad, g_pad_prev, sizeof g_pad); }

bool key_down(int k) {
    if (k == 1) {
        for (int i = 2; i < 256; i++) {
            if (g_down[i]) return true;
        }
        return false;
    }
    if (k == 0) return !key_down(1);
    return k >= 0 && k < 256 && g_down[k];
}

bool key_pressed(int k) {
    if (k == 1) {
        for (int i = 2; i < 256; i++) {
            if (g_down[i] && !g_prev[i]) return true;
        }
        return false;
    }
    return k > 1 && k < 256 && g_down[k] && !g_prev[k];
}

bool key_released(int k) {
    if (k == 1) {
        for (int i = 2; i < 256; i++) {
            if (!g_down[i] && g_prev[i]) return true;
        }
        return false;
    }
    return k > 1 && k < 256 && !g_down[k] && g_prev[k];
}

void key_press(int k) {
    if (k < 0 || k >= 256) return;
    g_forced[k] = true;
    g_down[k] = true;
}

void key_release(int k) {
    if (k < 0 || k >= 256) return;
    g_forced[k] = false;
    g_down[k] = false;
}

void key_clear(int k) {
    if (k < 0 || k >= 256) return;
    g_down[k] = false;
    g_prev[k] = false;
    g_forced[k] = false;
    g_cleared[k] = true;
}

int last_key() { return g_last; }

}
