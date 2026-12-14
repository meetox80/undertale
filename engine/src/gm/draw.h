#pragma once
#include <cstdint>
#include <cstdlib>
#include <string>
#include <utility>

#include "../platform/gfx.h"
#include "runtime.h"

namespace gm {

struct DrawState {
    uint32_t color = 0xFFFFFF;
    double alpha = 1;
    int font = -1;
    int halign = 0;
    int valign = 0;
    int circle_precision = 24;
    gfx::Blend blend = gfx::NORMAL;
    bool smooth = false;
    bool blend_on = true;
    bool sep_alpha = false;
    gfx::Blend blend_alpha = gfx::NORMAL;
    bool write[4] = {true, true, true, true};
    bool alpha_test = false;
    int alpha_ref = 0;
    bool fog = false;
    uint32_t fog_color = 0;
    double fog_start = 0, fog_end = 0;
    bool repeat = false;
};

extern DrawState g_draw;

enum MatrixKind { MAT_VIEW = 0, MAT_PROJECTION = 1, MAT_WORLD = 2 };

void reset_draw_state();
void draw_frame();
void draw_self(Instance* i);
void draw_sprite(int sprite, int frame, double x, double y, double xs, double ys, double angle, uint32_t color, double alpha);
void draw_sprite_part(int sprite, int frame, double l, double t, double w, double h, double x, double y, double xs, double ys, uint32_t color, double alpha);
void draw_sprite_stretched(int sprite, int frame, double x, double y, double w, double h, uint32_t color, double alpha);
void draw_background(int bg, double x, double y, double xs, double ys, double angle, uint32_t color, double alpha);
void draw_background_part(int bg, double l, double t, double w, double h, double x, double y, double xs, double ys, uint32_t color, double alpha);
void draw_background_stretched(int bg, double x, double y, double w, double h, uint32_t color, double alpha);
void draw_background_tiled(int bg, double x, double y, double xs, double ys, bool ht, bool vt, uint32_t color, double alpha);
void draw_rect(double x1, double y1, double x2, double y2, uint32_t c1, uint32_t c2, uint32_t c3, uint32_t c4, bool outline);
void draw_line(double x1, double y1, double x2, double y2, double w, uint32_t c1, uint32_t c2);
void draw_triangle(double x1, double y1, double x2, double y2, double x3, double y3, uint32_t c1, uint32_t c2, uint32_t c3, bool outline);
void draw_ellipse(double x1, double y1, double x2, double y2, uint32_t c1, uint32_t c2, bool outline);
void draw_circle(double x, double y, double r, uint32_t c1, uint32_t c2, bool outline);
void draw_roundrect(double x1, double y1, double x2, double y2, uint32_t c1, uint32_t c2, bool outline);
void draw_point(double x, double y, uint32_t c);
void draw_background_general(int bg, double l, double t, double w, double h, double x, double y, double xs, double ys, double angle, uint32_t color, double alpha);
void draw_sprite_general(int sprite, int frame, double l, double t, double w, double h, double x, double y, double xs, double ys, double angle, uint32_t color, double alpha);
void draw_sprite_tiled(int sprite, int frame, double x, double y, double xs, double ys, bool ht, bool vt, uint32_t color, double alpha);
void view_bounds(double& x0, double& y0, double& x1, double& y1);
void view_bounds_f(float& x0, float& y0, float& x1, float& y1);
bool draw_cullable();

struct Layer;
struct Element;

struct TilePass {
    bool on = false;
    int vx0 = 0, vy0 = 0, vx1 = 0, vy1 = 0;
    int lx = 0, ly = 0;
    int ax = 0, ay = 0, ox = 0, oy = 0;
    double lxd = 0, lyd = 0;
};

bool tile_pass_begin(TilePass& p, const Layer& l);
void tile_pass_draw(const TilePass& p, const Element& e);

struct BakedEnt {
    int id;
    int x0, y0, x1, y1;
    int u0, v0, u1, v1;
    uint32_t color;
    int page;
};

struct BakedList {
    BakedEnt* p = nullptr;
    size_t n = 0;
    BakedList() = default;
    BakedList(const BakedList&) = delete;
    BakedList& operator=(const BakedList&) = delete;
    BakedList(BakedList&& o) noexcept : p(o.p), n(o.n) {
        o.p = nullptr;
        o.n = 0;
    }
    BakedList& operator=(BakedList&& o) noexcept {
        std::swap(p, o.p);
        std::swap(n, o.n);
        return *this;
    }
    ~BakedList() { std::free(p); }
    size_t size() const { return n; }
    const BakedEnt* data() const { return p; }
    const BakedEnt& operator[](size_t i) const { return p[i]; }
};

struct TileBake {
    bool built = false;
    bool usable = false;
    bool busy = false;
    uint32_t gen = 0;
    uint32_t lgen = 0;
    uint32_t count = 0;
    BakedList ents;
};

void tile_bake_enter();
void tile_bake_leave();
void tile_bake_purge();
size_t tile_bake_trim();
TileBake* tile_bake_get(const TilePass& p, const Layer& l);
bool tile_bake_stale(const TileBake& b, const Layer& l);
size_t tile_bake_run(const TilePass& p, const TileBake& b, size_t i);
void draw_tile(int sprite, int l, int t, int w, int h, float x, float y, float xs, float ys, uint32_t color, double alpha);
void draw_rect_alpha(double x1, double y1, double x2, double y2, uint32_t color, double alpha);
bool surface_resize(int s, int w, int h);
int surface_target();
void apply_camera(int cam);
void draw_text(double x, double y, const std::string& s, double sep, double w, double xs, double ys, double angle, uint32_t c1, uint32_t c2, uint32_t c3, uint32_t c4, double alpha);
double text_width(const std::string& s, double sep, double w);
double text_height(const std::string& s, double sep, double w);
void draw_clear(uint32_t color, double alpha);
uint32_t get_pixel(double x, double y);

int surface_create(int w, int h);
int surface_create_scaled(int w, int h, float scale);
void surface_free(int s);
bool surface_exists(int s);
int surface_width(int s);
int surface_height(int s);
bool surface_set_target(int s);
void surface_reset_target();
void draw_surface(int s, double x, double y, double xs, double ys, double angle, uint32_t color, double alpha);
void draw_surface_part(int s, double l, double t, double w, double h, double x, double y, double xs, double ys, uint32_t color, double alpha);
int sprite_from_surface(int s, double x, double y, double w, double h, bool remove_back, bool smooth, double ox, double oy);
int application_surface_id();
bool sprite_replace_file(int sprite, const std::string& path, int frames, bool remove_back, bool smooth, int ox, int oy);

void texture_cache_trim();
struct TextureStats {
    size_t bytes = 0;
    int resident = 0;
    uint64_t loads = 0;
    uint64_t load_bytes = 0;
    uint64_t evictions = 0;
    uint64_t failures = 0;
};
TextureStats texture_stats();
void usage_flush(const char* room);
void texture_page_drop_all();
void draw_shutdown();
void texture_slots_reset();
void dynamic_page_free(void* tex);
void draw_surface_screen(int s, float u0, float v0, float u1, float v1, float x, float y, float w, float h, uint32_t color);
bool surface_visible_bounds(int s, int& l, int& t, int& r, int& b);
void draw_begin_offscreen();

void apply_write_mask();
void draw_vertices(int tex, std::vector<gfx::Vertex>& v);
void draw_sprite_quad(int sprite, int frame, double l, double t, double w, double h, const double* px, const double* py, const uint32_t* col);
void draw_surface_quad(int s, double l, double t, double w, double h, const double* px, const double* py, const uint32_t* col);
int sprite_texture(int sprite, int frame);
bool sprite_uvs(int sprite, int frame, double* out);
int surface_texture(int s);
gfx::Texture* surface_gfx(int s);
void surface_set_origin(int s, double x, double y);
int page_texture(int page);
bool texture_size(int tex, double& w, double& h);
bool texture_ready(int tex);
void texture_fetch(int tex);
int surface_current();
bool surface_copy_rect(int dst, int x, int y, int src, int sx, int sy, int w, int h);
bool surface_read(int s, int x, int y, int w, int h, std::vector<uint32_t>& out);
bool surface_write(int s, const uint32_t* px);
bool surface_write_scaled(int s, const uint32_t* px, int pw, int ph);
int font_from_sprite(int sprite, const std::string& map, bool prop, int sep);
int texture_stage(int stage);
void matrix_read(int kind, double* m);
void matrix_write(int kind, const double* m);

}
