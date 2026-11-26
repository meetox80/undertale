#ifndef TB_DETECT_H
#define TB_DETECT_H

#include <stddef.h>

#include "games.h"

void steam_find_games(Games* found);
const char* steam_store_url(GameKind kind);
int crack_scan(const char* install_dir, char* reason, size_t reason_len);

#endif
