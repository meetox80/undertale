#pragma once
#include <cstddef>
#include <cstdint>

#include "gfx.h"

namespace gfx {

inline int bpp_of(Format f) {
    switch (f) {
        case Format::RGBA8888: return 4;
        case Format::T8: return 1;
        default: return 2;
    }
}

inline uint32_t expand(Format f, const uint8_t* p, const uint32_t* pal) {
    switch (f) {
        case Format::RGBA8888: return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
        case Format::T8: return pal ? pal[p[0]] : 0;
        case Format::T16: {
            const int k = (p[0] << 8) | p[1];
            return pal && k < palette_colors(f) ? pal[k] : 0;
        }
        case Format::RGBA4444: {
            uint16_t v = (uint16_t)(p[0] | (p[1] << 8));
            return rgba((v & 15) * 17, ((v >> 4) & 15) * 17, ((v >> 8) & 15) * 17, ((v >> 12) & 15) * 17);
        }
        case Format::RGB565: {
            uint16_t v = (uint16_t)(p[0] | (p[1] << 8));
            return rgba((v & 31) * 255 / 31, ((v >> 5) & 63) * 255 / 63, ((v >> 11) & 31) * 255 / 31, 255);
        }
        case Format::RGBA5551: {
            uint16_t v = (uint16_t)(p[0] | (p[1] << 8));
            return rgba((v & 31) * 255 / 31, ((v >> 5) & 31) * 255 / 31, ((v >> 10) & 31) * 255 / 31, (v >> 15) ? 255 : 0);
        }
    }
    return 0;
}

inline const uint8_t* stored(const uint8_t* raw, int x, int y, int stride, int rows, int bpp, uint8_t* tmp) {
    switch (profile::TEX_LAYOUT) {
        case profile::TexLayout::PspSwizzle: {
            size_t bw = (size_t)stride * bpp, xb = (size_t)x * bpp;
            return raw + ((size_t)(y / 8) * (bw / 16) + xb / 16) * 128 + (size_t)(y % 8) * 16 + xb % 16;
        }
        case profile::TexLayout::PicaTiled: {
            int row = rows - 1 - y;
            int m = 0;
            for (int i = 0; i < 3; i++) m |= ((x >> i) & 1) << (2 * i) | ((row >> i) & 1) << (2 * i + 1);
            const uint8_t* p = raw + (((size_t)(row >> 3) * (size_t)(stride >> 3) + (size_t)(x >> 3)) * 64 + (size_t)m) * 4;
            tmp[0] = p[3];
            tmp[1] = p[2];
            tmp[2] = p[1];
            tmp[3] = p[0];
            return tmp;
        }
        case profile::TexLayout::GxTiled: {
            if (bpp == 1) return raw + ((size_t)(y >> 2) * (size_t)(stride >> 3) + (size_t)(x >> 3)) * 32 + (size_t)((y & 3) * 8 + (x & 7));
            if (bpp == 2) return raw + ((size_t)(y >> 2) * (size_t)(stride >> 2) + (size_t)(x >> 2)) * 32 + (size_t)((y & 3) * 4 + (x & 3)) * 2;
            const uint8_t* tile = raw + ((size_t)(y >> 2) * (size_t)(stride >> 2) + (size_t)(x >> 2)) * 64;
            size_t at = (size_t)((y & 3) * 4 + (x & 3)) * 2;
            tmp[0] = tile[at + 1];
            tmp[1] = tile[32 + at];
            tmp[2] = tile[32 + at + 1];
            tmp[3] = tile[at];
            return tmp;
        }
        case profile::TexLayout::Argb: {
            const uint8_t* p = raw + ((size_t)y * stride + x) * 4;
            tmp[0] = p[1];
            tmp[1] = p[2];
            tmp[2] = p[3];
            tmp[3] = p[0];
            return tmp;
        }
        case profile::TexLayout::GsStraight: {
            const uint8_t* p = raw + ((size_t)y * stride + x) * 4;
            tmp[0] = p[0];
            tmp[1] = p[1];
            tmp[2] = p[2];
            tmp[3] = (uint8_t)(p[3] >= 128 ? 255 : (p[3] * 255 + 64) / 128);
            return tmp;
        }
        default: return raw + ((size_t)y * stride + x) * bpp;
    }
}

}
