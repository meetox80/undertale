#include <algorithm>
#include <cmath>

#include "draw.h"
#include "natives.h"
#include "particles.h"

namespace gm {

struct PartType {
    bool alive = true;
    int sprite = -1;
    bool animate = true, stretch = false, random = false;
    double size_min = 1, size_max = 1, size_incr = 0, size_rand = 0;
    double xscale = 1, yscale = 1;
    int life_min = 100, life_max = 100;
    int death_number = 0, death_type = 0;
    double speed_min = 0, speed_max = 0, speed_incr = 0, speed_rand = 0;
    double dir_min = 0, dir_max = 0, dir_incr = 0, dir_rand = 0;
    double grav = 0, grav_dir = 270;
    double alpha_start = 1, alpha_mid = 1, alpha_end = 1;
    bool additive = false;
};

struct Particle {
    int type = 0;
    int age = 0;
    double life = 0;
    double x = 0, y = 0, speed = 0, dir = 0;
    double size = 1, alpha = 1;
    double start = 0, subimg = 0;
    double ran = 0;
    bool additive = false;
};

struct PartEmitter {
    bool created = true, zombie = false;
    int type = 0;
    double number = 0;
    double xmin = 0, xmax = 0, ymin = 0, ymax = 0;
    int shape = 0, distr = 0;
    std::vector<Particle> particles;
};

struct PartSystem {
    bool alive = false;
    double depth = 0;
    bool auto_update = true, auto_draw = true;
    bool old_to_new = true;
    int element = 0;
    std::vector<PartEmitter> emitters;
};

static std::vector<PartType> g_types;
static std::vector<PartSystem> g_systems;

static double rnd(double n) { return random_real(n); }

static double pick(double lo, double hi, int distr) {
    double range = hi - lo;
    if (range <= 0) return lo;
    double x;
    switch (distr) {
        case 1:
            do x = (rnd(1) - 0.5) * 6; while (std::exp(-x * x * 0.5) <= rnd(1));
            return lo + (x + 3) / 6 * range;
        case 2:
            do x = (rnd(1) - 0.5) * 6; while (std::exp(-x * x * 0.5) <= rnd(1));
            if (x < 0) x += 6;
            return lo + x / 6 * range;
        default: return lo + rnd(1) * range;
    }
}

static double vector_dir(double h, double v) {
    double d;
    if (h == 0) {
        d = v > 0 ? 270 : (v < 0 ? 90 : 0);
    } else {
        double dd = std::atan2(v, h) * 180 / M_PI;
        d = dd <= 0 ? -dd : 360 - dd;
    }
    return d - 360 * std::floor(d / 360);
}

static double wave(double v, double period) {
    double r = std::fmod(v, period) / (period / 4);
    if (r > 2) r = 4 - r;
    return r - 1;
}

static bool type_alive(int t) { return t >= 0 && t < (int)g_types.size() && g_types[t].alive; }

static PartType* type_of(const Value& v) {
    int t = inum(v);
    return type_alive(t) ? &g_types[t] : nullptr;
}

static PartSystem* system_of(const Value& v) {
    int k = inum(v);
    if (k < 0 || k >= (int)g_systems.size() || !g_systems[k].alive) return nullptr;
    return &g_systems[k];
}

static PartEmitter* emitter_of(PartSystem* s, const Value& v) {
    int k = inum(v);
    if (!s || k < 0 || k >= (int)s->emitters.size() || !s->emitters[k].created) return nullptr;
    return &s->emitters[k];
}

static Particle make_particle(double x, double y, int type) {
    const PartType& t = g_types[type];
    Particle p;
    p.type = type;
    p.x = x;
    p.y = y;
    p.speed = pick(t.speed_min, t.speed_max, 0);
    p.dir = pick(t.dir_min, t.dir_max, 0);
    p.life = pick(t.life_min, t.life_max, 0);
    p.alpha = t.alpha_start;
    p.size = t.size_min + (t.size_max - t.size_min) * rnd(1);
    p.additive = t.additive;
    p.start = t.random ? rnd(10000) : 0;
    p.subimg = p.start;
    p.ran = rnd(100000);
    return p;
}

static void emit(PartEmitter& e, double x, double y, int type, int count) {
    if (!type_alive(type)) return;
    for (int k = 0; k < count; k++) e.particles.push_back(make_particle(x, y, type));
}

static void burst(PartEmitter& e, int type, double number) {
    if (number < 0) {
        if ((int)rnd(-number) != 0) return;
        number = 1;
    }
    double whole = std::trunc(number);
    int count = (int)whole;
    if (number - whole > 0 && rnd(1) <= number - whole) count++;
    double w = e.xmax - e.xmin, h = e.ymax - e.ymin;
    for (int k = 0; k < count; k++) {
        double xx, yy;
        for (;;) {
            xx = pick(0, 1, e.distr);
            yy = pick(0, 1, e.distr);
            if (e.distr == 2 && e.shape != 3) {
                if (rnd(1) < 0.5) xx = pick(0, 1, 0);
                else yy = pick(0, 1, 0);
            }
            if (e.shape == 1) {
                if ((xx - 0.5) * (xx - 0.5) + (yy - 0.5) * (yy - 0.5) <= 0.25) break;
            } else if (e.shape == 2) {
                if (std::fabs(xx - 0.5) + std::fabs(yy - 0.5) <= 0.5) break;
            } else {
                break;
            }
        }
        emit(e, e.xmin + w * xx, e.ymin + h * (e.shape == 3 ? xx : yy), type, 1);
    }
}

static void handle_life(PartEmitter& e) {
    std::vector<Particle>& ps = e.particles;
    size_t keep = 0;
    for (size_t i = 0; i < ps.size(); i++) {
        Particle p = ps[i];
        p.age++;
        if (p.age >= p.life) {
            if (type_alive(p.type)) {
                int n = g_types[p.type].death_number;
                if (n < 0 && (int)rnd(-n) == 0) n = 1;
                if (n > 0) emit(e, p.x, p.y, g_types[p.type].death_type, n);
            }
            continue;
        }
        ps[keep++] = p;
    }
    ps.resize(keep);
}

static void handle_motion(PartEmitter& e) {
    for (Particle& p : e.particles) {
        if (!type_alive(p.type)) continue;
        const PartType& t = g_types[p.type];
        p.speed = std::max(0.0, p.speed + t.speed_incr);
        p.dir += t.dir_incr;
        if (t.grav != 0) {
            double r = p.dir * M_PI / 180, g = t.grav_dir * M_PI / 180;
            double h = p.speed * std::cos(r) + t.grav * std::cos(g);
            double v = -p.speed * std::sin(r) - t.grav * std::sin(g);
            p.dir = vector_dir(h, v);
            p.speed = std::sqrt(h * h + v * v);
        }
        double d = (p.dir + wave(p.age + 3 * p.ran, 24) * t.dir_rand) * M_PI / 180;
        double sp = p.speed + wave(p.age + 4 * p.ran, 20) * t.speed_rand;
        p.x += sp * std::cos(d);
        p.y -= sp * std::sin(d);
    }
}

static void handle_shape(PartEmitter& e) {
    for (Particle& p : e.particles) {
        if (!type_alive(p.type)) continue;
        const PartType& t = g_types[p.type];
        p.size = std::max(0.0, p.size + t.size_incr);
        double passed = p.life > 0 ? 2.0 * p.age / p.life : 1;
        if (passed < 1) p.alpha = t.alpha_start * (1 - passed) + t.alpha_mid * passed;
        else p.alpha = t.alpha_mid * (2 - passed) + t.alpha_end * (passed - 1);
        int frames = sprite_frames(t.sprite);
        if (frames <= 0) continue;
        if (!t.animate) p.subimg = p.start;
        else if (t.stretch) p.subimg = p.start + frames * p.age / p.life;
        else p.subimg += 1;
    }
}

static void update_system(PartSystem& s) {
    for (PartEmitter& e : s.emitters) {
        if (!e.created && !e.zombie) continue;
        handle_life(e);
        handle_motion(e);
        handle_shape(e);
        if (e.created) burst(e, e.type, e.number);
        if (e.particles.empty()) e.zombie = false;
    }
}

static void draw_particle(const Particle& p, uint32_t color, double alpha) {
    if (p.life <= 0 || !type_alive(p.type)) return;
    const PartType& t = g_types[p.type];
    if (sprite_frames(t.sprite) <= 0) return;
    double size = p.size + wave(p.age + p.ran, 16) * t.size_rand;
    draw_sprite(t.sprite, (int)std::floor(p.subimg), p.x, p.y, t.xscale * size, t.yscale * size, 0, color, p.alpha * alpha);
}

static void draw_system(PartSystem& s, uint32_t color, double alpha) {
    gfx::Blend base = g_draw.blend;
    for (const PartEmitter& e : s.emitters) {
        size_t n = e.particles.size();
        for (size_t k = 0; k < n; k++) {
            const Particle& p = e.particles[s.old_to_new ? k : n - 1 - k];
            g_draw.blend = p.additive ? gfx::ADD : base;
            draw_particle(p, color, alpha);
        }
    }
    g_draw.blend = base;
}

static Element* system_element(int k) {
    int id = g_systems[k].element;
    if (!R || id <= 0) return nullptr;
    Element* e = element_by_id(id);
    if (!e || e->type != EL_PARTICLES || e->inst != k || !layer_by_id(e->layer)) return nullptr;
    return e;
}

static void detach(int k) {
    Element* e = system_element(k);
    g_systems[k].element = 0;
    if (!e) return;
    int id = e->id;
    if (Layer* l = layer_by_id(e->layer)) {
        l->elements.erase(std::remove(l->elements.begin(), l->elements.end(), id), l->elements.end());
        l->tgen++;
    }
    R->elements.erase(id);
}

static void attach(int k) {
    if (!R || !R->game || !R->game->gms2()) return;
    Layer* l = layer_at_depth(g_systems[k].depth, true);
    if (!l) return;
    int id = R->next_element_id++;
    Element& e = R->elements[id];
    e.id = id;
    e.type = EL_PARTICLES;
    e.layer = l->id;
    e.inst = k;
    auto at = std::find_if(l->elements.begin(), l->elements.end(), [](int eid) {
        Element* x = element_by_id(eid);
        return !x || x->type != EL_INSTANCE;
    });
    l->elements.insert(at, id);
    l->tgen++;
    g_systems[k].element = id;
}

void particles_step() {
    for (size_t k = 0; k < g_systems.size(); k++) {
        if (!g_systems[k].alive) continue;
        if (!system_element((int)k)) attach((int)k);
        if (g_systems[k].auto_update) update_system(g_systems[k]);
    }
}

void particles_draw_element(const Element& e) {
    if (e.inst < 0 || e.inst >= (int)g_systems.size()) return;
    PartSystem& s = g_systems[e.inst];
    if (!s.alive || s.element != e.id || !s.auto_draw) return;
    draw_system(s, e.blend, e.alpha);
}

static Value v_part_system_create(Frame&, Value*, int) {
    size_t k = 0;
    while (k < g_systems.size() && g_systems[k].alive) k++;
    if (k == g_systems.size()) g_systems.emplace_back();
    g_systems[k] = PartSystem();
    g_systems[k].alive = true;
    attach((int)k);
    return Value((double)k);
}

static Value v_part_system_destroy(Frame&, Value* a, int) {
    if (!system_of(a[0])) return Value(false);
    int k = inum(a[0]);
    detach(k);
    g_systems[k] = PartSystem();
    return Value(true);
}

static Value v_part_system_depth(Frame&, Value* a, int) {
    if (PartSystem* s = system_of(a[0])) {
        s->depth = num(a[1]);
        detach(inum(a[0]));
        attach(inum(a[0]));
    }
    return Value(0.0);
}

static Value v_part_system_automatic_draw(Frame&, Value* a, int) {
    if (PartSystem* s = system_of(a[0])) s->auto_draw = a[1].truthy();
    return Value(0.0);
}

static Value v_part_system_automatic_update(Frame&, Value* a, int) {
    if (PartSystem* s = system_of(a[0])) s->auto_update = a[1].truthy();
    return Value(0.0);
}

static Value v_part_system_update(Frame&, Value* a, int) {
    if (PartSystem* s = system_of(a[0])) update_system(*s);
    return Value(0.0);
}

static Value v_part_system_drawit(Frame&, Value* a, int) {
    if (PartSystem* s = system_of(a[0])) draw_system(*s, 0xFFFFFF, 1);
    return Value(0.0);
}

static Value v_part_emitter_create(Frame&, Value* a, int) {
    PartSystem* s = system_of(a[0]);
    if (!s) return Value(-1.0);
    size_t k = 0;
    while (k < s->emitters.size() && (s->emitters[k].created || s->emitters[k].zombie)) k++;
    if (k == s->emitters.size()) s->emitters.emplace_back();
    s->emitters[k] = PartEmitter();
    return Value((double)k);
}

static Value v_part_emitter_destroy_all(Frame&, Value* a, int) {
    if (PartSystem* s = system_of(a[0])) {
        for (PartEmitter& e : s->emitters) {
            if (!e.created) continue;
            e.created = false;
            e.zombie = true;
        }
    }
    return Value(true);
}

static Value v_part_emitter_region(Frame&, Value* a, int) {
    if (PartEmitter* e = emitter_of(system_of(a[0]), a[1])) {
        e->xmin = num(a[2]);
        e->xmax = num(a[3]);
        e->ymin = num(a[4]);
        e->ymax = num(a[5]);
        e->shape = inum(a[6]);
        e->distr = inum(a[7]);
    }
    return Value(0.0);
}

static Value v_part_emitter_burst(Frame&, Value* a, int) {
    if (PartEmitter* e = emitter_of(system_of(a[0]), a[1])) burst(*e, inum(a[2]), num(a[3]));
    return Value(0.0);
}

static Value v_part_emitter_stream(Frame&, Value* a, int) {
    if (PartEmitter* e = emitter_of(system_of(a[0]), a[1])) {
        e->type = inum(a[2]);
        e->number = num(a[3]);
    }
    return Value(0.0);
}

static Value v_part_type_create(Frame&, Value*, int) {
    g_types.emplace_back();
    return Value((double)(g_types.size() - 1));
}

static Value v_part_type_destroy(Frame&, Value* a, int) {
    PartType* t = type_of(a[0]);
    if (!t) return Value(false);
    t->alive = false;
    return Value(true);
}

static Value v_part_type_sprite(Frame&, Value* a, int) {
    if (PartType* t = type_of(a[0])) {
        t->sprite = inum(a[1]);
        t->animate = a[2].truthy();
        t->stretch = a[3].truthy();
        t->random = a[4].truthy();
    }
    return Value(0.0);
}

static Value v_part_type_size(Frame&, Value* a, int) {
    if (PartType* t = type_of(a[0])) {
        t->size_min = num(a[1]);
        t->size_max = num(a[2]);
        t->size_incr = num(a[3]);
        t->size_rand = num(a[4]);
    }
    return Value(0.0);
}

static Value v_part_type_scale(Frame&, Value* a, int) {
    if (PartType* t = type_of(a[0])) {
        t->xscale = num(a[1]);
        t->yscale = num(a[2]);
    }
    return Value(0.0);
}

static Value v_part_type_life(Frame&, Value* a, int) {
    if (PartType* t = type_of(a[0])) {
        t->life_min = inum(a[1]);
        t->life_max = inum(a[2]);
    }
    return Value(0.0);
}

static Value v_part_type_death(Frame&, Value* a, int) {
    if (PartType* t = type_of(a[0])) {
        t->death_number = inum(a[1]);
        t->death_type = inum(a[2]);
    }
    return Value(0.0);
}

static Value v_part_type_speed(Frame&, Value* a, int) {
    if (PartType* t = type_of(a[0])) {
        t->speed_min = num(a[1]);
        t->speed_max = num(a[2]);
        t->speed_incr = num(a[3]);
        t->speed_rand = num(a[4]);
    }
    return Value(0.0);
}

static Value v_part_type_direction(Frame&, Value* a, int) {
    if (PartType* t = type_of(a[0])) {
        t->dir_min = num(a[1]);
        t->dir_max = num(a[2]);
        t->dir_incr = num(a[3]);
        t->dir_rand = num(a[4]);
    }
    return Value(0.0);
}

static Value v_part_type_gravity(Frame&, Value* a, int) {
    if (PartType* t = type_of(a[0])) {
        t->grav = num(a[1]);
        t->grav_dir = num(a[2]);
    }
    return Value(0.0);
}

static Value v_part_type_alpha3(Frame&, Value* a, int) {
    if (PartType* t = type_of(a[0])) {
        t->alpha_start = num(a[1]);
        t->alpha_mid = num(a[2]);
        t->alpha_end = num(a[3]);
    }
    return Value(0.0);
}

static Value v_part_type_blend(Frame&, Value* a, int) {
    if (PartType* t = type_of(a[0])) t->additive = a[1].truthy();
    return Value(0.0);
}

static void reset_particles() {
    g_systems.clear();
    g_types.clear();
}

static ResetHook g_reset(reset_particles);

static void add_particles(std::vector<Native>& out) {
    static const Native table[] = {
        {"part_system_create", v_part_system_create},
        {"part_system_destroy", v_part_system_destroy},
        {"part_system_depth", v_part_system_depth},
        {"part_system_automatic_draw", v_part_system_automatic_draw},
        {"part_system_automatic_update", v_part_system_automatic_update},
        {"part_system_update", v_part_system_update},
        {"part_system_drawit", v_part_system_drawit},
        {"part_emitter_create", v_part_emitter_create},
        {"part_emitter_destroy_all", v_part_emitter_destroy_all},
        {"part_emitter_region", v_part_emitter_region},
        {"part_emitter_burst", v_part_emitter_burst},
        {"part_emitter_stream", v_part_emitter_stream},
        {"part_type_create", v_part_type_create},
        {"part_type_destroy", v_part_type_destroy},
        {"part_type_sprite", v_part_type_sprite},
        {"part_type_size", v_part_type_size},
        {"part_type_scale", v_part_type_scale},
        {"part_type_life", v_part_type_life},
        {"part_type_death", v_part_type_death},
        {"part_type_speed", v_part_type_speed},
        {"part_type_direction", v_part_type_direction},
        {"part_type_gravity", v_part_type_gravity},
        {"part_type_alpha3", v_part_type_alpha3},
        {"part_type_blend", v_part_type_blend},
    };
    out.insert(out.end(), std::begin(table), std::end(table));
}

static NativeGroup g_group(add_particles);

}
