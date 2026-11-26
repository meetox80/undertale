#include "font.h"

#include <stdlib.h>
#include <string.h>

#include "qoi.h"
#include "util.h"

#define PIXEL 64
#define FIRST_CHAR 32
#define LAST_CHAR 0x7E

typedef struct {
    int ch, x, y, w, h, shift, offset;
} Glyph;

typedef struct {
    Buf data;
    int advance, lsb, x_min, y_min, x_max, y_max, points, contours;
} Shape;

typedef struct {
    int x0, x1, y0, y1;
} Rect;

static void be16(Buf* b, int v) {
    buf_u8(b, (uint8_t)(v >> 8));
    buf_u8(b, (uint8_t)v);
}

static void be32(Buf* b, uint32_t v) {
    be16(b, (int)(v >> 16));
    be16(b, (int)(v & 0xFFFF));
}

static void be64(Buf* b, uint64_t v) {
    be32(b, (uint32_t)(v >> 32));
    be32(b, (uint32_t)v);
}

static int same_name(const Win* w, uint32_t at, const char* name) {
    size_t n = strlen(name);
    return at >= 4 && win_u32(w, at - 4) == n && (size_t)at + n <= w->data.len && !memcmp(w->data.data + at, name, n);
}

static uint32_t find_font(const Win* w, const char* name) {
    const WinChunk* c = win_chunk(w, "FONT");
    if (!c) return 0;
    uint32_t n = win_u32(w, c->at);
    for (uint32_t i = 0; i < n; i++) {
        uint32_t p = win_u32(w, c->at + 4 + i * 4);
        if (p && same_name(w, win_u32(w, p), name)) return p;
    }
    return 0;
}

static uint32_t glyph_table(const Win* w, uint32_t p) {
    for (uint32_t q = p + 40; q <= p + 56; q += 4) {
        uint32_t n = win_u32(w, q);
        if (!n || n > 0xFFFF || (size_t)q + 4 + (size_t)n * 4 > w->data.len) continue;
        uint32_t at = q + 4 + n * 4;
        int ok = 1;
        for (uint32_t i = 0; i < n && ok; i++) {
            if (win_u32(w, q + 4 + i * 4) != at) ok = 0;
            at += 16 + (uint32_t)win_u16(w, at + 14) * 4;
        }
        if (ok) return q;
    }
    return p + 40;
}

static int cmp_glyph(const void* a, const void* b) { return ((const Glyph*)a)->ch - ((const Glyph*)b)->ch; }

static Glyph* load_glyphs(const Win* w, uint32_t p, int* count) {
    uint32_t table = glyph_table(w, p), n = 0;
    uint32_t* at = win_list(w, table, &n);
    Glyph* out = xcalloc(n ? n : 1, sizeof(Glyph));
    int have = 0;
    for (uint32_t i = 0; at && i < n; i++) {
        uint32_t g = at[i];
        int ch = win_u16(w, g);
        if (ch < FIRST_CHAR || ch > LAST_CHAR) continue;
        out[have++] = (Glyph){ch,
                              win_u16(w, g + 2),
                              win_u16(w, g + 4),
                              win_u16(w, g + 6),
                              win_u16(w, g + 8),
                              (int16_t)win_u16(w, g + 10),
                              (int16_t)win_u16(w, g + 12)};
    }
    free(at);
    qsort(out, (size_t)have, sizeof(Glyph), cmp_glyph);
    *count = have;
    return out;
}

static int lit(const uint8_t* page, int pw, int ph, int x, int y) {
    if (x < 0 || y < 0 || x >= pw || y >= ph) return 0;
    return page[((size_t)y * pw + x) * 4 + 3] >= 128;
}

static int lowest_row(const uint8_t* page, int pw, int ph, int ox, int oy, const Glyph* g) {
    for (int y = g->h - 1; y >= 0; y--) {
        for (int x = 0; x < g->w; x++) {
            if (lit(page, pw, ph, ox + g->x + x, oy + g->y + y)) return y + 1;
        }
    }
    return g->h;
}

static int find_rects(const uint8_t* page, int pw, int ph, int ox, int oy, const Glyph* g, Rect** out) {
    Rect* r = NULL;
    int n = 0, cap = 0;
    for (int y = 0; y < g->h; y++) {
        for (int x = 0; x < g->w;) {
            if (!lit(page, pw, ph, ox + g->x + x, oy + g->y + y)) {
                x++;
                continue;
            }
            int start = x;
            while (x < g->w && lit(page, pw, ph, ox + g->x + x, oy + g->y + y)) x++;
            int merged = 0;
            for (int i = 0; i < n && !merged; i++) {
                if (r[i].y1 == y && r[i].x0 == start && r[i].x1 == x) {
                    r[i].y1 = y + 1;
                    merged = 1;
                }
            }
            if (merged) continue;
            if (n == cap) {
                cap = cap ? cap * 2 : 32;
                r = xrealloc(r, (size_t)cap * sizeof(Rect));
            }
            r[n++] = (Rect){start, x, y, y + 1};
        }
    }
    *out = r;
    return n;
}

static void make_shape(Shape* s, const Rect* r, int n, const Glyph* g, int baseline) {
    s->advance = g->shift * PIXEL;
    if (!n) return;
    s->x_min = s->y_min = 32767;
    s->x_max = s->y_max = -32768;
    int* xs = xmalloc((size_t)n * 4 * sizeof(int));
    int* ys = xmalloc((size_t)n * 4 * sizeof(int));
    for (int i = 0; i < n; i++) {
        int left = (g->offset + r[i].x0) * PIXEL, right = (g->offset + r[i].x1) * PIXEL;
        int top = (baseline - r[i].y0) * PIXEL, bottom = (baseline - r[i].y1) * PIXEL;
        int* x = xs + i * 4;
        int* y = ys + i * 4;
        x[0] = left, y[0] = bottom;
        x[1] = left, y[1] = top;
        x[2] = right, y[2] = top;
        x[3] = right, y[3] = bottom;
        if (left < s->x_min) s->x_min = left;
        if (right > s->x_max) s->x_max = right;
        if (bottom < s->y_min) s->y_min = bottom;
        if (top > s->y_max) s->y_max = top;
    }
    s->lsb = s->x_min;
    s->contours = n;
    s->points = n * 4;
    be16(&s->data, n);
    be16(&s->data, s->x_min);
    be16(&s->data, s->y_min);
    be16(&s->data, s->x_max);
    be16(&s->data, s->y_max);
    for (int i = 0; i < n; i++) be16(&s->data, i * 4 + 3);
    be16(&s->data, 0);
    for (int i = 0; i < n * 4; i++) buf_u8(&s->data, 1);
    for (int i = 0, last = 0; i < n * 4; i++) {
        be16(&s->data, xs[i] - last);
        last = xs[i];
    }
    for (int i = 0, last = 0; i < n * 4; i++) {
        be16(&s->data, ys[i] - last);
        last = ys[i];
    }
    while (s->data.len % 4) buf_u8(&s->data, 0);
    free(xs);
    free(ys);
}

static void table_head(Buf* b, int em, const Shape* bounds) {
    be32(b, 0x00010000);
    be32(b, 0x00010000);
    be32(b, 0);
    be32(b, 0x5F0F3CF5);
    be16(b, 0x000B);
    be16(b, em);
    be64(b, 0);
    be64(b, 0);
    be16(b, bounds->x_min);
    be16(b, bounds->y_min);
    be16(b, bounds->x_max);
    be16(b, bounds->y_max);
    be16(b, 0);
    be16(b, 8);
    be16(b, 2);
    be16(b, 1);
    be16(b, 0);
}

static void table_hhea(Buf* b, int ascent, int descent, int widest, const Shape* bounds, int glyphs) {
    be32(b, 0x00010000);
    be16(b, ascent);
    be16(b, -descent);
    be16(b, 0);
    be16(b, widest);
    be16(b, bounds->x_min);
    be16(b, 0);
    be16(b, bounds->x_max);
    be16(b, 1);
    be16(b, 0);
    be16(b, 0);
    for (int i = 0; i < 4; i++) be16(b, 0);
    be16(b, 0);
    be16(b, glyphs);
}

static void table_maxp(Buf* b, int glyphs, int points, int contours) {
    be32(b, 0x00010000);
    be16(b, glyphs);
    be16(b, points);
    be16(b, contours);
    be16(b, 0);
    be16(b, 0);
    be16(b, 2);
    for (int i = 0; i < 8; i++) be16(b, 0);
}

static void table_os2(Buf* b, int average, int em, int ascent, int descent, int first, int last) {
    be16(b, 4);
    be16(b, average);
    be16(b, 400);
    be16(b, 5);
    be16(b, 0);
    for (int i = 0; i < 4; i++) be16(b, em / 2);
    be16(b, 0);
    be16(b, em / 5);
    be16(b, em / 16);
    be16(b, em / 4);
    be16(b, 0);
    for (int i = 0; i < 10; i++) buf_u8(b, 0);
    be32(b, 1);
    be32(b, 0);
    be32(b, 0);
    be32(b, 0);
    buf_put(b, "NONE", 4);
    be16(b, 0x00C0);
    be16(b, first);
    be16(b, last);
    be16(b, ascent);
    be16(b, -descent);
    be16(b, 0);
    be16(b, ascent);
    be16(b, descent);
    be32(b, 1);
    be32(b, 0);
    be16(b, em / 2);
    be16(b, ascent);
    be16(b, 0);
    be16(b, 32);
    be16(b, 1);
}

static void table_cmap(Buf* b, const Glyph* g, int n) {
    int segments = 1;
    for (int i = 0; i < n; i++) {
        if (!i || g[i].ch != g[i - 1].ch + 1) segments++;
    }
    int* start = xmalloc((size_t)segments * sizeof(int));
    int* end = xmalloc((size_t)segments * sizeof(int));
    int* delta = xmalloc((size_t)segments * sizeof(int));
    int s = -1;
    for (int i = 0; i < n; i++) {
        if (!i || g[i].ch != g[i - 1].ch + 1) {
            s++;
            start[s] = g[i].ch;
            delta[s] = (i + 1) - g[i].ch;
        }
        end[s] = g[i].ch;
    }
    s++;
    start[s] = end[s] = 0xFFFF;
    delta[s] = 1;
    int pow = 1, log = 0;
    while (pow * 2 <= segments) {
        pow *= 2;
        log++;
    }
    be16(b, 0);
    be16(b, 1);
    be16(b, 3);
    be16(b, 1);
    be32(b, 12);
    be16(b, 4);
    be16(b, 16 + segments * 8);
    be16(b, 0);
    be16(b, segments * 2);
    be16(b, pow * 2);
    be16(b, log);
    be16(b, segments * 2 - pow * 2);
    for (int i = 0; i < segments; i++) be16(b, end[i]);
    be16(b, 0);
    for (int i = 0; i < segments; i++) be16(b, start[i]);
    for (int i = 0; i < segments; i++) be16(b, delta[i]);
    for (int i = 0; i < segments; i++) be16(b, 0);
    free(start);
    free(end);
    free(delta);
}

static void table_name(Buf* b, const char* family) {
    const char* value[] = {family, "Regular", family, family, family};
    const int id[] = {1, 2, 3, 4, 6};
    Buf strings = {0};
    be16(b, 0);
    be16(b, 5);
    be16(b, 6 + 5 * 12);
    for (int i = 0; i < 5; i++) {
        size_t at = strings.len;
        for (const char* c = value[i]; *c; c++) be16(&strings, (unsigned char)*c);
        be16(b, 3);
        be16(b, 1);
        be16(b, 0x409);
        be16(b, id[i]);
        be16(b, (int)(strings.len - at));
        be16(b, (int)at);
    }
    buf_put(b, strings.data, strings.len);
    buf_free(&strings);
}

static void table_post(Buf* b) {
    be32(b, 0x00030000);
    for (int i = 0; i < 7; i++) be32(b, 0);
}

static uint32_t checksum(const uint8_t* d, size_t n) {
    uint32_t sum = 0;
    for (size_t i = 0; i < n; i += 4) {
        uint32_t v = 0;
        for (int k = 0; k < 4; k++) v = (v << 8) | (i + k < n ? d[i + k] : 0);
        sum += v;
    }
    return sum;
}

static void assemble(Buf* out, const char tags[][5], Buf* tables, int count) {
    int pow = 1, log = 0;
    while (pow * 2 <= count) {
        pow *= 2;
        log++;
    }
    be32(out, 0x00010000);
    be16(out, count);
    be16(out, pow * 16);
    be16(out, log);
    be16(out, count * 16 - pow * 16);
    uint32_t at = 12 + (uint32_t)count * 16;
    uint32_t head_at = 0;
    for (int i = 0; i < count; i++) {
        buf_put(out, tags[i], 4);
        be32(out, checksum(tables[i].data, tables[i].len));
        be32(out, at);
        be32(out, (uint32_t)tables[i].len);
        if (!strcmp(tags[i], "head")) head_at = at;
        at += (uint32_t)((tables[i].len + 3) & ~(size_t)3);
    }
    for (int i = 0; i < count; i++) {
        buf_put(out, tables[i].data, tables[i].len);
        while (out->len % 4) buf_u8(out, 0);
    }
    uint32_t adjust = 0xB1B0AFBAu - checksum(out->data, out->len);
    for (int k = 0; k < 4; k++) out->data[head_at + 8 + (uint32_t)k] = (uint8_t)(adjust >> (24 - 8 * k));
}

int font_truetype(const Win* w, const char* name, const char* family, Buf* out) {
    uint32_t p = find_font(w, name);
    if (!p) return 0;
    uint32_t item = win_u32(w, p + 28);
    int ox = win_u16(w, item), oy = win_u16(w, item + 2);
    int page = (int16_t)win_u16(w, item + 20);
    if (page < 0 || page >= w->npages) return 0;
    int pw = 0, ph = 0;
    uint8_t* pixels = gm_texture_decode(w->data.data + w->pages[page].data_at, w->pages[page].size, &pw, &ph);
    int n = 0;
    Glyph* g = pixels ? load_glyphs(w, p, &n) : NULL;
    if (!n) {
        free(pixels);
        free(g);
        return 0;
    }
    int cell = 0, baseline = 0;
    for (int i = 0; i < n; i++) {
        if (g[i].h > cell) cell = g[i].h;
        if (g[i].ch == 'A') baseline = lowest_row(pixels, pw, ph, ox, oy, &g[i]);
    }
    if (!baseline) baseline = cell * 4 / 5;
    Shape* shapes = xcalloc((size_t)n + 1, sizeof(Shape));
    shapes[0].advance = cell / 2 * PIXEL;
    Shape bounds = {{0}, 0, 0, 0, 0, 0, 0, 0, 0};
    int widest = shapes[0].advance, points = 0, contours = 0;
    long total = shapes[0].advance;
    for (int i = 0; i < n; i++) {
        Rect* r = NULL;
        int count = find_rects(pixels, pw, ph, ox, oy, &g[i], &r);
        Shape* s = &shapes[i + 1];
        make_shape(s, r, count, &g[i], baseline);
        free(r);
        if (s->advance > widest) widest = s->advance;
        if (s->points > points) points = s->points;
        if (s->contours > contours) contours = s->contours;
        total += s->advance;
        if (!s->contours) continue;
        if (s->x_min < bounds.x_min) bounds.x_min = s->x_min;
        if (s->y_min < bounds.y_min) bounds.y_min = s->y_min;
        if (s->x_max > bounds.x_max) bounds.x_max = s->x_max;
        if (s->y_max > bounds.y_max) bounds.y_max = s->y_max;
    }
    int em = cell * PIXEL, ascent = baseline * PIXEL, descent = (cell - baseline) * PIXEL;
    static const char TAGS[][5] = {"OS/2", "cmap", "glyf", "head", "hhea", "hmtx", "loca", "maxp", "name", "post"};
    Buf t[10] = {{0}};
    table_os2(&t[0], (int)(total / (n + 1)), em, ascent, descent, g[0].ch, g[n - 1].ch);
    table_cmap(&t[1], g, n);
    for (int i = 0; i <= n; i++) {
        be32(&t[6], (uint32_t)t[2].len);
        buf_put(&t[2], shapes[i].data.data, shapes[i].data.len);
        be16(&t[5], shapes[i].advance);
        be16(&t[5], shapes[i].lsb);
    }
    be32(&t[6], (uint32_t)t[2].len);
    table_head(&t[3], em, &bounds);
    table_hhea(&t[4], ascent, descent, widest, &bounds, n + 1);
    table_maxp(&t[7], n + 1, points, contours);
    table_name(&t[8], family);
    table_post(&t[9]);
    assemble(out, TAGS, t, 10);
    for (int i = 0; i < 10; i++) buf_free(&t[i]);
    for (int i = 0; i <= n; i++) buf_free(&shapes[i].data);
    free(shapes);
    free(g);
    free(pixels);
    return 1;
}
