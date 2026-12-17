#ifndef TB_CONVERT_H
#define TB_CONVERT_H

#include "buf.h"
#include "pak.h"

int convert_win(const char* path, const char* prefix, Pak* pak, Buf* menu_logo, int jobs);

#endif
