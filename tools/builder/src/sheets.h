#ifndef TB_SHEETS_H
#define TB_SHEETS_H

#include "buf.h"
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
} Sheet;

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
} Atlas;

int atlas_build(const Win* w, double scale, Atlas* a, int jobs);
void sheet_encode(Sheet* s, const uint8_t* px);
int atlas_opaque_bounds(const Win* w, int page, int sx, int sy, int sw, int sh, int* bx, int* by, int* bw, int* bh);
int atlas_add_unscaled(const Win* w, Atlas* a, int page, int sx, int sy, int sw, int sh);
void atlas_free(Atlas* a);

#endif
