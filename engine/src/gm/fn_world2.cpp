#include <algorithm>
#include <cmath>
#include <unordered_map>

#include "draw.h"
#include "motion.h"
#include "natives.h"

namespace gm {

static Value v_alarm_set(Frame& f, Value* a, int) {
    int k = inum(a[0]);
    if (f.self && k >= 0 && k < 12) f.self->alarm[k] = std::trunc(num(a[1]));
    return Value(0.0);
}

static Value v_instance_copy(Frame& f, Value* a, int) {
    Instance* s = f.self;
    if (!s || s->is_struct || s->object < 0) return Value((double)NOONE);
    Instance* c = create_instance(s->x, s->y, s->object, false);
    if (!c) return Value((double)NOONE);
    c->xstart = s->xstart;
    c->ystart = s->ystart;
    c->xprevious = s->xprevious;
    c->yprevious = s->yprevious;
    c->hspeed = s->hspeed;
    c->vspeed = s->vspeed;
    c->speed = s->speed;
    c->direction = s->direction;
    c->friction = s->friction;
    c->gravity = s->gravity;
    c->gravity_direction = s->gravity_direction;
    c->sprite = s->sprite;
    c->image_index = s->image_index;
    c->image_speed = s->image_speed;
    c->image_xscale = s->image_xscale;
    c->image_yscale = s->image_yscale;
    c->image_angle = s->image_angle;
    c->image_alpha = s->image_alpha;
    c->image_blend = s->image_blend;
    c->mask = s->mask;
    c->visible = s->visible;
    c->solid = s->solid;
    c->persistent = s->persistent;
    std::copy(std::begin(s->alarm), std::end(s->alarm), std::begin(c->alarm));
    c->path = s->path;
    c->path_position = s->path_position;
    c->path_positionprevious = s->path_positionprevious;
    c->path_speed = s->path_speed;
    c->path_scale = s->path_scale;
    c->path_orientation = s->path_orientation;
    c->path_endaction = s->path_endaction;
    c->path_xstart = s->path_xstart;
    c->path_ystart = s->path_ystart;
    c->path_xoffset = s->path_xoffset;
    c->path_yoffset = s->path_yoffset;
    s->vars.each([&](int key, const Value& v) { c->vars.get(key) = v; });
    if (R->game->gms2() && layer_by_id(s->layer)) layers_place(c, s->layer);
    else layers_set_depth(c, s->depth);
    if (a[0].truthy()) {
        perform_event(c, c, EV_PRECREATE, 0);
        if (!c->dead) perform_event(c, c, EV_CREATE, 0);
    }
    return Value((double)c->id);
}

static Value v_instance_id_get(Frame&, Value* a, int) {
    int k = inum(a[0]);
    for (Instance* i : R->insts) {
        if (i->dead || !i->active) continue;
        if (k-- == 0) return Value((double)i->id);
    }
    return Value((double)NOONE);
}

static Value v_instance_nearest(Frame& f, Value* a, int) {
    double x = num(a[0]), y = num(a[1]);
    std::vector<Instance*> list;
    collect(inum(a[2]), f, list);
    Instance* best = nullptr;
    double dist = 1e10;
    for (Instance* i : list) {
        double dx = x - i->x, dy = y - i->y;
        double d = std::sqrt(dx * dx + dy * dy);
        if (d < dist) {
            dist = d;
            best = i;
        }
    }
    return Value(best ? (double)best->id : (double)NOONE);
}

static void place_hits(Frame& f, double x, double y, int target, bool all, std::vector<Instance*>& out) {
    Instance* self = f.self;
    if (!self) return;
    std::vector<Instance*> list;
    collect(target, f, list);
    double ox = self->x, oy = self->y;
    self->x = x;
    self->y = y;
    for (Instance* i : list) {
        if (i == self || !collide_instances(self, i)) continue;
        out.push_back(i);
        if (!all) break;
    }
    self->x = ox;
    self->y = oy;
}

template <class Test>
static void collision_hits(Frame& f, int target, bool notme, bool all, std::vector<Instance*>& out, Test test) {
    std::vector<Instance*> list;
    collect(target, f, list);
    for (Instance* i : list) {
        if (notme && i == f.self) continue;
        if (!test(i)) continue;
        out.push_back(i);
        if (!all) break;
    }
}

static Value first_id(const std::vector<Instance*>& hits) { return Value(hits.empty() ? (double)NOONE : (double)hits[0]->id); }

static Value fill_list(std::vector<Instance*>& hits, int list, bool ordered, double x, double y) {
    if (ordered) {
        auto dist = [&](Instance* i) { return (i->x - x) * (i->x - x) + (i->y - y) * (i->y - y); };
        std::stable_sort(hits.begin(), hits.end(), [&](Instance* p, Instance* q) { return dist(p) < dist(q); });
    }
    for (Instance* i : hits) ds_list_push(list, Value((double)i->id));
    return Value((double)hits.size());
}

static Value v_instance_place(Frame& f, Value* a, int) {
    std::vector<Instance*> hits;
    place_hits(f, num(a[0]), num(a[1]), inum(a[2]), false, hits);
    return first_id(hits);
}

static Value v_instance_place_list(Frame& f, Value* a, int) {
    double x = num(a[0]), y = num(a[1]);
    std::vector<Instance*> hits;
    place_hits(f, x, y, inum(a[2]), true, hits);
    return fill_list(hits, inum(a[3]), a[4].truthy(), x, y);
}

static Value v_position_meeting(Frame& f, Value* a, int) {
    double x = num(a[0]), y = num(a[1]);
    std::vector<Instance*> hits;
    collision_hits(f, inum(a[2]), false, false, hits, [&](Instance* i) { return collide_point(i, x, y, true); });
    return Value(!hits.empty());
}

static Value v_collision_ellipse(Frame& f, Value* a, int) {
    double x1 = num(a[0]), y1 = num(a[1]), x2 = num(a[2]), y2 = num(a[3]);
    bool prec = a[5].truthy();
    std::vector<Instance*> hits;
    collision_hits(f, inum(a[4]), a[6].truthy(), false, hits, [&](Instance* i) { return collide_ellipse(i, x1, y1, x2, y2, prec); });
    return first_id(hits);
}

static Value v_collision_rectangle_list(Frame& f, Value* a, int) {
    double x1 = num(a[0]), y1 = num(a[1]), x2 = num(a[2]), y2 = num(a[3]);
    bool prec = a[5].truthy();
    std::vector<Instance*> hits;
    collision_hits(f, inum(a[4]), a[6].truthy(), true, hits, [&](Instance* i) { return collide_rect(i, x1, y1, x2, y2, prec); });
    return fill_list(hits, inum(a[7]), a[8].truthy(), (x1 + x2) / 2, (y1 + y2) / 2);
}

static Value v_collision_circle_list(Frame& f, Value* a, int) {
    double x = num(a[0]), y = num(a[1]), r = num(a[2]);
    bool prec = a[4].truthy();
    std::vector<Instance*> hits;
    collision_hits(f, inum(a[3]), a[5].truthy(), true, hits, [&](Instance* i) { return collide_circle(i, x, y, r, prec); });
    return fill_list(hits, inum(a[6]), a[7].truthy(), x, y);
}

static Value v_collision_line_list(Frame& f, Value* a, int) {
    double x1 = num(a[0]), y1 = num(a[1]), x2 = num(a[2]), y2 = num(a[3]);
    bool prec = a[5].truthy();
    std::vector<Instance*> hits;
    collision_hits(f, inum(a[4]), a[6].truthy(), true, hits, [&](Instance* i) { return collide_line(i, x1, y1, x2, y2, prec); });
    return fill_list(hits, inum(a[7]), a[8].truthy(), x1, y1);
}

static bool place_empty(Instance* self, double x, double y) {
    double ox = self->x, oy = self->y;
    self->x = x;
    self->y = y;
    bool hit = false;
    for (Instance* i : R->insts) {
        if (i == self || i->dead || !i->active) continue;
        if (collide_instances(self, i)) {
            hit = true;
            break;
        }
    }
    self->x = ox;
    self->y = oy;
    return !hit;
}

static Value v_move_bounce_all(Frame& f, Value* a, int) {
    Instance* i = f.self;
    if (!i || i->is_struct) return Value(0.0);
    bool bounced = false;
    if (!place_empty(i, i->x, i->y)) {
        i->x = i->xprevious;
        i->y = i->yprevious;
        bounced = true;
    }
    double xx = i->x, yy = i->y;
    if (a[0].truthy()) {
        const int n = 18;
        double dir = 10.0 * std::round(i->direction / 10.0);
        double ldir = dir, rdir = dir;
        for (int k = 1; k < 2 * n; k++) {
            ldir -= 180.0 / n;
            if (place_empty(i, xx + i->speed * std::cos(ldir * M_PI / 180), yy - i->speed * std::sin(ldir * M_PI / 180))) break;
            bounced = true;
        }
        for (int k = 1; k < 2 * n; k++) {
            rdir += 180.0 / n;
            if (place_empty(i, xx + i->speed * std::cos(rdir * M_PI / 180), yy - i->speed * std::sin(rdir * M_PI / 180))) break;
            bounced = true;
        }
        if (bounced) set_direction(i, 180 + (ldir + rdir) - dir);
        return Value(0.0);
    }
    bool bh = place_empty(i, i->x + i->hspeed, i->y);
    bool bv = place_empty(i, i->x, i->y + i->vspeed);
    bool ba = place_empty(i, i->x + i->hspeed, i->y + i->vspeed);
    if ((!bh && !bv) || (bh && bv && !ba)) {
        i->hspeed = -i->hspeed;
        set_vspeed(i, -i->vspeed);
    } else if (!bh) {
        set_hspeed(i, -i->hspeed);
    } else if (!bv) {
        set_vspeed(i, -i->vspeed);
    }
    return Value(0.0);
}

static Value v_object_set_persistent(Frame&, Value* a, int) {
    int o = inum(a[0]);
    if (o >= 0 && o < (int)g_game->objects.size()) g_game->objects[o].persistent = a[1].truthy();
    return Value(0.0);
}

static Value v_path_add(Frame&, Value*, int) { return Value((double)path_create()); }

static Value v_path_add_point(Frame&, Value* a, int) {
    int p = inum(a[0]);
    if (!path_alive(p)) return Value(0.0);
    g_game->paths[p].points.push_back({(float)num(a[1]), (float)num(a[2]), (float)num(a[3])});
    path_changed(p);
    return Value(0.0);
}

static Value v_path_clear_points(Frame&, Value* a, int) {
    int p = inum(a[0]);
    if (!path_alive(p)) return Value(0.0);
    g_game->paths[p].points.clear();
    path_changed(p);
    return Value(0.0);
}

static Value v_path_delete(Frame&, Value* a, int) {
    path_destroy(inum(a[0]));
    return Value(0.0);
}

static Value v_path_exists(Frame&, Value* a, int n) { return Value(n > 0 && !a[0].is_undef() && path_alive(inum(a[0]))); }

static const PathPoint* path_point_at(const Value& path, const Value& n) {
    int p = inum(path), k = inum(n);
    if (!path_alive(p) || k < 0 || k >= (int)g_game->paths[p].points.size()) return nullptr;
    return &g_game->paths[p].points[k];
}

static Value v_path_get_point_x(Frame&, Value* a, int) {
    const PathPoint* q = path_point_at(a[0], a[1]);
    return Value(q ? (double)q->x : 0.0);
}

static Value v_path_get_point_y(Frame&, Value* a, int) {
    const PathPoint* q = path_point_at(a[0], a[1]);
    return Value(q ? (double)q->y : 0.0);
}

static Value v_path_get_x(Frame&, Value* a, int) {
    int p = inum(a[0]);
    if (!path_alive(p)) return Value(-1.0);
    double x, y, sp;
    path_sample(p, num(a[1]), x, y, sp);
    return Value(x);
}

static Value v_path_get_y(Frame&, Value* a, int) {
    int p = inum(a[0]);
    if (!path_alive(p)) return Value(-1.0);
    double x, y, sp;
    path_sample(p, num(a[1]), x, y, sp);
    return Value(y);
}

static Value v_path_set_closed(Frame&, Value* a, int) {
    int p = inum(a[0]);
    if (!path_alive(p)) return Value(-1.0);
    g_game->paths[p].closed = a[1].truthy();
    path_changed(p);
    return Value(0.0);
}

static Value v_path_set_kind(Frame&, Value* a, int) {
    int p = inum(a[0]);
    if (!path_alive(p)) return Value(-1.0);
    g_game->paths[p].smooth = inum(a[1]) == 1;
    path_changed(p);
    return Value(0.0);
}

static Value v_path_set_precision(Frame&, Value* a, int) {
    int p = inum(a[0]);
    if (!path_alive(p)) return Value(-1.0);
    g_game->paths[p].precision = std::max(0, std::min(8, inum(a[1])));
    path_changed(p);
    return Value(0.0);
}

struct Grid {
    bool alive = false;
    int left = 0, top = 0, hcells = 0, vcells = 0, cw = 0, ch = 0;
    std::vector<int> cells;
    int* at(int x, int y) {
        if (x < 0 || y < 0 || x >= hcells || y >= vcells) return nullptr;
        return &cells[(size_t)x * vcells + y];
    }
};

static std::vector<Grid> g_grids;

static Grid* grid_of(const Value& v) {
    int k = inum(v);
    if (k < 0 || k >= (int)g_grids.size() || !g_grids[k].alive) return nullptr;
    return &g_grids[k];
}

static Value v_mp_grid_create(Frame&, Value* a, int) {
    size_t k = 0;
    while (k < g_grids.size() && g_grids[k].alive) k++;
    if (k == g_grids.size()) g_grids.emplace_back();
    Grid& g = g_grids[k];
    g.alive = true;
    g.left = inum(a[0]);
    g.top = inum(a[1]);
    g.hcells = std::max(0, inum(a[2]));
    g.vcells = std::max(0, inum(a[3]));
    g.cw = inum(a[4]);
    g.ch = inum(a[5]);
    g.cells.assign((size_t)g.hcells * g.vcells, 0);
    return Value((double)k);
}

static Value v_mp_grid_destroy(Frame&, Value* a, int) {
    if (Grid* g = grid_of(a[0])) *g = Grid();
    return Value(0.0);
}

static Value v_mp_grid_add_cell(Frame&, Value* a, int) {
    if (Grid* g = grid_of(a[0])) {
        if (int* c = g->at(inum(a[1]), inum(a[2]))) *c = -1;
    }
    return Value(0.0);
}

static Value v_mp_grid_clear_cell(Frame&, Value* a, int) {
    if (Grid* g = grid_of(a[0])) {
        if (int* c = g->at(inum(a[1]), inum(a[2]))) *c = 0;
    }
    return Value(0.0);
}

static bool grid_cell(const Grid& g, int x, int y, int& cx, int& cy) {
    if (x < g.left || x >= g.left + g.hcells * g.cw || y < g.top || y >= g.top + g.vcells * g.ch) return false;
    cx = (x - g.left) / g.cw;
    cy = (y - g.top) / g.ch;
    return true;
}

static bool grid_search(Grid& g, int cxs, int cys, int cxg, int cyg, bool diag) {
    int V = g.vcells;
    std::vector<int>& c = g.cells;
    auto open = [&](int x, int y) { return x >= 0 && y >= 0 && x < g.hcells && y < V && c[(size_t)x * V + y] == 0; };
    std::vector<int> queue;
    size_t head = 0;
    c[(size_t)cxs * V + cys] = 1;
    queue.push_back(cxs * V + cys);
    while (head < queue.size()) {
        int val = queue[head++];
        int xx = val / V, yy = val % V;
        if (xx == cxg && yy == cyg) return true;
        int d = c[val] + 1;
        bool f1 = open(xx - 1, yy + 1), f2 = open(xx, yy + 1), f3 = open(xx + 1, yy + 1), f4 = open(xx - 1, yy);
        bool f6 = open(xx + 1, yy), f7 = open(xx - 1, yy - 1), f8 = open(xx, yy - 1), f9 = open(xx + 1, yy - 1);
        auto mark = [&](int x, int y) {
            c[(size_t)x * V + y] = d;
            queue.push_back(x * V + y);
        };
        if (f4) mark(xx - 1, yy);
        if (f6) mark(xx + 1, yy);
        if (f8) mark(xx, yy - 1);
        if (f2) mark(xx, yy + 1);
        if (diag && f1 && f2 && f4) mark(xx - 1, yy + 1);
        if (diag && f7 && f8 && f4) mark(xx - 1, yy - 1);
        if (diag && f3 && f2 && f6) mark(xx + 1, yy + 1);
        if (diag && f9 && f8 && f6) mark(xx + 1, yy - 1);
    }
    return false;
}

static void grid_trace(Grid& g, int cxs, int cys, int cxg, int cyg, bool diag, std::vector<PathPoint>& pts) {
    int V = g.vcells;
    std::vector<int>& c = g.cells;
    int xx = cxg, yy = cyg;
    while (xx != cxs || yy != cys) {
        int want = c[(size_t)xx * V + yy] - 1;
        auto is = [&](int x, int y) { return x >= 0 && y >= 0 && x < g.hcells && y < V && c[(size_t)x * V + y] == want; };
        if (is(xx - 1, yy)) xx--;
        else if (is(xx + 1, yy)) xx++;
        else if (is(xx, yy - 1)) yy--;
        else if (is(xx, yy + 1)) yy++;
        else if (diag && is(xx - 1, yy + 1)) xx--, yy++;
        else if (diag && is(xx + 1, yy + 1)) xx++, yy++;
        else if (diag && is(xx - 1, yy - 1)) xx--, yy--;
        else if (diag && is(xx + 1, yy - 1)) xx++, yy--;
        else break;
        if (xx != cxs || yy != cys) {
            double px = std::trunc(g.left + xx * g.cw + g.cw / 2.0), py = std::trunc(g.top + yy * g.ch + g.ch / 2.0);
            pts.push_back({(float)px, (float)py, 100});
        }
    }
}

static Value v_mp_grid_path(Frame&, Value* a, int) {
    Grid* g = grid_of(a[0]);
    int p = inum(a[1]);
    if (!g || !path_alive(p) || g->cw <= 0 || g->ch <= 0) return Value(false);
    int xs = inum(a[2]), ys = inum(a[3]), xg = inum(a[4]), yg = inum(a[5]);
    bool diag = a[6].truthy();
    int cxs, cys, cxg, cyg;
    if (!grid_cell(*g, xs, ys, cxs, cys) || *g->at(cxs, cys) < 0) return Value(false);
    if (!grid_cell(*g, xg, yg, cxg, cyg) || *g->at(cxg, cyg) < 0) return Value(false);
    bool found = grid_search(*g, cxs, cys, cxg, cyg, diag);
    if (found) {
        std::vector<PathPoint> pts;
        pts.push_back({(float)xg, (float)yg, 100});
        grid_trace(*g, cxs, cys, cxg, cyg, diag, pts);
        pts.push_back({(float)xs, (float)ys, 100});
        std::reverse(pts.begin(), pts.end());
        Path& path = g_game->paths[p];
        path.points = pts;
        path.smooth = false;
        path.closed = false;
        path_changed(p);
    }
    for (int& c : g->cells) {
        if (c > 0) c = 0;
    }
    return Value(found);
}

static Value v_mp_grid_draw(Frame&, Value* a, int) {
    Grid* g = grid_of(a[0]);
    if (!g) return Value(0.0);
    for (int x = 0; x < g->hcells; x++) {
        for (int y = 0; y < g->vcells; y++) {
            uint32_t c = *g->at(x, y) < 0 ? 0x0000FF : 0x00FF00;
            double x0 = g->left + x * g->cw, y0 = g->top + y * g->ch;
            draw_rect(x0, y0, x0 + g->cw - 1, y0 + g->ch - 1, c, c, c, c, false);
        }
    }
    return Value(0.0);
}

struct CurveSlot {
    Value channel;
    int curve = 0, index = 0;
    bool built = false;
    std::vector<double> source, xs, vs;
};

static std::vector<CurveSlot> g_slots;
static std::unordered_map<Instance*, size_t> g_slot_of;
static std::vector<std::vector<int>> g_curve_slots;

static Value* field(Instance* s, const char* name) { return struct_find(s, var_id(name)); }

static Value make_channel(int curve, int index) {
    const CurveChannel& ch = g_game->curves[curve].channels[index];
    Instance* s = new_struct();
    s->vars.get(var_id("name")) = Value(ch.name);
    s->vars.get(var_id("type")) = Value((double)ch.type);
    s->vars.get(var_id("iterations")) = Value((double)ch.iterations);
    Value points = new_array_value(0);
    auto& items = array_items(points.a);
    for (const CurvePoint& cp : ch.points) {
        Instance* p = new_struct();
        p->vars.get(var_id("posx")) = Value((double)cp.x);
        p->vars.get(var_id("value")) = Value((double)cp.y);
        items.push_back(Value::structure(p));
    }
    s->vars.get(var_id("points")) = points;
    return Value::structure(s);
}

static Value channel_value(int curve, int index) {
    if ((int)g_curve_slots.size() < (int)g_game->curves.size()) g_curve_slots.resize(g_game->curves.size());
    std::vector<int>& slots = g_curve_slots[curve];
    if (slots.empty()) slots.assign(g_game->curves[curve].channels.size(), -1);
    if (slots[index] < 0) {
        CurveSlot c;
        c.channel = make_channel(curve, index);
        c.curve = curve;
        c.index = index;
        slots[index] = (int)g_slots.size();
        g_slot_of[c.channel.o] = g_slots.size();
        g_slots.push_back(std::move(c));
    }
    return g_slots[slots[index]].channel;
}

static Value v_animcurve_get_channel(Frame&, Value* a, int) {
    int curve = inum(a[0]);
    if (!a[0].is_num() || curve < 0 || curve >= (int)g_game->curves.size()) return Value(-1.0);
    const AnimCurve& ac = g_game->curves[curve];
    if (a[1].is_str()) {
        for (size_t k = 0; k < ac.channels.size(); k++) {
            if (ac.channels[k].name == a[1].str()) return channel_value(curve, (int)k);
        }
        return Value(-1.0);
    }
    int k = inum(a[1]);
    if (!a[1].is_num() || k < 0 || k >= (int)ac.channels.size()) return Value();
    return channel_value(curve, k);
}

static double crt_time(double t, double x1, double y1, double x2, double y2) {
    double a = (x2 - x1) * (x2 - x1) + (y2 - y1) * (y2 - y1);
    if (a == 0) a = 0.0001;
    return std::pow(std::sqrt(a), 0.5) + t;
}

static void build_catmull(CurveSlot& c, int iterations, const std::vector<double>& px, const std::vector<double>& pv) {
    int n = (int)px.size();
    double lo = pv[0], hi = pv[0];
    for (double v : pv) {
        lo = std::min(lo, v);
        hi = std::max(hi, v);
    }
    double scale = hi - lo > 1 ? hi - lo : 1, offset = lo;
    std::vector<double> qx(n + 2), qy(n + 2);
    for (int k = 0; k < n; k++) {
        qx[k + 1] = px[k];
        qy[k + 1] = (pv[k] - offset) / scale;
    }
    qx[0] = qx[1];
    qy[0] = qy[1];
    qx[n + 1] = qx[n];
    qy[n + 1] = qy[n];
    int steps = std::max(1, iterations);
    for (int i = 0; i < n - 1; i++) {
        double p0x = qx[i], p1x = qx[i + 1], p2x = qx[i + 2], p3x = qx[i + 3];
        double p0y = qy[i], p1y = qy[i + 1], p2y = qy[i + 2], p3y = qy[i + 3];
        double t1 = crt_time(0, p0x, p0y, p1x, p1y);
        double t2 = crt_time(t1, p1x, p1y, p2x, p2y);
        double t3 = crt_time(t2, p2x, p2y, p3x, p3y);
        double step = (t2 - t1) / steps;
        double min_x = p1x, max_x = p2x;
        for (double t = t1; t <= t2; t += step) {
            double a1x = (t1 - t) / t1 * p0x + t / t1 * p1x, a1y = (t1 - t) / t1 * p0y + t / t1 * p1y;
            double a2x = (t2 - t) / (t2 - t1) * p1x + (t - t1) / (t2 - t1) * p2x, a2y = (t2 - t) / (t2 - t1) * p1y + (t - t1) / (t2 - t1) * p2y;
            double a3x = (t3 - t) / (t3 - t2) * p2x + (t - t2) / (t3 - t2) * p3x, a3y = (t3 - t) / (t3 - t2) * p2y + (t - t2) / (t3 - t2) * p3y;
            double b1x = (t2 - t) / t2 * a1x + t / t2 * a2x, b1y = (t2 - t) / t2 * a1y + t / t2 * a2y;
            double b2x = (t3 - t) / (t3 - t1) * a2x + (t - t1) / (t3 - t1) * a3x, b2y = (t3 - t) / (t3 - t1) * a2y + (t - t1) / (t3 - t1) * a3y;
            double cx = (t2 - t) / (t2 - t1) * b1x + (t - t1) / (t2 - t1) * b2x, cy = (t2 - t) / (t2 - t1) * b1y + (t - t1) / (t2 - t1) * b2y;
            cx = std::min(std::max(cx, min_x), max_x);
            min_x = cx;
            c.xs.push_back(cx);
            c.vs.push_back(cy * scale + offset);
        }
    }
    c.xs.push_back(px[n - 1]);
    c.vs.push_back(pv[n - 1]);
}

static void build_bezier(CurveSlot& c, int iterations, const std::vector<double>& px, const std::vector<double>& pv) {
    const std::vector<CurvePoint>& src = g_game->curves[c.curve].channels[c.index].points;
    auto tangent = [&](size_t k, int which) -> double {
        if (k >= src.size()) return 0;
        const CurvePoint& q = src[k];
        return which == 0 ? q.bx0 : which == 1 ? q.by0 : which == 2 ? q.bx1 : q.by1;
    };
    int n = (int)px.size();
    int steps = iterations * 2;
    for (int i = 0; i + 1 < n; i++) {
        double p0x = px[i], p0y = pv[i];
        double p1x = px[i] + tangent(i, 2), p1y = pv[i] + tangent(i, 3);
        double p2x = px[i + 1] + tangent(i + 1, 0), p2y = pv[i + 1] + tangent(i + 1, 1);
        double p3x = px[i + 1], p3y = pv[i + 1];
        for (int j = 0; j < steps; j++) {
            double t = j * (1.0 / steps), mt = 1 - t;
            double w0 = mt * mt * mt, w1 = 3 * mt * mt * t, w2 = 3 * mt * t * t, w3 = t * t * t;
            c.xs.push_back(p0x * w0 + p1x * w1 + p2x * w2 + p3x * w3);
            c.vs.push_back(p0y * w0 + p1y * w1 + p2y * w2 + p3y * w3);
        }
    }
    c.xs.push_back(px[n - 1]);
    c.vs.push_back(pv[n - 1]);
}

static void refresh_slot(CurveSlot& c) {
    Instance* s = c.channel.o;
    Value* type = field(s, "type");
    Value* iterations = field(s, "iterations");
    Value* points = field(s, "points");
    std::vector<double> source = {type ? std::floor(num(*type)) : 0, iterations ? std::floor(num(*iterations)) : 0};
    std::vector<double> px, pv;
    if (points && points->is_arr()) {
        for (const Value& v : array_items(points->a)) {
            if (!v.is_struct()) continue;
            Value* x = field(v.o, "posx");
            Value* y = field(v.o, "value");
            px.push_back(x ? num(*x) : 0);
            pv.push_back(y ? num(*y) : 0);
            source.push_back(px.back());
            source.push_back(pv.back());
        }
    }
    if (c.built && source == c.source) return;
    c.built = true;
    c.source = source;
    c.xs.clear();
    c.vs.clear();
    int kind = (int)source[0], iters = std::max(0, (int)source[1]);
    if (kind == 1 && px.size() >= 2) build_catmull(c, iters, px, pv);
    else if (kind == 2 && px.size() >= 2) build_bezier(c, iters, px, pv);
    else if (kind != 1 && kind != 2) {
        c.xs = px;
        c.vs = pv;
    }
}

static Value v_animcurve_channel_evaluate(Frame&, Value* a, int) {
    if (!a[0].is_struct()) return Value();
    auto it = g_slot_of.find(a[0].o);
    if (it == g_slot_of.end()) return Value();
    CurveSlot& c = g_slots[it->second];
    refresh_slot(c);
    size_t n = c.xs.size();
    if (n == 0) return Value(0.0);
    if (n == 1) return Value(c.vs[0]);
    double x = std::max(0.0, std::min(1.0, num(a[1])));
    int start = 0, end = (int)n - 1, mid = end >> 1;
    while (mid != start) {
        if (c.xs[mid] > x) end = mid;
        else start = mid;
        mid = (start + end) >> 1;
    }
    double x1 = c.xs[mid], x2 = c.xs[mid + 1];
    if (x1 == x2) return Value(c.vs[mid]);
    return Value((c.vs[mid + 1] - c.vs[mid]) * (x - x1) / (x2 - x1) + c.vs[mid]);
}

static void reset_world2() {
    g_grids.clear();
    g_slot_of.clear();
    g_slots.clear();
    g_curve_slots.clear();
}

static ResetHook g_reset(reset_world2);

static void add_world2(std::vector<Native>& out) {
    static const Native table[] = {
        {"alarm_set", v_alarm_set},
        {"instance_copy", v_instance_copy},
        {"instance_id_get", v_instance_id_get},
        {"instance_nearest", v_instance_nearest},
        {"instance_place", v_instance_place},
        {"instance_place_list", v_instance_place_list},
        {"position_meeting", v_position_meeting},
        {"collision_ellipse", v_collision_ellipse},
        {"collision_rectangle_list", v_collision_rectangle_list},
        {"collision_circle_list", v_collision_circle_list},
        {"collision_line_list", v_collision_line_list},
        {"move_bounce_all", v_move_bounce_all},
        {"object_set_persistent", v_object_set_persistent},
        {"path_add", v_path_add},
        {"path_add_point", v_path_add_point},
        {"path_clear_points", v_path_clear_points},
        {"path_delete", v_path_delete},
        {"path_exists", v_path_exists},
        {"path_get_point_x", v_path_get_point_x},
        {"path_get_point_y", v_path_get_point_y},
        {"path_get_x", v_path_get_x},
        {"path_get_y", v_path_get_y},
        {"path_set_closed", v_path_set_closed},
        {"path_set_kind", v_path_set_kind},
        {"path_set_precision", v_path_set_precision},
        {"mp_grid_create", v_mp_grid_create},
        {"mp_grid_destroy", v_mp_grid_destroy},
        {"mp_grid_add_cell", v_mp_grid_add_cell},
        {"mp_grid_clear_cell", v_mp_grid_clear_cell},
        {"mp_grid_path", v_mp_grid_path},
        {"mp_grid_draw", v_mp_grid_draw},
        {"animcurve_get_channel", v_animcurve_get_channel},
        {"animcurve_channel_evaluate", v_animcurve_channel_evaluate},
    };
    out.insert(out.end(), std::begin(table), std::end(table));
}

static NativeGroup g_group(add_world2);

}
