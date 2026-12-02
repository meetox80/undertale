#pragma once
#include <cstddef>
#include <cstdint>
#include <string>

enum Button : uint32_t {
    BTN_UP = 1u << 0,
    BTN_DOWN = 1u << 1,
    BTN_LEFT = 1u << 2,
    BTN_RIGHT = 1u << 3,
    BTN_OK = 1u << 4,
    BTN_CANCEL = 1u << 5,
    BTN_MENU = 1u << 6,
    BTN_START = 1u << 7,
    BTN_SELECT = 1u << 8,
    BTN_L = 1u << 9,
    BTN_R = 1u << 10,
};

namespace plat {

struct Options {
    std::string data_root;
    std::string save_root;
    std::string game;
    int scale = 2;
    bool headless = false;
    bool fast = false;
    bool circle = false;
    int max_frames = 0;
    std::string input_script;
    std::string shot_prefix;
    std::string shot_frames;
    std::string start_room;
    bool trace = false;
    int tour = 0;
    int tour_start = 0;
    std::string usage;
    double shader_ns = 80.0;
};

bool init(int argc, char** argv);
void shutdown();
bool running();
void request_exit();
void poll();
uint32_t buttons();
uint64_t frame_count();
double time_seconds();
uint64_t time_us();
#if defined(__NDS__)
uint64_t ticks();
double ticks_to_seconds(uint64_t t);
#else
inline uint64_t ticks() { return time_us(); }
inline double ticks_to_seconds(uint64_t t) { return (double)t * 1e-6; }
#endif
size_t heap_used();
size_t heap_limit();
void frame_end();
const Options& options();
const std::string& data_root();
const std::string& save_root();
bool make_dir(const std::string& path);
void log(const char* fmt, ...);
bool circle_confirms();

struct File;
File* file_open(const std::string& path);
size_t file_read(File* f, void* dst, size_t size);
bool file_seek(File* f, int64_t pos);
int64_t file_size(File* f);
void file_close(File* f);

struct Mutex;
using ThreadFn = void (*)();
bool start_thread(ThreadFn fn);
Mutex* mutex_create();
void mutex_lock(Mutex* m);
void mutex_unlock(Mutex* m);
void sleep_ms(int ms);

void set_fullscreen(bool on);
bool fullscreen();
void set_touch(bool down, int x, int y);
bool touch(int& x, int& y);

void progress_span(float lo, float hi);
void progress_set(float fraction);
void progress_clear();
float progress();

void bottom_text(const std::string* lines, int count);

}
