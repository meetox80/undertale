#include "../crumb.h"
#include "../platform.h"
#include "sys3ds.h"

#include <3ds.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <string>

namespace logfile {

#if defined(PORT_DEV)
static constexpr size_t RING = 128 * 1024;
static constexpr long FILE_CAP = 8L << 20;
static constexpr s64 FLUSH_NS = 250000000LL;
static constexpr int LINES_PER_SECOND = 400;
#else
static constexpr size_t RING = 32 * 1024;
static constexpr long FILE_CAP = 1L << 20;
static constexpr s64 FLUSH_NS = 1000000000LL;
static constexpr int LINES_PER_SECOND = 200;
#endif
static constexpr u64 SLOW_WRITE_MS = 200;

static char g_ring[RING];
static u64 g_head = 0;
static u64 g_flushed = 0;
static LightLock g_lock = 1;
static LightEvent g_wake;
static volatile bool g_quit = false;
static volatile bool g_writer_done = true;
static FILE* g_file = nullptr;
static long g_size = 0;
static std::string g_dir;
static bool g_ready = false;
static u32 g_dropped = 0;
static u64 g_window_tick = 0;
static int g_window_lines = 0;
static volatile u64 g_write_started = 0;

static u64 ms_since(u64 tick) { return (svcGetSystemTick() - tick) / (SYSCLOCK_ARM11 / 1000); }

static void append_locked(const char* text, size_t n) {
    n = std::min(n, RING / 2);
    size_t at = (size_t)(g_head % RING);
    size_t first = std::min(n, RING - at);
    std::memcpy(g_ring + at, text, first);
    std::memcpy(g_ring, text + first, n - first);
    g_head += n;
}

static bool room_locked(size_t n) { return g_head + n - g_flushed <= RING; }

static void note_dropped_locked() {
    if (!g_dropped) return;
    char note[96];
    int n = std::snprintf(note, sizeof(note), "(log: %lu lines dropped to keep the log small)\n", (unsigned long)g_dropped);
    if (n > 0 && room_locked((size_t)n)) {
        append_locked(note, (size_t)n);
        g_dropped = 0;
    }
}

void write(const char* text, size_t n, bool force) {
    if (!g_ready) return;
    LightLock_Lock(&g_lock);
    u64 now = svcGetSystemTick();
    if (now - g_window_tick >= SYSCLOCK_ARM11) {
        g_window_tick = now;
        g_window_lines = 0;
        note_dropped_locked();
    }
    if ((!force && g_window_lines >= LINES_PER_SECOND) || !room_locked(n)) {
        g_dropped++;
        LightLock_Unlock(&g_lock);
        return;
    }
    g_window_lines++;
    append_locked(text, n);
    bool busy = g_head - g_flushed >= RING / 2;
    LightLock_Unlock(&g_lock);
    if (busy) LightEvent_Signal(&g_wake);
}

static std::string path(const char* name) { return g_dir + "/" + name; }

static void rotate_file() {
    std::fclose(g_file);
    std::remove(path("log.1.txt").c_str());
    std::rename(path("log.txt").c_str(), path("log.1.txt").c_str());
    g_file = std::fopen(path("log.txt").c_str(), "w");
    g_size = 0;
    if (g_file) {
        static const char NOTE[] = "(log: the earlier part of this run is in log.1.txt)\n";
        std::fwrite(NOTE, 1, sizeof(NOTE) - 1, g_file);
        g_size = (long)sizeof(NOTE) - 1;
    }
}

static void write_out(const char* data, size_t n) {
    if (!g_file) return;
    g_write_started = svcGetSystemTick();
    std::fwrite(data, 1, n, g_file);
    std::fflush(g_file);
    u64 took = ms_since(g_write_started);
    g_write_started = 0;
    g_size += (long)n;
    if (took >= SLOW_WRITE_MS) {
        char note[96];
        int len = std::snprintf(note, sizeof(note), "(log: writing %u bytes to the sd card took %llu ms)\n", (unsigned)n, (unsigned long long)took);
        if (len > 0) write(note, (size_t)len, true);
    }
    if (g_size >= FILE_CAP) rotate_file();
}

static void drain() {
    static char chunk[16 * 1024];
    for (;;) {
        LightLock_Lock(&g_lock);
        note_dropped_locked();
        size_t n = (size_t)std::min<u64>(g_head - g_flushed, sizeof(chunk));
        size_t at = (size_t)(g_flushed % RING);
        size_t first = std::min(n, RING - at);
        std::memcpy(chunk, g_ring + at, first);
        std::memcpy(chunk + first, g_ring, n - first);
        LightLock_Unlock(&g_lock);
        if (!n) return;
        write_out(chunk, n);
        LightLock_Lock(&g_lock);
        g_flushed += n;
        LightLock_Unlock(&g_lock);
    }
}

static void writer(void*) {
    while (!g_quit) {
        LightEvent_WaitTimeout(&g_wake, FLUSH_NS);
        drain();
    }
    drain();
    g_writer_done = true;
}

static void keep_previous(const char* from, const char* to) {
    std::remove(path(to).c_str());
    std::rename(path(from).c_str(), path(to).c_str());
}

void open(const std::string& dir) {
    g_dir = dir;
    keep_previous("log.txt", "log.prev.txt");
    keep_previous("log.1.txt", "log.prev.1.txt");
    g_file = std::fopen(path("log.txt").c_str(), "w");
    if (!g_file) return;
    LightEvent_Init(&g_wake, RESET_ONESHOT);
    g_window_tick = svcGetSystemTick();
    g_ready = true;
    g_quit = false;
    g_writer_done = false;
    if (!plat::spawn(writer, nullptr, 32 * 1024, plat::main_priority() + 2, false, "log writer")) g_writer_done = true;
}

void flush() {
    if (!g_ready) return;
    if (g_writer_done) {
        drain();
        return;
    }
    LightEvent_Signal(&g_wake);
    for (int i = 0; i < 200; i++) {
        LightLock_Lock(&g_lock);
        bool done = g_flushed == g_head;
        LightLock_Unlock(&g_lock);
        if (done) return;
        svcSleepThread(5000000LL);
    }
}

#if defined(PORT_DEV)

static constexpr u64 MAIN_STUCK_MS = 2000;
static constexpr u64 AUDIO_STUCK_MS = 1000;
static constexpr u64 SD_STUCK_MS = 2000;
static constexpr s64 WATCH_NS = 200000000LL;

static volatile bool g_watch_done = true;
static u32 g_main_thread = 0;
static char g_crash_path[256];
alignas(8) static u8 g_exc_stack[16 * 1024];

struct Named {
    u32 id;
    const char* name;
};
static Named g_threads[16];
static int g_thread_count = 0;
static LightLock g_names_lock = 1;

static const char* or_dash(const char* s) { return s && *s ? s : "-"; }

static const char* thread_name(u32 id) {
    if (id == g_main_thread) return "main";
    for (int i = 0; i < g_thread_count; i++) {
        if (g_threads[i].id == id) return g_threads[i].name;
    }
    return "unknown";
}

static void raw_write(Handle h, u64& off, const char* data, size_t n) {
    u32 wrote = 0;
    if (n && R_SUCCEEDED(FSFILE_Write(h, &wrote, off, data, (u32)n, FS_WRITE_FLUSH))) off += wrote;
}

static void crash_report(const char* header) {
    if (!g_crash_path[0]) return;
    Handle h = 0;
    if (R_FAILED(FSUSER_OpenFileDirectly(&h, ARCHIVE_SDMC, fsMakePath(PATH_EMPTY, ""), fsMakePath(PATH_ASCII, g_crash_path), FS_OPEN_CREATE | FS_OPEN_WRITE, 0)))
        return;
    FSFILE_SetSize(h, 0);
    u64 off = 0;
    raw_write(h, off, header, std::strlen(header));
    static const char TAIL[] = "\nlast log lines, including ones not yet written to log.txt:\n";
    raw_write(h, off, TAIL, sizeof(TAIL) - 1);
    u64 head = g_head;
    u64 start = head > RING ? head - RING : 0;
    while (start < head && g_ring[start % RING] != '\n' && head > RING) start++;
    if (head > RING && start < head) start++;
    size_t at = (size_t)(start % RING);
    size_t n = (size_t)(head - start);
    size_t first = std::min(n, RING - at);
    raw_write(h, off, g_ring + at, first);
    raw_write(h, off, g_ring, n - first);
    FSFILE_Close(h);
}

static bool readable(u32 addr, u32 bytes) {
    MemInfo info;
    PageInfo page;
    if (R_FAILED(svcQueryMemory(&info, &page, addr))) return false;
    return (info.perm & MEMPERM_READ) && addr + bytes <= info.base_addr + info.size;
}

__attribute__((target("arm"), noreturn)) static void on_exception(ERRF_ExceptionInfo* e, CpuRegisters* r) {
    static const char* const TYPES[] = {"prefetch abort", "data abort", "undefined instruction", "vfp exception"};
    static char buf[2048];
    u32 tid = 0;
    svcGetThreadId(&tid, CUR_THREAD_HANDLE);
    int n = std::snprintf(buf, sizeof(buf),
                          "crash: %s in thread %lu (%s)\n"
                          "pc %08lx lr %08lx sp %08lx cpsr %08lx far %08lx fsr %08lx\n"
                          "r0 %08lx r1 %08lx r2 %08lx r3 %08lx r4 %08lx r5 %08lx r6 %08lx\n"
                          "r7 %08lx r8 %08lx r9 %08lx r10 %08lx r11 %08lx r12 %08lx\n"
                          "main thread phase %s, script %s, room %s\n"
                          "addresses map to build/3ds/undertale.elf: arm-none-eabi-addr2line -fCe build/3ds/undertale.elf <pc> <lr>\n",
                          (unsigned)e->type < 4 ? TYPES[e->type] : "exception", (unsigned long)tid, thread_name(tid), (unsigned long)r->pc,
                          (unsigned long)r->lr, (unsigned long)r->sp, (unsigned long)r->cpsr, (unsigned long)e->far, (unsigned long)e->fsr,
                          (unsigned long)r->r[0], (unsigned long)r->r[1], (unsigned long)r->r[2], (unsigned long)r->r[3], (unsigned long)r->r[4],
                          (unsigned long)r->r[5], (unsigned long)r->r[6], (unsigned long)r->r[7], (unsigned long)r->r[8], (unsigned long)r->r[9],
                          (unsigned long)r->r[10], (unsigned long)r->r[11], (unsigned long)r->r[12], or_dash(crumb::g_phase), or_dash(crumb::g_code),
                          or_dash(crumb::g_room));
    if (n > 0 && (size_t)n < sizeof(buf) && readable(r->sp, 64 * 4)) {
        const u32* sp = (const u32*)r->sp;
        n += std::snprintf(buf + n, sizeof(buf) - n, "stack:");
        for (int i = 0; i < 64 && (size_t)n < sizeof(buf); i++) n += std::snprintf(buf + n, sizeof(buf) - n, "%s%08lx", i % 8 ? " " : "\n", (unsigned long)sp[i]);
        if ((size_t)n < sizeof(buf)) std::snprintf(buf + n, sizeof(buf) - n, "\n");
    }
    crash_report(buf);
    svcExitProcess();
    for (;;) {}
}

void guard_thread(const char* name) {
    threadOnException(on_exception, g_exc_stack + sizeof(g_exc_stack), WRITE_DATA_TO_HANDLER_STACK);
    u32 tid = 0;
    svcGetThreadId(&tid, CUR_THREAD_HANDLE);
    LightLock_Lock(&g_names_lock);
    for (int i = 0; i < g_thread_count; i++) {
        if (g_threads[i].id == tid) {
            g_threads[i].name = name;
            LightLock_Unlock(&g_names_lock);
            return;
        }
    }
    if (g_thread_count < (int)(sizeof(g_threads) / sizeof(g_threads[0]))) g_threads[g_thread_count++] = {tid, name};
    LightLock_Unlock(&g_names_lock);
}

static void on_terminate() {
    const char* what = "unknown";
    std::string text;
    if (std::exception_ptr p = std::current_exception()) {
        try {
            std::rethrow_exception(p);
        } catch (const std::exception& ex) {
            text = ex.what();
            what = text.c_str();
        } catch (...) {
        }
    }
    plat::log_always("crash: uncaught exception (%s), phase %s, script %s, room %s", what, or_dash(crumb::g_phase), or_dash(crumb::g_code),
                     or_dash(crumb::g_room));
    char header[512];
    std::snprintf(header, sizeof(header), "crash: uncaught exception (%s)\nmain thread phase %s, script %s, room %s\n", what, or_dash(crumb::g_phase),
                  or_dash(crumb::g_code), or_dash(crumb::g_room));
    crash_report(header);
    flush();
    std::abort();
}

static void watchdog(void*) {
    u64 now = svcGetSystemTick();
    u32 seq = crumb::g_seq, audio = plat::audio_beat();
    u64 seq_at = now, audio_at = now;
    u64 main_next = MAIN_STUCK_MS, audio_next = AUDIO_STUCK_MS;
    bool main_flagged = false, audio_flagged = false, sd_flagged = false;
    while (!g_quit) {
        svcSleepThread(WATCH_NS);
        now = svcGetSystemTick();
        if (plat::suspended()) {
            seq = crumb::g_seq;
            audio = plat::audio_beat();
            seq_at = audio_at = now;
            continue;
        }
        u32 s = crumb::g_seq;
        u64 main_ms = (now - seq_at) / (SYSCLOCK_ARM11 / 1000);
        if (s != seq) {
            if (main_flagged) plat::log_always("watchdog: main thread moving again after %llu ms", (unsigned long long)main_ms);
            seq = s;
            seq_at = now;
            main_next = MAIN_STUCK_MS;
            main_flagged = false;
        } else if (main_ms >= main_next) {
            plat::log_always("watchdog: main thread stuck for %llu ms, phase %s, script %.80s, room %.80s, frame %llu, file operations in flight %u",
                             (unsigned long long)main_ms, or_dash(crumb::g_phase), or_dash(crumb::g_code), or_dash(crumb::g_room),
                             (unsigned long long)plat::frame_count(), (unsigned)crumb::io_in_flight());
            main_flagged = true;
            main_next *= 2;
        }
        u32 a = plat::audio_beat();
        u64 audio_ms = (now - audio_at) / (SYSCLOCK_ARM11 / 1000);
        if (a != audio || !plat::audio_running()) {
            if (audio_flagged) plat::log_always("watchdog: audio thread moving again after %llu ms", (unsigned long long)audio_ms);
            audio = a;
            audio_at = now;
            audio_next = AUDIO_STUCK_MS;
            audio_flagged = false;
        } else if (audio_ms >= audio_next) {
            plat::log_always("watchdog: audio thread stuck for %llu ms", (unsigned long long)audio_ms);
            audio_flagged = true;
            audio_next *= 2;
        }
        u64 started = g_write_started;
        if (started && ms_since(started) >= SD_STUCK_MS) {
            if (!sd_flagged) plat::log_always("watchdog: sd card write blocked for %llu ms", (unsigned long long)ms_since(started));
            sd_flagged = true;
        } else if (!started) {
            sd_flagged = false;
        }
    }
    g_watch_done = true;
}

void start_dev() {
    svcGetThreadId(&g_main_thread, CUR_THREAD_HANDLE);
    guard_thread("main");
    if (g_dir.rfind("sdmc:", 0) == 0) std::snprintf(g_crash_path, sizeof(g_crash_path), "%s/crash.txt", g_dir.c_str() + 5);
    std::set_terminate(on_terminate);
    g_watch_done = false;
    if (!plat::spawn(watchdog, nullptr, 16 * 1024, plat::main_priority() - 3, false, "watchdog")) g_watch_done = true;
}

#else

void guard_thread(const char*) {}
void start_dev() {}

#endif

void close() {
    if (!g_ready) return;
    g_quit = true;
#if defined(PORT_DEV)
    for (int i = 0; i < 50 && !g_watch_done; i++) svcSleepThread(10000000LL);
#endif
    LightEvent_Signal(&g_wake);
    for (int i = 0; i < 200 && !g_writer_done; i++) svcSleepThread(10000000LL);
    if (g_writer_done) drain();
    g_ready = false;
    if (g_file) std::fclose(g_file);
    g_file = nullptr;
}

}
