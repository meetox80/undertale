#pragma once

#include <cstddef>

namespace wii {

bool mount_storage();
size_t arena_free();
size_t small_free();
void* arena_alloc(size_t bytes);

}
