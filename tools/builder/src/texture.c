#include "texture.h"

#include <stdlib.h>
#include <string.h>

#include "miniz.h"
#include "qoi.h"
#include "util.h"

typedef struct {
    TextureSource source;
    void* ctx;
    size_t at;
    size_t len;
} Input;

static int take(Input* in, uint8_t* dst, size_t n) {
    if (n > in->len - in->at || !in->source(in->ctx, in->at, dst, n)) return 0;
    in->at += n;
    return 1;
}

static size_t take_some(void* ctx, uint8_t* dst, size_t n) {
    Input* in = ctx;
    if (n > in->len - in->at) n = in->len - in->at;
    return take(in, dst, n) ? n : 0;
}

typedef struct {
    uint8_t* px;
    size_t stride;
    size_t rows;
    size_t row;
    size_t at;
    int filter;
} Rows;

typedef struct {
    tinfl_decompressor inflate;
    uint8_t packed[1 << 14];
    uint8_t window[TINFL_LZ_DICT_SIZE];
    size_t at;
    int done;
} Inflater;

static uint32_t be32(const uint8_t* p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

static int paeth(int a, int b, int c) {
    int p = a + b - c, pa = abs(p - a), pb = abs(p - b), pc = abs(p - c);
    return pa <= pb && pa <= pc ? a : pb <= pc ? b : c;
}

static void unfilter(uint8_t* row, const uint8_t* above, size_t n, int filter) {
    for (size_t i = 0; i < n; i++) {
        int a = i >= 4 ? row[i - 4] : 0, b = above ? above[i] : 0, c = above && i >= 4 ? above[i - 4] : 0;
        int guess = filter == 1 ? a : filter == 2 ? b : filter == 3 ? (a + b) / 2 : paeth(a, b, c);
        row[i] = (uint8_t)(row[i] + guess);
    }
}

static int rows_put(Rows* r, const uint8_t* p, size_t n) {
    while (n && r->row < r->rows) {
        if (r->filter < 0) {
            r->filter = *p++;
            n--;
            if (r->filter > 4) return 0;
            continue;
        }
        uint8_t* row = r->px + r->row * r->stride;
        size_t take = r->stride - r->at < n ? r->stride - r->at : n;
        memcpy(row + r->at, p, take);
        r->at += take;
        p += take;
        n -= take;
        if (r->at < r->stride) continue;
        if (r->filter) unfilter(row, r->row ? row - r->stride : NULL, r->stride, r->filter);
        r->row++;
        r->at = 0;
        r->filter = -1;
    }
    return 1;
}

static int inflate_some(Inflater* z, size_t n, Rows* rows) {
    const uint8_t* in = z->packed;
    while (!z->done) {
        size_t used = n, made = sizeof z->window - z->at;
        tinfl_status st = tinfl_decompress(&z->inflate, in, &used, z->window, z->window + z->at, &made, TINFL_FLAG_PARSE_ZLIB_HEADER | TINFL_FLAG_HAS_MORE_INPUT);
        if (st < TINFL_STATUS_DONE || !rows_put(rows, z->window + z->at, made)) return 0;
        in += used;
        n -= used;
        z->at = (z->at + made) & (sizeof z->window - 1);
        z->done = st == TINFL_STATUS_DONE;
        if (st == TINFL_STATUS_NEEDS_MORE_INPUT && !n) break;
    }
    return 1;
}

static int inflate_rows(Input* in, Inflater* z, Rows* rows) {
    tinfl_init(&z->inflate);
    z->at = 0;
    z->done = 0;
    uint8_t head[8];
    while (!z->done && take(in, head, sizeof head) && memcmp(head + 4, "IEND", 4)) {
        size_t left = be32(head);
        if (left > in->len - in->at) return 0;
        if (memcmp(head + 4, "IDAT", 4)) in->at += left;
        else {
            while (left) {
                size_t n = left < sizeof z->packed ? left : sizeof z->packed;
                if (!take(in, z->packed, n) || !inflate_some(z, n, rows)) return 0;
                left -= n;
            }
        }
        uint8_t crc[4];
        if (!take(in, crc, sizeof crc)) break;
    }
    return rows->row == rows->rows;
}

static uint8_t* png_decode(Input in, int* w, int* h) {
    static const uint8_t RGBA8[] = {8, 6, 0, 0, 0};
    uint8_t head[33];
    if (!take(&in, head, sizeof head) || memcmp(head, "\x89PNG\r\n\x1a\n", 8) || memcmp(head + 12, "IHDR", 4) || memcmp(head + 24, RGBA8, sizeof RGBA8)) return NULL;
    uint32_t pw = be32(head + 16), ph = be32(head + 20);
    if (!pw || !ph || pw > 16384 || ph > 16384) return NULL;
    Inflater* z = malloc(sizeof *z);
    Rows rows = {malloc((size_t)pw * ph * 4), (size_t)pw * 4, ph, 0, 0, -1};
    int ok = z && rows.px && inflate_rows(&in, z, &rows);
    free(z);
    if (!ok) {
        free(rows.px);
        return NULL;
    }
    *w = (int)pw;
    *h = (int)ph;
    return rows.px;
}

uint8_t* texture_decode(TextureSource source, void* ctx, size_t len, int* w, int* h) {
    Input in = {source, ctx, 0, len};
    uint8_t magic[12];
    if (!take(&in, magic, sizeof magic)) return NULL;
    if (!memcmp(magic, "2zoq", 4)) {
        in.at = memcmp(magic + 8, "BZh", 3) ? 12 : 8;
        return gm_texture_stream(take_some, &in, w, h);
    }
    in.at = 0;
    uint8_t* px = png_decode(in, w, h);
    if (px) return px;
    uint8_t* all = xmalloc(len);
    if (take(&in, all, len)) px = gm_texture_decode(all, len, w, h);
    free(all);
    return px;
}
