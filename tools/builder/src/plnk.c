#include "plnk.h"

#include <stdlib.h>
#include <string.h>

#include "util.h"

#define LOCAL_INST (-7)
#define VC_BUILTIN_FLAG 0x80000000u
#define OP_PUSH 0xC0
#define OP_PUSHLOC 0xC1
#define OP_PUSHGLB 0xC2
#define OP_PUSHBLTN 0xC3
#define OP_PUSHI 0x84
#define OP_POP 0x45
#define OP_CMP 0x15
#define OP_BT 0xB7
#define OP_BF 0xB8
#define OP_CALL 0xD9
#define OP_BREAK 0xFF
#define OP_FUSED 0x20
#define T_DOUBLE 0
#define T_INT 2
#define T_LONG 3
#define T_BOOL 4
#define T_VAR 5
#define T_STRING 6
#define T_FUNC 9
#define T_SHORT 15
#define VT_NORMAL 0xA0u
#define INST_SELF (-1)
#define INST_GLOBAL (-5)

typedef struct {
    uint32_t at, len;
    int root;
} Code;

typedef struct {
    uint32_t off;
    uint32_t key;
} Fix;

typedef struct {
    uint32_t name;
    uint32_t slot;
} Local;

static int cmp_fix(const void* pa, const void* pb) {
    const Fix* a = pa;
    const Fix* b = pb;
    if (a->off != b->off) return a->off < b->off ? -1 : 1;
    return a->key < b->key ? -1 : a->key > b->key;
}

typedef struct {
    int code;
    Fix* fixes;
    int nfix;
    Local* locals;
    int nlocals;
} Root;

typedef struct {
    char** names;
    uint32_t* lens;
    uint8_t* flags;
    int n;
} Names;

static uint32_t rd32(const uint8_t* p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }

static void wr32(uint8_t* p, uint32_t v) {
    for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (8 * i));
}

static int intern(Names* t, const uint8_t* s, uint32_t len) {
    for (int i = t->n - 1; i >= 0; i--) {
        if (t->lens[i] == len && !memcmp(t->names[i], s, len)) return i;
    }
    t->names = xrealloc(t->names, sizeof(char*) * (size_t)(t->n + 1));
    t->lens = xrealloc(t->lens, sizeof(uint32_t) * (size_t)(t->n + 1));
    t->flags = xrealloc(t->flags, (size_t)(t->n + 1));
    t->names[t->n] = xmalloc(len + 1);
    memcpy(t->names[t->n], s, len);
    t->names[t->n][len] = 0;
    t->lens[t->n] = len;
    t->flags[t->n] = 0;
    return t->n++;
}

static void names_free(Names* t) {
    for (int i = 0; i < t->n; i++) free(t->names[i]);
    free(t->names);
    free(t->lens);
    free(t->flags);
}

static int blob_name(const Win* w, uint32_t ptr, const uint8_t** s, uint32_t* len) {
    if (ptr < 4 || ptr >= w->data.len) return 0;
    uint32_t n = rd32(w->data.data + ptr - 4);
    if ((size_t)ptr + n > w->data.len) return 0;
    *s = w->data.data + ptr;
    *len = n;
    return 1;
}

typedef struct {
    uint32_t at;
    int idx;
} Start;

static int cmp_start(const void* a, const void* b) {
    const Start* x = a;
    const Start* y = b;
    if (x->at != y->at) return x->at < y->at ? -1 : 1;
    return x->idx - y->idx;
}

static int root_at(const Code* codes, const int* order, int nroots, uint32_t off) {
    int lo = 0, hi = nroots;
    while (lo < hi) {
        int mid = (lo + hi) / 2;
        if (codes[order[mid]].at <= off) lo = mid + 1;
        else hi = mid;
    }
    if (!lo) return -1;
    int c = order[lo - 1];
    return off < codes[c].at + codes[c].len ? c : -1;
}

static void put_names(Buf* out, char** names, const uint32_t* lens, const uint8_t* flags, int n) {
    for (int i = 0; i < n; i++) {
        uint8_t f = flags ? flags[i] : 0;
        if (flags) buf_put(out, &f, 1);
        buf_u16(out, (uint16_t)lens[i]);
        buf_put(out, names[i], lens[i]);
    }
}

static uint32_t insn_len(uint32_t w) {
    uint32_t op = w >> 24, t1 = (w >> 16) & 15;
    if (op >> 2 == (OP_PUSH | OP_FUSED) >> 2) op -= OP_FUSED;
    if (op >= OP_PUSH && op <= OP_PUSHBLTN) return t1 == T_DOUBLE || t1 == T_LONG ? 12 : t1 == T_SHORT ? 4 : 8;
    if (op == OP_POP) return t1 == T_SHORT ? 4 : 8;
    if (op == OP_CALL) return 8;
    if (op == OP_BREAK) return t1 == T_INT ? 8 : 4;
    return 4;
}

static uint32_t const_len(uint32_t w, int* text) {
    uint32_t op = w >> 24, t1 = (w >> 16) & 15;
    *text = 0;
    if (op == OP_PUSHI) return t1 == T_SHORT ? 4 : 0;
    if (op != OP_PUSH) return 0;
    if (t1 == T_SHORT) return 4;
    if (t1 == T_INT || t1 == T_BOOL) return 8;
    if (t1 == T_DOUBLE) return 12;
    if (t1 == T_STRING) {
        *text = 1;
        return 8;
    }
    return 0;
}

static int fusable(const uint8_t* code, uint32_t pc, uint32_t len) {
    uint32_t w = rd32(code + pc);
    uint32_t op = w >> 24;
    if (op < OP_PUSH || op > OP_PUSHBLTN || ((w >> 16) & 15) != T_VAR || pc + 8 > len) return 0;
    if (((rd32(code + pc + 4) >> 24) & 0xF8u) != VT_NORMAL) return 0;
    int inst = (int16_t)(w & 0xFFFF);
    if (!(op == OP_PUSHLOC || op == OP_PUSHGLB || inst == INST_SELF || (op == OP_PUSH && inst == INST_GLOBAL))) return 0;
    if (pc + 12 > len) return 0;
    int text;
    uint32_t n = const_len(rd32(code + pc + 8), &text);
    if (!n || (uint64_t)pc + 8 + n + 8 > len) return 0;
    uint32_t cmp = rd32(code + pc + 8 + n);
    uint32_t kind = (cmp >> 8) & 0xFF;
    if ((cmp >> 24) != OP_CMP || kind < 1 || kind > 6 || (text && kind != 3 && kind != 4)) return 0;
    uint32_t br = rd32(code + pc + 12 + n) >> 24;
    return br == OP_BT || br == OP_BF;
}

int plnk_fuse(uint8_t* code, uint32_t len) {
    int fused = 0;
    uint32_t pc = 0;
    while (pc + 4 <= len) {
        uint32_t w = rd32(code + pc);
        uint32_t n = insn_len(w);
        if (pc + n > len) break;
        if (fusable(code, pc, len)) {
            wr32(code + pc, w | ((uint32_t)OP_FUSED << 24));
            fused++;
        }
        pc += n;
    }
    return fused;
}

int plnk_build(const Win* w, Buf* out) {
    const WinChunk* cc = win_chunk(w, "CODE");
    const WinChunk* vc = win_chunk(w, "VARI");
    const WinChunk* fc = win_chunk(w, "FUNC");
    if (!cc || !vc || !fc || w->bytecode < 15) return 0;
    uint32_t base = cc->at;
    uint32_t ncodes;
    uint32_t* ptrs = win_list(w, cc->at, &ncodes);
    Code* codes = xcalloc(ncodes ? ncodes : 1, sizeof(Code));
    int* root_of = xcalloc(ncodes ? ncodes : 1, sizeof(int));
    int nroots = 0;
    int* order = xcalloc(ncodes ? ncodes : 1, sizeof(int));
    Start* starts = xcalloc(ncodes ? ncodes : 1, sizeof(Start));
    for (uint32_t i = 0; i < ncodes; i++) {
        uint32_t p = ptrs[i];
        codes[i].len = win_u32(w, p + 4);
        codes[i].at = (uint32_t)((int64_t)p + 12 + (int32_t)win_u32(w, p + 12) - base);
        starts[i] = (Start){codes[i].at, (int)i};
    }
    free(ptrs);
    qsort(starts, ncodes, sizeof(Start), cmp_start);
    for (uint32_t i = 0; i < ncodes; i++) {
        int self = starts[i].idx;
        int first = self;
        if (i && starts[i - 1].at == starts[i].at) {
            int prev = codes[starts[i - 1].idx].root;
            if (!(codes[prev].len == 0 && codes[self].len > 0)) first = prev;
        }
        codes[self].root = first;
        if (first == self) order[nroots++] = first;
    }
    free(starts);
    for (int r = 0; r < nroots; r++) root_of[order[r]] = r;

    uint8_t* code = xmalloc(cc->len ? cc->len : 1);
    memcpy(code, w->data.data + cc->at, cc->len);
    Root* roots = xcalloc((size_t)(nroots ? nroots : 1), sizeof(Root));
    for (int r = 0; r < nroots; r++) roots[r].code = order[r];
    Names names = {0};
    Names* locals = xcalloc((size_t)(nroots ? nroots : 1), sizeof(Names));

    size_t head = w->bytecode >= 15 ? 12 : 0;
    size_t nvari = vc->len > head ? (vc->len - head) / 20 : 0;
    for (size_t i = 0; i < nvari; i++) {
        const uint8_t* e = w->data.data + vc->at + head + i * 20;
        const uint8_t* s;
        uint32_t slen;
        int have = blob_name(w, rd32(e), &s, &slen);
        int32_t inst = (int32_t)rd32(e + 4);
        int32_t vid = (int32_t)rd32(e + 8);
        uint32_t occ = rd32(e + 12);
        int32_t first = (int32_t)rd32(e + 16);
        if (!occ || first < 0) continue;
        if (!have) {
            s = (const uint8_t*)"";
            slen = 0;
        }
        int k = intern(&names, s, slen);
        int64_t addr = first;
        for (uint32_t n = 0; n < occ; n++) {
            int64_t at = addr - base;
            if (at < 0 || (uint64_t)at + 8 > cc->len) break;
            uint32_t ref = rd32(code + at + 4);
            uint32_t v;
            int c = root_at(codes, order, nroots, (uint32_t)at);
            if (inst == LOCAL_INST) {
                if (c < 0) {
                    v = 2u << 24;
                } else {
                    int r = root_of[c];
                    int before = locals[r].n;
                    int idx = intern(&locals[r], s, slen);
                    if (locals[r].n > before) {
                        roots[r].locals = xrealloc(roots[r].locals, sizeof(Local) * (size_t)(roots[r].nlocals + 1));
                        roots[r].locals[roots[r].nlocals++] = (Local){(uint32_t)k, (uint32_t)idx};
                    }
                    v = (2u << 24) | (uint32_t)idx;
                }
            } else {
                v = 0;
                if (vid == -6) names.flags[k] = 1;
                if (c >= 0) {
                    Root* rt = &roots[root_of[c]];
                    if ((rt->nfix & (rt->nfix - 1)) == 0) rt->fixes = xrealloc(rt->fixes, sizeof(Fix) * (size_t)(rt->nfix ? rt->nfix * 2 : 1));
                    rt->fixes[rt->nfix++] = (Fix){(uint32_t)at - codes[c].at, (uint32_t)k | (vid == -6 ? VC_BUILTIN_FLAG : 0)};
                }
            }
            wr32(code + at + 4, (ref & 0xF8000000u) | (v & 0x07FFFFFFu));
            addr += ref & 0x07FFFFFFu;
        }
    }

    Names funcs = {0};
    uint32_t nfunc = fc->len >= 4 ? rd32(w->data.data + fc->at) : 0;
    for (uint32_t i = 0; i < nfunc && 4 + (i + 1) * 12 <= fc->len; i++) {
        const uint8_t* e = w->data.data + fc->at + 4 + i * 12;
        const uint8_t* s;
        uint32_t slen;
        if (!blob_name(w, rd32(e), &s, &slen)) {
            s = (const uint8_t*)"";
            slen = 0;
        }
        uint32_t idx = (uint32_t)intern(&funcs, s, slen);
        uint32_t occ = rd32(e + 4);
        int32_t first = (int32_t)rd32(e + 8);
        if (w->bytecode >= 17) first -= 4;
        if (!occ || first < 0) continue;
        int64_t addr = first;
        for (uint32_t n = 0; n < occ; n++) {
            int64_t at = addr - base;
            if (at < 0 || (uint64_t)at + 8 > cc->len) break;
            uint32_t op = rd32(code + at);
            uint32_t ref = rd32(code + at + 4);
            wr32(code + at + 4, (ref & 0xF8000000u) | (idx & 0x07FFFFFFu));
            if ((op >> 24) == OP_PUSH && ((op >> 16) & 15) == T_INT) wr32(code + at, (op & 0xFFF0FFFFu) | ((uint32_t)T_FUNC << 16));
            addr += ref & 0x07FFFFFFu;
        }
    }

    for (int r = 0; r < nroots; r++) {
        const Code* c = &codes[roots[r].code];
        if ((uint64_t)c->at + c->len <= cc->len) plnk_fuse(code + c->at, c->len);
    }

    buf_zero(out, 64);
    wr32(out->data, PLNK_VERSION);
    wr32(out->data + 4, cc->len);
    wr32(out->data + 8, vc->len);
    wr32(out->data + 12, fc->len);
    wr32(out->data + 16, ncodes);
    wr32(out->data + 20, (uint32_t)out->len);
    for (uint32_t i = 0; i < ncodes; i++) {
        int r = codes[i].root == (int)i ? root_of[i] : -1;
        buf_u16(out, (uint16_t)(r >= 0 ? locals[r].n : 0));
    }
    while (out->len % 4) buf_put(out, "\0", 1);
    wr32(out->data + 24, (uint32_t)names.n);
    wr32(out->data + 28, (uint32_t)out->len);
    put_names(out, names.names, names.lens, names.flags, names.n);
    while (out->len % 4) buf_put(out, "\0", 1);
    wr32(out->data + 32, (uint32_t)funcs.n);
    wr32(out->data + 36, (uint32_t)out->len);
    put_names(out, funcs.names, funcs.lens, NULL, funcs.n);
    while (out->len % 4) buf_put(out, "\0", 1);
    wr32(out->data + 40, (uint32_t)nroots);
    uint32_t table = (uint32_t)out->len;
    wr32(out->data + 44, table);
    buf_zero(out, (size_t)nroots * 32);
    for (int r = 0; r < nroots; r++) {
        uint8_t* e = out->data + table + (size_t)r * 32;
        wr32(e, (uint32_t)roots[r].code);
        wr32(e + 4, codes[roots[r].code].at);
        wr32(e + 8, codes[roots[r].code].len);
        wr32(e + 20, (uint32_t)roots[r].nfix);
        wr32(e + 16, (uint32_t)out->len);
        if (roots[r].nfix > 1) qsort(roots[r].fixes, (size_t)roots[r].nfix, sizeof(Fix), cmp_fix);
        for (int f = 0; f < roots[r].nfix; f++) {
            buf_u32(out, roots[r].fixes[f].off);
            buf_u32(out, roots[r].fixes[f].key);
        }
        e = out->data + table + (size_t)r * 32;
        wr32(e + 24, (uint32_t)out->len);
        wr32(e + 28, (uint32_t)roots[r].nlocals);
        for (int l = 0; l < roots[r].nlocals; l++) {
            buf_u32(out, roots[r].locals[l].name);
            buf_u32(out, roots[r].locals[l].slot);
        }
    }
    for (int r = 0; r < nroots; r++) {
        const Code* c = &codes[roots[r].code];
        size_t used = out->len % PLNK_PAGE;
        if (used && (c->len > PLNK_PAGE || used + c->len > PLNK_PAGE)) buf_zero(out, PLNK_PAGE - used);
        wr32(out->data + table + (size_t)r * 32 + 12, (uint32_t)out->len);
        if ((uint64_t)c->at + c->len > cc->len) fatal("code entry %d runs past the CODE chunk", roots[r].code);
        buf_put(out, code + c->at, c->len);
    }
    while (out->len % 4) buf_put(out, "\0", 1);

    for (int r = 0; r < nroots; r++) {
        free(roots[r].fixes);
        free(roots[r].locals);
        names_free(&locals[r]);
    }
    free(locals);
    free(roots);
    names_free(&names);
    names_free(&funcs);
    free(code);
    free(order);
    free(root_of);
    free(codes);
    return 1;
}
