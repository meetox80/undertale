#include <algorithm>
#include <cmath>

#include "natives.h"

namespace gm {

static bool g_relative = false;

static Value v_instance_create(Frame&, Value* a, int) {
    Instance* i = create_instance(num(a[0]), num(a[1]), inum(a[2]));
    return Value(i ? (double)i->id : (double)NOONE);
}

static Value v_instance_destroy(Frame& f, Value* a, int n) {
    if (n > 0) {
        std::vector<Instance*> list;
        collect(inum(a[0]), f, list);
        bool ev = n < 2 || a[1].truthy();
        for (Instance* i : list) destroy_instance(i, ev);
        return Value(0.0);
    }
    destroy_instance(f.self, true);
    return Value(0.0);
}

static Value v_instance_exists(Frame& f, Value* a, int) {
    int t = inum(a[0]);
    std::vector<Instance*> list;
    collect(t, f, list);
    return Value(!list.empty());
}

static Value v_instance_number(Frame& f, Value* a, int) {
    std::vector<Instance*> list;
    collect(inum(a[0]), f, list);
    return Value((double)list.size());
}

static Value v_instance_find(Frame& f, Value* a, int) {
    std::vector<Instance*> list;
    collect(inum(a[0]), f, list);
    int n = inum(a[1]);
    if (n < 0 || n >= (int)list.size()) return Value((double)NOONE);
    return Value((double)list[n]->id);
}

static Value v_instance_position(Frame& f, Value* a, int) {
    std::vector<Instance*> list;
    collect(inum(a[2]), f, list);
    for (Instance* i : list) {
        if (collide_point(i, num(a[0]), num(a[1]), true)) return Value((double)i->id);
    }
    return Value((double)NOONE);
}

static Value v_instance_change(Frame& f, Value* a, int) {
    change_instance(f.self, inum(a[0]), a[1].truthy());
    return Value(0.0);
}

static Value v_instance_activate_all(Frame&, Value*, int) {
    instance_activate_all();
    return Value(0.0);
}

static Value v_instance_activate_object(Frame&, Value* a, int) {
    instance_activate_object(inum(a[0]));
    return Value(0.0);
}

static Value v_instance_deactivate_all(Frame& f, Value* a, int) {
    instance_deactivate_all(a[0].truthy(), f.self);
    return Value(0.0);
}

static Value v_instance_deactivate_object(Frame&, Value* a, int) {
    instance_deactivate_object(inum(a[0]));
    return Value(0.0);
}

static Value v_event_inherited(Frame& f, Value*, int) {
    inherited_event(f);
    return Value(0.0);
}

static Value v_event_perform(Frame& f, Value* a, int) {
    perform_event(f.self, f.other, inum(a[0]), inum(a[1]));
    return Value(0.0);
}

static Value v_event_perform_object(Frame& f, Value* a, int) {
    perform_event_object(f.self, f.other, inum(a[0]), inum(a[1]), inum(a[2]));
    return Value(0.0);
}

static Value v_event_user(Frame& f, Value* a, int) {
    perform_event(f.self, f.other, EV_OTHER, 10 + inum(a[0]));
    return Value(0.0);
}

static Value v_room_goto(Frame&, Value* a, int) {
    goto_room(inum(a[0]));
    return Value(0.0);
}

static int order_index(int room) {
    auto& o = g_game->room_order;
    for (size_t i = 0; i < o.size(); i++) {
        if (o[i] == room) return (int)i;
    }
    return -1;
}

static int room_step(int room, int d) {
    auto& o = g_game->room_order;
    int k = order_index(room);
    if (k < 0) return -1;
    k += d;
    if (k < 0 || k >= (int)o.size()) return -1;
    return o[k];
}

static Value v_room_goto_next(Frame&, Value*, int) {
    goto_room(room_step(R->room, 1));
    return Value(0.0);
}

static Value v_room_goto_previous(Frame&, Value*, int) {
    goto_room(room_step(R->room, -1));
    return Value(0.0);
}

static Value v_room_next(Frame&, Value* a, int) { return Value((double)room_step(inum(a[0]), 1)); }
static Value v_room_previous(Frame&, Value* a, int) { return Value((double)room_step(inum(a[0]), -1)); }

static Value v_room_restart(Frame&, Value*, int) {
    goto_room(R->room);
    return Value(0.0);
}

static Value v_room_set_persistent(Frame&, Value* a, int) {
    int r = inum(a[0]);
    if (r >= 0 && r < (int)g_game->rooms.size()) {
        g_game->rooms[r].persistent = a[1].truthy();
        if (r == R->room) R->room_persistent = a[1].truthy();
    }
    return Value(0.0);
}

static Value v_room_get_name(Frame&, Value* a, int) {
    int r = inum(a[0]);
    if (r < 0 || r >= (int)g_game->rooms.size()) return Value("<undefined>");
    return Value(g_game->rooms[r].name);
}

static Value v_room_exists(Frame&, Value* a, int) {
    int r = inum(a[0]);
    return Value(r >= 0 && r < (int)g_game->rooms.size());
}

static Value v_object_get_name(Frame&, Value* a, int) {
    int o = inum(a[0]);
    if (o < 0 || o >= (int)g_game->objects.size()) return Value("<undefined>");
    return Value(g_game->objects[o].name);
}

static Value v_object_exists(Frame&, Value* a, int) {
    int o = inum(a[0]);
    return Value(o >= 0 && o < (int)g_game->objects.size());
}

static Value v_object_get_parent(Frame&, Value* a, int) {
    int o = inum(a[0]);
    if (o < 0 || o >= (int)g_game->objects.size()) return Value(-1.0);
    return Value((double)g_game->objects[o].parent);
}

static Value v_object_is_ancestor(Frame&, Value* a, int) {
    int o = inum(a[0]), p = inum(a[1]);
    if (o < 0 || o >= (int)g_game->objects.size() || o == p) return Value(false);
    return Value(object_is(g_game->objects[o].parent, p));
}

template <class Test>
static Value first_hit(Frame& f, int target, bool notme, Test test) {
    std::vector<Instance*> list;
    collect(target, f, list);
    for (Instance* i : list) {
        if (notme && i == f.self) continue;
        if (test(i)) return Value((double)i->id);
    }
    return Value((double)NOONE);
}

static Value v_collision_point(Frame& f, Value* a, int) {
    double x = num(a[0]), y = num(a[1]);
    bool prec = a[3].truthy();
    return first_hit(f, inum(a[2]), a[4].truthy(), [&](Instance* i) { return collide_point(i, x, y, prec); });
}

static Value v_collision_rectangle(Frame& f, Value* a, int) {
    double x1 = num(a[0]), y1 = num(a[1]), x2 = num(a[2]), y2 = num(a[3]);
    bool prec = a[5].truthy();
    return first_hit(f, inum(a[4]), a[6].truthy(), [&](Instance* i) { return collide_rect(i, x1, y1, x2, y2, prec); });
}

static Value v_collision_line(Frame& f, Value* a, int) {
    double x1 = num(a[0]), y1 = num(a[1]), x2 = num(a[2]), y2 = num(a[3]);
    bool prec = a[5].truthy();
    return first_hit(f, inum(a[4]), a[6].truthy(), [&](Instance* i) { return collide_line(i, x1, y1, x2, y2, prec); });
}

static Value v_collision_circle(Frame& f, Value* a, int) {
    double x = num(a[0]), y = num(a[1]), r = num(a[2]);
    bool prec = a[4].truthy();
    return first_hit(f, inum(a[3]), a[5].truthy(), [&](Instance* i) { return collide_circle(i, x, y, r, prec); });
}

static Value v_place_meeting(Frame& f, Value* a, int) {
    Instance* self = f.self;
    double ox = self->x, oy = self->y;
    self->x = num(a[0]);
    self->y = num(a[1]);
    Value r = first_hit(f, inum(a[2]), true, [&](Instance* i) { return collide_instances(self, i); });
    self->x = ox;
    self->y = oy;
    return Value(r.as_int() != NOONE);
}

static Value v_place_free(Frame& f, Value* a, int) {
    Instance* self = f.self;
    double ox = self->x, oy = self->y;
    self->x = num(a[0]);
    self->y = num(a[1]);
    bool hit = false;
    for (Instance* i : R->insts) {
        if (i == self || i->dead || !i->active || !i->solid) continue;
        if (collide_instances(self, i)) {
            hit = true;
            break;
        }
    }
    self->x = ox;
    self->y = oy;
    return Value(!hit);
}

static double bbox_distance(Instance* a, double x, double y) {
    double l, t, r, b;
    bbox(a, l, t, r, b);
    double dx = x < l ? l - x : (x > r ? x - r : 0);
    double dy = y < t ? t - y : (y > b ? y - b : 0);
    return std::sqrt(dx * dx + dy * dy);
}

static Value v_distance_to_point(Frame& f, Value* a, int) { return Value(bbox_distance(f.self, num(a[0]), num(a[1]))); }

static Value v_distance_to_object(Frame& f, Value* a, int) {
    std::vector<Instance*> list;
    collect(inum(a[0]), f, list);
    double best = 1e10;
    double l1, t1, r1, b1;
    bbox(f.self, l1, t1, r1, b1);
    for (Instance* i : list) {
        if (i == f.self) continue;
        double l2, t2, r2, b2;
        bbox(i, l2, t2, r2, b2);
        double dx = l2 > r1 ? l2 - r1 : (l1 > r2 ? l1 - r2 : 0);
        double dy = t2 > b1 ? t2 - b1 : (t1 > b2 ? t1 - b2 : 0);
        best = std::min(best, std::sqrt(dx * dx + dy * dy));
    }
    return Value(best);
}

static Value v_move_snap(Frame& f, Value* a, int) {
    double hs = num(a[0]), vs = num(a[1]);
    if (hs > 0) f.self->x = std::round(f.self->x / hs) * hs;
    if (vs > 0) f.self->y = std::round(f.self->y / vs) * vs;
    return Value(0.0);
}

static Value v_move_towards_point(Frame& f, Value* a, int) {
    Instance* i = f.self;
    double d = std::atan2(-(num(a[1]) - i->y), num(a[0]) - i->x) * 180.0 / M_PI;
    i->direction = d < 0 ? d + 360 : d;
    set_speed(i, num(a[2]));
    return Value(0.0);
}

static Value v_motion_set(Frame& f, Value* a, int) {
    f.self->direction = num(a[0]);
    set_speed(f.self, num(a[1]));
    return Value(0.0);
}

static Value v_motion_add(Frame& f, Value* a, int) {
    Instance* i = f.self;
    double r = num(a[0]) * M_PI / 180.0;
    i->hspeed += num(a[1]) * std::cos(r);
    i->vspeed -= num(a[1]) * std::sin(r);
    set_hspeed(i, i->hspeed);
    return Value(0.0);
}

static Value v_path_start(Frame& f, Value* a, int) {
    path_start(f.self, inum(a[0]), num(a[1]), inum(a[2]), a[3].truthy());
    return Value(0.0);
}

static Value v_path_end(Frame& f, Value*, int) {
    path_end(f.self);
    return Value(0.0);
}

static Value v_action_set_relative(Frame&, Value* a, int) {
    g_relative = a[0].truthy();
    return Value(0.0);
}

static Value v_action_create_object(Frame& f, Value* a, int) {
    double x = num(a[1]), y = num(a[2]);
    if (g_relative) {
        x += f.self->x;
        y += f.self->y;
    }
    create_instance(x, y, inum(a[0]));
    return Value(0.0);
}

static Value v_action_kill_object(Frame& f, Value*, int) {
    destroy_instance(f.self, true);
    return Value(0.0);
}

static Value v_action_move(Frame& f, Value* a, int) {
    const std::string& dirs = a[0].str();
    static const double angles[9] = {225, 270, 315, 180, -1, 0, 135, 90, 45};
    std::vector<int> pick;
    for (size_t k = 0; k < dirs.size() && k < 9; k++) {
        if (dirs[k] == '1') pick.push_back((int)k);
    }
    if (pick.empty()) return Value(0.0);
    int k = pick[(size_t)random_real((double)pick.size()) % pick.size()];
    double sp = num(a[1]);
    if (g_relative) sp += f.self->speed;
    if (angles[k] < 0) {
        set_speed(f.self, 0);
    } else {
        f.self->direction = angles[k];
        set_speed(f.self, sp);
    }
    return Value(0.0);
}

static Value v_action_move_point(Frame& f, Value* a, int) {
    double x = num(a[0]), y = num(a[1]);
    if (g_relative) {
        x += f.self->x;
        y += f.self->y;
    }
    Value args[3] = {Value(x), Value(y), a[2]};
    return v_move_towards_point(f, args, 3);
}

static Value v_action_move_to(Frame& f, Value* a, int) {
    double x = num(a[0]), y = num(a[1]);
    if (g_relative) {
        x += f.self->x;
        y += f.self->y;
    }
    f.self->x = x;
    f.self->y = y;
    return Value(0.0);
}

static Value v_action_previous_room(Frame&, Value*, int) {
    goto_room(room_step(R->room, -1));
    return Value(0.0);
}

static Value v_action_set_alarm(Frame& f, Value* a, int) {
    int k = inum(a[1]);
    if (k >= 0 && k < 12) f.self->alarm[k] = (g_relative ? f.self->alarm[k] : 0) + std::trunc(num(a[0]));
    return Value(0.0);
}

static Value v_action_set_friction(Frame& f, Value* a, int) {
    f.self->friction = (g_relative ? f.self->friction : 0) + num(a[0]);
    return Value(0.0);
}

static Value v_action_set_gravity(Frame& f, Value* a, int) {
    f.self->gravity_direction = num(a[0]);
    f.self->gravity = (g_relative ? f.self->gravity : 0) + num(a[1]);
    return Value(0.0);
}

static Value v_action_set_hspeed(Frame& f, Value* a, int) {
    set_hspeed(f.self, (g_relative ? f.self->hspeed : 0) + num(a[0]));
    return Value(0.0);
}

static Value v_action_set_vspeed(Frame& f, Value* a, int) {
    set_vspeed(f.self, (g_relative ? f.self->vspeed : 0) + num(a[0]));
    return Value(0.0);
}

static Value v_action_set_motion(Frame& f, Value* a, int) {
    if (g_relative) {
        Value args[2] = {a[0], a[1]};
        return v_motion_add(f, args, 2);
    }
    f.self->direction = num(a[0]);
    set_speed(f.self, num(a[1]));
    return Value(0.0);
}

void add_world(std::vector<Native>& out) {
    static const Native table[] = {
        {"instance_create", v_instance_create},
        {"instance_destroy", v_instance_destroy},
        {"instance_exists", v_instance_exists},
        {"instance_number", v_instance_number},
        {"instance_find", v_instance_find},
        {"instance_position", v_instance_position},
        {"instance_change", v_instance_change},
        {"instance_activate_all", v_instance_activate_all},
        {"instance_activate_object", v_instance_activate_object},
        {"instance_deactivate_all", v_instance_deactivate_all},
        {"instance_deactivate_object", v_instance_deactivate_object},
        {"event_inherited", v_event_inherited},
        {"event_perform", v_event_perform},
        {"event_perform_object", v_event_perform_object},
        {"event_user", v_event_user},
        {"room_goto", v_room_goto},
        {"room_goto_next", v_room_goto_next},
        {"room_goto_previous", v_room_goto_previous},
        {"room_next", v_room_next},
        {"room_previous", v_room_previous},
        {"room_restart", v_room_restart},
        {"room_set_persistent", v_room_set_persistent},
        {"room_get_name", v_room_get_name},
        {"room_exists", v_room_exists},
        {"object_get_name", v_object_get_name},
        {"object_exists", v_object_exists},
        {"object_get_parent", v_object_get_parent},
        {"object_is_ancestor", v_object_is_ancestor},
        {"collision_point", v_collision_point},
        {"collision_rectangle", v_collision_rectangle},
        {"collision_line", v_collision_line},
        {"collision_circle", v_collision_circle},
        {"place_meeting", v_place_meeting},
        {"place_free", v_place_free},
        {"distance_to_point", v_distance_to_point},
        {"distance_to_object", v_distance_to_object},
        {"move_snap", v_move_snap},
        {"move_towards_point", v_move_towards_point},
        {"motion_set", v_motion_set},
        {"motion_add", v_motion_add},
        {"path_start", v_path_start},
        {"path_end", v_path_end},
        {"action_set_relative", v_action_set_relative},
        {"action_create_object", v_action_create_object},
        {"action_kill_object", v_action_kill_object},
        {"action_move", v_action_move},
        {"action_move_point", v_action_move_point},
        {"action_move_to", v_action_move_to},
        {"action_previous_room", v_action_previous_room},
        {"action_set_alarm", v_action_set_alarm},
        {"action_set_friction", v_action_set_friction},
        {"action_set_gravity", v_action_set_gravity},
        {"action_set_hspeed", v_action_set_hspeed},
        {"action_set_vspeed", v_action_set_vspeed},
        {"action_set_motion", v_action_set_motion},
    };
    out.insert(out.end(), std::begin(table), std::end(table));
}

}
