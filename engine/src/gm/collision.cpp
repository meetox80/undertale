#include <algorithm>
#include <cmath>

#include "motion.h"
#include "natives.h"

namespace gm {

double sprite_width(int sprite) {
    if (sprite < 0 || sprite >= (int)g_game->sprites.size()) return 0;
    return g_game->sprites[sprite].w;
}

double sprite_height(int sprite) {
    if (sprite < 0 || sprite >= (int)g_game->sprites.size()) return 0;
    return g_game->sprites[sprite].h;
}

int sprite_frames(int sprite) {
    if (sprite < 0 || sprite >= (int)g_game->sprites.size()) return 0;
    return (int)g_game->sprites[sprite].frames.size();
}

static const Sprite* mask_sprite(Instance* i) {
    int s = i->mask >= 0 ? i->mask : i->sprite;
    if (s < 0 || s >= (int)g_game->sprites.size()) return nullptr;
    return &g_game->sprites[s];
}

void bbox(Instance* i, double& l, double& t, double& r, double& b) {
    const Sprite* s = mask_sprite(i);
    if (!s) {
        l = r = i->x;
        t = b = i->y;
        return;
    }
    double xs = i->image_xscale, ys = i->image_yscale;
    double x0 = (s->left - s->ox) * xs, x1 = (s->right + 1 - s->ox) * xs;
    double y0 = (s->top - s->oy) * ys, y1 = (s->bottom + 1 - s->oy) * ys;
    if (i->image_angle != 0) {
        double a = -i->image_angle * M_PI / 180.0, c = std::cos(a), sn = std::sin(a);
        double px[4] = {x0, x1, x1, x0}, py[4] = {y0, y0, y1, y1};
        double minx = 1e18, maxx = -1e18, miny = 1e18, maxy = -1e18;
        for (int k = 0; k < 4; k++) {
            double X = px[k] * c - py[k] * sn, Y = px[k] * sn + py[k] * c;
            minx = std::min(minx, X);
            maxx = std::max(maxx, X);
            miny = std::min(miny, Y);
            maxy = std::max(maxy, Y);
        }
        x0 = minx;
        x1 = maxx;
        y0 = miny;
        y1 = maxy;
    }
    if (x1 < x0) std::swap(x0, x1);
    if (y1 < y0) std::swap(y0, y1);
    l = std::round(i->x + x0);
    r = std::round(i->x + x1) - 1;
    t = std::round(i->y + y0);
    b = std::round(i->y + y1) - 1;
    if (r < l) r = l;
    if (b < t) b = t;
}

static bool mask_at(Instance* i, const Sprite* s, double px, double py) {
    double dx = px - i->x, dy = py - i->y;
    if (i->image_angle != 0) {
        double a = i->image_angle * M_PI / 180.0, c = std::cos(a), sn = std::sin(a);
        double X = dx * c - dy * sn, Y = dx * sn + dy * c;
        dx = X;
        dy = Y;
    }
    if (i->image_xscale == 0 || i->image_yscale == 0) return false;
    double lx = dx / i->image_xscale + s->ox, ly = dy / i->image_yscale + s->oy;
    int mx = (int)std::floor(lx), my = (int)std::floor(ly);
    if (mx < s->left || mx > s->right || my < s->top || my > s->bottom) return false;
    if (!load_masks(*g_game, const_cast<Sprite&>(*s)) || s->masks.empty()) return true;
    int f = 0;
    if (s->sep_masks && s->masks.size() > 1) {
        int n = (int)s->masks.size();
        f = (int)std::floor(i->image_index) % n;
        if (f < 0) f += n;
    }
    const std::vector<uint8_t>& m = s->masks[f];
    if (mx < 0 || my < 0 || mx >= s->mask_w || my >= s->mask_h) return false;
    size_t stride = (size_t)(s->mask_w + 7) / 8;
    size_t at = (size_t)my * stride + (size_t)(mx >> 3);
    if (at >= m.size()) return false;
    return (m[at] >> (7 - (mx & 7))) & 1;
}

bool collide_point(Instance* i, double x, double y, bool precise) {
    const Sprite* s = mask_sprite(i);
    if (!s) return false;
    double l, t, r, b;
    bbox(i, l, t, r, b);
    double fx = std::floor(x), fy = std::floor(y);
    if (fx < l || fx > r || fy < t || fy > b) return false;
    if (!precise) return true;
    return mask_at(i, s, fx + 0.5, fy + 0.5);
}

bool collide_rect(Instance* i, double x1, double y1, double x2, double y2, bool precise) {
    const Sprite* s = mask_sprite(i);
    if (!s) return false;
    if (x2 < x1) std::swap(x1, x2);
    if (y2 < y1) std::swap(y1, y2);
    double l, t, r, b;
    bbox(i, l, t, r, b);
    double ix0 = std::max(l, std::floor(x1)), iy0 = std::max(t, std::floor(y1));
    double ix1 = std::min(r, std::floor(x2)), iy1 = std::min(b, std::floor(y2));
    if (ix0 > ix1 || iy0 > iy1) return false;
    if (!precise) return true;
    for (double y = iy0; y <= iy1; y++) {
        for (double x = ix0; x <= ix1; x++) {
            if (mask_at(i, s, x + 0.5, y + 0.5)) return true;
        }
    }
    return false;
}

bool collide_line(Instance* i, double x1, double y1, double x2, double y2, bool precise) {
    const Sprite* s = mask_sprite(i);
    if (!s) return false;
    double l, t, r, b;
    bbox(i, l, t, r, b);
    double dx = x2 - x1, dy = y2 - y1;
    double t0 = 0, t1 = 1;
    double p[4] = {-dx, dx, -dy, dy};
    double q[4] = {x1 - l, r + 1 - x1, y1 - t, b + 1 - y1};
    for (int k = 0; k < 4; k++) {
        if (p[k] == 0) {
            if (q[k] < 0) return false;
            continue;
        }
        double u = q[k] / p[k];
        if (p[k] < 0) t0 = std::max(t0, u);
        else t1 = std::min(t1, u);
        if (t0 > t1) return false;
    }
    if (!precise) return true;
    double len = std::sqrt(dx * dx + dy * dy);
    int steps = std::max(1, (int)std::ceil(len * (t1 - t0)));
    for (int k = 0; k <= steps; k++) {
        double u = t0 + (t1 - t0) * k / steps;
        if (mask_at(i, s, std::floor(x1 + dx * u) + 0.5, std::floor(y1 + dy * u) + 0.5)) return true;
    }
    return false;
}

bool collide_circle(Instance* i, double x, double y, double rad, bool precise) {
    const Sprite* s = mask_sprite(i);
    if (!s) return false;
    double l, t, r, b;
    bbox(i, l, t, r, b);
    double cx = std::max(l, std::min(x, r + 1)), cy = std::max(t, std::min(y, b + 1));
    if ((cx - x) * (cx - x) + (cy - y) * (cy - y) > rad * rad) return false;
    if (!precise) return true;
    double ix0 = std::max(l, std::floor(x - rad)), iy0 = std::max(t, std::floor(y - rad));
    double ix1 = std::min(r, std::floor(x + rad)), iy1 = std::min(b, std::floor(y + rad));
    for (double py = iy0; py <= iy1; py++) {
        for (double px = ix0; px <= ix1; px++) {
            double ddx = px + 0.5 - x, ddy = py + 0.5 - y;
            if (ddx * ddx + ddy * ddy > rad * rad) continue;
            if (mask_at(i, s, px + 0.5, py + 0.5)) return true;
        }
    }
    return false;
}

bool collide_ellipse(Instance* i, double x1, double y1, double x2, double y2, bool precise) {
    const Sprite* s = mask_sprite(i);
    if (!s) return false;
    if (x2 < x1) std::swap(x1, x2);
    if (y2 < y1) std::swap(y1, y2);
    if (x1 == x2 || y1 == y2) return collide_rect(i, x1, y1, x2, y2, precise);
    double l, t, r, b;
    bbox(i, l, t, r, b);
    if (x1 >= r + 1 || x2 < l || y1 >= b + 1 || y2 < t) return false;
    double cx = (x1 + x2) / 2, cy = (y1 + y2) / 2, rx = (x2 - x1) / 2, ry = (y2 - y1) / 2;
    auto inside = [&](double px, double py) {
        double dx = (px - cx) / rx, dy = (py - cy) / ry;
        return dx * dx + dy * dy <= 1;
    };
    if ((cx < l || cx > r + 1) && (cy < t || cy > b + 1)) {
        if (!inside(cx > r + 1 ? r + 1 : l, cy > b + 1 ? b + 1 : t)) return false;
    }
    if (!precise) return true;
    double ix0 = std::max(l, std::floor(x1)), iy0 = std::max(t, std::floor(y1));
    double ix1 = std::min(r, std::floor(x2)), iy1 = std::min(b, std::floor(y2));
    for (double py = iy0; py <= iy1; py++) {
        for (double px = ix0; px <= ix1; px++) {
            if (inside(px + 0.5, py + 0.5) && mask_at(i, s, px + 0.5, py + 0.5)) return true;
        }
    }
    return false;
}

bool collide_instances(Instance* a, Instance* b) {
    const Sprite* sa = mask_sprite(a);
    const Sprite* sb = mask_sprite(b);
    if (!sa || !sb) return false;
    double al, at, ar, ab, bl, bt, br, bb;
    bbox(a, al, at, ar, ab);
    bbox(b, bl, bt, br, bb);
    double x0 = std::max(al, bl), y0 = std::max(at, bt), x1 = std::min(ar, br), y1 = std::min(ab, bb);
    if (x0 > x1 || y0 > y1) return false;
    for (double y = y0; y <= y1; y++) {
        for (double x = x0; x <= x1; x++) {
            if (mask_at(a, sa, x + 0.5, y + 0.5) && mask_at(b, sb, x + 0.5, y + 0.5)) return true;
        }
    }
    return false;
}

struct PathCache {
    std::vector<double> xs, ys, sp, len;
    double total = 0;
    bool built = false;
    bool dead = false;
};

static std::vector<PathCache> g_paths;

static PathCache& path_entry(int p) {
    if (g_paths.size() < g_game->paths.size()) g_paths.resize(g_game->paths.size());
    return g_paths[p];
}

static void add_point(PathCache& c, double x, double y, double s) {
    c.xs.push_back(x);
    c.ys.push_back(y);
    c.sp.push_back(s);
}

static void curve_piece(PathCache& c, int depth, double x1, double y1, double s1, double x2, double y2, double s2, double x3, double y3, double s3) {
    if (depth == 0) return;
    double mx = (x1 + x2 + x2 + x3) / 4, my = (y1 + y2 + y2 + y3) / 4, ms = (s1 + s2 + s2 + s3) / 4;
    if ((x2 - x1) * (x2 - x1) + (y2 - y1) * (y2 - y1) > 16) {
        curve_piece(c, depth - 1, x1, y1, s1, (x2 + x1) / 2, (y2 + y1) / 2, (s2 + s1) / 2, mx, my, ms);
    }
    add_point(c, mx, my, ms);
    if ((x2 - x3) * (x2 - x3) + (y2 - y3) * (y2 - y3) > 16) {
        curve_piece(c, depth - 1, mx, my, ms, (x3 + x2) / 2, (y3 + y2) / 2, (s3 + s2) / 2, x3, y3, s3);
    }
}

static PathCache& path_cache(int p) {
    PathCache& c = path_entry(p);
    if (c.built) return c;
    c.built = true;
    c.xs.clear();
    c.ys.clear();
    c.sp.clear();
    const Path& path = g_game->paths[p];
    const std::vector<PathPoint>& pts = path.points;
    int n = (int)pts.size();
    if (n > 0 && !path.smooth) {
        for (const PathPoint& q : pts) add_point(c, q.x, q.y, q.speed);
        if (path.closed) add_point(c, pts[0].x, pts[0].y, pts[0].speed);
    } else if (n > 0) {
        if (!path.closed) add_point(c, pts[0].x, pts[0].y, pts[0].speed);
        int last = path.closed ? n - 1 : n - 3;
        for (int k = 0; k <= last; k++) {
            const PathPoint& a = pts[k % n];
            const PathPoint& b = pts[(k + 1) % n];
            const PathPoint& d = pts[(k + 2) % n];
            curve_piece(c, path.precision, (a.x + b.x) / 2.0, (a.y + b.y) / 2.0, (a.speed + b.speed) / 2.0, b.x, b.y, b.speed, (b.x + d.x) / 2.0,
                        (b.y + d.y) / 2.0, (b.speed + d.speed) / 2.0);
        }
        if (!path.closed) add_point(c, pts[n - 1].x, pts[n - 1].y, pts[n - 1].speed);
        else if (!c.xs.empty()) add_point(c, c.xs[0], c.ys[0], c.sp[0]);
    }
    c.len.assign(c.xs.size(), 0);
    for (size_t k = 1; k < c.xs.size(); k++) {
        double dx = c.xs[k] - c.xs[k - 1], dy = c.ys[k] - c.ys[k - 1];
        c.len[k] = c.len[k - 1] + std::sqrt(dx * dx + dy * dy);
    }
    c.total = c.len.empty() ? 0 : c.len.back();
    return c;
}

static void path_point(int p, double pos, double& x, double& y, double& speed) {
    PathCache& c = path_cache(p);
    size_t n = c.xs.size();
    if (n == 0) {
        x = y = speed = 0;
        return;
    }
    size_t k = 0;
    if (n > 1 && c.total != 0 && pos > 0) {
        if (pos >= 1) {
            k = n - 1;
        } else {
            double l = c.total * pos;
            while (k + 2 < n && l >= c.len[k + 1]) k++;
            double w = c.len[k + 1] - c.len[k];
            if (w != 0) {
                double u = (l - c.len[k]) / w;
                x = c.xs[k] + (c.xs[k + 1] - c.xs[k]) * u;
                y = c.ys[k] + (c.ys[k + 1] - c.ys[k]) * u;
                speed = c.sp[k] + (c.sp[k + 1] - c.sp[k]) * u;
                return;
            }
        }
    }
    x = c.xs[k];
    y = c.ys[k];
    speed = c.sp[k];
}

int path_create() {
    Path p;
    p.closed = true;
    g_game->paths.push_back(p);
    int id = (int)g_game->paths.size() - 1;
    path_entry(id) = PathCache();
    return id;
}

bool path_alive(int p) { return p >= 0 && p < (int)g_game->paths.size() && !path_entry(p).dead; }

void path_destroy(int p) {
    if (!path_alive(p)) return;
    g_game->paths[p].points.clear();
    PathCache& c = path_entry(p);
    c = PathCache();
    c.dead = true;
}

void path_changed(int p) {
    if (path_alive(p)) path_entry(p).built = false;
}

void path_sample(int p, double pos, double& x, double& y, double& speed) { path_point(p, pos, x, y, speed); }

static void reset_paths() { g_paths.clear(); }

static ResetHook g_path_reset(reset_paths);

static void path_place(Instance* i) {
    double px, py, sp;
    path_point(i->path, i->path_position, px, py, sp);
    double a = -i->path_orientation * M_PI / 180.0, c = std::cos(a), s = std::sin(a);
    px *= i->path_scale;
    py *= i->path_scale;
    double X = px * c - py * s, Y = px * s + py * c;
    i->x = i->path_xoffset + X;
    i->y = i->path_yoffset + Y;
}

void path_start(Instance* i, int path, double speed, int endaction, bool absolute) {
    if (!path_alive(path)) {
        i->path = -1;
        return;
    }
    i->path = path;
    i->path_speed = speed;
    i->path_endaction = endaction;
    i->path_position = speed < 0 ? 1 : 0;
    i->path_positionprevious = i->path_position;
    i->path_scale = 1;
    i->path_orientation = 0;
    double sx, sy, sp;
    path_point(path, i->path_position, sx, sy, sp);
    if (absolute) {
        i->path_xoffset = 0;
        i->path_yoffset = 0;
    } else {
        i->path_xoffset = i->x - sx;
        i->path_yoffset = i->y - sy;
    }
    i->path_xstart = i->x;
    i->path_ystart = i->y;
    if (absolute) path_place(i);
}

void path_end(Instance* i) {
    i->path = -1;
    i->path_speed = 0;
}

void path_step(Instance* i) {
    PathCache& c = path_cache(i->path);
    if (c.total <= 0) {
        path_end(i);
        return;
    }
    double px, py, sp;
    path_point(i->path, i->path_position, px, py, sp);
    i->path_position += i->path_speed * (sp / 100.0) / (c.total * std::max(1e-9, i->path_scale));
    bool ended = false;
    if (i->path_speed != 0 && (i->path_position >= 1 || i->path_position <= 0)) {
        ended = true;
        switch (i->path_endaction) {
            case 0:
                i->path_position = std::max(0.0, std::min(1.0, i->path_position));
                path_place(i);
                i->path = -1;
                break;
            case 1: i->path_position = i->path_position >= 1 ? i->path_position - 1 : i->path_position + 1; break;
            case 2: {
                double ex, ey, es, bx, by, bs;
                path_point(i->path, 1, ex, ey, es);
                path_point(i->path, 0, bx, by, bs);
                double sign = i->path_position >= 1 ? 1 : -1;
                i->path_xoffset += (ex - bx) * sign * i->path_scale;
                i->path_yoffset += (ey - by) * sign * i->path_scale;
                i->path_position = i->path_position >= 1 ? i->path_position - 1 : i->path_position + 1;
                break;
            }
            case 3:
                i->path_position = std::max(0.0, std::min(1.0, i->path_position));
                i->path_speed = -i->path_speed;
                break;
        }
    }
    if (i->path >= 0) path_place(i);
    i->hspeed = 0;
    i->vspeed = 0;
    i->speed = 0;
    if (ended) perform_event(i, i, EV_OTHER, 8);
}

static uint32_t g_seed = 0x12345678u;
static uint64_t g_state = 0x9E3779B97F4A7C15ull;

void random_seed(uint32_t s) {
    g_seed = s;
    g_state = 0x9E3779B97F4A7C15ull ^ ((uint64_t)s * 0xBF58476D1CE4E5B9ull);
    if (!g_state) g_state = 1;
}

uint32_t random_get_seed() { return g_seed; }

double random_real(double n) {
    g_state ^= g_state << 13;
    g_state ^= g_state >> 7;
    g_state ^= g_state << 17;
    double u = (double)(g_state >> 11) / 9007199254740992.0;
    return u * n;
}

}
