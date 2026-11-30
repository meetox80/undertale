#include "audio.h"
#include "plnk.h"
#include "sprite.h"
#include "convert.h"

#include <stdlib.h>
#include <string.h>

#include "sheets.h"
#include "target.h"
#include "util.h"
#include "win.h"

static void put32(Buf* b, size_t at, uint32_t v) {
    b->data[at] = (uint8_t)v;
    b->data[at + 1] = (uint8_t)(v >> 8);
    b->data[at + 2] = (uint8_t)(v >> 16);
    b->data[at + 3] = (uint8_t)(v >> 24);
}

static void align4(Buf* b) {
    while (b->len & 3) buf_u8(b, 0);
}

static void patch_items(Win* w, const Atlas* a) {
    for (int i = 0; i < w->nitems; i++) {
        int r = a->item_region[i];
        if (r < 0) continue;
        const Region* rg = &a->regions[r];
        uint32_t at = w->items[i].at;
        if (rg->split >= 0) {
            win_put_u16(w, at + 20, (uint16_t)(int16_t)(-(rg->split + 1)));
            continue;
        }
        win_put_u16(w, at, (uint16_t)rg->dx);
        win_put_u16(w, at + 2, (uint16_t)rg->dy);
        win_put_u16(w, at + 20, (uint16_t)rg->sheet);
    }
}

static void write_pages(Buf* out, const Atlas* a) {
    buf_put(out, "PTEX", 4);
    size_t len_at = out->len;
    buf_u32(out, 0);
    size_t body = out->len;
    buf_u32(out, (uint32_t)a->nsheets);
    size_t table = out->len;
    buf_zero(out, (size_t)a->nsheets * 48);
    for (int i = 0; i < a->nsheets; i++) {
        const Sheet* s = &a->sheets[i];
        size_t e = table + (size_t)i * 48;
        uint32_t pal_at = 0;
        if (s->has_palette) {
            align4(out);
            pal_at = (uint32_t)out->len;
            for (int k = 0; k < 256; k++) buf_u32(out, s->palette[k]);
        }
        align4(out);
        uint32_t data_at = (uint32_t)out->len;
        buf_put(out, s->data.data, s->data.len);
        put32(out, e, (uint32_t)s->lw);
        put32(out, e + 4, (uint32_t)s->lh);
        put32(out, e + 8, (uint32_t)s->w);
        put32(out, e + 12, (uint32_t)s->h);
        put32(out, e + 16, (uint32_t)s->format);
        put32(out, e + 20, (uint32_t)s->stride);
        put32(out, e + 24, (uint32_t)s->rows);
        put32(out, e + 28, data_at);
        put32(out, e + 32, (uint32_t)s->data.len);
        put32(out, e + 36, s->raw_len);
        put32(out, e + 40, pal_at);
        put32(out, e + 44, 0);
    }
    align4(out);
    put32(out, len_at, (uint32_t)(out->len - body));
}

static void write_splits(Buf* out, const Atlas* a) {
    buf_put(out, "PSPL", 4);
    size_t len_at = out->len;
    buf_u32(out, 0);
    size_t body = out->len;
    buf_u32(out, (uint32_t)a->nsplits);
    for (int s = 0; s < a->nsplits; s++) {
        const Region* rg = NULL;
        for (int r = 0; r < a->nregions; r++) {
            if (a->regions[r].split == s) {
                rg = &a->regions[r];
                break;
            }
        }
        buf_u32(out, rg ? (uint32_t)rg->npieces : 0);
        for (int k = 0; rg && k < rg->npieces; k++) {
            const Piece* p = &a->pieces[rg->first_piece + k];
            buf_u16(out, (uint16_t)p->x);
            buf_u16(out, (uint16_t)p->y);
            buf_u16(out, (uint16_t)p->w);
            buf_u16(out, (uint16_t)p->h);
            buf_u16(out, (uint16_t)p->dx);
            buf_u16(out, (uint16_t)p->dy);
            buf_u16(out, (uint16_t)p->sheet);
            buf_u16(out, 0);
        }
    }
    put32(out, len_at, (uint32_t)(out->len - body));
}

static void write_audio(Buf* out, const Win* w, const WinChunk* c) {
    uint32_t n;
    uint32_t* ptrs = win_list(w, c->at, &n);
    buf_put(out, "AUDO", 4);
    size_t len_at = out->len;
    buf_u32(out, 0);
    size_t body = out->len;
    buf_u32(out, n);
    size_t table = out->len;
    buf_zero(out, (size_t)n * 4);
    for (uint32_t i = 0; i < n; i++) {
        align4(out);
        uint32_t len = win_u32(w, ptrs[i]);
        put32(out, table + i * 4, (uint32_t)out->len);
        if (g_target->id == TARGET_NDS && len) {
            Buf wav = {0};
            if (!audio_to_nds(w->data.data + ptrs[i] + 4, len, NDS_RAM_SECONDS, &wav)) fatal("can't decode embedded sound %u", i);
            buf_u32(out, (uint32_t)wav.len);
            buf_put(out, wav.data, wav.len);
            buf_free(&wav);
            continue;
        }
        buf_put(out, w->data.data + ptrs[i], (size_t)len + 4);
    }
    align4(out);
    put32(out, len_at, (uint32_t)(out->len - body));
    free(ptrs);
}

static void write_plnk(Buf* out, const Win* w, const char* path) {
    Buf plnk = {0};
    if (!plnk_build(w, &plnk)) {
        log_msg("%s: bytecode %d can't be linked ahead of time, so the DS links it while loading", path, w->bytecode);
        return;
    }
    size_t data_at = out->len + 8;
    if (data_at % PLNK_PAGE) {
        size_t pad = (PLNK_PAGE - (data_at + 8) % PLNK_PAGE) % PLNK_PAGE;
        buf_put(out, "PADD", 4);
        buf_u32(out, (uint32_t)pad);
        buf_zero(out, pad);
    }
    buf_put(out, "PLNK", 4);
    buf_u32(out, (uint32_t)plnk.len);
    buf_put(out, plnk.data, plnk.len);
    buf_free(&plnk);
}

typedef struct {
    uint32_t font;
    int sheet;
    int x, y;
} MenuFont;

static int menu_fonts(const Win* w, Atlas* a, MenuFont* out, int cap) {
    static const char* const NAMES[] = {"fnt_maintext", "fnt_mainbig"};
    const WinChunk* fc = win_chunk(w, "FONT");
    if (!fc) return 0;
    uint32_t n;
    uint32_t* fonts = win_list(w, fc->at, &n);
    int count = 0;
    for (uint32_t i = 0; i < n && count < cap; i++) {
        uint32_t np = win_u32(w, fonts[i]);
        if (np < 4 || np >= w->data.len) continue;
        uint32_t len = win_u32(w, np - 4);
        int wanted = 0;
        for (size_t k = 0; k < sizeof NAMES / sizeof NAMES[0]; k++) wanted |= len == strlen(NAMES[k]) && !memcmp(w->data.data + np, NAMES[k], len);
        if (!wanted) continue;
        uint32_t item = win_u32(w, fonts[i] + 28);
        for (int t = 0; t < w->nitems; t++) {
            const WinItem* it = &w->items[t];
            if (it->at != item) continue;
            int sheet = atlas_add_unscaled(w, a, it->page, (int)it->sx, (int)it->sy, (int)it->sw, (int)it->sh);
            if (sheet >= 0) out[count++] = (MenuFont){i, sheet, 0, 0};
            break;
        }
    }
    free(fonts);
    return count;
}

typedef struct {
    uint32_t sprite;
    int sheet;
    int x, y, w, h;
} MenuLogo;

static int add_item_cropped(const Win* w, Atlas* a, uint32_t item, MenuLogo* m) {
    for (int t = 0; t < w->nitems; t++) {
        const WinItem* it = &w->items[t];
        if (it->at != item) continue;
        if (!atlas_opaque_bounds(w, it->page, (int)it->sx, (int)it->sy, (int)it->sw, (int)it->sh, &m->x, &m->y, &m->w, &m->h)) return -1;
        return atlas_add_unscaled(w, a, it->page, (int)it->sx + m->x, (int)it->sy + m->y, m->w, m->h);
    }
    return -1;
}

static int menu_logos(const Win* w, Atlas* a, MenuLogo* out, int cap) {
    static const char* const NAMES[] = {"spr_undertaletitle", "IMAGE_LOGO"};
    int count = 0;
    for (size_t k = 0; k < sizeof NAMES / sizeof NAMES[0] && count < cap; k++) {
        int s = sprite_find(w, NAMES[k]);
        if (s < 0) continue;
        uint32_t item = sprite_frame_item(w, s, 0);
        MenuLogo m = {(uint32_t)s, -1, 0, 0, 0, 0};
        m.sheet = item ? add_item_cropped(w, a, item, &m) : -1;
        if (m.sheet >= 0) out[count++] = m;
        else log_msg("%s doesn't fit one DS texture, so the menu draws it from the scaled sheets", NAMES[k]);
    }
    return count;
}

static void write_menu_sprites(Buf* out, const MenuLogo* f, int n) {
    buf_put(out, "PSPR", 4);
    buf_u32(out, 4 + (uint32_t)n * 16);
    buf_u32(out, (uint32_t)n);
    for (int i = 0; i < n; i++) {
        buf_u32(out, f[i].sprite);
        buf_u32(out, (uint32_t)f[i].sheet);
        buf_u16(out, (uint16_t)f[i].x);
        buf_u16(out, (uint16_t)f[i].y);
        buf_u16(out, (uint16_t)f[i].w);
        buf_u16(out, (uint16_t)f[i].h);
    }
}

static void write_menu_fonts(Buf* out, const MenuFont* f, int n) {
    buf_put(out, "PFNT", 4);
    buf_u32(out, 4 + (uint32_t)n * 12);
    buf_u32(out, (uint32_t)n);
    for (int i = 0; i < n; i++) {
        buf_u32(out, f[i].font);
        buf_u32(out, (uint32_t)f[i].sheet);
        buf_u16(out, (uint16_t)f[i].x);
        buf_u16(out, (uint16_t)f[i].y);
    }
}

int convert_win(const char* path, Buf* out, double* scale_out, int jobs) {
    Win w;
    if (!win_load(path, &w)) return 0;
    const WinChunk* txtr = win_chunk(&w, "TXTR");
    const WinChunk* audo = win_chunk(&w, "AUDO");
    uint32_t tail = (uint32_t)w.data.len;
    if (txtr && txtr->at - 8 < tail) tail = txtr->at - 8;
    if (audo && audo->at - 8 < tail) tail = audo->at - 8;
    for (int i = 0; i < w.nchunks; i++) {
        const WinChunk* c = &w.chunks[i];
        if (c->at - 8 >= tail && c != txtr && c != audo) fatal("%s: unexpected %s chunk after the textures", path, c->name);
    }
    double scale = g_target->screen_scale * win_view_ratio(&w);
    if (scale > 1) scale = 1;
    if (scale < g_target->min_scale) scale = g_target->min_scale;
    Atlas a;
    atlas_build(&w, scale, &a, jobs);
    patch_items(&w, &a);
    MenuFont fonts[2];
    int nfonts = g_target->id == TARGET_NDS && scale < 1 ? menu_fonts(&w, &a, fonts, 2) : 0;
    MenuLogo logos[2];
    int nlogos = g_target->id == TARGET_NDS && scale < 1 ? menu_logos(&w, &a, logos, 2) : 0;
    buf_put(out, w.data.data, tail);
    write_pages(out, &a);
    write_splits(out, &a);
    if (nfonts) write_menu_fonts(out, fonts, nfonts);
    if (nlogos) write_menu_sprites(out, logos, nlogos);
    if (audo) write_audio(out, &w, audo);
    if (g_target->id == TARGET_NDS) write_plnk(out, &w, path);
    put32(out, 4, (uint32_t)(out->len - 8));
    if (scale_out) *scale_out = scale;
    log_msg("%s: %d pages into %d sheets, %d split, scale %.2f", path, w.npages, a.nsheets, a.nsplits, scale);
    atlas_free(&a);
    win_free(&w);
    return 1;
}
