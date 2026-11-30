#include "assets.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "ps2disc.h"
#include "sprite.h"
#include "wuhb.h"

#define LOGO_GAP 14

static const char* const LOGO_SPRITE[GAME_COUNT] = {"spr_undertaletitle", "IMAGE_LOGO"};

typedef struct {
    Image* logo;
    Image* heart;
} Art;

static Image* trim(Image* img) {
    if (!img) return NULL;
    int x0 = img->w, y0 = img->h, x1 = -1, y1 = -1;
    for (int y = 0; y < img->h; y++) {
        for (int x = 0; x < img->w; x++) {
            uint8_t* p = img->px + ((size_t)y * img->w + x) * 4;
            if (!p[3] || !(p[0] | p[1] | p[2])) {
                p[3] = 0;
                continue;
            }
            if (x < x0) x0 = x;
            if (y < y0) y0 = y;
            if (x > x1) x1 = x;
            if (y > y1) y1 = y;
        }
    }
    Image* out = x1 < 0 ? NULL : img_crop(img, x0, y0, x1 + 1, y1 + 1);
    img_free(img);
    return out;
}

static int game_art(const Games* g, GameKind kind, Image** logo, Image** heart) {
    char* path = games_logo_win(g, kind);
    Win w;
    memset(&w, 0, sizeof(w));
    if (path && win_load(path, &w)) {
        *logo = trim(sprite_frame(&w, sprite_find(&w, LOGO_SPRITE[kind]), 0));
        *heart = trim(sprite_frame(&w, sprite_find(&w, "spr_heart"), 0));
    }
    win_free(&w);
    if (!*logo || !*heart) log_msg("  error: the title logo (%s) is missing from %s", LOGO_SPRITE[kind], path ? path : game_name(kind));
    free(path);
    return *logo && *heart;
}

static Image* stack(const Image* top, const Image* bottom) {
    int w = top->w > bottom->w ? top->w : bottom->w;
    Image* out = img_new(w, top->h + LOGO_GAP + bottom->h);
    img_paste(out, top, (w - top->w) / 2, 0);
    img_paste(out, bottom, (w - bottom->w) / 2, top->h + LOGO_GAP);
    return out;
}

static void art_free(Art* a) {
    img_free(a->logo);
    img_free(a->heart);
    memset(a, 0, sizeof(*a));
}

static int art_load(const Games* g, Art* a) {
    Image* logo[GAME_COUNT] = {NULL, NULL};
    Image* heart[GAME_COUNT] = {NULL, NULL};
    int ok = games_count(g) > 0;
    for (int k = 0; k < GAME_COUNT && ok; k++) {
        if (g->root[k]) ok = game_art(g, (GameKind)k, &logo[k], &heart[k]);
    }
    memset(a, 0, sizeof(*a));
    if (ok) {
        int first = g->root[GAME_UNDERTALE] ? GAME_UNDERTALE : GAME_DELTARUNE;
        a->logo = logo[0] && logo[1] ? stack(logo[0], logo[1]) : img_clone(logo[first]);
        a->heart = img_clone(heart[first]);
    }
    for (int k = 0; k < GAME_COUNT; k++) {
        img_free(logo[k]);
        img_free(heart[k]);
    }
    return ok;
}

static Image* upscale(const Image* src, int k) {
    Image* out = img_new(src->w * k, src->h * k);
    for (int y = 0; y < out->h; y++) {
        for (int x = 0; x < out->w; x++) memcpy(out->px + ((size_t)y * out->w + x) * 4, src->px + ((size_t)(y / k) * src->w + x / k) * 4, 4);
    }
    return out;
}

static Image* shrink(const Image* src, int w, int h) {
    Image* pm = img_clone(src);
    img_premultiply(pm);
    Image* rs = img_resize(pm, w, h, FILTER_LANCZOS);
    img_free(pm);
    for (int i = 0; i < w * h; i++) {
        uint8_t* p = rs->px + (size_t)i * 4;
        int a = p[3];
        for (int k = 0; k < 3; k++) p[k] = a ? (uint8_t)((p[k] > a ? a : p[k]) * 255 / a) : 0;
    }
    return rs;
}

static Image* fit(const Image* src, int w, int h) {
    int k = w / src->w < h / src->h ? w / src->w : h / src->h;
    if (k >= 1) return upscale(src, k);
    double s = fmin((double)w / src->w, (double)h / src->h);
    int dw = (int)lround(src->w * s), dh = (int)lround(src->h * s);
    return shrink(src, dw > 0 ? dw : 1, dh > 0 ? dh : 1);
}

static void put(Image* canvas, const Image* src, int box_w, int box_h, int cx, int cy) {
    Image* pic = fit(src, box_w, box_h);
    img_alpha_composite(canvas, pic, cx - pic->w / 2, cy - pic->h / 2);
    img_free(pic);
}

static Image* black(int w, int h) {
    Image* c = img_new(w, h);
    img_fill_rect(c, 0, 0, w, h, 0x000000FFu);
    return c;
}

static Image* wide(const Art* a, int w, int h, double frac) {
    Image* c = black(w, h);
    put(c, a->logo, (int)(w * frac), (int)(h * frac), w / 2, h / 2);
    return c;
}

static Image* emblem(const Art* a, int w, int h) {
    Image* c = black(w, h);
    if (w < 64) {
        put(c, a->heart, w * 3 / 4, h * 3 / 4, w / 2, h / 2);
        return c;
    }
    put(c, a->heart, w * 14 / 25, h / 2, w / 2, h * 19 / 50);
    put(c, a->logo, w * 43 / 50, h / 5, w / 2, h * 39 / 50);
    return c;
}

Image* assets_title_frame(const Games* g, int w, int h) {
    Art a;
    if (!art_load(g, &a)) return NULL;
    Image* c = img_new(w, h);
    put(c, a.heart, w * 2 / 5, h * 9 / 20, w / 2, h * 3 / 10);
    put(c, a.logo, w * 47 / 50, h * 9 / 25, w / 2, h * 37 / 50);
    art_free(&a);
    return c;
}

int assets_build_icons(const Games* g, Buf* icon0, Buf* pic1) {
    Art a;
    if (!art_load(g, &a)) return 0;
    Image* icon = wide(&a, 144, 80, 0.94);
    Image* bg = wide(&a, 480, 272, 0.7);
    int ok = png_encode(icon, 0, icon0) && png_encode(bg, 0, pic1);
    img_free(icon);
    img_free(bg);
    art_free(&a);
    return ok;
}

int assets_build_vita_art(const Games* g, Buf* icon0, Buf* bg, Buf* startup) {
    Art a;
    if (!art_load(g, &a)) return 0;
    Image* icon = emblem(&a, 128, 128);
    Image* back = wide(&a, 840, 500, 0.7);
    Image* gate = wide(&a, 280, 158, 0.9);
    int ok = png_encode_indexed(icon, icon0) && png_encode_indexed(back, bg) && png_encode_indexed(gate, startup);
    img_free(icon);
    img_free(back);
    img_free(gate);
    art_free(&a);
    return ok;
}

int assets_build_ps3_art(const Games* g, Buf* icon0, Buf* pic1) {
    Art a;
    if (!art_load(g, &a)) return 0;
    Image* icon = wide(&a, 320, 176, 0.9);
    Image* back = wide(&a, 1920, 1080, 0.6);
    int ok = png_encode(icon, 0, icon0) && png_encode(back, 0, pic1);
    img_free(icon);
    img_free(back);
    art_free(&a);
    return ok;
}

int assets_build_ps2_icon(const Games* g, Buf* sys, Buf* icn) {
    Art a;
    if (!art_load(g, &a)) return 0;
    Image* icon = emblem(&a, 128, 128);
    ps2_icon_sys(games_title(g), sys);
    ps2_icon_icn(icon, icn);
    img_free(icon);
    art_free(&a);
    return 1;
}

static void put_utf16(uint8_t* dst, size_t cap, const char* text) {
    size_t n = 0;
    for (const char* c = text; *c && (n + 1) * 2 <= cap; c++, n++) {
        dst[n * 2] = (uint8_t)*c;
        dst[n * 2 + 1] = 0;
    }
}

static void put_icon(uint8_t* dst, const Image* img) {
    int w = img->w;
    for (int y = 0; y < img->h; y++) {
        for (int x = 0; x < w; x++) {
            const uint8_t* p = img->px + ((size_t)y * w + x) * 4;
            uint16_t v = (uint16_t)(((p[0] >> 3) << 11) | ((p[1] >> 2) << 5) | (p[2] >> 3));
            int m = 0;
            for (int i = 0; i < 3; i++) m |= ((x >> i) & 1) << (2 * i) | ((y >> i) & 1) << (2 * i + 1);
            size_t at = (((size_t)(y >> 3) * (size_t)(w >> 3) + (size_t)(x >> 3)) * 64 + (size_t)m) * 2;
            dst[at] = (uint8_t)v;
            dst[at + 1] = (uint8_t)(v >> 8);
        }
    }
}

int assets_build_smdh(const Games* g, Buf* out) {
    Art a;
    if (!art_load(g, &a)) {
        log_msg("  warning: the title art is missing, the HOME menu will show no icon");
        return 0;
    }
    Image* big = emblem(&a, 48, 48);
    Image* small = emblem(&a, 24, 24);
    art_free(&a);
    const char* title = games_title(g);
    char* long_title = str_fmt("%s (unofficial 3DS port)", title);
    uint8_t* d = xcalloc(0x36C0, 1);
    memcpy(d, "SMDH", 4);
    for (int i = 0; i < 16; i++) {
        uint8_t* t = d + 8 + (size_t)i * 0x200;
        put_utf16(t, 0x80, title);
        put_utf16(t + 0x80, 0x100, long_title);
        put_utf16(t + 0x180, 0x80, "kotwicha");
    }
    static const uint8_t ratings[16] = {0xA0, 0xA0, 0x00, 0xA0, 0xA0, 0x00, 0xA0, 0xA0, 0xA0, 0xA0, 0xA0, 0x00, 0x00, 0x00, 0x00, 0x00};
    memcpy(d + 0x2008, ratings, 16);
    memset(d + 0x2018, 0xFF, 4);
    d[0x2028] = 0x41;
    d[0x2029] = 0x01;
    put_icon(d + 0x2040, small);
    put_icon(d + 0x24C0, big);
    img_free(big);
    img_free(small);
    buf_put(out, d, 0x36C0);
    free(d);
    free(long_title);
    return 1;
}

static uint16_t bgr555(const uint8_t* p) { return (uint16_t)((p[0] >> 3) | ((p[1] >> 3) << 5) | ((p[2] >> 3) << 10)); }

static int nearest555(const uint16_t* pal, int n, uint16_t c) {
    int best = 0, gap = 1 << 30;
    for (int i = 0; i < n; i++) {
        int d = 0;
        for (int k = 0; k < 3; k++) {
            int e = ((c >> (5 * k)) & 31) - ((pal[i] >> (5 * k)) & 31);
            d += e * e;
        }
        if (d < gap) {
            gap = d;
            best = i;
        }
    }
    return best;
}

static uint16_t crc16_modbus(const uint8_t* p, size_t n) {
    uint16_t crc = 0xFFFF;
    for (size_t i = 0; i < n; i++) {
        crc ^= p[i];
        for (int k = 0; k < 8; k++) crc = (uint16_t)(crc & 1 ? (crc >> 1) ^ 0xA001 : crc >> 1);
    }
    return crc;
}

int assets_build_nds_banner(const Games* g, uint8_t* b) {
    memset(b, 0, 0x840);
    b[0] = 1;
    const char* title = games_title(g);
    char* text = str_fmt("%s\nunofficial DS port\nkotwicha", title);
    for (int i = 0; i < 6; i++) put_utf16(b + 0x240 + (size_t)i * 0x100, 0x100, text);
    free(text);
    Art a;
    int have = art_load(g, &a);
    if (have) {
        Image* icon = emblem(&a, 32, 32);
        art_free(&a);
        static uint32_t counts[32768];
        memset(counts, 0, sizeof counts);
        for (int i = 0; i < 32 * 32; i++) counts[bgr555(icon->px + (size_t)i * 4)]++;
        uint16_t pal[15];
        int n = 0;
        for (; n < 15; n++) {
            int best = -1;
            for (int c = 0; c < 32768; c++) {
                if (counts[c] && (best < 0 || counts[c] > counts[best])) best = c;
            }
            if (best < 0) break;
            pal[n] = (uint16_t)best;
            counts[best] = 0;
        }
        for (int i = 0; i < n; i++) {
            b[0x222 + i * 2] = (uint8_t)pal[i];
            b[0x223 + i * 2] = (uint8_t)(pal[i] >> 8);
        }
        for (int y = 0; y < 32; y++) {
            for (int x = 0; x < 32; x++) {
                int idx = 1 + nearest555(pal, n, bgr555(icon->px + ((size_t)y * 32 + x) * 4));
                size_t at = 0x20 + (size_t)((y >> 3) * 4 + (x >> 3)) * 32 + (size_t)(y & 7) * 4 + (size_t)((x & 7) >> 1);
                b[at] |= (uint8_t)(x & 1 ? idx << 4 : idx);
            }
        }
        img_free(icon);
    } else {
        log_msg("  warning: the title art is missing, the DS menu will show no icon");
    }
    uint16_t crc = crc16_modbus(b + 0x20, 0x820);
    b[2] = (uint8_t)crc;
    b[3] = (uint8_t)(crc >> 8);
    return have;
}

int assets_build_hbc_icon(const Games* g, Buf* png) {
    Art a;
    if (!art_load(g, &a)) return 0;
    Image* icon = wide(&a, 128, 48, 0.94);
    int ok = png_encode(icon, 0, png);
    img_free(icon);
    art_free(&a);
    return ok;
}

int assets_build_wiiu_art(const Games* g, Buf* icon, Buf* tv, Buf* drc) {
    Art a;
    if (!art_load(g, &a)) return 0;
    Image* small = emblem(&a, 128, 128);
    Image* tv_img = wide(&a, 1280, 720, 0.7);
    Image* drc_img = wide(&a, 854, 480, 0.7);
    int ok = wuhb_tga_gz(small, 1, icon) && wuhb_tga_gz(tv_img, 0, tv) && wuhb_tga_gz(drc_img, 0, drc);
    img_free(small);
    img_free(tv_img);
    img_free(drc_img);
    art_free(&a);
    return ok;
}
