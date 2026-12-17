#ifndef TB_TEXTURE_H
#define TB_TEXTURE_H

#include <stddef.h>
#include <stdint.h>

typedef int (*TextureSource)(void* ctx, size_t at, uint8_t* dst, size_t n);

uint8_t* texture_decode(TextureSource source, void* ctx, size_t len, int* w, int* h);

#endif
