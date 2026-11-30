#include "bottom_ui.h"

#include <algorithm>
#include <cmath>
#include <string>
#include <unordered_map>

#include "data.h"
#include "draw.h"
#include "runtime.h"
#include "value.h"
#include "../platform/platform.h"

namespace gm {

namespace {

constexpr int W = 320;
constexpr int H = 240;
constexpr uint32_t WHITE = 0xFFFFFF;
constexpr uint32_t YELLOW = 0x00FFFF;
constexpr uint32_t GREY = 0x808080;
constexpr uint32_t ORANGE = 4235519;
constexpr uint32_t BLACK = 0x000000;

struct Ids {
    const Game* game = nullptr;
    int darkctl = -1;
    int lang_script = -1;
    int font_big = -1;
    int font_main = -1;
    int font_small = -1;
    int heart = -1;
    int desc = -1;
    int interact = -1, menuno = -1, menucoord = -1, submenu = -1, submenucoord = -1, gold = -1;
    int chr = -1, charname = -1, hp = -1, maxhp = -1, itemname = -1, lang = -1;
    int msprite = -1, hpcolor = -1, itemdesc = -1, keyitemname = -1;
    int flag = -1;
};

Ids g_ids;
int g_surface = -1;
int g_capture = -1;
bool g_captured = false;
bool g_active = false;
std::unordered_map<std::string, std::string> g_lang_cache;
std::string g_lang_cached_for;

int var(const char* name) {
    auto it = g_vars.ids.find(name);
    return it == g_vars.ids.end() ? -1 : it->second;
}

int find_font(const Game& g, const char* name) {
    for (size_t i = 0; i < g.fonts.size(); i++) {
        if (g.fonts[i].name == name) return (int)i;
    }
    return -1;
}

int find_sprite(const Game& g, const char* name) {
    for (size_t i = 0; i < g.sprites.size(); i++) {
        if (g.sprites[i].name == name) return (int)i;
    }
    return -1;
}

void refresh_ids() {
    const Game& g = *R->game;
    if (g_ids.game == &g) return;
    g_ids = Ids();
    g_ids.game = &g;
    g_surface = -1;
    g_capture = -1;
    g_captured = false;
    for (size_t i = 0; i < g.objects.size(); i++) {
        if (g.objects[i].name == "obj_darkcontroller") g_ids.darkctl = (int)i;
    }
    for (size_t c = 0; c < g.codes.size(); c++) {
        if (g.codes[c].name == "gml_Script_scr_84_get_lang_string") g_ids.lang_script = (int)c;
    }
    g_ids.font_big = find_font(g, "fnt_mainbig");
    g_ids.font_main = find_font(g, "fnt_main");
    g_ids.font_small = find_font(g, "fnt_small");
    g_ids.heart = find_sprite(g, "spr_heart");
    g_ids.desc = find_sprite(g, "spr_darkmenudesc");
    g_ids.interact = var("interact");
    g_ids.menuno = var("menuno");
    g_ids.menucoord = var("menucoord");
    g_ids.submenu = var("submenu");
    g_ids.submenucoord = var("submenucoord");
    g_ids.gold = var("gold");
    g_ids.chr = var("char");
    g_ids.charname = var("charname");
    g_ids.hp = var("hp");
    g_ids.maxhp = var("maxhp");
    g_ids.itemname = var("itemname");
    g_ids.lang = var("lang");
    g_ids.msprite = var("msprite");
    g_ids.hpcolor = var("hpcolor");
    g_ids.itemdesc = var("itemdesc");
    g_ids.keyitemname = var("keyitemname");
    g_ids.flag = var("flag");
    g_lang_cache.clear();
    g_lang_cached_for.clear();
}

Value global_value(int id) {
    if (id < 0) return Value();
    Value* v = R->global_self.vars.find(id);
    return v ? *v : Value();
}

double global_num(int id) { return global_value(id).num(); }

Value global_at(int id, int index) { return array_get(global_value(id), index); }

Value inst_at(Instance* inst, int id, int index) {
    if (!inst || id < 0) return Value();
    Value* v = inst->vars.find(id);
    return v ? array_get(*v, index) : Value();
}

std::string text_of(const Value& v) {
    if (v.is_str()) return v.str();
    if (v.k == Kind::Real || v.k == Kind::Int64) {
        double d = v.num();
        if (d == std::floor(d) && std::fabs(d) < 1e15) return std::to_string((long long)d);
        return std::to_string(d);
    }
    return std::string();
}

std::string lang_string(Instance* self, const char* key) {
    if (g_ids.lang_script < 0) return std::string();
    std::string lang = text_of(global_value(g_ids.lang));
    if (lang != g_lang_cached_for) {
        g_lang_cache.clear();
        g_lang_cached_for = lang;
    }
    auto it = g_lang_cache.find(key);
    if (it != g_lang_cache.end()) return it->second;
    Value arg(key);
    std::string out = text_of(run_code(g_ids.lang_script, self, self, &arg, 1));
    g_lang_cache[key] = out;
    return out;
}

void set_font(int font, int halign) {
    g_draw.font = font;
    g_draw.halign = halign;
    g_draw.valign = 0;
}

void text(double x, double y, const std::string& s, uint32_t color, double scale, double max_w = 0) {
    if (s.empty()) return;
    double xs = scale;
    if (max_w > 0) {
        double w = text_width(s, -1, -1) * scale;
        if (w > max_w) xs = scale * max_w / w;
    }
    draw_text(x, y, s, -1, -1, xs, scale, 0, color, color, color, color, 1);
}

void box(double x0, double y0, double x1, double y1) {
    draw_rect(x0, y0, x1, y1, WHITE, WHITE, WHITE, WHITE, false);
    draw_rect(x0 + 2, y0 + 2, x1 - 2, y1 - 2, BLACK, BLACK, BLACK, BLACK, false);
}

constexpr double BOX_TOP = 62;
constexpr double BOX_BOTTOM = 168;
constexpr double PARTY_TOP = 172;

void heart(double x, double y) {
    if (g_ids.heart < 0) return;
    const Sprite& sp = R->game->sprites[g_ids.heart];
    draw_sprite(g_ids.heart, 0, x + sp.ox * 0.5, y + sp.oy * 0.5, 0.5, 0.5, 0, WHITE, 1);
}

bool blank(const std::string& s) { return s.empty() || s.find_first_not_of(' ') == std::string::npos; }

void draw_tabs(Instance* dc, int menuno, const std::string& caption) {
    static const int TABS[] = {0, 1, 3, 4};
    int sel = (int)global_at(g_ids.menucoord, 0).num();
    double total = 0;
    for (int i : TABS) {
        int spr = inst_at(dc, g_ids.msprite, i).as_int();
        if (spr >= 0 && spr < (int)R->game->sprites.size()) total += R->game->sprites[spr].w * 2;
    }
    double gap = std::floor((W - total) / 5), x = gap;
    for (int i : TABS) {
        int spr = inst_at(dc, g_ids.msprite, i).as_int();
        if (spr < 0 || spr >= (int)R->game->sprites.size()) continue;
        const Sprite& sp = R->game->sprites[spr];
        int frame = sel == i ? 0 : 1;
        if (menuno - 1 == i) frame = 2;
        draw_sprite(spr, frame, x + sp.ox * 2, 2 + sp.oy * 2, 2, 2, 0, WHITE, 1);
        x += sp.w * 2 + gap;
    }
    set_font(g_ids.font_big, 2);
    std::string gold = lang_string(dc, "obj_darkcontroller_slash_Draw_0_gml_47_0") + text_of(global_value(g_ids.gold));
    text(W - 8, 45, gold, WHITE, 0.5);
    double gold_w = text_width(gold, -1, -1) * 0.5;
    if (!caption.empty()) {
        set_font(g_ids.font_big, 0);
        text(8, 45, caption, WHITE, 0.5, W - 32 - gold_w);
    } else if (g_ids.desc >= 0) {
        const Sprite& sp = R->game->sprites[g_ids.desc];
        draw_sprite(g_ids.desc, sel, 8 + sp.ox, 44 + sp.oy, 1, 1, 0, WHITE, 1);
    }
}

void draw_party(Instance* dc) {
    int members[3];
    int n = 0;
    for (int i = 0; i < 3; i++) {
        int c = global_at(g_ids.chr, i).as_int();
        if (c > 0) members[n++] = c;
    }
    if (!n) return;
    double cw = (double)W / n;
    for (int k = 0; k < n; k++) {
        int c = members[k];
        double x0 = std::floor(k * cw) + 2, x1 = std::floor((k + 1) * cw) - 2;
        box(x0, PARTY_TOP, x1, H - 2);
        uint32_t color = (uint32_t)inst_at(dc, g_ids.hpcolor, c - 1).num();
        if (!color) color = WHITE;
        set_font(g_ids.font_big, 0);
        text(x0 + 8, PARTY_TOP + 8, text_of(global_at(g_ids.charname, c)), WHITE, 0.5, x1 - x0 - 16);
        double hp = global_at(g_ids.hp, c).num(), maxhp = global_at(g_ids.maxhp, c).num();
        double bx0 = x0 + 8, bx1 = x1 - 8, by0 = PARTY_TOP + 30, by1 = PARTY_TOP + 38;
        draw_rect(bx0, by0, bx1, by1, 0x000080, 0x000080, 0x000080, 0x000080, false);
        if (maxhp > 0 && hp > 0) {
            double f = std::min(1.0, hp / maxhp);
            draw_rect(bx0, by0, bx0 + (bx1 - bx0) * f, by1, color, color, color, color, false);
        }
        uint32_t hpc = hp <= 0 ? 0x0000FF : (maxhp > 0 && hp / maxhp <= 0.25 ? YELLOW : WHITE);
        set_font(g_ids.font_big, 2);
        text(x1 - 8, PARTY_TOP + 44, text_of(global_at(g_ids.hp, c)) + " / " + text_of(global_at(g_ids.maxhp, c)), hpc, 0.5, x1 - x0 - 16);
    }
}

void draw_list(const std::string* names, int count, int cursor, bool show_cursor, double top) {
    double lh = std::floor((BOX_BOTTOM - 8 - top) / 6);
    set_font(g_ids.font_big, 0);
    for (int i = 0; i < count; i++) {
        int col = i % 2, row = i / 2;
        double x = 28 + col * 148, y = top + row * lh;
        bool here = show_cursor && cursor == i;
        if (here) heart(x - 14, y + 2);
        if (!blank(names[i])) text(x, y, names[i], WHITE, 0.5, 124);
    }
}

void draw_items(Instance* dc) {
    box(4, BOX_TOP, W - 4, BOX_BOTTOM);
    int submenu = (int)global_num(g_ids.submenu);
    int choice = global_at(g_ids.submenucoord, 1).as_int();
    static const char* const KEYS[] = {"obj_darkcontroller_slash_Draw_0_gml_807_0", "obj_darkcontroller_slash_Draw_0_gml_809_0",
                                       "obj_darkcontroller_slash_Draw_0_gml_811_0"};
    set_font(g_ids.font_big, 0);
    for (int i = 0; i < 3; i++) {
        double x = 40 + i * 96, y = BOX_TOP + 10;
        uint32_t c = WHITE;
        if (submenu > 1) c = choice == i ? ORANGE : GREY;
        if (submenu == 1 && choice == i) heart(x - 14, y + 2);
        text(x, y, lang_string(dc, KEYS[i]), c, 0.5, 80);
    }
    std::string names[12];
    bool key = submenu == 4;
    for (int i = 0; i < 12; i++) names[i] = text_of(key ? inst_at(dc, g_ids.keyitemname, i) : global_at(g_ids.itemname, i));
    int cursor = global_at(g_ids.submenucoord, 2).as_int();
    draw_list(names, 12, cursor, submenu == 2 || submenu == 3 || submenu == 4, BOX_TOP + 32);
}

void draw_config(Instance* dc) {
    box(4, BOX_TOP, W - 4, BOX_BOTTOM);
    int submenu = (int)global_num(g_ids.submenu);
    int cursor = global_at(g_ids.submenucoord, 30).as_int();
    auto flag = [&](int i) { return global_at(g_ids.flag, i).num(); };
    auto pick = [&](const char* off, const char* on, bool v) { return lang_string(dc, v ? on : off); };
    struct Row {
        std::string label, value;
        uint32_t color;
    };
    Row rows[] = {
        {lang_string(dc, "obj_darkcontroller_slash_Draw_0_gml_86_0"), std::to_string((int)std::lround(flag(17) * 100)) + "%", submenu == 33 ? YELLOW : WHITE},
        {lang_string(dc, "obj_darkcontroller_slash_Draw_0_gml_91_0"), "", WHITE},
        {lang_string(dc, "obj_darkcontroller_slash_Draw_0_gml_92_0"),
         pick("obj_darkcontroller_slash_Draw_0_gml_80_0", "obj_darkcontroller_slash_Draw_0_gml_80_1", flag(8) == 1), WHITE},
        {lang_string(dc, "obj_darkcontroller_slash_Draw_0_gml_93_0"),
         pick("obj_darkcontroller_slash_Draw_0_gml_82_0", "obj_darkcontroller_slash_Draw_0_gml_82_1", plat::fullscreen()), WHITE},
        {lang_string(dc, "obj_darkcontroller_slash_Draw_0_gml_94_0"),
         pick("obj_darkcontroller_slash_Draw_0_gml_79_0", "obj_darkcontroller_slash_Draw_0_gml_79_1", flag(11) == 1), WHITE},
        {lang_string(dc, "obj_darkcontroller_slash_Draw_0_gml_95_0"), "", WHITE},
        {lang_string(dc, "obj_darkcontroller_slash_Draw_0_gml_96_0"), "", WHITE},
    };
    int n = (int)(sizeof(rows) / sizeof(rows[0]));
    double top = BOX_TOP + 8, lh = std::floor((BOX_BOTTOM - 6 - top) / n);
    for (int i = 0; i < n; i++) {
        double y = top + i * lh;
        if (cursor == i) heart(14, y + 1);
        set_font(g_ids.font_big, 0);
        text(32, y, rows[i].label, rows[i].color, 0.5, 180);
        set_font(g_ids.font_big, 2);
        text(W - 14, y, rows[i].value, rows[i].color, 0.5, 90);
    }
}

void draw_party_line(Instance* dc) {
    int members[3];
    int n = 0;
    for (int i = 0; i < 3; i++) {
        int c = global_at(g_ids.chr, i).as_int();
        if (c > 0) members[n++] = c;
    }
    if (!n) return;
    double top = 214, cw = (double)W / n;
    for (int k = 0; k < n; k++) {
        int c = members[k];
        double x0 = std::floor(k * cw) + 6, x1 = std::floor((k + 1) * cw) - 6;
        uint32_t color = (uint32_t)inst_at(dc, g_ids.hpcolor, c - 1).num();
        if (!color) color = WHITE;
        double hp = global_at(g_ids.hp, c).num(), maxhp = global_at(g_ids.maxhp, c).num();
        set_font(g_ids.font_big, 0);
        text(x0, top, text_of(global_at(g_ids.charname, c)), WHITE, 0.5, (x1 - x0) * 0.45);
        uint32_t hpc = hp <= 0 ? 0x0000FF : (maxhp > 0 && hp / maxhp <= 0.25 ? YELLOW : WHITE);
        set_font(g_ids.font_big, 2);
        text(x1, top, text_of(global_at(g_ids.hp, c)) + "/" + text_of(global_at(g_ids.maxhp, c)), hpc, 0.5, (x1 - x0) * 0.5);
        double by = top + 16;
        draw_rect(x0, by, x1, by + 4, 0x000080, 0x000080, 0x000080, 0x000080, false);
        if (maxhp > 0 && hp > 0) draw_rect(x0, by, x0 + (x1 - x0) * std::min(1.0, hp / maxhp), by + 4, color, color, color, color, false);
    }
}

bool resolved(const std::string& s) { return !s.empty() && s.compare(0, 9, "--missing") != 0; }

bool native_layout(Instance* dc) {
    static const char* const KEYS[] = {"obj_darkcontroller_slash_Draw_0_gml_47_0", "obj_darkcontroller_slash_Draw_0_gml_807_0",
                                       "obj_darkcontroller_slash_Draw_0_gml_86_0", "obj_darkcontroller_slash_Draw_0_gml_96_0"};
    for (const char* k : KEYS) {
        if (!resolved(lang_string(dc, k))) return false;
    }
    return g_ids.msprite >= 0 && inst_at(dc, g_ids.msprite, 0).as_int() >= 0;
}

void render_captured(Instance* dc) {
    draw_clear(BLACK, 1);
    draw_surface_part(g_capture, 0, 0, 640, 422, 0, 0, 0.5, 0.5, 0xFFFFFF, 1);
    draw_party_line(dc);
}

void render(Instance* dc, int menuno) {
    draw_clear(BLACK, 1);
    int submenu = (int)global_num(g_ids.submenu);
    std::string caption;
    if (menuno == 1 && (submenu == 2 || submenu == 3)) caption = text_of(inst_at(dc, g_ids.itemdesc, global_at(g_ids.submenucoord, 2).as_int()));
    if (menuno == 5) caption = lang_string(dc, "obj_darkcontroller_slash_Draw_0_gml_74_0");
    draw_tabs(dc, menuno, caption);
    if (menuno == 1) draw_items(dc);
    if (menuno == 5) draw_config(dc);
    draw_party(dc);
}

}

void bottom_ui_reset() {
    g_active = false;
    g_surface = -1;
    g_ids = Ids();
}

void bottom_ui_step() {
    g_active = false;
    if (!R || !R->game) return;
    refresh_ids();
    if (g_ids.darkctl < 0 || g_ids.interact < 0) return;
    Instance* dc = first_of(g_ids.darkctl);
    if (!dc) return;
    if ((int)global_num(g_ids.interact) != 5) return;
    int menuno = (int)global_num(g_ids.menuno);
    if (!surface_exists(g_surface)) g_surface = surface_create_scaled(W, H, 1.0f);
    if (g_surface < 0) return;
    DrawState saved = g_draw;
    g_draw = DrawState();
    if (!surface_set_target(g_surface)) {
        g_draw = saved;
        return;
    }
    bool captured = g_captured && surface_exists(g_capture);
    if (captured && (menuno == 2 || menuno == 4 || !native_layout(dc))) render_captured(dc);
    else render(dc, menuno);
    surface_reset_target();
    g_draw = saved;
    g_active = true;
    g_captured = false;
}

bool bottom_ui_redirect_begin(Instance* inst) {
    if (!R || !R->game || !inst) return false;
    refresh_ids();
    if (g_ids.darkctl < 0 || g_ids.interact < 0 || inst->object != g_ids.darkctl) return false;
    if ((int)global_num(g_ids.interact) != 5) return false;
    if (!surface_exists(g_capture)) g_capture = surface_create_scaled(640, 480, 0.5f);
    if (g_capture < 0) return false;
    double x0, y0, x1, y1;
    view_bounds(x0, y0, x1, y1);
    surface_set_origin(g_capture, x0, y0);
    if (!surface_set_target(g_capture)) return false;
    draw_clear(BLACK, 0);
    g_captured = true;
    return true;
}

void bottom_ui_redirect_end() { surface_reset_target(); }

gfx::Texture* bottom_ui_texture() { return g_active ? surface_gfx(g_surface) : nullptr; }

}
