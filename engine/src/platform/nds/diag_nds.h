#pragma once
#include <cstddef>
#include <cstdint>
#include <string>

namespace diag {

extern uint32_t mix_ticks, submit_ticks, wait_ticks, polys;

void open(const std::string& base);
void write(const char* line, size_t len);
void sync();
void tick();
void boot_report(const std::string& pak);
void catch_crashes();
void watch(const volatile uint64_t* frames);
void leave_exception(void (*next)()) __attribute__((noreturn));

}
