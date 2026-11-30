#include "menu.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

#include <zlib.h>

#include "build_info.h"

#include "core/fs.h"
#include "gm/draw.h"
#include "platform/platform.h"

struct Logo {
    int surface = -1;
    int x = 0, y = 0, w = 0, h = 0;
    gfx::Texture* tex = nullptr;
};

#if defined(__NDS__)
static bool load_menu_logo(const std::string& dir, Logo& out) {
    std::vector<uint8_t> f;
    if (!fs::read(dir + "/menu_logo.bin", f) || f.size() < 28 + 1024 || std::memcmp(f.data(), "MLGO", 4) != 0) return false;
    auto u32 = [&](size_t at) { return (uint32_t)f[at] | ((uint32_t)f[at + 1] << 8) | ((uint32_t)f[at + 2] << 16) | ((uint32_t)f[at + 3] << 24); };
    uint32_t w = u32(4), h = u32(8), stride = u32(12), rows = u32(16), raw = u32(20), packed = u32(24);
    if (!w || !h || raw != stride * rows || f.size() < 28 + 1024 + (size_t)packed) return false;
    uint32_t* palette = (uint32_t*)gfx::alloc(256 * sizeof(uint32_t));
    uint8_t* px = (uint8_t*)gfx::alloc(raw);
    if (!palette || !px) {
        gfx::release(palette);
        gfx::release(px);
        return false;
    }
    for (int i = 0; i < 256; i++) palette[i] = u32(28 + (size_t)i * 4);
    uLongf len = raw;
    if (uncompress(px, &len, f.data() + 28 + 1024, packed) != Z_OK || len != raw) {
        gfx::release(palette);
        gfx::release(px);
        return false;
    }
    out.tex = gfx::texture_create((int)w, (int)h, (int)stride, (int)rows, gfx::Format::T8, px, palette);
    out.w = (int)w;
    out.h = (int)h;
    return out.tex != nullptr;
}
#endif

static int find_sprite(const gm::Game& g, const char* name) {
    for (size_t i = 0; i < g.sprites.size(); i++) {
        if (g.sprites[i].name == name) return (int)i;
    }
    return -1;
}

static Logo render_logo(const std::string& dir, const std::string& file, const char* sprite, float max_w, float max_h) {
    Logo out;
    gm::Game* g = new gm::Game();
    gm::g_game = g;
    if (gm::load_game(*g, dir, file, true)) {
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
#if defined(__NDS__)
            double texel = 1.0;
            if (!sp.frames.empty() && sp.frames[0] >= 0 && sp.frames[0] < (int)g->items.size()) {
                gm::TexItem& it = g->items[sp.frames[0]];
                for (const gm::MenuArt& m : g->menu_sprites) {
                    if (m.index != s || m.w <= 0 || m.h <= 0) continue;
                    l = it.tx + m.x;
                    t = it.ty + m.y;
                    r = l + m.w - 1;
                    b = t + m.h - 1;
                    it.sx = 0;
                    it.sy = 0;
                    it.sw = it.tw = (uint16_t)m.w;
                    it.sh = it.th = (uint16_t)m.h;
                    it.tx = (uint16_t)l;
                    it.ty = (uint16_t)t;
                    it.page = (int16_t)m.sheet;
                }
                if (it.page >= 0 && it.page < (int)g->pages.size() && g->pages[it.page].lw > 0) texel = (double)g->pages[it.page].w / g->pages[it.page].lw;
            }
            static const double STEPS[] = {4, 3, 2, 1, 1.0 / 2, 1.0 / 3, 1.0 / 4};
            double step = STEPS[6];
            for (double st : STEPS) {
                if ((r - l + 1) * texel * st <= max_w && (b - t + 1) * texel * st <= max_h) {
                    step = st;
                    break;
                }
            }
            k = (float)(step * texel / profile::SCALE);
#else
            (void)max_w;
            (void)max_h;
#endif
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

#if defined(__NDS__)
static std::vector<std::string> wrap_lines(const std::vector<std::string>& lines, double max_w) {
    std::vector<std::string> out;
    for (const std::string& line : lines) {
        if (gm::text_width(line, -1, -1) <= max_w) {
            out.push_back(line);
            continue;
        }
        std::string cur;
        size_t at = 0;
        while (at < line.size()) {
            size_t end = line.find(' ', at);
            if (end == std::string::npos) end = line.size();
            std::string word = line.substr(at, end - at);
            std::string next = cur.empty() ? word : cur + " " + word;
            if (!cur.empty() && gm::text_width(next, -1, -1) > max_w) {
                out.push_back(cur);
                cur = word;
            } else {
                cur = next;
            }
            at = end + 1;
        }
        out.push_back(cur);
    }
    return out;
}
#endif

static Logo render_lines(const std::vector<std::string>& lines, float k) {
    Logo out;
    double tw = 0, lh = 0;
    for (const std::string& line : lines) {
        tw = std::max(tw, gm::text_width(line, -1, -1));
        lh = std::max(lh, gm::text_height("A", -1, -1));
    }
    out.w = (int)std::ceil(tw * k);
    out.h = (int)std::ceil(lh * k * (lines.size() + 1));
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
    return out;
}

static void render_credit(const std::string& dir, const std::string& file, Logo& text, Logo& prompt, double& gap) {
    gm::Game* g = new gm::Game();
    gm::g_game = g;
    if (gm::load_game(*g, dir, file, true)) {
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
            lines.push_back("");
            lines.push_back("");
            lines.push_back("PLEASE REPORT ALL ISSUES ON meetox80/undertale");
            std::vector<std::string> prompt_lines = {"Press any button to continue"};
            float k = std::max(1.0f, 1.0f / profile::SCALE);
#if defined(__NDS__)
            double texel = 1.0;
            const gm::Font& f = g->fonts[font];
            for (const gm::MenuArt& m : g->menu_fonts) {
                if (m.index != font || f.tex < 0 || f.tex >= (int)g->items.size()) continue;
                gm::TexItem& it = g->items[f.tex];
                it.sx = (uint16_t)m.x;
                it.sy = (uint16_t)m.y;
                it.page = (int16_t)m.sheet;
            }
            if (f.tex >= 0 && f.tex < (int)g->items.size()) {
                int page = g->items[f.tex].page;
                if (page >= 0 && page < (int)g->pages.size() && g->pages[page].lw > 0) texel = (double)g->pages[page].w / g->pages[page].lw;
            }
            double lh = gm::text_height("A", -1, -1);
            int most = std::max(1, (int)std::floor(k * profile::SCALE / texel + 1e-6));
            for (int n = most; n >= 1; n--) {
                k = (float)(n * texel / profile::SCALE);
                double room = gfx::SCREEN_W * 0.96 / (k * profile::SCALE);
                std::vector<std::string> body = wrap_lines(lines, room), ask = wrap_lines(prompt_lines, room);
                double rows = (double)(body.size() + 1) + 2 + (double)(ask.size() + 1);
                if (lh * k * rows * profile::SCALE <= gfx::SCREEN_H * 0.96 || n == 1) {
                    lines = body;
                    prompt_lines = ask;
                    break;
                }
            }
#endif
            text = render_lines(lines, k);
            prompt = render_lines(prompt_lines, k);
            gap = gm::text_height("A", -1, -1) * k * 2;
            gm::g_draw = gm::DrawState();
        }
        gm::texture_slots_reset();
    }
    gm::close_game(*g);
    delete g;
    gm::g_game = nullptr;
}

static constexpr uint32_t ANY_BUTTON = BTN_UP | BTN_DOWN | BTN_LEFT | BTN_RIGHT | BTN_OK | BTN_CANCEL | BTN_MENU | BTN_START | BTN_SELECT | BTN_L | BTN_R;

void show_credit(const MenuEntry& entry) {
    Logo text, prompt;
    double gap = 0;
    plat::progress_span(0.0f, 1.0f);
    render_credit(entry.logo_dir, entry.logo_file, text, prompt, gap);
    double start = plat::time_seconds();
    uint64_t frames = 0;
    uint32_t prev = ANY_BUTTON;
    bool pressed = false;
    while (plat::running()) {
        plat::poll();
        uint32_t b = plat::buttons() & ANY_BUTTON;
        bool ready = plat::options().fast ? frames >= 300 : plat::time_seconds() - start >= 5.0;
        if (ready && (b & ~prev)) pressed = true;
        if (pressed && b == 0) break;
        prev = b;
        gfx::begin_frame();
        gfx::set_target(nullptr);
        gfx::reset_scissor();
        gfx::clear(0xFF000000u);
        if (text.surface >= 0) {
            float sw = (float)gfx::SCREEN_W, sh = (float)gfx::SCREEN_H;
            float px = profile::SCALE < 1 ? profile::SCALE : 1.0f;
            float total = (float)(text.h + gap + prompt.h);
#if defined(__NDS__)
            float tall = 0.96f;
#else
            float tall = 0.6f;
#endif
            float fit = std::min(sw * 0.96f / (text.w * px), sh * tall / (total * px));
            float k = (fit >= 1 ? std::floor(fit) : fit) * px;
            float w = text.w * k, h = total * k;
            float x = std::floor((sw - w) / 2), y = std::floor((sh - h) / 2);
            gm::draw_surface_screen(text.surface, (float)text.x, (float)text.y, (float)(text.x + text.w), (float)(text.y + text.h), x, y, w, text.h * k,
                                    0xFFFFFFFFu);
            if (ready && prompt.surface >= 0) {
                float pw = prompt.w * k, ph = prompt.h * k;
                gm::draw_surface_screen(prompt.surface, (float)prompt.x, (float)prompt.y, (float)(prompt.x + prompt.w), (float)(prompt.y + prompt.h),
                                        std::floor((sw - pw) / 2), std::floor(y + (text.h + gap) * k), pw, ph, 0xFFFFFFFFu);
            }
        }
        plat::frame_end();
        frames++;
    }
    gm::draw_shutdown();
}

#if defined(__NDS__)
static constexpr float LOGO_W = 0.9f, LOGO_H = 0.9f;
#else
static constexpr float LOGO_W = 0.7f, LOGO_H = 0.6f;
#endif

int choose_title(const MenuEntry* entries, int count) {
    if (count <= 1) return 0;
    std::vector<Logo> logos;
    for (int i = 0; i < count; i++) {
        plat::progress_span((float)i / count, (float)(i + 1) / count);
#if defined(__NDS__)
        Logo quick;
        if (load_menu_logo(entries[i].logo_dir, quick)) {
            logos.push_back(quick);
            continue;
        }
#endif
        logos.push_back(render_logo(entries[i].logo_dir, entries[i].logo_file, entries[i].logo_sprite, gfx::SCREEN_W * LOGO_W, gfx::SCREEN_H / (float)count * LOGO_H));
    }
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
            uint32_t tint = ((i == pick ? 255u : 72u) << 24) | 0xFFFFFFu;
            if (l.tex) {
                float x = std::floor((sw - l.w) / 2), y = std::floor(slot * i + (slot - l.h) / 2);
                gfx::quad(l.tex, 0, 0, (float)l.w, (float)l.h, x, y, x + l.w, y + l.h, tint, gfx::NORMAL, false);
                continue;
            }
            if (l.surface < 0) continue;
            float px = profile::SCALE < 1 ? profile::SCALE : 1.0f;
            float fit = std::min(sw * LOGO_W / (l.w * px), slot * LOGO_H / (l.h * px));
            float k = (fit >= 1 ? std::floor(fit) : fit) * px;
            float w = l.w * k, h = l.h * k;
            float x = std::floor((sw - w) / 2), y = std::floor(slot * i + (slot - h) / 2);
            uint32_t alpha = i == pick ? 255 : 72;
            gm::draw_surface_screen(l.surface, (float)l.x, (float)l.y, (float)(l.x + l.w), (float)(l.y + l.h), x, y, w, h, (alpha << 24) | 0xFFFFFFu);
        }
        plat::frame_end();
    }
    for (Logo& l : logos) {
        if (l.tex) gfx::texture_destroy(l.tex);
    }
    gm::draw_shutdown();
    return chosen < 0 ? 0 : chosen;
}
