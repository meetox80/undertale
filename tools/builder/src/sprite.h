#ifndef TB_SPRITE_H
#define TB_SPRITE_H

#include "image.h"
#include "win.h"

int sprite_find(const Win* w, const char* name);
int sprite_frames(const Win* w, int sprite);
uint32_t sprite_frame_item(const Win* w, int sprite, int frame);
Image* sprite_frame(const Win* w, int sprite, int frame);

#endif
