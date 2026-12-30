#pragma once
#include <cstdint>
#include <string>
#include <deque>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "data.h"
#include "value.h"

namespace gm {

constexpr int SELF = -1;
constexpr int OTHER = -2;
constexpr int ALL = -3;
constexpr int NOONE = -4;
constexpr int GLOBAL = -5;
constexpr int BUILTIN = -6;
constexpr int LOCAL = -7;
constexpr int STACKTOP = -9;
constexpr int ARGUMENT = -15;
constexpr int STATIC = -16;
constexpr int FIRST_ID = 100000;

struct VarMap {
    struct Slot {
        int key;
        Value v;
    };
    Slot* slots = nullptr;
    int cap = 0;
    int count = 0;
    VarMap() = default;
    VarMap(const VarMap&) = delete;
    VarMap& operator=(const VarMap&) = delete;
    ~VarMap() { clear(); }
    Value* find(int key) const;
    Value& get(int key);
    void erase(int key);
    void clear();
    template <class F>
    void each(F fn) const {
        for (int i = 0; i < cap; i++) {
            if (slots[i].key >= 0) fn(slots[i].key, slots[i].v);
        }
    }
};

__attribute__((always_inline)) inline Value* VarMap::find(int key) const {
    if (!cap) return nullptr;
    uint32_t mask = (uint32_t)cap - 1;
    for (uint32_t i = ((uint32_t)key * 2654435761u) & mask;; i = (i + 1) & mask) {
        if (slots[i].key == key) return &slots[i].v;
        if (slots[i].key == -1) return nullptr;
    }
}

struct Instance {
    int id = 0;
    int object = -1;
    bool is_struct = false;
    int refs = 0;
    Instance* proto = nullptr;
    int layer = -1;
    int element = 0;
    double x = 0, y = 0, xstart = 0, ystart = 0, xprevious = 0, yprevious = 0;
    double hspeed = 0, vspeed = 0, speed = 0, direction = 0;
    double friction = 0, gravity = 0, gravity_direction = 270;
    int sprite = -1;
    double image_index = 0, image_speed = 1, image_xscale = 1, image_yscale = 1, image_angle = 0, image_alpha = 1;
    uint32_t image_blend = 0xFFFFFF;
    int mask = -1;
    double depth = 0;
    bool visible = true, solid = false, persistent = false;
    bool active = true;
    bool dead = false;
    bool cleaned = false;
    bool in_room = true;
    double alarm[12] = {-1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1};
    int path = -1;
    double path_position = 0, path_positionprevious = 0, path_speed = 0, path_scale = 1, path_orientation = 0;
    int path_endaction = 0;
    double path_xstart = 0, path_ystart = 0;
    double path_xoffset = 0, path_yoffset = 0;
    VarMap vars;
};

struct ViewState {
    int camera = -1;
    int surface = -1;
    bool visible = false;
    double x = 0, y = 0, w = 0, h = 0;
    double px = 0, py = 0, pw = 0, ph = 0;
    double angle = 0;
    int hborder = 0, vborder = 0, hspeed = -1, vspeed = -1;
    int object = -1;
};

struct BackgroundState {
    bool visible = false, foreground = false;
    int index = -1;
    double x = 0, y = 0;
    bool htiled = false, vtiled = false;
    double hspeed = 0, vspeed = 0;
    double xscale = 1, yscale = 1;
    uint32_t blend = 0xFFFFFF;
    double alpha = 1;
    bool stretch = false;
};

struct TileState {
    int bg, sx, sy, w, h, id;
    double x, y, depth, xscale, yscale, alpha;
    uint32_t blend;
    bool visible;
};

struct Frame {
    Instance* self;
    Instance* other;
    Value* locals;
    Value* args;
    int argc;
    int code;
    int cap;
};

using Builtin = Value (*)(Frame& f, Value* args, int argc);

struct Native {
    const char* name;
    Builtin fn;
};

enum ElementType { EL_BACKGROUND = 1, EL_INSTANCE = 2, EL_SPRITE = 4, EL_TILEMAP = 5, EL_PARTICLES = 6, EL_TILE = 7 };

struct Element {
    int id = 0;
    int type = 0;
    int layer = -1;
    int inst = 0;
    int asset = -1;
    double x = 0, y = 0;
    double xscale = 1, yscale = 1;
    double angle = 0;
    uint32_t blend = 0xFFFFFF;
    double alpha = 1;
    double index = 0, speed = 0;
    int speed_type = 0;
    bool visible = true;
    bool htiled = false, vtiled = false, stretch = false;
    int sx = 0, sy = 0, w = 0, h = 0;
    double depth = 0;
    std::vector<uint32_t> cells;
};

struct Layer {
    int id = 0;
    std::string name;
    double depth = 0;
    double x = 0, y = 0, hspeed = 0, vspeed = 0;
    bool visible = true;
    bool managed = false;
    int shader = -1;
    Value script_begin, script_end;
    std::vector<int> elements;
    uint32_t tgen = 0;
};

struct Camera {
    bool alive = false;
    double x = 0, y = 0, w = 0, h = 0;
    double angle = 0;
    int target = -1;
    double hborder = 0, vborder = 0, hspeed = -1, vspeed = -1;
};

struct SavedRoom {
    bool saved = false;
    std::vector<Layer> layers;
    std::vector<Element> elements;
    std::vector<Instance*> insts;
    std::vector<TileState> tiles;
    BackgroundState bgs[8];
    ViewState views[8];
    bool views_enabled = false;
    uint32_t color = 0;
    bool draw_color = true;
};

struct Runner {
    Game* game = nullptr;
    int room = -1;
    int next_room = -1;
    bool restart = false;
    bool end_game = false;
    int room_speed = 30;
    int room_w = 0, room_h = 0;
    bool room_persistent = false;
    uint32_t room_color = 0;
    bool room_draw_color = true;
    bool views_enabled = false;
    int view_current = 0;
    ViewState views[8];
    BackgroundState bgs[8];
    std::vector<TileState> tiles;
    std::unordered_map<int, SavedRoom> saved_rooms;
    int next_id = FIRST_ID;
    std::vector<Instance*> insts;
    std::unordered_map<int, Instance*> by_id;
    std::vector<std::vector<Instance*>> by_object;
    std::vector<std::vector<int>> descendants;
    std::vector<std::vector<int>> resolved[EV_COUNT];
    Instance global_self;
    uint64_t steps = 0;
    double fps = 30;
    bool app_surface = true;
    bool app_surface_draw = true;
    std::vector<Layer> layers;
    std::unordered_map<int, Element> elements;
    int next_layer_id = 1000000;
    int next_element_id = 1;
    std::vector<Camera> cameras;
    int gui_w = 0, gui_h = 0;
    int app_w = 0, app_h = 0;
    double port_w = 0, port_h = 0;
};

extern Runner* R;

class VarNames {
public:
    int find(std::string_view s) const;
    int add(std::string_view s);
    std::string_view operator[](int id) const { return {m_entries[(size_t)id].text, m_entries[(size_t)id].len}; }
    int size() const { return (int)m_entries.size(); }

private:
    struct Entry {
        const char* text;
        uint32_t len;
    };
    const char* store(std::string_view s);
    void grow();
    std::vector<Entry> m_entries;
    std::vector<int> m_table;
    std::vector<char*> m_blocks;
    char* m_at = nullptr;
    size_t m_left = 0;
};

struct VarInfo {
    VarNames names;
    std::vector<int> builtin;
};

extern VarInfo g_vars;

int var_id(const std::string& name);
int builtin_id(const std::string& name);
const int16_t* builtin_offsets(int& count);
bool builtin_get(Frame& f, Instance* inst, int bid, int index, Value& out);
bool builtin_set(Frame& f, Instance* inst, int bid, int index, const Value& v);
bool builtin_is_array(int bid);

bool link_game(Game& g);
void unlink_game();
size_t memory_trim(size_t want);
Value run_code(int code, Instance* self, Instance* other, Value* args = nullptr, int argc = 0);
bool run_text_hook(int table, Value* args, int argc, Value& out);
Value call_script(int script, Frame& f, Value* args, int argc);
Value call_function(int fn, Frame& f, Value* args, int argc);
Value call_value(Frame& f, const Value& fn, Value* args, int argc);
Value call_value_on(Frame& f, const Value& fn, Instance* self, Value* args, int argc);
bool callable(const Value& fn);
int function_index(const std::string& name);
int script_function(int script);
const std::string& function_name(int fn);
Instance* new_struct();
Value self_value(Instance* i);
Instance* value_target(Frame& f, const Value& v);
Value* struct_find(Instance* s, int id);
int64_t array_owner(Frame& f);
const Native* find_native(const std::string& name);
void register_natives(std::vector<Native>& out);
int function_count();
std::string current_location();

Instance* find_instance(int id);
Instance* first_of(int object);
void collect(int target, Frame& f, std::vector<Instance*>& out);
bool object_is(int object, int ancestor);
Instance* create_instance(double x, double y, int object, bool run_create = true);
void destroy_instance(Instance* inst, bool run_event = true);
void change_instance(Instance* inst, int object, bool events);
void perform_event(Instance* inst, Instance* other, int type, int sub);
bool perform_event_object(Instance* inst, Instance* other, int object, int type, int sub);
int find_event(int object, int type, int sub);
void inherited_event(Frame& f);
void set_speed(Instance* i, double speed);
void set_direction(Instance* i, double dir);
void set_hspeed(Instance* i, double v);
void set_vspeed(Instance* i, double v);
int current_event_type();
int current_event_sub();
int current_event_object();

void layers_enter_room(Room& rm, std::unordered_map<int, int>& inst_layer);
void layers_place(Instance* i, int layer);
void layers_set_depth(Instance* i, double depth);
void layers_remove(Instance* i);
void layers_step();
void layers_clear();
void layers_release_static();
Layer* layer_by_id(int id);
Layer* layer_at_depth(double depth, bool create);
extern uint32_t g_anim_serial;
Element* element_by_id(int id);
extern uint32_t g_tile_gen;
int camera_create(double x, double y, double w, double h);
void update_port_extents();
Camera* camera_get(int id);
void cameras_follow();
void draw_layers();
void animate_sprite(double& index, double speed, int speed_type, int sprite);
bool layer_drawable(Instance* i);
void add_layers(std::vector<Native>& out);
void request_game_change(const std::string& dir, const std::string& args);
bool take_game_change(std::string& dir, std::string& args);
void shutdown_game();
void goto_room(int room);
void game_restart();
void run_game();

enum ProfPhase { PROF_BEGIN, PROF_ALARMS, PROF_STEP, PROF_MOVE, PROF_END, PROF_WORLD, PROF_DRAW, PROF_CLEANUP, PROF_ROOM, PROF_COUNT };
struct FrameProfile {
    double phase[PROF_COUNT] = {};
    int steps = 0;
    double worst_event = 0;
    uint64_t worst_ticks = 0;
    int worst_object = -1;
    int worst_type = -1;
    int worst_sub = -1;
    struct Top {
        int object = -1;
        int type = -1;
        int sub = -1;
        double time = 0;
        int count = 0;
    };
    static constexpr int TOP = 5;
    Top top[TOP];
};
FrameProfile frame_profile_take();
const char* prof_phase_name(int phase);
std::string prof_object_name(int object);
std::string prof_room_name();
bool boot(Game& g);

void instance_activate_all();
void instance_activate_object(int obj);
void instance_deactivate_all(bool notme, Instance* self);
void instance_deactivate_object(int obj);

double sprite_width(int sprite);
double sprite_height(int sprite);
int sprite_frames(int sprite);
void bbox(Instance* i, double& l, double& t, double& r, double& b);
bool collide_point(Instance* i, double x, double y, bool precise);
bool collide_rect(Instance* i, double x1, double y1, double x2, double y2, bool precise);
bool collide_line(Instance* i, double x1, double y1, double x2, double y2, bool precise);
bool collide_circle(Instance* i, double x, double y, double r, bool precise);
bool collide_instances(Instance* a, Instance* b);

void path_start(Instance* i, int path, double speed, int endaction, bool absolute);
void path_end(Instance* i);
void path_step(Instance* i);

void log_once(const std::string& msg);
double random_real(double n);
void random_seed(uint32_t s);
uint32_t random_get_seed();

}
