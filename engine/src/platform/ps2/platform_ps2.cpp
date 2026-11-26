#include "../audio_out.h"
#include "../gfx.h"
#include "../platform.h"
#include "../common/testing.h"
#include "build_info.h"
#include "ps2.h"

#include <audsrv.h>
extern "C" {
#include <debug.h>
}
#include <delaythread.h>
#define NEWLIB_PORT_AWARE
#include <fileXio_rpc.h>
#include <iopcontrol.h>
#include <iopheap.h>
#include <kernel.h>
#include <libcdvd.h>
#include <libpad.h>
#include <loadfile.h>
#include <malloc.h>
#include <sbv_patches.h>
#include <sifrpc.h>
#include <timer.h>
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sstream>
#include <string>
#include <vector>

#define IRX(name)                         \
    extern "C" unsigned char name##_irx[]; \
    extern "C" unsigned int size_##name##_irx;

IRX(iomanX)
IRX(fileXio)
IRX(libsd)
IRX(audsrv)
IRX(usbd)
IRX(bdm)
IRX(bdmfs_fatfs)
IRX(usbmass_bd)
IRX(cdfs)

namespace plat {

static Options g_opt;
static volatile bool g_running = true;
static uint32_t g_buttons = 0;
static uint64_t g_frame = 0;
static FILE* g_log = nullptr;
static char g_padbuf[256] __attribute__((aligned(64)));
static bool g_pad_open = false;
static bool g_pad_analog = false;
static size_t g_heap_limit = 0;
static uint64_t g_start = 0;
static std::vector<std::string> g_notes;

static const char* const PAK_NAME = "undertale.pak";
static const char* const DISC_PAK = "cdrom0:\\UNDERTALE.PAK;1";
static const char* const CDFS_PAK = "cdfs:/UNDERTALE.PAK";

enum class Boot { Disc, Host, Usb, Other };

static void note(const char* fmt, ...) {
    char line[160];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    std::printf("undertale: %s\n", line);
    g_notes.push_back(line);
}

static bool load(const char* name, unsigned char* data, unsigned int size) {
    int res = 0;
    int id = SifExecModuleBuffer(data, size, 0, nullptr, &res);
    if (id >= 0 && res != 1) return true;
    note("module %s failed (%d, %d)", name, id, res);
    return false;
}

static void rom(const char* path) {
    int id = SifLoadModule(path, 0, nullptr);
    if (id < 0) note("module %s failed (%d)", path, id);
}

#define LOAD(name) load(#name, name##_irx, size_##name##_irx)

static void start_iop(bool usb) {
    SifInitRpc(0);
    while (!SifIopReset("", 0)) {
    }
    while (!SifIopSync()) {
    }
    SifInitRpc(0);
    SifInitIopHeap();
    SifLoadFileInit();
    sbv_patch_enable_lmb();
    sbv_patch_disable_prefix_check();
    LOAD(iomanX);
    LOAD(fileXio);
    rom("rom0:SIO2MAN");
    rom("rom0:MCMAN");
    rom("rom0:MCSERV");
    rom("rom0:PADMAN");
    LOAD(libsd);
    LOAD(audsrv);
    if (usb) {
        LOAD(usbd);
        LOAD(bdm);
        LOAD(bdmfs_fatfs);
        LOAD(usbmass_bd);
    }
    fileXioInit();
}

static Boot boot_kind(const std::string& path) {
    if (path.rfind("cdrom", 0) == 0) return Boot::Disc;
    if (path.rfind("host", 0) == 0) return Boot::Host;
    if (path.rfind("mass", 0) == 0) return Boot::Usb;
    return Boot::Other;
}

static std::string dir_of(const std::string& path) {
    size_t slash = path.find_last_of("/\\");
    if (slash != std::string::npos) return path.substr(0, slash);
    size_t colon = path.find(':');
    return colon == std::string::npos ? std::string() : path.substr(0, colon + 1);
}

static std::string join(const std::string& dir, const std::string& name) {
    if (dir.empty() || dir.back() == ':' || dir.back() == '/') return dir + name;
    return dir + "/" + name;
}

static bool usb_mounted() {
    DIR* d = opendir("mass:/");
    if (!d) return false;
    closedir(d);
    return true;
}

static void wait_usb(const std::string& probe) {
    for (int i = 0; i < 100; i++) {
        struct stat st;
        if (probe.empty() ? usb_mounted() : stat(probe.c_str(), &st) == 0) return;
        DelayThread(50 * 1000);
    }
}

static bool try_pack(const std::string& path) {
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) {
        int err = errno;
        note("%s: %s (%d)", path.c_str(), std::strerror(err), err);
        return false;
    }
    char magic[4] = {};
    bool ok = std::fread(magic, 1, 4, f) == 4 && std::memcmp(magic, "UPAK", 4) == 0;
    std::fclose(f);
    if (!ok) {
        note("%s: not an Undertale data pack", path.c_str());
        return false;
    }
    g_opt.data_root = path;
    return true;
}

static bool retry_pack(const std::string& path, int tries) {
    for (int i = 0; i < tries; i++) {
        size_t mark = g_notes.size();
        if (try_pack(path)) return true;
        if (i + 1 == tries) break;
        g_notes.resize(mark);
        DelayThread(250 * 1000);
    }
    return false;
}

static void prepare_disc() {
    if (!sceCdInit(SCECdINoD)) {
        note("cdvd: init failed");
        return;
    }
    int type = sceCdGetDiskType();
    for (int i = 0; i < 100 && type >= SCECdDETCT && type <= SCECdDETCTDVDD; i++) {
        DelayThread(100 * 1000);
        type = sceCdGetDiskType();
    }
    sceCdMmode(type == SCECdPS2DVD ? SCECdMmodeDvd : SCECdMmodeCd);
    for (int i = 0; i < 100 && sceCdDiskReady(1) != SCECdComplete; i++) DelayThread(100 * 1000);
    sceCdlFILE file{};
    bool listed = sceCdSearchFile(&file, "\\UNDERTALE.PAK;1") != 0;
    note("disc type 0x%02x, pack %s", type, listed ? "listed on the disc" : "not listed on the disc");
}

static bool scan_usb(const std::string& tried) {
    std::vector<std::string> dirs = {"mass:/"};
    DIR* d = opendir("mass:/");
    if (!d) {
        note("mass:/: no USB drive found");
        return false;
    }
    while (dirent* e = readdir(d)) {
        if (e->d_name[0] != '.') dirs.push_back(std::string("mass:/") + e->d_name);
    }
    closedir(d);
    bool seen = false;
    for (auto& dir : dirs) {
        std::string path = join(dir, PAK_NAME);
        struct stat st;
        if (path == tried || stat(path.c_str(), &st) != 0 || S_ISDIR(st.st_mode)) continue;
        seen = true;
        if (try_pack(path)) return true;
    }
    if (!seen) note("mass:/: no %s in the top folder or one level down", PAK_NAME);
    return false;
}

static bool find_data(Boot kind, const std::string& base) {
    if (!g_opt.data_root.empty()) return try_pack(g_opt.data_root);
    if (kind == Boot::Disc) {
        prepare_disc();
        if (retry_pack(DISC_PAK, 20)) return true;
        return LOAD(cdfs) && retry_pack(CDFS_PAK, 4);
    }
    std::string near = base.empty() ? std::string() : join(base, PAK_NAME);
    if (!near.empty() && try_pack(near)) return true;
    if (kind == Boot::Host) return false;
    if (scan_usb(near)) return true;
    if (kind == Boot::Usb) return false;
    prepare_disc();
    return retry_pack(DISC_PAK, 4);
}

static std::string pick_card() {
    for (const char* card : {"mc0:", "mc1:"}) {
        std::string dir = std::string(card) + "/UNDERTALE";
        struct stat st;
        if (stat(dir.c_str(), &st) == 0) return dir;
    }
    for (const char* card : {"mc0:", "mc1:"}) {
        std::string dir = std::string(card) + "/UNDERTALE";
        if (mkdir(dir.c_str(), 0777) == 0) return dir;
    }
    return "mc0:/UNDERTALE";
}

[[noreturn]] static void fatal(Boot kind, const std::string& self) {
    init_scr();
    scr_setbgcolor(0x000000);
    scr_setfontcolor(0xFFFFFF);
    scr_clear();
    scr_printf("\n\n  Undertale (%s)\n\n", PORT_VERSION);
    scr_printf("  The game data could not be read.\n");
    scr_printf("  Started from: %s\n\n", self.empty() ? "(no path given)" : self.c_str());
    size_t first = g_notes.size() > 14 ? g_notes.size() - 14 : 0;
    for (size_t i = first; i < g_notes.size(); i++) scr_printf("  %s\n", g_notes[i].c_str());
    scr_printf("\n");
    if (kind == Boot::Disc) scr_printf("  Put UNDERTALE.PAK from the builder on the disc next to the ELF.\n");
    else scr_printf("  Put undertale.pak from the builder next to UNDERTALE.ELF.\n");
    scr_printf("  A photo of this screen helps with a bug report.\n");
    for (;;) SleepThread();
}

static void measure_heap() {
    std::vector<void*> blocks;
    blocks.reserve(256);
    while (blocks.size() < 256) {
        void* b = std::malloc(256u << 10);
        if (!b) break;
        blocks.push_back(b);
    }
    g_heap_limit = blocks.size() * (256u << 10);
    for (void* b : blocks) std::free(b);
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

size_t heap_limit() { return g_heap_limit; }

size_t heap_used() {
    struct mallinfo mi = mallinfo();
    return (size_t)mi.uordblks;
}

bool init(int argc, char** argv) {
    ChangeThreadPriority(GetThreadId(), 64);
    g_start = GetTimerSystemTime();
    std::string self = argc > 0 && argv[0] ? argv[0] : "";
    Boot kind = boot_kind(self);
    start_iop(kind == Boot::Usb || kind == Boot::Other);
    std::string base = kind == Boot::Disc ? std::string() : dir_of(self);
    if (kind == Boot::Usb) wait_usb(join(base, PAK_NAME));
    if (kind == Boot::Other) wait_usb("");
    g_opt.save_root = pick_card();
    if ((kind == Boot::Host || kind == Boot::Usb) && !base.empty()) {
        g_log = std::fopen(join(base, "log.txt").c_str(), "w");
        g_opt.shot_prefix = join(base, "shot");
        testing::parse_args(g_opt, read_args(join(base, "args.txt")));
        anchor(g_opt.data_root, base);
        anchor(g_opt.input_script, base);
        anchor(g_opt.shot_prefix, base);
    }
    testing::setup(g_opt);
    bool found = find_data(kind, base);
    log("boot %s, data %s, saves %s", self.c_str(), g_opt.data_root.c_str(), g_opt.save_root.c_str());
    if (!found) fatal(kind, self);
    make_dir(g_opt.save_root);
    padInit(0);
    g_pad_open = padPortOpen(0, 0, g_padbuf) != 0;
    gfx::init();
    measure_heap();
    log("heap %u KB", (unsigned)(g_heap_limit / 1024));
    return true;
}

void shutdown() {
    audio_out::stop();
    gfx::shutdown();
    if (g_log) std::fclose(g_log);
    g_log = nullptr;
    if (g_pad_open) padPortClose(0, 0);
    padEnd();
    Exit(0);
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
    uint32_t b = 0;
    if (g_pad_open) {
        int state = padGetState(0, 0);
        if (state == PAD_STATE_DISCONN) g_pad_analog = false;
        if (state == PAD_STATE_STABLE && !g_pad_analog) g_pad_analog = padSetMainMode(0, 0, PAD_MMODE_DUALSHOCK, PAD_MMODE_UNLOCK) != 0;
        if (state != PAD_STATE_DISCONN && state != PAD_STATE_ERROR) {
            padButtonStatus st;
            if (padRead(0, 0, &st) != 0) {
                uint32_t p = 0xFFFFu ^ st.btns;
                if (p & PAD_UP) b |= BTN_UP;
                if (p & PAD_DOWN) b |= BTN_DOWN;
                if (p & PAD_LEFT) b |= BTN_LEFT;
                if (p & PAD_RIGHT) b |= BTN_RIGHT;
                if (!(b & (BTN_UP | BTN_DOWN | BTN_LEFT | BTN_RIGHT)) && st.mode >> 4 == 0x7) b |= stick(st.ljoy_h, st.ljoy_v);
                if (p & PAD_CROSS) b |= BTN_OK;
                if (p & PAD_CIRCLE) b |= BTN_CANCEL;
                if (p & (PAD_TRIANGLE | PAD_SQUARE)) b |= BTN_MENU;
                if (p & (PAD_L1 | PAD_L2)) b |= BTN_L;
                if (p & (PAD_R1 | PAD_R2)) b |= BTN_R;
                if (p & PAD_START) b |= BTN_START;
                if (p & PAD_SELECT) b |= BTN_SELECT;
            }
        }
    }
    b |= testing::buttons(g_frame);
    g_buttons = b;
}

uint32_t buttons() { return g_buttons; }
uint64_t frame_count() { return g_frame; }

uint64_t time_us() { return (GetTimerSystemTime() - g_start) * 1000000ull / kBUSCLK; }

double time_seconds() { return (double)(GetTimerSystemTime() - g_start) / (double)kBUSCLK; }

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
    if (g_opt.shot_prefix.empty()) return;
    std::string path = testing::shot_path(g_opt, g_frame, "bmp");
    if (write_bmp(path, gfx::framebuffer(), gfx::SCREEN_W, gfx::SCREEN_H)) log("shot %s", path.c_str());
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

bool make_dir(const std::string& path) {
    struct stat st;
    if (stat(path.c_str(), &st) == 0) return true;
    return mkdir(path.c_str(), 0777) == 0;
}

void log(const char* fmt, ...) {
    va_list ap;
    if (g_log) {
        va_start(ap, fmt);
        std::vfprintf(g_log, fmt, ap);
        va_end(ap);
        std::fputc('\n', g_log);
        std::fflush(g_log);
    }
    va_start(ap, fmt);
    std::vprintf(fmt, ap);
    va_end(ap);
    std::putchar('\n');
}

bool circle_confirms() { return false; }

struct Mutex {
    int sema;
};

struct ThreadStart {
    ThreadFn fn;
};

static void thread_entry(void* arg) {
    ThreadFn fn = ((ThreadStart*)arg)->fn;
    delete (ThreadStart*)arg;
    if (fn) fn();
    ExitDeleteThread();
}

}

int ps2::spawn(void (*entry)(void*), void* arg, int stack_size, int priority) {
    ee_thread_t t{};
    t.func = (void*)entry;
    t.stack = memalign(64, (size_t)stack_size);
    t.stack_size = stack_size;
    t.gp_reg = &_gp;
    t.initial_priority = priority;
    int id = CreateThread(&t);
    if (id < 0) {
        std::free(t.stack);
        return -1;
    }
    if (StartThread(id, arg) < 0) return -1;
    return id;
}

namespace plat {

bool start_thread(ThreadFn fn) {
    ThreadStart* s = new ThreadStart{fn};
    if (ps2::spawn(thread_entry, s, 0x10000, 80) >= 0) return true;
    delete s;
    return false;
}

Mutex* mutex_create() {
    ee_sema_t s{};
    s.init_count = 1;
    s.max_count = 1;
    Mutex* m = new Mutex();
    m->sema = CreateSema(&s);
    return m;
}

void mutex_lock(Mutex* m) { WaitSema(m->sema); }
void mutex_unlock(Mutex* m) { SignalSema(m->sema); }
void sleep_ms(int ms) { DelayThread(std::max(ms, 1) * 1000); }

}

namespace audio_out {

static MixFn g_fn = nullptr;
static int g_lock = -1;
static volatile bool g_run = false;
static volatile bool g_done = false;
static int16_t __attribute__((aligned(64))) g_buf[BLOCK * 2];

static void audio_thread(void*) {
    while (g_run) {
        audsrv_wait_audio(sizeof(g_buf));
        if (!g_run) break;
        lock();
        if (g_fn) g_fn(g_buf, BLOCK);
        else std::memset(g_buf, 0, sizeof(g_buf));
        unlock();
        audsrv_play_audio((const char*)g_buf, sizeof(g_buf));
    }
    g_done = true;
    ExitDeleteThread();
}

bool start(MixFn fn) {
    g_fn = fn;
    ee_sema_t s{};
    s.init_count = 1;
    s.max_count = 1;
    g_lock = CreateSema(&s);
    if (audsrv_init() != 0) {
        plat::log("audsrv: %s", audsrv_get_error_string());
        return false;
    }
    audsrv_fmt_t fmt{};
    fmt.bits = 16;
    fmt.freq = RATE;
    fmt.channels = 2;
    if (audsrv_set_format(&fmt) != 0) return false;
    audsrv_set_volume(MAX_VOLUME);
    g_run = true;
    g_done = false;
    if (ps2::spawn(audio_thread, nullptr, 0x10000, 32) < 0) {
        g_run = false;
        return false;
    }
    return true;
}

void stop() {
    if (!g_run) return;
    g_run = false;
    for (int i = 0; i < 200 && !g_done; i++) DelayThread(1000);
    audsrv_stop_audio();
    audsrv_quit();
}

void lock() {
    if (g_lock >= 0) WaitSema(g_lock);
}

void unlock() {
    if (g_lock >= 0) SignalSema(g_lock);
}

}
