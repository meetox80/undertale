#pragma once

#include <cstddef>

#include "../layout.h"

namespace profile {

constexpr int SCREEN_W = 256;
constexpr int SCREEN_H = 192;
constexpr float SCALE = 0.4f;
constexpr int OFFSET_X = 0;
constexpr int OFFSET_Y = 0;
constexpr TexLayout TEX_LAYOUT = TexLayout::Linear;
constexpr int TEX_MAX = 256;
constexpr bool NINTENDO_BUTTONS = true;
constexpr bool BOTTOM_MENU = false;
constexpr const char* CONFIRM_NAME = "A";
constexpr const char* CANCEL_NAME = "B";
constexpr const char* MENU_NAME = "X";
constexpr const char* PAD_NAME = "Nintendo DS";
constexpr int AUDIO_RATE = 32728;
constexpr size_t HEAP_RESERVE = 48u << 10;
constexpr size_t TEXEL_CACHE = 512u << 10;
constexpr double SHADER_US = 4000.0;
constexpr double SHADER_NS = 3000.0;

}
