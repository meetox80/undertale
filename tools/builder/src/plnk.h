#ifndef TB_PLNK_H
#define TB_PLNK_H

#include "buf.h"
#include "win.h"

#define PLNK_VERSION 1
#define PLNK_PAGE 4096

int plnk_build(const Win* w, Buf* out);

#endif
