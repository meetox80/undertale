#pragma once
#include <cstdint>

#include "profile.h"

namespace audio_out {

constexpr int RATE = profile::AUDIO_RATE;
constexpr int BLOCK = 1024;

#if defined(__NDS__)
constexpr int CHANNELS = 16;

using ServiceFn = void (*)();

bool start(ServiceFn fn);
double tick_hz();
uint64_t now();
double quantize(double hz);
void prepare(int ch, const int16_t* data, unsigned words, bool repeat, double hz, int vol, int pan);
void go(unsigned mask);
void halt(unsigned mask);
void tune(int ch, double hz);
void level(int ch, int vol);
void flush(const void* data, unsigned bytes);
void watch(int ch, void* data, unsigned bytes);
#else
using MixFn = void (*)(int16_t* out, int frames);

bool start(MixFn fn);
#endif
void stop();
void lock();
void unlock();

}
