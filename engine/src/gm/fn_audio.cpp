#include "natives.h"
#include "sound.h"

namespace gm {

static double opt(Value* a, int n, int k, double def) { return k < n && !a[k].is_undef() ? num(a[k]) : def; }

static void play_extras(SoundPlay& p, Value* a, int n, int at) {
    p.gain = opt(a, n, at, 1);
    p.offset = opt(a, n, at + 1, -1);
    p.pitch = opt(a, n, at + 2, 1);
}

static Value v_audio_play_sound(Frame&, Value* a, int n) {
    SoundPlay p;
    p.sound = inum(a[0]);
    p.priority = inum(a[1]);
    p.loop = a[2].truthy();
    play_extras(p, a, n, 3);
    return Value((double)sound_start(p));
}

static Value v_audio_play_sound_on(Frame&, Value* a, int n) {
    if (!sound_emitter_exists(inum(a[0]))) return Value(-1.0);
    SoundPlay p;
    p.emitter = inum(a[0]);
    p.sound = inum(a[1]);
    p.loop = a[2].truthy();
    p.priority = inum(a[3]);
    play_extras(p, a, n, 4);
    return Value((double)sound_start(p));
}

static Value v_audio_play_sound_at(Frame&, Value* a, int n) {
    SoundPlay p;
    p.sound = inum(a[0]);
    p.at = true;
    p.x = num(a[1]);
    p.y = num(a[2]);
    p.z = num(a[3]);
    p.ref = num(a[4]);
    p.max = num(a[5]);
    p.factor = num(a[6]);
    p.loop = a[7].truthy();
    p.priority = inum(a[8]);
    play_extras(p, a, n, 9);
    return Value((double)sound_start(p));
}

static Value v_audio_is_playing(Frame&, Value* a, int) { return Value(sound_playing(inum(a[0]))); }
static Value v_audio_is_paused(Frame&, Value* a, int) { return Value(sound_paused(inum(a[0]))); }
static Value v_audio_exists(Frame&, Value* a, int n) { return Value(n > 0 && !a[0].is_undef() && sound_exists(inum(a[0]))); }

static Value v_audio_stop_sound(Frame&, Value* a, int) {
    sound_stop(inum(a[0]));
    return Value(0.0);
}

static Value v_audio_stop_all(Frame&, Value*, int) {
    sound_stop_all();
    return Value(0.0);
}

static Value v_audio_pause_sound(Frame&, Value* a, int) {
    sound_pause(inum(a[0]));
    return Value(0.0);
}

static Value v_audio_resume_sound(Frame&, Value* a, int) {
    sound_resume(inum(a[0]));
    return Value(0.0);
}

static Value v_audio_pause_all(Frame&, Value*, int) {
    sound_pause_all();
    return Value(0.0);
}

static Value v_audio_resume_all(Frame&, Value*, int) {
    sound_resume_all();
    return Value(0.0);
}

static Value v_audio_sound_gain(Frame&, Value* a, int n) {
    sound_gain(inum(a[0]), num(a[1]), opt(a, n, 2, 0));
    return Value(0.0);
}

static Value v_audio_sound_get_gain(Frame&, Value* a, int) { return Value(sound_get_gain(inum(a[0]))); }

static Value v_audio_sound_pitch(Frame&, Value* a, int) {
    sound_pitch(inum(a[0]), num(a[1]));
    return Value(0.0);
}

static Value v_audio_sound_get_pitch(Frame&, Value* a, int) { return Value(sound_get_pitch(inum(a[0]))); }
static Value v_audio_sound_get_track_position(Frame&, Value* a, int) { return Value(sound_position(inum(a[0]))); }

static Value v_audio_sound_set_track_position(Frame&, Value* a, int) {
    sound_set_position(inum(a[0]), num(a[1]));
    return Value(0.0);
}

static Value v_audio_sound_length(Frame&, Value* a, int) { return Value(sound_length(inum(a[0]))); }

static Value v_audio_master_gain(Frame&, Value* a, int) {
    sound_master_gain(num(a[0]));
    return Value(0.0);
}

static Value v_audio_set_master_gain(Frame&, Value* a, int) {
    if (inum(a[0]) == 0) sound_master_gain(num(a[1]));
    return Value(0.0);
}

static Value v_audio_channel_num(Frame&, Value* a, int) {
    sound_channels(inum(a[0]));
    return Value(0.0);
}

static Value v_audio_get_name(Frame&, Value* a, int) {
    int snd = sound_asset(inum(a[0]));
    if (snd < 0 || snd >= (int)g_game->sounds.size()) return Value("<undefined>");
    return Value(g_game->sounds[snd].name);
}

static Value v_audio_create_stream(Frame&, Value* a, int) { return Value((double)sound_create_stream(a[0].str())); }
static Value v_audio_destroy_stream(Frame&, Value* a, int) { return Value(sound_destroy_stream(inum(a[0])) ? 1.0 : -1.0); }

static Value v_audio_group_load(Frame&, Value* a, int) { return Value(sound_group_load(inum(a[0]))); }
static Value v_audio_group_is_loaded(Frame&, Value* a, int) { return Value(sound_group_loaded(inum(a[0]))); }

static Value v_audio_group_set_gain(Frame&, Value* a, int n) {
    sound_group_gain(inum(a[0]), num(a[1]), opt(a, n, 2, 0));
    return Value(0.0);
}

static Value v_audio_emitter_create(Frame&, Value*, int) { return Value((double)sound_emitter_create()); }
static Value v_audio_emitter_exists(Frame&, Value* a, int n) { return Value(n > 0 && !a[0].is_undef() && sound_emitter_exists(inum(a[0]))); }

static Value v_audio_emitter_free(Frame&, Value* a, int) {
    sound_emitter_free(inum(a[0]));
    return Value(0.0);
}

static Value v_audio_emitter_gain(Frame&, Value* a, int n) {
    sound_emitter_gain(inum(a[0]), num(a[1]), opt(a, n, 2, 0));
    return Value(0.0);
}

static Value v_audio_emitter_position(Frame&, Value* a, int) {
    sound_emitter_position(inum(a[0]), num(a[1]), num(a[2]), num(a[3]));
    return Value(0.0);
}

static Value v_audio_emitter_falloff(Frame&, Value* a, int) {
    sound_emitter_falloff(inum(a[0]), num(a[1]), num(a[2]), num(a[3]));
    return Value(0.0);
}

static Value v_audio_falloff_set_model(Frame&, Value* a, int) {
    sound_falloff_model(inum(a[0]));
    return Value(0.0);
}

static Value v_audio_listener_position(Frame&, Value* a, int) {
    sound_listener_position(num(a[0]), num(a[1]), num(a[2]));
    return Value(0.0);
}

static Value v_audio_listener_orientation(Frame&, Value* a, int) {
    sound_listener_orientation(num(a[0]), num(a[1]), num(a[2]), num(a[3]), num(a[4]), num(a[5]));
    return Value(0.0);
}

static Value v_audio_get_recorder_count(Frame&, Value*, int) { return Value(0.0); }
static Value v_audio_no_recorder(Frame&, Value*, int) { return Value(-1.0); }
static Value v_audio_stop_recording(Frame&, Value*, int) { return Value(0.0); }

static void add_audio(std::vector<Native>& out) {
    static const Native list[] = {
        {"audio_play_sound", v_audio_play_sound},
        {"audio_play_sound_on", v_audio_play_sound_on},
        {"audio_play_sound_at", v_audio_play_sound_at},
        {"audio_is_playing", v_audio_is_playing},
        {"audio_is_paused", v_audio_is_paused},
        {"audio_exists", v_audio_exists},
        {"audio_stop_sound", v_audio_stop_sound},
        {"audio_stop_all", v_audio_stop_all},
        {"audio_pause_sound", v_audio_pause_sound},
        {"audio_resume_sound", v_audio_resume_sound},
        {"audio_pause_all", v_audio_pause_all},
        {"audio_resume_all", v_audio_resume_all},
        {"audio_sound_gain", v_audio_sound_gain},
        {"audio_sound_get_gain", v_audio_sound_get_gain},
        {"audio_sound_pitch", v_audio_sound_pitch},
        {"audio_sound_get_pitch", v_audio_sound_get_pitch},
        {"audio_sound_get_track_position", v_audio_sound_get_track_position},
        {"audio_sound_set_track_position", v_audio_sound_set_track_position},
        {"audio_sound_length", v_audio_sound_length},
        {"audio_master_gain", v_audio_master_gain},
        {"audio_set_master_gain", v_audio_set_master_gain},
        {"audio_channel_num", v_audio_channel_num},
        {"audio_get_name", v_audio_get_name},
        {"audio_create_stream", v_audio_create_stream},
        {"audio_destroy_stream", v_audio_destroy_stream},
        {"audio_group_load", v_audio_group_load},
        {"audio_group_is_loaded", v_audio_group_is_loaded},
        {"audio_group_set_gain", v_audio_group_set_gain},
        {"audio_emitter_create", v_audio_emitter_create},
        {"audio_emitter_exists", v_audio_emitter_exists},
        {"audio_emitter_free", v_audio_emitter_free},
        {"audio_emitter_gain", v_audio_emitter_gain},
        {"audio_emitter_position", v_audio_emitter_position},
        {"audio_emitter_falloff", v_audio_emitter_falloff},
        {"audio_falloff_set_model", v_audio_falloff_set_model},
        {"audio_listener_position", v_audio_listener_position},
        {"audio_listener_orientation", v_audio_listener_orientation},
        {"audio_get_recorder_count", v_audio_get_recorder_count},
        {"audio_get_recorder_info", v_audio_no_recorder},
        {"audio_start_recording", v_audio_no_recorder},
        {"audio_stop_recording", v_audio_stop_recording},
    };
    out.insert(out.end(), std::begin(list), std::end(list));
}

static NativeGroup g_group(add_audio);

}
