#include "../audio_out.h"
#include "../gfx.h"
#include "../platform.h"
#include "../common/testing.h"

#include <malloc.h>
#include <psp2/apputil.h>
#include <psp2/audioout.h>
#include <psp2/ctrl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/power.h>
#include <psp2/system_param.h>

#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sstream>
#include <string>
#include <vector>

extern "C" {
unsigned int _newlib_heap_size_user = 224u << 20;
unsigned int sceUserMainThreadStackSize = 1u << 20;
}

namespace plat {

static const char* BASE = "ux0:data/undertale";

static Options g_opt;
static volatile bool g_running = true;
static uint32_t g_buttons = 0;
static uint64_t g_frame = 0;
static FILE* g_log = nullptr;
static bool g_swap_confirm = false;

size_t heap_limit() { return _newlib_heap_size_user; }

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
    SceAppUtilInitParam init_param{};
    SceAppUtilBootParam boot_param{};
    sceAppUtilInit(&init_param, &boot_param);
    scePowerSetArmClockFrequency(444);
    scePowerSetBusClockFrequency(222);
    scePowerSetGpuClockFrequency(222);
    scePowerSetGpuXbarClockFrequency(166);
    std::string base = BASE;
    make_dir(base);
    g_opt.data_root = base + "/undertale.pak";
    g_opt.save_root = base + "/saves";
    make_dir(g_opt.save_root);
    g_log = std::fopen((base + "/log.txt").c_str(), "w");
    g_opt.shot_prefix = base + "/shot";
    std::vector<std::string> args = read_args(base + "/args.txt");
    for (auto& a : args) {
        if (!a.empty() && a[0] != '-' && a.find(':') == std::string::npos && a.find('/') == std::string::npos && a.find('.') != std::string::npos) a = base + "/" + a;
    }
    (void)argc;
    (void)argv;
    testing::parse_args(g_opt, args);
    testing::setup(g_opt);
    g_swap_confirm = circle_confirms();
    sceCtrlSetSamplingMode(SCE_CTRL_MODE_ANALOG);
    sceCtrlSetSamplingModeExt(SCE_CTRL_MODE_ANALOG);
    gfx::init();
    return true;
}

void shutdown() {
    audio_out::stop();
    gfx::shutdown();
    if (g_log) std::fclose(g_log);
    sceKernelExitProcess(0);
}

bool running() { return g_running; }
void request_exit() { g_running = false; }

static uint32_t stick(uint8_t x, uint8_t y) {
    int dx = (int)x - 128, dy = (int)y - 128;
    if (dx * dx + dy * dy < 64 * 64) return 0;
    uint32_t b = 0;
    if (std::abs(dx) * 5 > std::abs(dy) * 2) b |= dx < 0 ? BTN_LEFT : BTN_RIGHT;
    if (std::abs(dy) * 5 > std::abs(dx) * 2) b |= dy < 0 ? BTN_UP : BTN_DOWN;
    return b;
}

void poll() {
    SceCtrlData pad{};
    sceCtrlPeekBufferPositiveExt2(0, &pad, 1);
    uint32_t b = 0;
    unsigned confirm = g_swap_confirm ? SCE_CTRL_CIRCLE : SCE_CTRL_CROSS;
    unsigned cancel = g_swap_confirm ? SCE_CTRL_CROSS : SCE_CTRL_CIRCLE;
    if (pad.buttons & SCE_CTRL_UP) b |= BTN_UP;
    if (pad.buttons & SCE_CTRL_DOWN) b |= BTN_DOWN;
    if (pad.buttons & SCE_CTRL_LEFT) b |= BTN_LEFT;
    if (pad.buttons & SCE_CTRL_RIGHT) b |= BTN_RIGHT;
    if (!(b & (BTN_UP | BTN_DOWN | BTN_LEFT | BTN_RIGHT))) b |= stick(pad.lx, pad.ly);
    if (pad.buttons & confirm) b |= BTN_OK;
    if (pad.buttons & cancel) b |= BTN_CANCEL;
    if (pad.buttons & (SCE_CTRL_TRIANGLE | SCE_CTRL_SQUARE)) b |= BTN_MENU;
    if (pad.buttons & (SCE_CTRL_L1 | SCE_CTRL_L2)) b |= BTN_L;
    if (pad.buttons & (SCE_CTRL_R1 | SCE_CTRL_R2)) b |= BTN_R;
    if (pad.buttons & SCE_CTRL_START) b |= BTN_START;
    if (pad.buttons & SCE_CTRL_SELECT) b |= BTN_SELECT;
    b |= testing::buttons(g_frame);
    g_buttons = b;
}

uint32_t buttons() { return g_buttons; }
uint64_t frame_count() { return g_frame; }

double time_seconds() { return (double)sceKernelGetProcessTimeWide() / 1000000.0; }

uint64_t time_us() { return (uint64_t)sceKernelGetProcessTimeWide(); }

size_t heap_used() {
    struct mallinfo mi = mallinfo();
    return (size_t)mi.uordblks;
}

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
    std::vector<uint32_t> px((size_t)gfx::SCREEN_W * gfx::SCREEN_H);
    if (!gfx::read_pixels(nullptr, 0, 0, gfx::SCREEN_W, gfx::SCREEN_H, px.data())) return;
    std::string path = testing::shot_path(g_opt, g_frame, "bmp");
    if (write_bmp(path, px.data(), gfx::SCREEN_W, gfx::SCREEN_H)) log("shot %s", path.c_str());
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
    if (!g_log) return;
    va_list ap;
    va_start(ap, fmt);
    std::vfprintf(g_log, fmt, ap);
    va_end(ap);
    std::fputc('\n', g_log);
    std::fflush(g_log);
}

bool circle_confirms() {
    int v = SCE_SYSTEM_PARAM_ENTER_BUTTON_CROSS;
    return sceAppUtilSystemParamGetInt(SCE_SYSTEM_PARAM_ID_ENTER_BUTTON, &v) == 0 && v == SCE_SYSTEM_PARAM_ENTER_BUTTON_CIRCLE;
}

struct Mutex {
    SceUID sema;
};

static int thread_entry(SceSize size, void* args) {
    ThreadFn fn = nullptr;
    if (size == sizeof(fn)) std::memcpy(&fn, args, sizeof(fn));
    if (fn) fn();
    return 0;
}

bool start_thread(ThreadFn fn) {
    SceUID th = sceKernelCreateThread("worker", thread_entry, 0x10000100 + 8, 0x40000, 0, SCE_KERNEL_CPU_MASK_USER_1 | SCE_KERNEL_CPU_MASK_USER_2, nullptr);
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
void sleep_ms(int ms) { sceKernelDelayThread((SceUInt)ms * 1000); }

}

namespace audio_out {

static MixFn g_fn = nullptr;
static int g_port = -1;
static SceUID g_thread = -1;
static SceUID g_sema = -1;
static volatile bool g_run = false;
static int16_t __attribute__((aligned(64))) g_buf[2][BLOCK * 2];

static int audio_thread(SceSize, void*) {
    int cur = 0;
    while (g_run) {
        lock();
        if (g_fn) g_fn(g_buf[cur], BLOCK);
        else std::memset(g_buf[cur], 0, sizeof(g_buf[cur]));
        unlock();
        sceAudioOutOutput(g_port, g_buf[cur]);
        cur ^= 1;
    }
    return 0;
}

bool start(MixFn fn) {
    g_fn = fn;
    g_sema = sceKernelCreateSema("audio", 0, 1, 1, nullptr);
    g_port = sceAudioOutOpenPort(SCE_AUDIO_OUT_PORT_TYPE_BGM, BLOCK, RATE, SCE_AUDIO_OUT_MODE_STEREO);
    if (g_port < 0) return false;
    int vol[2] = {SCE_AUDIO_VOLUME_0DB, SCE_AUDIO_VOLUME_0DB};
    sceAudioOutSetVolume(g_port, (SceAudioOutChannelFlag)(SCE_AUDIO_VOLUME_FLAG_L_CH | SCE_AUDIO_VOLUME_FLAG_R_CH), vol);
    g_run = true;
    g_thread = sceKernelCreateThread("audio", audio_thread, 0x10000100 - 16, 0x40000, 0, SCE_KERNEL_CPU_MASK_USER_2, nullptr);
    if (g_thread < 0) {
        g_run = false;
        return false;
    }
    sceKernelStartThread(g_thread, 0, nullptr);
    return true;
}

void stop() {
    if (!g_run) return;
    g_run = false;
    sceKernelWaitThreadEnd(g_thread, nullptr, nullptr);
    sceKernelDeleteThread(g_thread);
    sceAudioOutReleasePort(g_port);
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
