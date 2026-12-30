#include "../audio_out.h"
#include "../gfx.h"
#include "../platform.h"
#include "../common/testing.h"
#include "wii.h"

#include <asndlib.h>
#include <gccore.h>
#include <malloc.h>
#include <ogc/lwp_watchdog.h>
#include <sys/stat.h>
#include <unistd.h>
#include <wiiuse/wpad.h>

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <new>
#include <string>
#include <vector>

namespace plat {

static Options g_opt;
static volatile bool g_running = true;
static uint32_t g_buttons = 0;
static uint64_t g_frame = 0;
static FILE* g_log = nullptr;
static size_t g_heap_limit = 0;
static u64 g_start = 0;
static u64 g_next_tick = 0;

static void power_pressed() { g_running = false; }
static void reset_pressed(u32, void*) { g_running = false; }
static void wiimote_power(s32) { g_running = false; }

size_t heap_limit() { return g_heap_limit; }

static size_t heap_free() {
    struct mallinfo mi = mallinfo();
    size_t mem1 = (uintptr_t)sbrk(0) >= 0x90000000u ? 0 : (size_t)SYS_GetArena1Size();
    return mem1 + (size_t)SYS_GetArena2Size() + (size_t)mi.fordblks + wii::arena_free();
}

static std::string app_dir(int argc, char** argv) {
    if (argc > 0 && argv && argv[0]) {
        std::string a = argv[0];
        size_t slash = a.find_last_of('/');
        if (slash != std::string::npos && a.find(':') != std::string::npos) return a.substr(0, slash);
    }
    struct stat st;
    if (stat("sd:/apps/undertale/undertale.pak", &st) == 0) return "sd:/apps/undertale";
    if (stat("usb:/apps/undertale/undertale.pak", &st) == 0) return "usb:/apps/undertale";
    return "sd:/apps/undertale";
}

static std::vector<std::string> read_args(const std::string& path) {
    std::vector<std::string> out;
    std::ifstream in(path);
    std::string word;
    while (in >> word) out.push_back(word);
    return out;
}

bool init(int argc, char** argv) {
    g_heap_limit = (size_t)SYS_GetArena1Size() + (size_t)SYS_GetArena2Size() + (size_t)mallinfo().arena;
    g_start = gettime();
    SYS_SetPowerCallback(power_pressed);
    SYS_SetResetCallback(reset_pressed);
    PAD_Init();
    WPAD_Init();
    WPAD_SetDataFormat(WPAD_CHAN_ALL, WPAD_FMT_BTNS_ACC_IR);
    WPAD_SetPowerButtonCallback(wiimote_power);
    wii::mount_storage();
    std::string base = app_dir(argc, argv);
    g_opt.data_root = base + "/undertale.pak";
    g_opt.save_root = base + "/saves";
    g_opt.shot_prefix = base + "/shot";
    g_log = std::fopen((base + "/log.txt").c_str(), "w");
    std::vector<std::string> args = read_args(base + "/args.txt");
    for (auto& a : args) {
        if (!a.empty() && a[0] != '-' && a.find(':') == std::string::npos && a.find('/') == std::string::npos && a.find('.') != std::string::npos) a = base + "/" + a;
    }
    testing::parse_args(g_opt, args);
    testing::setup(g_opt);
    make_dir(g_opt.save_root);
    gfx::init();
    return true;
}

void shutdown() {
    audio_out::stop();
    gfx::shutdown();
    if (g_log) std::fclose(g_log);
    WPAD_Shutdown();
    std::exit(0);
}

bool running() { return g_running; }
void request_exit() { g_running = false; }

static constexpr uint32_t DPAD = BTN_UP | BTN_DOWN | BTN_LEFT | BTN_RIGHT;

static uint32_t stick(float x, float y) {
    if (x * x + y * y < 0.25f) return 0;
    uint32_t b = 0;
    if (std::fabs(x) * 5 > std::fabs(y) * 2) b |= x < 0 ? BTN_LEFT : BTN_RIGHT;
    if (std::fabs(y) * 5 > std::fabs(x) * 2) b |= y > 0 ? BTN_UP : BTN_DOWN;
    return b;
}

static uint32_t joystick(const joystick_t& js) {
    if (js.mag < 0.5f) return 0;
    float rad = js.ang * 3.14159265f / 180.0f;
    return stick(std::sin(rad), std::cos(rad));
}

void poll() {
    PAD_ScanPads();
    WPAD_ScanPads();
    uint32_t b = 0;
    for (int i = 0; i < 4; i++) {
        u16 p = PAD_ButtonsHeld(i);
        if (p & PAD_BUTTON_UP) b |= BTN_UP;
        if (p & PAD_BUTTON_DOWN) b |= BTN_DOWN;
        if (p & PAD_BUTTON_LEFT) b |= BTN_LEFT;
        if (p & PAD_BUTTON_RIGHT) b |= BTN_RIGHT;
        if (p & PAD_BUTTON_A) b |= BTN_OK;
        if (p & PAD_BUTTON_B) b |= BTN_CANCEL;
        if (p & (PAD_BUTTON_X | PAD_BUTTON_Y)) b |= BTN_MENU;
        if (p & PAD_TRIGGER_L) b |= BTN_L;
        if (p & PAD_TRIGGER_R) b |= BTN_R;
        if (p & PAD_BUTTON_START) b |= BTN_START;
        if (p & PAD_TRIGGER_Z) b |= BTN_SELECT;
        if (!(b & DPAD)) b |= stick(PAD_StickX(i) / 80.0f, PAD_StickY(i) / 80.0f);
        WPADData* w = WPAD_Data(i);
        if (!w || w->err != WPAD_ERR_NONE) continue;
        u32 h = w->btns_h;
        if (h & (WPAD_BUTTON_HOME | WPAD_CLASSIC_BUTTON_HOME)) g_running = false;
        if (w->exp.type == WPAD_EXP_CLASSIC) {
            if (h & WPAD_CLASSIC_BUTTON_UP) b |= BTN_UP;
            if (h & WPAD_CLASSIC_BUTTON_DOWN) b |= BTN_DOWN;
            if (h & WPAD_CLASSIC_BUTTON_LEFT) b |= BTN_LEFT;
            if (h & WPAD_CLASSIC_BUTTON_RIGHT) b |= BTN_RIGHT;
            if (h & WPAD_CLASSIC_BUTTON_A) b |= BTN_OK;
            if (h & WPAD_CLASSIC_BUTTON_B) b |= BTN_CANCEL;
            if (h & (WPAD_CLASSIC_BUTTON_X | WPAD_CLASSIC_BUTTON_Y)) b |= BTN_MENU;
            if (h & (WPAD_CLASSIC_BUTTON_FULL_L | WPAD_CLASSIC_BUTTON_ZL)) b |= BTN_L;
            if (h & (WPAD_CLASSIC_BUTTON_FULL_R | WPAD_CLASSIC_BUTTON_ZR)) b |= BTN_R;
            if (h & WPAD_CLASSIC_BUTTON_PLUS) b |= BTN_START;
            if (h & WPAD_CLASSIC_BUTTON_MINUS) b |= BTN_SELECT;
            if (!(b & DPAD)) b |= joystick(w->exp.classic.ljs);
            continue;
        }
        if (h & WPAD_BUTTON_RIGHT) b |= BTN_UP;
        if (h & WPAD_BUTTON_LEFT) b |= BTN_DOWN;
        if (h & WPAD_BUTTON_UP) b |= BTN_LEFT;
        if (h & WPAD_BUTTON_DOWN) b |= BTN_RIGHT;
        if (h & WPAD_BUTTON_2) b |= BTN_OK;
        if (h & WPAD_BUTTON_1) b |= BTN_CANCEL;
        if (h & (WPAD_BUTTON_A | WPAD_BUTTON_B)) b |= BTN_MENU;
        if (h & WPAD_BUTTON_PLUS) b |= BTN_START;
        if (h & WPAD_BUTTON_MINUS) b |= BTN_SELECT;
        if (w->exp.type == WPAD_EXP_NUNCHUK && !(b & DPAD)) b |= joystick(w->exp.nunchuk.js);
    }
    b |= testing::buttons(g_frame);
    g_buttons = b;
}

uint32_t buttons() { return g_buttons; }
uint64_t frame_count() { return g_frame; }

uint64_t time_us() { return (uint64_t)ticks_to_microsecs(diff_ticks(g_start, gettime())); }

double time_seconds() { return (double)time_us() / 1000000.0; }

size_t heap_used() {
    size_t free = heap_free();
    return g_heap_limit > free ? g_heap_limit - free : 0;
}

static void write_bmp(const std::string& path, const uint32_t* px, int w, int h) {
    FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) return;
    int row = (w * 3 + 3) & ~3;
    uint8_t hdr[54] = {'B', 'M'};
    auto put32 = [&](int at, uint32_t v) {
        for (int i = 0; i < 4; i++) hdr[at + i] = (uint8_t)(v >> (i * 8));
    };
    put32(2, 54 + (uint32_t)row * h);
    put32(10, 54);
    put32(14, 40);
    put32(18, (uint32_t)w);
    put32(22, (uint32_t)h);
    hdr[26] = 1;
    hdr[28] = 24;
    put32(34, (uint32_t)row * h);
    std::fwrite(hdr, 1, sizeof(hdr), f);
    std::vector<uint8_t> line((size_t)row, 0);
    for (int y = h - 1; y >= 0; y--) {
        for (int x = 0; x < w; x++) {
            uint32_t c = px[(size_t)y * w + x];
            line[(size_t)x * 3] = (uint8_t)(c >> 16);
            line[(size_t)x * 3 + 1] = (uint8_t)(c >> 8);
            line[(size_t)x * 3 + 2] = (uint8_t)c;
        }
        std::fwrite(line.data(), 1, line.size(), f);
    }
    std::fclose(f);
}

static void write_shot() {
    std::vector<uint32_t> px((size_t)gfx::SCREEN_W * gfx::SCREEN_H);
    if (!gfx::read_pixels(nullptr, 0, 0, gfx::SCREEN_W, gfx::SCREEN_H, px.data())) return;
    write_bmp(testing::shot_path(g_opt, g_frame, "bmp"), px.data(), gfx::SCREEN_W, gfx::SCREEN_H);
}

static void pace() {
    if (VIDEO_GetCurrentTvMode() != VI_PAL) {
        VIDEO_WaitVSync();
        return;
    }
    u64 step = secs_to_ticks(1) / 60, now = gettime();
    if (!g_next_tick || now > g_next_tick + step * 4) g_next_tick = now;
    g_next_tick += step;
    if (now < g_next_tick) usleep((useconds_t)ticks_to_microsecs(g_next_tick - now));
}

void frame_end() {
    gfx::end_frame();
    if (testing::shot_due(g_frame)) write_shot();
    if (!g_opt.fast) pace();
    g_frame++;
    if (g_opt.max_frames > 0 && g_frame >= (uint64_t)g_opt.max_frames) g_running = false;
    if (testing::exit_due(g_frame)) g_running = false;
}

const Options& options() { return g_opt; }
const std::string& data_root() { return g_opt.data_root; }
const std::string& save_root() { return g_opt.save_root; }

bool make_dir(const std::string& path) { return mkdir(path.c_str(), 0777) == 0; }

void log(const char* fmt, ...) {
    if (!g_log) return;
    va_list ap;
    va_start(ap, fmt);
    std::vfprintf(g_log, fmt, ap);
    va_end(ap);
    std::fputc('\n', g_log);
    std::fflush(g_log);
}

bool circle_confirms() { return false; }

struct Mutex {
    mutex_t m;
};

struct ThreadStart {
    ThreadFn fn;
};

static void* thread_entry(void* arg) {
    ThreadStart* s = (ThreadStart*)arg;
    ThreadFn fn = s->fn;
    delete s;
    if (fn) fn();
    return nullptr;
}

bool start_thread(ThreadFn fn) {
    lwp_t th;
    ThreadStart* s = new ThreadStart{fn};
    if (LWP_CreateThread(&th, thread_entry, s, nullptr, 256 * 1024, 48) < 0) {
        delete s;
        return false;
    }
    return true;
}

Mutex* mutex_create() {
    Mutex* m = new Mutex();
    LWP_MutexInit(&m->m, false);
    return m;
}

void mutex_lock(Mutex* m) { LWP_MutexLock(m->m); }
void mutex_unlock(Mutex* m) { LWP_MutexUnlock(m->m); }
void sleep_ms(int ms) { usleep((useconds_t)ms * 1000); }

}

namespace audio_out {

constexpr int BUFFERS = 3;

static MixFn g_fn = nullptr;
static lwp_t g_thread = LWP_THREAD_NULL;
static mutex_t g_lock = LWP_MUTEX_NULL;
static volatile bool g_run = false;
static int16_t g_buf[BUFFERS][BLOCK * 2] __attribute__((aligned(32)));

static void mix(int i) {
    lock();
    if (g_fn) g_fn(g_buf[i], BLOCK);
    else std::memset(g_buf[i], 0, sizeof(g_buf[i]));
    unlock();
    DCFlushRange(g_buf[i], sizeof(g_buf[i]));
}

static void* audio_thread(void*) {
    int next = 0;
    mix(next);
    ASND_SetVoice(0, VOICE_STEREO_16BIT, RATE, 0, g_buf[next], sizeof(g_buf[next]), MAX_VOLUME, MAX_VOLUME, nullptr);
    next = (next + 1) % BUFFERS;
    mix(next);
    while (g_run) {
        if (ASND_StatusVoice(0) == SND_UNUSED) {
            ASND_SetVoice(0, VOICE_STEREO_16BIT, RATE, 0, g_buf[next], sizeof(g_buf[next]), MAX_VOLUME, MAX_VOLUME, nullptr);
            next = (next + 1) % BUFFERS;
            mix(next);
        } else if (ASND_TestVoiceBufferReady(0) == 1) {
            ASND_AddVoice(0, g_buf[next], sizeof(g_buf[next]));
            next = (next + 1) % BUFFERS;
            mix(next);
        } else {
            usleep(1000);
        }
    }
    return nullptr;
}

bool start(MixFn fn) {
    g_fn = fn;
    LWP_MutexInit(&g_lock, false);
    ASND_Init();
    ASND_Pause(0);
    g_run = true;
    if (LWP_CreateThread(&g_thread, audio_thread, nullptr, nullptr, 64 * 1024, 80) < 0) {
        g_run = false;
        return false;
    }
    return true;
}

void stop() {
    if (!g_run) return;
    g_run = false;
    LWP_JoinThread(g_thread, nullptr);
    ASND_StopVoice(0);
    ASND_End();
    LWP_MutexDestroy(g_lock);
}

void lock() {
    if (g_lock != LWP_MUTEX_NULL) LWP_MutexLock(g_lock);
}

void unlock() {
    if (g_lock != LWP_MUTEX_NULL) LWP_MutexUnlock(g_lock);
}

}

constexpr size_t LARGE_BLOCK = 64 * 1024;
constexpr size_t MEM1_RESERVE = 8u << 20;

// Large blocks go to untouched MEM1 while enough of it stays free for small ones, which leaves the MEM2 arena to textures.
static void* large_alloc(size_t size) {
    if ((size_t)SYS_GetArena1Size() >= size + MEM1_RESERVE) {
        if (void* p = std::malloc(size)) return p;
    }
    return wii::arena_alloc(size);
}

static bool (*g_reclaim)(size_t) = nullptr;
static lwp_t g_reclaim_thread = LWP_THREAD_NULL;

void wii::set_reclaim(bool (*fn)(size_t bytes)) {
    g_reclaim = fn;
    g_reclaim_thread = LWP_GetSelf();
}

static bool reclaim(size_t size) {
    static bool busy = false;
    if (!g_reclaim || LWP_GetSelf() != g_reclaim_thread || busy) return false;
    busy = true;
    bool freed = g_reclaim(size);
    busy = false;
    return freed;
}

static void* try_alloc(size_t size) {
    void* p = size >= LARGE_BLOCK ? large_alloc(size) : nullptr;
    if (!p) p = std::malloc(size);
    if (!p && size < LARGE_BLOCK) p = wii::arena_alloc(size);
    return p;
}

static void* checked_alloc(size_t size) {
    if (size == 0) size = 1;
    void* p = try_alloc(size);
    while (!p && reclaim(size)) p = try_alloc(size);
    if (!p) {
        plat::log("out of memory: %u bytes requested, heap used %u of %u KB", (unsigned)size, (unsigned)(plat::heap_used() / 1024),
                  (unsigned)(plat::heap_limit() / 1024));
        throw std::bad_alloc();
    }
    return p;
}

void* operator new(size_t size) { return checked_alloc(size); }
void* operator new[](size_t size) { return checked_alloc(size); }
void operator delete(void* p) noexcept { gfx::release(p); }
void operator delete[](void* p) noexcept { gfx::release(p); }
void operator delete(void* p, size_t) noexcept { gfx::release(p); }
void operator delete[](void* p, size_t) noexcept { gfx::release(p); }
