#include <algorithm>
#include <cmath>

#include "draw.h"
#include "natives.h"
#include "particles.h"
#include "runtime.h"

namespace gm {

constexpr uint32_t TILE_INDEX = 0x7FFFF;
constexpr uint32_t TILE_MIRROR = 0x10000000;
constexpr uint32_t TILE_FLIP = 0x20000000;
constexpr uint32_t TILE_ROTATE = 0x40000000;

static bool g_force_depth = false;
static double g_forced_depth = 0;

static void sort_layers() {
    std::stable_sort(R->layers.begin(), R->layers.end(), [](const Layer& a, const Layer& b) { return a.depth > b.depth; });
}

Layer* layer_by_id(int id) {
    static uint16_t slot[64];
    std::vector<Layer>& all = R->layers;
    uint16_t& hint = slot[(unsigned)id & 63];
    if (hint < all.size() && all[hint].id == id) return &all[hint];
    for (size_t i = 0; i < all.size(); i++) {
        if (all[i].id == id) {
            hint = (uint16_t)i;
            return &all[i];
        }
    }
    return nullptr;
}

static Layer* layer_by_name(const std::string& name) {
    for (Layer& l : R->layers) {
        if (l.name == name) return &l;
    }
    return nullptr;
}

static Layer* layer_of(const Value& v) {
    if (v.is_str()) return layer_by_name(v.str());
    return layer_by_id(v.as_int());
}

static Layer& add_layer(const std::string& name, double depth, bool managed) {
    Layer l;
    l.id = R->next_layer_id++;
    l.name = name;
    l.depth = depth;
    l.managed = managed;
    R->layers.push_back(std::move(l));
    int id = R->layers.back().id;
    sort_layers();
    return *layer_by_id(id);
}

Layer* layer_at_depth(double depth, bool create) {
    for (Layer& l : R->layers) {
        if (l.depth == depth) return &l;
    }
    if (!create) return nullptr;
    return &add_layer("_managed_" + real_string(depth), depth, true);
}

static bool plain_managed(const Layer& l) {
    return l.managed && l.visible && l.x == 0 && l.y == 0 && l.hspeed == 0 && l.vspeed == 0 && l.shader < 0 && l.script_begin.is_undef() && l.script_end.is_undef();
}

static void move_layer(Layer& l, double depth) {
    l.depth = depth;
    l.name = "_managed_" + real_string(depth);
    sort_layers();
}

static void drop_empty_layers() {
    std::vector<Layer>& all = R->layers;
    all.erase(std::remove_if(all.begin(), all.end(), [](const Layer& l) { return l.elements.empty() && plain_managed(l); }), all.end());
}

uint32_t g_tile_gen = 1;
uint32_t g_anim_serial = 1;

Element* element_by_id(int id) {
    auto it = R->elements.find(id);
    return it == R->elements.end() ? nullptr : &it->second;
}

static Element& new_element(Layer& l, int type) {
    int id = R->next_element_id++;
    Element& e = R->elements[id];
    e.id = id;
    e.type = type;
    e.layer = l.id;
    l.elements.push_back(id);
    l.tgen++;
    return e;
}

static void unlink_element(int id) {
    Element* e = element_by_id(id);
    if (!e) return;
    if (Layer* l = layer_by_id(e->layer)) {
        l->elements.erase(std::remove(l->elements.begin(), l->elements.end(), id), l->elements.end());
        l->tgen++;
    }
}

static void drop_element(int id) {
    unlink_element(id);
    R->elements.erase(id);
}

void layers_remove(Instance* i) {
    if (i->element) drop_element(i->element);
    i->element = 0;
    i->layer = -1;
}

void layers_place(Instance* i, int layer) {
    Layer* l = layer_by_id(layer);
    if (!l) return;
    if (i->element) drop_element(i->element);
    Element& e = new_element(*l, EL_INSTANCE);
    e.inst = i->id;
    i->element = e.id;
    i->layer = l->id;
    i->depth = l->depth;
}

void layers_set_depth(Instance* i, double depth) {
    i->depth = depth;
    if (!R->game->gms2() || i->is_struct || i->dead) return;
    Layer* cur = layer_by_id(i->layer);
    if (cur && cur->depth == depth) return;
    Layer* l = layer_at_depth(depth, false);
    if (!l && cur && cur->elements.size() == 1 && cur->elements[0] == i->element && plain_managed(*cur)) {
        move_layer(*cur, depth);
        return;
    }
    if (!l) l = layer_at_depth(depth, true);
    layers_place(i, l->id);
}

bool layer_drawable(Instance* i) {
    if (!R->game->gms2() || i->layer < 0) return true;
    Layer* l = layer_by_id(i->layer);
    return !l || l->visible;
}

void layers_clear() {
    g_tile_gen++;
    g_anim_serial++;
    tile_bake_purge();
    R->layers.clear();
    R->elements.clear();
}

void layers_release_static() {
    g_tile_gen++;
    g_anim_serial++;
    tile_bake_purge();
    for (auto it = R->elements.begin(); it != R->elements.end();) {
        if (it->second.type == EL_INSTANCE) ++it;
        else it = R->elements.erase(it);
    }
    for (Layer& l : R->layers) {
        std::vector<int> kept;
        for (int id : l.elements) {
            if (R->elements.count(id)) kept.push_back(id);
        }
        l.elements.swap(kept);
        l.tgen++;
    }
}

void layers_enter_room(Room& rm, std::unordered_map<int, int>& inst_layer) {
    g_tile_gen++;
    layers_clear();
    for (const RoomLayer& rl : rm.layers) {
        Layer l;
        l.id = rl.id;
        l.name = rl.name;
        l.depth = rl.depth;
        l.x = rl.x;
        l.y = rl.y;
        l.hspeed = rl.hspeed;
        l.vspeed = rl.vspeed;
        l.visible = rl.visible;
        if (l.id >= R->next_layer_id) R->next_layer_id = l.id + 1;
        R->layers.push_back(std::move(l));
        Layer& ref = R->layers.back();
        switch (rl.type) {
            case LAYER_BACKGROUND: {
                Element& e = new_element(ref, EL_BACKGROUND);
                e.asset = rl.bg_sprite;
                e.visible = rl.bg_visible;
                e.htiled = rl.htiled;
                e.vtiled = rl.vtiled;
                e.stretch = rl.stretch;
                e.blend = rl.bg_color & 0xFFFFFF;
                e.alpha = ((rl.bg_color >> 24) & 255) / 255.0;
                e.index = rl.bg_frame;
                e.speed = rl.bg_speed;
                e.speed_type = rl.bg_speed_type;
                break;
            }
            case LAYER_TILES: {
                Element& e = new_element(ref, EL_TILEMAP);
                e.asset = rl.tileset;
                e.w = rl.tiles_w;
                e.h = rl.tiles_h;
                e.cells = rl.cells;
                break;
            }
            case LAYER_ASSETS:
                for (const RoomTile& t : rl.tiles) {
                    Element& e = new_element(ref, EL_TILE);
                    e.asset = t.bg;
                    e.x = t.x;
                    e.y = t.y;
                    e.sx = t.sx;
                    e.sy = t.sy;
                    e.w = t.w;
                    e.h = t.h;
                    e.xscale = t.scx;
                    e.yscale = t.scy;
                    e.blend = t.color & 0xFFFFFF;
                    e.alpha = ((t.color >> 24) & 255) / 255.0;
                    e.depth = t.depth;
                }
                for (const LayerSprite& s : rl.sprites) {
                    Element& e = new_element(ref, EL_SPRITE);
                    e.asset = s.sprite;
                    e.x = s.x;
                    e.y = s.y;
                    e.xscale = s.sx;
                    e.yscale = s.sy;
                    e.blend = s.color & 0xFFFFFF;
                    e.alpha = ((s.color >> 24) & 255) / 255.0;
                    e.speed = s.speed;
                    e.speed_type = s.speed_type;
                    e.index = s.frame;
                    e.angle = s.rotation;
                }
                break;
            case LAYER_INSTANCES:
                for (int id : rl.inst_ids) inst_layer[id] = ref.id;
                break;
            default: break;
        }
    }
    sort_layers();
}

void animate_sprite(double& index, double speed, int speed_type, int sprite) {
    double fps = R->game->fps > 0 ? R->game->fps : 30;
    if (sprite >= 0 && sprite < (int)R->game->sprites.size()) {
        const Sprite& sp = R->game->sprites[sprite];
        double rate = sp.speed_type == 0 ? sp.speed / fps : sp.speed;
        index += speed * rate;
        int n = (int)sp.frames.size();
        if (n > 0 && (index >= n || index < 0)) index = std::fmod(std::fmod(index, n) + n, n);
        return;
    }
    index += speed_type == 0 ? speed / fps : speed;
}

void layers_step() {
    static std::vector<int> animated;
    static const void* seen_room = nullptr;
    static uint32_t seen_serial = 0;
    static int seen_next = 0;
    static size_t seen_size = 0;
    drop_empty_layers();
    for (Layer& l : R->layers) {
        l.x += l.hspeed;
        l.y += l.vspeed;
    }
    if (seen_room != (const void*)R || seen_serial != g_anim_serial || seen_next != R->next_element_id || seen_size != R->elements.size()) {
        animated.clear();
        for (Layer& l : R->layers) {
            for (int id : l.elements) {
                Element* e = element_by_id(id);
                if (e && (e->type == EL_SPRITE || e->type == EL_BACKGROUND) && e->speed != 0) animated.push_back(id);
            }
        }
        seen_room = R;
        seen_serial = g_anim_serial;
        seen_next = R->next_element_id;
        seen_size = R->elements.size();
    }
    for (int id : animated) {
        Element* e = element_by_id(id);
        if (!e) continue;
        if (e->type == EL_SPRITE && e->speed != 0) animate_sprite(e->index, e->speed, e->speed_type, e->asset);
        if (e->type == EL_BACKGROUND && e->speed != 0) {
            double fps = R->game->fps > 0 ? R->game->fps : 30;
            e->index += e->speed_type == 0 ? e->speed / fps : e->speed;
            int n = sprite_frames(e->asset);
            if (n > 0 && e->index >= n) e->index = std::fmod(e->index, n);
        }
    }
}

static void draw_background_element(const Layer& l, const Element& e) {
    if (!e.visible) return;
    if (e.asset < 0) {
        double x0, y0, x1, y1;
        view_bounds(x0, y0, x1, y1);
        uint32_t c = e.blend;
        draw_rect_alpha(x0, y0, x1, y1, c, e.alpha);
        return;
    }
    const Sprite* sp = e.asset < (int)R->game->sprites.size() ? &R->game->sprites[e.asset] : nullptr;
    if (!sp) return;
    int frame = (int)std::floor(e.index);
    double x = l.x + e.x, y = l.y + e.y;
    if (e.stretch) {
        double sw = sp->w > 0 ? (double)R->room_w / sp->w : 1, sh = sp->h > 0 ? (double)R->room_h / sp->h : 1;
        draw_sprite(e.asset, frame, x + sp->ox * sw, y + sp->oy * sh, sw, sh, 0, e.blend, e.alpha);
        return;
    }
    if (e.htiled || e.vtiled) {
        draw_sprite_tiled(e.asset, frame, x, y, e.xscale, e.yscale, e.htiled, e.vtiled, e.blend, e.alpha);
        return;
    }
    draw_sprite(e.asset, frame, x + sp->ox * e.xscale, y + sp->oy * e.yscale, e.xscale, e.yscale, 0, e.blend, e.alpha);
}

static int tile_frame(const Background& b, uint32_t index) {
    if (b.tile_frames <= 1 || b.frame_us <= 0 || b.tile_ids.empty()) return (int)index;
    size_t at = (size_t)index * (size_t)b.tile_frames;
    if (at >= b.tile_ids.size()) return (int)index;
    double fps = R->game->fps > 0 ? R->game->fps : 30;
    uint64_t us = (uint64_t)((double)R->steps * 1000000.0 / fps);
    size_t f = (size_t)(us / (uint64_t)b.frame_us) % (size_t)b.tile_frames;
    return (int)b.tile_ids[at + f];
}

static void draw_tile_cell(int set, uint32_t cell, double x, double y, uint32_t blend, double alpha) {
    if (set < 0 || set >= (int)R->game->backgrounds.size()) return;
    const Background& b = R->game->backgrounds[set];
    uint32_t index = cell & TILE_INDEX;
    if (index == 0 || b.tile_columns <= 0) return;
    int t = tile_frame(b, index);
    int col = t % b.tile_columns, row = t / b.tile_columns;
    double sx = col * (b.tile_w + 2 * b.out_border_x) + b.out_border_x;
    double sy = row * (b.tile_h + 2 * b.out_border_y) + b.out_border_y;
    double xs = 1, ys = 1, ang = 0;
    double ox = x, oy = y;
    if (cell & TILE_ROTATE) {
        ang = -90;
        ox += b.tile_w;
    }
    if (cell & TILE_MIRROR) {
        xs = -1;
        if (cell & TILE_ROTATE) oy += b.tile_h;
        else ox += b.tile_w;
    }
    if (cell & TILE_FLIP) {
        ys = -1;
        if (cell & TILE_ROTATE) ox -= b.tile_w;
        else oy += b.tile_h;
    }
    draw_background_general(set, sx, sy, b.tile_w, b.tile_h, ox, oy, xs, ys, ang, blend, alpha);
}

static void draw_tilemap_at(const Element& e, double x, double y) {
    if (e.asset < 0 || e.asset >= (int)R->game->backgrounds.size()) return;
    const Background& b = R->game->backgrounds[e.asset];
    if (b.tile_w <= 0 || b.tile_h <= 0) return;
    double x0, y0, x1, y1;
    view_bounds(x0, y0, x1, y1);
    int c0 = std::max(0, (int)std::floor((x0 - x) / b.tile_w) - 1), c1 = std::min(e.w, (int)std::ceil((x1 - x) / b.tile_w) + 1);
    int r0 = std::max(0, (int)std::floor((y0 - y) / b.tile_h) - 1), r1 = std::min(e.h, (int)std::ceil((y1 - y) / b.tile_h) + 1);
    for (int r = r0; r < r1; r++) {
        for (int c = c0; c < c1; c++) {
            uint32_t cell = e.cells[(size_t)r * e.w + c];
            if (cell & TILE_INDEX) draw_tile_cell(e.asset, cell, x + c * b.tile_w, y + r * b.tile_h, e.blend, e.alpha);
        }
    }
}

struct TileView {
    float x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    bool cull = false;
    TilePass pass;
};

static TileView g_tiles;

static void draw_tile_element(const Layer& l, const Element& e) {
    if (g_tiles.pass.on) {
        tile_pass_draw(g_tiles.pass, e);
        return;
    }
    float x = (float)(l.x + e.x), y = (float)(l.y + e.y);
    float xs = (float)e.xscale, ys = (float)e.yscale;
    if (g_tiles.cull) {
        float ex = x + (float)e.w * xs, ey = y + (float)e.h * ys;
        float minx = x < ex ? x : ex, maxx = x < ex ? ex : x;
        float miny = y < ey ? y : ey, maxy = y < ey ? ey : y;
        if (maxx <= g_tiles.x0 || minx >= g_tiles.x1 || maxy <= g_tiles.y0 || miny >= g_tiles.y1) return;
    }
    draw_tile(e.asset, e.sx, e.sy, e.w, e.h, x, y, xs, ys, e.blend, e.alpha);
}

static void draw_element(const Layer& l, const Element& e) {
    switch (e.type) {
        case EL_BACKGROUND: draw_background_element(l, e); break;
        case EL_TILEMAP:
            if (e.visible && (size_t)e.w * e.h == e.cells.size()) draw_tilemap_at(e, l.x + e.x, l.y + e.y);
            break;
        case EL_TILE:
            if (e.visible) draw_tile_element(l, e);
            break;
        case EL_SPRITE:
            if (e.visible) draw_sprite(e.asset, (int)std::floor(e.index), l.x + e.x, l.y + e.y, e.xscale, e.yscale, e.angle, e.blend, e.alpha);
            break;
        case EL_INSTANCE: {
            Instance* i = find_instance(e.inst);
            if (i && i->visible && !i->dead && i->active) perform_event(i, i, EV_DRAW, 0);
            break;
        }
        case EL_PARTICLES: particles_draw_element(e); break;
        default: break;
    }
}

struct LayerRef {
    int id;
    Layer* cur = nullptr;
    explicit LayerRef(int i) : id(i) {}
    Layer* get() {
        std::vector<Layer>& all = R->layers;
        Layer* base = all.data();
        if (cur && (size_t)(cur - base) < all.size() && cur->id == id) return cur;
        cur = layer_by_id(id);
        return cur;
    }
};

static void draw_baked(int id, TileBake& b) {
    size_t n = b.ents.size();
    size_t i = 0;
    LayerRef ref(id);
    while (i < n) {
        if (b.ents[i].page >= 0) {
            i = tile_bake_run(g_tiles.pass, b, i);
            continue;
        }
        int eid = b.ents[i++].id;
        Layer* cur = ref.get();
        if (!cur) return;
        Element* e = element_by_id(eid);
        if (e && e->layer == id) draw_element(*cur, *e);
        cur = ref.get();
        if (!cur) return;
        if (tile_bake_stale(b, *cur)) {
            for (; i < n; i++) {
                cur = ref.get();
                if (!cur) return;
                e = element_by_id(b.ents[i].id);
                if (e && e->layer == id) draw_element(*cur, *e);
            }
            return;
        }
    }
}

void draw_layers() {
    Frame f{&R->global_self, &R->global_self, nullptr, nullptr, 0, -1, 0};
    tile_bake_enter();
    std::vector<int> order;
    order.reserve(R->layers.size());
    for (const Layer& l : R->layers) order.push_back(l.id);
    for (int id : order) {
        Layer* l = layer_by_id(id);
        if (!l || !l->visible) continue;
        if (callable(l->script_begin)) call_value(f, l->script_begin, nullptr, 0);
        l = layer_by_id(id);
        if (!l) continue;
        view_bounds_f(g_tiles.x0, g_tiles.y0, g_tiles.x1, g_tiles.y1);
        g_tiles.cull = draw_cullable();
        tile_pass_begin(g_tiles.pass, *l);
        TileBake* bake = tile_bake_get(g_tiles.pass, *l);
        if (bake) {
            bake->busy = true;
            draw_baked(id, *bake);
            bake->busy = false;
        } else {
            std::vector<int> els = l->elements;
            LayerRef ref(id);
            for (int eid : els) {
                Layer* cur = ref.get();
                if (!cur) break;
                Element* e = element_by_id(eid);
                if (e && e->layer == id) draw_element(*cur, *e);
            }
        }
        l = layer_by_id(id);
        if (l && callable(l->script_end)) call_value(f, l->script_end, nullptr, 0);
    }
    tile_bake_leave();
}

int camera_create(double x, double y, double w, double h) {
    Camera c;
    c.alive = true;
    c.x = x;
    c.y = y;
    c.w = w;
    c.h = h;
    for (size_t i = 0; i < R->cameras.size(); i++) {
        if (!R->cameras[i].alive) {
            R->cameras[i] = c;
            return (int)i;
        }
    }
    R->cameras.push_back(c);
    return (int)R->cameras.size() - 1;
}

Camera* camera_get(int id) {
    if (id < 0 || id >= (int)R->cameras.size() || !R->cameras[id].alive) return nullptr;
    return &R->cameras[id];
}

void cameras_follow() {
    if (!R->views_enabled) return;
    for (auto& v : R->views) {
        Camera* c = camera_get(v.camera);
        if (!v.visible || !c || c->target < 0) continue;
        Instance* t = c->target >= FIRST_ID ? find_instance(c->target) : first_of(c->target);
        if (!t) continue;
        double nx = c->x, ny = c->y;
        if (2 * c->hborder >= c->w) nx = t->x - c->w / 2;
        else if (t->x - c->hborder < c->x) nx = t->x - c->hborder;
        else if (t->x + c->hborder > c->x + c->w) nx = t->x + c->hborder - c->w;
        if (2 * c->vborder >= c->h) ny = t->y - c->h / 2;
        else if (t->y - c->vborder < c->y) ny = t->y - c->vborder;
        else if (t->y + c->vborder > c->y + c->h) ny = t->y + c->vborder - c->h;
        nx = std::max(0.0, std::min(nx, (double)R->room_w - c->w));
        ny = std::max(0.0, std::min(ny, (double)R->room_h - c->h));
        if (c->hspeed >= 0) nx = c->x + std::max(-c->hspeed, std::min(c->hspeed, nx - c->x));
        if (c->vspeed >= 0) ny = c->y + std::max(-c->vspeed, std::min(c->vspeed, ny - c->y));
        c->x = nx;
        c->y = ny;
    }
}

static Value v_layer_create(Frame&, Value* a, int n) {
    std::string name = n > 1 && a[1].is_str() ? a[1].str() : "";
    Layer& l = add_layer(name, n > 0 ? num(a[0]) : 0, false);
    if (name.empty()) l.name = "_layer_" + std::to_string(l.id);
    return Value((double)l.id);
}

static Value v_layer_destroy(Frame&, Value* a, int) {
    Layer* l = layer_of(a[0]);
    if (!l) return Value(0.0);
    int id = l->id;
    g_tile_gen++;
    for (int eid : std::vector<int>(l->elements)) {
        Element* e = element_by_id(eid);
        if (e && e->type == EL_INSTANCE) {
            if (Instance* i = find_instance(e->inst)) {
                i->element = 0;
                i->layer = -1;
                destroy_instance(i, true);
            }
        }
        R->elements.erase(eid);
    }
    R->layers.erase(std::remove_if(R->layers.begin(), R->layers.end(), [&](const Layer& x) { return x.id == id; }), R->layers.end());
    return Value(0.0);
}

static Value v_layer_exists(Frame&, Value* a, int) { return Value(layer_of(a[0]) != nullptr); }

static Value v_layer_get_id(Frame&, Value* a, int) {
    Layer* l = layer_of(a[0]);
    return Value(l ? (double)l->id : -1.0);
}

static Value v_layer_get_id_at_depth(Frame&, Value* a, int) {
    Value out = new_array_value(0);
    auto& items = array_items(out.a);
    for (const Layer& l : R->layers) {
        if (l.depth == num(a[0])) items.push_back(Value((double)l.id));
    }
    if (items.empty()) items.push_back(Value(-1.0));
    return out;
}

static Value v_layer_get_name(Frame&, Value* a, int) {
    Layer* l = layer_of(a[0]);
    return Value(l ? l->name : std::string());
}

static Value v_layer_get_depth(Frame&, Value* a, int) {
    Layer* l = layer_of(a[0]);
    return Value(l ? l->depth : 0.0);
}

static Value v_layer_depth(Frame&, Value* a, int) {
    Layer* l = layer_of(a[0]);
    if (!l) return Value(0.0);
    l->depth = num(a[1]);
    int id = l->id;
    sort_layers();
    for (int eid : layer_by_id(id)->elements) {
        Element* e = element_by_id(eid);
        if (e && e->type == EL_INSTANCE) {
            if (Instance* i = find_instance(e->inst)) i->depth = num(a[1]);
        }
    }
    return Value(0.0);
}

static Value v_layer_get_visible(Frame&, Value* a, int) {
    Layer* l = layer_of(a[0]);
    return Value(l && l->visible);
}

static Value v_layer_set_visible(Frame&, Value* a, int) {
    if (Layer* l = layer_of(a[0])) l->visible = a[1].truthy();
    return Value(0.0);
}

static Value v_layer_x(Frame&, Value* a, int) {
    if (Layer* l = layer_of(a[0])) l->x = num(a[1]);
    return Value(0.0);
}

static Value v_layer_y(Frame&, Value* a, int) {
    if (Layer* l = layer_of(a[0])) l->y = num(a[1]);
    return Value(0.0);
}

static Value v_layer_hspeed(Frame&, Value* a, int) {
    if (Layer* l = layer_of(a[0])) l->hspeed = num(a[1]);
    return Value(0.0);
}

static Value v_layer_vspeed(Frame&, Value* a, int) {
    if (Layer* l = layer_of(a[0])) l->vspeed = num(a[1]);
    return Value(0.0);
}

static Value v_layer_get_x(Frame&, Value* a, int) {
    Layer* l = layer_of(a[0]);
    return Value(l ? l->x : 0.0);
}

static Value v_layer_get_y(Frame&, Value* a, int) {
    Layer* l = layer_of(a[0]);
    return Value(l ? l->y : 0.0);
}

static Value v_layer_get_hspeed(Frame&, Value* a, int) {
    Layer* l = layer_of(a[0]);
    return Value(l ? l->hspeed : 0.0);
}

static Value v_layer_get_vspeed(Frame&, Value* a, int) {
    Layer* l = layer_of(a[0]);
    return Value(l ? l->vspeed : 0.0);
}

static Value v_layer_get_all(Frame&, Value*, int) {
    Value out = new_array_value(0);
    auto& items = array_items(out.a);
    for (const Layer& l : R->layers) items.push_back(Value((double)l.id));
    return out;
}

static Value v_layer_get_all_elements(Frame&, Value* a, int) {
    Value out = new_array_value(0);
    auto& items = array_items(out.a);
    if (Layer* l = layer_of(a[0])) {
        for (int id : l->elements) items.push_back(Value((double)id));
    }
    return out;
}

static Value v_layer_get_element_type(Frame&, Value* a, int) {
    Element* e = element_by_id(a[0].as_int());
    return Value(e ? (double)e->type : 0.0);
}

static Value v_layer_get_element_layer(Frame&, Value* a, int) {
    Element* e = element_by_id(a[0].as_int());
    return Value(e ? (double)e->layer : -1.0);
}

static Value v_layer_element_move(Frame&, Value* a, int) {
    Element* e = element_by_id(a[0].as_int());
    Layer* l = layer_of(a[1]);
    if (!e || !l) return Value(0.0);
    unlink_element(e->id);
    e->layer = l->id;
    l->elements.push_back(e->id);
    l->tgen++;
    if (e->type == EL_INSTANCE) {
        if (Instance* i = find_instance(e->inst)) {
            i->layer = l->id;
            i->depth = l->depth;
        }
    }
    return Value(0.0);
}

static Value v_layer_instance_get_instance(Frame&, Value* a, int) {
    Element* e = element_by_id(a[0].as_int());
    return Value(e && e->type == EL_INSTANCE ? (double)e->inst : (double)NOONE);
}

static Value v_layer_force_draw_depth(Frame&, Value* a, int n) {
    g_force_depth = n > 0 && a[0].truthy();
    g_forced_depth = n > 1 ? num(a[1]) : 0;
    return Value(0.0);
}

static Value v_layer_script_begin(Frame&, Value* a, int) {
    if (Layer* l = layer_of(a[0])) l->script_begin = a[1];
    return Value(0.0);
}

static Value v_layer_script_end(Frame&, Value* a, int) {
    if (Layer* l = layer_of(a[0])) l->script_end = a[1];
    return Value(0.0);
}

static Value v_layer_shader(Frame&, Value* a, int) {
    if (Layer* l = layer_of(a[0])) l->shader = a[1].as_int();
    return Value(0.0);
}

static Element* typed(const Value& v, int type) {
    Element* e = element_by_id(v.as_int());
    return e && e->type == type ? e : nullptr;
}

static Element* layer_first(const Value& layer, int type) {
    Layer* l = layer_of(layer);
    if (!l) return nullptr;
    for (int id : l->elements) {
        Element* e = element_by_id(id);
        if (e && e->type == type) return e;
    }
    return nullptr;
}

static Value v_layer_background_get_id(Frame&, Value* a, int) {
    Element* e = layer_first(a[0], EL_BACKGROUND);
    return Value(e ? (double)e->id : -1.0);
}

static Value v_layer_background_create(Frame&, Value* a, int) {
    Layer* l = layer_of(a[0]);
    if (!l) return Value(-1.0);
    Element& e = new_element(*l, EL_BACKGROUND);
    e.asset = a[1].as_int();
    return Value((double)e.id);
}

static Value v_layer_element_destroy(Frame&, Value* a, int) {
    drop_element(a[0].as_int());
    return Value(0.0);
}

static Value v_layer_background_exists(Frame&, Value* a, int) {
    Layer* l = layer_of(a[0]);
    Element* e = typed(a[1], EL_BACKGROUND);
    return Value(l && e && e->layer == l->id);
}

#define BG_SET(fname, field, expr)                         \
    static Value fname(Frame&, Value* a, int) {            \
        if (Element* e = typed(a[0], EL_BACKGROUND)) {     \
            g_anim_serial++;                               \
            e->field = expr;                               \
        }                                                  \
        return Value(0.0);                                 \
    }
#define BG_GET(fname, expr, none)                              \
    static Value fname(Frame&, Value* a, int) {                \
        Element* e = typed(a[0], EL_BACKGROUND);               \
        return e ? Value(expr) : Value(none);                  \
    }

BG_SET(v_layer_background_alpha, alpha, num(a[1]))
BG_SET(v_layer_background_blend, blend, col(a[1]))
BG_SET(v_layer_background_change, asset, a[1].as_int())
BG_SET(v_layer_background_sprite, asset, a[1].as_int())
BG_SET(v_layer_background_htiled, htiled, a[1].truthy())
BG_SET(v_layer_background_vtiled, vtiled, a[1].truthy())
BG_SET(v_layer_background_stretch, stretch, a[1].truthy())
BG_SET(v_layer_background_visible, visible, a[1].truthy())
BG_SET(v_layer_background_index, index, num(a[1]))
BG_SET(v_layer_background_speed, speed, num(a[1]))
BG_SET(v_layer_background_xscale, xscale, num(a[1]))
BG_SET(v_layer_background_yscale, yscale, num(a[1]))
BG_GET(v_layer_background_get_alpha, e->alpha, 0.0)
BG_GET(v_layer_background_get_blend, (double)e->blend, 0.0)
BG_GET(v_layer_background_get_sprite, (double)e->asset, -1.0)
BG_GET(v_layer_background_get_index, e->index, 0.0)
BG_GET(v_layer_background_get_htiled, e->htiled, false)
BG_GET(v_layer_background_get_vtiled, e->vtiled, false)
BG_GET(v_layer_background_get_stretch, e->stretch, false)
BG_GET(v_layer_background_get_xscale, e->xscale, 1.0)
BG_GET(v_layer_background_get_yscale, e->yscale, 1.0)

static Value v_layer_sprite_get_id(Frame&, Value* a, int) {
    Layer* l = layer_of(a[0]);
    if (!l) return Value(-1.0);
    for (int id : l->elements) {
        Element* e = element_by_id(id);
        if (!e || e->type != EL_SPRITE) continue;
        if (a[1].is_str() || e->asset == a[1].as_int()) return Value((double)e->id);
    }
    return Value(-1.0);
}

static Value v_layer_sprite_create(Frame&, Value* a, int) {
    Layer* l = layer_of(a[0]);
    if (!l) return Value(-1.0);
    Element& e = new_element(*l, EL_SPRITE);
    e.x = num(a[1]);
    e.y = num(a[2]);
    e.asset = a[3].as_int();
    e.speed = 1;
    e.speed_type = 1;
    return Value((double)e.id);
}

static Value v_layer_sprite_exists(Frame&, Value* a, int) {
    Layer* l = layer_of(a[0]);
    Element* e = typed(a[1], EL_SPRITE);
    return Value(l && e && e->layer == l->id);
}

#define SP_SET(fname, field, expr)                     \
    static Value fname(Frame&, Value* a, int) {        \
        if (Element* e = typed(a[0], EL_SPRITE)) {     \
            g_anim_serial++;                           \
            e->field = expr;                           \
        }                                              \
        return Value(0.0);                             \
    }
#define SP_GET(fname, expr, none)                          \
    static Value fname(Frame&, Value* a, int) {            \
        Element* e = typed(a[0], EL_SPRITE);               \
        return e ? Value(expr) : Value(none);              \
    }

SP_SET(v_layer_sprite_alpha, alpha, num(a[1]))
SP_SET(v_layer_sprite_blend, blend, col(a[1]))
SP_SET(v_layer_sprite_change, asset, a[1].as_int())
SP_SET(v_layer_sprite_index, index, num(a[1]))
SP_SET(v_layer_sprite_speed, speed, num(a[1]))
SP_SET(v_layer_sprite_x, x, num(a[1]))
SP_SET(v_layer_sprite_y, y, num(a[1]))
SP_SET(v_layer_sprite_xscale, xscale, num(a[1]))
SP_SET(v_layer_sprite_yscale, yscale, num(a[1]))
SP_SET(v_layer_sprite_angle, angle, num(a[1]))
SP_GET(v_layer_sprite_get_alpha, e->alpha, 0.0)
SP_GET(v_layer_sprite_get_angle, e->angle, 0.0)
SP_GET(v_layer_sprite_get_blend, (double)e->blend, 0.0)
SP_GET(v_layer_sprite_get_index, e->index, 0.0)
SP_GET(v_layer_sprite_get_speed, e->speed, 0.0)
SP_GET(v_layer_sprite_get_sprite, (double)e->asset, -1.0)
SP_GET(v_layer_sprite_get_x, e->x, 0.0)
SP_GET(v_layer_sprite_get_y, e->y, 0.0)
SP_GET(v_layer_sprite_get_xscale, e->xscale, 1.0)
SP_GET(v_layer_sprite_get_yscale, e->yscale, 1.0)

static Value v_layer_tile_alpha(Frame&, Value* a, int) {
    g_tile_gen++;
    if (Element* e = typed(a[0], EL_TILE)) e->alpha = num(a[1]);
    return Value(0.0);
}

static Value v_layer_tile_visible(Frame&, Value* a, int) {
    g_tile_gen++;
    if (Element* e = typed(a[0], EL_TILE)) e->visible = a[1].truthy();
    return Value(0.0);
}

static Value v_layer_tile_x(Frame&, Value* a, int) {
    g_tile_gen++;
    if (Element* e = typed(a[0], EL_TILE)) e->x = num(a[1]);
    return Value(0.0);
}

static Value v_layer_tile_y(Frame&, Value* a, int) {
    g_tile_gen++;
    if (Element* e = typed(a[0], EL_TILE)) e->y = num(a[1]);
    return Value(0.0);
}

static Value v_layer_tile_get_x(Frame&, Value* a, int) {
    Element* e = typed(a[0], EL_TILE);
    return Value(e ? e->x : 0.0);
}

static Value v_layer_tile_get_y(Frame&, Value* a, int) {
    Element* e = typed(a[0], EL_TILE);
    return Value(e ? e->y : 0.0);
}

static Value v_layer_tilemap_get_id(Frame&, Value* a, int) {
    Element* e = layer_first(a[0], EL_TILEMAP);
    return Value(e ? (double)e->id : -1.0);
}

static Value v_tilemap_get(Frame&, Value* a, int) {
    Element* e = typed(a[0], EL_TILEMAP);
    int x = inum(a[1]), y = inum(a[2]);
    if (!e || x < 0 || y < 0 || x >= e->w || y >= e->h || e->cells.empty()) return Value(-1.0);
    return Value((double)e->cells[(size_t)y * e->w + x]);
}

static Value v_tilemap_set(Frame&, Value* a, int) {
    Element* e = typed(a[0], EL_TILEMAP);
    int x = inum(a[2]), y = inum(a[3]);
    if (!e || x < 0 || y < 0 || x >= e->w || y >= e->h) return Value(false);
    if (e->cells.size() != (size_t)e->w * e->h) e->cells.assign((size_t)e->w * e->h, 0);
    e->cells[(size_t)y * e->w + x] = (uint32_t)a[1].integer();
    return Value(true);
}

static bool cell_at(Element* e, double px, double py, int& cx, int& cy) {
    if (!e || e->asset < 0 || e->asset >= (int)R->game->backgrounds.size()) return false;
    const Background& b = R->game->backgrounds[e->asset];
    if (b.tile_w <= 0 || b.tile_h <= 0) return false;
    Layer* l = layer_by_id(e->layer);
    double ox = e->x + (l ? l->x : 0), oy = e->y + (l ? l->y : 0);
    cx = (int)std::floor((px - ox) / b.tile_w);
    cy = (int)std::floor((py - oy) / b.tile_h);
    return cx >= 0 && cy >= 0 && cx < e->w && cy < e->h;
}

static Value v_tilemap_get_at_pixel(Frame&, Value* a, int) {
    Element* e = typed(a[0], EL_TILEMAP);
    int cx, cy;
    if (!cell_at(e, num(a[1]), num(a[2]), cx, cy) || e->cells.empty()) return Value(-1.0);
    return Value((double)e->cells[(size_t)cy * e->w + cx]);
}

static Value v_tilemap_set_at_pixel(Frame&, Value* a, int) {
    Element* e = typed(a[0], EL_TILEMAP);
    int cx, cy;
    if (!cell_at(e, num(a[2]), num(a[3]), cx, cy)) return Value(false);
    if (e->cells.size() != (size_t)e->w * e->h) e->cells.assign((size_t)e->w * e->h, 0);
    e->cells[(size_t)cy * e->w + cx] = (uint32_t)a[1].integer();
    return Value(true);
}

static Value v_tilemap_get_cell_x_at_pixel(Frame&, Value* a, int) {
    int cx, cy;
    return Value(cell_at(typed(a[0], EL_TILEMAP), num(a[1]), num(a[2]), cx, cy) ? (double)cx : -1.0);
}

static Value v_tilemap_get_cell_y_at_pixel(Frame&, Value* a, int) {
    int cx, cy;
    return Value(cell_at(typed(a[0], EL_TILEMAP), num(a[1]), num(a[2]), cx, cy) ? (double)cy : -1.0);
}

static Value v_tilemap_get_width(Frame&, Value* a, int) {
    Element* e = typed(a[0], EL_TILEMAP);
    return Value(e ? (double)e->w : 0.0);
}

static Value v_tilemap_get_height(Frame&, Value* a, int) {
    Element* e = typed(a[0], EL_TILEMAP);
    return Value(e ? (double)e->h : 0.0);
}

static Value v_tilemap_get_tileset(Frame&, Value* a, int) {
    Element* e = typed(a[0], EL_TILEMAP);
    return Value(e ? (double)e->asset : -1.0);
}

static Value v_tilemap_get_tile_width(Frame&, Value* a, int) {
    Element* e = typed(a[0], EL_TILEMAP);
    if (!e || e->asset < 0 || e->asset >= (int)R->game->backgrounds.size()) return Value(0.0);
    return Value((double)R->game->backgrounds[e->asset].tile_w);
}

static Value v_tilemap_get_x(Frame&, Value* a, int) {
    Element* e = typed(a[0], EL_TILEMAP);
    return Value(e ? e->x : 0.0);
}

static Value v_tilemap_x(Frame&, Value* a, int) {
    if (Element* e = typed(a[0], EL_TILEMAP)) e->x = num(a[1]);
    return Value(0.0);
}

static Value v_tilemap_get_frame(Frame&, Value* a, int) {
    Element* e = typed(a[0], EL_TILEMAP);
    if (!e || e->asset < 0 || e->asset >= (int)R->game->backgrounds.size()) return Value(0.0);
    const Background& b = R->game->backgrounds[e->asset];
    if (b.tile_frames <= 1 || b.frame_us <= 0) return Value(0.0);
    double fps = R->game->fps > 0 ? R->game->fps : 30;
    uint64_t us = (uint64_t)((double)R->steps * 1000000.0 / fps);
    return Value((double)((us / (uint64_t)b.frame_us) % (uint64_t)b.tile_frames));
}

static Value v_tile_get_index(Frame&, Value* a, int) { return Value((double)((uint32_t)a[0].integer() & TILE_INDEX)); }
static Value v_tile_get_flip(Frame&, Value* a, int) { return Value(((uint32_t)a[0].integer() & TILE_FLIP) != 0); }
static Value v_tile_get_mirror(Frame&, Value* a, int) { return Value(((uint32_t)a[0].integer() & TILE_MIRROR) != 0); }
static Value v_tile_get_rotate(Frame&, Value* a, int) { return Value(((uint32_t)a[0].integer() & TILE_ROTATE) != 0); }

static Value v_tile_set_index(Frame&, Value* a, int) {
    uint32_t t = (uint32_t)a[0].integer();
    return Value((double)((t & ~TILE_INDEX) | ((uint32_t)a[1].integer() & TILE_INDEX)));
}

static Value v_tile_set_flip(Frame&, Value* a, int) {
    uint32_t t = (uint32_t)a[0].integer();
    return Value((double)(a[1].truthy() ? (t | TILE_FLIP) : (t & ~TILE_FLIP)));
}

static Value v_draw_tilemap(Frame&, Value* a, int) {
    if (Element* e = typed(a[0], EL_TILEMAP)) {
        if ((size_t)e->w * e->h == e->cells.size()) draw_tilemap_at(*e, num(a[1]), num(a[2]));
    }
    return Value(0.0);
}

static Value v_draw_tile(Frame&, Value* a, int) {
    draw_tile_cell(a[0].as_int(), (uint32_t)a[1].integer(), num(a[3]), num(a[4]), 0xFFFFFF, 1);
    return Value(0.0);
}

static Value v_instance_create_depth(Frame&, Value* a, int) {
    int obj = a[3].as_int();
    if (obj < 0 || obj >= (int)R->game->objects.size()) return Value((double)NOONE);
    Instance* i = create_instance(num(a[0]), num(a[1]), obj, false);
    if (!i) return Value((double)NOONE);
    layers_set_depth(i, num(a[2]));
    perform_event(i, i, EV_CREATE, 0);
    return Value((double)i->id);
}

static Value v_instance_create_layer(Frame&, Value* a, int) {
    int obj = a[3].as_int();
    Layer* l = layer_of(a[2]);
    if (!l || obj < 0 || obj >= (int)R->game->objects.size()) return Value((double)NOONE);
    int lid = l->id;
    Instance* i = create_instance(num(a[0]), num(a[1]), obj, false);
    if (!i) return Value((double)NOONE);
    layers_place(i, lid);
    perform_event(i, i, EV_CREATE, 0);
    return Value((double)i->id);
}

static Value v_instance_deactivate_layer(Frame&, Value* a, int) {
    Layer* l = layer_of(a[0]);
    if (!l) return Value(false);
    for (int id : l->elements) {
        Element* e = element_by_id(id);
        if (!e || e->type != EL_INSTANCE) continue;
        auto it = R->by_id.find(e->inst);
        if (it != R->by_id.end()) it->second->active = false;
    }
    return Value(true);
}

static Value v_camera_create(Frame&, Value*, int) { return Value((double)camera_create(0, 0, 0, 0)); }

static Value v_camera_create_view(Frame&, Value* a, int n) {
    int id = camera_create(num(a[0]), num(a[1]), num(a[2]), num(a[3]));
    Camera* c = camera_get(id);
    if (n > 4) c->angle = num(a[4]);
    if (n > 5) c->target = a[5].as_int();
    if (n > 6) c->hspeed = num(a[6]);
    if (n > 7) c->vspeed = num(a[7]);
    if (n > 8) c->hborder = num(a[8]);
    if (n > 9) c->vborder = num(a[9]);
    return Value((double)id);
}

static Value v_camera_destroy(Frame&, Value* a, int) {
    if (Camera* c = camera_get(a[0].as_int())) c->alive = false;
    return Value(0.0);
}

static Value v_camera_get_active(Frame&, Value*, int) {
    if (!R->views_enabled) return Value(-1.0);
    return Value((double)R->views[R->view_current].camera);
}

static Value v_camera_get_default(Frame&, Value*, int) { return Value((double)R->views[0].camera); }

static Value v_camera_apply(Frame&, Value* a, int) {
    apply_camera(a[0].as_int());
    return Value(0.0);
}

#define CAM_GET(fname, expr)                             \
    static Value fname(Frame&, Value* a, int) {          \
        Camera* c = camera_get(a[0].as_int());           \
        return Value(c ? (double)(expr) : -1.0);         \
    }

CAM_GET(v_camera_get_view_x, c->x)
CAM_GET(v_camera_get_view_y, c->y)
CAM_GET(v_camera_get_view_width, c->w)
CAM_GET(v_camera_get_view_height, c->h)
CAM_GET(v_camera_get_view_angle, c->angle)
CAM_GET(v_camera_get_view_target, c->target)
CAM_GET(v_camera_get_view_border_x, c->hborder)
CAM_GET(v_camera_get_view_border_y, c->vborder)
CAM_GET(v_camera_get_view_speed_x, c->hspeed)
CAM_GET(v_camera_get_view_speed_y, c->vspeed)

static Value v_camera_set_view_pos(Frame&, Value* a, int) {
    if (Camera* c = camera_get(a[0].as_int())) {
        c->x = num(a[1]);
        c->y = num(a[2]);
    }
    return Value(0.0);
}

static Value v_camera_set_view_size(Frame&, Value* a, int) {
    if (Camera* c = camera_get(a[0].as_int())) {
        c->w = num(a[1]);
        c->h = num(a[2]);
    }
    return Value(0.0);
}

static Value v_camera_set_view_angle(Frame&, Value* a, int) {
    if (Camera* c = camera_get(a[0].as_int())) c->angle = num(a[1]);
    return Value(0.0);
}

static Value v_camera_set_view_target(Frame&, Value* a, int) {
    if (Camera* c = camera_get(a[0].as_int())) c->target = a[1].as_int();
    return Value(0.0);
}

static Value v_camera_set_view_border(Frame&, Value* a, int) {
    if (Camera* c = camera_get(a[0].as_int())) {
        c->hborder = num(a[1]);
        c->vborder = num(a[2]);
    }
    return Value(0.0);
}

static Value v_camera_set_view_speed(Frame&, Value* a, int) {
    if (Camera* c = camera_get(a[0].as_int())) {
        c->hspeed = num(a[1]);
        c->vspeed = num(a[2]);
    }
    return Value(0.0);
}

static Value v_room_get_camera(Frame&, Value* a, int) {
    int view = a[1].as_int();
    if (a[0].as_int() != R->room || view < 0 || view >= 8) return Value(-1.0);
    return Value((double)R->views[view].camera);
}

static ViewState* view_of(const Value& v) {
    int k = v.as_int();
    return k >= 0 && k < 8 ? &R->views[k] : nullptr;
}

static Value v_view_get_camera(Frame&, Value* a, int) {
    ViewState* v = view_of(a[0]);
    return Value(v ? (double)v->camera : -1.0);
}

static Value v_view_set_camera(Frame&, Value* a, int) {
    if (ViewState* v = view_of(a[0])) v->camera = a[1].as_int();
    return Value(0.0);
}

static Value v_view_get_visible(Frame&, Value* a, int) {
    ViewState* v = view_of(a[0]);
    return Value(v && v->visible);
}

static Value v_view_set_visible(Frame&, Value* a, int) {
    if (ViewState* v = view_of(a[0])) v->visible = a[1].truthy();
    return Value(0.0);
}

#define PORT_FN(get, set, field)                         \
    static Value get(Frame&, Value* a, int) {            \
        ViewState* v = view_of(a[0]);                    \
        return Value(v ? v->field : 0.0);                \
    }                                                    \
    static Value set(Frame&, Value* a, int) {            \
        if (ViewState* v = view_of(a[0])) v->field = num(a[1]); \
        return Value(0.0);                               \
    }

PORT_FN(v_view_get_xport, v_view_set_xport, px)
PORT_FN(v_view_get_yport, v_view_set_yport, py)
PORT_FN(v_view_get_wport, v_view_set_wport, pw)
PORT_FN(v_view_get_hport, v_view_set_hport, ph)

static Value v_view_get_surface_id(Frame&, Value* a, int) {
    ViewState* v = view_of(a[0]);
    return Value(v ? (double)v->surface : -1.0);
}

static Value v_view_set_surface_id(Frame&, Value* a, int) {
    if (ViewState* v = view_of(a[0])) v->surface = a[1].as_int();
    return Value(0.0);
}

void add_layers(std::vector<Native>& out) {
    static const Native list[] = {
        {"layer_create", v_layer_create},
        {"layer_destroy", v_layer_destroy},
        {"layer_exists", v_layer_exists},
        {"layer_get_id", v_layer_get_id},
        {"layer_get_id_at_depth", v_layer_get_id_at_depth},
        {"layer_get_name", v_layer_get_name},
        {"layer_get_depth", v_layer_get_depth},
        {"layer_depth", v_layer_depth},
        {"layer_get_visible", v_layer_get_visible},
        {"layer_set_visible", v_layer_set_visible},
        {"layer_x", v_layer_x},
        {"layer_y", v_layer_y},
        {"layer_hspeed", v_layer_hspeed},
        {"layer_vspeed", v_layer_vspeed},
        {"layer_get_x", v_layer_get_x},
        {"layer_get_y", v_layer_get_y},
        {"layer_get_hspeed", v_layer_get_hspeed},
        {"layer_get_vspeed", v_layer_get_vspeed},
        {"layer_get_all", v_layer_get_all},
        {"layer_get_all_elements", v_layer_get_all_elements},
        {"layer_get_element_type", v_layer_get_element_type},
        {"layer_get_element_layer", v_layer_get_element_layer},
        {"layer_element_move", v_layer_element_move},
        {"layer_instance_get_instance", v_layer_instance_get_instance},
        {"layer_force_draw_depth", v_layer_force_draw_depth},
        {"layer_script_begin", v_layer_script_begin},
        {"layer_script_end", v_layer_script_end},
        {"layer_shader", v_layer_shader},
        {"layer_background_get_id", v_layer_background_get_id},
        {"layer_background_create", v_layer_background_create},
        {"layer_background_destroy", v_layer_element_destroy},
        {"layer_background_exists", v_layer_background_exists},
        {"layer_background_alpha", v_layer_background_alpha},
        {"layer_background_blend", v_layer_background_blend},
        {"layer_background_change", v_layer_background_change},
        {"layer_background_sprite", v_layer_background_sprite},
        {"layer_background_htiled", v_layer_background_htiled},
        {"layer_background_vtiled", v_layer_background_vtiled},
        {"layer_background_stretch", v_layer_background_stretch},
        {"layer_background_visible", v_layer_background_visible},
        {"layer_background_index", v_layer_background_index},
        {"layer_background_speed", v_layer_background_speed},
        {"layer_background_xscale", v_layer_background_xscale},
        {"layer_background_yscale", v_layer_background_yscale},
        {"layer_background_get_alpha", v_layer_background_get_alpha},
        {"layer_background_get_blend", v_layer_background_get_blend},
        {"layer_background_get_sprite", v_layer_background_get_sprite},
        {"layer_background_get_index", v_layer_background_get_index},
        {"layer_background_get_htiled", v_layer_background_get_htiled},
        {"layer_background_get_vtiled", v_layer_background_get_vtiled},
        {"layer_background_get_stretch", v_layer_background_get_stretch},
        {"layer_background_get_xscale", v_layer_background_get_xscale},
        {"layer_background_get_yscale", v_layer_background_get_yscale},
        {"layer_sprite_get_id", v_layer_sprite_get_id},
        {"layer_sprite_create", v_layer_sprite_create},
        {"layer_sprite_destroy", v_layer_element_destroy},
        {"layer_sprite_exists", v_layer_sprite_exists},
        {"layer_sprite_alpha", v_layer_sprite_alpha},
        {"layer_sprite_blend", v_layer_sprite_blend},
        {"layer_sprite_change", v_layer_sprite_change},
        {"layer_sprite_index", v_layer_sprite_index},
        {"layer_sprite_speed", v_layer_sprite_speed},
        {"layer_sprite_x", v_layer_sprite_x},
        {"layer_sprite_y", v_layer_sprite_y},
        {"layer_sprite_xscale", v_layer_sprite_xscale},
        {"layer_sprite_yscale", v_layer_sprite_yscale},
        {"layer_sprite_angle", v_layer_sprite_angle},
        {"layer_sprite_get_alpha", v_layer_sprite_get_alpha},
        {"layer_sprite_get_angle", v_layer_sprite_get_angle},
        {"layer_sprite_get_blend", v_layer_sprite_get_blend},
        {"layer_sprite_get_index", v_layer_sprite_get_index},
        {"layer_sprite_get_speed", v_layer_sprite_get_speed},
        {"layer_sprite_get_sprite", v_layer_sprite_get_sprite},
        {"layer_sprite_get_x", v_layer_sprite_get_x},
        {"layer_sprite_get_y", v_layer_sprite_get_y},
        {"layer_sprite_get_xscale", v_layer_sprite_get_xscale},
        {"layer_sprite_get_yscale", v_layer_sprite_get_yscale},
        {"layer_tile_alpha", v_layer_tile_alpha},
        {"layer_tile_visible", v_layer_tile_visible},
        {"layer_tile_x", v_layer_tile_x},
        {"layer_tile_y", v_layer_tile_y},
        {"layer_tile_get_x", v_layer_tile_get_x},
        {"layer_tile_get_y", v_layer_tile_get_y},
        {"layer_tilemap_get_id", v_layer_tilemap_get_id},
        {"tilemap_get", v_tilemap_get},
        {"tilemap_set", v_tilemap_set},
        {"tilemap_get_at_pixel", v_tilemap_get_at_pixel},
        {"tilemap_set_at_pixel", v_tilemap_set_at_pixel},
        {"tilemap_get_cell_x_at_pixel", v_tilemap_get_cell_x_at_pixel},
        {"tilemap_get_cell_y_at_pixel", v_tilemap_get_cell_y_at_pixel},
        {"tilemap_get_width", v_tilemap_get_width},
        {"tilemap_get_height", v_tilemap_get_height},
        {"tilemap_get_tileset", v_tilemap_get_tileset},
        {"tilemap_get_tile_width", v_tilemap_get_tile_width},
        {"tilemap_get_x", v_tilemap_get_x},
        {"tilemap_x", v_tilemap_x},
        {"tilemap_get_frame", v_tilemap_get_frame},
        {"tile_get_index", v_tile_get_index},
        {"tile_get_flip", v_tile_get_flip},
        {"tile_get_mirror", v_tile_get_mirror},
        {"tile_get_rotate", v_tile_get_rotate},
        {"tile_set_index", v_tile_set_index},
        {"tile_set_flip", v_tile_set_flip},
        {"draw_tilemap", v_draw_tilemap},
        {"draw_tile", v_draw_tile},
        {"instance_create_depth", v_instance_create_depth},
        {"instance_create_layer", v_instance_create_layer},
        {"instance_deactivate_layer", v_instance_deactivate_layer},
        {"camera_create", v_camera_create},
        {"camera_create_view", v_camera_create_view},
        {"camera_destroy", v_camera_destroy},
        {"camera_get_active", v_camera_get_active},
        {"camera_get_default", v_camera_get_default},
        {"camera_apply", v_camera_apply},
        {"camera_get_view_x", v_camera_get_view_x},
        {"camera_get_view_y", v_camera_get_view_y},
        {"camera_get_view_width", v_camera_get_view_width},
        {"camera_get_view_height", v_camera_get_view_height},
        {"camera_get_view_angle", v_camera_get_view_angle},
        {"camera_get_view_target", v_camera_get_view_target},
        {"camera_get_view_border_x", v_camera_get_view_border_x},
        {"camera_get_view_border_y", v_camera_get_view_border_y},
        {"camera_get_view_speed_x", v_camera_get_view_speed_x},
        {"camera_get_view_speed_y", v_camera_get_view_speed_y},
        {"camera_set_view_pos", v_camera_set_view_pos},
        {"camera_set_view_size", v_camera_set_view_size},
        {"camera_set_view_angle", v_camera_set_view_angle},
        {"camera_set_view_target", v_camera_set_view_target},
        {"camera_set_view_border", v_camera_set_view_border},
        {"camera_set_view_speed", v_camera_set_view_speed},
        {"room_get_camera", v_room_get_camera},
        {"view_get_camera", v_view_get_camera},
        {"view_set_camera", v_view_set_camera},
        {"view_get_visible", v_view_get_visible},
        {"view_set_visible", v_view_set_visible},
        {"view_get_xport", v_view_get_xport},
        {"view_get_yport", v_view_get_yport},
        {"view_get_wport", v_view_get_wport},
        {"view_get_hport", v_view_get_hport},
        {"view_set_xport", v_view_set_xport},
        {"view_set_yport", v_view_set_yport},
        {"view_set_wport", v_view_set_wport},
        {"view_set_hport", v_view_set_hport},
        {"view_get_surface_id", v_view_get_surface_id},
        {"view_set_surface_id", v_view_set_surface_id},
    };
    out.insert(out.end(), std::begin(list), std::end(list));
}

}
