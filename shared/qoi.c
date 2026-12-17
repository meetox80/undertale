#include "qoi.h"

#include <stdlib.h>
#include <string.h>

#include "buf.h"
#include "bz.h"
#include "stb_image.h"

static int sext(int v, int bits) { return (v << (32 - bits)) >> (32 - bits); }

#define QOI_HEAD 12
#define QOI_LONGEST 5

typedef struct {
    uint8_t* px;
    int w, h;
    size_t n, at;
    size_t left;
    int r, g, b, a;
    int run;
    uint8_t index[64 * 4];
} Qoi;

static int qoi_begin(Qoi* q, const uint8_t* d, size_t len) {
    if (len < QOI_HEAD || memcmp(d, "fioq", 4) != 0) return 0;
    memset(q, 0, sizeof *q);
    q->w = d[4] | (d[5] << 8);
    q->h = d[6] | (d[7] << 8);
    uint32_t body = (uint32_t)d[8] | ((uint32_t)d[9] << 8) | ((uint32_t)d[10] << 16) | ((uint32_t)d[11] << 24);
    q->left = body ? body : SIZE_MAX;
    q->n = (size_t)q->w * (size_t)q->h;
    q->a = 255;
    q->px = malloc(q->n * 4 + 4);
    return q->px != NULL;
}

static size_t qoi_feed(Qoi* q, const uint8_t* d, size_t len, int last) {
    if (len >= q->left) {
        len = q->left;
        last = 1;
    }
    const uint8_t* p = d;
    const uint8_t* end = d + len;
    uint8_t* index = q->index;
    int r = q->r, g = q->g, b = q->b, a = q->a;
    int run = q->run;
    size_t i = q->at;
    for (; i < q->n; i++) {
        if (run > 0) {
            run--;
        } else if (!last && end - p < QOI_LONGEST) {
            break;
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
        uint8_t* o = q->px + i * 4;
        o[0] = (uint8_t)r;
        o[1] = (uint8_t)g;
        o[2] = (uint8_t)b;
        o[3] = (uint8_t)a;
    }
    q->r = r;
    q->g = g;
    q->b = b;
    q->a = a;
    q->run = run;
    q->at = i;
    size_t used = (size_t)(p - d);
    q->left -= used;
    return used;
}

static uint8_t* qoi_decode(const uint8_t* d, size_t len, int* ow, int* oh) {
    Qoi q;
    if (!qoi_begin(&q, d, len)) return NULL;
    qoi_feed(&q, d + QOI_HEAD, len - QOI_HEAD, 1);
    *ow = q.w;
    *oh = q.h;
    return q.px;
}

typedef struct {
    Qoi q;
    int begun;
    uint8_t tail[QOI_LONGEST];
    size_t tail_len;
} QoiStream;

static int qoi_block(void* ctx, Buf* raw) {
    QoiStream* s = ctx;
    size_t used = 0;
    if (!s->begun) {
        if (!qoi_begin(&s->q, raw->data, raw->len)) return 0;
        s->begun = 1;
        used = QOI_HEAD;
    }
    used += qoi_feed(&s->q, raw->data + used, raw->len - used, 0);
    if (s->q.at == s->q.n) used = raw->len;
    raw->len -= used;
    memmove(raw->data, raw->data + used, raw->len);
    if (raw->len < sizeof s->tail) memcpy(s->tail, raw->data, raw->len);
    s->tail_len = raw->len;
    return raw->len < sizeof s->tail;
}

uint8_t* gm_texture_stream(TextureRead read, void* ctx, int* w, int* h) {
    QoiStream s = {0};
    if (!bz_stream(read, ctx, qoi_block, &s) || !s.begun) {
        free(s.q.px);
        return NULL;
    }
    qoi_feed(&s.q, s.tail, s.tail_len, 1);
    *w = s.q.w;
    *h = s.q.h;
    return s.q.px;
}

typedef struct {
    const uint8_t* p;
    size_t left;
} Bytes;

static size_t read_bytes(void* ctx, uint8_t* dst, size_t n) {
    Bytes* b = ctx;
    if (n > b->left) n = b->left;
    memcpy(dst, b->p, n);
    b->p += n;
    b->left -= n;
    return n;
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
        Bytes b = {data + at, len - at};
        return gm_texture_stream(read_bytes, &b, w, h);
    }
    return NULL;
}
