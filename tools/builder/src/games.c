#include "games.h"

#include <stdlib.h>
#include <string.h>

#include "util.h"

static void set_root(Games* g, GameKind kind, const char* dir) {
    if (!g->root[kind]) g->root[kind] = xstrdup(dir);
}

int games_probe(Games* g, const char* dir) {
    char* win = path_join(dir, "data.win");
    char* ch1 = path_join(dir, "chapter1_windows");
    int has_win = file_exists(win), has_ch = dir_exists(ch1);
    free(win);
    free(ch1);
    if (has_ch) set_root(g, GAME_DELTARUNE, dir);
    else if (has_win) set_root(g, GAME_UNDERTALE, dir);
    return has_ch || has_win;
}

void games_scan(Games* g, const char* path) {
    if (games_probe(g, path)) return;
    int n = 0;
    char** files = dir_list(path, &n);
    for (int i = 0; i < n; i++) {
        char* sub = path_join(path, files[i]);
        if (dir_exists(sub)) games_probe(g, sub);
        free(sub);
    }
    str_list_free(files, n);
}

int games_count(const Games* g) { return !!g->root[GAME_UNDERTALE] + !!g->root[GAME_DELTARUNE]; }

const char* games_title(const Games* g) {
    if (g->root[GAME_UNDERTALE] && g->root[GAME_DELTARUNE]) return "Undertale & Deltarune";
    return g->root[GAME_DELTARUNE] ? "Deltarune" : "Undertale";
}

const char* game_name(GameKind kind) { return kind == GAME_DELTARUNE ? "Deltarune" : "Undertale"; }

char* games_logo_win(const Games* g, GameKind kind) {
    if (!g->root[kind]) return NULL;
    return kind == GAME_DELTARUNE ? str_fmt("%s/chapter1_windows/data.win", g->root[kind]) : path_join(g->root[kind], "data.win");
}

void games_free(Games* g) {
    for (int i = 0; i < GAME_COUNT; i++) free(g->root[i]);
    memset(g, 0, sizeof(*g));
}
