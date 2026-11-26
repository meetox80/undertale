#ifndef TB_BANNER_H
#define TB_BANNER_H

#include "buf.h"
#include "games.h"

int banner_build(const Games* g, Buf* out);
int lz11_compress(const uint8_t* in, size_t len, Buf* out);

#endif
