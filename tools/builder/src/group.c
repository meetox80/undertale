#include <stdlib.h>
#include <string.h>

#include "sheets.h"
#include "target.h"
#include "util.h"

#define FILL 0.8
#define SHEET_COST 12288.0

typedef struct {
    int region;
    int piece;
    int w, h;
    int page, y, x;
    double area;
    const uint64_t* bits;
} Atom;

typedef struct {
    int first, count;
    int rooms;
    double area;
} Cluster;

typedef struct {
    int* atoms;
    int n, cap;
    double area;
    uint64_t* bits;
    int rooms;
} Bin;

static int g_words;

static int popcount(const uint64_t* b) {
    int n = 0;
    for (int i = 0; i < g_words; i++) n += __builtin_popcountll(b[i]);
    return n;
}

static int cmp_atom(const void* pa, const void* pb) {
    const Atom* a = pa;
    const Atom* b = pb;
    int c = memcmp(a->bits, b->bits, (size_t)g_words * sizeof(uint64_t));
    if (c) return c;
    if (a->page != b->page) return a->page - b->page;
    if (a->y != b->y) return a->y - b->y;
    if (a->x != b->x) return a->x - b->x;
    if (a->region != b->region) return a->region - b->region;
    return a->piece - b->piece;
}

static int cmp_cluster(const void* pa, const void* pb) {
    const Cluster* a = pa;
    const Cluster* b = pb;
    if (a->rooms != b->rooms) return b->rooms - a->rooms;
    if (a->area != b->area) return a->area < b->area ? 1 : -1;
    return a->first - b->first;
}

static void bin_add(Bin* b, const Atom* atoms, int atom, const uint64_t* bits) {
    if (b->n == b->cap) {
        b->cap = b->cap ? b->cap * 2 : 16;
        b->atoms = xrealloc(b->atoms, sizeof(int) * (size_t)b->cap);
    }
    b->atoms[b->n++] = atom;
    b->area += atoms[atom].area;
    for (int i = 0; i < g_words; i++) b->bits[i] |= bits[i];
    b->rooms = popcount(b->bits);
}

static Bin* bin_new(Bin** bins, int* nbins) {
    *bins = xrealloc(*bins, sizeof(Bin) * (size_t)(*nbins + 1));
    Bin* b = &(*bins)[(*nbins)++];
    memset(b, 0, sizeof *b);
    b->bits = xcalloc((size_t)g_words, sizeof(uint64_t));
    return b;
}

static double bin_cost(int rooms, double area, double k) { return rooms * (area * k + SHEET_COST); }

static int union_rooms(const Bin* b, const uint64_t* bits) {
    int n = 0;
    for (int i = 0; i < g_words; i++) n += __builtin_popcountll(b->bits[i] | bits[i]);
    return n;
}

static void assign(Bin** bins, int* nbins, const Atom* atoms, int first, int count, int rooms, double area, double cap, double k) {
    const uint64_t* bits = atoms[first].bits;
    int best = -1;
    double best_delta = 0;
    for (int i = 0; i < *nbins; i++) {
        Bin* b = &(*bins)[i];
        if (b->area + area > cap) continue;
        double delta = bin_cost(union_rooms(b, bits), b->area + area, k) - bin_cost(b->rooms, b->area, k);
        if (best < 0 || delta < best_delta) {
            best = i;
            best_delta = delta;
        }
    }
    Bin* target;
    if (best >= 0 && best_delta < bin_cost(rooms, area, k)) {
        target = &(*bins)[best];
    } else {
        target = bin_new(bins, nbins);
    }
    for (int j = 0; j < count; j++) bin_add(target, atoms, first + j, bits);
}

static void split_into_bins(Bin** bins, int* nbins, const Atom* atoms, int first, int count, int rooms, double cap, double k) {
    int at = first, end = first + count;
    double area = 0;
    for (int i = first; i < end; i++) area += atoms[i].area;
    while (area > cap) {
        Bin* b = bin_new(bins, nbins);
        while (at < end && (b->n == 0 || b->area + atoms[at].area <= cap)) {
            area -= atoms[at].area;
            bin_add(b, atoms, at++, atoms[first].bits);
        }
    }
    if (at < end) assign(bins, nbins, atoms, at, end - at, rooms, area, cap, k);
}

static void make_atoms(Atlas* a, const uint64_t* rbits, int fine, int limit, int gutter, int align, Atom** out, int* nout) {
    int span = limit - gutter * 2 - 2;
    Atom* atoms = NULL;
    int n = 0;
    for (int r = 0; r < a->nregions; r++) {
        Region* rg = &a->regions[r];
        const uint64_t* bits = rbits + (size_t)r * (size_t)g_words;
        int any = 0;
        for (int i = 0; i < g_words; i++) any |= bits[i] != 0;
        if (!any || rg->pinned || rg->clustered || rg->fine != fine) continue;
        if (rg->w + gutter * 2 <= limit && rg->h + gutter * 2 <= limit) {
            atoms = xrealloc(atoms, sizeof(Atom) * (size_t)(n + 1));
            atoms[n++] = (Atom){r, -1, rg->w, rg->h, rg->page, rg->sy, rg->sx, 0, bits};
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
                atoms = xrealloc(atoms, sizeof(Atom) * (size_t)(n + 1));
                atoms[n++] = (Atom){r, a->npieces, p->w, p->h, rg->page, rg->sy + y, rg->sx + x, 0, bits};
                a->npieces++;
                rg->npieces++;
            }
        }
    }
    for (int i = 0; i < n; i++) {
        int bw = (atoms[i].w + gutter * 2 + align - 1) / align * align;
        int bh = (atoms[i].h + gutter * 2 + align - 1) / align * align;
        atoms[i].area = (double)bw * bh;
    }
    *out = atoms;
    *nout = n;
}

static void group_fine(Atlas* a, const uint64_t* rbits, int fine) {
    int gutter = a->scale < 1 ? (a->den > 2 ? a->den : 2) : 1;
    int align = a->scale < 1 ? a->den : 1;
    int limit = (int)(g_target->max_tex / (a->scale * (fine + 1)) + 1e-6);
    limit -= limit % a->den;
    Atom* atoms;
    int n;
    make_atoms(a, rbits, fine, limit, gutter, align, &atoms, &n);
    if (!n) return;
    qsort(atoms, (size_t)n, sizeof(Atom), cmp_atom);
    int num = a->num * (fine + 1);
    double k = ((double)num / a->den) * ((double)num / a->den);
    double cap = (double)limit * limit * FILL;
    Cluster* cl = NULL;
    int ncl = 0;
    for (int i = 0; i < n;) {
        int j = i;
        double area = 0;
        while (j < n && !memcmp(atoms[j].bits, atoms[i].bits, (size_t)g_words * sizeof(uint64_t))) area += atoms[j++].area;
        cl = xrealloc(cl, sizeof(Cluster) * (size_t)(ncl + 1));
        cl[ncl++] = (Cluster){i, j - i, popcount(atoms[i].bits), area};
        i = j;
    }
    qsort(cl, (size_t)ncl, sizeof(Cluster), cmp_cluster);
    Bin* bins = NULL;
    int nbins = 0;
    for (int c = 0; c < ncl; c++) split_into_bins(&bins, &nbins, atoms, cl[c].first, cl[c].count, cl[c].rooms, cap, k);
    for (int b = 0; b < nbins; b++) {
        Box* boxes = xcalloc((size_t)bins[b].n, sizeof(Box));
        for (int i = 0; i < bins[b].n; i++) {
            const Atom* at = &atoms[bins[b].atoms[i]];
            boxes[i] = (Box){at->region, at->piece, 0, 0, at->w, at->h};
            if (at->piece >= 0) {
                boxes[i].x = a->pieces[at->piece].x;
                boxes[i].y = a->pieces[at->piece].y;
            }
            a->regions[at->region].clustered = 1;
        }
        atlas_place(a, boxes, bins[b].n, -1, limit, gutter, align, num);
        free(boxes);
        free(bins[b].atoms);
        free(bins[b].bits);
    }
    free(bins);
    free(cl);
    free(atoms);
}

int atlas_group(Atlas* a, const Usage* u) {
    if (!u || !u->nrooms) return 0;
    g_words = u->words;
    uint64_t* rbits = xcalloc((size_t)a->nregions * (size_t)g_words, sizeof(uint64_t));
    for (int i = 0; i < u->nitems; i++) {
        int r = a->item_region[i];
        if (r < 0) continue;
        const uint64_t* src = usage_item(u, i);
        for (int k = 0; k < g_words; k++) rbits[(size_t)r * (size_t)g_words + (size_t)k] |= src[k];
    }
    for (int fine = 0; fine < 2; fine++) group_fine(a, rbits, fine);
    free(rbits);
    return 1;
}

void atlas_report(const Atlas* a, const Usage* u) {
    char* seen = xcalloc((size_t)(a->nsheets ? a->nsheets : 1), 1);
    long total_kb = 0, total_sheets = 0;
    int worst_kb = 0, over = 0, rooms = 0;
    for (int room = 0; room < u->nrooms; room++) {
        memset(seen, 0, (size_t)a->nsheets);
        int any = 0;
        for (int i = 0; i < u->nitems; i++) {
            if (!(usage_item(u, i)[room >> 6] >> (room & 63) & 1)) continue;
            int r = a->item_region[i];
            if (r < 0) continue;
            const Region* rg = &a->regions[r];
            any = 1;
            if (rg->split < 0) {
                seen[rg->sheet] = 1;
                continue;
            }
            for (int k = 0; k < rg->npieces; k++) seen[a->pieces[rg->first_piece + k].sheet] = 1;
        }
        if (!any) continue;
        long bytes = 0;
        int sheets = 0;
        for (int s = 0; s < a->nsheets; s++) {
            if (!seen[s]) continue;
            bytes += a->sheets[s].raw_len;
            sheets++;
        }
        int kb = (int)(bytes >> 10);
        total_kb += kb;
        total_sheets += sheets;
        if (kb > worst_kb) worst_kb = kb;
        if (kb > 440) over++;
        rooms++;
    }
    if (rooms) log_msg("rooms need %ld KB in %ld sheets on average, %d KB at most, %d of %d rooms are over 440 KB", total_kb / rooms, total_sheets / rooms, worst_kb, over, rooms);
    free(seen);
}
