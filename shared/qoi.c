#include "qoi.h"

#include <stdlib.h>
#include <string.h>

#include "buf.h"
#include "bz.h"
#include "stb_image.h"

static int sext(int v, int bits) { return (v << (32 - bits)) >> (32 - bits); }

static uint8_t* qoi_decode(const uint8_t* d, size_t len, int* ow, int* oh) {
    if (len < 12 || memcmp(d, "fioq", 4) != 0) return NULL;
    int w = d[4] | (d[5] << 8), h = d[6] | (d[7] << 8);
    uint32_t body = (uint32_t)d[8] | ((uint32_t)d[9] << 8) | ((uint32_t)d[10] << 16) | ((uint32_t)d[11] << 24);
    const uint8_t* p = d + 12;
    const uint8_t* end = d + len;
    if (body && (size_t)body + 12 < len) end = d + 12 + body;
    size_t n = (size_t)w * (size_t)h;
    uint8_t* px = malloc(n * 4 + 4);
    if (!px) return NULL;
    uint8_t index[64 * 4] = {0};
    int r = 0, g = 0, b = 0, a = 255;
    int run = 0;
    for (size_t i = 0; i < n; i++) {
        if (run > 0) {
            run--;
        } else if (p < end) {
            int b1 = *p++;
            if ((b1 & 0xC0) == 0x00) {
                int at = (b1 & 0x3F) * 4;
                r = index[at];
                g = index[at + 1];
                b = index[at + 2];
                a = index[at + 3];
            } else if ((b1 & 0xE0) == 0x40) {
                run = b1 & 0x1F;
            } else if ((b1 & 0xE0) == 0x60) {
                int b2 = p < end ? *p++ : 0;
                run = (((b1 & 0x1F) << 8) | b2) + 32;
            } else if ((b1 & 0xC0) == 0x80) {
                r += sext((b1 >> 4) & 3, 2);
                g += sext((b1 >> 2) & 3, 2);
                b += sext(b1 & 3, 2);
            } else if ((b1 & 0xE0) == 0xC0) {
                int b2 = p < end ? *p++ : 0;
                int m = (b1 << 8) | b2;
                r += sext((m >> 8) & 0x1F, 5);
                g += sext((m >> 4) & 0xF, 4);
                b += sext(m & 0xF, 4);
            } else if ((b1 & 0xF0) == 0xE0) {
                int b2 = p < end ? *p++ : 0;
                int b3 = p < end ? *p++ : 0;
                int m = (b1 << 16) | (b2 << 8) | b3;
                r += sext((m >> 15) & 0x1F, 5);
                g += sext((m >> 10) & 0x1F, 5);
                b += sext((m >> 5) & 0x1F, 5);
                a += sext(m & 0x1F, 5);
            } else {
                if ((b1 & 8) && p < end) r = *p++;
                if ((b1 & 4) && p < end) g = *p++;
                if ((b1 & 2) && p < end) b = *p++;
                if ((b1 & 1) && p < end) a = *p++;
            }
            r &= 255;
            g &= 255;
            b &= 255;
            a &= 255;
            int at = ((r ^ g ^ b ^ a) & 63) * 4;
            index[at] = (uint8_t)r;
            index[at + 1] = (uint8_t)g;
            index[at + 2] = (uint8_t)b;
            index[at + 3] = (uint8_t)a;
        }
        uint8_t* o = px + i * 4;
        o[0] = (uint8_t)r;
        o[1] = (uint8_t)g;
        o[2] = (uint8_t)b;
        o[3] = (uint8_t)a;
    }
    *ow = w;
    *oh = h;
    return px;
}

uint8_t* gm_texture_decode(const uint8_t* data, size_t len, int* w, int* h) {
    if (len >= 8 && !memcmp(data, "\x89PNG", 4)) {
        int n;
        return stbi_load_from_memory(data, (int)len, w, h, &n, 4);
    }
    if (len >= 8 && !memcmp(data, "fioq", 4)) return qoi_decode(data, len, w, h);
    if (len >= 12 && !memcmp(data, "2zoq", 4)) {
        size_t at = 8;
        if (memcmp(data + at, "BZh", 3) != 0) at = 12;
        Buf raw = {0};
        if (!bz_decode(data + at, len - at, &raw)) {
            buf_free(&raw);
            return NULL;
        }
        uint8_t* px = qoi_decode(raw.data, raw.len, w, h);
        buf_free(&raw);
        return px;
    }
    return NULL;
}
