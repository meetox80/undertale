#pragma once

#include <cstddef>

#include "../layout.h"

namespace profile {

constexpr int SCREEN_W = 400;
constexpr int SCREEN_H = 240;
constexpr float SCALE = 0.5f;
constexpr int OFFSET_X = 40;
constexpr int OFFSET_Y = 0;
constexpr TexLayout TEX_LAYOUT = TexLayout::PicaTiled;
constexpr int TEX_MAX = 1024;
constexpr bool NINTENDO_BUTTONS = true;
constexpr const char* CONFIRM_NAME = "A";
constexpr const char* CANCEL_NAME = "B";
constexpr const char* MENU_NAME = "X";
constexpr const char* PAD_NAME = "Nintendo 3DS";
constexpr bool BOTTOM_MENU = true;
constexpr int AUDIO_RATE = 44100;
constexpr size_t HEAP_RESERVE = 4u << 20;
constexpr size_t TEXEL_CACHE = 12u << 20;
constexpr double SHADER_US = 4000.0;
constexpr double SHADER_NS = 3000.0;

}
