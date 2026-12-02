#include "../audio_out.h"
#include "../gfx.h"
#include "../platform.h"
#include "../common/testing.h"
#include "../crumb.h"
#include "loading_nds.h"
#include "diag_nds.h"
#include "../../gm/runtime.h"

#include <nds.h>
#include <fat.h>
#include <calico.h>

#include <malloc.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <new>
#include <string>
#include <vector>

namespace audio_out {
void pump();
}

#if defined(PORT_DEV)
static size_t g_failed_new = 0;

void* operator new(size_t n) {
    for (;;) {
        if (void* p = std::malloc(n ? n : 1)) return p;
        g_failed_new = n;
        std::new_handler h = std::get_new_handler();
        if (!h) throw std::bad_alloc();
        h();
    }
}

void* operator new[](size_t n) { return operator new(n); }
#endif

namespace plat {

static Options g_opt;
static volatile bool g_running = true;
static uint32_t g_buttons = 0;
static volatile uint64_t g_frame = 0;
static size_t g_heap_limit = 0;
static TickTask g_clock_task;

static void clock_keepalive(TickTask*) {}

static std::string dir_of(const std::string& path) {
    size_t slash = path.find_last_of('/');
    return slash == std::string::npos ? std::string() : path.substr(0, slash);
}

static std::string join(const std::string& dir, const std::string& name) { return dir.empty() ? name : dir + "/" + name; }

static std::vector<std::string> read_args(const std::string& path) {
    std::vector<std::string> out;
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return out;
    char word[256];
    while (std::fscanf(f, "%255s", word) == 1) out.push_back(word);
    std::fclose(f);
    return out;
}

static void anchor(std::string& path, const std::string& base) {
    if (!path.empty() && path.find(':') == std::string::npos && path[0] != '/') path = join(base, path);
}

static std::string drive_of(int argc, char** argv) {
    if (argc > 0 && argv && argv[0]) {
        std::string a = argv[0];
        size_t colon = a.find(":/");
        if (colon != std::string::npos) return a.substr(0, colon + 1);
    }
    struct stat st;
    if (stat("sd:/undertale/undertale.pak", &st) == 0) return "sd:";
    return "fat:";
}

#if defined(PORT_CONSOLE)
static PrintConsole g_console;
#endif

static void on_out_of_memory() {
    struct mallinfo mi = mallinfo();
#if defined(PORT_DEV)
    log("out of memory in %s (%s), heap used %u KB, free %u KB", crumb::g_phase ? crumb::g_phase : "", crumb::g_code ? crumb::g_code : "", (unsigned)(mi.uordblks >> 10),
        (unsigned)(mi.fordblks >> 10));
#else
    log("out of memory, heap used %u KB, free %u KB", (unsigned)(mi.uordblks >> 10), (unsigned)(mi.fordblks >> 10));
#endif
    diag::sync();
    std::set_new_handler(nullptr);
    throw std::bad_alloc();
}

static size_t largest_free_block() {
    size_t lo = 0, hi = g_heap_limit;
    while (hi - lo > 1024) {
        size_t mid = lo + (hi - lo) / 2;
        void* volatile p = std::malloc(mid);
        if (p) {
            std::free(p);
            lo = mid;
        } else {
            hi = mid;
        }
    }
    return lo;
}

static void on_terminate() {
    const char* what = "unknown";
    std::string text;
    if (std::exception_ptr e = std::current_exception()) {
        try {
            std::rethrow_exception(e);
        } catch (const std::exception& ex) {
            text = ex.what();
            what = text.c_str();
        } catch (...) {
        }
    }
    struct mallinfo mi = mallinfo();
#if defined(PORT_DEV)
    log("fatal: uncaught exception (%s), heap used %u KB of %u KB, largest free block %u KB, last failed request %u bytes", what, (unsigned)(mi.uordblks >> 10),
        (unsigned)(g_heap_limit >> 10), (unsigned)(largest_free_block() >> 10), (unsigned)g_failed_new);
#else
    log("fatal: uncaught exception (%s), heap used %u KB of %u KB, largest free block %u KB", what, (unsigned)(mi.uordblks >> 10), (unsigned)(g_heap_limit >> 10),
        (unsigned)(largest_free_block() >> 10));
#endif
    diag::sync();
    loading::fatal(what);
    for (;;) swiWaitForVBlank();
}

bool init(int argc, char** argv) {
    videoSetModeSub(MODE_0_2D);
#if defined(PORT_CONSOLE)
    vramSetBankH(VRAM_H_SUB_BG);
    consoleInit(&g_console, 0, BgType_Text4bpp, BgSize_T_256x256, 15, 0, false, true);
#else
    BG_PALETTE_SUB[0] = 0;
#endif
    diag::catch_crashes();
    std::set_terminate(on_terminate);
    std::set_new_handler(on_out_of_memory);
    tickTaskStart(&g_clock_task, clock_keepalive, ticksFromHz(1), ticksFromHz(1));
    if (!fatInitDefault()) return false;
    std::string base = drive_of(argc, argv) + "/undertale";
    g_opt.data_root = join(base, "undertale.pak");
    g_opt.save_root = join(base, "saves");
    g_opt.shot_prefix = join(base, "shot");
    diag::open(base);
    testing::parse_args(g_opt, read_args(join(base, "args.txt")));
    loading::start();
    anchor(g_opt.data_root, base);
    anchor(g_opt.save_root, base);
    anchor(g_opt.input_script, base);
    anchor(g_opt.shot_prefix, base);
    testing::setup(g_opt);
    make_dir(g_opt.save_root);
    struct mallinfo mi = mallinfo();
    g_heap_limit = (size_t)(getHeapLimit() - getHeapStart());
    gfx::init();
    log("boot %s, data %s, saves %s, heap %u KB, used %u KB", argc > 0 && argv && argv[0] ? argv[0] : "", g_opt.data_root.c_str(),
        g_opt.save_root.c_str(), (unsigned)(g_heap_limit >> 10), (unsigned)(mi.uordblks >> 10));
    diag::boot_report(g_opt.data_root);
    diag::watch(&g_frame);
    return true;
}

void shutdown() {
    audio_out::stop();
    gfx::shutdown();
    diag::sync();
}

bool running() { return g_running; }
void request_exit() { g_running = false; }

#if defined(PORT_DEV)
static void log_buttons(uint32_t b) {
    static const struct {
        uint32_t bit;
        const char* name;
    } names[] = {{BTN_UP, "up"}, {BTN_DOWN, "down"}, {BTN_LEFT, "left"}, {BTN_RIGHT, "right"}, {BTN_OK, "a"}, {BTN_CANCEL, "b"},
                 {BTN_MENU, "x/y"}, {BTN_START, "start"}, {BTN_SELECT, "select"}, {BTN_L, "l"}, {BTN_R, "r"}};
    std::string held;
    for (const auto& n : names) {
        if (b & n.bit) held += std::string(" ") + n.name;
    }
    log("input at frame %u:%s", (unsigned)g_frame, held.empty() ? " none" : held.c_str());
}

static void log_mark() {
    static unsigned marks = 0;
    struct mallinfo mi = mallinfo();
    log("mark %u: room %s, script %s, frame %u, heap used %u KB, free %u KB", ++marks, crumb::g_room[0] ? crumb::g_room : "menu", crumb::g_code ? crumb::g_code : "none", (unsigned)g_frame,
        (unsigned)(mi.uordblks >> 10), (unsigned)((g_heap_limit - (size_t)mi.uordblks) >> 10));
    diag::sync();
#if !defined(PORT_CONSOLE)
    char shown[16];
    std::snprintf(shown, sizeof(shown), "mark %u", marks);
    loading::note(shown);
#endif
}
#endif

void poll() {
    scanKeys();
    uint32_t k = keysHeld();
    uint32_t b = 0;
    if (k & KEY_UP) b |= BTN_UP;
    if (k & KEY_DOWN) b |= BTN_DOWN;
    if (k & KEY_LEFT) b |= BTN_LEFT;
    if (k & KEY_RIGHT) b |= BTN_RIGHT;
    if (k & KEY_A) b |= BTN_OK;
    if (k & KEY_B) b |= BTN_CANCEL;
    if (k & (KEY_X | KEY_Y)) b |= BTN_MENU;
    if (k & KEY_START) b |= BTN_START;
    if (k & KEY_SELECT) b |= BTN_SELECT;
    if (k & KEY_L) b |= BTN_L;
    if (k & KEY_R) b |= BTN_R;
    b |= testing::buttons(g_frame);
#if defined(PORT_DEV)
    if (b != g_buttons) log_buttons(b);
    if (keysDown() & KEY_TOUCH) log_mark();
#endif
    g_buttons = b;
}

uint32_t buttons() { return g_buttons; }
uint64_t frame_count() { return g_frame; }

uint64_t time_us() { return tickGetCount() * 1000000ull / TICK_FREQ; }
double time_seconds() { return (double)tickGetCount() / (double)TICK_FREQ; }
uint64_t ticks() { return tickGetCount(); }
double ticks_to_seconds(uint64_t t) { return (double)t / (double)TICK_FREQ; }

size_t heap_used() {
    struct mallinfo mi = mallinfo();
    return (size_t)mi.uordblks;
}

size_t heap_limit() { return g_heap_limit; }

void frame_end() {
    gfx::end_frame();
    loading::frame();
    audio_out::pump();
    g_frame = g_frame + 1;
    diag::tick();
#if defined(PORT_DEV)
    static uint64_t stat_at = 0, stat_frame = 0;
    uint64_t now = time_us();
    if (!stat_at) stat_at = now;
    if (now - stat_at >= 2000000) {
        extern uint32_t g_file_reads, g_file_seeks, g_file_bytes;
        extern uint64_t g_file_us;
        log("frames %u, %.1f fps, heap used %u KB, file %u reads %u seeks %u KB %u ms", (unsigned)g_frame, (double)(g_frame - stat_frame) * 1e6 / (double)(now - stat_at),
            (unsigned)(heap_used() >> 10), (unsigned)g_file_reads, (unsigned)g_file_seeks, (unsigned)(g_file_bytes >> 10), (unsigned)(g_file_us / 1000));
        g_file_reads = g_file_seeks = g_file_bytes = 0;
        g_file_us = 0;
        auto ms = [](uint32_t ticks) { return (unsigned)(ticks * 1000ull / TICK_FREQ); };
        log("time: sound %u ms, polygons %u ms, screen wait %u ms, %u polygons", ms(diag::mix_ticks), ms(diag::submit_ticks), ms(diag::wait_ticks), (unsigned)diag::polys);
        diag::mix_ticks = diag::submit_ticks = diag::wait_ticks = diag::polys = 0;
        gm::FrameProfile prof = gm::frame_profile_take();
        char phases[200];
        int n = std::snprintf(phases, sizeof(phases), "%d steps", prof.steps);
        for (int i = 0; i < gm::PROF_COUNT && n < (int)sizeof(phases); i++) {
            if (prof.phase[i] >= 0.001) n += std::snprintf(phases + n, sizeof(phases) - n, ", %s %d ms", gm::prof_phase_name(i), (int)(prof.phase[i] * 1000));
        }
        log("time: %s", phases);
        char tops[240];
        int tn = std::snprintf(tops, sizeof(tops), "time: busiest events");
        for (int i = 0; i < gm::FrameProfile::TOP && tn < (int)sizeof(tops); i++) {
            const gm::FrameProfile::Top& e = prof.top[i];
            if (e.object < 0 || e.time < 0.001) continue;
            tn += std::snprintf(tops + tn, sizeof(tops) - tn, ", %s %d/%d %d ms x%d", gm::prof_object_name(e.object).c_str(), e.type, e.sub, (int)(e.time * 1000), e.count);
        }
        log("%s", tops);
        if (prof.worst_object >= 0)
            log("time: slowest event %d ms in %s (type %d sub %d)", (int)(prof.worst_event * 1000), gm::prof_object_name(prof.worst_object).c_str(), prof.worst_type, prof.worst_sub);
        stat_at = now;
        stat_frame = g_frame;
    }
#endif
    if (g_opt.max_frames > 0 && g_frame >= (uint64_t)g_opt.max_frames) g_running = false;
    if (testing::exit_due(g_frame)) g_running = false;
}

const Options& options() { return g_opt; }
const std::string& data_root() { return g_opt.data_root; }
const std::string& save_root() { return g_opt.save_root; }

bool make_dir(const std::string& path) { return mkdir(path.c_str(), 0777) == 0; }

void log(const char* fmt, ...) {
    char line[512];
    va_list ap;
    va_start(ap, fmt);
    int n = std::vsnprintf(line, sizeof(line) - 1, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    size_t len = std::min((size_t)n, sizeof(line) - 2);
    line[len++] = '\n';
    line[len] = 0;
#if defined(PORT_CONSOLE)
    std::fputs(line, stdout);
#endif
    diag::write(line, len);
}

bool circle_confirms() { return false; }

struct Mutex {
    ::Mutex m;
};

struct Worker {
    Thread thread;
    ThreadFn fn;
    alignas(8) uint8_t stack[16384];
};

static int worker_entry(void* arg) {
    Worker* w = (Worker*)arg;
    w->fn();
    return 0;
}

bool start_thread(ThreadFn fn) {
    Worker* w = new (std::nothrow) Worker();
    if (!w) return false;
    w->fn = fn;
    threadPrepare(&w->thread, worker_entry, w, w->stack + sizeof(w->stack), MAIN_THREAD_PRIO + 1);
    threadStart(&w->thread);
    return true;
}

Mutex* mutex_create() { return new Mutex(); }
void mutex_lock(Mutex* m) { mutexLock(&m->m); }
void mutex_unlock(Mutex* m) { mutexUnlock(&m->m); }
void sleep_ms(int ms) { threadSleep((u32)ms * 1000); }

}

namespace audio_out {

constexpr uint64_t STALL_TICKS = (uint64_t)TICK_FREQ / 5;

struct Watch {
    void* data;
    unsigned bytes;
};

static ServiceFn g_service = nullptr;
static int g_depth = 0;
static volatile bool g_run = false;
static uint32_t g_busy = 0;
static Watch g_watch[CHANNELS];
static volatile uint64_t g_last = 0;
static volatile bool g_muted = false;
static TickTask g_guard;

static unsigned period(double hz) {
    double p = (double)SOUND_CLOCK / hz + 0.5;
    return p < 1 ? 1 : p > 65535 ? 65535 : (unsigned)p;
}

double tick_hz() { return (double)TICK_FREQ; }

uint64_t now() { return tickGetCount(); }

double quantize(double hz) { return (double)SOUND_CLOCK / (double)period(hz); }

void prepare(int ch, const int16_t* data, unsigned words, bool repeat, double hz, int vol, int pan) {
    soundPreparePcm((unsigned)ch, (unsigned)vol, (unsigned)pan, period(hz), repeat ? SoundMode_Repeat : SoundMode_OneShot, SoundFmt_Pcm16, data, 0, words);
}

void go(unsigned mask) {
    soundStart(mask);
    g_busy |= mask;
}

void halt(unsigned mask) {
    soundStop(mask);
    g_busy &= ~mask;
}

void tune(int ch, double hz) { soundChSetTimer((unsigned)ch, period(hz)); }

void level(int ch, int vol) { soundChSetVolume((unsigned)ch, (unsigned)vol); }

void flush(const void* data, unsigned bytes) { DC_FlushRange(data, bytes); }

void watch(int ch, void* data, unsigned bytes) {
    ArmIrqState st = armIrqLockByPsr();
    g_watch[ch].data = data;
    g_watch[ch].bytes = bytes;
    armIrqUnlockByPsr(st);
}

static void guard(TickTask*) {
    if (!g_run || g_muted || tickGetCount() - g_last < STALL_TICKS) return;
    for (int i = 0; i < CHANNELS; i++) {
        if (!g_watch[i].data) continue;
        std::memset(g_watch[i].data, 0, g_watch[i].bytes);
        DC_FlushRange(g_watch[i].data, g_watch[i].bytes);
    }
    g_muted = true;
}

PORT_HOT void pump() {
    if (!g_run || g_depth > 0 || !g_service) return;
    g_depth++;
    uint64_t began = tickGetCount();
    g_last = began;
    g_muted = false;
    g_service();
    g_last = tickGetCount();
#if defined(PORT_DEV)
    diag::mix_ticks += (uint32_t)(g_last - began);
#endif
    g_depth--;
}

bool start(ServiceFn fn) {
    g_service = fn;
    soundInit();
    soundEnable();
    g_last = tickGetCount();
    g_run = true;
    tickTaskStart(&g_guard, guard, ticksFromHz(30), ticksFromHz(30));
    return true;
}

void stop() {
    if (!g_run) return;
    g_run = false;
    tickTaskStop(&g_guard);
    soundStop(g_busy ? g_busy : 0xFFFFu);
    g_busy = 0;
}

void lock() { g_depth++; }
void unlock() { g_depth--; }

}

int engine_main(int argc, char** argv);

namespace {

constexpr size_t ENGINE_STACK = 96u << 10;

struct EngineArgs {
    int argc;
    char** argv;
    int rc;
};

int engine_entry(void* arg) {
    EngineArgs* a = (EngineArgs*)arg;
    a->rc = engine_main(a->argc, a->argv);
    return 0;
}

}

int main(int argc, char** argv) {
    static Thread engine;
    static EngineArgs args;
    args = {argc, argv, 0};
    uint8_t* stack = (uint8_t*)memalign(8, ENGINE_STACK);
    if (!stack) return engine_main(argc, argv);
    threadPrepare(&engine, engine_entry, &args, stack + ENGINE_STACK, MAIN_THREAD_PRIO);
    threadStart(&engine);
    threadJoin(&engine);
    return args.rc;
}
