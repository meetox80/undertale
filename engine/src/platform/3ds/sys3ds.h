#pragma once
#include <cstddef>
#include <cstdint>
#include <string>

namespace gfx {

size_t arena_free_bytes();
void* arena_try_alloc(size_t bytes);
size_t arena_largest_block();

struct Texture;
void set_bottom(Texture* t);

}

namespace plat {

bool spawn(void (*entry)(void*), void* arg, size_t stack, int prio, bool prefer_far_core, const char* name);
int main_priority();
void log_always(const char* fmt, ...);
bool suspended();
uint32_t audio_beat();
bool audio_running();
uint32_t audio_starved();

}

namespace loading {

void start();
void stop();
void frame();
void pause(bool paused);
void block(bool blocked);

}

namespace logfile {

void open(const std::string& dir);
void write(const char* text, size_t n, bool force);
void flush();
void close();
void start_dev();
void guard_thread(const char* name);

}
