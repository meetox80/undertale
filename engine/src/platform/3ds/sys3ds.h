#pragma once
#include <cstddef>

namespace gfx {

size_t arena_free_bytes();
void* arena_try_alloc(size_t bytes);
size_t arena_largest_block();

}

namespace plat {

bool spawn(void (*entry)(void*), void* arg, size_t stack, int prio, bool prefer_far_core);
int main_priority();

}

namespace loading {

void start();
void stop();
void frame();
void pause(bool paused);

}
