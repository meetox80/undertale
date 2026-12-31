#include "sound.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <list>
#include <memory>
#include <new>

#include "../core/bytes.h"
#include "../core/fs.h"
#include "../platform/hot.h"
#include "../platform/audio_out.h"
#include "../platform/platform.h"
#include "runtime.h"

#if defined(NO_VORBIS)
#elif defined(USE_TREMOR)
#include <tremor/ivorbisfile.h>
#else
#include <vorbis/vorbisfile.h>
#endif

namespace gm {

constexpr int FIRST_VOICE = 100000;
#if defined(__NDS__)
constexpr size_t CACHE_ONE = 96u << 10;
constexpr size_t CACHE_ALL = 256u << 10;
#else
constexpr size_t CACHE_ONE = 512u << 10;
constexpr size_t CACHE_ALL = 4u << 20;
#endif
constexpr double MIN_PITCH = 1.0 / 256;
constexpr double MAX_PITCH = 256;
#if !defined(__NDS__)
constexpr int GAIN_BITS = 12;
constexpr double MAX_GAIN = 15;
constexpr int RAMP_FRAMES = 64;
#endif

struct Pcm {
    std::vector<int16_t> data;
    int channels = 1;
    int rate = 44100;
#if defined(__NDS__)
    size_t n = 0;
    size_t plane = 0;
    size_t frames() const { return n; }
#else
    size_t frames() const { return data.size() / (size_t)std::max(1, channels); }
#endif
    size_t bytes() const { return data.size() * sizeof(int16_t); }
};

struct Ramp {
    double value = 1, target = 1, step = 0;

    void reset(double v) {
        value = target = v;
        step = 0;
    }

    void set(double to, double ms) {
        double samples = ms / 1000.0 * audio_out::RATE;
        target = to;
        if (samples < 1) {
            value = to;
            step = 0;
        } else {
            step = (to - value) / samples;
        }
    }

    void advance(int frames) {
        if (step == 0) return;
        value += step * frames;
        if ((step > 0 && value >= target) || (step < 0 && value <= target)) {
            value = target;
            step = 0;
        }
    }
};

struct Stream {
    fs::Stream* file = nullptr;
    bool own = false;
    int64_t base = 0, size = 0, pos = 0;
    bool ogg = false;
    bool open = false;
#if !defined(NO_VORBIS)
    OggVorbis_File vf;
#endif
    int64_t data = 0;
    bool ima = false;
    int block_align = 0;
    int block_samples = 0;
    int skip = 0;
    int bits = 16;
    int channels = 2;
    int rate = 44100;
    int16_t buf[4096];
    int have = 0;
    int at = 0;
    bool eof = false;
    int64_t frame = 0;
    int64_t total = 0;

    ~Stream() {
#if !defined(NO_VORBIS)
        if (open && ogg) ov_clear(&vf);
#endif
        if (own) fs::close(file);
    }
};

struct Group {
    std::string path;
    fs::Stream* file = nullptr;
    bool own = false;
    bool indexed = false;
    bool loaded = false;
    std::vector<AudioBlob> blobs;
    Ramp gain;
};

struct Asset {
    bool live = false;
    int group = 0;
    int blob = -1;
    std::string path;
    Ramp gain;
    double base = 1;
    double pitch = 1;
    double length = -1;
    bool big = false;
    std::shared_ptr<Pcm> pcm;
    uint32_t used = 0;
};

struct Emitter {
    bool live = false;
    double x = 0, y = 0, z = 0;
    double ref = 100, max = 100000, factor = 1;
    Ramp gain;
};

#if defined(__NDS__)
struct Voice;
static void hw_release(Voice& v);
#endif

struct Voice {
    int id = 0;
    int sound = -1;
    std::shared_ptr<Pcm> pcm;
    std::unique_ptr<Stream> stream;
    double pos = 0;
    double pitch = 1;
    Ramp gain;
    bool loop = false;
    bool paused = false;
    bool done = false;
    int priority = 0;
    int emitter = -1;
    bool at = false;
    Emitter spot;
    int16_t last[2] = {0, 0};
    int16_t next[2] = {0, 0};
#if defined(__NDS__)
    int ch[2] = {-1, -1};
    int vol[2] = {-1, -1};
    bool live = false;
    bool tail = false;
    bool ended = false;
    double hz = 0;
    double since = 0;
    double resume = 0;
    int64_t epoch = 0;
    int64_t fed = 0;
    int64_t end = 0;
    uint64_t t0 = 0;
    std::unique_ptr<int16_t[]> ring[2];
    ~Voice() { hw_release(*this); }
#endif
};

#if defined(__NDS__)
static void hw_pause(Voice& v);
static void hw_resume(Voice& v);
static void hw_play(Voice& v, double frame);
static bool hw_attach(Voice& v);
static int hw_pairs();
static double hw_frame(const Voice& v, uint64_t now);
static void hw_service();
#endif

static void kill(Voice& v) {
    v.done = true;
#if defined(__NDS__)
    hw_release(v);
#endif
}

static void set_paused(Voice& v, bool paused) {
    v.paused = paused;
#if defined(__NDS__)
    if (paused) hw_pause(v);
    else hw_resume(v);
#endif
}

static std::list<std::unique_ptr<Voice>> g_voices;
static std::vector<Asset> g_assets;
static std::vector<Group> g_groups;
static std::vector<Emitter> g_emitters;
static std::vector<int> g_group_events;
#if !defined(__NDS__)
static std::vector<int> g_acc;
#endif
static int g_next_voice = FIRST_VOICE;
static int g_channels = 128;
static int g_falloff = 0;
static double g_master = 1;
static double g_listener[9] = {0, 0, 0, 0, 0, 1, 0, 1, 0};
static size_t g_cache_bytes = 0;
static uint32_t g_clock = 0;
static bool g_started = false;

static size_t src_read(Stream& s, void* dst, size_t n) {
    int64_t left = s.size - s.pos;
    if (left <= 0) return 0;
    n = (size_t)std::min<int64_t>((int64_t)n, left);
    if (!fs::seek(s.file, s.base + s.pos)) return 0;
    size_t got = fs::read(s.file, dst, n);
    s.pos += (int64_t)got;
    return got;
}

#if !defined(NO_VORBIS)
static size_t ogg_read(void* ptr, size_t size, size_t n, void* src) { return size ? src_read(*(Stream*)src, ptr, size * n) / size : 0; }

static int ogg_seek(void* src, ogg_int64_t off, int whence) {
    Stream* s = (Stream*)src;
    int64_t to = whence == SEEK_SET ? off : whence == SEEK_CUR ? s->pos + off : s->size + off;
    if (to < 0 || to > s->size) return -1;
    s->pos = to;
    return 0;
}

static long ogg_tell(void* src) { return (long)((Stream*)src)->pos; }

static int ogg_close(void*) { return 0; }
#endif

static bool wav_open(Stream& s) {
    uint8_t h[1024];
    int64_t n = (int64_t)src_read(s, h, sizeof h);
    if (n < 12 || std::memcmp(h, "RIFF", 4) != 0 || std::memcmp(h + 8, "WAVE", 4) != 0) return false;
    int fmt = 0;
    for (int64_t p = 12; p + 8 <= n;) {
        uint32_t len = bytes::le32(h + p + 4);
        const uint8_t* c = h + p + 8;
        if (std::memcmp(h + p, "fmt ", 4) == 0 && p + 24 <= n) {
            fmt = c[0] | (c[1] << 8);
            s.channels = c[2] | (c[3] << 8);
            s.rate = (int)bytes::le32(c + 4);
            s.block_align = c[12] | (c[13] << 8);
            s.bits = c[14] | (c[15] << 8);
            if (fmt == 0x11 && len >= 20 && p + 28 <= n) s.block_samples = c[18] | (c[19] << 8);
        } else if (std::memcmp(h + p, "data", 4) == 0) {
            if (fmt == 0x11) {
                if (s.channels != 1 || s.rate <= 0 || s.block_align <= 4 || s.block_samples != (s.block_align - 4) * 2 + 1) return false;
                s.ima = true;
                s.data = p + 8;
                int64_t bytes = std::min<int64_t>(len, s.size - s.data);
                int64_t whole = bytes / s.block_align, part = bytes % s.block_align;
                s.total = whole * s.block_samples + (part > 4 ? (part - 4) * 2 + 1 : 0);
                s.pos = s.data;
                s.open = true;
                return true;
            }
            if (fmt != 1 || s.channels < 1 || s.rate <= 0 || (s.bits != 8 && s.bits != 16)) return false;
            s.data = p + 8;
            s.total = std::min<int64_t>(len, s.size - s.data) / (s.channels * s.bits / 8);
            s.pos = s.data;
            s.open = true;
            return true;
        }
        p += 8 + (int64_t)len + (len & 1);
    }
    return false;
}

static bool stream_open(Stream& s) {
    uint8_t magic[4];
    s.pos = 0;
    if (src_read(s, magic, 4) != 4) return false;
    s.pos = 0;
    if (std::memcmp(magic, "OggS", 4) != 0) return wav_open(s);
#if defined(NO_VORBIS)
    return false;
#else
    ov_callbacks cb{ogg_read, ogg_seek, ogg_close, ogg_tell};
    if (ov_open_callbacks(&s, &s.vf, nullptr, 0, cb) != 0) return false;
    vorbis_info* vi = ov_info(&s.vf, -1);
    s.channels = vi ? vi->channels : 2;
    s.rate = vi ? (int)vi->rate : 44100;
    s.total = std::max<int64_t>(0, ov_pcm_total(&s.vf, -1));
    s.ogg = s.open = true;
    return true;
#endif
}

static const int IMA_STEP[89] = {7,     8,     9,     10,    11,    12,    13,    14,    16,    17,    19,    21,    23,    25,    28,
                                 31,    34,    37,    41,    45,    50,    55,    60,    66,    73,    80,    88,    97,    107,   118,
                                 130,   143,   157,   173,   190,   209,   230,   253,   279,   307,   337,   371,   408,   449,   494,
                                 544,   598,   658,   724,   796,   876,   963,   1060,  1166,  1282,  1411,  1552,  1707,  1878,  2066,
                                 2272,  2499,  2749,  3024,  3327,  3660,  4026,  4428,  4871,  5358,  5894,  6484,  7132,  7845,  8630,
                                 9493,  10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767};
static const int IMA_INDEX[8] = {-1, -1, -1, -1, 2, 4, 6, 8};

PORT_HOT static long ima_read(Stream& s) {
    int64_t end = std::min(s.size, s.data + (s.total + s.block_samples - 1) / s.block_samples * s.block_align);
    if (s.pos >= end) return 0;
    uint8_t block[2048];
    size_t want = (size_t)std::min<int64_t>(std::min<int64_t>(s.block_align, (int64_t)sizeof block), end - s.pos);
    if (want <= 4 || src_read(s, block, want) != want) return 0;
    int pred = (int16_t)(block[0] | (block[1] << 8));
    int index = std::clamp((int)block[2], 0, 88);
    int count = 0;
    s.buf[count++] = (int16_t)pred;
    for (size_t i = 4; i < want && count < 4096; i++) {
        for (int half = 0; half < 2; half++) {
            int nib = half ? block[i] >> 4 : block[i] & 15;
            int step = IMA_STEP[index];
            int diff = step >> 3;
            if (nib & 1) diff += step >> 2;
            if (nib & 2) diff += step >> 1;
            if (nib & 4) diff += step;
            pred = std::clamp(nib & 8 ? pred - diff : pred + diff, -32768, 32767);
            index = std::clamp(index + IMA_INDEX[nib & 7], 0, 88);
            s.buf[count++] = (int16_t)pred;
        }
    }
    int skip = std::min(s.skip, count);
    s.skip = 0;
    if (skip) std::memmove(s.buf, s.buf + skip, (size_t)(count - skip) * sizeof(int16_t));
    return (long)(count - skip) * 2;
}

static long wav_read(Stream& s) {
    int fb = s.channels * s.bits / 8;
    int64_t left = s.data + s.total * fb - s.pos;
    int frames = (int)std::min<int64_t>(left / fb, 4096 / s.channels);
    if (frames <= 0) return 0;
    size_t n = (size_t)frames * fb;
    if (s.bits == 16) {
        if (src_read(s, s.buf, n) != n) return 0;
        uint8_t* b = (uint8_t*)s.buf;
        if (bytes::BIG_HOST) {
            for (size_t i = 0; i < n; i += 2) std::swap(b[i], b[i + 1]);
        }
        return (long)n;
    }
    uint8_t* raw = (uint8_t*)s.buf + sizeof s.buf - n;
    if (src_read(s, raw, n) != n) return 0;
    for (size_t i = 0; i < n; i++) s.buf[i] = (int16_t)(((int)raw[i] - 128) << 8);
    return (long)n * 2;
}

static bool stream_fill(Stream& s) {
    if (s.eof || !s.open) return false;
    long got;
    if (s.ogg) {
#if defined(NO_VORBIS)
        got = 0;
#else
        int bitstream = 0;
#if defined(USE_TREMOR)
        got = ov_read(&s.vf, (char*)s.buf, sizeof s.buf, &bitstream);
#else
        got = ov_read(&s.vf, (char*)s.buf, sizeof s.buf, bytes::BIG_HOST ? 1 : 0, 2, 1, &bitstream);
#endif
#endif
    } else if (s.ima) {
        got = ima_read(s);
    } else {
        got = wav_read(s);
    }
    s.have = got > 0 ? (int)(got / 2 / s.channels) : 0;
    s.at = 0;
    if (s.have <= 0) s.eof = true;
    return !s.eof;
}

static void stream_seek(Stream& s, int64_t frame) {
    if (!s.open) return;
    frame = std::max<int64_t>(0, std::min(frame, s.total));
    if (s.ogg) {
#if !defined(NO_VORBIS)
        ov_pcm_seek(&s.vf, frame);
#endif
    } else if (s.ima) {
        s.pos = s.data + frame / s.block_samples * s.block_align;
        s.skip = (int)(frame % s.block_samples);
    } else {
        s.pos = s.data + frame * (s.channels * s.bits / 8);
    }
    s.frame = frame;
    s.have = s.at = 0;
    s.eof = false;
}

static std::string resolve(const std::string& name) {
    std::string n = name;
    std::replace(n.begin(), n.end(), '\\', '/');
    const std::string& dir = g_game->dir;
    size_t at = dir.empty() ? std::string::npos : n.find(dir + "/");
    if (at != std::string::npos && (at == 0 || n[at - 1] == '/')) n.erase(0, at);
    else if (!dir.empty()) n = dir + "/" + n;
    std::vector<std::string> parts;
    std::string part;
    for (size_t i = 0; i <= n.size(); i++) {
        char c = i < n.size() ? n[i] : '/';
        if (c != '/') {
            part += c;
            continue;
        }
        if (part == "..") {
            if (!parts.empty()) parts.pop_back();
        } else if (!part.empty() && part != ".") {
            parts.push_back(part);
        }
        part.clear();
    }
    std::string out;
    for (const std::string& p : parts) out += (out.empty() ? "" : "/") + p;
    return out;
}

static bool read_audo(fs::Stream* f, std::vector<AudioBlob>& blobs) {
    uint8_t h[8];
    if (!fs::seek(f, 0) || fs::read(f, h, 8) != 8 || std::memcmp(h, "FORM", 4) != 0) return false;
    int64_t end = std::min<int64_t>(fs::size(f), 8 + (int64_t)bytes::le32(h + 4));
    for (int64_t p = 8; p + 8 <= end; p += 8 + (int64_t)bytes::le32(h + 4)) {
        if (!fs::seek(f, p) || fs::read(f, h, 8) != 8) return false;
        if (std::memcmp(h, "AUDO", 4) != 0) continue;
        uint8_t w[4];
        if (fs::read(f, w, 4) != 4) return false;
        std::vector<uint8_t> table((size_t)bytes::le32(w) * 4);
        if (fs::read(f, table.data(), table.size()) != table.size()) return false;
        for (size_t i = 0; i < table.size(); i += 4) {
            int64_t q = bytes::le32(&table[i]);
            if (!fs::seek(f, q) || fs::read(f, w, 4) != 4) return false;
            blobs.push_back({q + 4, bytes::le32(w)});
        }
        return true;
    }
    return false;
}

static bool group_index(Group& gr) {
    if (gr.indexed) return gr.file != nullptr;
    gr.indexed = true;
    gr.file = fs::open(gr.path);
    gr.own = true;
    if (gr.file && read_audo(gr.file, gr.blobs)) return true;
    log_once("missing audio group " + gr.path);
    fs::close(gr.file);
    gr.file = nullptr;
    gr.blobs.clear();
    return false;
}

static std::unique_ptr<Stream> open_stream(const Asset& a, bool borrow) {
    auto s = std::make_unique<Stream>();
    if (a.blob >= 0) {
        Group& gr = g_groups[a.group];
        if (!group_index(gr) || a.blob >= (int)gr.blobs.size()) return nullptr;
        s->base = gr.blobs[a.blob].at;
        s->size = gr.blobs[a.blob].size;
        s->own = !borrow;
        s->file = borrow ? gr.file : fs::open(gr.path);
    } else {
        s->own = true;
        s->file = fs::open(a.path);
        if (!s->file) log_once("missing audio " + a.path);
        else s->size = fs::size(s->file);
    }
    if (!s->file || !stream_open(*s)) return nullptr;
    return s;
}

static bool tight(size_t need) {
    if (g_cache_bytes + need > CACHE_ALL) return true;
    size_t limit = plat::heap_limit();
    return limit && plat::heap_used() + profile::HEAP_RESERVE + need > limit;
}

static void drop(Asset& a) {
    if (!a.pcm) return;
    g_cache_bytes -= a.pcm->bytes();
    a.pcm.reset();
}

static bool make_room(size_t need) {
    while (tight(need)) {
        Asset* old = nullptr;
        for (Asset& a : g_assets) {
            if (a.pcm && (!old || a.used < old->used)) old = &a;
        }
        if (!old) return false;
        drop(*old);
    }
    return true;
}

static std::shared_ptr<Pcm> load_pcm(Asset& a) {
    if (a.pcm) {
        a.used = ++g_clock;
        return a.pcm;
    }
    if (a.big || a.blob < 0) return nullptr;
    auto s = open_stream(a, true);
    if (!s) return nullptr;
    a.length = (double)s->total / s->rate;
#if defined(__NDS__)
    int planes = s->channels > 1 ? 2 : 1;
    size_t frames = (size_t)s->total;
    size_t plane = (frames + 1) & ~(size_t)1;
    size_t need = plane * (size_t)planes * sizeof(int16_t);
#else
    size_t need = (size_t)s->total * s->channels * sizeof(int16_t);
#endif
    if (need > CACHE_ONE) a.big = true;
    if (a.big || !make_room(need)) return nullptr;
    auto pcm = std::make_shared<Pcm>();
    pcm->rate = s->rate;
#if defined(__NDS__)
    pcm->channels = planes;
    pcm->plane = plane;
    std::new_handler handler = std::set_new_handler(nullptr);
    try {
        pcm->data.assign(plane * (size_t)planes, 0);
    } catch (const std::bad_alloc&) {
        std::set_new_handler(handler);
        return nullptr;
    }
    std::set_new_handler(handler);
    size_t at = 0;
    while (at < frames && stream_fill(*s)) {
        size_t have = std::min((size_t)s->have, frames - at);
        for (size_t i = 0; i < have; i++) {
            for (int c = 0; c < planes; c++) pcm->data[(size_t)c * plane + at + i] = s->buf[i * (size_t)s->channels + (size_t)c];
        }
        at += have;
    }
    pcm->n = at;
    audio_out::flush(pcm->data.data(), (unsigned)(pcm->data.size() * sizeof(int16_t)));
#else
    pcm->channels = s->channels;
    pcm->data.reserve((size_t)s->total * s->channels);
    while (stream_fill(*s)) pcm->data.insert(pcm->data.end(), s->buf, s->buf + s->have * s->channels);
#endif
    a.pcm = pcm;
    a.used = ++g_clock;
    g_cache_bytes += pcm->bytes();
    return pcm;
}

static double asset_length(Asset& a) {
    if (a.length >= 0) return a.length;
    auto s = open_stream(a, true);
    a.length = s ? (double)s->total / s->rate : 0;
    return a.length;
}

#if !defined(__NDS__)
static inline int16_t clamp16(int v) { return (int16_t)std::max(-32768, std::min(32767, v)); }

static inline int blend(int a, int b, int f) { return a + (((b - a) * f + (1 << 14)) >> 15); }

static inline int scale(int s, int k) { return (s * k + (1 << (GAIN_BITS - 1))) >> GAIN_BITS; }

static int fixed_gain(double g) { return (int)(std::min(g, MAX_GAIN) * (1 << GAIN_BITS) + 0.5); }

PORT_HOT static void mix_pcm(Voice& v, int* acc, int frames, uint32_t step, int kl, int kr) {
    const Pcm& p = *v.pcm;
    const int16_t* data = p.data.data();
    size_t stride = (size_t)std::max(1, p.channels), right = stride > 1 ? 1 : 0, n = p.frames();
    size_t i = (size_t)v.pos;
    uint32_t frac = (uint32_t)((v.pos - (double)i) * 65536.0);
    while (frames > 0) {
        if (i >= n) {
            if (!v.loop || n == 0) {
                v.done = true;
                break;
            }
            i %= n;
        }
        const int16_t* a = data + i * stride;
        const int16_t* b = a + stride;
        int run = 1;
        if (i + 1 < n) run = (int)std::min<uint64_t>((uint64_t)frames, (((uint64_t)(n - 1 - i) << 16) - frac + step - 1) / step);
        else b = v.loop ? data : a;
        frames -= run;
        for (; run > 0; run--) {
            int f = (int)(frac >> 1);
            acc[0] += scale(blend(a[0], b[0], f), kl);
            acc[1] += scale(blend(a[right], b[right], f), kr);
            acc += 2;
            frac += step;
            size_t skip = frac >> 16;
            frac &= 0xFFFF;
            i += skip;
            a += skip * stride;
            b += skip * stride;
        }
    }
    v.pos = (double)i + (double)frac / 65536.0;
}

PORT_HOT static void mix_stream(Voice& v, int* acc, int frames, uint32_t step, int kl, int kr) {
    Stream& s = *v.stream;
    uint32_t frac = (uint32_t)(v.pos * 65536.0);
    for (; frames > 0; frames--) {
        while (frac >= 65536) {
            v.last[0] = v.next[0];
            v.last[1] = v.next[1];
            if (s.at >= s.have && !stream_fill(s)) {
                if (v.loop) stream_seek(s, 0);
                if (!v.loop || !stream_fill(s)) {
                    v.done = true;
                    return;
                }
            }
            const int16_t* in = s.buf + s.at * s.channels;
            v.next[0] = in[0];
            v.next[1] = s.channels > 1 ? in[1] : in[0];
            s.at++;
            s.frame++;
            frac -= 65536;
        }
        int f = (int)(frac >> 1);
        acc[0] += scale(blend(v.last[0], v.next[0], f), kl);
        acc[1] += scale(blend(v.last[1], v.next[1], f), kr);
        acc += 2;
        frac += step;
    }
    v.pos = (double)frac / 65536.0;
}

#endif

static double falloff(const Emitter& e, double d) {
    double ref = e.ref, max = e.max, f = e.factor;
    int model = g_falloff;
    if (model == 2 || model == 4 || model == 6) {
        if (max < ref) return 1;
        d = std::max(ref, std::min(d, max));
        model--;
    }
    switch (model) {
        case 1: {
            double k = ref + f * (d - ref);
            return ref > 0 && k > 0 ? ref / k : 1;
        }
        case 3: return max != ref ? std::max(0.0, 1 - f * (d - ref) / (max - ref)) : 1;
        case 5: return d > 0 && ref > 0 ? std::pow(d / ref, -f) : 1;
        default: return 1;
    }
}

static void place(const Emitter& e, bool mono, double& l, double& r) {
    const double* L = g_listener;
    double dx = e.x - L[0], dy = e.y - L[1], dz = e.z - L[2];
    double dist = std::sqrt(dx * dx + dy * dy + dz * dz);
    double g = std::max(0.0, std::min(1.0, falloff(e, dist))) * e.gain.value;
    l = r = g;
    if (!mono || dist <= 0) return;
    double ux = L[4] * L[8] - L[5] * L[7], uy = L[5] * L[6] - L[3] * L[8], uz = L[3] * L[7] - L[4] * L[6];
    double len = std::sqrt(ux * ux + uy * uy + uz * uz);
    if (len <= 0) return;
    double side = std::max(-1.0, std::min(1.0, (dx * ux + dy * uy + dz * uz) / (len * dist)));
    l = g * std::min(1.0, 1 - side);
    r = g * std::min(1.0, 1 + side);
}

#if defined(__NDS__)
#include "sound_nds.h"
#else
PORT_HOT static void mix(int16_t* out, int frames) {
    g_acc.assign((size_t)frames * 2, 0);
    for (auto& vp : g_voices) {
        Voice& v = *vp;
        if (v.paused || v.done) continue;
        const Asset& a = g_assets[v.sound];
        int rate = v.pcm ? v.pcm->rate : v.stream->rate;
        int channels = v.pcm ? v.pcm->channels : v.stream->channels;
        double l = 1, r = 1;
        if (v.at) place(v.spot, channels == 1, l, r);
        else if (v.emitter >= 0) place(g_emitters[v.emitter], channels == 1, l, r);
        double k = a.gain.value * a.base * g_groups[a.group].gain.value * g_master;
        double inc = (double)rate / audio_out::RATE * std::max(MIN_PITCH, std::min(MAX_PITCH, v.pitch * a.pitch));
        uint32_t step = (uint32_t)std::max(1.0, inc * 65536.0 + 0.5);
        for (int at = 0; at < frames && !v.done;) {
            int n = v.gain.step == 0 ? frames - at : std::min(frames - at, RAMP_FRAMES);
            int kl = fixed_gain(v.gain.value * k * l), kr = fixed_gain(v.gain.value * k * r);
            if (v.pcm) mix_pcm(v, &g_acc[(size_t)at * 2], n, step, kl, kr);
            else mix_stream(v, &g_acc[(size_t)at * 2], n, step, kl, kr);
            v.gain.advance(n);
            at += n;
        }
    }
    for (Asset& a : g_assets) a.gain.advance(frames);
    for (Group& gr : g_groups) gr.gain.advance(frames);
    for (Emitter& e : g_emitters) e.gain.advance(frames);
    for (int i = 0; i < frames * 2; i++) out[i] = clamp16(g_acc[(size_t)i]);
}
#endif

static void clear_state() {
    g_voices.clear();
#if defined(__NDS__)
    g_hw_free = (1u << audio_out::CHANNELS) - 1;
#endif
    for (Group& gr : g_groups) {
        if (gr.own) fs::close(gr.file);
    }
    g_groups.clear();
    g_assets.clear();
    g_emitters.clear();
    g_group_events.clear();
    g_cache_bytes = 0;
    g_next_voice = FIRST_VOICE;
    g_channels = 128;
    g_falloff = 0;
    g_master = 1;
    const double listener[9] = {0, 0, 0, 0, 0, 1, 0, 1, 0};
    std::copy(listener, listener + 9, g_listener);
}

void sound_init() {
    audio_out::lock();
    clear_state();
    if (g_game) {
        Game& g = *g_game;
        g_groups.resize(std::max<size_t>(1, g.audio_groups.size()));
        Group& main = g_groups[0];
        main.path = resolve(g.file);
        main.file = g.stream;
        main.blobs = g.audio;
        main.indexed = main.loaded = true;
        for (size_t i = 1; i < g_groups.size(); i++) g_groups[i].path = resolve("audiogroup" + std::to_string(i) + ".dat");
        g_assets.resize(g.sounds.size());
        for (size_t i = 0; i < g.sounds.size(); i++) {
            const Sound& s = g.sounds[i];
            Asset& a = g_assets[i];
            a.live = true;
            a.group = s.group > 0 && s.group < (int)g_groups.size() ? s.group : 0;
            if ((s.flags & 3) && s.audio >= 0) {
                a.blob = s.audio;
            } else {
                a.path = resolve(s.file.find('.') == std::string::npos ? s.file + ".ogg" : s.file);
            }
            if (g.gms2()) a.gain.reset(s.volume);
            else a.base = s.volume;
        }
    }
    audio_out::unlock();
#if defined(__NDS__)
    if (!g_started) g_started = audio_out::start(hw_service);
#else
    if (!g_started) g_started = audio_out::start(mix);
#endif
}

void sound_shutdown() {
    audio_out::lock();
    clear_state();
    audio_out::unlock();
}

void sound_update() {
    audio_out::lock();
    for (auto it = g_voices.begin(); it != g_voices.end();) {
        if ((*it)->done) it = g_voices.erase(it);
        else ++it;
    }
    audio_out::unlock();
}

static bool is_asset(int id) { return id >= 0 && id < (int)g_assets.size() && g_assets[id].live; }

static bool is_emitter(int e) { return e >= 0 && e < (int)g_emitters.size() && g_emitters[e].live; }

template <class F>
static void each(int id, F fn) {
    bool asset = is_asset(id);
    for (auto& v : g_voices) {
        if (v->done) continue;
        if (v->id == id || (asset && v->sound == id)) fn(*v);
    }
}

static Voice* voice_of(int id) {
    if (id < FIRST_VOICE) return nullptr;
    for (auto& v : g_voices) {
        if (v->id == id && !v->done) return v.get();
    }
    return nullptr;
}

static double voice_time(const Voice& v) {
#if defined(__NDS__)
    return hw_frame(v, audio_out::now()) / (v.pcm ? v.pcm->rate : v.stream->rate);
#else
    if (v.pcm) return v.pos / v.pcm->rate;
    return (double)v.stream->frame / v.stream->rate;
#endif
}

static void voice_seek(Voice& v, double t) {
    t = std::max(0.0, t);
#if defined(__NDS__)
    v.resume = t * (v.pcm ? v.pcm->rate : v.stream->rate);
    if (v.ch[0] >= 0 && !v.paused) hw_play(v, v.resume);
    return;
#endif
    if (v.pcm) {
        v.pos = std::min(t * v.pcm->rate, (double)v.pcm->frames());
    } else {
        stream_seek(*v.stream, (int64_t)(t * v.stream->rate));
        v.pos = 1.0;
    }
}

static bool take_channel(int priority) {
    int active = 0;
    Voice* low = nullptr;
    for (auto& v : g_voices) {
        if (v->done) continue;
        active++;
        if (v->priority < priority && (!low || v->priority < low->priority)) low = v.get();
    }
#if defined(__NDS__)
    if (active < g_channels && hw_pairs() > 0) return true;
#else
    if (active < g_channels) return true;
#endif
    if (!low) return false;
    kill(*low);
    return true;
}

int sound_play(int snd, int priority, bool loop) {
    SoundPlay p;
    p.sound = snd;
    p.priority = priority;
    p.loop = loop;
    return sound_start(p);
}

int sound_start(const SoundPlay& p) {
    if (!is_asset(p.sound)) return -1;
    Asset& a = g_assets[p.sound];
    if (!g_groups[a.group].loaded) {
        log_once("audio group " + std::to_string(a.group) + " not loaded");
        return -1;
    }
    auto v = std::make_unique<Voice>();
    v->pcm = load_pcm(a);
    if (!v->pcm) {
        v->stream = open_stream(a, false);
        if (!v->stream) return -1;
        v->pos = 1.0;
    }
    v->sound = p.sound;
    v->loop = p.loop;
    v->priority = p.priority;
    v->gain.reset(std::max(0.0, p.gain));
    v->pitch = std::max(MIN_PITCH, p.pitch);
    v->emitter = is_emitter(p.emitter) ? p.emitter : -1;
    v->at = p.at;
    if (p.at) {
        v->spot.x = p.x;
        v->spot.y = p.y;
        v->spot.z = p.z;
        v->spot.ref = std::max(0.0, p.ref);
        v->spot.max = std::max(1e-9, p.max);
        v->spot.factor = std::max(0.0, p.factor);
    }
    if (p.offset > 0) voice_seek(*v, p.offset);
    audio_out::lock();
    if (!take_channel(p.priority)) {
        audio_out::unlock();
        return -1;
    }
#if defined(__NDS__)
    if (!hw_attach(*v)) {
        audio_out::unlock();
        return -1;
    }
    hw_play(*v, v->resume);
#endif
    v->id = g_next_voice++;
    int id = v->id;
    g_voices.push_back(std::move(v));
    audio_out::unlock();
    return id;
}

void sound_stop(int id) {
    audio_out::lock();
    each(id, [](Voice& v) { kill(v); });
    audio_out::unlock();
}

bool sound_playing(int id) {
    bool any = false;
    audio_out::lock();
    each(id, [&](Voice&) { any = true; });
    audio_out::unlock();
    return any;
}

bool sound_paused(int id) {
    bool any = false;
    audio_out::lock();
    each(id, [&](Voice& v) { any |= v.paused; });
    audio_out::unlock();
    return any;
}

bool sound_exists(int id) {
    if (is_asset(id)) return true;
    audio_out::lock();
    bool found = voice_of(id) != nullptr;
    audio_out::unlock();
    return found;
}

int sound_asset(int id) {
    if (is_asset(id)) return id;
    audio_out::lock();
    Voice* v = voice_of(id);
    int snd = v ? v->sound : -1;
    audio_out::unlock();
    return snd;
}

void sound_pause(int id) {
    audio_out::lock();
    each(id, [](Voice& v) { set_paused(v, true); });
    audio_out::unlock();
}

void sound_resume(int id) {
    audio_out::lock();
    each(id, [](Voice& v) { set_paused(v, false); });
    audio_out::unlock();
}

void sound_pause_all() {
    audio_out::lock();
    for (auto& v : g_voices) set_paused(*v, true);
    audio_out::unlock();
}

void sound_resume_all() {
    audio_out::lock();
    for (auto& v : g_voices) set_paused(*v, false);
    audio_out::unlock();
}

void sound_stop_all() {
    audio_out::lock();
    for (auto& v : g_voices) kill(*v);
    audio_out::unlock();
}

void sound_gain(int id, double gain, double ms) {
    gain = std::max(0.0, gain);
    ms = std::max(0.0, ms);
    audio_out::lock();
    if (is_asset(id)) g_assets[id].gain.set(gain, ms);
    else if (Voice* v = voice_of(id)) v->gain.set(gain, ms);
    audio_out::unlock();
}

double sound_get_gain(int id) {
    double g = 0;
    audio_out::lock();
    if (is_asset(id)) g = g_assets[id].gain.value;
    else if (Voice* v = voice_of(id)) g = v->gain.value;
    audio_out::unlock();
    return g;
}

void sound_pitch(int id, double pitch) {
    pitch = std::max(MIN_PITCH, pitch);
    audio_out::lock();
    if (is_asset(id)) g_assets[id].pitch = pitch;
    else if (Voice* v = voice_of(id)) v->pitch = pitch;
    audio_out::unlock();
}

double sound_get_pitch(int id) {
    double p = 1;
    audio_out::lock();
    if (is_asset(id)) p = g_assets[id].pitch;
    else if (Voice* v = voice_of(id)) p = v->pitch;
    audio_out::unlock();
    return p;
}

double sound_position(int id) {
    double t = 0;
    audio_out::lock();
    each(id, [&](Voice& v) { t = voice_time(v); });
    audio_out::unlock();
    return t;
}

void sound_set_position(int id, double seconds) {
    audio_out::lock();
    each(id, [&](Voice& v) { voice_seek(v, seconds); });
    audio_out::unlock();
}

double sound_length(int id) {
    int snd = sound_asset(id);
    return snd >= 0 ? asset_length(g_assets[snd]) : -1;
}

void sound_master_gain(double gain) {
    audio_out::lock();
    g_master = std::max(0.0, gain);
    audio_out::unlock();
}

void sound_channels(int n) {
    audio_out::lock();
    g_channels = std::max(0, n);
    int active = 0;
    for (auto& v : g_voices) {
        if (!v->done && ++active > g_channels) kill(*v);
    }
    audio_out::unlock();
}

void sound_drop_cache() {
    for (Asset& a : g_assets) drop(a);
}

size_t sound_cache_trim(size_t want) {
    size_t freed = 0;
    while (freed < want) {
        Asset* old = nullptr;
        for (Asset& a : g_assets) {
            if (a.pcm && a.pcm.use_count() == 1 && (!old || a.used < old->used)) old = &a;
        }
        if (!old) break;
        freed += old->pcm->bytes();
        drop(*old);
    }
    return freed;
}

int sound_create_stream(const std::string& path) {
    if (!g_game) return -1;
    Asset a;
    a.live = true;
    a.path = resolve(path);
    auto s = open_stream(a, true);
    if (!s) return -1;
    a.length = (double)s->total / s->rate;
    size_t slot = g_game->sounds.size();
    while (slot < g_assets.size() && g_assets[slot].live) slot++;
    audio_out::lock();
    if (slot == g_assets.size()) g_assets.push_back(std::move(a));
    else g_assets[slot] = std::move(a);
    audio_out::unlock();
    return (int)slot;
}

bool sound_destroy_stream(int id) {
    if (!is_asset(id)) return false;
    if (id < (int)g_game->sounds.size()) return true;
    audio_out::lock();
    each(id, [](Voice& v) { kill(v); });
    drop(g_assets[id]);
    g_assets[id] = Asset();
    audio_out::unlock();
    return true;
}

bool sound_group_load(int group) {
    if (group <= 0 || group >= (int)g_groups.size()) return false;
    Group& gr = g_groups[group];
    if (gr.loaded || !group_index(gr)) return false;
    gr.loaded = true;
    g_group_events.push_back(group);
    return true;
}

bool sound_group_loaded(int group) {
    if (group == 0) return true;
    return group > 0 && group < (int)g_groups.size() && g_groups[group].loaded;
}

void sound_group_gain(int group, double gain, double ms) {
    if (group < 0 || group >= (int)g_groups.size()) return;
    audio_out::lock();
    g_groups[group].gain.set(std::max(0.0, gain), std::max(0.0, ms));
    audio_out::unlock();
}

int sound_group_event() {
    if (g_group_events.empty()) return -1;
    int group = g_group_events.front();
    g_group_events.erase(g_group_events.begin());
    return group;
}

int sound_emitter_create() {
    audio_out::lock();
    size_t e = 0;
    while (e < g_emitters.size() && g_emitters[e].live) e++;
    if (e == g_emitters.size()) g_emitters.emplace_back();
    g_emitters[e] = Emitter();
    g_emitters[e].live = true;
    audio_out::unlock();
    return (int)e;
}

bool sound_emitter_exists(int e) { return is_emitter(e); }

void sound_emitter_free(int e) {
    if (!is_emitter(e)) return;
    audio_out::lock();
    for (auto& v : g_voices) {
        if (v->emitter == e) v->done = true;
    }
    g_emitters[e].live = false;
    audio_out::unlock();
}

void sound_emitter_gain(int e, double gain, double ms) {
    if (!is_emitter(e)) return;
    audio_out::lock();
    g_emitters[e].gain.set(std::max(0.0, gain), std::max(0.0, ms));
    audio_out::unlock();
}

void sound_emitter_position(int e, double x, double y, double z) {
    if (!is_emitter(e)) return;
    audio_out::lock();
    Emitter& em = g_emitters[e];
    em.x = x;
    em.y = y;
    em.z = z;
    audio_out::unlock();
}

void sound_emitter_falloff(int e, double ref, double max, double factor) {
    if (!is_emitter(e)) return;
    audio_out::lock();
    Emitter& em = g_emitters[e];
    em.ref = std::max(0.0, ref);
    em.max = std::max(1e-9, max);
    em.factor = std::max(0.0, factor);
    audio_out::unlock();
}

void sound_falloff_model(int model) {
    if (model < 0 || model > 6) return;
    audio_out::lock();
    g_falloff = model;
    audio_out::unlock();
}

void sound_listener_position(double x, double y, double z) {
    audio_out::lock();
    g_listener[0] = x;
    g_listener[1] = y;
    g_listener[2] = z;
    audio_out::unlock();
}

void sound_listener_orientation(double ax, double ay, double az, double ux, double uy, double uz) {
    audio_out::lock();
    const double o[6] = {ax, ay, az, ux, uy, uz};
    std::copy(o, o + 6, g_listener + 3);
    audio_out::unlock();
}

}
