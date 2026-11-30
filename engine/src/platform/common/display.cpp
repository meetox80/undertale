#include "../platform.h"

namespace plat {

static volatile bool g_fullscreen = false;

void set_fullscreen(bool on) { g_fullscreen = on; }

bool fullscreen() { return g_fullscreen; }

static bool g_touch_down = false;
static int g_touch_x = 0, g_touch_y = 0;

void set_touch(bool down, int x, int y) {
    g_touch_down = down;
    if (down) {
        g_touch_x = x;
        g_touch_y = y;
    }
}

bool touch(int& x, int& y) {
    x = g_touch_x;
    y = g_touch_y;
    return g_touch_down;
}

}
