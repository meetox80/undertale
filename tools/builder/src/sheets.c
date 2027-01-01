#include "sheets.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "miniz.h"
#include "target.h"
#include "util.h"

static int pow2_at_least(int n, int min) {
    int p = min;
    while (p < n) p <<= 1;
    return p;
}

static int round_up(int v, int a) { return (v + a - 1) / a * a; }

static int cmp_box(const void* a, const void* b) {
    const Box* x = a;
    const Box* y = b;
    if (x->h != y->h) return y->h - x->h;
    if (x->w != y->w) return y->w - x->w;
    if (x->region != y->region) return x->region - y->region;
    return x->piece - y->piece;
}

static int find_region(Atlas* a, const WinItem* it) {
    for (int i = a->nregions - 1; i >= 0 && i >= a->nregions - 64; i--) {
        Region* r = &a->regions[i];
        if (r->page == it->page && r->sx == (int)it->sx && r->sy == (int)it->sy && r->w == (int)it->sw && r->h == (int)it->sh) return i;
    }
    return -1;
}

static int sheet_side(int used, int den) { return (den & (den - 1)) ? round_up(used > den ? used : den, den) : pow2_at_least(used, 16); }

void atlas_place(Atlas* a, Box* boxes, int nboxes, int page, int limit, int gutter, int align, int num) {
    qsort(boxes, (size_t)nboxes, sizeof(Box), cmp_box);
    int sheet = -1, cx = 0, cy = 0, shelf = 0, used_w = 0, used_h = 0;
    for (int i = 0; i <= nboxes; i++) {
        int bw = 0, bh = 0;
        if (i < nboxes) {
            bw = round_up(boxes[i].w + gutter * 2, align);
            bh = round_up(boxes[i].h + gutter * 2, align);
            if (sheet >= 0 && cx + bw > limit) {
                cx = 0;
                cy += shelf;
                shelf = 0;
            }
        }
        if (i == nboxes || sheet < 0 || cy + bh > limit) {
            if (sheet >= 0) {
                Sheet* s = &a->sheets[sheet];
                s->lw = sheet_side(used_w, a->den);
                s->lh = sheet_side(used_h, a->den);
            }
            if (i == nboxes) break;
            a->sheets = xrealloc(a->sheets, sizeof(Sheet) * (size_t)(a->nsheets + 1));
            memset(&a->sheets[a->nsheets], 0, sizeof(Sheet));
            a->sheets[a->nsheets].page = page;
            a->sheets[a->nsheets].num = num;
            sheet = a->nsheets++;
            cx = cy = shelf = used_w = used_h = 0;
        }
        Box* b = &boxes[i];
        int dx = cx + gutter, dy = cy + gutter;
        if (b->piece < 0) {
            Region* r = &a->regions[b->region];
            r->sheet = sheet;
            r->dx = dx;
            r->dy = dy;
        } else {
            Piece* p = &a->pieces[b->piece];
            p->sheet = sheet;
            p->dx = dx;
            p->dy = dy;
        }
        cx += bw;
        if (bh > shelf) shelf = bh;
        if (cx > used_w) used_w = cx;
        if (cy + shelf > used_h) used_h = cy + shelf;
    }
}

static void copy_box(uint8_t* dst, int dw, int dh, int top, const uint8_t* src, int sw, int sh, const Piece* p, int gutter) {
    int x0 = -gutter > -p->dx ? -gutter : -p->dx, x1 = p->w + gutter < dw - p->dx ? p->w + gutter : dw - p->dx;
    int y0 = -gutter > top - p->dy ? -gutter : top - p->dy, y1 = p->h + gutter < top + dh - p->dy ? p->h + gutter : top + dh - p->dy;
    for (int y = y0; y < y1; y++) {
        int fy = p->y + (y < 0 ? 0 : y >= p->h ? p->h - 1 : y);
        if (fy < 0) fy = 0;
        if (fy >= sh) fy = sh - 1;
        const uint8_t* from = src + (size_t)fy * sw * 4;
        uint8_t* to = dst + ((size_t)(p->dy + y - top) * dw + p->dx) * 4;
        for (int x = x0; x < x1; x++) {
            if (!x && p->x >= 0 && p->x + p->w <= sw && p->w < x1) {
                memcpy(to, from + (size_t)p->x * 4, (size_t)p->w * 4);
                x = p->w;
            }
            int fx = p->x + (x < 0 ? 0 : x >= p->w ? p->w - 1 : x);
            if (fx < 0) fx = 0;
            if (fx >= sw) fx = sw - 1;
            memcpy(to + (ptrdiff_t)x * 4, from + (size_t)fx * 4, 4);
        }
    }
}

static void halve(const uint8_t* px, int w, int h, uint8_t* out) {
    int ow = w / 2, oh = h / 2;
    for (int y = 0; y < oh; y++) {
        for (int x = 0; x < ow; x++) {
            int sum[4] = {0, 0, 0, 0};
            for (int k = 0; k < 4; k++) {
                const uint8_t* s = px + ((size_t)(y * 2 + (k >> 1)) * w + (size_t)(x * 2 + (k & 1))) * 4;
                int a = s[3];
                sum[0] += s[0] * a;
                sum[1] += s[1] * a;
                sum[2] += s[2] * a;
                sum[3] += a;
            }
            uint8_t* o = out + ((size_t)y * ow + x) * 4;
            memset(o, 0, 4);
            if (sum[3]) {
                o[0] = (uint8_t)((sum[0] + sum[3] / 2) / sum[3]);
                o[1] = (uint8_t)((sum[1] + sum[3] / 2) / sum[3]);
                o[2] = (uint8_t)((sum[2] + sum[3] / 2) / sum[3]);
            }
            o[3] = (uint8_t)((sum[3] + 2) / 4);
        }
    }
}

static int overlap(int i, int num, int o, int den) {
    int lo = i * num > o * den ? i * num : o * den;
    int hi = (i + 1) * num < (o + 1) * den ? (i + 1) * num : (o + 1) * den;
    return hi > lo ? hi - lo : 0;
}

static uint8_t* shrink(const uint8_t* px, int w, int h, int num, int den) {
    int ow = w * num / den, oh = h * num / den;
    uint8_t* out = xcalloc((size_t)ow * oh, 4);
    for (int oy = 0; oy < oh; oy++) {
        int y0 = oy * den / num, y1 = ((oy + 1) * den - 1) / num;
        for (int ox = 0; ox < ow; ox++) {
            int x0 = ox * den / num, x1 = ((ox + 1) * den - 1) / num;
            double sw = 0, sa = 0, sc[3] = {0, 0, 0};
            for (int y = y0; y <= y1 && y < h; y++) {
                int wy = overlap(y, num, oy, den);
                for (int x = x0; x <= x1 && x < w; x++) {
                    double wt = (double)wy * overlap(x, num, ox, den);
                    const uint8_t* s = px + ((size_t)y * w + x) * 4;
                    double wa = wt * s[3];
                    sw += wt;
                    sa += wa;
                    sc[0] += wa * s[0];
                    sc[1] += wa * s[1];
                    sc[2] += wa * s[2];
                }
            }
            uint8_t* o = out + ((size_t)oy * ow + ox) * 4;
            if (sa > 0) {
                for (int c = 0; c < 3; c++) o[c] = (uint8_t)lrint(sc[c] / sa);
            }
            o[3] = sw > 0 ? (uint8_t)lrint(sa / sw) : 0;
        }
    }
    return out;
}

static int morton8(int x, int y) {
    int r = 0;
    for (int i = 0; i < 3; i++) r |= ((x >> i) & 1) << (2 * i) | ((y >> i) & 1) << (2 * i + 1);
    return r;
}

static void put_texel(uint8_t* raw, int stride, int rows, int c, int r, const uint8_t* s) {
    switch (g_target->layout) {
        case TEX_PSP: {
            size_t bw = (size_t)stride * 4, col = (size_t)c * 4;
            uint8_t* d = raw + (((size_t)r / 8 * (bw / 16) + col / 16) * 8 + (size_t)r % 8) * 16 + col % 16;
            memcpy(d, s, 4);
            break;
        }
        case TEX_PICA: {
            int row = rows - 1 - r;
            uint8_t* d = raw + (((size_t)(row >> 3) * (size_t)(stride >> 3) + (size_t)(c >> 3)) * 64 + (size_t)morton8(c & 7, row & 7)) * 4;
            d[0] = s[3];
            d[1] = s[2];
            d[2] = s[1];
            d[3] = s[0];
            break;
        }
        case TEX_GX: {
            uint8_t* tile = raw + ((size_t)(r >> 2) * (size_t)(stride >> 2) + (size_t)(c >> 2)) * 64;
            size_t at = (size_t)((r & 3) * 4 + (c & 3)) * 2;
            tile[at] = s[3];
            tile[at + 1] = s[0];
            tile[32 + at] = s[1];
            tile[32 + at + 1] = s[2];
            break;
        }
        case TEX_ARGB: {
            uint8_t* d = raw + ((size_t)r * stride + c) * 4;
            d[0] = s[3];
            d[1] = s[0];
            d[2] = s[1];
            d[3] = s[2];
            break;
        }
        case TEX_GS: {
            uint8_t* d = raw + ((size_t)r * stride + c) * 4;
            d[0] = s[0];
            d[1] = s[1];
            d[2] = s[2];
            d[3] = (uint8_t)((s[3] * 128 + 127) / 255);
            break;
        }
        default: memcpy(raw + ((size_t)r * stride + c) * 4, s, 4); break;
    }
}

#define FEW_COLORS 256
#define COLOR_SLOTS 16384

typedef struct {
    uint32_t* colors;
    int count, limit;
    int16_t slot[COLOR_SLOTS];
} ColorSet;

static int color_index(ColorSet* set, uint32_t c) {
    uint32_t at = (c ^ c >> 15) * 2654435761u >> 18;
    while (set->slot[at] >= 0) {
        if (set->colors[set->slot[at]] == c) return set->slot[at];
        at = (at + 1) & (COLOR_SLOTS - 1);
    }
    if (set->count == set->limit) return -1;
    set->colors[set->count] = c;
    set->slot[at] = (int16_t)set->count;
    return set->count++;
}

#define BAND 8

typedef struct {
    const uint8_t* src;
    int pw, ph;
    Piece* boxes;
    int nboxes;
    int lw;
    int gutter;
    uint8_t* wide;
} Painter;

static int atlas_gutter(const Atlas* a) { return a->scale < 1 ? (a->den > 2 ? a->den : 2) : 1; }

static void add_box(Painter* p, int* cap, const Region* rg, const Piece* piece) {
    if (p->nboxes == *cap) {
        *cap = *cap ? *cap * 2 : 64;
        p->boxes = xrealloc(p->boxes, sizeof(Piece) * (size_t)*cap);
    }
    Piece* b = &p->boxes[p->nboxes++];
    *b = *piece;
    b->x += rg->sx;
    b->y += rg->sy;
}

static void painter_open(Painter* p, const Atlas* a, int si, const uint8_t* src, int pw, int ph) {
    memset(p, 0, sizeof *p);
    p->src = src;
    p->pw = pw;
    p->ph = ph;
    p->lw = a->sheets[si].lw;
    p->gutter = atlas_gutter(a);
    int cap = 0;
    for (int r = 0; r < a->nregions; r++) {
        const Region* rg = &a->regions[r];
        if (rg->page != a->sheets[si].page) continue;
        if (rg->split < 0) {
            Piece whole = {0, 0, rg->w, rg->h, rg->sheet, rg->dx, rg->dy};
            if (rg->sheet == si) add_box(p, &cap, rg, &whole);
            continue;
        }
        for (int k = 0; k < rg->npieces; k++) {
            if (a->pieces[rg->first_piece + k].sheet == si) add_box(p, &cap, rg, &a->pieces[rg->first_piece + k]);
        }
    }
}

static void painter_close(Painter* p) {
    free(p->boxes);
    free(p->wide);
}

static void paint_full(const Painter* p, int top, int rows, uint8_t* out) {
    memset(out, 0, (size_t)p->lw * (size_t)rows * 4);
    for (int i = 0; i < p->nboxes; i++) {
        const Piece* b = &p->boxes[i];
        if (b->dy - p->gutter < top + rows && b->dy + b->h + p->gutter > top) copy_box(out, p->lw, rows, top, p->src, p->pw, p->ph, b, p->gutter);
    }
}

static void paint(const Painter* p, int top, int rows, uint8_t* out) {
    if (!p->wide) {
        paint_full(p, top, rows, out);
        return;
    }
    paint_full(p, top * 2, rows * 2, p->wide);
    halve(p->wide, p->lw, rows * 2, out);
}

static uint16_t* try_palette(Sheet* s, const Painter* p, uint8_t* band, int limit) {
    ColorSet* set = xmalloc(sizeof *set);
    memset(set->slot, 0xFF, sizeof set->slot);
    set->colors = xcalloc((size_t)limit, 4);
    set->count = 0;
    set->limit = limit;
    uint16_t* idx = xmalloc((size_t)s->w * s->h * sizeof *idx);
    int last = -1;
    uint32_t last_c = 0;
    for (int y = 0; y < s->h; y += BAND) {
        int rows = s->h - y < BAND ? s->h - y : BAND;
        paint(p, y, rows, band);
        for (size_t i = 0; i < (size_t)s->w * (size_t)rows; i++) {
            const uint8_t* q = band + i * 4;
            uint32_t c = q[3] ? ((uint32_t)q[0] | ((uint32_t)q[1] << 8) | ((uint32_t)q[2] << 16) | ((uint32_t)q[3] << 24)) : 0;
            int k = (last >= 0 && c == last_c) ? last : color_index(set, c);
            if (k < 0) {
                free(set->colors);
                free(set);
                free(idx);
                return NULL;
            }
            last = k;
            last_c = c;
            idx[(size_t)y * s->w + i] = (uint16_t)k;
        }
    }
    s->palette = set->colors;
    s->ncolors = set->count <= FEW_COLORS ? FEW_COLORS : limit;
    free(set);
    return idx;
}

#define NDS_ALPHA_CUT 102
#define NDS_FINE_SIDE 256

typedef struct {
    uint16_t color;
    uint32_t count;
} Swatch;

typedef struct {
    int first, n;
} Bin;

static int chan(uint16_t c, int k) { return (c >> (5 * k)) & 31; }

static int cmp_on(const void* a, const void* b, int k) {
    uint16_t x = ((const Swatch*)a)->color, y = ((const Swatch*)b)->color;
    int d = chan(x, k) - chan(y, k);
    return d ? d : (int)x - (int)y;
}

static int cmp_red(const void* a, const void* b) { return cmp_on(a, b, 0); }

static int cmp_green(const void* a, const void* b) { return cmp_on(a, b, 1); }

static int cmp_blue(const void* a, const void* b) { return cmp_on(a, b, 2); }

static int (*const CMP_CHAN[3])(const void*, const void*) = {cmp_red, cmp_green, cmp_blue};

static int bin_range(const Swatch* sw, const Bin* b, int* axis) {
    int best = -1;
    for (int k = 0; k < 3; k++) {
        int lo = 31, hi = 0;
        for (int i = b->first; i < b->first + b->n; i++) {
            int v = chan(sw[i].color, k);
            if (v < lo) lo = v;
            if (v > hi) hi = v;
        }
        if (hi - lo > best) {
            best = hi - lo;
            *axis = k;
        }
    }
    return best;
}

static int median_cut(Swatch* sw, int n, uint16_t* pal, int want) {
    Bin bins[256];
    int nb = 1;
    bins[0] = (Bin){0, n};
    while (nb < want) {
        int pick = -1, axis = 0;
        double score = 0;
        for (int i = 0; i < nb; i++) {
            if (bins[i].n < 2) continue;
            int ax = 0;
            int range = bin_range(sw, &bins[i], &ax);
            double pop = 0;
            for (int k = bins[i].first; k < bins[i].first + bins[i].n; k++) pop += sw[k].count;
            double sc = range * sqrt(pop);
            if (range > 0 && sc > score) {
                score = sc;
                pick = i;
                axis = ax;
            }
        }
        if (pick < 0) break;
        Bin* b = &bins[pick];
        qsort(sw + b->first, (size_t)b->n, sizeof(Swatch), CMP_CHAN[axis]);
        double total = 0, run = 0;
        for (int k = b->first; k < b->first + b->n; k++) total += sw[k].count;
        int cut = b->first + 1;
        for (int k = b->first; k < b->first + b->n - 1; k++) {
            run += sw[k].count;
            cut = k + 1;
            if (run * 2 >= total) break;
        }
        bins[nb++] = (Bin){cut, b->first + b->n - cut};
        b->n = cut - b->first;
    }
    for (int i = 0; i < nb; i++) {
        double sum[3] = {0, 0, 0}, total = 0;
        for (int k = bins[i].first; k < bins[i].first + bins[i].n; k++) {
            for (int c = 0; c < 3; c++) sum[c] += chan(sw[k].color, c) * (double)sw[k].count;
            total += sw[k].count;
        }
        uint16_t c = 0;
        for (int ch = 0; ch < 3; ch++) c |= (uint16_t)((int)lrint(sum[ch] / total) << (5 * ch));
        pal[i] = c;
    }
    return nb;
}

static uint32_t expand555(uint16_t c) {
    uint32_t out = 0xFF000000u;
    for (int k = 0; k < 3; k++) {
        uint32_t v = (uint32_t)chan(c, k);
        out |= ((v << 3) | (v >> 2)) << (8 * k);
    }
    return out;
}

static void encode_nds(Sheet* s, const uint8_t* px) {
    size_t n = (size_t)s->w * s->h;
    uint16_t* c15 = xmalloc(n * sizeof(uint16_t));
    uint32_t* counts = xcalloc(32768, sizeof(uint32_t));
    for (size_t i = 0; i < n; i++) {
        const uint8_t* p = px + i * 4;
        if (p[3] < NDS_ALPHA_CUT) {
            c15[i] = 0xFFFF;
            continue;
        }
        uint16_t c = 0;
        for (int k = 0; k < 3; k++) c |= (uint16_t)(((p[k] * 31 + 127) / 255) << (5 * k));
        c15[i] = c;
        counts[c]++;
    }
    int unique = 0;
    for (int c = 0; c < 32768; c++) unique += counts[c] != 0;
    Swatch* sw = xmalloc((size_t)(unique ? unique : 1) * sizeof(Swatch));
    int k = 0;
    for (int c = 0; c < 32768; c++) {
        if (counts[c]) sw[k++] = (Swatch){(uint16_t)c, counts[c]};
    }
    uint16_t pal[255];
    int npal;
    if (unique <= 255) {
        for (int i = 0; i < unique; i++) pal[i] = sw[i].color;
        npal = unique;
    } else {
        npal = median_cut(sw, unique, pal, 255);
    }
    uint8_t* map = xcalloc(32768, 1);
    for (int c = 0; c < 32768; c++) {
        if (!counts[c]) continue;
        int best = 0, gap = 1 << 30;
        for (int i = 0; i < npal; i++) {
            int d = 0;
            for (int ch = 0; ch < 3; ch++) {
                int e = chan((uint16_t)c, ch) - chan(pal[i], ch);
                d += e * e;
            }
            if (d < gap) {
                gap = d;
                best = i;
            }
        }
        map[c] = (uint8_t)(best + 1);
    }
    s->palette = xcalloc(FEW_COLORS, 4);
    s->ncolors = FEW_COLORS;
    for (int i = 0; i < 255; i++) s->palette[i + 1] = i < npal ? expand555(pal[i]) : 0;
    s->format = 4;
    s->stride = pow2_at_least(s->w, 8);
    s->rows = pow2_at_least(s->h, 8);
    size_t raw_len = (size_t)s->stride * s->rows;
    uint8_t* raw = xcalloc(raw_len, 1);
    for (int r = 0; r < s->h; r++) {
        for (int c = 0; c < s->w; c++) {
            uint16_t v = c15[(size_t)r * s->w + c];
            raw[(size_t)r * s->stride + c] = v == 0xFFFF ? 0 : map[v];
        }
    }
    free(map);
    free(sw);
    free(counts);
    free(c15);
    mz_ulong cap = mz_compressBound((mz_ulong)raw_len);
    buf_reserve(&s->data, cap);
    mz_ulong clen = cap;
    if (mz_compress2(s->data.data, &clen, raw, (mz_ulong)raw_len, 6) != MZ_OK) fatal("texture compression failed");
    s->data.len = clen;
    s->raw_len = (uint32_t)raw_len;
    free(raw);
}

static void squash(mz_stream* z, Buf* out, const uint8_t* p, size_t n, int flush) {
    z->next_in = p;
    z->avail_in = (unsigned)n;
    int st = MZ_OK;
    do {
        buf_reserve(out, 1 << 15);
        unsigned room = (unsigned)(out->cap - out->len);
        z->next_out = out->data + out->len;
        z->avail_out = room;
        st = mz_deflate(z, flush);
        out->len += room - z->avail_out;
        if (st != MZ_OK && st != MZ_STREAM_END) fatal("texture compression failed");
    } while (flush == MZ_FINISH ? st != MZ_STREAM_END : z->avail_in > 0);
}

static void pack_indexed(Sheet* s, const uint16_t* idx, mz_stream* z) {
    const int gx = g_target->layout == TEX_GX, bytes = s->ncolors > FEW_COLORS ? 2 : 1;
    const int tw = gx ? 8 / bytes : 16, th = gx ? 4 : 8;
    s->format = bytes == 2 ? 5 : 4;
    s->stride = round_up(s->w, tw);
    s->rows = round_up(s->h, th);
    s->raw_len = (uint32_t)s->stride * (uint32_t)s->rows * (uint32_t)bytes;
    uint8_t* raw = xcalloc(s->raw_len, 1);
    for (int r = 0; r < s->rows; r++) {
        if (r >= s->h && !gx) break;
        for (int c = 0; c < s->stride; c++) {
            if (c >= s->w && !gx) break;
            uint16_t v = idx[(size_t)(r < s->h ? r : s->h - 1) * s->w + (c < s->w ? c : s->w - 1)];
            uint8_t* d = raw + (((size_t)(r / th) * (size_t)(s->stride / tw) + (size_t)(c / tw)) * (size_t)th + (size_t)(r % th)) * (size_t)(tw * bytes) + (size_t)(c % tw * bytes);
            if (bytes == 2) *d++ = (uint8_t)(v >> 8);
            *d = (uint8_t)v;
        }
    }
    squash(z, &s->data, raw, s->raw_len, MZ_FINISH);
    free(raw);
}

static void pack_texels(Sheet* s, const Painter* p, uint8_t* band, mz_stream* z) {
    s->format = 0;
    switch (g_target->layout) {
        case TEX_PSP:
            s->stride = round_up(s->w, 4);
            s->rows = round_up(s->h, 8);
            break;
        case TEX_PICA:
            s->stride = pow2_at_least(s->w, 8);
            s->rows = pow2_at_least(s->h, 8);
            break;
        case TEX_GX:
            s->stride = round_up(s->w, 4);
            s->rows = round_up(s->h, 4);
            break;
        default:
            s->stride = s->w;
            s->rows = s->h;
            break;
    }
    s->raw_len = (uint32_t)s->stride * (uint32_t)s->rows * 4;
    uint8_t* raw = xmalloc((size_t)s->stride * BAND * 4);
    for (int y = 0; y < s->rows; y += BAND) {
        int rows = s->rows - y < BAND ? s->rows - y : BAND;
        int top = g_target->layout == TEX_PICA ? s->rows - y - rows : y;
        int first = top < s->h ? top : s->h - 1, last = top + rows < s->h ? top + rows : s->h;
        paint(p, first, last - first, band);
        for (int r = 0; r < rows; r++) {
            int sy = (top + r < s->h ? top + r : s->h - 1) - first;
            for (int c = 0; c < s->stride; c++) {
                int sx = c < s->w ? c : s->w - 1;
                put_texel(raw, s->stride, rows, c, r, band + ((size_t)sy * s->w + sx) * 4);
            }
        }
        squash(z, &s->data, raw, (size_t)s->stride * (size_t)rows * 4, y + rows < s->rows ? MZ_NO_FLUSH : MZ_FINISH);
    }
    free(raw);
}

static void encode(Sheet* s, Painter* p, int den) {
    int half = s->num == 1 && den == 2;
    if (s->num < den && !half) fatal("textures can't be scaled by %d/%d for this console", s->num, den);
    s->w = half ? s->lw / 2 : s->lw;
    s->h = half ? s->lh / 2 : s->lh;
    if (half) p->wide = xmalloc((size_t)s->lw * BAND * 2 * 4);
    uint8_t* band = xmalloc((size_t)s->w * BAND * 4);
    uint16_t* idx = g_target->palette ? try_palette(s, p, band, g_target->palette) : NULL;
    mz_stream z;
    memset(&z, 0, sizeof z);
    if (mz_deflateInit(&z, 6) != MZ_OK) fatal("out of memory while compressing textures");
    if (idx) pack_indexed(s, idx, &z);
    else pack_texels(s, p, band, &z);
    mz_deflateEnd(&z);
    free(idx);
    free(band);
}

typedef struct {
    const Win* w;
    Atlas* a;
    SheetSink sink;
    void* ctx;
    Mutex* lock;
    uint8_t* ready;
    int next;
} Job;

static uint32_t font_glyphs(const Win* w, uint32_t p) {
    for (uint32_t q = p + 40; q <= p + 56; q += 4) {
        uint32_t n = win_u32(w, q);
        if (!n || n > 0xFFFF || q + 4 + (uint64_t)n * 4 > w->size) continue;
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

static int scaled(int num, int den, int v) { return (int)floor((double)v * num / den + 0.5); }

static void squeeze_columns(const uint32_t* in, int w, int ih, uint32_t* out, int oh, int num, int den) {
    for (int x = 0; x < w; x++) {
        int i = 0;
        while (i < ih) {
            uint32_t c = in[(size_t)i * w + x];
            if (!c) {
                i++;
                continue;
            }
            int a = i;
            while (i < ih && in[(size_t)i * w + x]) i++;
            int o0 = scaled(num, den, a), o1 = scaled(num, den, i);
            if (o1 <= o0) o1 = o0 + 1;
            if (o1 > oh) o1 = oh;
            if (o0 >= oh) o0 = oh - 1;
            for (int o = o0; o < o1; o++) out[(size_t)o * w + x] = c;
        }
    }
}

static int stroke_width(const uint32_t* g, int w, int h) {
    int least = w / 3 > 1 ? w / 3 : 1;
    for (int y = 0; y < h; y++) {
        int run = 0;
        for (int x = 0; x <= w; x++) {
            if (x < w && g[(size_t)y * w + x]) {
                run++;
                continue;
            }
            if (run && run < least) least = run;
            run = 0;
        }
    }
    return least;
}

static void thin_row(const uint32_t* in, int iw, uint32_t* out, int ow, int num, int den, int stroke) {
    int tw = iw * num / den;
    if (tw < 1) tw = 1;
    if (tw > ow) tw = ow;
    int end = -1;
    for (int a = 0; a < iw;) {
        if (!in[a]) {
            a++;
            continue;
        }
        int b = a;
        while (b < iw && in[b]) b++;
        int thin = b - a <= (stroke > 2 ? stroke : 2);
        int at = (thin ? a + b : a * 2 + stroke) * tw / (2 * iw);
        int stop = thin ? at + 1 : (b * 2 - stroke) * tw / (2 * iw) + 1;
        if (at <= end) at = end + 1;
        if (at >= tw) at = tw - 1;
        if (stop <= at) stop = at + 1;
        if (stop > tw) stop = tw;
        for (int k = at; k < stop; k++) out[k] = in[a + (k - at) * (b - a) / (stop - at)];
        end = stop - 1;
        a = b;
    }
}

static void refit_glyph(int num, int den, uint8_t* px, int sw, int sh, const uint8_t* src, int pw, int ph, int gx, int gy, int gw, int gh, int cx, int cy, int cw, int ch, int ox, int oy) {
    int ow = scaled(num, den, gw), oh = scaled(num, den, gh);
    if (ow <= 0 || oh <= 0) return;
    uint32_t* g = xcalloc((size_t)gw * gh, 4);
    for (int y = 0; y < gh; y++) {
        for (int x = 0; x < gw; x++) {
            int qx = gx + x, qy = gy + y;
            if (qx < 0 || qy < 0 || qx >= pw || qy >= ph) continue;
            const uint8_t* q = src + ((size_t)qy * pw + qx) * 4;
            if (q[3] >= 128) g[(size_t)y * gw + x] = 0xFF000000u | q[0] | ((uint32_t)q[1] << 8) | ((uint32_t)q[2] << 16);
        }
    }
    uint32_t* h = xcalloc((size_t)ow * gh, 4);
    int stroke = stroke_width(g, gw, gh);
    for (int y = 0; y < gh; y++) thin_row(g + (size_t)y * gw, gw, h + (size_t)y * ow, ow, num, den, stroke);
    uint32_t* m = xcalloc((size_t)ow * oh, 4);
    squeeze_columns(h, ow, gh, m, oh, num, den);
    for (int y = 0; y < ch && cy + y < oh; y++) {
        for (int x = 0; x < cw && cx + x < ow; x++) {
            int tx = ox + x, ty = oy + y;
            if (tx < 0 || ty < 0 || tx >= sw || ty >= sh) continue;
            uint8_t* o = px + ((size_t)ty * sw + tx) * 4;
            uint32_t v = m[(size_t)(cy + y) * ow + cx + x];
            o[0] = (uint8_t)v;
            o[1] = (uint8_t)(v >> 8);
            o[2] = (uint8_t)(v >> 16);
            o[3] = (uint8_t)(v >> 24);
        }
    }
    free(g);
    free(h);
    free(m);
}

static void refit_glyphs(const Win* w, const Atlas* a, int si, uint8_t* px, const uint8_t* src, int pw, int ph) {
    const Sheet* s = &a->sheets[si];
    int num = s->num, den = a->den;
    const WinChunk* fc = win_chunk(w, "FONT");
    if (!fc) return;
    uint32_t n;
    uint32_t* fonts = win_list(w, fc->at, &n);
    for (uint32_t i = 0; i < n; i++) {
        uint32_t p = fonts[i];
        uint32_t item = win_u32(w, p + 28);
        int r = -1, it = -1;
        for (int t = 0; t < w->nitems; t++) {
            if (w->items[t].at == item) {
                it = t;
                r = a->item_region[t];
                break;
            }
        }
        if (r < 0) continue;
        const Region* rg = &a->regions[r];
        const WinItem* wi = &w->items[it];
        int parts = rg->split < 0 ? 1 : rg->npieces;
        uint32_t gc;
        uint32_t* glyphs = win_list(w, font_glyphs(w, p), &gc);
        for (int k = 0; k < parts; k++) {
            Piece part = {0, 0, rg->w, rg->h, rg->sheet, rg->dx, rg->dy};
            if (rg->split >= 0) part = a->pieces[rg->first_piece + k];
            if (part.sheet != si) continue;
            for (int y = scaled(num, den, part.dy); y < scaled(num, den, part.dy + part.h) && y < s->h; y++) {
                for (int x = scaled(num, den, part.dx); x < scaled(num, den, part.dx + part.w) && x < s->w; x++) memset(px + ((size_t)y * s->w + x) * 4, 0, 4);
            }
            for (uint32_t g = 0; g < gc; g++) {
                uint32_t q = glyphs[g];
                int gx = win_u16(w, q + 2), gy = win_u16(w, q + 4), gw = win_u16(w, q + 6), gh = win_u16(w, q + 8);
                int x0 = gx > part.x ? gx : part.x, y0 = gy > part.y ? gy : part.y;
                int x1 = gx + gw < part.x + part.w ? gx + gw : part.x + part.w;
                int y1 = gy + gh < part.y + part.h ? gy + gh : part.y + part.h;
                if (x1 <= x0 || y1 <= y0) continue;
                refit_glyph(num, den, px, s->w, s->h, src, pw, ph, (int)wi->sx + gx, (int)wi->sy + gy, gw, gh, scaled(num, den, x0 - gx), scaled(num, den, y0 - gy),
                            scaled(num, den, x1 - x0), scaled(num, den, y1 - y0), scaled(num, den, part.dx + x0 - part.x), scaled(num, den, part.dy + y0 - part.y));
            }
        }
        free(glyphs);
    }
    free(fonts);
}

static int font_is_fine(const Win* w, uint32_t p, const WinItem* wi, const uint8_t* src, int pw, int ph) {
    uint32_t gc;
    uint32_t* glyphs = win_list(w, font_glyphs(w, p), &gc);
    long runs = 0, odd = 0;
    for (uint32_t g = 0; g < gc; g++) {
        uint32_t q = glyphs[g];
        int ch = win_u16(w, q), gx = win_u16(w, q + 2), gy = win_u16(w, q + 4), gw = win_u16(w, q + 6), gh = win_u16(w, q + 8);
        if (ch < 33 || ch > 126) continue;
        for (int vertical = 0; vertical < 2; vertical++) {
            int lines = vertical ? gw : gh, len = vertical ? gh : gw;
            for (int l = 0; l < lines; l++) {
                int n = 0;
                for (int i = 0; i <= len; i++) {
                    int x = (int)wi->sx + gx + (vertical ? l : i), y = (int)wi->sy + gy + (vertical ? i : l);
                    if (i < len && x < pw && y < ph && src[((size_t)y * pw + x) * 4 + 3] >= 128) {
                        n++;
                    } else if (n) {
                        runs++;
                        odd += n & 1;
                        n = 0;
                    }
                }
            }
        }
    }
    free(glyphs);
    return odd * 10 > runs;
}

static void mark_fine_fonts(const Win* w, Atlas* a) {
    const WinChunk* fc = win_chunk(w, "FONT");
    if (!fc) return;
    uint32_t n;
    uint32_t* fonts = win_list(w, fc->at, &n);
    uint8_t* src = NULL;
    int page = -1, pw = 0, ph = 0;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t item = win_u32(w, fonts[i] + 28);
        for (int t = 0; t < w->nitems; t++) {
            if (w->items[t].at != item || a->item_region[t] < 0) continue;
            const WinItem* wi = &w->items[t];
            if (wi->page != page) {
                free(src);
                page = wi->page;
                src = win_texture(w, page, &pw, &ph);
                if (!src) fatal("can't decode texture page %d", page);
            }
            if (font_is_fine(w, fonts[i], wi, src, pw, ph)) a->regions[a->item_region[t]].fine = 1;
            break;
        }
    }
    free(src);
    free(fonts);
}

static void mark_font_regions(const Win* w, Atlas* a) {
    const WinChunk* fc = win_chunk(w, "FONT");
    if (!fc) return;
    uint32_t n;
    uint32_t* fonts = win_list(w, fc->at, &n);
    for (uint32_t i = 0; i < n; i++) {
        uint32_t item = win_u32(w, fonts[i] + 28);
        for (int t = 0; t < w->nitems; t++) {
            if (w->items[t].at != item || a->item_region[t] < 0) continue;
            a->regions[a->item_region[t]].pinned = 1;
            break;
        }
    }
    free(fonts);
}

static void mark_fine_sprites(Atlas* a) {
    for (int r = 0; r < a->nregions; r++) {
        if (a->regions[r].w <= NDS_FINE_SIDE && a->regions[r].h <= NDS_FINE_SIDE) a->regions[r].fine = 1;
    }
}

static uint8_t* resample(const Atlas* a, Sheet* s, uint8_t* px) {
    if (s->num == 1 && a->den == 2) {
        s->w = s->lw / 2;
        s->h = s->lh / 2;
        uint8_t* half = xmalloc((size_t)s->w * s->h * 4);
        halve(px, s->lw, s->lh, half);
        free(px);
        return half;
    }
    if (s->num < a->den) {
        uint8_t* small = shrink(px, s->lw, s->lh, s->num, a->den);
        free(px);
        s->w = s->lw * s->num / a->den;
        s->h = s->lh * s->num / a->den;
        return small;
    }
    s->w = s->lw;
    s->h = s->lh;
    return px;
}

static void blit_job(void* ctx, int page) {
    Job* j = ctx;
    const Win* w = j->w;
    Atlas* a = j->a;
    int used = 0;
    for (int r = 0; r < a->nregions && !used; r++) used = a->regions[r].clustered && a->regions[r].page == page;
    if (!used) return;
    int pw, ph;
    uint8_t* src = win_texture(w, page, &pw, &ph);
    if (!src) fatal("can't decode texture page %d", page);
    int gutter = atlas_gutter(a);
    for (int r = 0; r < a->nregions; r++) {
        Region* rg = &a->regions[r];
        if (!rg->clustered || rg->page != page) continue;
        Piece whole = {0, 0, rg->w, rg->h, rg->sheet, rg->dx, rg->dy};
        for (int k = 0; k < (rg->split < 0 ? 1 : rg->npieces); k++) {
            Piece p = rg->split < 0 ? whole : a->pieces[rg->first_piece + k];
            Sheet* s = &a->sheets[p.sheet];
            p.x += rg->sx;
            p.y += rg->sy;
            copy_box(s->work, s->lw, s->lh, 0, src, pw, ph, &p, gutter);
        }
    }
    free(src);
}

static void encode_job(void* ctx, int si) {
    Job* j = ctx;
    Sheet* s = &j->a->sheets[si];
    if (!s->work) return;
    uint8_t* px = resample(j->a, s, s->work);
    s->work = NULL;
    encode_nds(s, px);
    free(px);
}

static void encode_page(const Win* w, Atlas* a, int page) {
    int first = 0;
    while (first < a->nsheets && a->sheets[first].page != page) first++;
    if (first == a->nsheets) return;
    int pw, ph;
    uint8_t* src = win_texture(w, page, &pw, &ph);
    if (!src) fatal("can't decode texture page %d", page);
    for (int si = first; si < a->nsheets && a->sheets[si].page == page; si++) {
        Sheet* s = &a->sheets[si];
        Painter p;
        painter_open(&p, a, si, src, pw, ph);
        if (g_target->layout == TEX_NDS) {
            uint8_t* px = xmalloc((size_t)s->lw * s->lh * 4);
            paint_full(&p, 0, s->lh, px);
            px = resample(a, s, px);
            if (s->num < a->den) refit_glyphs(w, a, si, px, src, pw, ph);
            encode_nds(s, px);
            free(px);
        } else {
            encode(s, &p, a->den);
        }
        painter_close(&p);
    }
    free(src);
}

static void page_job(void* ctx, int page) {
    Job* j = ctx;
    encode_page(j->w, j->a, page);
    if (!j->sink) return;
    mutex_lock(j->lock);
    j->ready[page] = 1;
    for (; j->next < j->w->npages && j->ready[j->next]; j->next++) {
        for (int i = 0; i < j->a->nsheets; i++) {
            if (j->a->sheets[i].page != j->next) continue;
            j->sink(j->ctx, i, &j->a->sheets[i]);
            buf_free(&j->a->sheets[i].data);
            free(j->a->sheets[i].palette);
            j->a->sheets[i].palette = NULL;
        }
    }
    mutex_unlock(j->lock);
}

void atlas_stream(const Win* w, Atlas* a, int jobs, SheetSink sink, void* ctx) {
    Job j = {w, a, sink, ctx, mutex_new(), xcalloc((size_t)(w->npages ? w->npages : 1), 1), 0};
    run_jobs(page_job, &j, w->npages, jobs);
    free(j.ready);
    mutex_free(j.lock);
}

int atlas_build(const Win* w, double scale, Atlas* a, int jobs, const Usage* usage) {
    memset(a, 0, sizeof *a);
    a->scale = scale;
    a->num = 0;
    for (int d = 1; d <= 64 && !a->num; d++) {
        double n = scale * d;
        if (fabs(n - floor(n + 0.5)) < 1e-6) {
            a->num = (int)floor(n + 0.5);
            a->den = d;
        }
    }
    if (!a->num) fatal("texture scale %.4f isn't a simple fraction", scale);
    a->item_region = xcalloc((size_t)(w->nitems ? w->nitems : 1), sizeof(int));
    for (int i = 0; i < w->nitems; i++) {
        const WinItem* it = &w->items[i];
        if (it->page < 0 || it->page >= w->npages || !it->sw || !it->sh) {
            a->item_region[i] = -1;
            continue;
        }
        int r = find_region(a, it);
        if (r < 0) {
            a->regions = xrealloc(a->regions, sizeof(Region) * (size_t)(a->nregions + 1));
            Region* rg = &a->regions[a->nregions];
            memset(rg, 0, sizeof *rg);
            rg->page = it->page;
            rg->sx = (int)it->sx;
            rg->sy = (int)it->sy;
            rg->w = (int)it->sw;
            rg->h = (int)it->sh;
            rg->split = -1;
            r = a->nregions++;
        }
        a->item_region[i] = r;
    }
    if (g_target->layout == TEX_NDS && a->num * 2 <= a->den) {
        mark_fine_fonts(w, a);
        mark_fine_sprites(a);
    }
    int grouped = 0;
    if (usage && g_target->layout == TEX_NDS) {
        mark_font_regions(w, a);
        grouped = atlas_group(a, usage);
    }
    int gutter = atlas_gutter(a);
    int align = scale < 1 ? a->den : 1;
    for (int page = 0; page < w->npages; page++) {
        for (int fine = 0; fine < 2; fine++) {
            int limit = (int)(g_target->max_tex / (scale * (fine + 1)) + 1e-6);
            limit -= limit % a->den;
            int span = limit - gutter * 2 - 2;
            Box* boxes = NULL;
            int nb = 0;
            for (int r = 0; r < a->nregions; r++) {
                Region* rg = &a->regions[r];
                if (rg->page != page || rg->fine != fine || rg->clustered) continue;
                if (rg->w + gutter * 2 <= limit && rg->h + gutter * 2 <= limit) {
                    boxes = xrealloc(boxes, sizeof(Box) * (size_t)(nb + 1));
                    boxes[nb++] = (Box){r, -1, 0, 0, rg->w, rg->h};
                    continue;
                }
                rg->split = a->nsplits++;
                rg->first_piece = a->npieces;
                for (int y = 0; y < rg->h; y += span) {
                    for (int x = 0; x < rg->w; x += span) {
                        a->pieces = xrealloc(a->pieces, sizeof(Piece) * (size_t)(a->npieces + 1));
                        Piece* p = &a->pieces[a->npieces];
                        p->x = x;
                        p->y = y;
                        p->w = rg->w - x < span ? rg->w - x : span;
                        p->h = rg->h - y < span ? rg->h - y : span;
                        boxes = xrealloc(boxes, sizeof(Box) * (size_t)(nb + 1));
                        boxes[nb++] = (Box){r, a->npieces, x, y, p->w, p->h};
                        a->npieces++;
                        rg->npieces++;
                    }
                }
            }
            if (nb) atlas_place(a, boxes, nb, page, limit, gutter, align, a->num * (fine + 1));
            free(boxes);
        }
    }
    if (g_target->layout != TEX_NDS) return 1;
    Job j = {.w = w, .a = a};
    run_jobs(page_job, &j, w->npages, jobs);
    if (grouped) {
        for (int i = 0; i < a->nsheets; i++) {
            if (a->sheets[i].page < 0) a->sheets[i].work = xcalloc((size_t)a->sheets[i].lw * (size_t)a->sheets[i].lh, 4);
        }
        run_jobs(blit_job, &j, w->npages, jobs);
        run_jobs(encode_job, &j, a->nsheets, jobs);
        a->grouped = 1;
        atlas_report(a, usage);
    }
    return 1;
}

void sheet_encode(Sheet* s, const uint8_t* px) { encode_nds(s, px); }

int atlas_opaque_bounds(const Win* w, int page, int sx, int sy, int sw, int sh, int* bx, int* by, int* bw, int* bh) {
    if (page < 0 || page >= w->npages) return 0;
    int pw, ph;
    uint8_t* src = win_texture(w, page, &pw, &ph);
    if (!src) fatal("can't decode texture page %d", page);
    int x0 = sw, y0 = sh, x1 = -1, y1 = -1;
    for (int y = 0; y < sh && sy + y < ph; y++) {
        for (int x = 0; x < sw && sx + x < pw; x++) {
            const uint8_t* q = src + ((size_t)(sy + y) * pw + (sx + x)) * 4;
            if (!q[3] || !(q[0] | q[1] | q[2])) continue;
            if (x < x0) x0 = x;
            if (y < y0) y0 = y;
            if (x > x1) x1 = x;
            if (y > y1) y1 = y;
        }
    }
    free(src);
    if (x1 < 0) return 0;
    *bx = x0;
    *by = y0;
    *bw = x1 - x0 + 1;
    *bh = y1 - y0 + 1;
    return 1;
}

int atlas_add_unscaled(const Win* w, Atlas* a, int page, int sx, int sy, int sw, int sh) {
    if (page < 0 || page >= w->npages || sw <= 0 || sh <= 0 || sw > g_target->max_tex || sh > g_target->max_tex) return -1;
    int pw, ph;
    uint8_t* src = win_texture(w, page, &pw, &ph);
    if (!src) fatal("can't decode texture page %d", page);
    a->sheets = xrealloc(a->sheets, sizeof(Sheet) * (size_t)(a->nsheets + 1));
    Sheet* s = &a->sheets[a->nsheets];
    memset(s, 0, sizeof *s);
    s->page = page;
    s->lw = s->w = pow2_at_least(sw, 16);
    s->lh = s->h = pow2_at_least(sh, 16);
    uint8_t* px = xcalloc((size_t)s->w * s->h, 4);
    Piece p = {sx, sy, sw, sh, a->nsheets, 0, 0};
    copy_box(px, s->w, s->h, 0, src, pw, ph, &p, 0);
    encode_nds(s, px);
    free(px);
    free(src);
    return a->nsheets++;
}

void atlas_free(Atlas* a) {
    for (int i = 0; i < a->nsheets; i++) {
        buf_free(&a->sheets[i].data);
        free(a->sheets[i].palette);
    }
    free(a->sheets);
    free(a->regions);
    free(a->pieces);
    free(a->item_region);
    memset(a, 0, sizeof *a);
}
