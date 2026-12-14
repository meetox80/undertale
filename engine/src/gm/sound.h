#pragma once
#include <cstddef>
#include <string>

namespace gm {

struct SoundPlay {
    int sound = -1;
    int priority = 0;
    bool loop = false;
    double gain = 1;
    double offset = -1;
    double pitch = 1;
    int emitter = -1;
    bool at = false;
    double x = 0, y = 0, z = 0;
    double ref = 0, max = 1, factor = 1;
};

void sound_init();
void sound_shutdown();
void sound_update();
int sound_play(int snd, int priority, bool loop);
int sound_start(const SoundPlay& p);
void sound_stop(int id);
bool sound_playing(int id);
bool sound_paused(int id);
bool sound_exists(int id);
int sound_asset(int id);
void sound_pause(int id);
void sound_resume(int id);
void sound_pause_all();
void sound_resume_all();
void sound_stop_all();
void sound_gain(int id, double gain, double ms);
double sound_get_gain(int id);
void sound_pitch(int id, double pitch);
double sound_get_pitch(int id);
double sound_position(int id);
void sound_set_position(int id, double seconds);
double sound_length(int id);
void sound_master_gain(double gain);
void sound_channels(int n);
void sound_drop_cache();
size_t sound_cache_trim(size_t want);

int sound_create_stream(const std::string& path);
bool sound_destroy_stream(int id);

bool sound_group_load(int group);
bool sound_group_loaded(int group);
void sound_group_gain(int group, double gain, double ms);
int sound_group_event();

int sound_emitter_create();
bool sound_emitter_exists(int e);
void sound_emitter_free(int e);
void sound_emitter_gain(int e, double gain, double ms);
void sound_emitter_position(int e, double x, double y, double z);
void sound_emitter_falloff(int e, double ref, double max, double factor);
void sound_falloff_model(int model);
void sound_listener_position(double x, double y, double z);
void sound_listener_orientation(double ax, double ay, double az, double ux, double uy, double uz);

}
