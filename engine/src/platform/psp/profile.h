#pragma once

#include <cstddef>

#include "../layout.h"

namespace profile {

constexpr int SCREEN_W = 480;
constexpr int SCREEN_H = 272;
constexpr float SCALE = 0.5f;
constexpr int OFFSET_X = 80;
constexpr int OFFSET_Y = 16;
constexpr TexLayout TEX_LAYOUT = TexLayout::PspSwizzle;
constexpr int TEX_MAX = 512;
constexpr bool NINTENDO_BUTTONS = false;
constexpr bool BOTTOM_MENU = false;
constexpr const char* CONFIRM_NAME = "Cross";
constexpr const char* CANCEL_NAME = "Circle";
constexpr const char* MENU_NAME = "Triangle";
constexpr const char* PAD_NAME = "Sony DualShock 4";
constexpr int AUDIO_RATE = 44100;
constexpr size_t HEAP_RESERVE = 4u << 20;
constexpr size_t TEXEL_CACHE = 4u << 20;
constexpr double SHADER_US = 4000.0;
constexpr double SHADER_NS = 3000.0;

}
