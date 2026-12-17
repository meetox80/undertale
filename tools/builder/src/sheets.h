#ifndef TB_SHEETS_H
#define TB_SHEETS_H

#include "buf.h"
#include "usage.h"
#include "win.h"

typedef struct {
    int x, y, w, h;
    int sheet;
    int dx, dy;
} Piece;

typedef struct {
    int page;
    int sx, sy, w, h;
    int sheet;
    int dx, dy;
    int split;
    int first_piece;
    int npieces;
    int fine;
    int pinned;
    int clustered;
} Region;

typedef struct {
    int lw, lh;
    int w, h;
    int format;
    int stride, rows;
    int page;
    int num;
    Buf data;
    uint32_t raw_len;
    uint32_t palette[256];
    int has_palette;
    uint8_t* work;
} Sheet;

typedef struct {
    int region;
    int piece;
    int x, y, w, h;
} Box;

typedef struct {
    Region* regions;
    int nregions;
    int* item_region;
    Piece* pieces;
    int npieces;
    Sheet* sheets;
    int nsheets;
    int nsplits;
    double scale;
    int num, den;
    int grouped;
} Atlas;

typedef void (*SheetSink)(void* ctx, int index, const Sheet* s);

int atlas_build(const Win* w, double scale, Atlas* a, int jobs, const Usage* usage);
void atlas_stream(const Win* w, Atlas* a, int jobs, SheetSink sink, void* ctx);
void atlas_place(Atlas* a, Box* boxes, int nboxes, int page, int limit, int gutter, int align, int num);
int atlas_group(Atlas* a, const Usage* usage);
void atlas_report(const Atlas* a, const Usage* usage);
void sheet_encode(Sheet* s, const uint8_t* px);
int atlas_opaque_bounds(const Win* w, int page, int sx, int sy, int sw, int sh, int* bx, int* by, int* bw, int* bh);
int atlas_add_unscaled(const Win* w, Atlas* a, int page, int sx, int sy, int sw, int sh);
void atlas_free(Atlas* a);

#endif
