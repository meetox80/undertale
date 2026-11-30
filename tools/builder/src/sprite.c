#include "sprite.h"

#include <stdlib.h>
#include <string.h>

#include "qoi.h"

static int name_is(const Win* w, uint32_t at, const char* name) {
    size_t n = strlen(name);
    return at >= 4 && win_u32(w, at - 4) == n && (size_t)at + n <= w->data.len && !memcmp(w->data.data + at, name, n);
}

static uint32_t sprite_at(const Win* w, int sprite) {
    const WinChunk* c = win_chunk(w, "SPRT");
    if (!c || sprite < 0 || (uint32_t)sprite >= win_u32(w, c->at)) return 0;
    return win_u32(w, c->at + 4 + (uint32_t)sprite * 4);
}

static uint32_t frame_list(const Win* w, uint32_t p) {
    uint32_t q = p + 56;
    if (win_u32(w, q) == 0xFFFFFFFFu) {
        uint32_t version = win_u32(w, q + 4);
        q += 12;
        if (w->major >= 2) {
            q += 8;
            if (version >= 2) q += 4;
            if (version >= 3) q += 4;
        }
    }
    return q;
}

int sprite_find(const Win* w, const char* name) {
    const WinChunk* c = win_chunk(w, "SPRT");
    if (!c) return -1;
    uint32_t n = win_u32(w, c->at);
    for (uint32_t i = 0; i < n; i++) {
        if (name_is(w, win_u32(w, win_u32(w, c->at + 4 + i * 4)), name)) return (int)i;
    }
    return -1;
}

int sprite_frames(const Win* w, int sprite) {
    uint32_t p = sprite_at(w, sprite);
    return p ? (int)win_u32(w, frame_list(w, p)) : 0;
}

static Image* item_image(const Win* w, uint32_t at) {
    int sx = win_u16(w, at), sy = win_u16(w, at + 2), sw = win_u16(w, at + 4), sh = win_u16(w, at + 6);
    int tx = win_u16(w, at + 8), ty = win_u16(w, at + 10), tw = win_u16(w, at + 12), th = win_u16(w, at + 14);
    int bw = win_u16(w, at + 16), bh = win_u16(w, at + 18), page = (int16_t)win_u16(w, at + 20);
    if (page < 0 || page >= w->npages || !sw || !sh || !tw || !th || !bw || !bh) return NULL;
    const WinPage* pg = &w->pages[page];
    int pw, ph;
    uint8_t* px = gm_texture_decode(w->data.data + pg->data_at, pg->size, &pw, &ph);
    if (!px) return NULL;
    Image* out = img_new(bw, bh);
    for (int y = 0; y < th; y++) {
        int fy = sy + y * sh / th, dy = ty + y;
        if (fy >= ph || dy >= bh) continue;
        for (int x = 0; x < tw; x++) {
            int fx = sx + x * sw / tw, dx = tx + x;
            if (fx >= pw || dx >= bw) continue;
            memcpy(out->px + ((size_t)dy * bw + dx) * 4, px + ((size_t)fy * pw + fx) * 4, 4);
        }
    }
    free(px);
    return out;
}

uint32_t sprite_frame_item(const Win* w, int sprite, int frame) {
    uint32_t p = sprite_at(w, sprite);
    if (!p || frame < 0 || frame >= sprite_frames(w, sprite)) return 0;
    return win_u32(w, frame_list(w, p) + 4 + (uint32_t)frame * 4);
}

Image* sprite_frame(const Win* w, int sprite, int frame) {
    uint32_t p = sprite_at(w, sprite);
    if (!p || frame < 0 || frame >= sprite_frames(w, sprite)) return NULL;
    return item_image(w, win_u32(w, frame_list(w, p) + 4 + (uint32_t)frame * 4));
}
