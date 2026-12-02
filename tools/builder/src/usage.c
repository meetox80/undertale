#include "usage.h"

#include <stdlib.h>
#include <string.h>

#include "util.h"

extern const unsigned char embedded_usage_undertale[];
extern const size_t embedded_usage_undertale_size;
extern const unsigned char embedded_usage_deltarune_chapter1[];
extern const size_t embedded_usage_deltarune_chapter1_size;

int usage_parse(const char* text, size_t len, int nitems, Usage* u) {
    memset(u, 0, sizeof *u);
    int rooms = 0;
    for (size_t i = 0; i < len; i++) {
        if (text[i] == '\n') rooms++;
    }
    if (!rooms || nitems <= 0) return 0;
    u->nrooms = rooms;
    u->words = (rooms + 63) / 64;
    u->nitems = nitems;
    u->bits = xcalloc((size_t)nitems * (size_t)u->words, sizeof(uint64_t));
    int room = 0;
    size_t i = 0;
    while (i < len && room < rooms) {
        while (i < len && text[i] != ' ' && text[i] != '\n') i++;
        while (i < len && text[i] != '\n') {
            while (i < len && text[i] == ' ') i++;
            if (i >= len || text[i] == '\n') break;
            long v = 0;
            while (i < len && text[i] >= '0' && text[i] <= '9') v = v * 10 + (text[i++] - '0');
            if (v >= 0 && v < nitems) u->bits[(size_t)v * (size_t)u->words + (size_t)(room >> 6)] |= 1ull << (room & 63);
        }
        if (i < len) i++;
        room++;
    }
    return 1;
}

int usage_for(const char* prefix, int nitems, Usage* u) {
    memset(u, 0, sizeof *u);
    if (!strcmp(prefix, "undertale")) return usage_parse((const char*)embedded_usage_undertale, embedded_usage_undertale_size, nitems, u);
    if (!strcmp(prefix, "deltarune/chapter1_windows")) {
        return usage_parse((const char*)embedded_usage_deltarune_chapter1, embedded_usage_deltarune_chapter1_size, nitems, u);
    }
    return 0;
}

const uint64_t* usage_item(const Usage* u, int item) { return u->bits + (size_t)item * (size_t)u->words; }

void usage_free(Usage* u) {
    free(u->bits);
    memset(u, 0, sizeof *u);
}
