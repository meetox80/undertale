#ifndef TB_FONT_H
#define TB_FONT_H

#include "buf.h"
#include "win.h"

int font_truetype(const Win* w, const char* name, const char* family, Buf* out);

#endif
