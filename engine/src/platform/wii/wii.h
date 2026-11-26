#pragma once

#include <cstddef>

namespace wii {

bool mount_storage();
size_t arena_free();
void* arena_alloc(size_t bytes);

}
