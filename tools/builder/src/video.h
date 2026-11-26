#ifndef TB_VIDEO_H
#define TB_VIDEO_H

#include "buf.h"
#include "target.h"

int video_tools_found(void);
int video_convert(const char* src, const Target* t, Buf* utv, Buf* ogg);
void video_preset(const Target* t, int* width, int* fps, int* quality);

#endif
