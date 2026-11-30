#include "../platform.h"

#include <algorithm>

namespace plat {

static volatile float g_progress = -1.0f;
static float g_lo = 0.0f;
static float g_hi = 1.0f;

void progress_span(float lo, float hi) {
    g_lo = lo;
    g_hi = hi;
    if (g_progress < lo) g_progress = lo;
}

void progress_set(float fraction) {
    float v = g_lo + (g_hi - g_lo) * std::clamp(fraction, 0.0f, 1.0f);
    if (v > g_progress) g_progress = v;
}

void progress_clear() {
    g_progress = -1.0f;
    g_lo = 0.0f;
    g_hi = 1.0f;
}

float progress() { return g_progress; }

}
