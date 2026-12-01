constexpr int HW_RING = 8192;
constexpr int HW_MARGIN = 512;
constexpr int HW_PREFILL = 4096;
constexpr int HW_UNDERRUN = 64;

static uint32_t g_hw_free = (1u << audio_out::CHANNELS) - 1;
static uint64_t g_hw_last = 0;

static uint32_t hw_mask(const Voice& v) { return (1u << v.ch[0]) | (1u << v.ch[1]); }

static int hw_pairs() { return __builtin_popcount(g_hw_free) / 2; }

static bool hw_attach(Voice& v) {
    int first = -1, second = -1;
    for (int i = 0; i < audio_out::CHANNELS; i++) {
        if (!(g_hw_free & (1u << i))) continue;
        if (first < 0) {
            first = i;
        } else {
            second = i;
            break;
        }
    }
    if (second < 0) return false;
    g_hw_free &= ~((1u << first) | (1u << second));
    v.ch[0] = first;
    v.ch[1] = second;
    return true;
}

static void hw_halt(Voice& v) {
    if (!v.live) return;
    audio_out::halt(hw_mask(v));
    audio_out::watch(v.ch[0], nullptr, 0);
    audio_out::watch(v.ch[1], nullptr, 0);
    v.live = false;
}

static void hw_release(Voice& v) {
    if (v.ch[0] < 0) return;
    hw_halt(v);
    g_hw_free |= hw_mask(v);
    v.ch[0] = v.ch[1] = -1;
}

static double hw_total(const Voice& v) { return v.pcm ? (double)v.pcm->n : (double)v.stream->total; }

static double hw_played(const Voice& v, uint64_t now) { return v.since + (double)(now - v.t0) * v.hz / audio_out::tick_hz(); }

static double hw_frame(const Voice& v, uint64_t now) {
    if (!v.live) return v.resume;
    double n = hw_total(v);
    if (n <= 0) return 0;
    double f = (double)v.epoch + hw_played(v, now);
    return v.loop ? std::fmod(f, n) : std::min(f, n);
}

static double hw_next(const Voice& v) {
    double n = hw_total(v);
    if (n <= 0) return 0;
    double f = (double)(v.epoch + v.fed);
    return v.loop ? std::fmod(f, n) : std::min(f, n);
}

static int hw_level(double g) {
    int level = (int)(g * 2048.0);
    return level < 0 ? 0 : level > 2047 ? 2047 : level;
}

static void hw_gains(const Voice& v, int out[2]) {
    const Asset& a = g_assets[v.sound];
    int channels = v.pcm ? v.pcm->channels : v.stream->channels;
    double l = 1, r = 1;
    if (v.at) place(v.spot, channels == 1, l, r);
    else if (v.emitter >= 0) place(g_emitters[v.emitter], channels == 1, l, r);
    double k = v.gain.value * a.gain.value * a.base * g_groups[a.group].gain.value * g_master;
    out[0] = hw_level(k * l);
    out[1] = hw_level(k * r);
}

static double hw_rate(const Voice& v) {
    const Asset& a = g_assets[v.sound];
    int rate = v.pcm ? v.pcm->rate : v.stream->rate;
    return audio_out::quantize(rate * std::max(MIN_PITCH, std::min(MAX_PITCH, v.pitch * a.pitch)));
}

static void hw_fill(Voice& v, int64_t upto) {
    Stream& s = *v.stream;
    int planes = s.channels > 1 ? 2 : 1;
    while (v.fed < upto) {
        int at = (int)(v.fed % HW_RING);
        int n = (int)std::min<int64_t>(upto - v.fed, HW_RING - at);
        if (v.ended) {
            for (int p = 0; p < planes; p++) std::memset(&v.ring[p][at], 0, (size_t)n * sizeof(int16_t));
        } else {
            if (s.at >= s.have && !stream_fill(s)) {
                bool again = false;
                if (v.loop) {
                    stream_seek(s, 0);
                    again = stream_fill(s);
                }
                if (!again) {
                    v.ended = true;
                    v.end = v.fed;
                    continue;
                }
            }
            n = std::min(n, s.have - s.at);
            const int16_t* f = s.buf + s.at * s.channels;
            for (int i = 0; i < n; i++) {
                v.ring[0][at + i] = f[i * s.channels];
                if (planes > 1) v.ring[1][at + i] = f[i * s.channels + 1];
            }
            s.at += n;
            s.frame += n;
        }
        for (int p = 0; p < planes; p++) audio_out::flush(&v.ring[p][at], (unsigned)n * sizeof(int16_t));
        v.fed += n;
    }
}

static void hw_play(Voice& v, double frame) {
    hw_halt(v);
    if (v.ch[0] < 0 || v.done) return;
    int level[2];
    hw_gains(v, level);
    double hz = hw_rate(v);
    const int16_t* src[2];
    unsigned words;
    bool repeat;
    int planes = 1;
    if (v.pcm) {
        const Pcm& p = *v.pcm;
        int64_t n = (int64_t)p.n;
        if (n <= 0) {
            kill(v);
            return;
        }
        if (frame >= (double)n) {
            if (!v.loop) {
                kill(v);
                return;
            }
            frame = std::fmod(frame, (double)n);
        }
        int64_t k = (int64_t)std::max(0.0, frame) & ~(int64_t)1;
        repeat = v.loop && k == 0;
        v.tail = v.loop && !repeat;
        words = (unsigned)((n - k + 1) / 2);
        src[0] = p.data.data() + k;
        src[1] = p.channels > 1 ? p.data.data() + p.plane + k : src[0];
        v.epoch = k;
    } else {
        Stream& s = *v.stream;
        planes = s.channels > 1 ? 2 : 1;
        for (int i = 0; i < planes; i++) {
            if (!v.ring[i]) v.ring[i].reset(new (std::nothrow) int16_t[HW_RING]);
            if (!v.ring[i]) {
                kill(v);
                return;
            }
        }
        stream_seek(s, (int64_t)std::max(0.0, frame));
        v.epoch = s.frame;
        v.fed = 0;
        v.ended = false;
        v.end = 0;
        v.tail = false;
        hw_fill(v, HW_PREFILL);
        if (v.ended && v.end == 0) {
            kill(v);
            return;
        }
        src[0] = v.ring[0].get();
        src[1] = planes > 1 ? v.ring[1].get() : src[0];
        words = HW_RING / 2;
        repeat = true;
    }
    audio_out::prepare(v.ch[0], src[0], words, repeat, hz, level[0], 0);
    audio_out::prepare(v.ch[1], src[1], words, repeat, hz, level[1], 127);
    audio_out::go(hw_mask(v));
    v.t0 = audio_out::now();
    v.since = 0;
    v.hz = hz;
    v.vol[0] = level[0];
    v.vol[1] = level[1];
    v.live = true;
    if (v.stream) {
        audio_out::watch(v.ch[0], v.ring[0].get(), HW_RING * sizeof(int16_t));
        audio_out::watch(v.ch[1], planes > 1 ? v.ring[1].get() : nullptr, planes > 1 ? HW_RING * sizeof(int16_t) : 0);
    }
}

static void hw_pause(Voice& v) {
    if (!v.live) return;
    double at = hw_frame(v, audio_out::now());
    hw_halt(v);
    v.resume = at;
}

static void hw_resume(Voice& v) {
    if (v.ch[0] >= 0 && !v.live) hw_play(v, v.resume);
}

static void hw_service() {
    uint64_t now = audio_out::now();
    int frames = (int)((double)(now - g_hw_last) * audio_out::RATE / audio_out::tick_hz());
    g_hw_last = now;
    for (Asset& a : g_assets) a.gain.advance(frames);
    for (Group& gr : g_groups) gr.gain.advance(frames);
    for (Emitter& e : g_emitters) e.gain.advance(frames);
    for (auto& vp : g_voices) {
        Voice& v = *vp;
        if (v.done || v.paused || !v.live) continue;
        v.gain.advance(frames);
        double played = hw_played(v, now);
        if (v.pcm) {
            if ((double)v.epoch + played >= (double)v.pcm->n + v.hz * 0.01) {
                if (!v.loop) {
                    kill(v);
                    continue;
                }
                if (v.tail) {
                    hw_play(v, 0);
                    continue;
                }
            }
        } else {
            if (v.ended && played >= (double)v.end + v.hz * 0.01) {
                kill(v);
                continue;
            }
            if (!v.ended && (double)v.fed - played < HW_UNDERRUN) {
                hw_play(v, hw_next(v));
                continue;
            }
            int64_t target = (int64_t)played + HW_RING - HW_MARGIN;
            if (target > v.fed) hw_fill(v, target);
        }
        v.since = played;
        v.t0 = now;
        double hz = hw_rate(v);
        if (hz != v.hz) {
            v.hz = hz;
            audio_out::tune(v.ch[0], hz);
            audio_out::tune(v.ch[1], hz);
        }
        int level[2];
        hw_gains(v, level);
        for (int c = 0; c < 2; c++) {
            if (level[c] == v.vol[c]) continue;
            v.vol[c] = level[c];
            audio_out::level(v.ch[c], level[c]);
        }
    }
}
