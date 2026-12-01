#ifndef TB_PLNK_H
#define TB_PLNK_H

#include "buf.h"
#include "win.h"

#define PLNK_VERSION 2
#define PLNK_PAGE 4096

int plnk_build(const Win* w, Buf* out);
int plnk_fuse(uint8_t* code, uint32_t len);

#endif
