#pragma once

#include <cstddef>

#include "../layout.h"

namespace profile {

constexpr int SCREEN_W = 640;
constexpr int SCREEN_H = 480;
constexpr float SCALE = 1.0f;
constexpr int OFFSET_X = 0;
constexpr int OFFSET_Y = 0;
constexpr TexLayout TEX_LAYOUT = TexLayout::GxTiled;
constexpr int TEX_MAX = 1024;
constexpr bool NINTENDO_BUTTONS = true;
constexpr bool BOTTOM_MENU = false;
constexpr const char* CONFIRM_NAME = "2 or A";
constexpr const char* CANCEL_NAME = "1 or B";
constexpr const char* MENU_NAME = "A or X";
constexpr const char* PAD_NAME = "Nintendo Wii Remote";
constexpr int AUDIO_RATE = 48000;
constexpr size_t HEAP_RESERVE = 4u << 20;
constexpr size_t TEXEL_CACHE = 12u << 20;
constexpr double SHADER_US = 5000.0;
constexpr double SHADER_NS = 900.0;

}
