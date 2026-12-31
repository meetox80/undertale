#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <map>

#include "../platform/common/testing.h"
#include "../platform/crumb.h"
#include "../platform/platform.h"
#include "bottom_ui.h"
#include "dialogue.h"
#include "draw.h"
#include "input.h"
#include "natives.h"
#include "particles.h"
#include "runtime.h"
#include "sound.h"
#include "video.h"

namespace gm {

extern int g_async_load;

Runner* R = nullptr;

struct EventRef {
    int32_t sub;
    int16_t code;
    int16_t owner;
};

struct Context {
    int owner;
    int type;
    int sub;
};

struct RefSpan {
    const EventRef* first;
    const EventRef* last;
    const EventRef* begin() const { return first; }
    const EventRef* end() const { return last; }
    bool empty() const { return first == last; }
};

static std::vector<EventRef> g_refs;
static std::vector<uint32_t> g_ref_slots;
static std::vector<uint32_t> g_ref_base;
static std::vector<uint16_t> g_ref_mask;
static size_t g_ref_objects = 0;
static constexpr uint32_t REF_COUNT_BITS = 10;

static uint32_t ref_slot(int type, int object) {
    uint32_t mask = g_ref_mask[object];
    if (!((mask >> type) & 1)) return 0;
    return g_ref_slots[g_ref_base[object] + (uint32_t)__builtin_popcount(mask & ((1u << type) - 1))];
}

static RefSpan refs(int type, int object) {
    uint32_t slot = ref_slot(type, object);
    const EventRef* b = g_refs.data() + (slot >> REF_COUNT_BITS);
    return {b, b + (slot & ((1u << REF_COUNT_BITS) - 1))};
}
static std::map<int, std::vector<int>> g_dispatch;
static std::vector<Context> g_context;
static bool g_first_room = true;
static int g_last_room_id = FIRST_ID;
static bool g_pad_announced = false;

static void build_events(Game& g) {
    size_t n = g.objects.size();
    if (g.codes.size() > 32767 || n > 32767) plat::log("events: %u codes and %u objects exceed the event table range", (unsigned)g.codes.size(), (unsigned)n);
    std::vector<int> order;
    order.reserve(n);
    std::vector<char> done(n, 0);
    std::vector<int> stack;
    for (size_t o = 0; o < n; o++) {
        stack.clear();
        int cur = (int)o;
        while (cur >= 0 && cur < (int)n && !done[cur]) {
            stack.push_back(cur);
            cur = g.objects[cur].parent;
            if (stack.size() > n) break;
        }
        for (auto it = stack.rbegin(); it != stack.rend(); ++it) {
            if (done[*it]) continue;
            done[*it] = 1;
            order.push_back(*it);
        }
    }
    std::vector<char>().swap(done);
    g_ref_mask.assign(n, 0);
    g_ref_base.assign(n, 0);
    g_ref_objects = n;
    size_t total = 0;
    for (int obj : order) {
        const Object& self = g.objects[obj];
        int parent = self.parent;
        uint32_t mask = parent >= 0 && parent < (int)n ? g_ref_mask[parent] : 0;
        for (int t = 0; t < EV_COUNT; t++) {
            if (!self.events(t).empty()) mask |= 1u << t;
        }
        g_ref_mask[obj] = (uint16_t)mask;
        g_ref_base[obj] = (uint32_t)total;
        total += (size_t)__builtin_popcount(mask);
    }
    g_ref_slots.assign(total, 0);
    g_refs.clear();
    std::vector<EventRef> list;
    for (int obj : order) {
        const Object& self = g.objects[obj];
        int parent = self.parent;
        bool has_parent = parent >= 0 && parent < (int)n;
        uint32_t mask = g_ref_mask[obj];
        uint32_t slot_at = g_ref_base[obj];
        for (int t = 0; t < EV_COUNT; t++) {
            if (!((mask >> t) & 1)) continue;
            uint32_t& slot = g_ref_slots[slot_at++];
            EventSpan own = self.events(t);
            if (own.empty()) {
                slot = has_parent ? ref_slot(t, parent) : 0;
                continue;
            }
            list.clear();
            if (has_parent) {
                RefSpan inherited = refs(t, parent);
                list.assign(inherited.begin(), inherited.end());
            }
            for (const Event& e : own) {
                auto pos = std::find_if(list.begin(), list.end(), [&](const EventRef& r) { return r.sub == e.subtype; });
                EventRef r{e.subtype, (int16_t)e.code, (int16_t)obj};
                if (pos != list.end()) *pos = r;
                else list.push_back(r);
            }
            std::sort(list.begin(), list.end(), [](const EventRef& a, const EventRef& b) { return a.sub < b.sub; });
            if (list.size() >= (1u << REF_COUNT_BITS)) {
                plat::log("events: object %d has %u events of type %d", obj, (unsigned)list.size(), t);
                list.resize((1u << REF_COUNT_BITS) - 1);
            }
            slot = ((uint32_t)g_refs.size() << REF_COUNT_BITS) | (uint32_t)list.size();
            g_refs.insert(g_refs.end(), list.begin(), list.end());
        }
    }
    g_refs.shrink_to_fit();
    R->descendants.assign(n, {});
    for (size_t o = 0; o < n; o++) {
        int cur = (int)o;
        int guard = 0;
        while (cur >= 0 && cur < (int)n && guard++ < 64) {
            R->descendants[cur].push_back((int)o);
            cur = g.objects[cur].parent;
        }
    }
}

static const EventRef* lookup(int object, int type, int sub) {
    if (object < 0 || object >= (int)g_ref_objects) return nullptr;
    RefSpan list = refs(type, object);
    auto it = std::lower_bound(list.begin(), list.end(), sub, [](const EventRef& r, int s) { return r.sub < s; });
    if (it == list.end() || it->sub != sub) return nullptr;
    return &*it;
}

int find_event(int object, int type, int sub) {
    const EventRef* r = lookup(object, type, sub);
    return r ? r->code : -1;
}

static const std::vector<int>& dispatch_list(int type, int sub) {
    int key = (type << 20) | (sub & 0xFFFFF);
    auto it = g_dispatch.find(key);
    if (it != g_dispatch.end()) return it->second;
    std::vector<int> list;
    for (size_t o = 0; o < g_ref_objects; o++) {
        if (lookup((int)o, type, sub)) list.push_back((int)o);
    }
    return g_dispatch[key] = std::move(list);
}

int current_event_type() { return g_context.empty() ? -1 : g_context.back().type; }
int current_event_sub() { return g_context.empty() ? -1 : g_context.back().sub; }
int current_event_object() { return g_context.empty() ? -1 : g_context.back().owner; }

static void run_event(const EventRef* r, Instance* inst, Instance* other, int type) {
    g_context.push_back({r->owner, type, r->sub});
    if (r->code >= 0) run_code(r->code, inst, other);
    g_context.pop_back();
}

static FrameProfile g_prof;
static int g_prof_depth = 0;

#if defined(PORT_DEV)
struct EventTime {
    int object, type, sub;
    uint64_t time;
    int count;
};
static EventTime g_event_time[96];
static int g_event_used = 0;
static int8_t g_event_slot[128];
static bool g_event_slot_ready = false;

static void event_time_add(int object, int type, int sub, uint64_t dt) {
    if (!g_event_slot_ready) {
        std::memset(g_event_slot, -1, sizeof(g_event_slot));
        g_event_slot_ready = true;
    }
    unsigned h = ((unsigned)object * 13u + (unsigned)type * 5u + (unsigned)sub) & 127u;
    for (;;) {
        int at = g_event_slot[h];
        if (at < 0) break;
        EventTime& e = g_event_time[at];
        if (e.object == object && e.type == type && e.sub == sub) {
            e.time += dt;
            e.count++;
            return;
        }
        h = (h + 1) & 127u;
    }
    if (g_event_used < 96) {
        g_event_slot[h] = (int8_t)g_event_used;
        g_event_time[g_event_used++] = {object, type, sub, dt, 1};
    }
}
#endif

FrameProfile frame_profile_take() {
    FrameProfile p = g_prof;
    g_prof = FrameProfile();
#if defined(PORT_DEV)
    for (int i = 0; i < g_event_used; i++) {
        const EventTime& e = g_event_time[i];
        double et = plat::ticks_to_seconds(e.time);
        int at = FrameProfile::TOP;
        while (at > 0 && p.top[at - 1].time < et) at--;
        if (at >= FrameProfile::TOP) continue;
        for (int j = FrameProfile::TOP - 1; j > at; j--) p.top[j] = p.top[j - 1];
        p.top[at] = {e.object, e.type, e.sub, et, e.count};
    }
    g_event_used = 0;
    g_event_slot_ready = false;
#endif
    return p;
}

const char* prof_phase_name(int phase) {
    static const char* const NAMES[PROF_COUNT] = {"begin step", "alarms", "step", "movement+collision", "end step", "world", "draw", "cleanup", "room change"};
    return phase >= 0 && phase < PROF_COUNT ? NAMES[phase] : "?";
}

std::string prof_object_name(int object) {
    if (!R || object < 0 || object >= (int)R->game->objects.size()) return "-";
    return R->game->objects[object].name;
}

std::string prof_room_name() {
    if (!R || R->room < 0 || R->room >= (int)R->game->rooms.size()) return "-";
    return R->game->rooms[R->room].name;
}

void perform_event(Instance* inst, Instance* other, int type, int sub) {
    if (!inst || inst->dead) return;
    const EventRef* r = lookup(inst->object, type, sub);
    bool top = g_prof_depth == 0;
    uint64_t t0 = top ? plat::ticks() : 0;
    g_prof_depth++;
    bool redirect = type == EV_DRAW && sub == 0 && bottom_ui_redirect_begin(inst);
    if (!r) {
        if (type == EV_DRAW && sub == 0) draw_self(inst);
    } else {
        run_event(r, inst, other ? other : inst, type);
    }
    if (redirect) bottom_ui_redirect_end();
    g_prof_depth--;
    if (top) {
        uint64_t dt = plat::ticks() - t0;
#if defined(PORT_DEV)
        event_time_add(inst->object, type, sub, dt);
#endif
        if (dt > g_prof.worst_ticks) {
            g_prof.worst_ticks = dt;
            g_prof.worst_event = plat::ticks_to_seconds(dt);
            g_prof.worst_object = inst->object;
            g_prof.worst_type = type;
            g_prof.worst_sub = sub;
        }
    }
}

bool perform_event_object(Instance* inst, Instance* other, int object, int type, int sub) {
    const EventRef* r = lookup(object, type, sub);
    if (!r) return false;
    run_event(r, inst, other ? other : inst, type);
    return true;
}

void inherited_event(Frame& f) {
    if (g_context.empty()) return;
    Context c = g_context.back();
    if (c.owner < 0 || c.owner >= (int)R->game->objects.size()) return;
    int parent = R->game->objects[c.owner].parent;
    if (parent < 0) return;
    const EventRef* r = lookup(parent, c.type, c.sub);
    if (!r) return;
    run_event(r, f.self, f.other, c.type);
}

Instance* find_instance(int id) {
    auto it = R->by_id.find(id);
    if (it == R->by_id.end()) return nullptr;
    Instance* i = it->second;
    return (i->dead || !i->active) ? nullptr : i;
}

bool object_is(int object, int ancestor) {
    int guard = 0;
    while (object >= 0 && guard++ < 64) {
        if (object == ancestor) return true;
        object = R->game->objects[object].parent;
    }
    return false;
}

Instance* first_of(int object) {
    for (Instance* i : R->insts) {
        if (i->dead || !i->active) continue;
        if (object < 0 || object_is(i->object, object)) return i;
    }
    return nullptr;
}

void collect(int target, Frame& f, std::vector<Instance*>& out) {
    if (target == SELF) {
        if (f.self) out.push_back(f.self);
        return;
    }
    if (target == OTHER) {
        if (f.other) out.push_back(f.other);
        return;
    }
    if (target == NOONE) return;
    if (target >= FIRST_ID) {
        if (Instance* i = find_instance(target)) out.push_back(i);
        return;
    }
    if (target != ALL && (target < 0 || target >= (int)R->game->objects.size())) return;
    for (Instance* i : R->insts) {
        if (i->dead || !i->active) continue;
        if (target == ALL || object_is(i->object, target)) out.push_back(i);
    }
}

static void init_from_object(Instance* i, int object) {
    const Object& o = R->game->objects[object];
    i->object = object;
    i->sprite = o.sprite;
    i->visible = o.visible;
    i->solid = o.solid;
    i->persistent = o.persistent;
    i->depth = o.depth;
    i->mask = o.mask;
}

static Instance* add_instance(double x, double y, int object, int id, bool place = true) {
    Instance* i = new Instance();
    i->id = id;
    init_from_object(i, object);
    i->x = i->xstart = i->xprevious = x;
    i->y = i->ystart = i->yprevious = y;
    R->insts.push_back(i);
    R->by_id[id] = i;
    R->by_object[object].push_back(i);
    if (place && R->game->gms2()) layers_set_depth(i, i->depth);
    return i;
}

Instance* create_instance(double x, double y, int object, bool run_create) {
    if (object < 0 || object >= (int)R->game->objects.size()) return nullptr;
    Instance* i = add_instance(x, y, object, R->next_id++);
    if (run_create) {
        perform_event(i, i, EV_PRECREATE, 0);
        if (!i->dead) perform_event(i, i, EV_CREATE, 0);
    }
    return i;
}

void destroy_instance(Instance* inst, bool run_event_flag) {
    if (!inst || inst->dead) return;
    if (run_event_flag) perform_event(inst, inst, EV_DESTROY, 0);
    perform_event(inst, inst, EV_CLEANUP, 0);
    inst->dead = true;
}

void change_instance(Instance* inst, int object, bool events) {
    if (!inst || object < 0 || object >= (int)R->game->objects.size()) return;
    if (events) perform_event(inst, inst, EV_DESTROY, 0);
    auto& from = R->by_object[inst->object];
    from.erase(std::remove(from.begin(), from.end(), inst), from.end());
    const Object& o = R->game->objects[object];
    inst->object = object;
    inst->sprite = o.sprite;
    inst->visible = o.visible;
    inst->solid = o.solid;
    inst->persistent = o.persistent;
    if (!R->game->gms2()) inst->depth = o.depth;
    inst->mask = o.mask;
    R->by_object[object].push_back(inst);
    if (events) perform_event(inst, inst, EV_CREATE, 0);
}

static void purge() {
    bool any = false;
    for (Instance* i : R->insts) any |= i->dead;
    if (!any) return;
    for (auto& list : R->by_object) list.erase(std::remove_if(list.begin(), list.end(), [](Instance* i) { return i->dead; }), list.end());
    std::vector<Instance*> keep;
    keep.reserve(R->insts.size());
    for (Instance* i : R->insts) {
        if (i->dead) {
            auto it = R->by_id.find(i->id);
            if (it != R->by_id.end() && it->second == i) R->by_id.erase(it);
            if (i->element) layers_remove(i);
            delete i;
        } else {
            keep.push_back(i);
        }
    }
    R->insts.swap(keep);
}

void instance_activate_all() {
    for (Instance* i : R->insts) i->active = true;
}

void instance_activate_object(int obj) {
    for (Instance* i : R->insts) {
        if (obj == ALL || i->id == obj || (obj >= 0 && obj < FIRST_ID && object_is(i->object, obj))) i->active = true;
    }
}

void instance_deactivate_all(bool notme, Instance* self) {
    for (Instance* i : R->insts) {
        if (notme && i == self) continue;
        i->active = false;
    }
}

void instance_deactivate_object(int obj) {
    for (Instance* i : R->insts) {
        if (obj == ALL || i->id == obj || (obj >= 0 && obj < FIRST_ID && object_is(i->object, obj))) i->active = false;
    }
}

void set_speed(Instance* i, double speed) {
    i->speed = speed;
    double r = i->direction * M_PI / 180.0;
    i->hspeed = speed * std::cos(r);
    i->vspeed = -speed * std::sin(r);
    if (std::fabs(i->hspeed) < 1e-10) i->hspeed = 0;
    if (std::fabs(i->vspeed) < 1e-10) i->vspeed = 0;
}

void set_direction(Instance* i, double dir) {
    dir = std::fmod(dir, 360.0);
    if (dir < 0) dir += 360.0;
    i->direction = dir;
    set_speed(i, i->speed);
}

static void from_components(Instance* i) {
    i->speed = std::sqrt(i->hspeed * i->hspeed + i->vspeed * i->vspeed);
    if (i->hspeed != 0 || i->vspeed != 0) {
        double d = std::atan2(-i->vspeed, i->hspeed) * 180.0 / M_PI;
        if (d < 0) d += 360.0;
        i->direction = d;
    }
}

void set_hspeed(Instance* i, double v) {
    i->hspeed = v;
    from_components(i);
}

void set_vspeed(Instance* i, double v) {
    i->vspeed = v;
    from_components(i);
}

static void dispatch(int type, int sub) {
    const std::vector<int>& objs = dispatch_list(type, sub);
    std::vector<Instance*> snap;
    for (int obj : objs) {
        snap = R->by_object[obj];
        for (Instance* i : snap) {
            if (i->dead || !i->active || i->object != obj) continue;
            perform_event(i, i, type, sub);
        }
    }
}

static void alarms() {
    std::vector<Instance*> snap = R->insts;
    for (Instance* i : snap) {
        if (i->dead || !i->active) continue;
        for (int a = 0; a < 12; a++) {
            if (i->alarm[a] <= 0) continue;
            i->alarm[a] -= 1;
            if (i->alarm[a] <= 0) {
                i->alarm[a] = -1;
                perform_event(i, i, EV_ALARM, a);
                if (i->dead) break;
            }
        }
    }
}

static void keyboard_events() {
    for (int t : {EV_KEYPRESS, EV_KEYBOARD, EV_KEYRELEASE}) {
        bool any = false;
        for (int k = 2; k < 256; k++) {
            bool on = t == EV_KEYBOARD ? key_down(k) : (t == EV_KEYPRESS ? key_pressed(k) : key_released(k));
            if (!on) continue;
            any = true;
            dispatch(t, k);
        }
        dispatch(t, any ? 1 : 0);
    }
}

static void move_instances() {
    for (Instance* i : R->insts) {
        if (i->dead || !i->active) continue;
        if (i->friction != 0 && i->speed != 0) {
            double s = i->speed > 0 ? std::max(0.0, i->speed - i->friction) : std::min(0.0, i->speed + i->friction);
            set_speed(i, s);
        }
        if (i->gravity != 0) {
            double r = i->gravity_direction * M_PI / 180.0;
            i->hspeed += i->gravity * std::cos(r);
            i->vspeed -= i->gravity * std::sin(r);
            from_components(i);
        }
        if (i->path >= 0) path_step(i);
        i->x += i->hspeed;
        i->y += i->vspeed;
    }
}

static void boundary_events() {
    std::vector<Instance*> snap = R->insts;
    for (Instance* i : snap) {
        if (i->dead || !i->active) continue;
        bool outside = lookup(i->object, EV_OTHER, 0) != nullptr;
        bool boundary = lookup(i->object, EV_OTHER, 1) != nullptr;
        if (!outside && !boundary) continue;
        double l, t, r, b;
        if (i->sprite < 0 && i->mask < 0) {
            l = r = i->x;
            t = b = i->y;
        } else {
            bbox(i, l, t, r, b);
        }
        if (outside && (r < 0 || l > R->room_w || b < 0 || t > R->room_h)) perform_event(i, i, EV_OTHER, 0);
        if (boundary && (l < 0 || r > R->room_w || t < 0 || b > R->room_h)) perform_event(i, i, EV_OTHER, 1);
    }
}

static void collision_events() {
    std::vector<Instance*> snap = R->insts;
    for (Instance* a : snap) {
        if (a->dead || !a->active) continue;
        if (a->object < 0) continue;
        if (a->object >= (int)g_ref_objects) continue;
        RefSpan list = refs(EV_COLLISION, a->object);
        if (list.empty()) continue;
        for (const EventRef& e : list) {
            if (e.sub < 0 || e.sub >= (int)R->game->objects.size()) continue;
            std::vector<Instance*> others;
            for (Instance* b : R->insts) {
                if (b == a || b->dead || !b->active) continue;
                if (object_is(b->object, e.sub)) others.push_back(b);
            }
            for (Instance* b : others) {
                if (a->dead) break;
                if (b->dead || !b->active) continue;
                if (!collide_instances(a, b)) continue;
                bool solid = a->solid || b->solid;
                if (solid) {
                    a->x = a->xprevious;
                    a->y = a->yprevious;
                    b->x = b->xprevious;
                    b->y = b->yprevious;
                }
                run_event(&e, a, b, EV_COLLISION);
                if (solid && !a->dead) {
                    a->x += a->hspeed;
                    a->y += a->vspeed;
                    if (!b->dead) {
                        b->x += b->hspeed;
                        b->y += b->vspeed;
                    }
                    if (!b->dead && collide_instances(a, b)) {
                        a->x = a->xprevious;
                        a->y = a->yprevious;
                        b->x = b->xprevious;
                        b->y = b->yprevious;
                    }
                }
            }
        }
    }
}

static void animate() {
    std::vector<Instance*> snap = R->insts;
    bool gms2 = R->game->gms2();
    double fps = R->game->fps > 0 ? R->game->fps : 30;
    for (Instance* i : snap) {
        if (i->dead || !i->active) continue;
        int n = sprite_frames(i->sprite);
        if (gms2 && i->sprite >= 0 && i->sprite < (int)R->game->sprites.size()) {
            const Sprite& sp = R->game->sprites[i->sprite];
            i->image_index += i->image_speed * (sp.speed_type == 0 ? sp.speed / fps : sp.speed);
        } else {
            i->image_index += i->image_speed;
        }
        if (n <= 0) continue;
        bool ended = false;
        if (i->image_index >= n) {
            i->image_index -= n;
            ended = true;
        } else if (i->image_index < 0) {
            i->image_index += n;
            ended = true;
        }
        if (ended) perform_event(i, i, EV_OTHER, 7);
    }
}

static void scroll_backgrounds() {
    for (auto& b : R->bgs) {
        b.x += b.hspeed;
        b.y += b.vspeed;
    }
}

static void follow_views() {
    if (!R->views_enabled) return;
    for (auto& v : R->views) {
        if (!v.visible || v.object < 0) continue;
        Instance* t = v.object >= FIRST_ID ? find_instance(v.object) : first_of(v.object);
        if (!t) continue;
        double ix = t->x, iy = t->y;
        double nx = v.x, ny = v.y;
        if (2 * v.hborder >= v.w) {
            nx = ix - v.w / 2;
        } else if (ix - v.hborder < v.x) {
            nx = ix - v.hborder;
        } else if (ix + v.hborder > v.x + v.w) {
            nx = ix + v.hborder - v.w;
        }
        if (2 * v.vborder >= v.h) {
            ny = iy - v.h / 2;
        } else if (iy - v.vborder < v.y) {
            ny = iy - v.vborder;
        } else if (iy + v.vborder > v.y + v.h) {
            ny = iy + v.vborder - v.h;
        }
        nx = std::max(0.0, std::min(nx, (double)R->room_w - v.w));
        ny = std::max(0.0, std::min(ny, (double)R->room_h - v.h));
        if (v.hspeed >= 0) nx = v.x + std::max(-(double)v.hspeed, std::min((double)v.hspeed, nx - v.x));
        if (v.vspeed >= 0) ny = v.y + std::max(-(double)v.vspeed, std::min((double)v.vspeed, ny - v.y));
        v.x = nx;
        v.y = ny;
    }
}

static void save_room_state() {
    if (R->room < 0) return;
    SavedRoom& s = R->saved_rooms[R->room];
    for (Instance* i : s.insts) delete i;
    s.insts.clear();
    s.saved = true;
    for (Instance* i : R->insts) {
        if (i->dead || i->persistent) continue;
        s.insts.push_back(i);
        R->by_id.erase(i->id);
        auto& list = R->by_object[i->object];
        list.erase(std::remove(list.begin(), list.end(), i), list.end());
    }
    R->insts.erase(std::remove_if(R->insts.begin(), R->insts.end(), [](Instance* i) { return !i->dead && !i->persistent; }), R->insts.end());
    s.tiles = R->tiles;
    for (int k = 0; k < 8; k++) {
        s.bgs[k] = R->bgs[k];
        s.views[k] = R->views[k];
    }
    s.views_enabled = R->views_enabled;
    s.color = R->room_color;
    s.draw_color = R->room_draw_color;
    s.layers = R->layers;
    g_tile_gen++;
    s.elements.clear();
    for (auto& kv : R->elements) s.elements.push_back(kv.second);
    for (Instance* i : s.insts) {
        if (i->element) {
            R->elements.erase(i->element);
        }
    }
}

static void drop_room_instances() {
    for (Instance* i : std::vector<Instance*>(R->insts)) {
        if (i->dead || i->persistent) continue;
        perform_event(i, i, EV_CLEANUP, 0);
        i->dead = true;
    }
    for (Instance* i : R->insts) {
        if (!i->persistent) i->dead = true;
    }
    purge();
}

static void cleanup_all_instances() {
    for (Instance* i : std::vector<Instance*>(R->insts)) {
        if (!i->dead) perform_event(i, i, EV_CLEANUP, 0);
    }
}

void update_port_extents() {
    double right = 0, bottom = 0;
    if (R->views_enabled) {
        for (const ViewState& v : R->views) {
            if (!v.visible) continue;
            right = std::max(right, v.px + v.pw);
            bottom = std::max(bottom, v.py + v.ph);
        }
    }
    R->port_w = right;
    R->port_h = bottom;
}

static void enter_room(int index) {
    Game& g = *R->game;
    Room& rm = g.rooms[index];
    crumb::room(rm.name.c_str());
    crumb::Scope at("room: enter");
    plat::log("room %d %s: entering, heap used %u KB", index, rm.name.c_str(), (unsigned)(plat::heap_used() >> 10));
    load_room(g, rm);
    R->room = index;
    R->room_w = rm.w;
    R->room_h = rm.h;
    R->room_speed = g.gms2() ? (int)std::lround(g.fps) : (rm.speed > 0 ? rm.speed : 30);
    R->room_persistent = rm.persistent;
    auto saved_at = R->saved_rooms.find(index);
    if (saved_at != R->saved_rooms.end() && saved_at->second.saved) {
        SavedRoom& saved = saved_at->second;
        R->room_color = saved.color;
        R->room_draw_color = saved.draw_color;
        R->views_enabled = saved.views_enabled;
        for (int k = 0; k < 8; k++) {
            R->bgs[k] = saved.bgs[k];
            R->views[k] = saved.views[k];
        }
        R->tiles = saved.tiles;
        update_port_extents();
        if (g.gms2()) {
            std::vector<Layer> keep_layers = R->layers;
            std::vector<Element> keep;
            for (auto& kv : R->elements) {
                if (kv.second.type == EL_INSTANCE) keep.push_back(kv.second);
            }
            R->layers = saved.layers;
            g_tile_gen++;
            g_anim_serial++;
            R->elements.clear();
            for (const Element& e : saved.elements) R->elements[e.id] = e;
            for (const Element& e : keep) {
                Layer* l = layer_by_id(e.layer);
                if (!l) {
                    for (const Layer& old : keep_layers) {
                        if (old.id == e.layer) {
                            l = layer_at_depth(old.depth, true);
                            break;
                        }
                    }
                }
                if (!l) continue;
                Element moved = e;
                moved.layer = l->id;
                R->elements[moved.id] = moved;
                l->elements.push_back(moved.id);
                l->tgen++;
            }
            saved.layers.clear();
            saved.elements.clear();
        }
        for (Instance* i : saved.insts) {
            R->insts.push_back(i);
            R->by_id[i->id] = i;
            R->by_object[i->object].push_back(i);
        }
        R->saved_rooms.erase(saved_at);
        for (Instance* i : std::vector<Instance*>(R->insts)) perform_event(i, i, EV_OTHER, 4);
        return;
    }
    R->room_color = rm.color;
    R->room_draw_color = rm.draw_color;
    R->views_enabled = (rm.flags & 1) != 0;
    std::unordered_map<int, int> inst_layer;
    if (g.gms2()) {
        std::vector<Element> keep;
        for (auto& kv : R->elements) {
            if (kv.second.type == EL_INSTANCE) keep.push_back(kv.second);
        }
        std::vector<Layer> old_layers = R->layers;
        layers_enter_room(rm, inst_layer);
        for (const Element& e : keep) {
            Instance* i = R->by_id.count(e.inst) ? R->by_id[e.inst] : nullptr;
            if (!i || i->dead) continue;
            i->element = 0;
            double depth = i->depth;
            for (const Layer& old : old_layers) {
                if (old.id == e.layer) depth = old.depth;
            }
            Layer* l = layer_at_depth(depth, true);
            layers_place(i, l->id);
        }
        for (Camera& c : R->cameras) c.alive = false;
    }
    static const RoomLayout no_layout;
    const RoomLayout& layout = rm.layout ? *rm.layout : no_layout;
    for (int k = 0; k < 8; k++) {
        const RoomBackground& b = layout.bgs[k];
        BackgroundState& s = R->bgs[k];
        s = BackgroundState();
        s.visible = b.enabled;
        s.foreground = b.foreground;
        s.index = b.bg;
        s.x = b.x;
        s.y = b.y;
        s.htiled = b.htiled;
        s.vtiled = b.vtiled;
        s.hspeed = b.hspeed;
        s.vspeed = b.vspeed;
        s.stretch = b.stretch;
        const RoomView& v = layout.views[k];
        ViewState& w = R->views[k];
        w = ViewState();
        w.visible = v.enabled;
        w.x = v.x;
        w.y = v.y;
        w.w = v.w;
        w.h = v.h;
        w.px = v.px;
        w.py = v.py;
        w.pw = v.pw;
        w.ph = v.ph;
        w.hborder = v.hborder;
        w.vborder = v.vborder;
        w.hspeed = v.hspeed;
        w.vspeed = v.vspeed;
        w.object = v.object;
        if (g.gms2()) {
            w.camera = camera_create(v.x, v.y, v.w, v.h);
            Camera* c = camera_get(w.camera);
            c->target = v.object;
            c->hborder = v.hborder;
            c->vborder = v.vborder;
            c->hspeed = v.hspeed;
            c->vspeed = v.vspeed;
        }
    }
    update_port_extents();
    R->tiles.clear();
    for (const RoomTile& t : rm.tiles) {
        TileState s;
        s.bg = t.bg;
        s.sx = t.sx;
        s.sy = t.sy;
        s.w = t.w;
        s.h = t.h;
        s.id = t.id;
        s.x = t.x;
        s.y = t.y;
        s.depth = t.depth;
        s.xscale = t.scx;
        s.yscale = t.scy;
        s.alpha = ((t.color >> 24) & 255) / 255.0;
        if ((t.color >> 24) == 0) s.alpha = 1;
        s.blend = t.color & 0xFFFFFF;
        s.visible = true;
        R->tiles.push_back(s);
    }
    std::stable_sort(R->tiles.begin(), R->tiles.end(), [](const TileState& a, const TileState& b) { return a.depth > b.depth; });
    std::vector<std::pair<Instance*, const RoomInstance*>> fresh;
    for (const RoomInstance& ri : rm.insts) {
        if (ri.object < 0 || ri.object >= (int)g.objects.size()) continue;
        if (R->by_id.count(ri.id)) {
            Instance* existing = R->by_id[ri.id];
            if (existing && !existing->dead && existing->persistent) continue;
        }
        Instance* i = add_instance(ri.x, ri.y, ri.object, ri.id, false);
        if (g.gms2()) {
            auto it = inst_layer.find(ri.id);
            if (it != inst_layer.end()) layers_place(i, it->second);
            else layers_set_depth(i, i->depth);
            i->image_speed = ri.image_speed;
            i->image_index = ri.image_index;
        }
        i->image_xscale = ri.sx;
        i->image_yscale = ri.sy;
        i->image_angle = ri.rotation;
        i->image_blend = ri.color & 0xFFFFFF;
        uint32_t a = ri.color >> 24;
        i->image_alpha = a ? a / 255.0 : 1.0;
        if (ri.id >= R->next_id) R->next_id = ri.id + 1;
        if (ri.id > g_last_room_id) g_last_room_id = ri.id;
        fresh.push_back({i, &ri});
    }
    for (auto& [i, ri] : fresh) {
        perform_event(i, i, EV_PRECREATE, 0);
        if (ri->pre_code >= 0 && !i->dead) run_code(ri->pre_code, i, i);
        if (!i->dead) perform_event(i, i, EV_CREATE, 0);
        if (ri->code >= 0 && !i->dead) run_code(ri->code, i, i);
    }
    if (rm.code >= 0) run_code(rm.code, &R->global_self, &R->global_self);
    if (g_first_room) {
        g_first_room = false;
        for (Instance* i : std::vector<Instance*>(R->insts)) perform_event(i, i, EV_OTHER, 2);
    }
    for (Instance* i : std::vector<Instance*>(R->insts)) {
        if (!i->dead) perform_event(i, i, EV_OTHER, 4);
    }
}

static bool g_switch = false;
static std::string g_switch_dir, g_switch_args;

void request_game_change(const std::string& dir, const std::string& args) {
    g_switch = true;
    g_switch_dir = dir;
    g_switch_args = args;
    R->end_game = true;
}

bool take_game_change(std::string& dir, std::string& args) {
    if (!g_switch) return false;
    g_switch = false;
    dir = g_switch_dir;
    args = g_switch_args;
    return true;
}

void goto_room(int room) {
    if (room < 0 || room >= (int)R->game->rooms.size()) return;
    R->next_room = room;
}

void game_restart() { R->restart = true; }

static void change_room() {
    int target = R->next_room;
    R->next_room = -1;
    for (Instance* i : std::vector<Instance*>(R->insts)) {
        if (!i->dead) perform_event(i, i, EV_OTHER, 5);
    }
    if (R->room >= 0 && R->room_persistent) save_room_state();
    else drop_room_instances();
    if (R->room >= 0 && R->room != target) unload_room(R->game->rooms[R->room]);
    purge();
    layers_release_static();
    enter_room(target);
}

static void reset_state() {
    for (Instance* i : R->insts) delete i;
    R->insts.clear();
    R->by_id.clear();
    for (auto& l : R->by_object) l.clear();
    for (auto& s : R->saved_rooms) {
        for (Instance* i : s.second.insts) delete i;
    }
    R->saved_rooms.clear();
    R->global_self.vars.clear();
    layers_clear();
    R->cameras.clear();
    R->room = -1;
    R->next_room = -1;
    g_first_room = true;
    sound_stop_all();
    reset_draw_state();
}

static void start() {
    Game& g = *R->game;
    for (int code : g.global_init) run_code(code, &R->global_self, &R->global_self);
    int first = g.room_order.empty() ? 0 : g.room_order[0];
    const std::string& want = plat::options().start_room;
    if (!want.empty()) {
        for (size_t k = 0; k < g.rooms.size(); k++) {
            if (g.rooms[k].name == want) first = (int)k;
        }
    }
    R->next_room = first;
    change_room();
}

void shutdown_game() {
    if (!R) return;
    reset_state();
    for (Camera& c : R->cameras) c.alive = false;
    draw_shutdown();
    run_reset_hooks();
    std::vector<EventRef>().swap(g_refs);
    std::vector<uint32_t>().swap(g_ref_slots);
    std::vector<uint32_t>().swap(g_ref_base);
    std::vector<uint16_t>().swap(g_ref_mask);
    g_ref_objects = 0;
    g_dispatch.clear();
    g_context.clear();
    g_last_room_id = FIRST_ID;
    delete R;
    R = nullptr;
    unlink_game();
}

bool boot(Game& g) {
    g_pad_announced = false;
    R = new Runner();
    R->game = &g;
    R->next_id = std::max(FIRST_ID, g.last_obj + 1);
    R->global_self.id = GLOBAL;
    R->global_self.object = -1;
    R->global_self.is_struct = true;
    R->global_self.refs = 1 << 30;
    R->app_w = g.window_w;
    R->app_h = g.window_h;
    if (g.gms2()) R->room_speed = (int)std::lround(g.fps);
    R->by_object.assign(g.objects.size(), {});
    R->saved_rooms.clear();
    build_events(g);
    if (!link_game(g)) return false;
    return true;
}

void time_sources_step();

static void audio_group_loaded(int group) {
    int map = ds_map_new();
    ds_map_put(map, Value("type"), Value("audiogroup_load"), true);
    ds_map_put(map, Value("group_id"), Value((double)group), true);
    int prev = g_async_load;
    g_async_load = map;
    for (Instance* i : std::vector<Instance*>(R->insts)) {
        if (!i->dead && i->active) perform_event(i, i, EV_OTHER, 72);
    }
    g_async_load = prev;
    ds_map_free(map);
}

static void announce_gamepad() {
    if (g_pad_announced) return;
    if (dispatch_list(EV_OTHER, 75).empty()) {
        g_pad_announced = true;
        return;
    }
    std::vector<Instance*> targets;
    for (Instance* i : R->insts) {
        if (!i->dead && i->active && lookup(i->object, EV_OTHER, 75)) targets.push_back(i);
    }
    if (targets.empty()) return;
    g_pad_announced = true;
    int map = ds_map_new();
    ds_map_put(map, Value("event_type"), Value("gamepad discovered"), true);
    ds_map_put(map, Value("pad_index"), Value(0.0), true);
    int prev = g_async_load;
    g_async_load = map;
    for (Instance* i : targets) perform_event(i, i, EV_OTHER, 75);
    g_async_load = prev;
    ds_map_free(map);
}

static void step(bool draw) {
    double t = plat::time_seconds();
    auto lap = [&](int phase) {
        double now = plat::time_seconds();
        g_prof.phase[phase] += now - t;
        t = now;
    };
    g_prof.steps++;
    time_sources_step();
    for (Instance* i : R->insts) {
        if (i->dead || !i->active) continue;
        i->xprevious = i->x;
        i->yprevious = i->y;
        i->path_positionprevious = i->path_position;
    }
    crumb::phase("step: begin");
    dispatch(EV_STEP, 1);
    for (int group; (group = sound_group_event()) >= 0;) audio_group_loaded(group);
    lap(PROF_BEGIN);
    crumb::phase("step: alarms");
    alarms();
    keyboard_events();
    lap(PROF_ALARMS);
    crumb::phase("step");
    dispatch(EV_STEP, 0);
    lap(PROF_STEP);
    crumb::phase("step: movement");
    move_instances();
    boundary_events();
    crumb::phase("step: collisions");
    collision_events();
    lap(PROF_MOVE);
    crumb::phase("step: end");
    dispatch(EV_STEP, 2);
    lap(PROF_END);
    crumb::phase("step: particles");
    particles_step();
    scroll_backgrounds();
    if (R->game->gms2()) {
        layers_step();
        cameras_follow();
    } else {
        follow_views();
    }
    lap(PROF_WORLD);
    crumb::phase("draw");
    if (draw) {
        draw_frame();
        dialogue_commit();
    }
    bottom_ui_step();
    lap(PROF_DRAW);
    crumb::phase("step: cleanup");
    animate();
    purge();
    lap(PROF_CLEANUP);
    R->steps++;
}

static void script_room_step() {
    std::string want;
    if (!testing::room_due(plat::frame_count(), want)) return;
    const Game& g = *R->game;
    int target = -1;
    if (!want.empty() && std::isdigit((unsigned char)want[0])) {
        target = std::atoi(want.c_str());
    } else {
        for (size_t k = 0; k < g.rooms.size(); k++) {
            if (g.rooms[k].name == want) target = (int)k;
        }
    }
    if (target < 0 || target >= (int)g.rooms.size()) return;
    plat::log("room %d %s", target, g.rooms[target].name.c_str());
    goto_room(target);
}

static void script_call_step() {
    std::string want;
    if (!testing::call_due(plat::frame_count(), want)) return;
    const Game& g = *R->game;
    std::string fn = "gml_Script_" + want;
    for (size_t c = 0; c < g.codes.size(); c++) {
        if (g.codes[c].name != fn && g.codes[c].name != want) continue;
        Instance* self = nullptr;
        for (Instance* i : R->insts) {
            if (!i->dead) {
                self = i;
                break;
            }
        }
        uint64_t start = plat::time_us();
        run_code((int)c, self, self);
        plat::log("call %s took %llu us", want.c_str(), (unsigned long long)(plat::time_us() - start));
        return;
    }
    plat::log("call %s: no such script", want.c_str());
}

static void tour_step() {
    int every = plat::options().tour;
    if (every <= 0 || plat::frame_count() < (uint64_t)plat::options().tour_start) return;
    static uint64_t last = 0;
    static int at = 0;
    if (R->steps - last < (uint64_t)every) return;
    last = R->steps;
    if (at >= (int)R->game->rooms.size()) {
        if (at > 0) usage_flush(R->game->rooms[at - 1].name.c_str());
        plat::request_exit();
        return;
    }
    if (at > 0) usage_flush(R->game->rooms[at - 1].name.c_str());
    plat::log("tour %d %s", at, R->game->rooms[at].name.c_str());
    goto_room(at++);
}

void run_game() {
    start();
    double acc = 0;
    const bool realtime = !plat::options().fast && !plat::options().headless;
    double last = plat::time_seconds();
#if defined(__NDS__)
    double step_cost = 0;
#endif
    while (plat::running() && !R->end_game) {
        plat::poll();
        crumb::phase("input");
        input_frame();
        if (realtime) {
            double now = plat::time_seconds();
            acc += std::min(now - last, 0.1) * R->room_speed;
            last = now;
        } else {
            acc += R->room_speed / 60.0;
        }
#if defined(__NDS__)
        if (step_cost * R->room_speed >= 1.0) acc = std::min(acc, 1.0);
#endif
        while (acc >= 1.0 && plat::running()) {
            acc -= 1.0;
            input_update();
            // Text boxes look for a new press while they draw, so the step that has it can't be skipped.
            const bool show = !realtime || acc < 1.0 || input_changed();
            crumb::phase("sound");
            sound_update();
            crumb::phase("video");
            video_step();
#if defined(__NDS__)
            double step_from = plat::time_seconds();
            step(show);
            step_cost = plat::time_seconds() - step_from;
#else
            step(show);
#endif
            announce_gamepad();
            script_room_step();
            script_call_step();
            tour_step();
            if (R->restart) {
                R->restart = false;
                cleanup_all_instances();
                reset_state();
                start();
            } else if (R->next_room >= 0) {
                crumb::phase("room: change");
                double t0 = plat::time_seconds();
                change_room();
                g_prof.phase[PROF_ROOM] += plat::time_seconds() - t0;
            }
            if (acc > 4) acc = 0;
            if (realtime && show) {
                acc = std::min(acc, 2.0);
                break;
            }
        }
        plat::frame_end();
    }
}

}
