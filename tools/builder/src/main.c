#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "audio.h"
#include "convert.h"
#include "detect.h"
#include "games.h"
#include "pak.h"
#include "plnk.h"
#include "package.h"
#include "progress.h"
#include "target.h"
#include "theme.h"
#include "ui.h"
#include "util.h"
#include "video.h"

#ifdef _WIN32
#include <windows.h>
#include <shellapi.h>
#endif

static char g_ui_title[64] = "Undertale & Deltarune builder";
#define UI_TITLE g_ui_title

static void use_target(const Target* t, const Games* g) {
    target_set(t);
    snprintf(g_ui_title, sizeof(g_ui_title), "%s for %s", g && games_count(g) ? games_title(g) : "Undertale & Deltarune", t->console);
}

typedef struct {
    const Target* target;
    const char* engine;
    const char* pak;
    int jobs;
    int pak_only;
    int usb;
    const char* movies;
} Options;

enum { PASS_COUNT, PASS_WINS, PASS_FILES };

typedef struct {
    Pak* pak;
    int pass;
    int jobs;
    int wins;
    int files;
    int done;
    const char* movies;
    char** sound_name;
    char** sound_src;
    Buf* sound_out;
    int* sound_ok;
    int sounds;
} Walk;

static int keep_file(const char* name) {
    return str_ends_with_ci(name, ".ogg") || str_ends_with_ci(name, ".dat") || str_ends_with_ci(name, ".json") || str_ends_with_ci(name, ".wav");
}

static int pak_win(Walk* w, const char* src, const char* prefix) {
    progress_span((double)w->done / w->wins, (double)(w->done + 1) / w->wins);
    Buf out = {0};
    char* name = str_fmt("%s/game.win", prefix);
    Buf logo = {0};
    int ok = convert_win(src, prefix, &out, &logo, w->jobs);
    if (!ok) fprintf(stderr, "error: can't convert %s\n", src);
    if (ok && g_target->id == TARGET_NDS) ok = pak_align(w->pak, PLNK_PAGE);
    ok = ok && pak_add(w->pak, name, out.data, out.len);
    if (ok && logo.len) {
        char* logo_name = str_fmt("%s/menu_logo.bin", prefix);
        ok = pak_add(w->pak, logo_name, logo.data, logo.len);
        free(logo_name);
    }
    buf_free(&logo);
    buf_free(&out);
    free(name);
    w->done++;
    return ok;
}

static int movies_possible(void) {
    static int known = -1;
    if (known < 0) {
        known = video_tools_found();
        if (!known) log_msg("ffmpeg and ffprobe weren't found, so the movies are left out. Install them and build again to include them.");
    }
    return known;
}

static int pak_ready_movie(Walk* w, const char* name) {
    static const char* const KINDS[] = {"utv", "wav", "ogg"};
    char* base = xstrndup(name, strlen(name) - 4);
    int ok = 1, found = 0;
    for (int i = 0; i < 3 && ok; i++) {
        char* entry = str_fmt("%s.%s", base, KINDS[i]);
        char* path = path_join(w->movies, entry);
        if (file_exists(path)) {
            found += !i;
            ok = pak_add_file(w->pak, entry, path);
        }
        free(path);
        free(entry);
    }
    if (!found) log_msg("warning: %s wasn't converted, so that movie is left out", name);
    free(base);
    return ok;
}

static int is_sound(const char* name) { return str_ends_with_ci(name, ".ogg") || str_ends_with_ci(name, ".wav"); }

static void sound_job(void* ctx, int i) {
    Walk* w = ctx;
    Buf in = {0};
    memset(&w->sound_out[i], 0, sizeof(Buf));
    w->sound_ok[i] = file_read(w->sound_src[i], &in) && audio_to_nds(in.data, in.len, 0, &w->sound_out[i]);
    buf_free(&in);
}

static int flush_sounds(Walk* w) {
    if (!w->sounds) return 1;
    w->sound_out = xcalloc((size_t)w->sounds, sizeof(Buf));
    w->sound_ok = xcalloc((size_t)w->sounds, sizeof(int));
    run_jobs_quiet(sound_job, w, w->sounds, w->jobs);
    int ok = 1;
    for (int i = 0; i < w->sounds; i++) {
        if (ok && !w->sound_ok[i]) {
            fprintf(stderr, "error: can't decode the sound %s\n", w->sound_src[i]);
            ok = 0;
        }
        ok = ok && pak_add(w->pak, w->sound_name[i], w->sound_out[i].data, w->sound_out[i].len);
        buf_free(&w->sound_out[i]);
        free(w->sound_name[i]);
        free(w->sound_src[i]);
    }
    free(w->sound_out);
    free(w->sound_ok);
    free(w->sound_name);
    free(w->sound_src);
    w->sound_out = NULL;
    w->sound_ok = NULL;
    w->sound_name = NULL;
    w->sound_src = NULL;
    w->sounds = 0;
    return ok;
}

static int pak_file(Walk* w, const char* name, const char* src) {
    if (g_target->id != TARGET_NDS || !is_sound(name)) return pak_add_file(w->pak, name, src);
    w->sound_name = xrealloc(w->sound_name, sizeof(char*) * (size_t)(w->sounds + 1));
    w->sound_src = xrealloc(w->sound_src, sizeof(char*) * (size_t)(w->sounds + 1));
    w->sound_name[w->sounds] = xstrdup(name);
    w->sound_src[w->sounds] = xstrdup(src);
    w->sounds++;
    return w->sounds < w->jobs * 4 ? 1 : flush_sounds(w);
}

static int pak_movie(Walk* w, const char* name, const char* src) {
    if (g_target->id == TARGET_NDS) {
        static int told = 0;
        if (!told++) log_msg("the DS has no movie player, so the movies are left out");
        return 1;
    }
    if (w->movies) return pak_ready_movie(w, name);
    if (!movies_possible()) return 1;
    Buf utv = {0}, ogg = {0};
    char* base = xstrndup(name, strlen(name) - 4);
    int ok = 1;
    if (video_convert(src, g_target, &utv, &ogg)) {
        char* movie = str_fmt("%s.utv", base);
        ok = pak_add(w->pak, movie, utv.data, utv.len);
        free(movie);
        if (ok && ogg.len) {
            char* sound = str_fmt("%s.ogg", base);
            ok = pak_add(w->pak, sound, ogg.data, ogg.len);
            free(sound);
        }
    } else {
        log_msg("warning: couldn't convert %s, so that movie is left out", src);
    }
    buf_free(&utv);
    buf_free(&ogg);
    free(base);
    return ok;
}

static int walk(Walk* w, const char* dir, const char* prefix, int depth) {
    int n = 0;
    char** files = dir_list(dir, &n);
    int ok = 1;
    for (int i = 0; i < n && ok; i++) {
        char* full = path_join(dir, files[i]);
        char* name = str_fmt("%s/%s", prefix, files[i]);
        if (dir_exists(full)) {
            if (depth < 3) ok = walk(w, full, name, depth + 1);
        } else if (!strcmp(files[i], "data.win")) {
            if (w->pass == PASS_COUNT) w->wins++;
            else if (w->pass == PASS_WINS) ok = pak_win(w, full, prefix);
        } else if (str_ends_with_ci(files[i], ".mp4")) {
            if (w->pass == PASS_COUNT) w->files++;
            else if (w->pass == PASS_FILES) {
                ok = pak_movie(w, name, full);
                progress_items(++w->done, w->files);
            }
        } else if (keep_file(files[i])) {
            if (w->pass == PASS_COUNT) w->files++;
            else if (w->pass == PASS_FILES) {
                ok = pak_file(w, name, full);
                progress_items(++w->done, w->files);
            }
        }
        free(full);
        free(name);
    }
    str_list_free(files, n);
    return ok;
}

static int walk_games(Walk* w, const Games* g, int pass) {
    w->pass = pass;
    w->done = 0;
    int ok = 1;
    if (ok && g->root[GAME_UNDERTALE]) ok = walk(w, g->root[GAME_UNDERTALE], "undertale", 3);
    if (ok && g->root[GAME_DELTARUNE]) ok = walk(w, g->root[GAME_DELTARUNE], "deltarune", 0);
    return ok;
}

static void target_names(char* out, size_t cap) {
    out[0] = 0;
    for (int i = 0; i < TARGET_COUNT; i++) {
        size_t n = strlen(out);
        snprintf(out + n, cap - n, "%s%s%s", i ? (i + 1 == TARGET_COUNT ? " or " : ", ") : "", target_get((TargetId)i)->name, i ? "" : " (default)");
    }
}

static void usage(void) {
    char names[200];
    target_names(names, sizeof(names));
    printf("usage: undertale-builder [game folder...] [options]\n"
           "\n"
           "Builds Undertale and Deltarune for a console from your own copies of the games.\n"
           "Give it your Undertale folder, your Deltarune folder, or a folder holding both.\n"
           "Run it without a game folder to find your Steam copies automatically and pick the console and folders in windows.\n"
           "\n"
           "options:\n"
           "  -t, --target NAME      console to build for: %s\n"
           "  -o, --out PATH         output folder (default: out); the console's own folder layout is created inside it.\n"
           "                         A path ending in .pkg (ps3) or .iso (ps2) writes that single file instead\n"
           "  --usb                  ps2 only: write a folder to start from a USB drive with uLaunchELF instead of a disc image\n"
           "  --engine FILE          use this engine file instead of the built-in one\n"
           "  --pak FILE             also write the data pack on its own (for the desktop test build)\n"
           "  --pak-only FILE        write only the data pack, without an engine\n"
           "  --jobs N               worker threads (default: all cores)\n"
           "  --movies-from DIR      take Deltarune's movies already converted from this folder instead of running ffmpeg\n"
           "  --movie-preset         print the movie width, frame rate and quality for the target and exit\n"
           "  --check                check the game folders the way a build does and exit\n"
           "  --theme DIR            write the art, font, sounds and lines the web page shows, from your copies, and exit\n"
           "  --update-engine FILE   replace only the engine inside an existing build (the console's executable or package) and exit\n",
           names);
}

static void fatal_dialog(const char* msg) {
    if (ui_is_native()) ui_message(UI_TITLE, msg, 1);
}

static int check_copy(const Games* g) {
    char reason[512];
    int kind = -1;
    for (int k = 0; k < GAME_COUNT && kind < 0; k++) {
        if (g->root[k] && crack_scan(g->root[k], reason, sizeof(reason))) kind = k;
    }
    if (kind < 0) return 1;
    const char* name = game_name((GameKind)kind);
    const char* store = steam_store_url((GameKind)kind);
    log_msg("this copy of %s looks cracked: %s", name, reason);
    if (getenv("UNDERTALE_CRACK_OK")) return 1;
    int native = ui_is_native();
    if (!native && getenv("UNDERTALE_GUI") && ui_native_available()) ui_use_native(1);
    else if (!native && !ui_stdin_is_terminal()) {
        if (!ui_native_available()) {
            fprintf(stderr, "error: this copy of %s looks cracked (%s). Buy the game on Steam: %s\n", name, reason, store);
            return 0;
        }
        ui_use_native(1);
    }
    char* text = str_fmt("This copy of %s looks cracked.\nFound: %s\n\n"
                         "You need to buy the game to use this port. Toby Fox made it, and buying it on Steam is what lets him keep "
                         "making games.",
                         name, reason);
    CrackChoice c = ui_crack_warning("Please buy the game", text);
    free(text);
    ui_use_native(native);
    if (c == CRACK_BUY) ui_open_url(store);
    if (c != CRACK_CONTINUE) {
        log_msg("stopped");
        return 0;
    }
    return 1;
}

static int choose_games(Games* g) {
    steam_find_games(g);
    int n = games_count(g);
    if (n) {
        char* q = n > 1 ? str_fmt("Found Undertale and Deltarune in your Steam library:\n%s\n%s\n\nUse these copies?", g->root[GAME_UNDERTALE], g->root[GAME_DELTARUNE])
                        : str_fmt("Found %s in your Steam library:\n%s\n\nUse this copy?", games_title(g), g->root[GAME_UNDERTALE] ? g->root[GAME_UNDERTALE] : g->root[GAME_DELTARUNE]);
        int yes = ui_yes_no(UI_TITLE, q, n > 1 ? "Use these copies" : "Use this copy", "Choose another folder");
        free(q);
        if (yes) return 1;
        games_free(g);
    }
    const char* prompt = n ? "Select your Undertale or Deltarune folder, or a folder holding both"
                           : "Steam copy not found. Select your Undertale or Deltarune folder, or a folder holding both";
    for (;;) {
        char* dir = ui_pick_folder(UI_TITLE, prompt);
        if (!dir) return 0;
        games_scan(g, dir);
        free(dir);
        if (games_count(g)) return 1;
        ui_message(UI_TITLE, "That folder does not contain Undertale or Deltarune. Pick the Undertale folder with data.win in it, or the Deltarune folder with the chapter folders.", 1);
    }
}

static int copy_pak(const char* from_path, uint64_t at, uint64_t len, const char* to_path) {
    char* dir = path_parent(to_path);
    make_dirs(dir);
    free(dir);
    FILE* from = file_open(from_path, "rb");
    FILE* to = file_open(to_path, "wb");
    int ok = from && to && file_copy_range(from, at, len, to);
    if (from) fclose(from);
    if (to && fclose(to) != 0) ok = 0;
    if (!ok) fprintf(stderr, "error: cannot write %s\n", to_path);
    return ok;
}

static int build(const Games* g, const char* out, const Options* o, char** target_out) {
    Package* pkg = NULL;
    if (!o->pak_only) {
        pkg = package_open(out, o->engine, g, o->usb);
        if (!pkg) return 2;
    }
    char* target = xstrdup(pkg ? package_data_path(pkg) : o->pak);
    char* dir = path_parent(target);
    make_dirs(dir);
    free(dir);
    FILE* f = file_open(target, "wb");
    if (!f) {
        fprintf(stderr, "error: cannot write %s\n", target);
        free(target);
        package_free(pkg);
        return 2;
    }
    uint64_t pak_at = 0, pak_len = 0;
    int ok = !pkg || package_write_head(pkg, f, &pak_at);
    Pak pak;
    int opened = ok && pak_open(&pak, f);
    ok = opened;
    if (ok && pkg) package_add_entries(pkg, &pak);
    Walk w = {&pak, PASS_COUNT, o->jobs, 0, 0, 0, o->movies};
    walk_games(&w, g, PASS_COUNT);
    log_msg("textures");
    progress_phase("textures", NULL);
    ok = ok && walk_games(&w, g, PASS_WINS);
    log_msg("audio");
    progress_phase("audio", NULL);
    ok = ok && walk_games(&w, g, PASS_FILES);
    ok = flush_sounds(&w) && ok;
    log_msg("write");
    progress_phase("write", package_write_text(pkg));
    if (opened) ok = pak_finish(&pak, &pak_len) && ok;
    ok = ok && (!pkg || package_write_tail(pkg, f, pak_at, pak_len));
    ok = fclose(f) == 0 && ok;
    if (ok && o->pak && pkg) ok = copy_pak(target, pak_at, pak_len, o->pak);
    if (ok && pkg) {
        log_msg("finish");
        progress_phase("finish", package_finish_text(pkg));
        ok = package_finish(pkg);
    }
    if (!ok) {
        fprintf(stderr, "error: cannot write %s\n", target);
        free(target);
        package_free(pkg);
        return 2;
    }
    log_msg("done (%.1f MB) -> %s", (pak_at + pak_len) / 1048576.0, pkg ? package_summary(pkg) : target);
    package_free(pkg);
    *target_out = target;
    return 0;
}

static const Target* choose_target(void) {
    const Target* avail[TARGET_COUNT];
    const char* names[TARGET_COUNT];
    int n = 0;
    for (int i = 0; i < TARGET_COUNT; i++) {
        if (!package_has_engine((TargetId)i)) continue;
        avail[n] = target_get((TargetId)i);
        names[n] = avail[n]->console;
        n++;
    }
    if (n == 0) {
        ui_message(UI_TITLE, "This builder was compiled without any console engine.", 1);
        return NULL;
    }
    if (n == 1) return avail[0];
    int pick = ui_choose(UI_TITLE, "Which console do you want to play on?", names, n);
    return pick >= 0 ? avail[pick] : NULL;
}

static int choose_ps2_boot(void) {
    static const char* const ways[] = {"Open PS2 Loader, from a disc image", "uLaunchELF, from a folder on a USB drive"};
    return ui_choose(UI_TITLE, "How do you start games on your PS2?", ways, 2);
}

static void gui_progress(void* ctx, double fraction, const char* text) {
    (void)ctx;
    ui_progress_update(fraction, text);
}

static void show_progress(void) {
    if (ui_progress_open(UI_TITLE, "Getting ready...")) progress_start(gui_progress, NULL);
    else progress_terminal();
}

static void hide_progress(void) {
    progress_stop();
    ui_progress_close();
}

static int run_interactive(Options* o) {
    ui_use_native(ui_native_available());
    set_fatal_hook(fatal_dialog);
    if (!o->target) o->target = choose_target();
    if (!o->target) return 3;
    use_target(o->target, NULL);
    log_msg("%s builder", UI_TITLE);
    if (o->target->id == TARGET_PS2 && !o->usb) {
        int way = choose_ps2_boot();
        if (way < 0) return 3;
        o->usb = way == 1;
    }
    Games g = {{NULL, NULL}};
    if (!choose_games(&g)) return 3;
    use_target(o->target, &g);
    for (int k = 0; k < GAME_COUNT; k++) {
        if (g.root[k]) log_msg("%s: %s", game_name((GameKind)k), g.root[k]);
    }
    if (!check_copy(&g)) {
        games_free(&g);
        return 3;
    }
    char* out = ui_pick_folder(UI_TITLE, package_out_prompt(o->usb));
    if (!out) {
        games_free(&g);
        return 3;
    }
    char* target = NULL;
    show_progress();
    int rc = build(&g, out, o, &target);
    hide_progress();
    if (target) {
        char* m = package_done_message(out, games_title(&g), o->usb);
        ui_message(UI_TITLE, m, 0);
        free(m);
    } else {
        ui_message(UI_TITLE, "The build failed. Run the builder from a terminal to see the details.", 1);
    }
    free(target);
    free(out);
    games_free(&g);
    return rc;
}

int main(int argc, char** argv) {
#ifdef _WIN32
    SetConsoleOutputCP(CP_UTF8);
    int wargc = 0;
    wchar_t** wargv = CommandLineToArgvW(GetCommandLineW(), &wargc);
    if (wargv) {
        argc = wargc;
        argv = xmalloc(sizeof(char*) * (size_t)(argc + 1));
        for (int i = 0; i < argc; i++) argv[i] = wide_to_utf8(wargv[i]);
        argv[argc] = NULL;
        LocalFree(wargv);
    }
#endif
    const char* out = "out";
    const char* update = NULL;
    const char* theme = NULL;
    int preset = 0;
    int check = 0;
    Options o = {NULL, NULL, NULL, cpu_count(), 0, 0, NULL};
    Games g = {{NULL, NULL}};
    int inputs = 0;
    for (int i = 1; i < argc; i++) {
        const char* a = argv[i];
        if ((!strcmp(a, "-o") || !strcmp(a, "--out")) && i + 1 < argc) out = argv[++i];
        else if ((!strcmp(a, "-t") || !strcmp(a, "--target")) && i + 1 < argc) {
            o.target = target_find(argv[++i]);
            if (!o.target) {
                char names[200];
                target_names(names, sizeof(names));
                fprintf(stderr, "error: unknown target %s (use %s)\n", argv[i], names);
                return 2;
            }
        }
        else if (!strcmp(a, "--engine") && i + 1 < argc) o.engine = argv[++i];
        else if (!strcmp(a, "--pak") && i + 1 < argc) o.pak = argv[++i];
        else if (!strcmp(a, "--jobs") && i + 1 < argc) o.jobs = atoi(argv[++i]);
        else if (!strcmp(a, "--update-engine") && i + 1 < argc) update = argv[++i];
        else if (!strcmp(a, "--usb")) o.usb = 1;
        else if (!strcmp(a, "--movies-from") && i + 1 < argc) o.movies = argv[++i];
        else if (!strcmp(a, "--movie-preset")) preset = 1;
        else if (!strcmp(a, "--check")) check = 1;
        else if (!strcmp(a, "--theme") && i + 1 < argc) theme = argv[++i];
        else if (!strcmp(a, "--pak-only") && i + 1 < argc) {
            o.pak = argv[++i];
            o.pak_only = 1;
        }
        else if (!strcmp(a, "-h") || !strcmp(a, "--help")) {
            usage();
            return 0;
        } else if (a[0] == '-') {
            fprintf(stderr, "error: unknown option %s\n", a);
            usage();
            return 2;
        } else {
            games_scan(&g, a);
            inputs++;
        }
    }
    if (o.jobs < 1) o.jobs = 1;
    if (update) return package_update_engine(update, o.engine);
    if (preset) {
        int width, fps, quality;
        video_preset(o.target ? o.target : target_get(TARGET_PSP), &width, &fps, &quality);
        printf("%d %d %d\n", width, fps, quality);
        return 0;
    }
    if (!inputs) return run_interactive(&o);
    if (o.usb && (!o.target || o.target->id != TARGET_PS2)) {
        fprintf(stderr, "error: --usb is only for the PS2\n");
        return 2;
    }
    if (!games_count(&g)) {
        fprintf(stderr, "error: no Undertale or Deltarune folder found\n");
        return 2;
    }
    if (theme) {
        int made = theme_build(&g, theme);
        games_free(&g);
        return made ? 0 : 2;
    }
    use_target(o.target ? o.target : target_get(TARGET_PSP), &g);
    for (int k = 0; k < GAME_COUNT; k++) {
        if (g.root[k]) log_msg("%s: %s", game_name((GameKind)k), g.root[k]);
    }
    if (!check_copy(&g)) {
        games_free(&g);
        return 3;
    }
    if (check) {
        games_free(&g);
        return 0;
    }
    char* target = NULL;
    progress_terminal();
    int rc = build(&g, out, &o, &target);
    progress_stop();
    free(target);
    games_free(&g);
    return rc;
}
