#ifndef TB_QOI_H
#define TB_QOI_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

uint8_t* gm_texture_decode(const uint8_t* data, size_t len, int* w, int* h);

#ifdef __cplusplus
}
#endif

#endif
