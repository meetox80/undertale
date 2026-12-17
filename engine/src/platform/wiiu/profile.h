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
constexpr bool NINTENDO_BUTTONS = true;
constexpr bool BOTTOM_MENU = false;
constexpr const char* CONFIRM_NAME = "A";
constexpr const char* CANCEL_NAME = "B";
constexpr const char* MENU_NAME = "X";
constexpr const char* PAD_NAME = "Nintendo Wii U GamePad";
constexpr int AUDIO_RATE = 48000;
constexpr size_t HEAP_RESERVE = 16u << 20;
constexpr size_t TEXEL_CACHE = 64u << 20;
constexpr double SHADER_US = 6000.0;
constexpr double SHADER_NS = 600.0;

}
