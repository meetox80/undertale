#include "win.h"

#include <stdlib.h>
#include <string.h>

#include "texture.h"
#include "util.h"

#define BLOCK_BITS 14
#define BLOCK_SIZE (1u << BLOCK_BITS)
#define BLOCK_COUNT 32
#define DECODE_ROOM (5u << 20)

typedef struct {
    uint32_t tag;
    uint32_t len;
    uint8_t bytes[BLOCK_SIZE];
} Block;

struct WinFile {
    FILE* f;
    Mutex* lock;
    Block* blocks;
};

static const Block* block_at(WinFile* wf, uint32_t index) {
    Block* b = &wf->blocks[index % BLOCK_COUNT];
    if (b->tag != index + 1) {
        b->tag = 0;
        if (!file_seek(wf->f, (uint64_t)index << BLOCK_BITS)) return NULL;
        b->len = (uint32_t)fread(b->bytes, 1, BLOCK_SIZE, wf->f);
        if (!b->len) return NULL;
        b->tag = index + 1;
    }
    return b;
}

static int read_blocks(WinFile* wf, uint32_t at, uint8_t* dst, uint32_t len) {
    while (len) {
        const Block* b = block_at(wf, at >> BLOCK_BITS);
        uint32_t from = at & (BLOCK_SIZE - 1);
        if (!b || from >= b->len) return 0;
        uint32_t n = b->len - from < len ? b->len - from : len;
        memcpy(dst, b->bytes + from, n);
        dst += n;
        at += n;
        len -= n;
    }
    return 1;
}

int win_read(const Win* w, uint32_t at, void* dst, uint32_t len) {
    if ((uint64_t)at + len > w->size) return 0;
    if (!w->file) {
        memcpy(dst, w->data.data + at, len);
        return 1;
    }
    WinFile* wf = w->file;
    mutex_lock(wf->lock);
    int ok = len < BLOCK_SIZE ? read_blocks(wf, at, dst, len) : file_seek(wf->f, at) && fread(dst, 1, len, wf->f) == len;
    mutex_unlock(wf->lock);
    return ok;
}

uint32_t win_u32(const Win* w, uint32_t at) {
    uint8_t p[4];
    if (!win_read(w, at, p, 4)) return 0;
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

uint16_t win_u16(const Win* w, uint32_t at) {
    uint8_t p[2];
    if (!win_read(w, at, p, 2)) return 0;
    return (uint16_t)(p[0] | (p[1] << 8));
}

int win_text_is(const Win* w, uint32_t at, const char* text) {
    uint32_t n = (uint32_t)strlen(text);
    char found[256];
    if (at < 4 || n > sizeof found || win_u32(w, at - 4) != n || !win_read(w, at, found, n)) return 0;
    return !memcmp(found, text, n);
}

uint32_t* win_list(const Win* w, uint32_t at, uint32_t* count) {
    uint32_t n = win_u32(w, at);
    *count = 0;
    if ((uint64_t)at + 4 + (uint64_t)n * 4 > w->size) return NULL;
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
        uint8_t h[8];
        if (!win_read(w, p, h, 8)) break;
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
        uint8_t h[24] = {0};
        win_read(w, data, h, limit - data < sizeof h ? limit - data : (uint32_t)sizeof h);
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

static int parse(Win* w) {
    uint8_t head[12];
    if (w->size < 16 || !win_read(w, 0, head, 4) || memcmp(head, "FORM", 4)) return 0;
    uint32_t end = 8 + win_u32(w, 4);
    if (end > w->size) end = w->size;
    for (uint32_t p = 8; p + 8 <= end && w->nchunks < WIN_MAX_CHUNKS;) {
        WinChunk* c = &w->chunks[w->nchunks++];
        win_read(w, p, c->name, 4);
        c->name[4] = 0;
        c->at = p + 8;
        c->len = win_u32(w, p + 4);
        p += 8 + c->len;
    }
    const WinChunk* gen = win_chunk(w, "GEN8");
    if (gen) {
        w->bytecode = win_u16(w, gen->at) >> 8;
        w->major = (int)win_u32(w, gen->at + 44);
    }
    load_pages(w);
    load_items(w);
    return 1;
}

int win_load(const char* path, Win* w) {
    memset(w, 0, sizeof *w);
    if (!file_read(path, &w->data)) return 0;
    w->size = (uint32_t)w->data.len;
    return parse(w);
}

int win_open(const char* path, Win* w) {
    memset(w, 0, sizeof *w);
    FILE* f = file_open(path, "rb");
    if (!f) return 0;
    uint64_t len = 0;
    if (!file_length(f, &len) || len > UINT32_MAX) {
        fclose(f);
        return 0;
    }
    setvbuf(f, NULL, _IONBF, 0);
    w->size = (uint32_t)len;
    w->file = xcalloc(1, sizeof(WinFile));
    w->file->f = f;
    w->file->lock = mutex_new();
    w->file->blocks = xcalloc(BLOCK_COUNT, sizeof(Block));
    return parse(w);
}

void win_free(Win* w) {
    if (w->file) {
        fclose(w->file->f);
        mutex_free(w->file->lock);
        free(w->file->blocks);
        free(w->file);
    }
    buf_free(&w->data);
    free(w->items);
    free(w->pages);
    memset(w, 0, sizeof *w);
}

typedef struct {
    const Win* w;
    uint32_t at;
} PageSource;

static int read_page(void* ctx, size_t at, uint8_t* dst, size_t n) {
    const PageSource* p = ctx;
    return win_read(p->w, p->at + (uint32_t)at, dst, (uint32_t)n);
}

uint8_t* win_texture(const Win* w, int page, int* pw, int* ph) {
    if (page < 0 || page >= w->npages) return NULL;
    const WinPage* pg = &w->pages[page];
    PageSource source = {w, pg->data_at};
    uint8_t* px = texture_decode(read_page, &source, pg->size, pw, ph);
    if (!px) {
        void* pixels = xmalloc((size_t)pg->w * (size_t)pg->h * 4);
        free(xmalloc(DECODE_ROOM));
        free(pixels);
    }
    return px;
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
