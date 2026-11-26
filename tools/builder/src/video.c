#include "video.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "image.h"
#include "util.h"

#ifndef __wasi__
#ifdef _WIN32
#define pipe_open _popen
#define pipe_close _pclose
#define PIPE_BINARY "rb"
#define QUIET " >nul 2>&1"
#else
#define pipe_open popen
#define pipe_close pclose
#define PIPE_BINARY "r"
#define QUIET " >/dev/null 2>&1"
#endif
#endif

#define MAGIC 0x31565455u
#define JPEG_QUALITY 78

typedef struct {
    int width;
    int fps;
} Preset;

static const Preset PRESETS[TARGET_COUNT] = {
    [TARGET_PSP] = {320, 15},  [TARGET_VITA] = {640, 24}, [TARGET_3DS] = {320, 15},  [TARGET_WII] = {480, 15}, [TARGET_WIIU] = {640, 24},
    [TARGET_PS3] = {640, 24}, [TARGET_PS2] = {320, 15},  [TARGET_XENON] = {640, 24}, [TARGET_DESKTOP] = {640, 24},
};

void video_preset(const Target* t, int* width, int* fps, int* quality) {
    *width = PRESETS[t->id].width;
    *fps = PRESETS[t->id].fps;
    *quality = JPEG_QUALITY;
}

#ifdef __wasi__
int video_tools_found(void) { return 0; }

int video_convert(const char* src, const Target* t, Buf* utv, Buf* ogg) { return 0; }
#else
static char* quote(const char* s) {
    Buf b = {0};
#ifdef _WIN32
    buf_u8(&b, '"');
    buf_put(&b, s, strlen(s));
    buf_u8(&b, '"');
#else
    buf_u8(&b, '\'');
    for (; *s; s++) {
        if (*s == '\'') buf_put(&b, "'\\''", 4);
        else buf_u8(&b, (uint8_t)*s);
    }
    buf_u8(&b, '\'');
#endif
    buf_u8(&b, 0);
    return (char*)b.data;
}

static int tool_runs(const char* cmd) {
    FILE* p = pipe_open(cmd, "r");
    if (!p) return 0;
    char scratch[256];
    while (fread(scratch, 1, sizeof scratch, p) > 0) {
    }
    return pipe_close(p) == 0;
}

int video_tools_found(void) { return tool_runs("ffmpeg -version" QUIET) && tool_runs("ffprobe -version" QUIET); }

static char* capture(const char* cmd) {
    FILE* p = pipe_open(cmd, "r");
    if (!p) return NULL;
    Buf out = {0};
    char chunk[512];
    size_t n;
    while ((n = fread(chunk, 1, sizeof chunk, p)) > 0) buf_put(&out, chunk, n);
    buf_u8(&out, 0);
    if (pipe_close(p) != 0) {
        buf_free(&out);
        return NULL;
    }
    return (char*)out.data;
}

typedef struct {
    int w, h;
    unsigned num, den;
    int audio;
} Source;

static int probe(const char* src, Source* s) {
    char* q = quote(src);
    char* cmd = str_fmt("ffprobe -v error -select_streams v:0 -show_entries stream=width,height,r_frame_rate -of csv=p=0 %s", q);
    char* text = capture(cmd);
    free(cmd);
    int ok = text && sscanf(text, "%d,%d,%u/%u", &s->w, &s->h, &s->num, &s->den) == 4 && s->w > 0 && s->h > 0 && s->num > 0 && s->den > 0;
    free(text);
    if (!ok) {
        free(q);
        return 0;
    }
    cmd = str_fmt("ffprobe -v error -select_streams a:0 -show_entries stream=codec_type -of csv=p=0 %s", q);
    text = capture(cmd);
    s->audio = text && text[0] != 0;
    free(text);
    free(cmd);
    free(q);
    return 1;
}

static void put_u16(uint8_t* p, unsigned v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static int read_frames(const char* src, const Source* s, int w, int h, unsigned num, unsigned den, Buf* utv) {
    char* q = quote(src);
    char* cmd = str_fmt("ffmpeg -v error -i %s -an -vf \"fps=%u/%u,scale=%d:%d:flags=bicubic\" -f rawvideo -pix_fmt rgb24 -", q, num, den, w, h);
    free(q);
    FILE* p = pipe_open(cmd, PIPE_BINARY);
    free(cmd);
    if (!p) return 0;
    size_t size = (size_t)w * (size_t)h * 3;
    uint8_t* rgb = xmalloc(size);
    Buf data = {0};
    uint32_t* offsets = NULL;
    uint32_t frames = 0, cap = 0;
    while (fread(rgb, 1, size, p) == size) {
        if (frames == cap) {
            cap = cap ? cap * 2 : 256;
            offsets = xrealloc(offsets, (size_t)cap * sizeof *offsets);
        }
        offsets[frames++] = (uint32_t)data.len;
        if (!jpeg_encode(rgb, w, h, JPEG_QUALITY, &data)) {
            frames = 0;
            break;
        }
    }
    free(rgb);
    int status = pipe_close(p);
    int ok = frames > 0 && status == 0;
    if (ok) {
        uint32_t base = 24 + (frames + 1) * 4;
        uint8_t head[24];
        head[0] = 'U';
        head[1] = 'T';
        head[2] = 'V';
        head[3] = '1';
        put_u16(head + 4, (unsigned)w);
        put_u16(head + 6, (unsigned)h);
        put_u16(head + 8, (unsigned)s->w);
        put_u16(head + 10, (unsigned)s->h);
        for (int i = 0; i < 4; i++) {
            head[12 + i] = (uint8_t)(num >> (8 * i));
            head[16 + i] = (uint8_t)(den >> (8 * i));
            head[20 + i] = (uint8_t)(frames >> (8 * i));
        }
        buf_put(utv, head, sizeof head);
        for (uint32_t i = 0; i < frames; i++) buf_u32(utv, base + offsets[i]);
        buf_u32(utv, base + (uint32_t)data.len);
        buf_put(utv, data.data, data.len);
    }
    free(offsets);
    buf_free(&data);
    return ok;
}

static int read_audio(const char* src, Buf* ogg) {
    static const char* const ENCODERS[] = {"-c:a libvorbis -q:a 3", "-c:a vorbis -strict -2 -b:a 128k"};
    char* q = quote(src);
    for (size_t i = 0; i < sizeof ENCODERS / sizeof *ENCODERS; i++) {
        char* cmd = str_fmt("ffmpeg -v error -i %s -vn -ac 2 -ar 44100 %s -f ogg -", q, ENCODERS[i]);
        FILE* p = pipe_open(cmd, PIPE_BINARY);
        free(cmd);
        if (!p) continue;
        Buf out = {0};
        uint8_t chunk[8192];
        size_t n;
        while ((n = fread(chunk, 1, sizeof chunk, p)) > 0) buf_put(&out, chunk, n);
        if (pipe_close(p) == 0 && out.len > 0) {
            buf_put(ogg, out.data, out.len);
            buf_free(&out);
            free(q);
            return 1;
        }
        buf_free(&out);
    }
    free(q);
    return 0;
}

int video_convert(const char* src, const Target* t, Buf* utv, Buf* ogg) {
    Source s;
    if (!probe(src, &s)) return 0;
    const Preset* preset = &PRESETS[t->id];
    int w = preset->width;
    if (w > s.w) w = s.w;
    w &= ~1;
    int h = (int)(((long long)s.h * w + s.w - 1) / s.w);
    unsigned num = s.num, den = s.den;
    if ((double)num / (double)den > (double)preset->fps) {
        num = (unsigned)preset->fps;
        den = 1;
    }
    if (!read_frames(src, &s, w, h, num, den, utv)) return 0;
    if (s.audio && !read_audio(src, ogg)) log_msg("warning: couldn't extract the sound of %s", src);
    return 1;
}
#endif
