#ifndef TB_AUDIO_H
#define TB_AUDIO_H

#include <stddef.h>
#include <stdint.h>

#include "buf.h"

#define NDS_RAM_SECONDS 10.0

float* audio_resample(const float* in, size_t frames, int channels, uint32_t from, uint32_t to, size_t count);
float* audio_decode_mono(const uint8_t* data, size_t len, uint32_t* rate, size_t* frames);
int audio_to_nds(const uint8_t* data, size_t len, double max_ram_seconds, Buf* out);

#endif
