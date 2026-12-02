#pragma once
#include <string>

namespace gm {

struct Frame;

void dialogue_text(const Frame& f, double x, double y, const std::string& s);
void dialogue_commit();

}
