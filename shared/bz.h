#ifndef TB_BZ_H
#define TB_BZ_H

#include <stddef.h>
#include <stdint.h>

#include "buf.h"

#ifdef __cplusplus
extern "C" {
#endif

int bz_decode(const uint8_t* src, size_t len, Buf* out);

#ifdef __cplusplus
}
#endif

#endif
