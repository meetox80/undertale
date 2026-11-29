#include "menu.h"

#include <algorithm>
#include <cmath>
#include <vector>

#include "build_info.h"

#include "core/fs.h"
#include "gm/draw.h"
#include "platform/platform.h"

struct Logo {
    int surface = -1;
    int x = 0, y = 0, w = 0, h = 0;
};

static int find_sprite(const gm::Game& g, const char* name) {
    for (size_t i = 0; i < g.sprites.size(); i++) {
        if (g.sprites[i].name == name) return (int)i;
    }
    return -1;
}

static Logo render_logo(const std::string& dir, const std::string& file, const char* sprite) {
    Logo out;
    gm::Game* g = new gm::Game();
    gm::g_game = g;
    if (gm::load_game(*g, dir, file)) {
        int s = find_sprite(*g, sprite);
        if (s >= 0) {
            const gm::Sprite& sp = g->sprites[s];
            int l = std::max(0, sp.left), t = std::max(0, sp.top);
            int r = std::min(sp.w - 1, sp.right), b = std::min(sp.h - 1, sp.bottom);
            if (r < l || b < t) {
                l = t = 0;
                r = sp.w - 1;
                b = sp.h - 1;
            }
            float k = std::max(1.0f, 1.0f / profile::SCALE);
            out.w = (int)((r - l + 1) * k);
            out.h = (int)((b - t + 1) * k);
            gm::draw_begin_offscreen();
            out.surface = gm::surface_create(out.w, out.h);
            if (out.surface >= 0 && gm::surface_set_target(out.surface)) {
                gm::draw_clear(0, 0);
                gm::draw_sprite(s, 0, (sp.ox - l) * k, (sp.oy - t) * k, k, k, 0, 0xFFFFFF, 1);
                gm::surface_reset_target();
                int x0, y0, x1, y1;
                if (gm::surface_visible_bounds(out.surface, x0, y0, x1, y1)) {
                    out.x = x0;
                    out.y = y0;
                    out.w = x1 - x0;
                    out.h = y1 - y0;
                }
            }
        }
        gm::texture_slots_reset();
    }
    gm::close_game(*g);
    delete g;
    gm::g_game = nullptr;
    return out;
}

static Logo render_credit(const std::string& dir, const std::string& file) {
    Logo out;
    gm::Game* g = new gm::Game();
    gm::g_game = g;
    if (gm::load_game(*g, dir, file)) {
        const char* face = g->gms2() ? "fnt_mainbig" : "fnt_maintext";
        int font = -1;
        for (size_t i = 0; i < g->fonts.size(); i++) {
            if (g->fonts[i].name == face) font = (int)i;
        }
        if (font >= 0) {
            gm::g_draw = gm::DrawState();
            gm::g_draw.font = font;
            gm::g_draw.halign = 1;
            std::vector<std::string> lines = {"MADE BY KOTWICHA"};
            if (PORT_COMMIT[0]) lines.push_back(PORT_COMMIT);
            float k = std::max(1.0f, 1.0f / profile::SCALE);
            double tw = 0, lh = 0;
            for (const std::string& line : lines) {
                tw = std::max(tw, gm::text_width(line, -1, -1));
                lh = std::max(lh, gm::text_height(line, -1, -1));
            }
            out.w = (int)std::ceil(tw * k);
            out.h = (int)std::ceil(lh * k * lines.size());
            gm::draw_begin_offscreen();
            out.surface = gm::surface_create(out.w, out.h);
            if (out.surface >= 0 && gm::surface_set_target(out.surface)) {
                gm::draw_clear(0, 0);
                for (size_t i = 0; i < lines.size(); i++) {
                    gm::draw_text(out.w / 2.0, lh * k * i, lines[i], -1, -1, k, k, 0, 0xFFFFFF, 0xFFFFFF, 0xFFFFFF, 0xFFFFFF, 1);
                }
                gm::surface_reset_target();
                int x0, y0, x1, y1;
                if (gm::surface_visible_bounds(out.surface, x0, y0, x1, y1)) {
                    out.x = x0;
                    out.y = y0;
                    out.w = x1 - x0;
                    out.h = y1 - y0;
                }
            }
            gm::g_draw = gm::DrawState();
        }
        gm::texture_slots_reset();
    }
    gm::close_game(*g);
    delete g;
    gm::g_game = nullptr;
    return out;
}

void show_credit(const MenuEntry& entry) {
    Logo l = render_credit(entry.logo_dir, entry.logo_file);
    double start = plat::time_seconds();
    uint64_t frames = 0;
    for (;;) {
        bool done = plat::options().fast ? frames >= 300 : plat::time_seconds() - start >= 5.0;
        if (!plat::running() || done) break;
        plat::poll();
        gfx::begin_frame();
        gfx::set_target(nullptr);
        gfx::reset_scissor();
        gfx::clear(0xFF000000u);
        if (l.surface >= 0) {
            float sw = (float)gfx::SCREEN_W, sh = (float)gfx::SCREEN_H;
            float px = profile::SCALE < 1 ? profile::SCALE : 1.0f;
            float fit = std::min(sw * 0.6f / (l.w * px), sh * 0.3f / (l.h * px));
            float k = (fit >= 1 ? std::floor(fit) : fit) * px;
            float w = l.w * k, h = l.h * k;
            float x = std::floor((sw - w) / 2), y = std::floor((sh - h) / 2);
            gm::draw_surface_screen(l.surface, (float)l.x, (float)l.y, (float)(l.x + l.w), (float)(l.y + l.h), x, y, w, h, 0xFFFFFFFFu);
        }
        plat::frame_end();
        frames++;
    }
    gm::draw_shutdown();
}

int choose_title(const MenuEntry* entries, int count) {
    if (count <= 1) return 0;
    std::vector<Logo> logos;
    for (int i = 0; i < count; i++) logos.push_back(render_logo(entries[i].logo_dir, entries[i].logo_file, entries[i].logo_sprite));
    int pick = 0;
    uint32_t prev = ~0u;
    int chosen = -1;
    while (plat::running() && chosen < 0) {
        plat::poll();
        uint32_t b = plat::buttons();
        uint32_t hit = b & ~prev;
        prev = b;
        if (hit & (BTN_UP | BTN_LEFT)) pick = (pick + count - 1) % count;
        if (hit & (BTN_DOWN | BTN_RIGHT)) pick = (pick + 1) % count;
        if (hit & (BTN_OK | BTN_START)) chosen = pick;
        gfx::begin_frame();
        gfx::set_target(nullptr);
        gfx::reset_scissor();
        gfx::clear(0xFF000000u);
        float sw = (float)gfx::SCREEN_W, sh = (float)gfx::SCREEN_H;
        float slot = sh / (float)count;
        for (int i = 0; i < count; i++) {
            const Logo& l = logos[i];
            if (l.surface < 0) continue;
            float px = profile::SCALE < 1 ? profile::SCALE : 1.0f;
            float fit = std::min(sw * 0.7f / (l.w * px), slot * 0.6f / (l.h * px));
            float k = (fit >= 1 ? std::floor(fit) : fit) * px;
            float w = l.w * k, h = l.h * k;
            float x = std::floor((sw - w) / 2), y = std::floor(slot * i + (slot - h) / 2);
            uint32_t alpha = i == pick ? 255 : 72;
            gm::draw_surface_screen(l.surface, (float)l.x, (float)l.y, (float)(l.x + l.w), (float)(l.y + l.h), x, y, w, h, (alpha << 24) | 0xFFFFFFu);
        }
        plat::frame_end();
    }
    gm::draw_shutdown();
    return chosen < 0 ? 0 : chosen;
}
