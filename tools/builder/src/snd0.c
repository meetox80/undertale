#include "snd0.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "atrac3.h"
#include "util.h"

#define STB_VORBIS_HEADER_ONLY
#define STB_VORBIS_NO_STDIO
#define STB_VORBIS_NO_PUSHDATA_API
#include "stb_vorbis.c"

#define FADE_SECONDS 3.0
#define PEAK 0.8
#define MAX_GAIN 2.0
#define CUTOFF 0.485
#define ZEROS 32
#define KAISER_BETA 9.0

static const char* const MENU_MUSIC[GAME_COUNT] = {"mus_menu0.ogg", "mus/AUDIO_DRONE.ogg"};
static const char* const TITLE_NOISE[GAME_COUNT] = {"mus_intronoise.ogg", "chapter1_windows/AUDIO_INTRONOISE.ogg"};

static const double PI = 3.14159265358979323846;

static double bessel_i0(double x) {
    double sum = 1, term = 1;
    for (int k = 1; k < 64 && term > sum * 1e-15; k++) {
        double h = x / (2.0 * k);
        term *= h * h;
        sum += term;
    }
    return sum;
}

static uint32_t gcd(uint32_t a, uint32_t b) {
    while (b) {
        uint32_t t = a % b;
        a = b;
        b = t;
    }
    return a;
}

static float* decode(const Buf* ogg, uint32_t to, size_t limit, uint32_t* rate, size_t* frames) {
    int err = 0;
    stb_vorbis* v = stb_vorbis_open_memory(ogg->data, (int)ogg->len, &err, NULL);
    if (!v) return NULL;
    stb_vorbis_info info = stb_vorbis_get_info(v);
    int ch = info.channels;
    if (ch < 1 || !info.sample_rate) {
        stb_vorbis_close(v);
        return NULL;
    }
    size_t want = (size_t)((uint64_t)limit * info.sample_rate / to) + 1024;
    float* pcm = xmalloc(want * 2 * sizeof(float));
    float* chunk = xmalloc(4096 * (size_t)ch * sizeof(float));
    size_t have = 0;
    while (have < want) {
        int got = stb_vorbis_get_samples_float_interleaved(v, ch, chunk, 4096 * ch);
        if (got <= 0) break;
        for (int i = 0; i < got && have < want; i++, have++) {
            pcm[have * 2] = chunk[i * ch];
            pcm[have * 2 + 1] = chunk[i * ch + (ch > 1)];
        }
    }
    free(chunk);
    stb_vorbis_close(v);
    *rate = info.sample_rate;
    *frames = have;
    return pcm;
}

static float* resample(const float* in, size_t frames, uint32_t from, uint32_t to, size_t count) {
    uint32_t g = gcd(to, from);
    uint32_t up = to / g, down = from / g;
    double fc = CUTOFF * (from > to ? (double)to / from : 1.0);
    int half = (int)ceil(ZEROS / (2.0 * fc));
    int taps = half * 2;
    float* kernel = xmalloc((size_t)up * (size_t)taps * sizeof(float));
    double norm = bessel_i0(KAISER_BETA);
    for (uint32_t p = 0; p < up; p++) {
        float* k = kernel + (size_t)p * (size_t)taps;
        double sum = 0;
        for (int j = 0; j < taps; j++) {
            double t = (double)p / up + half - 1 - j;
            double u = t / half;
            double w = fabs(u) < 1 ? bessel_i0(KAISER_BETA * sqrt(1 - u * u)) / norm : 0;
            double a = 2 * fc * t;
            double s = fabs(a) < 1e-12 ? 1 : sin(PI * a) / (PI * a);
            k[j] = (float)(2 * fc * s * w);
            sum += k[j];
        }
        for (int j = 0; j < taps; j++) k[j] = (float)(k[j] / sum);
    }
    float* out = xmalloc(count * 2 * sizeof(float));
    for (size_t m = 0; m < count; m++) {
        uint64_t pos = (uint64_t)m * down;
        int64_t base = (int64_t)(pos / up) - half + 1;
        const float* k = kernel + (size_t)(pos % up) * (size_t)taps;
        float l = 0, r = 0;
        for (int j = 0; j < taps; j++) {
            int64_t at = base + j;
            if (at < 0 || at >= (int64_t)frames) continue;
            l += in[at * 2] * k[j];
            r += in[at * 2 + 1] * k[j];
        }
        out[m * 2] = l;
        out[m * 2 + 1] = r;
    }
    free(kernel);
    return out;
}

static float* game_pcm(const Games* g, const char* const* names, uint32_t rate, size_t limit, size_t* count) {
    for (int k = 0; k < GAME_COUNT; k++) {
        if (!g->root[k]) continue;
        char* path = path_join(g->root[k], names[k]);
        Buf ogg = {0};
        int ok = file_read(path, &ogg);
        free(path);
        uint32_t from = 0;
        size_t frames = 0;
        float* pcm = ok ? decode(&ogg, rate, limit, &from, &frames) : NULL;
        buf_free(&ogg);
        if (!pcm || !frames) {
            free(pcm);
            continue;
        }
        *count = (size_t)((uint64_t)frames * rate / from);
        if (*count > limit) *count = limit;
        float* wave = resample(pcm, frames, from, rate, *count);
        free(pcm);
        return wave;
    }
    return NULL;
}

float* title_noise_pcm(const Games* g, uint32_t rate, size_t limit, size_t* count) { return game_pcm(g, TITLE_NOISE, rate, limit, count); }

static void shape(float* pcm, size_t count, uint32_t rate) {
    double peak = 0;
    for (size_t i = 0; i < count * 2; i++) peak = fmax(peak, fabs(pcm[i]));
    double gain = peak > 0 ? fmin(PEAK / peak, MAX_GAIN) : 1.0;
    size_t fade = (size_t)(FADE_SECONDS * rate);
    if (fade > count) fade = count;
    for (size_t i = 0; i < count; i++) {
        double level = gain;
        if (i + fade >= count) level *= 0.5 + 0.5 * cos(PI * (double)(i + fade - count + 1) / fade);
        pcm[i * 2] = (float)(pcm[i * 2] * level);
        pcm[i * 2 + 1] = (float)(pcm[i * 2 + 1] * level);
    }
}

int snd0_build(const Games* g, uint32_t rate, double seconds, Buf* out) {
    size_t count = 0;
    float* wave = game_pcm(g, MENU_MUSIC, rate, (size_t)(seconds * rate), &count);
    if (!wave) return 0;
    shape(wave, count, rate);
    int ok = atrac3_encode(wave, count, rate, -1, -1, out);
    free(wave);
    return ok;
}
