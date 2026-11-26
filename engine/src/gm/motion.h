#pragma once
#include "runtime.h"

namespace gm {

bool collide_ellipse(Instance* i, double x1, double y1, double x2, double y2, bool precise);

int path_create();
bool path_alive(int p);
void path_destroy(int p);
void path_changed(int p);
void path_sample(int p, double pos, double& x, double& y, double& speed);

}
