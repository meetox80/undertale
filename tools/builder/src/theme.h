#ifndef TB_THEME_H
#define TB_THEME_H

#include <stddef.h>
#include <stdint.h>

#include "games.h"

int theme_build(const Games* g, const char* out);
uint32_t theme_hash(const void* text, size_t len);
size_t theme_clean_line(const char* raw, size_t len, char* out, size_t cap);

#endif
