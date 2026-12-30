#pragma once

#include <cstddef>

#include "../layout.h"

namespace profile {

constexpr int SCREEN_W = 640;
constexpr int SCREEN_H = 480;
constexpr float SCALE = 1.0f;
constexpr int OFFSET_X = 0;
constexpr int OFFSET_Y = 0;
constexpr TexLayout TEX_LAYOUT = TexLayout::Linear;
constexpr int TEX_MAX = 2048;
constexpr bool NINTENDO_BUTTONS = false;
constexpr const char* CONFIRM_NAME = "Cross";
constexpr const char* CANCEL_NAME = "Circle";
constexpr const char* MENU_NAME = "Triangle";
constexpr const char* PAD_NAME = "Sony DualShock 4";
constexpr bool BOTTOM_MENU = false;
constexpr int AUDIO_RATE = 48000;
constexpr size_t HEAP_RESERVE = 8u << 20;
constexpr size_t TEXEL_CACHE = 48u << 20;
constexpr double SHADER_US = 5000.0;
constexpr double SHADER_NS = 1200.0;

}
