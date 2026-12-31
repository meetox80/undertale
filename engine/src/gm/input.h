#pragma once

#include <cstdint>

namespace gm {

void input_frame();
void input_inject(uint32_t buttons);
void input_update();
bool input_changed();
bool key_down(int k);
bool key_pressed(int k);
bool key_released(int k);
void key_press(int k);
void key_release(int k);
void key_clear(int k);
int last_key();
void input_hold(bool on);
bool pad_down(int button);
bool pad_pressed(int button);
bool pad_released(int button);

}
