#ifndef TB_USAGE_H
#define TB_USAGE_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
    int nrooms;
    int words;
    int nitems;
    uint64_t* bits;
} Usage;

int usage_parse(const char* text, size_t len, int nitems, Usage* u);
int usage_for(const char* prefix, int nitems, Usage* u);
const uint64_t* usage_item(const Usage* u, int item);
void usage_free(Usage* u);

#endif
