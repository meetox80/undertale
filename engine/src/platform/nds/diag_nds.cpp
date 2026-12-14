#include "diag_nds.h"

#include "../crumb.h"
#include "../platform.h"

#include <nds.h>
#include <calico.h>

#include <malloc.h>
#include <unistd.h>

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>

extern "C" const char __exidx_start[], __itcm_start[], __itcm_end[];

namespace diag {

uint32_t mix_ticks = 0, submit_ticks = 0, wait_ticks = 0, polys = 0;

static constexpr int KEPT = 4;
static constexpr uint32_t SYNC_MS = 1000;
static constexpr size_t PROBE = 256u << 10;
static FILE* g_file = nullptr;
static char g_file_buf[2048];
static ::Mutex g_lock;
static uint64_t g_start = 0;
static uint32_t g_synced = 0;
static bool g_dirty = false;

static uint32_t elapsed_ms() { return (uint32_t)((tickGetCount() - g_start) * 1000ull / TICK_FREQ); }

static void flush_file() {
    if (!g_file || !g_dirty) return;
    std::fflush(g_file);
    fsync(fileno(g_file));
    g_dirty = false;
    g_synced = elapsed_ms();
}

void open(const std::string& base) {
    g_start = tickGetCount();
    auto name = [&](int n) {
        std::string path = base + "/log";
        if (n) path += (char)('0' + n);
        return path + ".txt";
    };
    std::remove(name(KEPT).c_str());
    for (int n = KEPT; n > 0; n--) std::rename(name(n - 1).c_str(), name(n).c_str());
    g_file = std::fopen(name(0).c_str(), "wb");
    if (g_file) std::setvbuf(g_file, g_file_buf, _IOFBF, sizeof(g_file_buf));
}

void write(const char* line, size_t len) {
    if (!g_file) return;
    mutexLock(&g_lock);
    uint32_t ms = elapsed_ms();
    char stamp[16];
    int n = std::snprintf(stamp, sizeof(stamp), "%5u.%03u ", (unsigned)(ms / 1000), (unsigned)(ms % 1000));
    std::fwrite(stamp, 1, (size_t)n, g_file);
    std::fwrite(line, 1, len, g_file);
    g_dirty = true;
    if (elapsed_ms() - g_synced >= SYNC_MS) flush_file();
    mutexUnlock(&g_lock);
}

void sync() {
    mutexLock(&g_lock);
    flush_file();
    mutexUnlock(&g_lock);
}

void tick() {
    if (g_dirty && elapsed_ms() - g_synced >= SYNC_MS) sync();
}

static const char* console_name(uint8_t type) {
    switch (type) {
        case EnvConsoleType_DS: return "DS";
        case EnvConsoleType_DSLite: return "DS Lite";
        case EnvConsoleType_DSi: return "DSi";
        case EnvConsoleType_iQueDS: return "iQue DS";
        case EnvConsoleType_iQueDSLite: return "iQue DS Lite";
        default: return "unknown";
    }
}

void boot_report(const std::string& pak) {
    uint8_t type = g_envExtraInfo->nvram_console_type;
    plat::log("build %s %s", __DATE__, __TIME__);
    plat::log("console: %s (type 0x%02x), %s mode", console_name(type), (unsigned)type, isDSiMode() ? "dsi" : "ds");
    uint32_t io = g_envExtraInfo->dldi_io_type;
    char id[5] = {(char)io, (char)(io >> 8), (char)(io >> 16), (char)(io >> 24), 0};
    uint8_t* driver = (uint8_t*)memalign(32, 32u << 10);
    char iface[DLDI_FRIENDLY_NAME_LEN + 1] = "";
    if (driver && dldiDumpInternal(driver)) std::memcpy(iface, ((const DldiHeader*)driver)->iface_name, DLDI_FRIENDLY_NAME_LEN);
    free(driver);
    plat::log("card: driver id %s, %s", id, iface[0] ? iface : "no name");
    FILE* f = std::fopen(pak.c_str(), "rb");
    uint8_t* block = (uint8_t*)memalign(32, 16u << 10);
    if (f && block) {
        std::setvbuf(f, nullptr, _IONBF, 0);
        uint32_t from = elapsed_ms();
        size_t got = 0;
        while (got < PROBE) {
            size_t n = std::fread(block, 1, 16u << 10, f);
            if (!n) break;
            got += n;
        }
        plat::log("card: read %u KB in %u ms", (unsigned)(got >> 10), (unsigned)(elapsed_ms() - from));
    } else {
        plat::log("card: can't open %s", pak.c_str());
    }
    free(block);
    if (f) std::fclose(f);
    uint32_t from = elapsed_ms();
    sync();
    plat::log("card: log write took %u ms", (unsigned)(elapsed_ms() - from));
}

static ExcptContext g_crash;
static unsigned g_crash_flags = 0;
static volatile bool g_crashed = false;

static void note(const char* fmt, ...) __attribute__((format(printf, 1, 2)));

static void note(const char* fmt, ...) {
    char line[256];
    va_list ap;
    va_start(ap, fmt);
    int n = std::vsnprintf(line, sizeof(line) - 1, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    size_t len = std::min((size_t)n, sizeof(line) - 2);
    line[len++] = '\n';
    write(line, len);
}

static bool code_address(uint32_t a) {
    return (a >= 0x02000000u && a < (uint32_t)__exidx_start) || (a >= (uint32_t)__itcm_start && a < (uint32_t)__itcm_end);
}

static void report_crash() {
    const ExcptContext& c = g_crash;
    note("crash: flags %x, pc %08lx, lr %08lx, sp %08lx, cpsr %08lx", g_crash_flags, c.r[15], c.r[14], c.r[13], c.cpsr);
    note("crash: r0 %08lx r1 %08lx r2 %08lx r3 %08lx r4 %08lx r5 %08lx r6 %08lx", c.r[0], c.r[1], c.r[2], c.r[3], c.r[4], c.r[5], c.r[6]);
    note("crash: r7 %08lx r8 %08lx r9 %08lx r10 %08lx r11 %08lx r12 %08lx", c.r[7], c.r[8], c.r[9], c.r[10], c.r[11], c.r[12]);
#if defined(PORT_DEV)
    note("crash: in %s, script %s, room %s", crumb::g_phase ? crumb::g_phase : "", crumb::g_code ? crumb::g_code : "", crumb::g_room);
#endif
    uint32_t sp = c.r[13] & ~3u;
    int shown = 0;
    for (uint32_t at = sp; shown < 24 && at < sp + 4096 && at >= 0x02000000u; at += 4) {
        uint32_t v = *(const uint32_t*)at;
        if (!code_address(v)) continue;
        note("crash: stack %08lx", v);
        shown++;
    }
    sync();
    g_crashed = true;
    for (;;) threadSleep(1000000);
}

static void on_exception(ExcptContext* ctx, unsigned flags) {
    g_crash = *ctx;
    g_crash_flags = flags;
    guruMeditationDump(ctx, flags);
    leave_exception(report_crash);
}

void catch_crashes() { setExceptionHandler(on_exception); }

#if defined(PORT_DEV)
static const volatile uint64_t* g_frames = nullptr;
static Thread g_watcher;
alignas(8) static uint8_t g_watcher_stack[8192];

static int watcher(void*) {
    uint64_t last = 0;
    unsigned still = 0;
    unsigned loading = 0;
    for (;;) {
        threadSleep(1000000);
        if (g_crashed) continue;
        uint64_t now = *g_frames;
        if (now != last) {
            if (still >= 3) note("stall: frames resumed after %u s", still);
            still = 0;
            loading = 0;
            last = now;
            continue;
        }
        const char* phase = crumb::g_phase ? crumb::g_phase : "";
        if (std::strncmp(phase, "game: load", 10) == 0) {
            float done = plat::progress();
            if (++loading % 3 == 0) plat::log("loading: %d%% after %u s", done > 0 ? (int)(done * 100) : 0, loading);
            continue;
        }
        still++;
        if (still == 3 || still % 10 == 0) {
            note("stall: no frame for %u s, in %s, script %s, room %s, card reads running %u", still, phase,
                 crumb::g_code ? crumb::g_code : "", crumb::g_room, (unsigned)crumb::io_in_flight());
            sync();
        }
    }
    return 0;
}
#endif

void watch(const volatile uint64_t* frames) {
#if defined(PORT_DEV)
    g_frames = frames;
    threadPrepare(&g_watcher, watcher, nullptr, g_watcher_stack + sizeof(g_watcher_stack), MAIN_THREAD_PRIO - 2);
    threadStart(&g_watcher);
#else
    (void)frames;
#endif
}

}
