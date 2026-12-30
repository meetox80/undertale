#pragma once
#include <cstddef>
#include <cstdint>

#include "profile.h"

namespace gfx {

constexpr int SCREEN_W = profile::SCREEN_W;
constexpr int SCREEN_H = profile::SCREEN_H;

enum class Format : uint8_t { RGBA8888 = 0, RGBA4444 = 1, RGB565 = 2, RGBA5551 = 3, T8 = 4 };

enum Factor : uint8_t {
    F_ZERO = 1,
    F_ONE = 2,
    F_SRC_COLOR = 3,
    F_INV_SRC_COLOR = 4,
    F_SRC_ALPHA = 5,
    F_INV_SRC_ALPHA = 6,
    F_DST_ALPHA = 7,
    F_INV_DST_ALPHA = 8,
    F_DST_COLOR = 9,
    F_INV_DST_COLOR = 10,
    F_SRC_ALPHA_SAT = 11,
};

struct Blend {
    uint8_t src = F_SRC_ALPHA;
    uint8_t dst = F_INV_SRC_ALPHA;
    bool operator==(const Blend& o) const { return src == o.src && dst == o.dst; }
    bool operator!=(const Blend& o) const { return !(*this == o); }
};

constexpr Blend NORMAL{F_SRC_ALPHA, F_INV_SRC_ALPHA};
constexpr Blend ADD{F_SRC_ALPHA, F_ONE};
constexpr Blend SUBTRACT{F_ZERO, F_INV_SRC_COLOR};
constexpr Blend MAX{F_SRC_ALPHA, F_INV_SRC_COLOR};

struct Vertex {
    float x, y;
    float u, v;
    uint32_t color;
};

struct Texture;

inline uint32_t rgba(int r, int g, int b, int a = 255) {
    return (uint32_t)(r & 255) | ((uint32_t)(g & 255) << 8) | ((uint32_t)(b & 255) << 16) | ((uint32_t)(a & 255) << 24);
}

void* alloc(size_t bytes);
void release(void* p);

#if defined(__NDS__)
void* scratch(size_t bytes);
constexpr bool SCRATCH_PERSISTENT = true;
#else
inline void* scratch(size_t bytes) { return alloc(bytes); }
constexpr bool SCRATCH_PERSISTENT = false;
#endif

Texture* texture_create(int w, int h, int stride, int rows, Format fmt, void* pixels, uint32_t* palette);
Texture* target_create(int w, int h);
Texture* texture_rgba(int w, int h, const uint32_t* px);
void texture_destroy(Texture* t);
size_t texture_bytes(const Texture* t);
int texture_width(const Texture* t);
int texture_height(const Texture* t);
bool texture_lost(const Texture* t);

#if defined(HW_RVL)
// 16-bit pages, with a palette if 256 colours do, for when the full colour ones on screen do not all fit in memory.
void* staging(size_t bytes);
// Packs full colour pixels in place and returns the size they take now, to copy into a block of that size.
size_t texture_pack(int stride, int rows, void* pixels);
Texture* texture_compact(int w, int h, int stride, int rows, const void* packed, size_t bytes, void* data);
bool texture_shrink(Texture* t);
size_t texture_soft(Texture* t);
uint32_t texture_texel(const Texture* t, int x, int y);
// Runs the queued draws, so that the pages they use can be freed.
void flush();
#endif

void init();
void shutdown();
void begin_frame();
void end_frame();
const uint32_t* framebuffer();
bool read_pixels(Texture* target, int x, int y, int w, int h, uint32_t* out);

void set_target(Texture* t);
Texture* current_target();
void clear(uint32_t color);
void set_scissor(int x, int y, int w, int h);
void reset_scissor();
void set_mask(bool r, bool g, bool b, bool a);

void quad(Texture* tex, float u0, float v0, float u1, float v1, float x0, float y0, float x1, float y1, uint32_t color, Blend blend, bool smooth);
void draw(Texture* tex, const Vertex* v, int count, Blend blend, bool smooth);

#if defined(__NDS__)
void quad_fx(Texture* tex, int u0, int v0, int u1, int v1, int x0, int y0, int x1, int y1, uint32_t color, Blend blend);
#else
inline void quad_fx(Texture* tex, int u0, int v0, int u1, int v1, int x0, int y0, int x1, int y1, uint32_t color, Blend blend) {
    constexpr float k = 1.0f / 256.0f;
    quad(tex, (float)u0 * k, (float)v0 * k, (float)u1 * k, (float)v1 * k, (float)x0 * k, (float)y0 * k, (float)x1 * k, (float)y1 * k, color, blend, false);
}
#endif

}
