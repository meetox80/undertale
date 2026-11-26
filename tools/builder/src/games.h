#ifndef TB_GAMES_H
#define TB_GAMES_H

typedef enum { GAME_UNDERTALE, GAME_DELTARUNE, GAME_COUNT } GameKind;

typedef struct {
    char* root[GAME_COUNT];
} Games;

int games_probe(Games* g, const char* dir);
void games_scan(Games* g, const char* path);
int games_count(const Games* g);
const char* games_title(const Games* g);
const char* game_name(GameKind kind);
char* games_logo_win(const Games* g, GameKind kind);
void games_free(Games* g);

#endif
