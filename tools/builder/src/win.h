#ifndef TB_WIN_H
#define TB_WIN_H

#include <stdint.h>

#include "buf.h"

#define WIN_MAX_CHUNKS 64

typedef struct {
    char name[5];
    uint32_t at;
    uint32_t len;
} WinChunk;

typedef struct {
    uint32_t sx, sy, sw, sh;
    int page;
    uint32_t at;
} WinItem;

typedef struct {
    uint32_t data_at;
    uint32_t size;
    int w, h;
} WinPage;

typedef struct WinFile WinFile;

typedef struct {
    Buf data;
    uint32_t size;
    WinFile* file;
    WinChunk chunks[WIN_MAX_CHUNKS];
    int nchunks;
    int bytecode;
    int major;
    WinItem* items;
    int nitems;
    WinPage* pages;
    int npages;
} Win;

int win_load(const char* path, Win* w);
int win_open(const char* path, Win* w);
void win_free(Win* w);
int win_read(const Win* w, uint32_t at, void* dst, uint32_t len);
int win_text_is(const Win* w, uint32_t at, const char* text);
uint8_t* win_texture(const Win* w, int page, int* pw, int* ph);
const WinChunk* win_chunk(const Win* w, const char* name);
uint32_t win_u32(const Win* w, uint32_t at);
uint16_t win_u16(const Win* w, uint32_t at);
uint32_t* win_list(const Win* w, uint32_t at, uint32_t* count);
int win_view_ratio(const Win* w);

#endif
