#include "theme.h"

#include <stdlib.h>
#include <string.h>

#include "font.h"
#include "image.h"
#include "sprite.h"
#include "util.h"
#include "win.h"

typedef struct {
    const char* key;
    const char* sprite;
} Picture;

typedef struct {
    const char* key;
    const char* sound;
} Voice;

typedef struct {
    const char* key;
    uint32_t hash;
    const char* id;
} Line;

typedef struct {
    const char* tag;
    const char* data;
    const char* font;
    const char* family;
    const char* music;
    const char* language;
    const Picture* pictures;
    const Voice* voices;
    const Line* lines;
} Source;

static const Picture UT_PICTURES[] = {
    {"logo", "spr_undertaletitle"},
    {"heart", "spr_heart"},
    {"exclaim", "spr_exclamationpoint"},
    {"savepoint", "spr_savepoint"},
    {"flowey", "spr_floweynice"},
    {"toriel", "spr_torielboss_neutral"},
    {"papyrus", "spr_papyrushead_confident"},
    {"sans", "spr_sans_d"},
    {"papyrusbody", "spr_papyrus_d"},
    {"sansface", "spr_sansb_face"},
    {"walk", "spr_maincharar"},
    {"dog", "spr_tobdogl"},
    {"dogsleep", "spr_tobdog_sleep_trash"},
    {NULL, NULL},
};

static const Voice UT_VOICES[] = {
    {"move", "snd_squeak"},
    {"select", "snd_select"},
    {"save", "snd_save"},
    {"hurt", "snd_hurt1"},
    {"done", "snd_levelup"},
    {"flowey", "snd_floweytalk1"},
    {"narrator", "snd_textnoise"},
    {"toriel", "snd_txttor"},
    {"papyrus", "snd_txtpap"},
    {"sans", "snd_txtsans"},
    {"bark", "snd_dogsalad"},
    {NULL, NULL},
};

static const Line UT_LINES[] = {
    {"welcome", 0x9dd811abu, NULL},
    {"saved", 0x1438ec7au, NULL},
    {"build", 0xa16e01d1u, NULL},
    {"done", 0x7c52ab1bu, NULL},
    {"failed", 0x9bc90a12u, NULL},
    {"determined", 0x6272e68du, NULL},
    {"sans", 0xb4777db5u, NULL},
    {"sans2", 0xed26ba7du, NULL},
    {"sans3", 0x9b818190u, NULL},
    {"flowey2", 0xf864a2feu, NULL},
    {"flowey3", 0x40876f43u, NULL},
    {"toriel2", 0xe1ba12abu, NULL},
    {"toriel3", 0x32bd9217u, NULL},
    {"papyrus2", 0x90a502a5u, NULL},
    {"papyrus3", 0x35c4105au, NULL},
    {"dog", 0xd41250b2u, NULL},
    {NULL, 0, NULL},
};

static const Picture DR_PICTURES[] = {
    {"logo", "IMAGE_LOGO"},
    {"heart", "spr_heart"},
    {"exclaim", "spr_exc"},
    {"dogsleep", "spr_dog_sleep"},
    {"savepoint", "spr_savepoint"},
    {"ralsei", "spr_ralseid"},
    {"susie", "spr_susied_dark"},
    {"ralseiface", "spr_face_r_nohat"},
    {"susieface", "spr_face_susie_alt"},
    {"walk", "spr_krisr_dark"},
    {"walksusie", "spr_susier_dark"},
    {"walkralsei", "spr_ralseir"},
    {NULL, NULL},
};

static const Voice DR_VOICES[] = {
    {"move", "snd_menumove"},
    {"select", "snd_select"},
    {"save", "snd_save"},
    {"hurt", "snd_hurt1"},
    {"done", "snd_power"},
    {"ralsei", "snd_txtral"},
    {"susie", "snd_txtsus"},
    {NULL, NULL},
};

static const Line DR_LINES[] = {
    {"welcome", 0, "obj_darkcastle_event_slash_Step_0_gml_611_0"},
    {"saved", 0, "obj_savepoint_slash_Other_10_gml_58_0"},
    {"build", 0, "obj_kingcutscene_slash_Step_0_gml_2372_0"},
    {"done", 0, "obj_dummyenemy_slash_Step_0_gml_338_0"},
    {"failed", 0, "obj_npc_facing_slash_Other_10_gml_29_0"},
    {"ralsei2", 0, "obj_dummyenemy_slash_Step_0_gml_714_0"},
    {"ralsei3", 0, "obj_readable_room1_slash_Other_10_gml_431_0"},
    {"susie", 0, "obj_npc_susiedark_slash_Other_10_gml_13_0"},
    {"susie2", 0, "obj_npc_susiedark_slash_Other_10_gml_14_0"},
    {"susie3", 0, "obj_dustpile_susie_slash_Step_0_gml_201_0"},
    {NULL, 0, NULL},
};

static const Source SOURCES[GAME_COUNT] = {
    [GAME_UNDERTALE] = {"undertale", "data.win", "fnt_main", "Determination", "mus_menu0.ogg", NULL, UT_PICTURES, UT_VOICES, UT_LINES},
    [GAME_DELTARUNE] = {"deltarune", "chapter1_windows/data.win", "fnt_main", "Dark World", "mus/AUDIO_DRONE.ogg", "chapter1_windows/lang/lang_en.json",
                        DR_PICTURES, DR_VOICES, DR_LINES},
};

uint32_t theme_hash(const void* text, size_t len) {
    const uint8_t* p = text;
    uint32_t h = 0x811c9dc5u;
    for (size_t i = 0; i < len; i++) h = (h ^ p[i]) * 0x01000193u;
    return h;
}

size_t theme_clean_line(const char* raw, size_t len, char* out, size_t cap) {
    size_t n = 0;
    while (len && (raw[len - 1] == '/' || raw[len - 1] == '%')) len--;
    for (size_t i = 0; i < len && n + 1 < cap; i++) {
        char c = raw[i];
        if (c == '^' && i + 1 < len && raw[i + 1] >= '0' && raw[i + 1] <= '9') {
            i++;
        } else if (c == '\\' && i + 1 < len) {
            char code = raw[i + 1];
            if (code == '[') {
                while (i < len && raw[i] != ']') i++;
            } else {
                i += strchr("EcTMSf", code) ? 2 : 1;
            }
        } else if (c == '&' || c == '#') {
            out[n++] = '\n';
        } else {
            out[n++] = c;
        }
    }
    while (n && (out[n - 1] == ' ' || out[n - 1] == '\n')) n--;
    out[n] = 0;
    return n;
}

static void put_text(Buf* b, const char* s) { buf_put(b, s, strlen(s)); }

static void put_json(Buf* b, const char* s) {
    buf_u8(b, '"');
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (c == '"' || c == '\\') {
            buf_u8(b, '\\');
            buf_u8(b, c);
        } else if (c < 0x20) {
            char* e = str_fmt("\\u%04x", c);
            put_text(b, e);
            free(e);
        } else {
            buf_u8(b, c);
        }
    }
    buf_u8(b, '"');
}

static void put_member(Buf* b, int* count, const char* key) {
    if ((*count)++) buf_u8(b, ',');
    put_json(b, key);
    buf_u8(b, ':');
}

static int save(const char* out, const char* tag, const char* file, const Buf* data) {
    char* dir = path_join(out, tag);
    char* path = path_join(dir, file);
    int ok = make_dirs(dir) && file_write(path, data->data, data->len);
    free(path);
    free(dir);
    return ok;
}

static void put_file(Buf* b, const char* tag, const char* file) {
    char* path = str_fmt("%s/%s", tag, file);
    put_json(b, path);
    free(path);
}

static Image* trimmed(Image* img) {
    int x0 = img->w, y0 = img->h, x1 = 0, y1 = 0;
    for (int y = 0; y < img->h; y++) {
        for (int x = 0; x < img->w; x++) {
            const uint8_t* p = img->px + ((size_t)y * img->w + x) * 4;
            if (!p[3] || !(p[0] | p[1] | p[2])) continue;
            if (x < x0) x0 = x;
            if (y < y0) y0 = y;
            if (x >= x1) x1 = x + 1;
            if (y >= y1) y1 = y + 1;
        }
    }
    if (x1 <= x0 || y1 <= y0) return img;
    Image* out = img_crop(img, x0, y0, x1, y1);
    img_free(img);
    return out;
}

static void pictures(const Win* w, const Source* s, const char* out, Buf* json) {
    int count = 0;
    put_text(json, "\"images\":{");
    for (const Picture* p = s->pictures; p->key; p++) {
        int sprite = sprite_find(w, p->sprite);
        int frames = sprite < 0 ? 0 : sprite_frames(w, sprite);
        if (frames > 16) frames = 16;
        Image* strip = NULL;
        int fw = 0, fh = 0, have = 0;
        for (int i = 0; i < frames; i++) {
            Image* f = sprite_frame(w, sprite, i);
            if (!f) break;
            if (!strip) {
                fw = f->w;
                fh = f->h;
                strip = img_new(fw * frames, fh);
            }
            img_paste(strip, f, i * fw, 0);
            img_free(f);
            have++;
        }
        if (!strip) continue;
        if (!strcmp(p->key, "logo")) {
            strip = trimmed(strip);
            fw = strip->w;
            fh = strip->h;
        }
        char* file = str_fmt("%s.png", p->key);
        Buf png = {0};
        if (png_encode(strip, 1, &png) && save(out, s->tag, file, &png)) {
            put_member(json, &count, p->key);
            put_text(json, "{\"file\":");
            put_file(json, s->tag, file);
            char* rest = str_fmt(",\"w\":%d,\"h\":%d,\"frames\":%d}", fw, fh, have);
            put_text(json, rest);
            free(rest);
        }
        buf_free(&png);
        free(file);
        img_free(strip);
    }
    buf_u8(json, '}');
}

static uint32_t find_sound(const Win* w, const char* name) {
    const WinChunk* c = win_chunk(w, "SOND");
    if (!c) return 0;
    uint32_t n = win_u32(w, c->at);
    for (uint32_t i = 0; i < n; i++) {
        uint32_t p = win_u32(w, c->at + 4 + i * 4);
        if (p && win_text_is(w, win_u32(w, p), name)) return p;
    }
    return 0;
}

static int read_range(const Win* w, uint32_t at, uint32_t len, Buf* out) {
    if ((uint64_t)at + len > w->size) return 0;
    buf_reserve(out, len);
    if (!win_read(w, at, out->data + out->len, len)) return 0;
    out->len += len;
    return 1;
}

static int embedded_audio(const Win* w, int index, Buf* out) {
    const WinChunk* c = win_chunk(w, "AUDO");
    if (!c || index < 0 || (uint32_t)index >= win_u32(w, c->at)) return 0;
    uint32_t p = win_u32(w, c->at + 4 + (uint32_t)index * 4);
    uint32_t len = win_u32(w, p);
    return len && read_range(w, p + 4, len, out);
}

static int read_sound(const Win* w, const char* dir, const char* name, Buf* out) {
    uint32_t p = find_sound(w, name);
    if (!p) return 0;
    uint32_t flags = win_u32(w, p + 4);
    int group = (int)win_u32(w, p + 28), audio = (int)win_u32(w, p + 32);
    if ((flags & 3) && audio >= 0) {
        if (group <= 0) return embedded_audio(w, audio, out);
        char* file = str_fmt("%s/audiogroup%d.dat", dir, group);
        Win pack;
        int ok = win_open(file, &pack) && embedded_audio(&pack, audio, out);
        win_free(&pack);
        free(file);
        return ok;
    }
    uint32_t at = win_u32(w, p + 12);
    uint32_t len = at >= 4 ? win_u32(w, at - 4) : 0;
    char name_of[256] = {0};
    if (!len || len > 255 || !win_read(w, at, name_of, len)) return 0;
    char* file = xstrdup(name_of);
    char* full = strchr(file, '.') ? path_join(dir, file) : str_fmt("%s/%s.ogg", dir, file);
    int ok = file_exists(full) && file_read(full, out);
    free(full);
    free(file);
    return ok;
}

static const char* audio_extension(const Buf* b) { return b->len > 4 && !memcmp(b->data, "OggS", 4) ? "ogg" : "wav"; }

static void sounds(const Win* w, const Source* s, const char* dir, const char* out, Buf* json) {
    int count = 0;
    put_text(json, ",\"sounds\":{");
    for (const Voice* v = s->voices; v->key; v++) {
        Buf data = {0};
        if (read_sound(w, dir, v->sound, &data)) {
            char* file = str_fmt("snd_%s.%s", v->key, audio_extension(&data));
            if (save(out, s->tag, file, &data)) {
                put_member(json, &count, v->key);
                put_file(json, s->tag, file);
            }
            free(file);
        }
        buf_free(&data);
    }
    buf_u8(json, '}');
}

static void music(const Source* s, const char* root, const char* out, Buf* json) {
    char* path = path_join(root, s->music);
    Buf data = {0};
    if (file_exists(path) && file_read(path, &data) && save(out, s->tag, "music.ogg", &data)) {
        put_text(json, ",\"music\":");
        put_file(json, s->tag, "music.ogg");
    }
    buf_free(&data);
    free(path);
}

static void font(const Win* w, const Source* s, const char* out, Buf* json) {
    Buf ttf = {0};
    if (font_truetype(w, s->font, s->family, &ttf) && save(out, s->tag, "font.ttf", &ttf)) {
        put_text(json, ",\"font\":");
        put_file(json, s->tag, "font.ttf");
    }
    buf_free(&ttf);
}

static int hex_digit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return 0;
}

static int json_string_value(const char* json, size_t len, const char* key, Buf* out) {
    char* needle = str_fmt("\"%s\"", key);
    size_t n = strlen(needle);
    size_t i = 0;
    while (i + n <= len && memcmp(json + i, needle, n)) i++;
    free(needle);
    if (i + n > len) return 0;
    i += n;
    while (i < len && (json[i] == ' ' || json[i] == '\t' || json[i] == '\r' || json[i] == '\n' || json[i] == ':')) i++;
    if (i >= len || json[i] != '"') return 0;
    for (i++; i < len && json[i] != '"'; i++) {
        if (json[i] != '\\' || i + 1 >= len) {
            buf_u8(out, (uint8_t)json[i]);
            continue;
        }
        char e = json[++i];
        if (e == 'n') {
            buf_u8(out, '\n');
        } else if (e == 't') {
            buf_u8(out, '\t');
        } else if (e == 'u' && i + 4 < len) {
            int c = hex_digit(json[i + 1]) << 12 | hex_digit(json[i + 2]) << 8 | hex_digit(json[i + 3]) << 4 | hex_digit(json[i + 4]);
            i += 4;
            if (c < 0x80) {
                buf_u8(out, (uint8_t)c);
            } else if (c < 0x800) {
                buf_u8(out, (uint8_t)(0xC0 | c >> 6));
                buf_u8(out, (uint8_t)(0x80 | (c & 63)));
            } else {
                buf_u8(out, (uint8_t)(0xE0 | c >> 12));
                buf_u8(out, (uint8_t)(0x80 | ((c >> 6) & 63)));
                buf_u8(out, (uint8_t)(0x80 | (c & 63)));
            }
        } else {
            buf_u8(out, (uint8_t)e);
        }
    }
    return i < len;
}

static void put_line(Buf* json, int* count, const char* key, const char* raw, size_t len) {
    char text[512];
    if (!theme_clean_line(raw, len, text, sizeof(text))) return;
    put_member(json, count, key);
    put_json(json, text);
}

static void lines(const Win* w, const Source* s, const char* root, Buf* json) {
    int count = 0;
    put_text(json, ",\"lines\":{");
    if (s->language) {
        char* path = path_join(root, s->language);
        Buf data = {0};
        if (file_exists(path) && file_read(path, &data)) {
            for (const Line* l = s->lines; l->key; l++) {
                Buf value = {0};
                if (json_string_value((const char*)data.data, data.len, l->id, &value)) put_line(json, &count, l->key, (const char*)value.data, value.len);
                buf_free(&value);
            }
        }
        buf_free(&data);
        free(path);
    } else {
        const WinChunk* c = win_chunk(w, "STRG");
        uint32_t n = c ? win_u32(w, c->at) : 0;
        int nlines = 0;
        while (s->lines[nlines].key) nlines++;
        uint32_t* found = xcalloc((size_t)nlines + 1, sizeof(uint32_t));
        Buf text = {0};
        for (uint32_t i = 0; i < n; i++) {
            uint32_t p = win_u32(w, c->at + 4 + i * 4);
            text.len = 0;
            if (!read_range(w, p + 4, win_u32(w, p), &text)) continue;
            uint32_t hash = theme_hash(text.data, text.len);
            for (int k = 0; k < nlines; k++) {
                if (!found[k] && s->lines[k].hash == hash) found[k] = p;
            }
        }
        for (int k = 0; k < nlines; k++) {
            text.len = 0;
            if (found[k] && read_range(w, found[k] + 4, win_u32(w, found[k]), &text)) put_line(json, &count, s->lines[k].key, (const char*)text.data, text.len);
        }
        free(found);
        buf_free(&text);
    }
    buf_u8(json, '}');
}

static int game_theme(const Source* s, const char* root, const char* out, Buf* json) {
    char* path = path_join(root, s->data);
    char* dir = path_parent(path);
    Win w;
    int ok = win_open(path, &w);
    if (ok) {
        put_json(json, s->tag);
        put_text(json, ":{");
        pictures(&w, s, out, json);
        sounds(&w, s, dir, out, json);
        music(s, root, out, json);
        font(&w, s, out, json);
        lines(&w, s, root, json);
        buf_u8(json, '}');
    } else {
        log_msg("error: cannot read %s", path);
    }
    win_free(&w);
    free(dir);
    free(path);
    return ok;
}

int theme_build(const Games* g, const char* out) {
    Buf json = {0};
    int ok = make_dirs(out), count = 0;
    buf_u8(&json, '{');
    for (int k = 0; k < GAME_COUNT && ok; k++) {
        if (!g->root[k]) continue;
        if (count++) buf_u8(&json, ',');
        ok = game_theme(&SOURCES[k], g->root[k], out, &json);
    }
    buf_u8(&json, '}');
    if (ok) {
        char* path = path_join(out, "theme.json");
        ok = file_write(path, json.data, json.len);
        free(path);
    }
    buf_free(&json);
    return ok;
}
