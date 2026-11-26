#include "../audio_out.h"
#include "../gfx.h"
#include "../platform.h"
#include "../common/testing.h"

#include <malloc.h>
#include <pspaudio.h>
#include <pspctrl.h>
#include <pspdisplay.h>
#include <pspiofilemgr.h>
#include <pspkernel.h>
#include <psppower.h>
#include <pspsdk.h>
#include <psputility.h>

#include <algorithm>
#include <csignal>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <new>
#include <sstream>
#include <string>
#include <vector>

PSP_MODULE_INFO("undertale", 0, 1, 0);
PSP_MAIN_THREAD_ATTR(THREAD_ATTR_USER | THREAD_ATTR_VFPU);
PSP_HEAP_THRESHOLD_SIZE_KB(1024);
PSP_HEAP_SIZE_KB(-3072);
PSP_MAIN_THREAD_STACK_SIZE_KB(1024);

namespace plat {

static Options g_opt;
static volatile bool g_running = true;
static uint32_t g_buttons = 0;
static uint64_t g_frame = 0;
static char g_log_path[256] = "";
static bool g_swap_confirm = false;
static size_t g_heap_limit = 0;

static void append_log(const char* text, size_t len) {
    if (!g_log_path[0] || !len) return;
    SceUID fd = sceIoOpen(g_log_path, PSP_O_WRONLY | PSP_O_CREAT | PSP_O_APPEND, 0777);
    if (fd < 0) return;
    sceIoWrite(fd, text, len);
    sceIoClose(fd);
}

[[noreturn]] static void fatal_exit(const char* what) {
    SceKernelThreadInfo info;
    std::memset(&info, 0, sizeof(info));
    info.size = sizeof(info);
    const char* thread = sceKernelReferThreadStatus(sceKernelGetThreadId(), &info) >= 0 ? info.name : "unknown";
    char line[256];
    int n = std::snprintf(line, sizeof(line), "fatal: %s in thread %s at frame %u\n", what, thread, (unsigned)g_frame);
    if (n > 0) append_log(line, std::min((size_t)n, sizeof(line) - 1));
    sceKernelExitGame();
    for (;;) sceKernelSleepThread();
}

static void on_terminate() {
    const char* what = "uncaught exception";
    std::exception_ptr e = std::current_exception();
    if (e) {
        try {
            std::rethrow_exception(e);
        } catch (const std::bad_alloc&) {
            what = "out of memory";
        } catch (const std::exception& x) {
            what = x.what();
        } catch (...) {
        }
    }
    fatal_exit(what);
}

static void on_abort(int) { fatal_exit("abort"); }

static int exit_callback(int, int, void*) {
    g_running = false;
    return 0;
}

static int callback_thread(SceSize, void*) {
    pspSdkDisableFPUExceptions();
    int cbid = sceKernelCreateCallback("exit", exit_callback, nullptr);
    sceKernelRegisterExitCallback(cbid);
    sceKernelSleepThreadCB();
    return 0;
}

static void measure_heap() {
    std::vector<void*> blocks;
    blocks.reserve(1024 + 64);
    for (size_t size : {(size_t)64 * 1024, (size_t)4 * 1024, (size_t)256}) {
        while (blocks.size() < blocks.capacity()) {
            void* b = std::malloc(size);
            if (!b) break;
            blocks.push_back(b);
        }
    }
    struct mallinfo mi = mallinfo();
    g_heap_limit = (size_t)mi.arena;
    for (void* b : blocks) std::free(b);
}

static std::string dir_of(const std::string& path) {
    size_t slash = path.find_last_of('/');
    if (slash != std::string::npos) return path.substr(0, slash);
    size_t colon = path.find(':');
    return colon == std::string::npos ? std::string() : path.substr(0, colon + 1);
}

static std::string join(const std::string& dir, const std::string& name) {
    if (dir.empty() || dir.back() == '/') return dir + name;
    return dir + "/" + name;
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

static void anchor(std::string& path, const std::string& base) {
    if (!path.empty() && path.find(':') == std::string::npos) path = join(base, path);
}

bool init(int argc, char** argv) {
    pspSdkDisableFPUExceptions();
    measure_heap();
    int th = sceKernelCreateThread("callbacks", callback_thread, 0x11, 0xFA0, 0, nullptr);
    if (th >= 0) sceKernelStartThread(th, 0, nullptr);
    scePowerSetClockFrequency(333, 333, 166);
    std::string base = "ms0:/PSP/GAME/UNDERTALE";
    if (argc > 0 && argv[0] && !dir_of(argv[0]).empty()) base = dir_of(argv[0]);
    g_opt.data_root = join(base, "undertale.pak");
    g_opt.save_root = join(base, "saves");
    g_opt.shot_prefix = join(base, "shot");
    std::snprintf(g_log_path, sizeof(g_log_path), "%s", join(base, "log.txt").c_str());
    sceIoRemove(g_log_path);
    std::set_terminate(on_terminate);
    std::signal(SIGABRT, on_abort);
    testing::parse_args(g_opt, read_args(join(base, "args.txt")));
    anchor(g_opt.data_root, base);
    anchor(g_opt.save_root, base);
    anchor(g_opt.input_script, base);
    anchor(g_opt.shot_prefix, base);
    testing::setup(g_opt);
    make_dir(g_opt.save_root);
    g_swap_confirm = circle_confirms();
    sceCtrlSetSamplingCycle(0);
    sceCtrlSetSamplingMode(PSP_CTRL_MODE_ANALOG);
    gfx::init();
    log("boot %s, data %s, saves %s, heap %u KB", argc > 0 && argv[0] ? argv[0] : "", g_opt.data_root.c_str(), g_opt.save_root.c_str(),
        (unsigned)(g_heap_limit / 1024));
    return true;
}

void shutdown() {
    audio_out::stop();
    gfx::shutdown();
    sceKernelExitGame();
}

bool running() { return g_running; }
void request_exit() { g_running = false; }

static uint32_t stick(int x, int y) {
    int dx = x - 128, dy = y - 128;
    if (dx * dx + dy * dy < 64 * 64) return 0;
    uint32_t b = 0;
    if (std::abs(dx) * 5 > std::abs(dy) * 2) b |= dx < 0 ? BTN_LEFT : BTN_RIGHT;
    if (std::abs(dy) * 5 > std::abs(dx) * 2) b |= dy < 0 ? BTN_UP : BTN_DOWN;
    return b;
}

void poll() {
    SceCtrlData pad;
    sceCtrlPeekBufferPositive(&pad, 1);
    uint32_t b = 0;
    unsigned confirm = g_swap_confirm ? PSP_CTRL_CIRCLE : PSP_CTRL_CROSS;
    unsigned cancel = g_swap_confirm ? PSP_CTRL_CROSS : PSP_CTRL_CIRCLE;
    if (pad.Buttons & PSP_CTRL_UP) b |= BTN_UP;
    if (pad.Buttons & PSP_CTRL_DOWN) b |= BTN_DOWN;
    if (pad.Buttons & PSP_CTRL_LEFT) b |= BTN_LEFT;
    if (pad.Buttons & PSP_CTRL_RIGHT) b |= BTN_RIGHT;
    if (!(b & (BTN_UP | BTN_DOWN | BTN_LEFT | BTN_RIGHT))) b |= stick(pad.Lx, pad.Ly);
    if (pad.Buttons & confirm) b |= BTN_OK;
    if (pad.Buttons & cancel) b |= BTN_CANCEL;
    if (pad.Buttons & (PSP_CTRL_TRIANGLE | PSP_CTRL_SQUARE)) b |= BTN_MENU;
    if (pad.Buttons & PSP_CTRL_LTRIGGER) b |= BTN_L;
    if (pad.Buttons & PSP_CTRL_RTRIGGER) b |= BTN_R;
    if (pad.Buttons & PSP_CTRL_START) b |= BTN_START;
    if (pad.Buttons & PSP_CTRL_SELECT) b |= BTN_SELECT;
    b |= testing::buttons(g_frame);
    g_buttons = b;
}

uint32_t buttons() { return g_buttons; }
uint64_t frame_count() { return g_frame; }

double time_seconds() { return (double)sceKernelGetSystemTimeWide() / 1000000.0; }

uint64_t time_us() { return (uint64_t)sceKernelGetSystemTimeWide(); }

size_t heap_used() {
    struct mallinfo mi = mallinfo();
    return (size_t)mi.uordblks;
}

size_t heap_limit() { return g_heap_limit; }

static bool write_bmp(const std::string& path, const uint32_t* px, int w, int h) {
    FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) return false;
    int row = (w * 3 + 3) & ~3;
    uint8_t hdr[54] = {'B', 'M'};
    auto put32 = [&](int off, uint32_t v) {
        for (int i = 0; i < 4; i++) hdr[off + i] = (uint8_t)(v >> (8 * i));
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
            uint32_t p = px[(size_t)y * w + x];
            line[(size_t)x * 3] = (uint8_t)(p >> 16);
            line[(size_t)x * 3 + 1] = (uint8_t)(p >> 8);
            line[(size_t)x * 3 + 2] = (uint8_t)p;
        }
        std::fwrite(line.data(), 1, line.size(), f);
    }
    std::fclose(f);
    return true;
}

static void write_shot() {
    const uint32_t* px = gfx::framebuffer();
    if (!px) return;
    std::string path = testing::shot_path(g_opt, g_frame, "bmp");
    if (write_bmp(path, px, gfx::SCREEN_W, gfx::SCREEN_H)) log("shot %s", path.c_str());
}

void frame_end() {
    gfx::end_frame();
    if (testing::shot_due(g_frame)) write_shot();
    g_frame++;
    if (g_opt.max_frames > 0 && g_frame >= (uint64_t)g_opt.max_frames) g_running = false;
    if (testing::exit_due(g_frame)) g_running = false;
}

const Options& options() { return g_opt; }
const std::string& data_root() { return g_opt.data_root; }
const std::string& save_root() { return g_opt.save_root; }

bool make_dir(const std::string& path) { return sceIoMkdir(path.c_str(), 0777) >= 0; }

void log(const char* fmt, ...) {
    if (!g_log_path[0]) return;
    char line[1024];
    va_list ap;
    va_start(ap, fmt);
    int n = std::vsnprintf(line, sizeof(line) - 1, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    size_t len = std::min((size_t)n, sizeof(line) - 2);
    line[len++] = '\n';
    append_log(line, len);
}

bool circle_confirms() {
    int v = 1;
    return sceUtilityGetSystemParamInt(PSP_SYSTEMPARAM_ID_INT_BUTTON_SWAP, &v) == PSP_SYSTEMPARAM_RETVAL_OK && v == 0;
}

struct Mutex {
    SceUID sema;
};

static int thread_entry(SceSize size, void* args) {
    pspSdkDisableFPUExceptions();
    ThreadFn fn = nullptr;
    if (size == sizeof(fn)) std::memcpy(&fn, args, sizeof(fn));
    if (fn) fn();
    return 0;
}

bool start_thread(ThreadFn fn) {
    SceUID th = sceKernelCreateThread("worker", thread_entry, 0x28, 0x10000, PSP_THREAD_ATTR_USER | PSP_THREAD_ATTR_VFPU, nullptr);
    if (th < 0) return false;
    return sceKernelStartThread(th, sizeof(fn), &fn) >= 0;
}

Mutex* mutex_create() {
    Mutex* m = new Mutex();
    m->sema = sceKernelCreateSema("mutex", 0, 1, 1, nullptr);
    return m;
}

void mutex_lock(Mutex* m) { sceKernelWaitSema(m->sema, 1, nullptr); }
void mutex_unlock(Mutex* m) { sceKernelSignalSema(m->sema, 1); }
void sleep_ms(int ms) { sceKernelDelayThread(ms * 1000); }

}

namespace audio_out {

static MixFn g_fn = nullptr;
static int g_channel = -1;
static SceUID g_thread = -1;
static SceUID g_sema = -1;
static volatile bool g_run = false;
static int16_t __attribute__((aligned(64))) g_buf[2][BLOCK * 2];

static int audio_thread(SceSize, void*) {
    pspSdkDisableFPUExceptions();
    int cur = 0;
    while (g_run) {
        lock();
        if (g_fn) g_fn(g_buf[cur], BLOCK);
        else std::memset(g_buf[cur], 0, sizeof(g_buf[cur]));
        unlock();
        sceAudioOutputPannedBlocking(g_channel, PSP_AUDIO_VOLUME_MAX, PSP_AUDIO_VOLUME_MAX, g_buf[cur]);
        cur ^= 1;
    }
    return 0;
}

bool start(MixFn fn) {
    g_fn = fn;
    g_sema = sceKernelCreateSema("audio", 0, 1, 1, nullptr);
    g_channel = sceAudioChReserve(PSP_AUDIO_NEXT_CHANNEL, BLOCK, PSP_AUDIO_FORMAT_STEREO);
    if (g_channel < 0) return false;
    g_run = true;
    g_thread = sceKernelCreateThread("audio", audio_thread, 0x12, 0x40000, PSP_THREAD_ATTR_USER | PSP_THREAD_ATTR_VFPU, nullptr);
    if (g_thread < 0) {
        g_run = false;
        sceAudioChRelease(g_channel);
        g_channel = -1;
        return false;
    }
    sceKernelStartThread(g_thread, 0, nullptr);
    return true;
}

void stop() {
    if (!g_run) return;
    g_run = false;
    sceKernelWaitThreadEnd(g_thread, nullptr);
    sceKernelDeleteThread(g_thread);
    sceAudioChRelease(g_channel);
    sceKernelDeleteSema(g_sema);
    g_sema = -1;
}

void lock() {
    if (g_sema >= 0) sceKernelWaitSema(g_sema, 1, nullptr);
}

void unlock() {
    if (g_sema >= 0) sceKernelSignalSema(g_sema, 1);
}

}
