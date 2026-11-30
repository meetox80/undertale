#pragma once

namespace gfx {
struct Texture;
}

namespace gm {

struct Instance;

void bottom_ui_step();
gfx::Texture* bottom_ui_texture();
void bottom_ui_reset();
bool bottom_ui_redirect_begin(Instance* inst);
void bottom_ui_redirect_end();

}
