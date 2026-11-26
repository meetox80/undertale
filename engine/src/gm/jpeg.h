#pragma once
#include <cstdint>

namespace gm {

uint32_t* jpeg_decode(const uint8_t* data, int len, int* w, int* h);
void jpeg_free(uint32_t* px);

}
