#ifndef TB_PAK_H
#define TB_PAK_H

#include <stdint.h>
#include <stdio.h>

#include "util.h"

typedef struct {
    char* name;
    uint64_t offset;
    uint64_t size;
} PakEntry;

typedef struct {
    FILE* f;
    PakEntry* entries;
    int count;
    uint64_t base;
    uint64_t pos;
    int failed;
} Pak;

int pak_open(Pak* p, FILE* f);
int pak_align(Pak* p, uint32_t to);
int pak_begin(Pak* p, const char* name);
int pak_write(Pak* p, const void* data, size_t len);
int pak_patch(Pak* p, uint64_t at, const void* data, size_t len);
uint64_t pak_entry_len(const Pak* p);
int pak_end(Pak* p);
int pak_add(Pak* p, const char* name, const void* data, size_t len);
int pak_add_file(Pak* p, const char* name, const char* path);
int pak_finish(Pak* p, uint64_t* total);

typedef struct {
    Buf part[8];
} Pbp;

int pbp_read(const uint8_t* data, size_t len, Pbp* out);
int pbp_write_head(const Pbp* p, FILE* f);
void pbp_free(Pbp* p);

typedef struct {
    const char* key;
    int is_int;
    uint32_t ival;
    const char* sval;
    uint32_t max;
} SfoEntry;

void sfo_build(const char* title, Buf* out);
void sfo_write(const SfoEntry* entries, int count, Buf* out);
int sfo_retitle(const uint8_t* sfo, size_t len, const char* title, Buf* out);

typedef struct {
    Buf head;
    Buf body;
} Exe3dsx;

int x3dsx_read(const uint8_t* data, size_t len, Exe3dsx* out);
int x3dsx_write(const Exe3dsx* x, const Buf* smdh, FILE* f);
void x3dsx_free(Exe3dsx* x);

#endif
