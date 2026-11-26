#ifndef TB_SND0_H
#define TB_SND0_H

#include <stddef.h>
#include <stdint.h>

#include "buf.h"
#include "games.h"

int snd0_build(const Games* g, uint32_t rate, double seconds, Buf* out);
float* title_noise_pcm(const Games* g, uint32_t rate, size_t limit, size_t* count);

#endif
