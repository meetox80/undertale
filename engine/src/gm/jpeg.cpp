#include "jpeg.h"

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#define STB_IMAGE_STATIC
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_JPEG
#define STBI_NO_STDIO
#define STBI_NO_HDR
#define STBI_NO_LINEAR
#define STBI_NO_FAILURE_STRINGS
#include "stb_image.h"
#pragma GCC diagnostic pop

namespace gm {

uint32_t* jpeg_decode(const uint8_t* data, int len, int* w, int* h) {
    int n = 0;
    return (uint32_t*)stbi_load_from_memory(data, len, w, h, &n, 4);
}

void jpeg_free(uint32_t* px) { stbi_image_free(px); }

}
