#include "bz.h"

#include <stdlib.h>
#include <string.h>

#define MAX_GROUPS 6
#define MAX_ALPHA 258
#define MAX_SELECTORS 18002
#define MAX_LEN 23

#define READ_STEP (1u << 14)

typedef struct {
    BzRead read;
    void* from;
    uint8_t* p;
    size_t len;
    size_t pos;
    uint32_t acc;
    int bits;
    int bad;
} Bits;

static int refill(Bits* b) {
    b->pos = 0;
    b->len = b->read(b->from, b->p, READ_STEP);
    return b->len > 0;
}

static uint32_t get(Bits* b, int n) {
    while (b->bits < n) {
        if (b->pos >= b->len && !refill(b)) {
            b->bad = 1;
            b->acc <<= 8;
        } else {
            b->acc = (b->acc << 8) | b->p[b->pos++];
        }
        b->bits += 8;
    }
    b->bits -= n;
    return (b->acc >> b->bits) & ((1u << n) - 1);
}

typedef struct {
    int min_len, max_len;
    int limit[MAX_LEN + 1];
    int base[MAX_LEN + 2];
    int perm[MAX_ALPHA];
} Table;

static void build(Table* t, const uint8_t* lens, int alpha) {
    int lo = 32, hi = 0;
    for (int i = 0; i < alpha; i++) {
        if (lens[i] > hi) hi = lens[i];
        if (lens[i] < lo) lo = lens[i];
    }
    t->min_len = lo;
    t->max_len = hi;
    int pp = 0;
    for (int i = lo; i <= hi; i++) {
        for (int j = 0; j < alpha; j++) {
            if (lens[j] == i) t->perm[pp++] = j;
        }
    }
    memset(t->base, 0, sizeof t->base);
    for (int i = 0; i < alpha; i++) t->base[lens[i] + 1]++;
    for (int i = 1; i < MAX_LEN + 2; i++) t->base[i] += t->base[i - 1];
    memset(t->limit, 0, sizeof t->limit);
    int vec = 0;
    for (int i = lo; i <= hi; i++) {
        vec += t->base[i + 1] - t->base[i];
        t->limit[i] = vec - 1;
        vec <<= 1;
    }
    for (int i = lo + 1; i <= hi; i++) t->base[i] = ((t->limit[i - 1] + 1) << 1) - t->base[i];
}

static int symbol(Bits* b, const Table* t) {
    int n = t->min_len;
    int v = (int)get(b, n);
    while (n <= t->max_len && v > t->limit[n]) {
        n++;
        v = (v << 1) | (int)get(b, 1);
    }
    if (n > t->max_len) return -1;
    int at = v - t->base[n];
    if (at < 0 || at >= MAX_ALPHA) return -1;
    return t->perm[at];
}

static int block(Bits* b, uint32_t* tt, size_t cap, uint8_t* sel, Buf* out) {
    get(b, 16);
    get(b, 16);
    if (get(b, 1)) return 0;
    uint32_t orig = get(b, 24);
    uint8_t seq[256];
    int used = 0;
    uint32_t ranges = get(b, 16);
    for (int i = 0; i < 16; i++) {
        if (!(ranges & (0x8000u >> i))) continue;
        uint32_t m = get(b, 16);
        for (int j = 0; j < 16; j++) {
            if (m & (0x8000u >> j)) seq[used++] = (uint8_t)(i * 16 + j);
        }
    }
    if (!used) return 0;
    int alpha = used + 2;
    int groups = (int)get(b, 3);
    int nsel = (int)get(b, 15);
    if (groups < 2 || groups > MAX_GROUPS || nsel < 1) return 0;
    uint8_t mtf_g[MAX_GROUPS];
    for (int i = 0; i < groups; i++) mtf_g[i] = (uint8_t)i;
    for (int i = 0; i < nsel; i++) {
        int j = 0;
        while (get(b, 1)) {
            if (++j >= groups) return 0;
        }
        uint8_t v = mtf_g[j];
        for (; j > 0; j--) mtf_g[j] = mtf_g[j - 1];
        mtf_g[0] = v;
        sel[i] = v;
    }
    Table tables[MAX_GROUPS];
    for (int g = 0; g < groups; g++) {
        uint8_t lens[MAX_ALPHA];
        int cur = (int)get(b, 5);
        for (int s = 0; s < alpha; s++) {
            for (;;) {
                if (cur < 1 || cur > 20) return 0;
                if (!get(b, 1)) break;
                cur += get(b, 1) ? -1 : 1;
            }
            lens[s] = (uint8_t)cur;
        }
        build(&tables[g], lens, alpha);
    }
    uint8_t mtf[256];
    for (int i = 0; i < 256; i++) mtf[i] = (uint8_t)i;
    uint32_t counts[256] = {0};
    size_t n = 0;
    int group = 0, left = 0;
    uint32_t run = 0;
    int run_bit = 0;
    const Table* t = NULL;
    for (;;) {
        if (left == 0) {
            if (group >= nsel) return 0;
            t = &tables[sel[group++]];
            left = 50;
        }
        left--;
        int s = symbol(b, t);
        if (s < 0 || b->bad) return 0;
        if (s <= 1) {
            run += (uint32_t)(s + 1) << run_bit;
            run_bit++;
            if (run > cap) return 0;
            continue;
        }
        if (run) {
            uint8_t v = seq[mtf[0]];
            if (n + run > cap) return 0;
            counts[v] += run;
            while (run--) tt[n++] = v;
            run = 0;
            run_bit = 0;
        }
        if (s == alpha - 1) break;
        int k = s - 1;
        uint8_t v = mtf[k];
        memmove(mtf + 1, mtf, (size_t)k);
        mtf[0] = v;
        if (n >= cap) return 0;
        uint8_t byte = seq[v];
        counts[byte]++;
        tt[n++] = byte;
    }
    if (orig >= n) return 0;
    uint32_t sum = 0;
    uint32_t start[256];
    for (int i = 0; i < 256; i++) {
        start[i] = sum;
        sum += counts[i];
    }
    for (size_t i = 0; i < n; i++) {
        uint8_t v = (uint8_t)(tt[i] & 0xFF);
        tt[start[v]++] |= (uint32_t)i << 8;
    }
    uint32_t pos = tt[orig] >> 8;
    int last = -1, same = 0;
    buf_reserve(out, n);
    for (size_t i = 0; i < n; i++) {
        uint32_t e = tt[pos];
        uint8_t v = (uint8_t)(e & 0xFF);
        pos = e >> 8;
        if (same == 4) {
            for (int r = 0; r < v; r++) buf_u8(out, (uint8_t)last);
            same = 0;
            last = -1;
            continue;
        }
        if (v == last) {
            same++;
        } else {
            same = 1;
            last = v;
        }
        buf_u8(out, v);
    }
    return 1;
}

static uint32_t stream_level(Bits* b) {
    if (get(b, 8) != 'B' || get(b, 8) != 'Z' || get(b, 8) != 'h') return 0;
    uint32_t level = get(b, 8) - '0';
    return !b->bad && level >= 1 && level <= 9 ? level : 0;
}

int bz_stream(BzRead read, void* from, BzSink sink, void* to) {
    uint8_t* in = malloc(READ_STEP);
    Bits b = {read, from, in, 0, 0, 0, 0, 0};
    uint32_t level = in ? stream_level(&b) : 0;
    size_t cap = (size_t)level * 100000;
    uint32_t* tt = level ? malloc(cap * sizeof(uint32_t)) : NULL;
    uint8_t* sel = level ? malloc(MAX_SELECTORS + 32768) : NULL;
    Buf out = {0};
    int ok = tt && sel;
    while (ok) {
        uint32_t hi = get(&b, 24), lo = get(&b, 24);
        if (b.bad) {
            ok = 0;
        } else if (hi == 0x314159 && lo == 0x265359) {
            ok = block(&b, tt, cap, sel, &out) && sink(to, &out);
        } else if (hi == 0x177245 && lo == 0x385090) {
            get(&b, 16);
            get(&b, 16);
            b.bits &= ~7;
            uint32_t next = stream_level(&b);
            if (!next || next > level) break;
        } else {
            ok = 0;
        }
    }
    buf_free(&out);
    free(in);
    free(tt);
    free(sel);
    return ok;
}
