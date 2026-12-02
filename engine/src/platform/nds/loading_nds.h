#pragma once

namespace loading {

void start();
void frame();
bool busy();
void note(const char* text);
void fatal(const char* what);

}
