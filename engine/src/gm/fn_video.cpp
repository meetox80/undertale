#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

#include "../core/fs.h"
#include "../platform/platform.h"
#include "draw.h"
#include "jpeg.h"
#include "natives.h"
#include "sound.h"
#include "video.h"

namespace gm {

extern int g_async_load;

namespace {

enum Status { CLOSED = 0, PREPARING = 1, PLAYING = 2, PAUSED = 3 };

constexpr uint32_t MAGIC = 0x31565455u;
constexpr double SYNC_SLACK = 0.08;

struct Clip {
    int status = CLOSED;
    fs::Stream* file = nullptr;
    int w = 0, h = 0, full_w = 0, full_h = 0;
    uint32_t rate_num = 1, rate_den = 1, frames = 0;
    std::vector<uint32_t> offsets;
    std::vector<uint8_t> jpeg;
    int shown = -1;
    int surface = -1;
    bool loop = false;
    double gain = 1;
    double clock = 0;
    double since = 0;
    std::string track;
    int stream = -1;
    int voice = -1;
};

Clip g_clip;

uint32_t word(const uint8_t* p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24); }

double now() { return plat::time_seconds(); }

double duration(const Clip& c) {
    double d = c.frames ? (double)c.frames * c.rate_den / c.rate_num : 0.0;
    return std::max(d, 0.001);
}

double position(const Clip& c) {
    double p = c.status == PLAYING ? c.clock + (now() - c.since) : c.clock;
    return std::min(p, duration(c));
}

std::string base_path(const std::string& name) {
    std::string n = name;
    for (char& ch : n) {
        if (ch == '\\') ch = '/';
    }
    size_t dot = n.find_last_of('.');
    size_t slash = n.find_last_of('/');
    if (dot != std::string::npos && (slash == std::string::npos || dot > slash)) n.resize(dot);
    return n;
}

std::string pack_path(const std::string& rel) { return g_game->dir.empty() ? rel : g_game->dir + "/" + rel; }

void announce(const char* type) {
    int map = ds_map_new();
    ds_map_put(map, Value("type"), Value(type), true);
    int prev = g_async_load;
    g_async_load = map;
    for (Instance* i : std::vector<Instance*>(R->insts)) {
        if (!i->dead && i->active) perform_event(i, i, EV_OTHER, 70);
    }
    g_async_load = prev;
    ds_map_free(map);
}

void silence(Clip& c) {
    if (c.voice >= 0) sound_stop(c.voice);
    if (c.stream >= 0) sound_destroy_stream(c.stream);
    c.voice = c.stream = -1;
}

void release(Clip& c) {
    silence(c);
    if (c.file) fs::close(c.file);
    if (c.surface >= 0) surface_free(c.surface);
    c = Clip();
}

bool load_header(Clip& c, const std::string& rel) {
    c.file = fs::open(rel);
    if (!c.file) return false;
    uint8_t head[24];
    if (fs::read(c.file, head, sizeof head) != sizeof head || word(head) != MAGIC) return false;
    c.w = (int)(head[4] | (head[5] << 8));
    c.h = (int)(head[6] | (head[7] << 8));
    c.full_w = (int)(head[8] | (head[9] << 8));
    c.full_h = (int)(head[10] | (head[11] << 8));
    c.rate_num = word(head + 12);
    c.rate_den = word(head + 16);
    c.frames = word(head + 20);
    if (!c.w || !c.h || !c.full_w || !c.full_h || !c.rate_num || !c.rate_den || !c.frames) return false;
    std::vector<uint8_t> raw((size_t)(c.frames + 1) * 4);
    if (fs::read(c.file, raw.data(), raw.size()) != raw.size()) return false;
    c.offsets.resize(c.frames + 1);
    for (uint32_t i = 0; i <= c.frames; i++) c.offsets[i] = word(&raw[(size_t)i * 4]);
    return true;
}

void start_audio(Clip& c, const std::string& rel) {
    if (!c.frames || !fs::exists(pack_path(rel))) return;
    c.stream = sound_create_stream(rel);
    if (c.stream < 0) return;
    SoundPlay p;
    p.sound = c.stream;
    p.gain = c.gain;
    c.voice = sound_start(p);
}

Value v_video_open(Frame&, Value* a, int) {
    release(g_clip);
    std::string base = base_path(a[0].str());
    Clip c;
    c.gain = 1;
    if (!load_header(c, pack_path(base + ".utv"))) {
        if (c.file) fs::close(c.file);
        c = Clip();
        plat::log("video %s has no converted data", base.c_str());
    }
    else plat::log("video %s: %dx%d at %.1f fps, %u frames", base.c_str(), c.w, c.h, (double)c.rate_num / c.rate_den, c.frames);
    c.track = base + (fs::exists(pack_path(base + ".ogg")) ? ".ogg" : ".wav");
    c.status = PREPARING;
    g_clip = std::move(c);
    return Value(0.0);
}

Value v_video_close(Frame&, Value*, int) {
    release(g_clip);
    return Value(0.0);
}

Value v_video_pause(Frame&, Value*, int) {
    if (g_clip.status != PLAYING) return Value(0.0);
    g_clip.clock = position(g_clip);
    g_clip.status = PAUSED;
    if (g_clip.voice >= 0) sound_pause(g_clip.voice);
    return Value(0.0);
}

Value v_video_resume(Frame&, Value*, int) {
    if (g_clip.status != PAUSED) return Value(0.0);
    g_clip.since = now();
    g_clip.status = PLAYING;
    if (g_clip.voice >= 0) sound_resume(g_clip.voice);
    return Value(0.0);
}

Value v_video_enable_loop(Frame&, Value* a, int) {
    g_clip.loop = a[0].truthy();
    return Value(0.0);
}

Value v_video_set_volume(Frame&, Value* a, int) {
    g_clip.gain = std::max(0.0, a[0].num());
    if (g_clip.voice >= 0) sound_gain(g_clip.voice, g_clip.gain, 0);
    return Value(0.0);
}

Value v_video_get_status(Frame&, Value*, int) { return Value((double)g_clip.status); }

Value v_video_get_position(Frame&, Value*, int) { return Value(g_clip.status == CLOSED ? 0.0 : position(g_clip) * 1000.0); }

Value v_video_get_duration(Frame&, Value*, int) { return Value(g_clip.status == CLOSED ? 0.0 : duration(g_clip) * 1000.0); }

Value v_video_get_format(Frame&, Value*, int) { return Value(0.0); }

bool show_frame(Clip& c) {
    if (!c.frames) return false;
    double at = position(c) * c.rate_num / c.rate_den;
    int index = std::min((int)std::floor(at), (int)c.frames - 1);
    if (index == c.shown && c.surface >= 0) return true;
    if (c.surface < 0) {
        c.surface = surface_create_scaled(c.full_w, c.full_h, (float)c.w / (float)c.full_w);
        if (c.surface < 0) return false;
    }
    uint32_t from = c.offsets[index], to = c.offsets[index + 1];
    if (to <= from || !fs::seek(c.file, from)) return false;
    c.jpeg.resize(to - from);
    if (fs::read(c.file, c.jpeg.data(), c.jpeg.size()) != c.jpeg.size()) return false;
    int w = 0, h = 0;
    uint32_t* px = jpeg_decode(c.jpeg.data(), (int)c.jpeg.size(), &w, &h);
    if (!px) return false;
    bool ok = w == c.w && h == c.h && surface_write_scaled(c.surface, px, w, h);
    jpeg_free(px);
    if (ok) c.shown = index;
    return ok;
}

Value v_video_draw(Frame&, Value*, int) {
    Value out = new_array_value(0);
    auto& items = array_items(out.a);
    bool live = g_clip.status == PLAYING || g_clip.status == PAUSED;
    if (live && show_frame(g_clip)) {
        items.push_back(Value(0.0));
        items.push_back(Value((double)g_clip.surface));
    } else {
        items.push_back(Value(-1.0));
    }
    return out;
}

void add_video(std::vector<Native>& out) {
    static const Native table[] = {
        {"video_open", v_video_open},
        {"video_close", v_video_close},
        {"video_pause", v_video_pause},
        {"video_resume", v_video_resume},
        {"video_enable_loop", v_video_enable_loop},
        {"video_set_volume", v_video_set_volume},
        {"video_get_status", v_video_get_status},
        {"video_get_position", v_video_get_position},
        {"video_get_duration", v_video_get_duration},
        {"video_get_format", v_video_get_format},
        {"video_draw", v_video_draw},
    };
    out.insert(out.end(), std::begin(table), std::end(table));
}

NativeGroup g_group(add_video);

void reset_video() { release(g_clip); }

ResetHook g_reset(reset_video);

}

void video_step() {
    Clip& c = g_clip;
    if (c.status == PREPARING) {
        c.status = PLAYING;
        c.clock = 0;
        c.since = now();
        start_audio(c, c.track);
        announce("video_start");
        return;
    }
    if (c.status != PLAYING) return;
    if (c.voice >= 0 && sound_playing(c.voice)) {
        double heard = sound_position(c.voice);
        if (std::fabs(heard - position(c)) > SYNC_SLACK) {
            c.clock = heard;
            c.since = now();
        }
    }
    if (position(c) < duration(c)) return;
    if (c.loop) {
        c.clock = 0;
        c.since = now();
        c.shown = -1;
        if (c.voice >= 0) sound_set_position(c.voice, 0);
        return;
    }
    silence(c);
    c.status = CLOSED;
    announce("video_end");
}

}
