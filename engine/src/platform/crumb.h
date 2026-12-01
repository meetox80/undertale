#pragma once
#include <cstddef>
#include <cstdint>

#if defined(PORT_DEV) && defined(__NDS__)
#include <calico/arm/common.h>
#endif

namespace crumb {

#if defined(PORT_DEV)

inline const char* volatile g_phase = "start";
inline const char* volatile g_code = nullptr;
inline char g_room[64] = "";
inline volatile uint32_t g_seq = 0;
inline volatile uint32_t g_io = 0;

inline void phase(const char* name) {
    g_phase = name;
    g_seq = g_seq + 1;
}

inline void room(const char* name) {
    size_t i = 0;
    for (; name[i] && i + 1 < sizeof(g_room); i++) g_room[i] = name[i];
    g_room[i] = 0;
}

struct Scope {
    const char* prev;
    explicit Scope(const char* name) : prev(g_phase) { phase(name); }
    ~Scope() { phase(prev); }
};

#if defined(__NDS__)
struct Io {
    Io() {
        ArmIrqState st = armIrqLockByPsr();
        g_io = g_io + 1;
        armIrqUnlockByPsr(st);
    }
    ~Io() {
        ArmIrqState st = armIrqLockByPsr();
        g_io = g_io - 1;
        armIrqUnlockByPsr(st);
    }
};

inline uint32_t io_in_flight() { return g_io; }
#else
struct Io {
    Io() { __atomic_fetch_add(&g_io, 1, __ATOMIC_RELAXED); }
    ~Io() { __atomic_fetch_sub(&g_io, 1, __ATOMIC_RELAXED); }
};

inline uint32_t io_in_flight() { return __atomic_load_n(&g_io, __ATOMIC_RELAXED); }
#endif

struct Code {
    const char* prev;
    explicit Code(const char* name) : prev(g_code) {
        g_code = name;
        g_seq = g_seq + 1;
    }
    ~Code() { g_code = prev; }
};

#else

struct Io {
    Io() {}
};

inline void phase(const char*) {}
inline void room(const char*) {}

struct Scope {
    explicit Scope(const char*) {}
};

struct Code {
    explicit Code(const char*) {}
};

#endif

}
