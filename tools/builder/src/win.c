#include "win.h"

#include <stdlib.h>
#include <string.h>

#include "util.h"

uint32_t win_u32(const Win* w, uint32_t at) {
    if ((size_t)at + 4 > w->data.len) return 0;
    const uint8_t* p = w->data.data + at;
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

uint16_t win_u16(const Win* w, uint32_t at) {
    if ((size_t)at + 2 > w->data.len) return 0;
    return (uint16_t)(w->data.data[at] | (w->data.data[at + 1] << 8));
}

void win_put_u16(Win* w, uint32_t at, uint16_t v) {
    w->data.data[at] = (uint8_t)v;
    w->data.data[at + 1] = (uint8_t)(v >> 8);
}

uint32_t* win_list(const Win* w, uint32_t at, uint32_t* count) {
    uint32_t n = win_u32(w, at);
    *count = 0;
    if ((size_t)at + 4 + (size_t)n * 4 > w->data.len) return NULL;
    uint32_t* out = xmalloc((size_t)(n ? n : 1) * 4);
    for (uint32_t i = 0; i < n; i++) out[i] = win_u32(w, at + 4 + i * 4);
    *count = n;
    return out;
}

const WinChunk* win_chunk(const Win* w, const char* name) {
    for (int i = 0; i < w->nchunks; i++) {
        if (!memcmp(w->chunks[i].name, name, 4)) return &w->chunks[i];
    }
    return NULL;
}

static uint32_t png_size(const Win* w, uint32_t at, uint32_t limit) {
    uint32_t p = at + 8;
    while (p + 12 <= limit) {
        const uint8_t* h = w->data.data + p;
        uint32_t len = ((uint32_t)h[0] << 24) | ((uint32_t)h[1] << 16) | ((uint32_t)h[2] << 8) | h[3];
        p += 12 + len;
        if (!memcmp(h + 4, "IEND", 4)) return p - at;
    }
    return limit - at;
}

static void load_pages(Win* w) {
    const WinChunk* c = win_chunk(w, "TXTR");
    if (!c) return;
    uint32_t n;
    uint32_t* ptrs = win_list(w, c->at, &n);
    if (!ptrs) return;
    uint32_t stride = n >= 2 ? ptrs[1] - ptrs[0] : (w->major >= 2 ? 12 : 8);
    w->pages = xcalloc(n ? n : 1, sizeof(WinPage));
    w->npages = (int)n;
    uint32_t limit = c->at + c->len;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t data = win_u32(w, ptrs[i] + stride - 4);
        WinPage* pg = &w->pages[i];
        pg->data_at = data;
        uint32_t next = limit;
        for (uint32_t j = 0; j < n; j++) {
            uint32_t d = win_u32(w, ptrs[j] + stride - 4);
            if (d > data && d < next) next = d;
        }
        const uint8_t* h = w->data.data + data;
        if (!memcmp(h, "\x89PNG", 4)) {
            pg->w = (int)(((uint32_t)h[16] << 24) | (h[17] << 16) | (h[18] << 8) | h[19]);
            pg->h = (int)(((uint32_t)h[20] << 24) | (h[21] << 16) | (h[22] << 8) | h[23]);
            pg->size = png_size(w, data, next);
        } else {
            pg->w = h[4] | (h[5] << 8);
            pg->h = h[6] | (h[7] << 8);
            pg->size = stride >= 16 ? win_u32(w, ptrs[i] + 8) : next - data;
            if (!pg->size || pg->size > next - data) pg->size = next - data;
        }
    }
    free(ptrs);
}

static void load_items(Win* w) {
    const WinChunk* c = win_chunk(w, "TPAG");
    if (!c) return;
    uint32_t n;
    uint32_t* ptrs = win_list(w, c->at, &n);
    if (!ptrs) return;
    w->items = xcalloc(n ? n : 1, sizeof(WinItem));
    w->nitems = (int)n;
    for (uint32_t i = 0; i < n; i++) {
        WinItem* it = &w->items[i];
        it->at = ptrs[i];
        it->sx = win_u16(w, ptrs[i]);
        it->sy = win_u16(w, ptrs[i] + 2);
        it->sw = win_u16(w, ptrs[i] + 4);
        it->sh = win_u16(w, ptrs[i] + 6);
        it->page = (int16_t)win_u16(w, ptrs[i] + 20);
    }
    free(ptrs);
}

int win_load(const char* path, Win* w) {
    memset(w, 0, sizeof *w);
    if (!file_read(path, &w->data)) return 0;
    if (w->data.len < 16 || memcmp(w->data.data, "FORM", 4)) return 0;
    uint32_t end = 8 + win_u32(w, 4);
    if (end > w->data.len) end = (uint32_t)w->data.len;
    for (uint32_t p = 8; p + 8 <= end && w->nchunks < WIN_MAX_CHUNKS;) {
        WinChunk* c = &w->chunks[w->nchunks++];
        memcpy(c->name, w->data.data + p, 4);
        c->name[4] = 0;
        c->at = p + 8;
        c->len = win_u32(w, p + 4);
        p += 8 + c->len;
    }
    const WinChunk* gen = win_chunk(w, "GEN8");
    if (gen) {
        w->bytecode = w->data.data[gen->at + 1];
        w->major = (int)win_u32(w, gen->at + 44);
    }
    load_pages(w);
    load_items(w);
    return 1;
}

void win_free(Win* w) {
    buf_free(&w->data);
    free(w->items);
    free(w->pages);
    memset(w, 0, sizeof *w);
}

int win_view_ratio(const Win* w) {
    const WinChunk* c = win_chunk(w, "ROOM");
    if (!c) return 1;
    uint32_t n;
    uint32_t* rooms = win_list(w, c->at, &n);
    int votes[5] = {0};
    for (uint32_t i = 0; i < n; i++) {
        uint32_t vn;
        uint32_t* views = win_list(w, win_u32(w, rooms[i] + 44), &vn);
        for (uint32_t k = 0; k < vn; k++) {
            uint32_t v = views[k];
            if (!win_u32(w, v)) continue;
            uint32_t vw = win_u32(w, v + 12), pw = win_u32(w, v + 28);
            if (vw && pw && pw % vw == 0 && pw / vw <= 4) votes[pw / vw]++;
            break;
        }
        free(views);
    }
    free(rooms);
    int best = 1;
    for (int r = 1; r <= 4; r++) {
        if (votes[r] > votes[best]) best = r;
    }
    return best;
}
