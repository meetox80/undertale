#ifndef TB_ASSETS_H
#define TB_ASSETS_H

#include "games.h"
#include "image.h"

int assets_build_icons(const Games* g, Buf* icon0, Buf* pic1);
int assets_build_vita_art(const Games* g, Buf* icon0, Buf* bg, Buf* startup);
int assets_build_smdh(const Games* g, Buf* out);
int assets_build_hbc_icon(const Games* g, Buf* png);
int assets_build_wiiu_art(const Games* g, Buf* icon, Buf* tv, Buf* drc);
int assets_build_ps3_art(const Games* g, Buf* icon0, Buf* pic1);
int assets_build_ps2_icon(const Games* g, Buf* sys, Buf* icn);
int assets_build_nds_banner(const Games* g, uint8_t* banner);
Image* assets_title_frame(const Games* g, int w, int h);

#endif
