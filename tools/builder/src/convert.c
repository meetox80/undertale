#include "audio.h"
#include "plnk.h"
#include "ptxt.h"
#include "image.h"
#include "sprite.h"
#include "convert.h"

#include <stdlib.h>
#include <string.h>

#include "sheets.h"
#include "target.h"
#include "util.h"
#include "win.h"

#define COPY_STEP (1u << 16)
#define SHEET_ENTRY 48
#define ITEM_LEN 22

static void set32(uint8_t* p, uint32_t v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static void set16(uint8_t* p, uint16_t v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static void put32(Pak* p, uint32_t v) {
    uint8_t b[4];
    set32(b, v);
    pak_write(p, b, 4);
}

static uint32_t tell(const Pak* p) { return (uint32_t)pak_entry_len(p); }

static void align4(Pak* p) {
    static const uint8_t zero[4];
    pak_write(p, zero, (4 - tell(p) % 4) % 4);
}

static uint32_t begin_chunk(Pak* p, const char* name) {
    pak_write(p, name, 4);
    put32(p, 0);
    return tell(p);
}

static void end_chunk(Pak* p, uint32_t body) {
    uint8_t len[4];
    set32(len, tell(p) - body);
    pak_patch(p, body - 4, len, 4);
}

static void write_chunk(Pak* p, const char* name, const Buf* b) {
    pak_write(p, name, 4);
    put32(p, (uint32_t)b->len);
    pak_write(p, b->data, b->len);
}

static void copy_range(Pak* p, const Win* w, uint32_t at, uint32_t len) {
    uint8_t* step = xmalloc(COPY_STEP);
    while (len) {
        uint32_t n = len < COPY_STEP ? len : COPY_STEP;
        if (!win_read(w, at, step, n)) fatal("can't read the game data at %u", at);
        pak_write(p, step, n);
        at += n;
        len -= n;
    }
    free(step);
}

static void patch_items(const Win* w, const Atlas* a, const WinChunk* c, uint8_t* items) {
    for (int i = 0; i < w->nitems; i++) {
        int r = a->item_region[i];
        if (r < 0) continue;
        const Region* rg = &a->regions[r];
        uint32_t at = w->items[i].at;
        if (at < c->at || (uint64_t)at + ITEM_LEN > (uint64_t)c->at + c->len) fatal("texture item %d lies outside its chunk", i);
        uint8_t* item = items + (at - c->at);
        if (rg->split >= 0) {
            set16(item + 20, (uint16_t)(int16_t)(-(rg->split + 1)));
            continue;
        }
        set16(item, (uint16_t)rg->dx);
        set16(item + 2, (uint16_t)rg->dy);
        set16(item + 20, (uint16_t)rg->sheet);
    }
}

static void write_head(Pak* p, const Win* w, const Atlas* a, uint32_t len) {
    const WinChunk* c = win_chunk(w, "TPAG");
    if (!c) {
        copy_range(p, w, 0, len);
        return;
    }
    uint8_t* items = xmalloc(c->len);
    if (!win_read(w, c->at, items, c->len)) fatal("can't read the texture items");
    patch_items(w, a, c, items);
    copy_range(p, w, 0, c->at);
    pak_write(p, items, c->len);
    copy_range(p, w, c->at + c->len, len - c->at - c->len);
    free(items);
}

typedef struct {
    Pak* pak;
    uint8_t* table;
} PageWriter;

static void write_sheet(void* ctx, int index, const Sheet* s) {
    PageWriter* pw = ctx;
    Pak* p = pw->pak;
    uint32_t pal_at = 0;
    align4(p);
    if (s->palette) {
        pal_at = tell(p);
        for (int k = 0; k < s->ncolors; k++) put32(p, s->palette[k]);
    }
    const uint32_t entry[SHEET_ENTRY / 4] = {
        (uint32_t)s->lw, (uint32_t)s->lh, (uint32_t)s->w, (uint32_t)s->h, (uint32_t)s->format, (uint32_t)s->stride,
        (uint32_t)s->rows, tell(p), (uint32_t)s->data.len, s->raw_len, pal_at, 0,
    };
    pak_write(p, s->data.data, s->data.len);
    for (int k = 0; k < SHEET_ENTRY / 4; k++) set32(pw->table + (size_t)index * SHEET_ENTRY + (size_t)k * 4, entry[k]);
}

static void write_pages(Pak* p, const Win* w, Atlas* a, int jobs) {
    uint32_t body = begin_chunk(p, "PTEX");
    put32(p, (uint32_t)a->nsheets);
    size_t table_len = (size_t)a->nsheets * SHEET_ENTRY;
    uint32_t table_at = tell(p);
    PageWriter pw = {p, xcalloc(table_len, 1)};
    pak_write(p, pw.table, table_len);
    if (g_target->id == TARGET_NDS) {
        for (int i = 0; i < a->nsheets; i++) write_sheet(&pw, i, &a->sheets[i]);
    } else {
        atlas_stream(w, a, jobs, write_sheet, &pw);
    }
    align4(p);
    pak_patch(p, table_at, pw.table, table_len);
    free(pw.table);
    end_chunk(p, body);
}

static void write_splits(Pak* p, const Atlas* a) {
    Buf out = {0};
    buf_u32(&out, (uint32_t)a->nsplits);
    for (int s = 0; s < a->nsplits; s++) {
        const Region* rg = NULL;
        for (int r = 0; r < a->nregions; r++) {
            if (a->regions[r].split == s) {
                rg = &a->regions[r];
                break;
            }
        }
        buf_u32(&out, rg ? (uint32_t)rg->npieces : 0);
        for (int k = 0; rg && k < rg->npieces; k++) {
            const Piece* q = &a->pieces[rg->first_piece + k];
            buf_u16(&out, (uint16_t)q->x);
            buf_u16(&out, (uint16_t)q->y);
            buf_u16(&out, (uint16_t)q->w);
            buf_u16(&out, (uint16_t)q->h);
            buf_u16(&out, (uint16_t)q->dx);
            buf_u16(&out, (uint16_t)q->dy);
            buf_u16(&out, (uint16_t)q->sheet);
            buf_u16(&out, 0);
        }
    }
    write_chunk(p, "PSPL", &out);
    buf_free(&out);
}

static void write_audio(Pak* p, const Win* w, const WinChunk* c) {
    uint32_t n;
    uint32_t* ptrs = win_list(w, c->at, &n);
    uint32_t body = begin_chunk(p, "AUDO");
    put32(p, n);
    uint8_t* table = xcalloc(n ? n : 1, 4);
    uint32_t table_at = tell(p);
    pak_write(p, table, (size_t)n * 4);
    for (uint32_t i = 0; i < n; i++) {
        align4(p);
        uint32_t len = win_u32(w, ptrs[i]);
        set32(table + (size_t)i * 4, tell(p));
        if (g_target->id == TARGET_NDS && len) {
            Buf wav = {0};
            if (!audio_to_nds(w->data.data + ptrs[i] + 4, len, NDS_RAM_SECONDS, &wav)) fatal("can't decode embedded sound %u", i);
            put32(p, (uint32_t)wav.len);
            pak_write(p, wav.data, wav.len);
            buf_free(&wav);
            continue;
        }
        copy_range(p, w, ptrs[i], len + 4);
    }
    align4(p);
    pak_patch(p, table_at, table, (size_t)n * 4);
    end_chunk(p, body);
    free(table);
    free(ptrs);
}

static void write_plnk(Pak* p, const Win* w, const char* path) {
    Buf plnk = {0};
    if (!plnk_build(w, &plnk)) {
        log_msg("%s: bytecode %d can't be linked ahead of time, so the DS links it while loading", path, w->bytecode);
        return;
    }
    size_t data_at = (size_t)tell(p) + 8;
    if (data_at % PLNK_PAGE) {
        Buf pad = {0};
        buf_zero(&pad, (PLNK_PAGE - (data_at + 8) % PLNK_PAGE) % PLNK_PAGE);
        write_chunk(p, "PADD", &pad);
        buf_free(&pad);
    }
    write_chunk(p, "PLNK", &plnk);
    buf_free(&plnk);
}

static void write_ptxt(Pak* p, const Win* w, uint32_t tail, const char* path) {
    Win head = *w;
    if (w->file) {
        head.data = (Buf){0};
        buf_zero(&head.data, tail);
        if (!win_read(w, 0, head.data.data, tail)) fatal("can't read %s", path);
    }
    Buf tables = {0};
    if (ptxt_build(&head, path, &tables)) write_chunk(p, "PTXT", &tables);
    buf_free(&tables);
    if (w->file) buf_free(&head.data);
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
        int wanted = 0;
        for (size_t k = 0; k < sizeof NAMES / sizeof NAMES[0]; k++) wanted |= win_text_is(w, np, NAMES[k]);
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

static void write_menu_sprites(Pak* p, const MenuLogo* f, int n) {
    Buf out = {0};
    buf_u32(&out, (uint32_t)n);
    for (int i = 0; i < n; i++) {
        buf_u32(&out, f[i].sprite);
        buf_u32(&out, (uint32_t)f[i].sheet);
        buf_u16(&out, (uint16_t)f[i].x);
        buf_u16(&out, (uint16_t)f[i].y);
        buf_u16(&out, (uint16_t)f[i].w);
        buf_u16(&out, (uint16_t)f[i].h);
    }
    write_chunk(p, "PSPR", &out);
    buf_free(&out);
}

static void write_menu_fonts(Pak* p, const MenuFont* f, int n) {
    Buf out = {0};
    buf_u32(&out, (uint32_t)n);
    for (int i = 0; i < n; i++) {
        buf_u32(&out, f[i].font);
        buf_u32(&out, (uint32_t)f[i].sheet);
        buf_u16(&out, (uint16_t)f[i].x);
        buf_u16(&out, (uint16_t)f[i].y);
    }
    write_chunk(p, "PFNT", &out);
    buf_free(&out);
}

#define LOGO_MAX_W 230
#define LOGO_MAX_H 86

static int doubled(const uint8_t* px, int w, int h) {
    if ((w & 1) || (h & 1)) return 0;
    for (int y = 0; y < h; y++) {
        const uint8_t* row = px + (size_t)y * w * 4;
        const uint8_t* src = px + (size_t)(y & ~1) * w * 4;
        for (int x = 0; x < w; x++) {
            if (memcmp(row + (size_t)x * 4, src + (size_t)(x & ~1) * 4, 4)) return 0;
        }
    }
    return 1;
}

static void menu_logo(const Win* w, Buf* out) {
    static const char* const NAMES[] = {"spr_undertaletitle", "IMAGE_LOGO"};
    for (size_t k = 0; k < sizeof NAMES / sizeof NAMES[0]; k++) {
        int s = sprite_find(w, NAMES[k]);
        if (s < 0) continue;
        uint32_t item = sprite_frame_item(w, s, 0);
        const WinItem* it = NULL;
        for (int t = 0; t < w->nitems && item; t++) {
            if (w->items[t].at == item) it = &w->items[t];
        }
        if (!it || it->page < 0 || it->page >= w->npages) continue;
        int pw, ph;
        uint8_t* page = win_texture(w, it->page, &pw, &ph);
        if (!page) fatal("can't decode texture page %d", it->page);
        int iw = (int)it->sw, ih = (int)it->sh;
        uint8_t* full = xcalloc((size_t)iw * ih, 4);
        for (int y = 0; y < ih && (int)it->sy + y < ph; y++) memcpy(full + (size_t)y * iw * 4, page + ((size_t)((int)it->sy + y) * pw + it->sx) * 4, (size_t)iw * 4);
        free(page);
        int bx = iw, by = ih, ex = -1, ey = -1;
        for (int y = 0; y < ih; y++) {
            for (int x = 0; x < iw; x++) {
                const uint8_t* q = full + ((size_t)y * iw + x) * 4;
                if (!q[3] || !(q[0] | q[1] | q[2])) continue;
                if (x < bx) bx = x;
                if (y < by) by = y;
                if (x > ex) ex = x;
                if (y > ey) ey = y;
            }
        }
        if (ex < 0) {
            free(full);
            continue;
        }
        int two = doubled(full, iw, ih);
        if (two) {
            bx &= ~1;
            by &= ~1;
            ex |= 1;
            ey |= 1;
        }
        Image* crop = img_new(ex - bx + 1, ey - by + 1);
        for (int y = 0; y < crop->h; y++) memcpy(crop->px + (size_t)y * crop->w * 4, full + ((size_t)(by + y) * iw + bx) * 4, (size_t)crop->w * 4);
        free(full);
        Image* fit = NULL;
        for (int st = 4; st >= 1 && !fit; st--) {
            if (crop->w * st > LOGO_MAX_W || crop->h * st > LOGO_MAX_H) continue;
            fit = img_new(crop->w * st, crop->h * st);
            for (int y = 0; y < fit->h; y++) {
                for (int x = 0; x < fit->w; x++) memcpy(fit->px + ((size_t)y * fit->w + x) * 4, crop->px + ((size_t)(y / st) * crop->w + x / st) * 4, 4);
            }
        }
        if (!fit && two && crop->w / 2 <= LOGO_MAX_W && crop->h / 2 <= LOGO_MAX_H) {
            fit = img_new(crop->w / 2, crop->h / 2);
            for (int y = 0; y < fit->h; y++) {
                for (int x = 0; x < fit->w; x++) memcpy(fit->px + ((size_t)y * fit->w + x) * 4, crop->px + ((size_t)(y * 2) * crop->w + x * 2) * 4, 4);
            }
        }
        if (!fit) {
            double r = (double)LOGO_MAX_W / crop->w;
            if ((double)LOGO_MAX_H / crop->h < r) r = (double)LOGO_MAX_H / crop->h;
            int fw = (int)(crop->w * r), fh = (int)(crop->h * r + 0.5);
            fit = img_resize(crop, fw > 0 ? fw : 1, fh > 0 ? fh : 1, FILTER_BOX);
        }
        img_free(crop);
        Sheet sh;
        memset(&sh, 0, sizeof sh);
        sh.lw = sh.w = fit->w;
        sh.lh = sh.h = fit->h;
        sheet_encode(&sh, fit->px);
        img_free(fit);
        buf_put(out, "MLGO", 4);
        buf_u32(out, (uint32_t)sh.w);
        buf_u32(out, (uint32_t)sh.h);
        buf_u32(out, (uint32_t)sh.stride);
        buf_u32(out, (uint32_t)sh.rows);
        buf_u32(out, sh.raw_len);
        buf_u32(out, (uint32_t)sh.data.len);
        for (int i = 0; i < 256; i++) buf_u32(out, sh.palette[i]);
        buf_put(out, sh.data.data, sh.data.len);
        buf_free(&sh.data);
        free(sh.palette);
        return;
    }
}

int convert_win(const char* path, const char* prefix, Pak* pak, Buf* menu_logo_out, int jobs) {
    Win w;
    int nds = g_target->id == TARGET_NDS;
    if (!(nds ? win_load(path, &w) : win_open(path, &w))) {
        win_free(&w);
        return 0;
    }
    const WinChunk* txtr = win_chunk(&w, "TXTR");
    const WinChunk* audo = win_chunk(&w, "AUDO");
    uint32_t tail = w.size;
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
    Usage usage;
    int profiled = nds && usage_for(prefix, w.nitems, &usage);
    atlas_build(&w, scale, &a, jobs, profiled ? &usage : NULL);
    if (profiled) usage_free(&usage);
    MenuFont fonts[2];
    int nfonts = nds && scale < 1 ? menu_fonts(&w, &a, fonts, 2) : 0;
    MenuLogo logos[2];
    int nlogos = nds && scale < 1 ? menu_logos(&w, &a, logos, 2) : 0;
    if (nds) pak_align(pak, PLNK_PAGE);
    char* name = str_fmt("%s/game.win", prefix);
    pak_begin(pak, name);
    free(name);
    write_head(pak, &w, &a, tail);
    write_pages(pak, &w, &a, jobs);
    write_splits(pak, &a);
    if (nfonts) write_menu_fonts(pak, fonts, nfonts);
    if (nlogos) write_menu_sprites(pak, logos, nlogos);
    if (audo) write_audio(pak, &w, audo);
    if (nds) write_plnk(pak, &w, path);
    if (nds || g_target->id == TARGET_PS2 || g_target->id == TARGET_WII) write_ptxt(pak, &w, tail, path);
    uint8_t total[4];
    set32(total, tell(pak) - 8);
    pak_patch(pak, 4, total, 4);
    pak_end(pak);
    if (menu_logo_out && nds) menu_logo(&w, menu_logo_out);
    log_msg("%s: %d pages into %d sheets, %d split, scale %.2f%s", path, w.npages, a.nsheets, a.nsplits, scale, a.grouped ? ", grouped by room" : "");
    atlas_free(&a);
    win_free(&w);
    return 1;
}
