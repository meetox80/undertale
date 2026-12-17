#ifndef TB_BZ_H
#define TB_BZ_H

#include <stddef.h>
#include <stdint.h>

#include "buf.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef size_t (*BzRead)(void* ctx, uint8_t* dst, size_t n);
typedef int (*BzSink)(void* ctx, Buf* out);

int bz_stream(BzRead read, void* from, BzSink sink, void* to);

#ifdef __cplusplus
}
#endif

#endif
