#include <algorithm>
#include <cmath>

#include <zlib.h>

#include "../core/fs.h"
#include "dialogue.h"
#include "draw.h"
#include "motion.h"
#include "natives.h"

namespace gm {

extern std::string g_save_dir;

enum Prim { PR_POINTLIST = 1, PR_LINELIST = 2, PR_LINESTRIP = 3, PR_TRIANGLELIST = 4, PR_TRIANGLESTRIP = 5, PR_TRIANGLEFAN = 6 };

struct Vert {
    double x = 0, y = 0, u = 0, v = 0;
    uint32_t color = 0xFFFFFFFFu;
};

struct VertexBuffer {
    bool alive = false;
    int format = -1;
    int elem = 0;
    bool open = false;
    std::vector<Vert> verts;
};

struct BBox {
    int sprite;
    int left, top, right, bottom;
};

static int g_prim_kind = 0;
static int g_prim_tex = -1;
static std::vector<Vert> g_prim;
static int g_format_build = 0;
static bool g_format_open = false;
static std::vector<int> g_formats;
static std::vector<VertexBuffer> g_vbuffers;
static std::vector<int> g_stages;
static std::vector<BBox> g_auto_bbox;

static double alpha() { return g_draw.alpha; }
static uint32_t with_alpha(uint32_t c, double a) { return (c & 0xFFFFFFu) | ((uint32_t)std::lround(std::clamp(a, 0.0, 1.0) * 255) << 24); }
static std::string text_of(const Value& v) { return v.is_str() ? v.str() : to_string(v); }

static int frame_arg(Frame& f, const Value& v) {
    double k = num(v);
    if (k < 0) return f.self ? (int)std::floor(f.self->image_index) : 0;
    return (int)std::floor(k);
}

static Sprite* sprite_at(const Value& v) {
    int s = inum(v);
    if (s < 0 || s >= (int)g_game->sprites.size()) return nullptr;
    return &g_game->sprites[s];
}

static Value ptr_value(int tex) { return tex < 0 ? Value(-1.0) : Value::ptr((void*)(intptr_t)tex); }
static int tex_arg(const Value& v) { return v.is_num() ? (int)v.integer() : -1; }

static Value number_array(const double* d, int n) {
    Value out = new_array_value(0);
    auto& items = array_items(out.a);
    for (int k = 0; k < n; k++) items.push_back(Value(d[k]));
    return out;
}

static bool read_array(const Value& v, double* d, int n) {
    if (!v.is_arr()) return false;
    const auto& items = array_items(v.a);
    if ((int)items.size() < n) return false;
    for (int k = 0; k < n; k++) d[k] = items[k].num();
    return true;
}

static void rotate_corners(double x, double y, double w, double h, double angle, double* px, double* py) {
    double r = angle * M_PI / 180.0, c = std::cos(r), s = std::sin(r);
    double lx[4] = {0, w, w, 0}, ly[4] = {0, 0, h, h};
    for (int k = 0; k < 4; k++) {
        px[k] = x + lx[k] * c + ly[k] * s;
        py[k] = y - lx[k] * s + ly[k] * c;
    }
}

static void submit(int tex, int kind, const std::vector<Vert>& in) {
    std::vector<gfx::Vertex> out;
    auto vx = [](const Vert& p) { return gfx::Vertex{(float)p.x, (float)p.y, (float)p.u, (float)p.v, p.color}; };
    auto line = [&](const Vert& a, const Vert& b) {
        double ax = a.x + 0.5, ay = a.y + 0.5, bx = b.x + 0.5, by = b.y + 0.5;
        double dx = bx - ax, dy = by - ay, len = std::sqrt(dx * dx + dy * dy);
        if (len < 1e-9) return;
        double nx = -dy / len * 0.5, ny = dx / len * 0.5;
        double ex[4] = {ax + nx, bx + nx, bx - nx, ax - nx}, ey[4] = {ay + ny, by + ny, by - ny, ay - ny};
        gfx::Vertex q[4] = {vx(a), vx(b), vx(b), vx(a)};
        for (int k = 0; k < 4; k++) {
            q[k].x = (float)ex[k];
            q[k].y = (float)ey[k];
        }
        out.insert(out.end(), {q[0], q[1], q[2], q[0], q[2], q[3]});
    };
    size_t n = in.size();
    switch (kind) {
        case PR_POINTLIST:
            for (const Vert& p : in) {
                gfx::Vertex a = vx(p), b = a, c = a, d = a;
                b.x += 1;
                c.x += 1;
                c.y += 1;
                d.y += 1;
                out.insert(out.end(), {a, b, c, a, c, d});
            }
            break;
        case PR_LINELIST:
            for (size_t i = 0; i + 1 < n; i += 2) line(in[i], in[i + 1]);
            break;
        case PR_LINESTRIP:
            for (size_t i = 0; i + 1 < n; i++) line(in[i], in[i + 1]);
            break;
        case PR_TRIANGLELIST:
            for (size_t i = 0; i + 2 < n; i += 3) out.insert(out.end(), {vx(in[i]), vx(in[i + 1]), vx(in[i + 2])});
            break;
        case PR_TRIANGLESTRIP:
            for (size_t i = 0; i + 2 < n; i++) out.insert(out.end(), {vx(in[i]), vx(in[i + 1]), vx(in[i + 2])});
            break;
        case PR_TRIANGLEFAN:
            for (size_t i = 1; i + 1 < n; i++) out.insert(out.end(), {vx(in[0]), vx(in[i]), vx(in[i + 1])});
            break;
        default: return;
    }
    if (!out.empty()) draw_vertices(tex, out);
}

static Value v_draw_arrow(Frame&, Value* a, int) {
    double x1 = num(a[0]), y1 = num(a[1]), x2 = num(a[2]), y2 = num(a[3]), size = num(a[4]);
    double d = std::sqrt((x2 - x1) * (x2 - x1) + (y2 - y1) * (y2 - y1));
    if (d == 0) return Value(0.0);
    size = std::min(size, d);
    double xx = size * (x2 - x1) / d, yy = size * (y2 - y1) / d;
    uint32_t c = g_draw.color;
    draw_line(x1, y1, x2, y2, 1, c, c);
    draw_triangle(x2 - xx - yy / 3, y2 - yy + xx / 3, x2, y2, x2 - xx + yy / 3, y2 - yy - xx / 3, c, c, c, false);
    return Value(0.0);
}

static uint32_t merge(uint32_t a, uint32_t b, double t) {
    uint32_t out = 0;
    for (int s = 0; s < 24; s += 8) {
        double x = (a >> s) & 255, y = (b >> s) & 255;
        out |= (uint32_t)std::clamp((int)std::lround(x + (y - x) * t), 0, 255) << s;
    }
    return out;
}

static Value v_draw_healthbar(Frame&, Value* a, int) {
    double x1 = num(a[0]), y1 = num(a[1]), x2 = num(a[2]), y2 = num(a[3]), amount = std::clamp(num(a[4]), 0.0, 100.0);
    uint32_t back = col(a[5]), lo = col(a[6]), hi = col(a[7]), mid = merge(lo, hi, 0.5);
    bool show_back = a[9].truthy(), border = a[10].truthy();
    if (show_back) {
        draw_rect(x1, y1, x2, y2, back, back, back, back, false);
        if (border) draw_rect(x1, y1, x2, y2, 0, 0, 0, 0, true);
    }
    double fr = amount / 100, bx1 = x1, by1 = y1, bx2 = x1 + fr * (x2 - x1), by2 = y2;
    switch (inum(a[8])) {
        case 1:
            bx1 = x2 - fr * (x2 - x1);
            bx2 = x2;
            break;
        case 2:
            bx2 = x2;
            by2 = y1 + fr * (y2 - y1);
            break;
        case 3:
            bx2 = x2;
            by1 = y2 - fr * (y2 - y1);
            break;
        default: break;
    }
    uint32_t c = amount > 50 ? merge(mid, hi, (amount - 50) / 50) : merge(lo, mid, amount / 50);
    draw_rect(bx1, by1, bx2, by2, c, c, c, c, false);
    if (border) draw_rect(bx1, by1, bx2, by2, 0, 0, 0, 0, true);
    return Value(0.0);
}

static Value v_draw_path(Frame&, Value* a, int) {
    int p = inum(a[0]);
    if (!path_alive(p)) return Value(0.0);
    double x0, y0, sp, xoff = 0, yoff = 0;
    path_sample(p, 0, x0, y0, sp);
    if (!a[3].truthy()) {
        xoff = (double)inum(a[1]) - x0;
        yoff = (double)inum(a[2]) - y0;
    }
    int probe = std::max(64, (int)g_game->paths[p].points.size() * 32);
    double len = 0, px = x0, py = y0;
    for (int k = 1; k <= probe; k++) {
        double x, y;
        path_sample(p, (double)k / probe, x, y, sp);
        len += std::sqrt((x - px) * (x - px) + (y - py) * (y - py));
        px = x;
        py = y;
    }
    int steps = (int)std::lround(len / 4);
    if (steps <= 0) return Value(0.0);
    uint32_t c = with_alpha(g_draw.color, alpha());
    std::vector<Vert> pts;
    for (int k = 0; k <= steps; k++) {
        double x, y;
        path_sample(p, (double)k / steps, x, y, sp);
        Vert v;
        v.x = std::trunc(xoff + x);
        v.y = std::trunc(yoff + y);
        v.color = c;
        pts.push_back(v);
    }
    submit(-1, PR_LINESTRIP, pts);
    return Value(0.0);
}

static Value v_draw_primitive_begin(Frame&, Value* a, int) {
    g_prim_kind = inum(a[0]);
    g_prim_tex = -1;
    g_prim.clear();
    return Value(0.0);
}

static Value v_draw_primitive_begin_texture(Frame&, Value* a, int) {
    g_prim_kind = inum(a[0]);
    g_prim_tex = tex_arg(a[1]);
    g_prim.clear();
    return Value(0.0);
}

static Value v_draw_primitive_end(Frame&, Value*, int) {
    submit(g_prim_tex, g_prim_kind, g_prim);
    g_prim.clear();
    g_prim_tex = -1;
    return Value(0.0);
}

static void prim_vertex(double x, double y, double u, double v, uint32_t c, double al) {
    Vert p;
    p.x = x;
    p.y = y;
    p.u = u;
    p.v = v;
    p.color = with_alpha(c, al);
    g_prim.push_back(p);
}

static Value v_draw_vertex(Frame&, Value* a, int) {
    prim_vertex(num(a[0]), num(a[1]), 0, 0, g_draw.color, alpha());
    return Value(0.0);
}

static Value v_draw_vertex_color(Frame&, Value* a, int) {
    prim_vertex(num(a[0]), num(a[1]), 0, 0, col(a[2]), num(a[3]));
    return Value(0.0);
}

static Value v_draw_vertex_texture(Frame&, Value* a, int) {
    prim_vertex(num(a[0]), num(a[1]), num(a[2]), num(a[3]), g_draw.color, alpha());
    return Value(0.0);
}

static Value v_draw_vertex_texture_color(Frame&, Value* a, int) {
    prim_vertex(num(a[0]), num(a[1]), num(a[2]), num(a[3]), col(a[4]), num(a[5]));
    return Value(0.0);
}

static void roundrect(double x1, double y1, double x2, double y2, double rx, double ry, uint32_t c1, uint32_t c2, bool outline) {
    if (x2 < x1) std::swap(x1, x2);
    if (y2 < y1) std::swap(y1, y2);
    double w = std::min(rx, x2 - x1), h = std::min(ry, y2 - y1);
    double xm = (x1 + x2) / 2, ym = (y1 + y2) / 2, hx = (x2 - x1) / 2 - w / 2, hy = (y2 - y1) / 2 - h / 2;
    int steps = std::max(4, g_draw.circle_precision), q = steps / 4;
    double cx[4] = {xm + hx, xm - hx, xm - hx, xm + hx}, cy[4] = {ym + hy, ym + hy, ym - hy, ym - hy};
    uint32_t a1 = with_alpha(c1, alpha()), a2 = with_alpha(c2, alpha());
    std::vector<Vert> ring;
    for (int arc = 0; arc < 4; arc++) {
        for (int i = arc * q; i <= (arc + 1) * q; i++) {
            double t = 2 * M_PI * i / steps;
            Vert v;
            v.x = cx[arc] + w * std::cos(t) / 2;
            v.y = cy[arc] + h * std::sin(t) / 2;
            v.color = a2;
            ring.push_back(v);
        }
    }
    ring.push_back(ring.front());
    if (outline) {
        submit(-1, PR_LINESTRIP, ring);
        return;
    }
    Vert m;
    m.x = xm;
    m.y = ym;
    m.color = a1;
    ring.insert(ring.begin(), m);
    submit(-1, PR_TRIANGLEFAN, ring);
}

static Value v_draw_roundrect_color(Frame&, Value* a, int) {
    roundrect(num(a[0]), num(a[1]), num(a[2]), num(a[3]), 10, 10, col(a[4]), col(a[5]), a[6].truthy());
    return Value(0.0);
}

static Value v_draw_roundrect_ext(Frame&, Value* a, int) {
    roundrect(num(a[0]), num(a[1]), num(a[2]), num(a[3]), num(a[4]), num(a[5]), g_draw.color, g_draw.color, a[6].truthy());
    return Value(0.0);
}

static Value v_draw_roundrect_color_ext(Frame&, Value* a, int) {
    roundrect(num(a[0]), num(a[1]), num(a[2]), num(a[3]), num(a[4]), num(a[5]), col(a[6]), col(a[7]), a[8].truthy());
    return Value(0.0);
}

static Value v_draw_sprite_general(Frame& f, Value* a, int) {
    double w = num(a[4]), h = num(a[5]), px[4], py[4];
    rotate_corners(num(a[6]), num(a[7]), w * num(a[8]), h * num(a[9]), num(a[10]), px, py);
    double al = num(a[15]);
    uint32_t c[4] = {with_alpha(col(a[11]), al), with_alpha(col(a[12]), al), with_alpha(col(a[13]), al), with_alpha(col(a[14]), al)};
    draw_sprite_quad(inum(a[0]), frame_arg(f, a[1]), num(a[2]), num(a[3]), w, h, px, py, c);
    return Value(0.0);
}

static Value v_draw_sprite_pos(Frame& f, Value* a, int) {
    Sprite* sp = sprite_at(a[0]);
    if (!sp) return Value(0.0);
    double px[4] = {num(a[2]), num(a[4]), num(a[6]), num(a[8])}, py[4] = {num(a[3]), num(a[5]), num(a[7]), num(a[9])};
    uint32_t c = with_alpha(0xFFFFFF, num(a[10]));
    uint32_t cs[4] = {c, c, c, c};
    draw_sprite_quad(inum(a[0]), frame_arg(f, a[1]), 0, 0, sp->w, sp->h, px, py, cs);
    return Value(0.0);
}

template <class F>
static void tile_over_view(double x, double y, double w, double h, F fn) {
    if (w <= 0 || h <= 0) return;
    double vx0, vy0, vx1, vy1;
    view_bounds(vx0, vy0, vx1, vy1);
    double sx = vx0 + std::fmod(x - vx0, w) - w, sy = vy0 + std::fmod(y - vy0, h) - h;
    for (double yy = sy; yy < vy1 + h; yy += h) {
        for (double xx = sx; xx < vx1 + w; xx += w) fn(xx, yy);
    }
}

static Value v_draw_sprite_tiled_ext(Frame& f, Value* a, int) {
    Sprite* sp = sprite_at(a[0]);
    if (!sp) return Value(0.0);
    int s = inum(a[0]), frame = frame_arg(f, a[1]);
    double xs = num(a[4]), ys = num(a[5]), al = num(a[7]);
    uint32_t c = col(a[6]);
    tile_over_view(num(a[2]), num(a[3]), sp->w * std::fabs(xs), sp->h * std::fabs(ys),
                   [&](double xx, double yy) { draw_sprite(s, frame, xx, yy, xs, ys, 0, c, al); });
    return Value(0.0);
}

static Value v_draw_surface_general(Frame&, Value* a, int) {
    double w = num(a[3]), h = num(a[4]), px[4], py[4];
    rotate_corners(num(a[5]), num(a[6]), w * num(a[7]), h * num(a[8]), num(a[9]), px, py);
    double al = num(a[14]);
    uint32_t c[4] = {with_alpha(col(a[10]), al), with_alpha(col(a[11]), al), with_alpha(col(a[12]), al), with_alpha(col(a[13]), al)};
    draw_surface_quad(inum(a[0]), num(a[1]), num(a[2]), w, h, px, py, c);
    return Value(0.0);
}

static Value v_draw_surface_stretched_ext(Frame&, Value* a, int) {
    int s = inum(a[0]);
    double w = surface_width(s), h = surface_height(s);
    if (w <= 0 || h <= 0) return Value(0.0);
    draw_surface(s, num(a[1]), num(a[2]), num(a[3]) / w, num(a[4]) / h, 0, col(a[5]), num(a[6]));
    return Value(0.0);
}

static void surface_tiled(int s, double x, double y, double xs, double ys, uint32_t c, double al) {
    if (!surface_exists(s)) return;
    tile_over_view(x, y, surface_width(s) * std::fabs(xs), surface_height(s) * std::fabs(ys),
                   [&](double xx, double yy) { draw_surface(s, xx, yy, xs, ys, 0, c, al); });
}

static Value v_draw_surface_tiled(Frame&, Value* a, int) {
    surface_tiled(inum(a[0]), num(a[1]), num(a[2]), 1, 1, 0xFFFFFF, alpha());
    return Value(0.0);
}

static Value v_draw_surface_tiled_ext(Frame&, Value* a, int) {
    surface_tiled(inum(a[0]), num(a[1]), num(a[2]), num(a[3]), num(a[4]), col(a[5]), num(a[6]));
    return Value(0.0);
}

static Value v_draw_text_ext_transformed_color(Frame& f, Value* a, int) {
    std::string text = text_of(a[2]);
    dialogue_text(f, num(a[0]), num(a[1]), text);
    draw_text(num(a[0]), num(a[1]), text, num(a[3]), num(a[4]), num(a[5]), num(a[6]), num(a[7]), col(a[8]), col(a[9]), col(a[10]), col(a[11]),
              num(a[12]));
    return Value(0.0);
}

static Value v_draw_get_font(Frame&, Value*, int) { return Value((double)g_draw.font); }
static Value v_draw_get_halign(Frame&, Value*, int) { return Value((double)g_draw.halign); }
static Value v_draw_get_valign(Frame&, Value*, int) { return Value((double)g_draw.valign); }

static Value v_gpu_get_alphatestenable(Frame&, Value*, int) { return Value(g_draw.alpha_test); }
static Value v_gpu_get_blendenable(Frame&, Value*, int) { return Value(g_draw.blend_on); }
static Value v_gpu_get_texrepeat(Frame&, Value*, int) { return Value(g_draw.repeat); }

static Value v_gpu_get_blendmode(Frame&, Value*, int) {
    if (g_draw.sep_alpha && g_draw.blend != g_draw.blend_alpha) return Value(-1.0);
    if (g_draw.blend == gfx::NORMAL) return Value(0.0);
    if (g_draw.blend == gfx::ADD) return Value(1.0);
    if (g_draw.blend == gfx::MAX) return Value(2.0);
    if (g_draw.blend == gfx::SUBTRACT) return Value(3.0);
    return Value(-1.0);
}

static Value v_gpu_get_blendmode_ext(Frame&, Value*, int) {
    double d[2] = {(double)g_draw.blend.src, (double)g_draw.blend.dst};
    return number_array(d, 2);
}

static Value v_gpu_get_colorwriteenable(Frame&, Value*, int) {
    Value out = new_array_value(0);
    auto& items = array_items(out.a);
    for (bool w : g_draw.write) items.push_back(Value(w));
    return out;
}

static Value v_gpu_set_alphatestenable(Frame&, Value* a, int) {
    g_draw.alpha_test = a[0].truthy();
    return Value(0.0);
}

static Value v_gpu_set_alphatestref(Frame&, Value* a, int) {
    g_draw.alpha_ref = std::clamp(inum(a[0]), 0, 255);
    return Value(0.0);
}

static Value v_gpu_set_blendenable(Frame&, Value* a, int) {
    g_draw.blend_on = a[0].truthy();
    return Value(0.0);
}

static Value v_gpu_set_blendmode(Frame&, Value* a, int) {
    switch (inum(a[0])) {
        case 1: g_draw.blend = gfx::ADD; break;
        case 2: g_draw.blend = gfx::MAX; break;
        case 3: g_draw.blend = gfx::SUBTRACT; break;
        default: g_draw.blend = gfx::NORMAL; break;
    }
    g_draw.sep_alpha = false;
    g_draw.blend_alpha = g_draw.blend;
    return Value(0.0);
}

static uint8_t factor(const Value& v) { return (uint8_t)std::clamp(inum(v), (int)gfx::F_ZERO, (int)gfx::F_SRC_ALPHA_SAT); }

static Value v_gpu_set_blendmode_ext(Frame&, Value* a, int argc) {
    double d[2];
    if (argc == 1 && read_array(a[0], d, 2)) {
        g_draw.blend = gfx::Blend{factor(Value(d[0])), factor(Value(d[1]))};
    } else {
        g_draw.blend = gfx::Blend{factor(a[0]), factor(a[1])};
    }
    g_draw.sep_alpha = false;
    g_draw.blend_alpha = g_draw.blend;
    return Value(0.0);
}

static Value v_gpu_set_blendmode_ext_sepalpha(Frame&, Value* a, int argc) {
    double d[4];
    if (argc == 1 && read_array(a[0], d, 4)) {
        for (int k = 0; k < 4; k++) d[k] = factor(Value(d[k]));
    } else {
        for (int k = 0; k < 4; k++) d[k] = factor(a[k]);
    }
    g_draw.blend = gfx::Blend{(uint8_t)d[0], (uint8_t)d[1]};
    g_draw.blend_alpha = gfx::Blend{(uint8_t)d[2], (uint8_t)d[3]};
    g_draw.sep_alpha = g_draw.blend != g_draw.blend_alpha;
    return Value(0.0);
}

static Value v_gpu_set_colorwriteenable(Frame&, Value* a, int argc) {
    double d[4];
    if (argc == 1 && read_array(a[0], d, 4)) {
        for (int k = 0; k < 4; k++) g_draw.write[k] = d[k] > 0.5;
    } else {
        for (int k = 0; k < 4; k++) g_draw.write[k] = a[k].truthy();
    }
    apply_write_mask();
    return Value(0.0);
}

static Value v_gpu_set_fog(Frame&, Value* a, int argc) {
    double d[4];
    if (argc == 1 && read_array(a[0], d, 4)) {
        g_draw.fog = d[0] > 0.5;
        g_draw.fog_color = (uint32_t)(int64_t)d[1] & 0xFFFFFFu;
        g_draw.fog_start = d[2];
        g_draw.fog_end = d[3];
    } else {
        g_draw.fog = a[0].truthy();
        g_draw.fog_color = col(a[1]);
        g_draw.fog_start = num(a[2]);
        g_draw.fog_end = num(a[3]);
    }
    return Value(0.0);
}

static Value v_gpu_set_texfilter(Frame&, Value* a, int) {
    g_draw.smooth = a[0].truthy();
    return Value(0.0);
}

static Value v_gpu_set_texrepeat(Frame&, Value* a, int) {
    g_draw.repeat = a[0].truthy();
    return Value(0.0);
}

static Value v_surface_copy(Frame&, Value* a, int) {
    int src = inum(a[3]);
    surface_copy_rect(inum(a[0]), inum(a[1]), inum(a[2]), src, 0, 0, surface_width(src), surface_height(src));
    return Value(0.0);
}

static Value v_surface_copy_part(Frame&, Value* a, int) {
    surface_copy_rect(inum(a[0]), inum(a[1]), inum(a[2]), inum(a[3]), inum(a[4]), inum(a[5]), inum(a[6]), inum(a[7]));
    return Value(0.0);
}

static Value v_surface_depth_disable(Frame&, Value*, int) { return Value(0.0); }
static Value v_surface_get_target(Frame&, Value*, int) { return Value((double)surface_current()); }
static Value v_surface_get_texture(Frame&, Value* a, int) { return ptr_value(surface_texture(inum(a[0]))); }

static Value v_surface_getpixel(Frame&, Value* a, int) {
    std::vector<uint32_t> px;
    if (!surface_read(inum(a[0]), inum(a[1]), inum(a[2]), 1, 1, px)) return Value(0.0);
    return Value((double)(px[0] & 0xFFFFFFu));
}

static Value v_surface_getpixel_ext(Frame&, Value* a, int) {
    std::vector<uint32_t> px;
    if (!surface_read(inum(a[0]), inum(a[1]), inum(a[2]), 1, 1, px)) return Value(0.0);
    return Value((double)px[0]);
}

static Value v_surface_resize(Frame&, Value* a, int) {
    int s = inum(a[0]), w = std::max(1, inum(a[1])), h = std::max(1, inum(a[2]));
    if (s == application_surface_id()) {
        R->app_w = w;
        R->app_h = h;
        update_port_extents();
    }
    return Value(surface_resize(s, w, h));
}

static void put32(std::vector<uint8_t>& o, uint32_t v) {
    for (int s = 24; s >= 0; s -= 8) o.push_back((uint8_t)(v >> s));
}

static void png_chunk(std::vector<uint8_t>& o, const char* type, const uint8_t* data, size_t n) {
    put32(o, (uint32_t)n);
    size_t at = o.size();
    o.insert(o.end(), type, type + 4);
    o.insert(o.end(), data, data + n);
    put32(o, (uint32_t)crc32(0, &o[at], (uInt)(n + 4)));
}

static bool save_png(const std::string& name, const std::vector<uint32_t>& px, int w, int h) {
    std::vector<uint8_t> raw;
    raw.reserve((size_t)(w * 4 + 1) * h);
    for (int y = 0; y < h; y++) {
        raw.push_back(0);
        for (int x = 0; x < w; x++) {
            uint32_t c = px[(size_t)y * w + x];
            raw.insert(raw.end(), {(uint8_t)c, (uint8_t)(c >> 8), (uint8_t)(c >> 16), (uint8_t)(c >> 24)});
        }
    }
    uLongf zlen = compressBound((uLong)raw.size());
    std::vector<uint8_t> z(zlen);
    if (compress2(z.data(), &zlen, raw.data(), (uLong)raw.size(), 6) != Z_OK) return false;
    static const uint8_t sig[8] = {137, 80, 78, 71, 13, 10, 26, 10};
    std::vector<uint8_t> out(sig, sig + 8), head;
    put32(head, (uint32_t)w);
    put32(head, (uint32_t)h);
    head.insert(head.end(), {8, 6, 0, 0, 0});
    png_chunk(out, "IHDR", head.data(), head.size());
    png_chunk(out, "IDAT", z.data(), zlen);
    png_chunk(out, "IEND", nullptr, 0);
    std::string n = name;
    std::replace(n.begin(), n.end(), '\\', '/');
    size_t slash = n.find_last_of('/');
    if (slash != std::string::npos) n = n.substr(slash + 1);
    return fs::write_save(g_save_dir.empty() ? n : g_save_dir + "/" + n, out.data(), out.size());
}

static int screen_source() { return R->app_surface && surface_texture(application_surface_id()) >= 0 ? application_surface_id() : -1; }

static Value v_surface_save(Frame&, Value* a, int) {
    int s = inum(a[0]), w = surface_width(s), h = surface_height(s);
    std::vector<uint32_t> px;
    if (w <= 0 || h <= 0 || !surface_read(s, 0, 0, w, h, px)) return Value(false);
    return Value(save_png(text_of(a[1]), px, w, h));
}

static Value v_screen_save(Frame&, Value* a, int) {
    int s = screen_source(), w = s < 0 ? g_game->window_w : surface_width(s), h = s < 0 ? g_game->window_h : surface_height(s);
    std::vector<uint32_t> px;
    if (!surface_read(s, 0, 0, w, h, px)) return Value(false);
    for (uint32_t& c : px) c |= 0xFF000000u;
    return Value(save_png(text_of(a[0]), px, w, h));
}

static Value v_screen_save_part(Frame&, Value* a, int) {
    int x = inum(a[1]), y = inum(a[2]), w = inum(a[3]), h = inum(a[4]);
    std::vector<uint32_t> px;
    if (!surface_read(screen_source(), x, y, w, h, px)) return Value(false);
    for (uint32_t& c : px) c |= 0xFF000000u;
    return Value(save_png(text_of(a[0]), px, w, h));
}

static Value v_texture_get_texel_width(Frame&, Value* a, int) {
    double w, h;
    return Value(texture_size(tex_arg(a[0]), w, h) ? 1 / w : 0.0);
}

static Value v_texture_get_texel_height(Frame&, Value* a, int) {
    double w, h;
    return Value(texture_size(tex_arg(a[0]), w, h) ? 1 / h : 0.0);
}

static Value v_texture_get_uvs(Frame&, Value* a, int) {
    double w, h, d[8] = {0, 0, 1, 1, 0, 0, 1, 1};
    if (!texture_size(tex_arg(a[0]), w, h)) std::fill(d, d + 8, 0.0);
    return number_array(d, 8);
}

static const TextureGroup* group_named(const Value& v) {
    if (!v.is_str()) return nullptr;
    for (const TextureGroup& g : g_game->texture_groups) {
        if (g.name == v.str()) return &g;
    }
    return nullptr;
}

static Value v_texture_is_ready(Frame&, Value* a, int) {
    if (a[0].is_str()) {
        const TextureGroup* g = group_named(a[0]);
        if (!g) return Value(false);
        for (int p : g->pages) {
            if (!texture_ready(page_texture(p))) return Value(false);
        }
        return Value(true);
    }
    return Value(texture_ready(tex_arg(a[0])));
}

static Value v_texture_prefetch(Frame&, Value* a, int) {
    if (a[0].is_str()) {
        const TextureGroup* g = group_named(a[0]);
        if (!g) return Value(-1.0);
        for (int p : g->pages) texture_fetch(page_texture(p));
        return Value(0.0);
    }
    texture_fetch(tex_arg(a[0]));
    return Value(0.0);
}

static Value v_texture_set_stage(Frame&, Value* a, int) {
    int stage = inum(a[0]);
    if (stage < 0 || stage > 31) return Value(0.0);
    if ((int)g_stages.size() <= stage) g_stages.resize(stage + 1, -1);
    g_stages[stage] = tex_arg(a[1]);
    return Value(0.0);
}

int texture_stage(int stage) { return stage >= 0 && stage < (int)g_stages.size() ? g_stages[stage] : -1; }

static Value v_texturegroup_get_textures(Frame&, Value* a, int) {
    Value out = new_array_value(0);
    auto& items = array_items(out.a);
    if (const TextureGroup* g = group_named(a[0])) {
        for (int p : g->pages) items.push_back(ptr_value(page_texture(p)));
    }
    return out;
}

static Value v_sprite_get_texture(Frame& f, Value* a, int) { return ptr_value(sprite_texture(inum(a[0]), frame_arg(f, a[1]))); }

static Value v_sprite_get_uvs(Frame& f, Value* a, int) {
    double d[8];
    if (!sprite_uvs(inum(a[0]), frame_arg(f, a[1]), d)) return Value(-1.0);
    return number_array(d, 8);
}

static Value call_native(const char* name, std::initializer_list<Value> args) {
    const Native* n = find_native(name);
    if (!n) return Value();
    std::vector<Value> v(args);
    Frame f{&R->global_self, &R->global_self, nullptr, v.data(), (int)v.size(), -1, 0};
    return n->fn(f, v.data(), (int)v.size());
}

static Value v_buffer_get_surface(Frame&, Value* a, int) {
    int s = inum(a[1]), w = surface_width(s), h = surface_height(s);
    std::vector<uint32_t> px;
    if (w <= 0 || h <= 0 || !surface_read(s, 0, 0, w, h, px)) return Value(false);
    std::string bytes((size_t)w * h * 4, '\0');
    for (size_t k = 0; k < px.size(); k++) {
        for (int c = 0; c < 4; c++) bytes[k * 4 + c] = (char)(px[k] >> (c * 8));
    }
    Value pos = call_native("buffer_tell", {a[0]});
    call_native("buffer_seek", {a[0], Value(0.0), Value(num(a[2]))});
    Value r = call_native("buffer_write", {a[0], Value(13.0), Value(bytes)});
    call_native("buffer_seek", {a[0], Value(0.0), pos});
    return Value(r.num() == 0);
}

static Value v_buffer_set_surface(Frame&, Value* a, int) {
    int s = inum(a[1]), w = surface_width(s), h = surface_height(s);
    if (w <= 0 || h <= 0) return Value(false);
    std::vector<uint32_t> px((size_t)w * h);
    Value pos = call_native("buffer_tell", {a[0]});
    call_native("buffer_seek", {a[0], Value(0.0), Value(num(a[2]))});
    for (uint32_t& c : px) c = (uint32_t)(int64_t)call_native("buffer_read", {a[0], Value(5.0)}).num();
    call_native("buffer_seek", {a[0], Value(0.0), pos});
    return Value(surface_write(s, px.data()));
}

static Value v_font_add_sprite_ext(Frame&, Value* a, int) { return Value((double)font_from_sprite(inum(a[0]), text_of(a[1]), a[2].truthy(), inum(a[3]))); }

static Value v_sprite_add(Frame&, Value* a, int) {
    Sprite sp;
    sp.name = "__newsprite" + std::to_string(g_game->sprites.size());
    g_game->sprites.push_back(sp);
    int id = (int)g_game->sprites.size() - 1;
    if (sprite_replace_file(id, text_of(a[0]), inum(a[1]), a[2].truthy(), a[3].truthy(), inum(a[4]), inum(a[5]))) return Value((double)id);
    g_game->sprites.pop_back();
    return Value(-1.0);
}

static Value v_sprite_duplicate(Frame&, Value* a, int) {
    Sprite* sp = sprite_at(a[0]);
    if (!sp) return Value(-1.0);
    Sprite copy = *sp;
    copy.owned.clear();
    copy.dynamic = true;
    g_game->sprites.push_back(copy);
    return Value((double)g_game->sprites.size() - 1);
}

static Value v_sprite_set_offset(Frame&, Value* a, int) {
    if (Sprite* sp = sprite_at(a[0])) {
        sp->ox = inum(a[1]);
        sp->oy = inum(a[2]);
    }
    return Value(0.0);
}

static void keep_auto_bbox(int s, const Sprite& sp) {
    for (const BBox& b : g_auto_bbox) {
        if (b.sprite == s) return;
    }
    g_auto_bbox.push_back({s, sp.left, sp.top, sp.right, sp.bottom});
}

static Value v_sprite_set_bbox(Frame&, Value* a, int) {
    Sprite* sp = sprite_at(a[0]);
    if (!sp) return Value(0.0);
    keep_auto_bbox(inum(a[0]), *sp);
    sp->bbox_mode = 2;
    sp->left = inum(a[1]);
    sp->top = inum(a[2]);
    sp->right = inum(a[3]);
    sp->bottom = inum(a[4]);
    return Value(0.0);
}

static Value v_sprite_set_bbox_mode(Frame&, Value* a, int) {
    Sprite* sp = sprite_at(a[0]);
    if (!sp) return Value(0.0);
    int s = inum(a[0]), mode = inum(a[1]);
    keep_auto_bbox(s, *sp);
    if (mode == 0) {
        for (const BBox& b : g_auto_bbox) {
            if (b.sprite != s) continue;
            sp->left = b.left;
            sp->top = b.top;
            sp->right = b.right;
            sp->bottom = b.bottom;
        }
    } else if (mode == 1) {
        sp->left = 0;
        sp->top = 0;
        sp->right = sp->w - 1;
        sp->bottom = sp->h - 1;
    }
    sp->bbox_mode = mode;
    return Value(0.0);
}

static Value v_sprite_get_bbox_left(Frame&, Value* a, int) {
    Sprite* sp = sprite_at(a[0]);
    return Value(sp ? (double)sp->left : -1.0);
}

static Value v_sprite_get_bbox_right(Frame&, Value* a, int) {
    Sprite* sp = sprite_at(a[0]);
    return Value(sp ? (double)sp->right : -1.0);
}

static Value v_sprite_get_bbox_top(Frame&, Value* a, int) {
    Sprite* sp = sprite_at(a[0]);
    return Value(sp ? (double)sp->top : -1.0);
}

static Value v_sprite_get_bbox_bottom(Frame&, Value* a, int) {
    Sprite* sp = sprite_at(a[0]);
    return Value(sp ? (double)sp->bottom : -1.0);
}

static void field(Instance* s, const char* name, const Value& v) { s->vars.get(var_id(name)) = v; }

static Value v_sprite_get_info(Frame&, Value* a, int) {
    Sprite* sp = sprite_at(a[0]);
    if (!sp) return Value();
    int id = inum(a[0]);
    Instance* s = new_struct();
    Value out = Value::structure(s);
    field(s, "width", Value((double)sp->w));
    field(s, "height", Value((double)sp->h));
    field(s, "xoffset", Value((double)sp->ox));
    field(s, "yoffset", Value((double)sp->oy));
    field(s, "smooth", Value(sp->smooth));
    field(s, "type", Value(0.0));
    field(s, "bbox_left", Value((double)sp->left));
    field(s, "bbox_right", Value((double)sp->right));
    field(s, "bbox_top", Value((double)sp->top));
    field(s, "bbox_bottom", Value((double)sp->bottom));
    field(s, "name", Value(sp->name));
    field(s, "num_subimages", Value((double)sp->frames.size()));
    field(s, "use_mask", Value(sp->mask_count > 0));
    field(s, "num_masks", Value((double)sp->mask_count));
    field(s, "nineslice", Value());
    field(s, "messages", new_array_value(0));
    field(s, "frame_info", new_array_value(0));
    field(s, "frame_speed", Value((double)sp->speed));
    field(s, "frame_type", Value((double)sp->speed_type));
    Value frames = new_array_value(0);
    auto& items = array_items(frames.a);
    for (size_t k = 0; k < sp->frames.size(); k++) {
        int f = sp->frames[k];
        if (f < 0 || f >= (int)g_game->items.size()) continue;
        const TexItem& it = g_game->items[f];
        Instance* fr = new_struct();
        Value fv = Value::structure(fr);
        field(fr, "x", Value((double)it.sx));
        field(fr, "y", Value((double)it.sy));
        field(fr, "w", Value((double)it.sw));
        field(fr, "h", Value((double)it.sh));
        field(fr, "texture", ptr_value(sprite_texture(id, (int)k)));
        field(fr, "original_width", Value((double)it.bw));
        field(fr, "original_height", Value((double)it.bh));
        field(fr, "crop_width", Value((double)it.tw));
        field(fr, "crop_height", Value((double)it.th));
        field(fr, "x_offset", Value((double)it.tx));
        field(fr, "y_offset", Value((double)it.ty));
        items.push_back(fv);
    }
    field(s, "frames", frames);
    return out;
}

static Value v_sprite_get_speed_type(Frame&, Value* a, int) {
    Sprite* sp = sprite_at(a[0]);
    return Value(sp ? (double)sp->speed_type : -1.0);
}

static Value v_object_get_sprite(Frame&, Value* a, int) {
    int o = inum(a[0]);
    if (o < 0 || o >= (int)g_game->objects.size()) return Value(-1.0);
    return Value((double)g_game->objects[o].sprite);
}

static Value matrix_value(const double* m) { return number_array(m, 16); }

static void identity(double* m) {
    for (int k = 0; k < 16; k++) m[k] = k % 5 == 0 ? 1 : 0;
}

static Value v_matrix_build_identity(Frame&, Value*, int) {
    double m[16];
    identity(m);
    return matrix_value(m);
}

static void normalize(double* v) {
    double l = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    if (l == 0) return;
    for (int k = 0; k < 3; k++) v[k] /= l;
}

static void cross(const double* a, const double* b, double* o) {
    o[0] = a[1] * b[2] - a[2] * b[1];
    o[1] = a[2] * b[0] - a[0] * b[2];
    o[2] = a[0] * b[1] - a[1] * b[0];
}

static Value v_matrix_build_lookat(Frame&, Value* a, int) {
    double from[3] = {num(a[0]), num(a[1]), num(a[2])}, up[3] = {num(a[6]), num(a[7]), num(a[8])};
    double look[3] = {num(a[3]) - from[0], num(a[4]) - from[1], num(a[5]) - from[2]}, right[3], up2[3];
    normalize(look);
    normalize(up);
    cross(up, look, right);
    normalize(right);
    cross(look, right, up2);
    normalize(up2);
    double m[16];
    for (int k = 0; k < 3; k++) {
        m[k * 4] = right[k];
        m[k * 4 + 1] = up2[k];
        m[k * 4 + 2] = look[k];
        m[k * 4 + 3] = 0;
    }
    auto dot = [&](const double* v) { return from[0] * v[0] + from[1] * v[1] + from[2] * v[2]; };
    m[12] = -dot(right);
    m[13] = -dot(up2);
    m[14] = -dot(look);
    m[15] = 1;
    return matrix_value(m);
}

static Value v_matrix_build_projection_ortho(Frame&, Value* a, int) {
    double w = num(a[0]), h = num(a[1]), zn = num(a[2]), zf = num(a[3]), m[16];
    identity(m);
    if (w != 0 && h != 0 && zn != zf) {
        m[0] = 2 / w;
        m[5] = 2 / h;
        m[10] = 1 / (zf - zn);
        m[14] = zn / (zn - zf);
    }
    return matrix_value(m);
}

static Value perspective(double xs, double ys, double zn, double zf) {
    double m[16];
    identity(m);
    if (zn == zf) return matrix_value(m);
    std::fill(m, m + 16, 0.0);
    m[0] = xs;
    m[5] = ys;
    m[10] = zf / (zf - zn);
    m[11] = 1;
    m[14] = -zn * zf / (zf - zn);
    return matrix_value(m);
}

static Value v_matrix_build_projection_perspective(Frame&, Value* a, int) {
    double w = num(a[0]), h = num(a[1]), zn = num(a[2]), zf = num(a[3]);
    if (w == 0 || h == 0) return perspective(1, 1, 0, 0);
    return perspective(2 * zn / w, 2 * zn / h, zn, zf);
}

static Value v_matrix_build_projection_perspective_fov(Frame&, Value* a, int) {
    double fov = num(a[0]), aspect = num(a[1]), zn = num(a[2]), zf = num(a[3]);
    if (fov == 0 || aspect == 0) return perspective(1, 1, 0, 0);
    double ys = 1 / std::tan(fov * M_PI / 360.0);
    return perspective(ys / aspect, ys, zn, zf);
}

static Value v_matrix_get(Frame&, Value* a, int) {
    int k = inum(a[0]);
    if (k < MAT_VIEW || k > MAT_WORLD) return Value();
    double m[16];
    matrix_read(k, m);
    return matrix_value(m);
}

static Value v_matrix_set(Frame&, Value* a, int) {
    int k = inum(a[0]);
    double m[16];
    if (k >= MAT_VIEW && k <= MAT_WORLD && read_array(a[1], m, 16)) matrix_write(k, m);
    return Value(0.0);
}

static Value v_matrix_multiply(Frame&, Value* a, int) {
    double x[16], y[16], m[16];
    if (!read_array(a[0], x, 16) || !read_array(a[1], y, 16)) return Value();
    for (int r = 0; r < 4; r++) {
        for (int c = 0; c < 4; c++) {
            double s = 0;
            for (int k = 0; k < 4; k++) s += x[r * 4 + k] * y[k * 4 + c];
            m[r * 4 + c] = s;
        }
    }
    return matrix_value(m);
}

static Value v_vertex_format_begin(Frame&, Value*, int) {
    g_format_build = 0;
    g_format_open = true;
    return Value(0.0);
}

static Value v_vertex_format_add(Frame&, Value*, int) {
    if (g_format_open) g_format_build++;
    return Value(0.0);
}

static Value v_vertex_format_end(Frame&, Value*, int) {
    if (!g_format_open || g_format_build == 0) return Value(-1.0);
    g_format_open = false;
    g_formats.push_back(g_format_build);
    return Value((double)g_formats.size() - 1);
}

static VertexBuffer* vbuf(const Value& v) {
    int id = inum(v);
    if (id < 0 || id >= (int)g_vbuffers.size() || !g_vbuffers[id].alive) return nullptr;
    return &g_vbuffers[id];
}

static Value v_vertex_create_buffer(Frame&, Value*, int) {
    for (size_t i = 0; i < g_vbuffers.size(); i++) {
        if (!g_vbuffers[i].alive) {
            g_vbuffers[i] = VertexBuffer();
            g_vbuffers[i].alive = true;
            return Value((double)i);
        }
    }
    g_vbuffers.emplace_back();
    g_vbuffers.back().alive = true;
    return Value((double)g_vbuffers.size() - 1);
}

static Value v_vertex_delete_buffer(Frame&, Value* a, int) {
    if (VertexBuffer* b = vbuf(a[0])) *b = VertexBuffer();
    return Value(0.0);
}

static Value v_vertex_begin(Frame&, Value* a, int) {
    VertexBuffer* b = vbuf(a[0]);
    int fmt = inum(a[1]);
    if (!b || fmt < 0 || fmt >= (int)g_formats.size()) return Value(0.0);
    b->format = fmt;
    b->elem = 0;
    b->open = true;
    b->verts.clear();
    return Value(0.0);
}

static Value v_vertex_end(Frame&, Value* a, int) {
    if (VertexBuffer* b = vbuf(a[0])) b->open = false;
    return Value(0.0);
}

static Vert* vertex_slot(const Value& v) {
    VertexBuffer* b = vbuf(v);
    if (!b || !b->open) return nullptr;
    if (b->elem == 0) b->verts.emplace_back();
    b->elem = (b->elem + 1) % g_formats[b->format];
    return &b->verts.back();
}

static Value v_vertex_position(Frame&, Value* a, int) {
    if (Vert* p = vertex_slot(a[0])) {
        p->x = num(a[1]);
        p->y = num(a[2]);
    }
    return Value(0.0);
}

static Value v_vertex_colour(Frame&, Value* a, int) {
    if (Vert* p = vertex_slot(a[0])) p->color = with_alpha(col(a[1]), num(a[2]));
    return Value(0.0);
}

static Value v_vertex_texcoord(Frame&, Value* a, int) {
    if (Vert* p = vertex_slot(a[0])) {
        p->u = num(a[1]);
        p->v = num(a[2]);
    }
    return Value(0.0);
}

static Value v_vertex_normal(Frame&, Value* a, int) {
    vertex_slot(a[0]);
    return Value(0.0);
}

static Value v_vertex_submit(Frame&, Value* a, int) {
    VertexBuffer* b = vbuf(a[0]);
    if (!b || b->open) return Value(0.0);
    submit(tex_arg(a[2]), inum(a[1]), b->verts);
    return Value(0.0);
}

static void reset_gfx() {
    g_prim.clear();
    g_prim_kind = 0;
    g_prim_tex = -1;
    g_format_build = 0;
    g_format_open = false;
    g_formats.clear();
    g_vbuffers.clear();
    g_stages.clear();
    g_auto_bbox.clear();
}

static ResetHook g_reset(reset_gfx);

static void add_gfx(std::vector<Native>& out) {
    static const Native table[] = {
        {"draw_arrow", v_draw_arrow},
        {"draw_healthbar", v_draw_healthbar},
        {"draw_path", v_draw_path},
        {"draw_primitive_begin", v_draw_primitive_begin},
        {"draw_primitive_begin_texture", v_draw_primitive_begin_texture},
        {"draw_primitive_end", v_draw_primitive_end},
        {"draw_vertex", v_draw_vertex},
        {"draw_vertex_color", v_draw_vertex_color},
        {"draw_vertex_colour", v_draw_vertex_color},
        {"draw_vertex_texture", v_draw_vertex_texture},
        {"draw_vertex_texture_color", v_draw_vertex_texture_color},
        {"draw_vertex_texture_colour", v_draw_vertex_texture_color},
        {"draw_roundrect_color", v_draw_roundrect_color},
        {"draw_roundrect_colour", v_draw_roundrect_color},
        {"draw_roundrect_ext", v_draw_roundrect_ext},
        {"draw_roundrect_color_ext", v_draw_roundrect_color_ext},
        {"draw_roundrect_colour_ext", v_draw_roundrect_color_ext},
        {"draw_sprite_general", v_draw_sprite_general},
        {"draw_sprite_pos", v_draw_sprite_pos},
        {"draw_sprite_tiled_ext", v_draw_sprite_tiled_ext},
        {"draw_surface_general", v_draw_surface_general},
        {"draw_surface_stretched_ext", v_draw_surface_stretched_ext},
        {"draw_surface_tiled", v_draw_surface_tiled},
        {"draw_surface_tiled_ext", v_draw_surface_tiled_ext},
        {"draw_text_ext_transformed_color", v_draw_text_ext_transformed_color},
        {"draw_text_ext_transformed_colour", v_draw_text_ext_transformed_color},
        {"draw_get_font", v_draw_get_font},
        {"draw_get_halign", v_draw_get_halign},
        {"draw_get_valign", v_draw_get_valign},
        {"gpu_get_alphatestenable", v_gpu_get_alphatestenable},
        {"gpu_get_blendenable", v_gpu_get_blendenable},
        {"gpu_get_blendmode", v_gpu_get_blendmode},
        {"gpu_get_blendmode_ext", v_gpu_get_blendmode_ext},
        {"gpu_get_colorwriteenable", v_gpu_get_colorwriteenable},
        {"gpu_get_colourwriteenable", v_gpu_get_colorwriteenable},
        {"gpu_get_texrepeat", v_gpu_get_texrepeat},
        {"gpu_get_tex_repeat", v_gpu_get_texrepeat},
        {"gpu_set_alphatestenable", v_gpu_set_alphatestenable},
        {"gpu_set_alphatestref", v_gpu_set_alphatestref},
        {"gpu_set_blendenable", v_gpu_set_blendenable},
        {"gpu_set_blendmode", v_gpu_set_blendmode},
        {"gpu_set_blendmode_ext", v_gpu_set_blendmode_ext},
        {"gpu_set_blendmode_ext_sepalpha", v_gpu_set_blendmode_ext_sepalpha},
        {"gpu_set_colorwriteenable", v_gpu_set_colorwriteenable},
        {"gpu_set_colourwriteenable", v_gpu_set_colorwriteenable},
        {"gpu_set_fog", v_gpu_set_fog},
        {"gpu_set_tex_filter", v_gpu_set_texfilter},
        {"gpu_set_texfilter", v_gpu_set_texfilter},
        {"gpu_set_tex_repeat", v_gpu_set_texrepeat},
        {"gpu_set_texrepeat", v_gpu_set_texrepeat},
        {"surface_copy", v_surface_copy},
        {"surface_copy_part", v_surface_copy_part},
        {"surface_depth_disable", v_surface_depth_disable},
        {"surface_get_target", v_surface_get_target},
        {"surface_get_texture", v_surface_get_texture},
        {"surface_getpixel", v_surface_getpixel},
        {"surface_getpixel_ext", v_surface_getpixel_ext},
        {"surface_resize", v_surface_resize},
        {"surface_save", v_surface_save},
        {"screen_save", v_screen_save},
        {"screen_save_part", v_screen_save_part},
        {"texture_get_texel_width", v_texture_get_texel_width},
        {"texture_get_texel_height", v_texture_get_texel_height},
        {"texture_get_uvs", v_texture_get_uvs},
        {"texture_is_ready", v_texture_is_ready},
        {"texture_prefetch", v_texture_prefetch},
        {"texture_set_stage", v_texture_set_stage},
        {"texturegroup_get_textures", v_texturegroup_get_textures},
        {"sprite_get_texture", v_sprite_get_texture},
        {"sprite_get_uvs", v_sprite_get_uvs},
        {"buffer_get_surface", v_buffer_get_surface},
        {"buffer_set_surface", v_buffer_set_surface},
        {"font_add_sprite_ext", v_font_add_sprite_ext},
        {"sprite_add", v_sprite_add},
        {"sprite_duplicate", v_sprite_duplicate},
        {"sprite_set_offset", v_sprite_set_offset},
        {"sprite_set_bbox", v_sprite_set_bbox},
        {"sprite_set_bbox_mode", v_sprite_set_bbox_mode},
        {"sprite_get_bbox_left", v_sprite_get_bbox_left},
        {"sprite_get_bbox_right", v_sprite_get_bbox_right},
        {"sprite_get_bbox_top", v_sprite_get_bbox_top},
        {"sprite_get_bbox_bottom", v_sprite_get_bbox_bottom},
        {"sprite_get_info", v_sprite_get_info},
        {"sprite_get_speed_type", v_sprite_get_speed_type},
        {"object_get_sprite", v_object_get_sprite},
        {"matrix_build_identity", v_matrix_build_identity},
        {"matrix_build_lookat", v_matrix_build_lookat},
        {"matrix_build_projection_ortho", v_matrix_build_projection_ortho},
        {"matrix_build_projection_perspective", v_matrix_build_projection_perspective},
        {"matrix_build_projection_perspective_fov", v_matrix_build_projection_perspective_fov},
        {"matrix_get", v_matrix_get},
        {"matrix_set", v_matrix_set},
        {"matrix_multiply", v_matrix_multiply},
        {"vertex_format_begin", v_vertex_format_begin},
        {"vertex_format_end", v_vertex_format_end},
        {"vertex_format_add_position", v_vertex_format_add},
        {"vertex_format_add_position_3d", v_vertex_format_add},
        {"vertex_format_add_colour", v_vertex_format_add},
        {"vertex_format_add_color", v_vertex_format_add},
        {"vertex_format_add_texcoord", v_vertex_format_add},
        {"vertex_format_add_textcoord", v_vertex_format_add},
        {"vertex_format_add_normal", v_vertex_format_add},
        {"vertex_create_buffer", v_vertex_create_buffer},
        {"vertex_delete_buffer", v_vertex_delete_buffer},
        {"vertex_begin", v_vertex_begin},
        {"vertex_end", v_vertex_end},
        {"vertex_position", v_vertex_position},
        {"vertex_position_3d", v_vertex_position},
        {"vertex_colour", v_vertex_colour},
        {"vertex_color", v_vertex_colour},
        {"vertex_texcoord", v_vertex_texcoord},
        {"vertex_normal", v_vertex_normal},
        {"vertex_submit", v_vertex_submit},
    };
    out.insert(out.end(), std::begin(table), std::end(table));
}

static NativeGroup g_group(add_gfx);

}
