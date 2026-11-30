#include "../platform.h"

namespace plat {

static volatile bool g_fullscreen = false;

void set_fullscreen(bool on) { g_fullscreen = on; }

bool fullscreen() { return g_fullscreen; }

}
