#include <algorithm>
#include <cmath>

#include "dialogue.h"
#include "draw.h"
#include "natives.h"

namespace gm {

static double alpha() { return g_draw.alpha; }
static uint32_t dcol() { return g_draw.color; }

static Value v_draw_set_alpha(Frame&, Value* a, int) {
    g_draw.alpha = std::max(0.0, std::min(1.0, num(a[0])));
    return Value(0.0);
}

static Value v_draw_set_color(Frame&, Value* a, int) {
    g_draw.color = col(a[0]);
    return Value(0.0);
}

static Value v_draw_get_color(Frame&, Value*, int) { return Value((double)g_draw.color); }
static Value v_draw_get_alpha(Frame&, Value*, int) { return Value(g_draw.alpha); }

static Value v_draw_set_font(Frame&, Value* a, int) {
    g_draw.font = inum(a[0]);
    return Value(0.0);
}

static Value v_draw_set_halign(Frame&, Value* a, int) {
    g_draw.halign = inum(a[0]);
    return Value(0.0);
}

static Value v_draw_set_valign(Frame&, Value* a, int) {
    g_draw.valign = inum(a[0]);
    return Value(0.0);
}

static Value v_draw_set_circle_precision(Frame&, Value* a, int) {
    g_draw.circle_precision = std::max(4, std::min(64, inum(a[0]) & ~3));
    return Value(0.0);
}

static Value v_draw_set_blend_mode(Frame&, Value* a, int) {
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

static Value v_draw_set_blend_mode_ext(Frame&, Value* a, int) {
    g_draw.blend = gfx::Blend{(uint8_t)inum(a[0]), (uint8_t)inum(a[1])};
    g_draw.sep_alpha = false;
    g_draw.blend_alpha = g_draw.blend;
    return Value(0.0);
}

static Value v_draw_enable_alphablend(Frame&, Value* a, int) {
    g_draw.blend_on = a[0].truthy();
    return Value(0.0);
}

static Value v_draw_self(Frame& f, Value*, int) {
    draw_self(f.self);
    return Value(0.0);
}

static int frame_arg(Frame& f, const Value& v) {
    double k = num(v);
    if (k < 0) return (int)std::floor(f.self->image_index);
    return (int)std::floor(k);
}

static Value v_draw_sprite(Frame& f, Value* a, int) {
    draw_sprite(inum(a[0]), frame_arg(f, a[1]), num(a[2]), num(a[3]), 1, 1, 0, 0xFFFFFF, alpha());
    return Value(0.0);
}

static Value v_draw_sprite_ext(Frame& f, Value* a, int) {
    draw_sprite(inum(a[0]), frame_arg(f, a[1]), num(a[2]), num(a[3]), num(a[4]), num(a[5]), num(a[6]), col(a[7]), num(a[8]));
    return Value(0.0);
}

static Value v_draw_sprite_part(Frame& f, Value* a, int) {
    draw_sprite_part(inum(a[0]), frame_arg(f, a[1]), num(a[2]), num(a[3]), num(a[4]), num(a[5]), num(a[6]), num(a[7]), 1, 1, 0xFFFFFF, alpha());
    return Value(0.0);
}

static Value v_draw_sprite_part_ext(Frame& f, Value* a, int) {
    draw_sprite_part(inum(a[0]), frame_arg(f, a[1]), num(a[2]), num(a[3]), num(a[4]), num(a[5]), num(a[6]), num(a[7]), num(a[8]), num(a[9]), col(a[10]),
                     num(a[11]));
    return Value(0.0);
}

static Value v_draw_sprite_stretched(Frame& f, Value* a, int) {
    draw_sprite_stretched(inum(a[0]), frame_arg(f, a[1]), num(a[2]), num(a[3]), num(a[4]), num(a[5]), 0xFFFFFF, alpha());
    return Value(0.0);
}

static Value v_draw_sprite_stretched_ext(Frame& f, Value* a, int) {
    draw_sprite_stretched(inum(a[0]), frame_arg(f, a[1]), num(a[2]), num(a[3]), num(a[4]), num(a[5]), col(a[6]), num(a[7]));
    return Value(0.0);
}

static Value v_draw_sprite_tiled(Frame& f, Value* a, int) {
    int s = inum(a[0]);
    double w = sprite_width(s), h = sprite_height(s);
    if (w <= 0 || h <= 0) return Value(0.0);
    double x = num(a[2]), y = num(a[3]);
    double x0 = std::fmod(x, w), y0 = std::fmod(y, h);
    if (x0 > 0) x0 -= w;
    if (y0 > 0) y0 -= h;
    for (double yy = y0; yy < R->room_h; yy += h) {
        for (double xx = x0; xx < R->room_w; xx += w) draw_sprite(s, frame_arg(f, a[1]), xx, yy, 1, 1, 0, 0xFFFFFF, alpha());
    }
    return Value(0.0);
}

static Value v_draw_background(Frame&, Value* a, int) {
    draw_background(inum(a[0]), num(a[1]), num(a[2]), 1, 1, 0, 0xFFFFFF, alpha());
    return Value(0.0);
}

static Value v_draw_background_ext(Frame&, Value* a, int) {
    draw_background(inum(a[0]), num(a[1]), num(a[2]), num(a[3]), num(a[4]), num(a[5]), col(a[6]), num(a[7]));
    return Value(0.0);
}

static Value v_draw_background_part(Frame&, Value* a, int) {
    draw_background_part(inum(a[0]), num(a[1]), num(a[2]), num(a[3]), num(a[4]), num(a[5]), num(a[6]), 1, 1, 0xFFFFFF, alpha());
    return Value(0.0);
}

static Value v_draw_background_part_ext(Frame&, Value* a, int) {
    draw_background_part(inum(a[0]), num(a[1]), num(a[2]), num(a[3]), num(a[4]), num(a[5]), num(a[6]), num(a[7]), num(a[8]), col(a[9]), num(a[10]));
    return Value(0.0);
}

static Value v_draw_background_stretched(Frame&, Value* a, int) {
    draw_background_stretched(inum(a[0]), num(a[1]), num(a[2]), num(a[3]), num(a[4]), 0xFFFFFF, alpha());
    return Value(0.0);
}

static Value v_draw_background_tiled(Frame&, Value* a, int) {
    draw_background_tiled(inum(a[0]), num(a[1]), num(a[2]), 1, 1, true, true, 0xFFFFFF, alpha());
    return Value(0.0);
}

static Value v_draw_rectangle(Frame&, Value* a, int) {
    uint32_t c = dcol();
    draw_rect(num(a[0]), num(a[1]), num(a[2]), num(a[3]), c, c, c, c, a[4].truthy());
    return Value(0.0);
}

static Value v_draw_rectangle_color(Frame&, Value* a, int) {
    draw_rect(num(a[0]), num(a[1]), num(a[2]), num(a[3]), col(a[4]), col(a[5]), col(a[6]), col(a[7]), a[8].truthy());
    return Value(0.0);
}

static Value v_draw_roundrect(Frame&, Value* a, int) {
    draw_roundrect(num(a[0]), num(a[1]), num(a[2]), num(a[3]), dcol(), dcol(), a[4].truthy());
    return Value(0.0);
}

static uint32_t with_alpha(uint32_t c) { return c | ((uint32_t)std::lround(alpha() * 255) << 24); }

static Value v_draw_line(Frame&, Value* a, int) {
    draw_line(num(a[0]), num(a[1]), num(a[2]), num(a[3]), 1, with_alpha(dcol()), with_alpha(dcol()));
    return Value(0.0);
}

static Value v_draw_line_width(Frame&, Value* a, int) {
    draw_line(num(a[0]), num(a[1]), num(a[2]), num(a[3]), num(a[4]), with_alpha(dcol()), with_alpha(dcol()));
    return Value(0.0);
}

static Value v_draw_line_color(Frame&, Value* a, int) {
    draw_line(num(a[0]), num(a[1]), num(a[2]), num(a[3]), 1, with_alpha(col(a[4])), with_alpha(col(a[5])));
    return Value(0.0);
}

static Value v_draw_line_width_color(Frame&, Value* a, int) {
    draw_line(num(a[0]), num(a[1]), num(a[2]), num(a[3]), num(a[4]), with_alpha(col(a[5])), with_alpha(col(a[6])));
    return Value(0.0);
}

static Value v_draw_point(Frame&, Value* a, int) {
    draw_point(num(a[0]), num(a[1]), dcol());
    return Value(0.0);
}

static Value v_draw_point_color(Frame&, Value* a, int) {
    draw_point(num(a[0]), num(a[1]), col(a[2]));
    return Value(0.0);
}

static Value v_draw_triangle(Frame&, Value* a, int) {
    draw_triangle(num(a[0]), num(a[1]), num(a[2]), num(a[3]), num(a[4]), num(a[5]), dcol(), dcol(), dcol(), a[6].truthy());
    return Value(0.0);
}

static Value v_draw_triangle_color(Frame&, Value* a, int) {
    draw_triangle(num(a[0]), num(a[1]), num(a[2]), num(a[3]), num(a[4]), num(a[5]), col(a[6]), col(a[7]), col(a[8]), a[9].truthy());
    return Value(0.0);
}

static Value v_draw_circle(Frame&, Value* a, int) {
    draw_circle(num(a[0]), num(a[1]), num(a[2]), dcol(), dcol(), a[3].truthy());
    return Value(0.0);
}

static Value v_draw_circle_color(Frame&, Value* a, int) {
    draw_circle(num(a[0]), num(a[1]), num(a[2]), col(a[3]), col(a[4]), a[5].truthy());
    return Value(0.0);
}

static Value v_draw_ellipse(Frame&, Value* a, int) {
    draw_ellipse(num(a[0]), num(a[1]), num(a[2]), num(a[3]), dcol(), dcol(), a[4].truthy());
    return Value(0.0);
}

static Value v_draw_ellipse_color(Frame&, Value* a, int) {
    draw_ellipse(num(a[0]), num(a[1]), num(a[2]), num(a[3]), col(a[4]), col(a[5]), a[6].truthy());
    return Value(0.0);
}

static std::string text_of(const Value& v) { return v.is_str() ? v.str() : to_string(v); }

static Value v_draw_text(Frame& f, Value* a, int) {
    std::string text = text_of(a[2]);
    dialogue_text(f, num(a[0]), num(a[1]), text);
    uint32_t c = dcol();
    draw_text(num(a[0]), num(a[1]), text, -1, -1, 1, 1, 0, c, c, c, c, alpha());
    return Value(0.0);
}

static Value v_draw_text_ext(Frame& f, Value* a, int) {
    std::string text = text_of(a[2]);
    dialogue_text(f, num(a[0]), num(a[1]), text);
    uint32_t c = dcol();
    draw_text(num(a[0]), num(a[1]), text, num(a[3]), num(a[4]), 1, 1, 0, c, c, c, c, alpha());
    return Value(0.0);
}

static Value v_draw_text_transformed(Frame& f, Value* a, int) {
    std::string text = text_of(a[2]);
    dialogue_text(f, num(a[0]), num(a[1]), text);
    uint32_t c = dcol();
    draw_text(num(a[0]), num(a[1]), text, -1, -1, num(a[3]), num(a[4]), num(a[5]), c, c, c, c, alpha());
    return Value(0.0);
}

static Value v_draw_text_ext_transformed(Frame& f, Value* a, int) {
    std::string text = text_of(a[2]);
    dialogue_text(f, num(a[0]), num(a[1]), text);
    uint32_t c = dcol();
    draw_text(num(a[0]), num(a[1]), text, num(a[3]), num(a[4]), num(a[5]), num(a[6]), num(a[7]), c, c, c, c, alpha());
    return Value(0.0);
}

static Value v_draw_text_color(Frame& f, Value* a, int) {
    std::string text = text_of(a[2]);
    dialogue_text(f, num(a[0]), num(a[1]), text);
    draw_text(num(a[0]), num(a[1]), text, -1, -1, 1, 1, 0, col(a[3]), col(a[4]), col(a[5]), col(a[6]), num(a[7]));
    return Value(0.0);
}

static Value v_draw_text_transformed_color(Frame& f, Value* a, int) {
    std::string text = text_of(a[2]);
    dialogue_text(f, num(a[0]), num(a[1]), text);
    draw_text(num(a[0]), num(a[1]), text, -1, -1, num(a[3]), num(a[4]), num(a[5]), col(a[6]), col(a[7]), col(a[8]), col(a[9]), num(a[10]));
    return Value(0.0);
}

static Value v_string_width(Frame&, Value* a, int) { return Value(text_width(text_of(a[0]), -1, -1)); }
static Value v_string_height(Frame&, Value* a, int) { return Value(text_height(text_of(a[0]), -1, -1)); }
static Value v_string_width_ext(Frame&, Value* a, int) { return Value(text_width(text_of(a[0]), num(a[1]), num(a[2]))); }
static Value v_string_height_ext(Frame&, Value* a, int) { return Value(text_height(text_of(a[0]), num(a[1]), num(a[2]))); }

static Value v_draw_clear(Frame&, Value* a, int) {
    draw_clear(col(a[0]), 1);
    return Value(0.0);
}

static Value v_draw_clear_alpha(Frame&, Value* a, int) {
    draw_clear(col(a[0]), num(a[1]));
    return Value(0.0);
}

static Value v_draw_getpixel(Frame&, Value* a, int) { return Value((double)get_pixel(num(a[0]), num(a[1]))); }
static Value v_sprite_prefetch(Frame&, Value* a, int) {
    int s = inum(a[0]), n = sprite_frames(s);
    if (n <= 0) return Value(-1.0);
    for (int k = 0; k < n; k++) texture_fetch(sprite_texture(s, k));
    return Value(0.0);
}

static Value v_texture_set_interpolation(Frame&, Value* a, int) {
    g_draw.smooth = a[0].truthy();
    return Value(0.0);
}

static Value v_surface_create(Frame&, Value* a, int) { return Value((double)surface_create(inum(a[0]), inum(a[1]))); }

static Value v_surface_free(Frame&, Value* a, int) {
    surface_free(inum(a[0]));
    return Value(0.0);
}

static Value v_surface_exists(Frame&, Value* a, int) { return Value(surface_exists(inum(a[0]))); }
static Value v_surface_get_width(Frame&, Value* a, int) { return Value((double)surface_width(inum(a[0]))); }
static Value v_surface_get_height(Frame&, Value* a, int) { return Value((double)surface_height(inum(a[0]))); }
static Value v_surface_set_target(Frame&, Value* a, int) { return Value(surface_set_target(inum(a[0]))); }

static Value v_surface_reset_target(Frame&, Value*, int) {
    surface_reset_target();
    return Value(0.0);
}

static Value v_draw_surface(Frame&, Value* a, int) {
    draw_surface(inum(a[0]), num(a[1]), num(a[2]), 1, 1, 0, 0xFFFFFF, alpha());
    return Value(0.0);
}

static Value v_draw_surface_ext(Frame&, Value* a, int) {
    draw_surface(inum(a[0]), num(a[1]), num(a[2]), num(a[3]), num(a[4]), num(a[5]), col(a[6]), num(a[7]));
    return Value(0.0);
}

static Value v_draw_surface_part(Frame&, Value* a, int) {
    draw_surface_part(inum(a[0]), num(a[1]), num(a[2]), num(a[3]), num(a[4]), num(a[5]), num(a[6]), 1, 1, 0xFFFFFF, alpha());
    return Value(0.0);
}

static Value v_draw_surface_part_ext(Frame&, Value* a, int) {
    draw_surface_part(inum(a[0]), num(a[1]), num(a[2]), num(a[3]), num(a[4]), num(a[5]), num(a[6]), num(a[7]), num(a[8]), col(a[9]), num(a[10]));
    return Value(0.0);
}

static Value v_draw_surface_stretched(Frame&, Value* a, int) {
    int s = inum(a[0]);
    double w = surface_width(s), h = surface_height(s);
    if (w <= 0 || h <= 0) return Value(0.0);
    draw_surface(s, num(a[1]), num(a[2]), num(a[3]) / w, num(a[4]) / h, 0, 0xFFFFFF, alpha());
    return Value(0.0);
}

static Value v_application_surface_enable(Frame&, Value* a, int) {
    R->app_surface = a[0].truthy();
    return Value(0.0);
}

static Value v_application_surface_draw_enable(Frame&, Value* a, int) {
    R->app_surface_draw = a[0].truthy();
    return Value(0.0);
}

static Value v_sprite_create_from_surface(Frame&, Value* a, int) {
    return Value((double)sprite_from_surface(inum(a[0]), num(a[1]), num(a[2]), num(a[3]), num(a[4]), a[5].truthy(), a[6].truthy(), num(a[7]), num(a[8])));
}

static Value v_sprite_replace(Frame&, Value* a, int) {
    return Value(sprite_replace_file(inum(a[0]), a[1].str(), inum(a[2]), a[3].truthy(), a[4].truthy(), inum(a[5]), inum(a[6])));
}

static Value v_sprite_exists(Frame&, Value* a, int) {
    int s = inum(a[0]);
    return Value(s >= 0 && s < (int)g_game->sprites.size() && !g_game->sprites[s].frames.empty());
}

static Value v_sprite_delete(Frame&, Value* a, int) {
    int s = inum(a[0]);
    if (s < 0 || s >= (int)g_game->sprites.size()) return Value(0.0);
    Sprite& sp = g_game->sprites[s];
    if (!sp.dynamic) return Value(0.0);
    for (void* t : sp.owned) dynamic_page_free(t);
    sp.owned.clear();
    sp.frames.clear();
    return Value(0.0);
}

static Value v_sprite_get_width(Frame&, Value* a, int) { return Value(sprite_width(inum(a[0]))); }
static Value v_sprite_get_height(Frame&, Value* a, int) { return Value(sprite_height(inum(a[0]))); }
static Value v_sprite_get_number(Frame&, Value* a, int) { return Value((double)sprite_frames(inum(a[0]))); }

static Value v_sprite_get_xoffset(Frame&, Value* a, int) {
    int s = inum(a[0]);
    return Value(s >= 0 && s < (int)g_game->sprites.size() ? (double)g_game->sprites[s].ox : 0.0);
}

static Value v_sprite_get_yoffset(Frame&, Value* a, int) {
    int s = inum(a[0]);
    return Value(s >= 0 && s < (int)g_game->sprites.size() ? (double)g_game->sprites[s].oy : 0.0);
}

static Value v_sprite_get_name(Frame&, Value* a, int) {
    int s = inum(a[0]);
    if (s < 0 || s >= (int)g_game->sprites.size()) return Value("<undefined>");
    return Value(g_game->sprites[s].name);
}

static Value v_sprite_collision_mask(Frame&, Value* a, int) {
    int s = inum(a[0]);
    if (s < 0 || s >= (int)g_game->sprites.size()) return Value(0.0);
    Sprite& sp = g_game->sprites[s];
    sp.sep_masks = a[1].truthy();
    int mode = inum(a[2]);
    if (mode == 1) {
        sp.left = 0;
        sp.top = 0;
        sp.right = sp.w - 1;
        sp.bottom = sp.h - 1;
    } else if (mode == 2) {
        sp.left = inum(a[3]);
        sp.top = inum(a[4]);
        sp.right = inum(a[5]);
        sp.bottom = inum(a[6]);
    }
    if (inum(a[7]) != 0) {
        sp.masks.clear();
        sp.masks_loaded = true;
    }
    return Value(0.0);
}

static Value v_background_get_width(Frame&, Value* a, int) {
    int b = inum(a[0]);
    if (b < 0 || b >= (int)g_game->backgrounds.size()) return Value(0.0);
    int t = g_game->backgrounds[b].tex;
    return Value(t >= 0 ? (double)g_game->items[t].bw : 0.0);
}

static Value v_background_get_height(Frame&, Value* a, int) {
    int b = inum(a[0]);
    if (b < 0 || b >= (int)g_game->backgrounds.size()) return Value(0.0);
    int t = g_game->backgrounds[b].tex;
    return Value(t >= 0 ? (double)g_game->items[t].bh : 0.0);
}

static Value v_tile_layer_hide(Frame&, Value* a, int) {
    double d = num(a[0]);
    for (auto& t : R->tiles) {
        if (t.depth == d) t.visible = false;
    }
    return Value(0.0);
}

static Value v_tile_layer_show(Frame&, Value* a, int) {
    double d = num(a[0]);
    for (auto& t : R->tiles) {
        if (t.depth == d) t.visible = true;
    }
    return Value(0.0);
}

static Value v_tile_layer_shift(Frame&, Value* a, int) {
    double d = num(a[0]);
    for (auto& t : R->tiles) {
        if (t.depth == d) {
            t.x += num(a[1]);
            t.y += num(a[2]);
        }
    }
    return Value(0.0);
}

static Value v_tile_layer_delete(Frame&, Value* a, int) {
    double d = num(a[0]);
    R->tiles.erase(std::remove_if(R->tiles.begin(), R->tiles.end(), [&](const TileState& t) { return t.depth == d; }), R->tiles.end());
    return Value(0.0);
}

void add_draw(std::vector<Native>& out) {
    static const Native table[] = {
        {"draw_set_alpha", v_draw_set_alpha},
        {"draw_set_color", v_draw_set_color},
        {"draw_set_colour", v_draw_set_color},
        {"draw_get_color", v_draw_get_color},
        {"draw_get_colour", v_draw_get_color},
        {"draw_get_alpha", v_draw_get_alpha},
        {"draw_set_font", v_draw_set_font},
        {"draw_set_halign", v_draw_set_halign},
        {"draw_set_valign", v_draw_set_valign},
        {"draw_set_circle_precision", v_draw_set_circle_precision},
        {"draw_set_blend_mode", v_draw_set_blend_mode},
        {"draw_set_blend_mode_ext", v_draw_set_blend_mode_ext},
        {"draw_enable_alphablend", v_draw_enable_alphablend},
        {"draw_self", v_draw_self},
        {"draw_sprite", v_draw_sprite},
        {"draw_sprite_ext", v_draw_sprite_ext},
        {"draw_sprite_part", v_draw_sprite_part},
        {"draw_sprite_part_ext", v_draw_sprite_part_ext},
        {"draw_sprite_stretched", v_draw_sprite_stretched},
        {"draw_sprite_stretched_ext", v_draw_sprite_stretched_ext},
        {"draw_sprite_tiled", v_draw_sprite_tiled},
        {"draw_background", v_draw_background},
        {"draw_background_ext", v_draw_background_ext},
        {"draw_background_part", v_draw_background_part},
        {"draw_background_part_ext", v_draw_background_part_ext},
        {"draw_background_stretched", v_draw_background_stretched},
        {"draw_background_tiled", v_draw_background_tiled},
        {"draw_rectangle", v_draw_rectangle},
        {"draw_rectangle_color", v_draw_rectangle_color},
        {"draw_rectangle_colour", v_draw_rectangle_color},
        {"draw_roundrect", v_draw_roundrect},
        {"draw_line", v_draw_line},
        {"draw_line_width", v_draw_line_width},
        {"draw_line_color", v_draw_line_color},
        {"draw_line_colour", v_draw_line_color},
        {"draw_line_width_color", v_draw_line_width_color},
        {"draw_line_width_colour", v_draw_line_width_color},
        {"draw_point", v_draw_point},
        {"draw_point_color", v_draw_point_color},
        {"draw_point_colour", v_draw_point_color},
        {"draw_triangle", v_draw_triangle},
        {"draw_triangle_color", v_draw_triangle_color},
        {"draw_triangle_colour", v_draw_triangle_color},
        {"draw_circle", v_draw_circle},
        {"draw_circle_color", v_draw_circle_color},
        {"draw_circle_colour", v_draw_circle_color},
        {"draw_ellipse", v_draw_ellipse},
        {"draw_ellipse_color", v_draw_ellipse_color},
        {"draw_ellipse_colour", v_draw_ellipse_color},
        {"draw_text", v_draw_text},
        {"draw_text_ext", v_draw_text_ext},
        {"draw_text_transformed", v_draw_text_transformed},
        {"draw_text_ext_transformed", v_draw_text_ext_transformed},
        {"draw_text_color", v_draw_text_color},
        {"draw_text_colour", v_draw_text_color},
        {"draw_text_transformed_color", v_draw_text_transformed_color},
        {"draw_text_transformed_colour", v_draw_text_transformed_color},
        {"string_width", v_string_width},
        {"string_height", v_string_height},
        {"string_width_ext", v_string_width_ext},
        {"string_height_ext", v_string_height_ext},
        {"draw_clear", v_draw_clear},
        {"draw_clear_alpha", v_draw_clear_alpha},
        {"draw_getpixel", v_draw_getpixel},
        {"texture_set_interpolation", v_texture_set_interpolation},
        {"surface_create", v_surface_create},
        {"surface_free", v_surface_free},
        {"surface_exists", v_surface_exists},
        {"surface_get_width", v_surface_get_width},
        {"surface_get_height", v_surface_get_height},
        {"surface_set_target", v_surface_set_target},
        {"surface_reset_target", v_surface_reset_target},
        {"draw_surface", v_draw_surface},
        {"draw_surface_ext", v_draw_surface_ext},
        {"draw_surface_part", v_draw_surface_part},
        {"draw_surface_part_ext", v_draw_surface_part_ext},
        {"draw_surface_stretched", v_draw_surface_stretched},
        {"application_surface_enable", v_application_surface_enable},
        {"application_surface_draw_enable", v_application_surface_draw_enable},
        {"sprite_create_from_surface", v_sprite_create_from_surface},
        {"sprite_replace", v_sprite_replace},
        {"sprite_exists", v_sprite_exists},
        {"sprite_delete", v_sprite_delete},
        {"sprite_get_width", v_sprite_get_width},
        {"sprite_get_height", v_sprite_get_height},
        {"sprite_get_number", v_sprite_get_number},
        {"sprite_get_xoffset", v_sprite_get_xoffset},
        {"sprite_get_yoffset", v_sprite_get_yoffset},
        {"sprite_get_name", v_sprite_get_name},
        {"sprite_prefetch", v_sprite_prefetch},
        {"sprite_collision_mask", v_sprite_collision_mask},
        {"background_get_width", v_background_get_width},
        {"background_get_height", v_background_get_height},
        {"tile_layer_hide", v_tile_layer_hide},
        {"tile_layer_show", v_tile_layer_show},
        {"tile_layer_shift", v_tile_layer_shift},
        {"tile_layer_delete", v_tile_layer_delete},
    };
    out.insert(out.end(), std::begin(table), std::end(table));
}

}
