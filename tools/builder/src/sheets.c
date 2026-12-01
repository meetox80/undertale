#include "sheets.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "miniz.h"
#include "qoi.h"
#include "target.h"
#include "util.h"

typedef struct {
    int region;
    int piece;
    int x, y, w, h;
} Box;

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

static void place(Atlas* a, Box* boxes, int nboxes, int page, int limit, int gutter, int align, int num) {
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

static void copy_box(uint8_t* dst, int dw, int dh, const uint8_t* src, int sw, int sh, int sx, int sy, int w, int h, int dx, int dy, int gutter) {
    for (int y = -gutter; y < h + gutter; y++) {
        int ty = dy + y;
        if (ty < 0 || ty >= dh) continue;
        int fy = sy + (y < 0 ? 0 : y >= h ? h - 1 : y);
        if (fy < 0) fy = 0;
        if (fy >= sh) fy = sh - 1;
        for (int x = -gutter; x < w + gutter; x++) {
            int tx = dx + x;
            if (tx < 0 || tx >= dw) continue;
            int fx = sx + (x < 0 ? 0 : x >= w ? w - 1 : x);
            if (fx < 0) fx = 0;
            if (fx >= sw) fx = sw - 1;
            memcpy(dst + ((size_t)ty * dw + tx) * 4, src + ((size_t)fy * sw + fx) * 4, 4);
        }
    }
}

static uint8_t* halve(const uint8_t* px, int w, int h) {
    int ow = w / 2, oh = h / 2;
    uint8_t* out = xcalloc((size_t)ow * oh, 4);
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
            if (sum[3]) {
                o[0] = (uint8_t)((sum[0] + sum[3] / 2) / sum[3]);
                o[1] = (uint8_t)((sum[1] + sum[3] / 2) / sum[3]);
                o[2] = (uint8_t)((sum[2] + sum[3] / 2) / sum[3]);
            }
            o[3] = (uint8_t)((sum[3] + 2) / 4);
        }
    }
    return out;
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

static int find_color(const uint32_t* pal, int n, uint32_t c) {
    for (int i = 0; i < n; i++) {
        if (pal[i] == c) return i;
    }
    return -1;
}

static int try_palette(Sheet* s, const uint8_t* px, uint8_t** out) {
    size_t n = (size_t)s->w * s->h;
    int count = 0;
    uint8_t* idx = xmalloc(n);
    int last = -1;
    uint32_t last_c = 0;
    for (size_t i = 0; i < n; i++) {
        const uint8_t* p = px + i * 4;
        uint32_t c = p[3] ? ((uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24)) : 0;
        int k = (last >= 0 && c == last_c) ? last : find_color(s->palette, count, c);
        if (k < 0) {
            if (count == 256) {
                free(idx);
                return 0;
            }
            s->palette[count] = c;
            k = count++;
        }
        last = k;
        last_c = c;
        idx[i] = (uint8_t)k;
    }
    for (int i = count; i < 256; i++) s->palette[i] = 0;
    *out = idx;
    return 1;
}

#define NDS_ALPHA_CUT 102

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
    s->palette[0] = 0;
    for (int i = 0; i < 255; i++) s->palette[i + 1] = i < npal ? expand555(pal[i]) : 0;
    s->format = 4;
    s->has_palette = 1;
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

static void encode(Sheet* s, const uint8_t* px) {
    if (g_target->layout == TEX_NDS) {
        encode_nds(s, px);
        return;
    }
    uint8_t* idx = NULL;
    size_t raw_len;
    uint8_t* raw;
    if (g_target->palette && try_palette(s, px, &idx)) {
        s->format = 4;
        s->has_palette = 1;
        s->stride = round_up(s->w, 16);
        s->rows = round_up(s->h, 8);
        raw_len = (size_t)s->stride * s->rows;
        raw = xcalloc(raw_len, 1);
        for (int r = 0; r < s->h; r++) {
            for (int c = 0; c < s->w; c++) {
                raw[((size_t)(r / 8) * (size_t)(s->stride / 16) + (size_t)(c / 16)) * 128 + (size_t)(r % 8) * 16 + (size_t)(c % 16)] = idx[(size_t)r * s->w + c];
            }
        }
        free(idx);
    } else {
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
        raw_len = (size_t)s->stride * s->rows * 4;
        raw = xcalloc(raw_len, 1);
        for (int r = 0; r < s->rows; r++) {
            int sy = r < s->h ? r : s->h - 1;
            for (int c = 0; c < s->stride; c++) {
                int sx = c < s->w ? c : s->w - 1;
                put_texel(raw, s->stride, s->rows, c, r, px + ((size_t)sy * s->w + sx) * 4);
            }
        }
    }
    mz_ulong cap = mz_compressBound((mz_ulong)raw_len);
    buf_reserve(&s->data, cap);
    mz_ulong clen = cap;
    if (mz_compress2(s->data.data, &clen, raw, (mz_ulong)raw_len, 6) != MZ_OK) fatal("texture compression failed");
    s->data.len = clen;
    s->raw_len = (uint32_t)raw_len;
    free(raw);
}

typedef struct {
    const Win* w;
    Atlas* a;
} Job;

static uint32_t font_glyphs(const Win* w, uint32_t p) {
    for (uint32_t q = p + 40; q <= p + 56; q += 4) {
        uint32_t n = win_u32(w, q);
        if (!n || n > 0xFFFF || q + 4 + (uint64_t)n * 4 > w->data.len) continue;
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

static void squeeze_runs(const uint32_t* in, int iw, int ih, uint32_t* out, int ow, int oh, int vertical, int num, int den) {
    int lines = vertical ? iw : ih, len = vertical ? ih : iw, olen = vertical ? oh : ow;
    for (int l = 0; l < lines; l++) {
        int i = 0;
        while (i < len) {
            uint32_t c = vertical ? in[(size_t)i * iw + l] : in[(size_t)l * iw + i];
            if (!c) {
                i++;
                continue;
            }
            int a = i;
            while (i < len && (vertical ? in[(size_t)i * iw + l] : in[(size_t)l * iw + i])) i++;
            int o0 = (int)floor((double)a * num / den + 0.5), o1 = (int)floor((double)i * num / den + 0.5);
            if (o1 <= o0) o1 = o0 + 1;
            if (o1 > olen) o1 = olen;
            if (o0 >= olen) o0 = olen - 1;
            for (int o = o0; o < o1; o++) {
                if (vertical) out[(size_t)o * ow + l] = c;
                else out[(size_t)l * ow + o] = c;
            }
        }
    }
}

static int group_cost(const uint32_t* m, int w, int h, int a, int b, int vertical, double ideal) {
    int lines = vertical ? h : w;
    int cost = 0;
    for (int l = 0; l < lines; l++) {
        int state = 0;
        for (int i = a; i < b; i++) {
            int ink = (vertical ? m[(size_t)l * w + i] : m[(size_t)i * w + l]) != 0;
            if (state == 0 && ink) state = 1;
            else if (state == 1 && !ink) state = 2;
            else if (state == 2 && ink) {
                cost += 100;
                break;
            }
        }
        if (a > 0) {
            int left = (vertical ? m[(size_t)l * w + a - 1] : m[(size_t)(a - 1) * w + l]) != 0;
            int first = (vertical ? m[(size_t)l * w + a] : m[(size_t)a * w + l]) != 0;
            if (left && first) cost += 3;
        }
    }
    double d = (b - a) - ideal;
    return cost + (int)(d * d * 8);
}

static void group_lines(const uint32_t* in, int w, int h, int want, int vertical, int* starts) {
    int n = vertical ? w : h;
    double ideal = (double)n / want;
    int* dp = xmalloc(sizeof(int) * (size_t)(n + 1) * (want + 1));
    int* from = xmalloc(sizeof(int) * (size_t)(n + 1) * (want + 1));
    for (int i = 0; i <= n; i++) {
        for (int j = 0; j <= want; j++) dp[i * (want + 1) + j] = 1 << 29;
    }
    dp[0] = 0;
    for (int b = 1; b <= n; b++) {
        for (int j = 1; j <= want && j <= b; j++) {
            for (int size = 1; size <= 4 && size <= b; size++) {
                int a = b - size;
                int prev = dp[a * (want + 1) + j - 1];
                if (prev >= 1 << 29) continue;
                int c = prev + group_cost(in, w, h, a, b, vertical, ideal);
                if (c < dp[b * (want + 1) + j]) {
                    dp[b * (want + 1) + j] = c;
                    from[b * (want + 1) + j] = a;
                }
            }
        }
    }
    if (dp[n * (want + 1) + want] >= 1 << 29) {
        for (int j = 0; j <= want; j++) starts[j] = (int)floor((double)j * n / want + 0.5);
    } else {
        int b = n;
        for (int j = want; j > 0; j--) {
            starts[j] = b;
            b = from[b * (want + 1) + j];
        }
        starts[0] = 0;
    }
    free(dp);
    free(from);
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
    int* cols = xmalloc(sizeof(int) * (size_t)(ow + 1));
    group_lines(g, gw, gh, ow, 1, cols);
    uint32_t* h = xcalloc((size_t)ow * gh, 4);
    for (int y = 0; y < gh; y++) {
        for (int x = 0; x < ow; x++) {
            for (int i = cols[x]; i < cols[x + 1]; i++) {
                uint32_t v = g[(size_t)y * gw + i];
                if (v) {
                    h[(size_t)y * ow + x] = v;
                    break;
                }
            }
        }
    }
    uint32_t* m = xcalloc((size_t)ow * oh, 4);
    squeeze_runs(h, ow, gh, m, ow, oh, 1, num, den);
    free(cols);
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
                src = gm_texture_decode(w->data.data + w->pages[page].data_at, w->pages[page].size, &pw, &ph);
                if (!src) fatal("can't decode texture page %d", page);
            }
            if (font_is_fine(w, fonts[i], wi, src, pw, ph)) a->regions[a->item_region[t]].fine = 1;
            break;
        }
    }
    free(src);
    free(fonts);
}

static void page_job(void* ctx, int page) {
    Job* j = ctx;
    const Win* w = j->w;
    Atlas* a = j->a;
    int first = -1;
    for (int i = 0; i < a->nsheets; i++) {
        if (a->sheets[i].page == page) {
            first = i;
            break;
        }
    }
    if (first < 0) return;
    const WinPage* pg = &w->pages[page];
    int pw, ph;
    uint8_t* src = gm_texture_decode(w->data.data + pg->data_at, pg->size, &pw, &ph);
    if (!src) fatal("can't decode texture page %d", page);
    int gutter = a->scale < 1 ? (a->den > 2 ? a->den : 2) : 1;
    for (int si = first; si < a->nsheets && a->sheets[si].page == page; si++) {
        Sheet* s = &a->sheets[si];
        uint8_t* px = xcalloc((size_t)s->lw * s->lh, 4);
        for (int r = 0; r < a->nregions; r++) {
            Region* rg = &a->regions[r];
            if (rg->page != page) continue;
            if (rg->split < 0) {
                if (rg->sheet == si) copy_box(px, s->lw, s->lh, src, pw, ph, rg->sx, rg->sy, rg->w, rg->h, rg->dx, rg->dy, gutter);
                continue;
            }
            for (int k = 0; k < rg->npieces; k++) {
                Piece* p = &a->pieces[rg->first_piece + k];
                if (p->sheet == si) copy_box(px, s->lw, s->lh, src, pw, ph, rg->sx + p->x, rg->sy + p->y, p->w, p->h, p->dx, p->dy, gutter);
            }
        }
        if (s->num == 1 && a->den == 2) {
            uint8_t* half = halve(px, s->lw, s->lh);
            free(px);
            px = half;
            s->w = s->lw / 2;
            s->h = s->lh / 2;
        } else if (s->num < a->den) {
            uint8_t* small = shrink(px, s->lw, s->lh, s->num, a->den);
            free(px);
            px = small;
            s->w = s->lw * s->num / a->den;
            s->h = s->lh * s->num / a->den;
        } else {
            s->w = s->lw;
            s->h = s->lh;
        }
        if (g_target->layout == TEX_NDS && s->num < a->den) refit_glyphs(w, a, si, px, src, pw, ph);
        encode(s, px);
        free(px);
    }
    free(src);
}

int atlas_build(const Win* w, double scale, Atlas* a, int jobs) {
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
    if (g_target->layout == TEX_NDS && a->num * 2 <= a->den) mark_fine_fonts(w, a);
    int gutter = scale < 1 ? (a->den > 2 ? a->den : 2) : 1;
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
                if (rg->page != page || rg->fine != fine) continue;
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
            if (nb) place(a, boxes, nb, page, limit, gutter, align, a->num * (fine + 1));
            free(boxes);
        }
    }
    Job j = {w, a};
    run_jobs(page_job, &j, w->npages, jobs);
    return 1;
}

void sheet_encode(Sheet* s, const uint8_t* px) { encode(s, px); }

int atlas_opaque_bounds(const Win* w, int page, int sx, int sy, int sw, int sh, int* bx, int* by, int* bw, int* bh) {
    if (page < 0 || page >= w->npages) return 0;
    const WinPage* pg = &w->pages[page];
    int pw, ph;
    uint8_t* src = gm_texture_decode(w->data.data + pg->data_at, pg->size, &pw, &ph);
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
    const WinPage* pg = &w->pages[page];
    int pw, ph;
    uint8_t* src = gm_texture_decode(w->data.data + pg->data_at, pg->size, &pw, &ph);
    if (!src) fatal("can't decode texture page %d", page);
    a->sheets = xrealloc(a->sheets, sizeof(Sheet) * (size_t)(a->nsheets + 1));
    Sheet* s = &a->sheets[a->nsheets];
    memset(s, 0, sizeof *s);
    s->page = page;
    s->lw = s->w = pow2_at_least(sw, 16);
    s->lh = s->h = pow2_at_least(sh, 16);
    uint8_t* px = xcalloc((size_t)s->w * s->h, 4);
    copy_box(px, s->w, s->h, src, pw, ph, sx, sy, sw, sh, 0, 0, 0);
    encode(s, px);
    free(px);
    free(src);
    return a->nsheets++;
}

void atlas_free(Atlas* a) {
    for (int i = 0; i < a->nsheets; i++) buf_free(&a->sheets[i].data);
    free(a->sheets);
    free(a->regions);
    free(a->pieces);
    free(a->item_region);
    memset(a, 0, sizeof *a);
}
