#pragma once

#include <cstddef>

namespace wii {

bool mount_storage();
size_t arena_free();
void* arena_alloc(size_t bytes);

// Called on the main thread when an allocation fails: frees something and returns true, or false if nothing is left.
void set_reclaim(bool (*fn)(size_t bytes));

}
