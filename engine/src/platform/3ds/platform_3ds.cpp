#include "../audio_out.h"
#include "../gfx.h"
#include "../platform.h"
#include "../common/testing.h"
#include "../crumb.h"
#include "../../gm/draw.h"
#include "../../gm/runtime.h"
#include "../../gm/bottom_ui.h"
#include "build_info.h"
#include "sys3ds.h"

#include <3ds.h>
#include <malloc.h>
#include <sys/stat.h>

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include <sstream>
#include <string>
#include <vector>

extern "C" {
extern u32 __ctru_heap;
extern u32 __ctru_heap_size;
extern u32 __ctru_linear_heap;
extern u32 __ctru_linear_heap_size;
extern char* fake_heap_start;
extern char* fake_heap_end;
void mappableInit(u32 addrMin, u32 addrMax);

void __system_allocateHeaps(void) {
    Handle reslimit = 0;
    if (R_FAILED(svcGetResourceLimit(&reslimit, CUR_PROCESS_HANDLE))) svcBreak(USERBREAK_PANIC);
    s64 max_commit = 0, cur_commit = 0;
    ResourceLimitType type = RESLIMIT_COMMIT;
    svcGetResourceLimitLimitValues(&max_commit, reslimit, &type, 1);
    svcGetResourceLimitCurrentValues(&cur_commit, reslimit, &type, 1);
    svcCloseHandle(reslimit);
    u32 remaining = (u32)(max_commit - cur_commit) & ~0xFFFu;
    __ctru_heap_size = (remaining / 100 * 45) & ~0xFFFu;
    __ctru_linear_heap_size = remaining - __ctru_heap_size;
    if (R_FAILED(svcControlMemory(&__ctru_heap, OS_HEAP_AREA_BEGIN, 0x0, __ctru_heap_size, MEMOP_ALLOC, (MemPerm)(MEMPERM_READ | MEMPERM_WRITE))))
        svcBreak(USERBREAK_PANIC);
    if (R_FAILED(svcControlMemory(&__ctru_linear_heap, 0x0, 0x0, __ctru_linear_heap_size, MEMOP_ALLOC_LINEAR, (MemPerm)(MEMPERM_READ | MEMPERM_WRITE))))
        svcBreak(USERBREAK_PANIC);
    mappableInit(OS_MAP_AREA_BEGIN, OS_MAP_AREA_END);
    fake_heap_start = (char*)__ctru_heap;
    fake_heap_end = fake_heap_start + __ctru_heap_size;
}
}

namespace plat {

static Options g_opt;
static volatile bool g_running = true;
static uint32_t g_buttons = 0;
static uint64_t g_frame = 0;
static aptHookCookie g_apt_cookie;
static bool g_new3ds = false;
static s32 g_main_prio = 0x30;
static volatile bool g_suspended = false;
static double g_worst_present = 0;
static bool g_ptmu = false;
static u64 g_start_tick = 0;
static LightLock g_log_lock = 1;
static char g_last_line[512];
static int g_repeats = 0;

static constexpr double STATS_EVERY = 5.0;
static constexpr double SLOW_FRAME = 0.2;
static double g_stats_at = 0;
static uint64_t g_stats_frame = 0;
static double g_last_frame_at = 0;
static double g_worst_frame = 0;
static gm::TextureStats g_frame_tex;
static size_t g_linear_fallback = 0;

static constexpr u32 CPU_LIMIT_RUNNING = 80;
static constexpr u32 CPU_LIMIT_SUSPENDED = 5;

static void apt_hook(APT_HookType hook, void*) {
    static const char* const NAMES[] = {"suspend", "restore", "sleep", "wakeup", "exit"};
    if (hook >= 0 && hook < (int)(sizeof(NAMES) / sizeof(NAMES[0]))) log("apt: %s", NAMES[hook]);
    if (hook == APTHOOK_ONEXIT) g_running = false;
    if (hook == APTHOOK_ONSUSPEND || hook == APTHOOK_ONSLEEP) {
        g_suspended = true;
        logfile::flush();
        loading::pause(true);
        APT_SetAppCpuTimeLimit(CPU_LIMIT_SUSPENDED);
    }
    if (hook == APTHOOK_ONRESTORE || hook == APTHOOK_ONWAKEUP) {
        APT_SetAppCpuTimeLimit(CPU_LIMIT_RUNNING);
        loading::pause(false);
        g_suspended = false;
    }
}

size_t heap_limit() { return (size_t)__ctru_heap_size + (size_t)__ctru_linear_heap_size; }

size_t heap_used() {
    struct mallinfo mi = mallinfo();
    size_t linear_free = gfx::arena_free_bytes();
    size_t linear_used = __ctru_linear_heap_size > linear_free ? __ctru_linear_heap_size - linear_free : 0;
    return (size_t)mi.uordblks + linear_used;
}

static std::string dir_of(const std::string& path) {
    size_t slash = path.find_last_of('/');
    return slash == std::string::npos ? std::string() : path.substr(0, slash);
}

static std::vector<std::string> read_args(const std::string& path) {
    std::vector<std::string> out;
    FILE* f = std::fopen(path.c_str(), "r");
    if (!f) return out;
    char line[1024];
    while (std::fgets(line, sizeof(line), f)) {
        std::stringstream ss(line);
        std::string tok;
        while (ss >> tok) out.push_back(tok);
    }
    std::fclose(f);
    return out;
}

bool init(int argc, char** argv) {
    g_start_tick = svcGetSystemTick();
    osSetSpeedupEnable(true);
    APT_SetAppCpuTimeLimit(CPU_LIMIT_RUNNING);
    bool n3ds = false;
    APT_CheckNew3DS(&n3ds);
    g_new3ds = n3ds;
    svcGetThreadPriority(&g_main_prio, CUR_THREAD_HANDLE);
    aptHook(&g_apt_cookie, apt_hook, nullptr);
    std::string self = argc > 0 && argv[0] && std::strstr(argv[0], ".3dsx") ? std::string(argv[0]) : std::string("sdmc:/3ds/undertale/undertale.3dsx");
    std::string base = dir_of(self);
    if (base.empty()) base = "sdmc:/3ds/undertale";
    mkdir("sdmc:/3ds", 0777);
    mkdir(base.c_str(), 0777);
    g_opt.data_root = base + "/undertale.pak";
    g_opt.save_root = base + "/saves";
    make_dir(g_opt.save_root);
    logfile::open(base);
    g_opt.shot_prefix = base + "/shot";
    std::vector<std::string> args = read_args(base + "/args.txt");
    for (auto& a : args) {
        if (!a.empty() && a[0] != '-' && a.find(':') == std::string::npos && a.find('/') == std::string::npos && a.find('.') != std::string::npos) a = base + "/" + a;
    }
    testing::parse_args(g_opt, args);
    testing::setup(g_opt);
#if defined(PORT_DEV)
    logfile::start_dev();
    g_ptmu = R_SUCCEEDED(ptmuInit());
    static const char BUILD[] = " dev";
#else
    static const char BUILD[] = "";
#endif
    log("undertale for 3ds %s %s%s: %s, heap %u KB, linear %u KB", PORT_VERSION, PORT_COMMIT, BUILD, g_new3ds ? "new 3ds" : "old 3ds", (unsigned)(__ctru_heap_size / 1024),
        (unsigned)(__ctru_linear_heap_size / 1024));
    gfx::init();
    log("gfx: ready, vram free %u KB, linear free %u KB", (unsigned)(vramSpaceFree() >> 10), (unsigned)(gfx::arena_free_bytes() >> 10));
    g_stats_at = g_last_frame_at = time_seconds();
    loading::start();
    return true;
}

void shutdown() {
    audio_out::stop();
    loading::stop();
    gfx::shutdown();
    if (g_ptmu) ptmuExit();
    logfile::close();
    aptUnhook(&g_apt_cookie);
    std::exit(0);
}

bool running() { return g_running; }
void request_exit() { g_running = false; }

void poll() {
    crumb::phase("poll");
    if (!aptMainLoop()) g_running = false;
    hidScanInput();
    u32 k = hidKeysHeld();
    if (k & KEY_TOUCH) {
        touchPosition tp;
        hidTouchRead(&tp);
        set_touch(true, tp.px, tp.py);
    } else {
        set_touch(false, 0, 0);
    }
    uint32_t b = 0;
    if (k & KEY_DUP) b |= BTN_UP;
    if (k & KEY_DDOWN) b |= BTN_DOWN;
    if (k & KEY_DLEFT) b |= BTN_LEFT;
    if (k & KEY_DRIGHT) b |= BTN_RIGHT;
    if (!(b & (BTN_UP | BTN_DOWN | BTN_LEFT | BTN_RIGHT))) {
        if (k & KEY_CPAD_UP) b |= BTN_UP;
        if (k & KEY_CPAD_DOWN) b |= BTN_DOWN;
        if (k & KEY_CPAD_LEFT) b |= BTN_LEFT;
        if (k & KEY_CPAD_RIGHT) b |= BTN_RIGHT;
    }
    if (k & KEY_A) b |= BTN_OK;
    if (k & KEY_B) b |= BTN_CANCEL;
    if (k & (KEY_X | KEY_Y)) b |= BTN_MENU;
    if (k & (KEY_L | KEY_ZL)) b |= BTN_L;
    if (k & (KEY_R | KEY_ZR)) b |= BTN_R;
    if (k & KEY_START) b |= BTN_START;
    if (k & KEY_SELECT) b |= BTN_SELECT;
    b |= testing::buttons(g_frame);
    g_buttons = b;
}

uint32_t buttons() { return g_buttons; }
uint64_t frame_count() { return g_frame; }

double time_seconds() { return (double)svcGetSystemTick() / (double)SYSCLOCK_ARM11; }

uint64_t time_us() { return (uint64_t)((double)svcGetSystemTick() * 1000000.0 / (double)SYSCLOCK_ARM11); }

static bool write_bmp(const std::string& path, const uint32_t* px, int w, int h) {
    FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) return false;
    int row = (w * 3 + 3) & ~3;
    uint32_t size = 54 + (uint32_t)row * h;
    unsigned char hdr[54] = {'B', 'M'};
    auto put32 = [&](int off, uint32_t v) {
        hdr[off] = v & 255;
        hdr[off + 1] = (v >> 8) & 255;
        hdr[off + 2] = (v >> 16) & 255;
        hdr[off + 3] = (v >> 24) & 255;
    };
    put32(2, size);
    put32(10, 54);
    put32(14, 40);
    put32(18, (uint32_t)w);
    put32(22, (uint32_t)h);
    hdr[26] = 1;
    hdr[28] = 24;
    put32(34, (uint32_t)row * h);
    std::fwrite(hdr, 1, 54, f);
    std::vector<unsigned char> line(row, 0);
    for (int y = h - 1; y >= 0; y--) {
        for (int x = 0; x < w; x++) {
            uint32_t p = px[(size_t)y * w + x];
            line[x * 3] = (p >> 16) & 255;
            line[x * 3 + 1] = (p >> 8) & 255;
            line[x * 3 + 2] = p & 255;
        }
        std::fwrite(line.data(), 1, line.size(), f);
    }
    return std::fclose(f) == 0;
}

static void write_shot() {
    const uint32_t* px = gfx::framebuffer();
    if (!px) return;
    std::string path = testing::shot_path(g_opt, g_frame, "bmp");
    if (write_bmp(path, px, gfx::SCREEN_W, gfx::SCREEN_H)) log("shot %s", path.c_str());
}

static void log_stats(double now) {
    struct mallinfo mi = mallinfo();
    gm::TextureStats t = gm::texture_stats();
    double span = now - g_stats_at;
    log("stats: %.1f fps, worst frame %d ms | heap used %u KB free %u KB of %u KB | linear free %u KB largest %u KB, fallback %u KB | vram free %u KB | "
        "textures %u KB in %d pages, %llu loads (%llu KB), %llu evictions, %llu failures",
        span > 0 ? (double)(g_frame - g_stats_frame) / span : 0.0, (int)(g_worst_frame * 1000), (unsigned)(mi.uordblks >> 10), (unsigned)(mi.fordblks >> 10),
        (unsigned)(__ctru_heap_size >> 10), (unsigned)(gfx::arena_free_bytes() >> 10), (unsigned)(gfx::arena_largest_block() >> 10),
        (unsigned)(g_linear_fallback >> 10), (unsigned)(vramSpaceFree() >> 10), (unsigned)(t.bytes >> 10), t.resident, (unsigned long long)t.loads,
        (unsigned long long)(t.load_bytes >> 10), (unsigned long long)t.evictions, (unsigned long long)t.failures);
#if defined(PORT_DEV)
    static uint32_t starved_seen = 0;
    uint32_t starved = audio_starved();
    u32 cpu = 0;
    APT_GetAppCpuTimeLimit(&cpu);
    char battery[64] = "unavailable";
    u8 level = 0, charging = 0;
    bool adapter = false;
    if (g_ptmu && R_SUCCEEDED(PTMU_GetBatteryLevel(&level)) && R_SUCCEEDED(PTMU_GetBatteryChargeState(&charging)) && R_SUCCEEDED(PTMU_GetAdapterState(&adapter)))
        std::snprintf(battery, sizeof(battery), "%u/5%s%s", (unsigned)level, charging ? ", charging" : "", adapter ? ", plugged in" : "");
    log("dev stats: worst present %d ms | audio ran dry %u times | battery %s | cpu limit %u%%", (int)(g_worst_present * 1000), (unsigned)(starved - starved_seen),
        battery, (unsigned)cpu);
    starved_seen = starved;
    g_worst_present = 0;
#endif
    g_stats_at = now;
    g_stats_frame = g_frame;
    g_worst_frame = 0;
}

static double g_last_present = 0;

static void frame_stats() {
    double now = time_seconds();
    gm::FrameProfile prof = gm::frame_profile_take();
    double dt = now - g_last_frame_at;
    g_last_frame_at = now;
    g_worst_frame = std::max(g_worst_frame, dt);
    gm::TextureStats t = gm::texture_stats();
    if (dt >= SLOW_FRAME) {
        log("slow frame: %d ms, %llu page loads (%llu KB), %llu evictions, %llu failures", (int)(dt * 1000), (unsigned long long)(t.loads - g_frame_tex.loads),
            (unsigned long long)((t.load_bytes - g_frame_tex.load_bytes) >> 10), (unsigned long long)(t.evictions - g_frame_tex.evictions),
            (unsigned long long)(t.failures - g_frame_tex.failures));
        char phases[256];
        int n = 0;
        for (int i = 0; i < gm::PROF_COUNT && n < (int)sizeof(phases); i++) {
            if (prof.phase[i] >= 0.001) n += std::snprintf(phases + n, sizeof(phases) - n, "%s%s %d", n ? ", " : "", gm::prof_phase_name(i), (int)(prof.phase[i] * 1000));
        }
        if (!n) std::snprintf(phases, sizeof(phases), "none");
        log("slow frame in %s: %d steps, %s ms, gpu+present %d ms; slowest event %d ms in %s (type %d sub %d)", gm::prof_room_name().c_str(), prof.steps, phases,
            (int)(g_last_present * 1000), (int)(prof.worst_event * 1000), gm::prof_object_name(prof.worst_object).c_str(), prof.worst_type, prof.worst_sub);
    }
    g_frame_tex = t;
    if (now - g_stats_at >= STATS_EVERY) log_stats(now);
}

void frame_end() {
    crumb::phase("present");
    double present_at = time_seconds();
    gfx::set_bottom(gm::bottom_ui_texture());
    gfx::end_frame();
    g_last_present = time_seconds() - present_at;
    g_worst_present = std::max(g_worst_present, g_last_present);
    crumb::phase("frame end");
    frame_stats();
    loading::frame();
    if (testing::shot_due(g_frame)) write_shot();
    g_frame++;
    if (g_opt.max_frames > 0 && g_frame >= (uint64_t)g_opt.max_frames) g_running = false;
    if (testing::exit_due(g_frame)) g_running = false;
}

const Options& options() { return g_opt; }
const std::string& data_root() { return g_opt.data_root; }
const std::string& save_root() { return g_opt.save_root; }

bool make_dir(const std::string& path) { return mkdir(path.c_str(), 0777) == 0; }

static void emit(bool force, const char* fmt, va_list ap) {
    char line[512];
    std::vsnprintf(line, sizeof(line), fmt, ap);
    double t = g_start_tick ? (double)(svcGetSystemTick() - g_start_tick) / (double)SYSCLOCK_ARM11 : 0.0;
    char out[600];
    LightLock_Lock(&g_log_lock);
    if (std::strcmp(line, g_last_line) == 0) {
        g_repeats++;
        LightLock_Unlock(&g_log_lock);
        return;
    }
    if (g_repeats) {
        int n = std::snprintf(out, sizeof(out), "[%9.3f f%llu] (previous line repeated %d more times)\n", t, (unsigned long long)g_frame, g_repeats);
        logfile::write(out, (size_t)std::clamp(n, 0, (int)sizeof(out) - 1), force);
    }
    int n = std::snprintf(out, sizeof(out), "[%9.3f f%llu] %s\n", t, (unsigned long long)g_frame, line);
    if (n >= (int)sizeof(out)) out[sizeof(out) - 2] = '\n';
    logfile::write(out, (size_t)std::clamp(n, 0, (int)sizeof(out) - 1), force);
    std::memcpy(g_last_line, line, sizeof(line));
    g_repeats = 0;
    LightLock_Unlock(&g_log_lock);
}

void log(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    emit(false, fmt, ap);
    va_end(ap);
}

void log_always(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    emit(true, fmt, ap);
    va_end(ap);
}

bool suspended() { return g_suspended; }

bool circle_confirms() { return false; }

struct Mutex {
    LightLock lock;
};

static void thread_entry(void* arg) {
    ThreadFn fn = (ThreadFn)arg;
    if (fn) fn();
}

struct ThreadStart {
    void (*entry)(void*);
    void* arg;
    const char* name;
};

static void thread_start(void* p) {
    ThreadStart s = *(ThreadStart*)p;
    delete (ThreadStart*)p;
    logfile::guard_thread(s.name);
    s.entry(s.arg);
}

bool spawn(void (*entry)(void*), void* arg, size_t stack, int prio, bool prefer_far_core, const char* name) {
    int cores[3];
    int n = 0;
    if (prefer_far_core && g_new3ds) cores[n++] = 2;
    cores[n++] = 1;
    cores[n++] = -2;
    prio = std::clamp(prio, 0x18, 0x3F);
    ThreadStart* start = new ThreadStart{entry, arg, name};
    for (int i = 0; i < n; i++) {
        if (threadCreate(thread_start, start, stack, prio, cores[i], true)) return true;
    }
    delete start;
    return false;
}

bool start_thread(ThreadFn fn) { return spawn(thread_entry, (void*)fn, 64 * 1024, g_main_prio + 1, false, "worker"); }

int main_priority() { return g_main_prio; }

Mutex* mutex_create() {
    Mutex* m = new Mutex();
    LightLock_Init(&m->lock);
    return m;
}

void mutex_lock(Mutex* m) { LightLock_Lock(&m->lock); }
void mutex_unlock(Mutex* m) { LightLock_Unlock(&m->lock); }
void sleep_ms(int ms) { svcSleepThread((s64)ms * 1000000LL); }

}

namespace audio_out {

constexpr int BUFFERS = 4;

static MixFn g_fn = nullptr;
static LightLock g_lock = 1;
static LightEvent g_event;
static ndspWaveBuf g_wave[BUFFERS];
static int16_t* g_pcm = nullptr;
static volatile bool g_run = false;
static volatile bool g_done = true;
static bool g_ndsp = false;

static void ndsp_callback(void*) { LightEvent_Signal(&g_event); }

static void fill(ndspWaveBuf& wb) {
    int16_t* out = wb.data_pcm16;
    lock();
    if (g_fn) g_fn(out, BLOCK);
    else std::memset(out, 0, (size_t)BLOCK * 4);
    unlock();
    DSP_FlushDataCache(out, (u32)BLOCK * 4);
    ndspChnWaveBufAdd(0, &wb);
}

static volatile uint32_t g_beat = 0;
static volatile uint32_t g_starved = 0;

static void audio_thread(void*) {
    bool primed = false;
    while (g_run) {
        int refilled = 0;
        for (auto& wb : g_wave) {
            if (wb.status == NDSP_WBUF_DONE || wb.status == NDSP_WBUF_FREE) {
                fill(wb);
                refilled++;
            }
        }
        if (primed && refilled == BUFFERS) g_starved = g_starved + 1;
        primed = true;
        g_beat = g_beat + 1;
        LightEvent_Wait(&g_event);
    }
    g_done = true;
}

bool start(MixFn fn) {
    g_fn = fn;
    if (R_FAILED(ndspInit())) {
        plat::log("audio: ndspInit failed; sound needs sdmc:/3ds/dspfirm.cdc (dump it with DSP1)");
        return false;
    }
    g_ndsp = true;
    ndspSetOutputMode(NDSP_OUTPUT_STEREO);
    ndspChnReset(0);
    ndspChnSetInterp(0, NDSP_INTERP_LINEAR);
    ndspChnSetRate(0, (float)RATE);
    ndspChnSetFormat(0, NDSP_FORMAT_STEREO_PCM16);
    float mix[12] = {1.0f, 1.0f};
    ndspChnSetMix(0, mix);
    g_pcm = (int16_t*)gfx::alloc((size_t)BLOCK * 4 * BUFFERS);
    if (!g_pcm) return false;
    std::memset(g_pcm, 0, (size_t)BLOCK * 4 * BUFFERS);
    std::memset(g_wave, 0, sizeof(g_wave));
    for (int i = 0; i < BUFFERS; i++) {
        g_wave[i].data_pcm16 = g_pcm + (size_t)i * BLOCK * 2;
        g_wave[i].nsamples = BLOCK;
    }
    LightEvent_Init(&g_event, RESET_ONESHOT);
    ndspSetCallback(ndsp_callback, nullptr);
    g_run = true;
    g_done = false;
    if (!plat::spawn(audio_thread, nullptr, 32 * 1024, plat::main_priority() - 2, true, "audio")) {
        g_run = false;
        g_done = true;
        plat::log("audio: cannot start the mixing thread");
        return false;
    }
    return true;
}

void stop() {
    if (!g_ndsp) return;
    if (g_run) {
        g_run = false;
        LightEvent_Signal(&g_event);
        for (int i = 0; i < 100 && !g_done; i++) svcSleepThread(2000000LL);
    }
    ndspChnWaveBufClear(0);
    ndspExit();
    g_ndsp = false;
}

void lock() { LightLock_Lock(&g_lock); }
void unlock() { LightLock_Unlock(&g_lock); }

}

namespace plat {

uint32_t audio_beat() { return audio_out::g_beat; }
bool audio_running() { return audio_out::g_run && audio_out::g_ndsp; }
uint32_t audio_starved() { return audio_out::g_starved; }

}

static void* try_alloc(size_t size) {
    if (size > (size_t)PTRDIFF_MAX) return nullptr;
    void* p = std::malloc(size);
    if (p) return p;
    p = gfx::arena_try_alloc(size);
    if (p) {
        plat::g_linear_fallback += size;
        plat::log("memory: heap full, %u KB went to linear memory (%u KB so far)", (unsigned)(size >> 10), (unsigned)(plat::g_linear_fallback >> 10));
    }
    return p;
}

static void* checked_alloc(size_t size) {
    void* p = try_alloc(size ? size : 1);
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
