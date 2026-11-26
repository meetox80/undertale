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

static void place(Atlas* a, Box* boxes, int nboxes, int page, int limit, int gutter, int align) {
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
                s->lw = pow2_at_least(used_w, 16);
                s->lh = pow2_at_least(used_h, 16);
            }
            if (i == nboxes) break;
            a->sheets = xrealloc(a->sheets, sizeof(Sheet) * (size_t)(a->nsheets + 1));
            memset(&a->sheets[a->nsheets], 0, sizeof(Sheet));
            a->sheets[a->nsheets].page = page;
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

static void encode(Sheet* s, const uint8_t* px) {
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
    int gutter = a->scale < 1 ? 2 : 1;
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
        if (a->scale < 1) {
            uint8_t* half = halve(px, s->lw, s->lh);
            free(px);
            px = half;
            s->w = s->lw / 2;
            s->h = s->lh / 2;
        } else {
            s->w = s->lw;
            s->h = s->lh;
        }
        encode(s, px);
        free(px);
    }
    free(src);
}

int atlas_build(const Win* w, double scale, Atlas* a, int jobs) {
    memset(a, 0, sizeof *a);
    a->scale = scale;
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
    int limit = (int)(g_target->max_tex / scale);
    int gutter = scale < 1 ? 2 : 1;
    int align = scale < 1 ? 2 : 1;
    int span = limit - gutter * 2 - 2;
    for (int page = 0; page < w->npages; page++) {
        Box* boxes = NULL;
        int nb = 0;
        for (int r = 0; r < a->nregions; r++) {
            Region* rg = &a->regions[r];
            if (rg->page != page) continue;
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
        if (nb) place(a, boxes, nb, page, limit, gutter, align);
        free(boxes);
    }
    Job j = {w, a};
    run_jobs(page_job, &j, w->npages, jobs);
    return 1;
}

void atlas_free(Atlas* a) {
    for (int i = 0; i < a->nsheets; i++) buf_free(&a->sheets[i].data);
    free(a->sheets);
    free(a->regions);
    free(a->pieces);
    free(a->item_region);
    memset(a, 0, sizeof *a);
}
