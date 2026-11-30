#include "audio.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "util.h"

#define STB_VORBIS_HEADER_ONLY
#define STB_VORBIS_NO_STDIO
#define STB_VORBIS_NO_PUSHDATA_API
#include "stb_vorbis.c"

#define CUTOFF 0.485
#define ZEROS 32
#define KAISER_BETA 9.0
#define NDS_RATE 22050
#define IMA_BLOCK 512
#define IMA_SAMPLES ((IMA_BLOCK - 4) * 2 + 1)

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

float* audio_resample(const float* in, size_t frames, int channels, uint32_t from, uint32_t to, size_t count) {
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
    float* out = xcalloc(count * (size_t)channels, sizeof(float));
    for (size_t m = 0; m < count; m++) {
        uint64_t pos = (uint64_t)m * down;
        int64_t base = (int64_t)(pos / up) - half + 1;
        const float* k = kernel + (size_t)(pos % up) * (size_t)taps;
        float* o = out + m * (size_t)channels;
        for (int j = 0; j < taps; j++) {
            int64_t at = base + j;
            if (at < 0 || at >= (int64_t)frames) continue;
            const float* s = in + (size_t)at * (size_t)channels;
            for (int c = 0; c < channels; c++) o[c] += s[c] * k[j];
        }
    }
    free(kernel);
    return out;
}

static float* decode_ogg(const uint8_t* data, size_t len, uint32_t* rate, size_t* frames) {
    int err = 0;
    stb_vorbis* v = stb_vorbis_open_memory(data, (int)len, &err, NULL);
    if (!v) return NULL;
    stb_vorbis_info info = stb_vorbis_get_info(v);
    int ch = info.channels;
    if (ch < 1 || !info.sample_rate) {
        stb_vorbis_close(v);
        return NULL;
    }
    size_t cap = 1 << 16, have = 0;
    float* pcm = xmalloc(cap * sizeof(float));
    float* chunk = xmalloc(4096 * (size_t)ch * sizeof(float));
    for (;;) {
        int got = stb_vorbis_get_samples_float_interleaved(v, ch, chunk, 4096 * ch);
        if (got <= 0) break;
        if (have + (size_t)got > cap) {
            while (have + (size_t)got > cap) cap *= 2;
            pcm = xrealloc(pcm, cap * sizeof(float));
        }
        for (int i = 0; i < got; i++) {
            float sum = 0;
            for (int c = 0; c < ch; c++) sum += chunk[i * ch + c];
            pcm[have++] = sum / ch;
        }
    }
    free(chunk);
    stb_vorbis_close(v);
    *rate = info.sample_rate;
    *frames = have;
    return pcm;
}

static uint32_t rd32(const uint8_t* p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }

static uint16_t rd16(const uint8_t* p) { return (uint16_t)(p[0] | (p[1] << 8)); }

static float wav_sample(const uint8_t* p, int fmt, int bits) {
    if (fmt == 3) {
        float f;
        memcpy(&f, p, 4);
        return f;
    }
    switch (bits) {
        case 8: return (p[0] - 128) / 128.0f;
        case 16: return (int16_t)rd16(p) / 32768.0f;
        case 24: return (float)((int32_t)(((uint32_t)p[0] << 8) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 24)) / 2147483648.0);
        default: return (float)((int32_t)rd32(p) / 2147483648.0);
    }
}

static float* decode_wav(const uint8_t* data, size_t len, uint32_t* rate, size_t* frames) {
    if (len < 12 || memcmp(data, "RIFF", 4) || memcmp(data + 8, "WAVE", 4)) return NULL;
    int fmt = 0, ch = 0, bits = 0;
    uint32_t sr = 0;
    const uint8_t* pcm = NULL;
    size_t pcm_len = 0;
    size_t at = 12;
    while (at + 8 <= len) {
        uint32_t size = rd32(data + at + 4);
        const uint8_t* body = data + at + 8;
        size_t avail = len - at - 8;
        if (size > avail) size = (uint32_t)avail;
        if (!memcmp(data + at, "fmt ", 4) && size >= 16) {
            fmt = rd16(body);
            ch = rd16(body + 2);
            sr = rd32(body + 4);
            bits = rd16(body + 14);
            if (fmt == 0xFFFE && size >= 26) fmt = rd16(body + 24);
        } else if (!memcmp(data + at, "data", 4)) {
            pcm = body;
            pcm_len = size;
        }
        at += 8 + (size_t)size + (size & 1);
    }
    if (!pcm || ch < 1 || !sr) return NULL;
    if (!(fmt == 1 && (bits == 8 || bits == 16 || bits == 24 || bits == 32)) && !(fmt == 3 && bits == 32)) return NULL;
    size_t step = (size_t)(bits / 8) * (size_t)ch;
    size_t n = pcm_len / step;
    float* out = xmalloc((n ? n : 1) * sizeof(float));
    for (size_t i = 0; i < n; i++) {
        float sum = 0;
        for (int c = 0; c < ch; c++) sum += wav_sample(pcm + i * step + (size_t)c * (bits / 8), fmt, bits);
        out[i] = sum / ch;
    }
    *rate = sr;
    *frames = n;
    return out;
}

float* audio_decode_mono(const uint8_t* data, size_t len, uint32_t* rate, size_t* frames) {
    if (len >= 4 && !memcmp(data, "OggS", 4)) return decode_ogg(data, len, rate, frames);
    return decode_wav(data, len, rate, frames);
}

static void wav_header(Buf* out, int fmt, uint32_t rate, int bits, uint32_t byte_rate, int align, uint32_t data_len, uint32_t samples) {
    int ima = fmt == 0x11;
    uint32_t fmt_len = ima ? 20 : 16;
    uint32_t fact = ima ? 12 : 0;
    buf_put(out, "RIFF", 4);
    buf_u32(out, 4 + 8 + fmt_len + fact + 8 + data_len + (data_len & 1));
    buf_put(out, "WAVE", 4);
    buf_put(out, "fmt ", 4);
    buf_u32(out, fmt_len);
    buf_u16(out, (uint16_t)fmt);
    buf_u16(out, 1);
    buf_u32(out, rate);
    buf_u32(out, byte_rate);
    buf_u16(out, (uint16_t)align);
    buf_u16(out, (uint16_t)bits);
    if (ima) {
        buf_u16(out, 2);
        buf_u16(out, IMA_SAMPLES);
        buf_put(out, "fact", 4);
        buf_u32(out, 4);
        buf_u32(out, samples);
    }
    buf_put(out, "data", 4);
    buf_u32(out, data_len);
}

static void encode_pcm8(const float* s, size_t n, uint32_t rate, Buf* out) {
    wav_header(out, 1, rate, 8, rate, 1, (uint32_t)n, (uint32_t)n);
    for (size_t i = 0; i < n; i++) {
        long v = lrintf(s[i] * 127.0f) + 128;
        if (v < 0) v = 0;
        if (v > 255) v = 255;
        uint8_t b = (uint8_t)v;
        buf_put(out, &b, 1);
    }
    if (n & 1) buf_put(out, "\0", 1);
}

static const int16_t IMA_STEP[89] = {7,     8,     9,     10,    11,    12,    13,    14,    16,    17,    19,    21,    23,    25,    28,
                                     31,    34,    37,    41,    45,    50,    55,    60,    66,    73,    80,    88,    97,    107,   118,
                                     130,   143,   157,   173,   190,   209,   230,   253,   279,   307,   337,   371,   408,   449,   494,
                                     544,   598,   658,   724,   796,   876,   963,   1060,  1166,  1282,  1411,  1552,  1707,  1878,  2066,
                                     2272,  2499,  2749,  3024,  3327,  3660,  4026,  4428,  4871,  5358,  5894,  6484,  7132,  7845,  8630,
                                     9493,  10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767};
static const int8_t IMA_INDEX[8] = {-1, -1, -1, -1, 2, 4, 6, 8};

static int16_t to_s16(float f) {
    long v = lrintf(f * 32767.0f);
    if (v < -32768) v = -32768;
    if (v > 32767) v = 32767;
    return (int16_t)v;
}

static uint8_t ima_nibble(int sample, int* pred, int* index) {
    int step = IMA_STEP[*index];
    int diff = sample - *pred;
    uint8_t code = 0;
    if (diff < 0) {
        code = 8;
        diff = -diff;
    }
    int delta = step >> 3;
    if (diff >= step) {
        code |= 4;
        diff -= step;
        delta += step;
    }
    step >>= 1;
    if (diff >= step) {
        code |= 2;
        diff -= step;
        delta += step;
    }
    step >>= 1;
    if (diff >= step) {
        code |= 1;
        delta += step;
    }
    *pred += (code & 8) ? -delta : delta;
    if (*pred < -32768) *pred = -32768;
    if (*pred > 32767) *pred = 32767;
    *index += IMA_INDEX[code & 7];
    if (*index < 0) *index = 0;
    if (*index > 88) *index = 88;
    return code;
}

static void encode_ima(const float* s, size_t n, uint32_t rate, Buf* out) {
    size_t blocks = (n + IMA_SAMPLES - 1) / IMA_SAMPLES;
    uint32_t data_len = (uint32_t)(blocks * IMA_BLOCK);
    wav_header(out, 0x11, rate, 4, (uint32_t)((uint64_t)rate * IMA_BLOCK / IMA_SAMPLES), IMA_BLOCK, data_len, (uint32_t)n);
    int index = 0;
    uint8_t block[IMA_BLOCK];
    for (size_t b = 0; b < blocks; b++) {
        size_t first = b * IMA_SAMPLES;
        memset(block, 0, sizeof block);
        int pred = to_s16(s[first]);
        if (b == 0) {
            int best = 0, gap = 1 << 30;
            int d = first + 1 < n ? abs(to_s16(s[first + 1]) - pred) : 0;
            for (int i = 0; i < 89; i++) {
                int g = abs(IMA_STEP[i] - d);
                if (g < gap) {
                    gap = g;
                    best = i;
                }
            }
            index = best;
        }
        block[0] = (uint8_t)(pred & 0xFF);
        block[1] = (uint8_t)((pred >> 8) & 0xFF);
        block[2] = (uint8_t)index;
        for (int k = 0; k < IMA_SAMPLES - 1; k++) {
            size_t at = first + 1 + (size_t)k;
            int sample = at < n ? to_s16(s[at]) : 0;
            uint8_t code = ima_nibble(sample, &pred, &index);
            block[4 + k / 2] |= (uint8_t)(k & 1 ? code << 4 : code);
        }
        buf_put(out, block, IMA_BLOCK);
    }
}

int audio_to_nds(const uint8_t* data, size_t len, double max_ram_seconds, Buf* out) {
    uint32_t rate = 0;
    size_t frames = 0;
    float* pcm = audio_decode_mono(data, len, &rate, &frames);
    if (!pcm) return 0;
    uint32_t to = rate > NDS_RATE ? NDS_RATE : rate;
    float* wave = pcm;
    size_t count = frames;
    if (to != rate) {
        count = (size_t)((uint64_t)frames * to / rate);
        wave = audio_resample(pcm, frames, 1, rate, to, count);
        free(pcm);
    }
    if ((double)count / to <= max_ram_seconds) encode_pcm8(wave, count, to, out);
    else encode_ima(wave, count, to, out);
    free(wave);
    return 1;
}
