#include <cmath>
#include <ctime>
#include <unordered_map>

#include "../platform/platform.h"
#include "draw.h"
#include "input.h"
#include "runtime.h"

namespace gm {

enum Var {
    V_X, V_Y, V_XSTART, V_YSTART, V_XPREVIOUS, V_YPREVIOUS, V_HSPEED, V_VSPEED, V_SPEED, V_DIRECTION, V_FRICTION, V_GRAVITY, V_GRAVITY_DIRECTION,
    V_SPRITE_INDEX, V_IMAGE_INDEX, V_IMAGE_SPEED, V_IMAGE_XSCALE, V_IMAGE_YSCALE, V_IMAGE_ANGLE, V_IMAGE_ALPHA, V_IMAGE_BLEND, V_IMAGE_NUMBER,
    V_SPRITE_WIDTH, V_SPRITE_HEIGHT, V_SPRITE_XOFFSET, V_SPRITE_YOFFSET, V_MASK_INDEX, V_DEPTH, V_VISIBLE, V_SOLID, V_PERSISTENT, V_ID, V_OBJECT_INDEX,
    V_ALARM, V_BBOX_LEFT, V_BBOX_RIGHT, V_BBOX_TOP, V_BBOX_BOTTOM, V_PATH_INDEX, V_PATH_POSITION, V_PATH_POSITIONPREVIOUS, V_PATH_SPEED, V_PATH_SCALE,
    V_PATH_ORIENTATION, V_PATH_ENDACTION, V_ROOM, V_ROOM_FIRST, V_ROOM_LAST, V_ROOM_WIDTH, V_ROOM_HEIGHT, V_ROOM_SPEED, V_ROOM_PERSISTENT, V_ROOM_CAPTION,
    V_BACKGROUND_COLOR, V_BACKGROUND_SHOWCOLOR, V_VIEW_ENABLED, V_VIEW_CURRENT, V_VIEW_VISIBLE, V_VIEW_XVIEW, V_VIEW_YVIEW, V_VIEW_WVIEW, V_VIEW_HVIEW,
    V_VIEW_XPORT, V_VIEW_YPORT, V_VIEW_WPORT, V_VIEW_HPORT, V_VIEW_ANGLE, V_VIEW_HBORDER, V_VIEW_VBORDER, V_VIEW_HSPEED, V_VIEW_VSPEED, V_VIEW_OBJECT,
    V_BACKGROUND_VISIBLE, V_BACKGROUND_FOREGROUND, V_BACKGROUND_INDEX, V_BACKGROUND_X, V_BACKGROUND_Y, V_BACKGROUND_WIDTH, V_BACKGROUND_HEIGHT,
    V_BACKGROUND_HTILED, V_BACKGROUND_VTILED, V_BACKGROUND_XSCALE, V_BACKGROUND_YSCALE, V_BACKGROUND_HSPEED, V_BACKGROUND_VSPEED, V_BACKGROUND_BLEND,
    V_BACKGROUND_ALPHA, V_CURRENT_TIME, V_CURRENT_YEAR, V_CURRENT_MONTH, V_CURRENT_DAY, V_CURRENT_WEEKDAY, V_CURRENT_HOUR, V_CURRENT_MINUTE,
    V_CURRENT_SECOND, V_FPS, V_FPS_REAL, V_OS_TYPE, V_OS_DEVICE, V_OS_BROWSER, V_OS_VERSION, V_APPLICATION_SURFACE, V_KEYBOARD_LASTCHAR,
    V_KEYBOARD_LASTKEY, V_KEYBOARD_KEY, V_MOUSE_X, V_MOUSE_Y, V_MOUSE_BUTTON, V_MOUSE_LASTBUTTON, V_ASYNC_LOAD, V_WORKING_DIRECTORY,
    V_PROGRAM_DIRECTORY, V_TEMP_DIRECTORY, V_GAME_ID, V_GAME_DISPLAY_NAME, V_GAME_PROJECT_NAME, V_UNDEFINED, V_ARGUMENT, V_ARGUMENT_COUNT,
    V_ARGUMENT0, V_ARGUMENT15 = V_ARGUMENT0 + 15, V_INSTANCE_COUNT, V_INSTANCE_ID, V_DEBUG_MODE, V_EVENT_TYPE, V_EVENT_NUMBER, V_EVENT_OBJECT,
    V_PI, V_TRUE, V_FALSE, V_NOONE_VAR, V_LAYER, V_VIEW_CAMERA, V_VIEW_SURFACE_ID, V_DELTA_TIME, V_INFINITY, V_POINTER_NULL, V_CURSOR_SPRITE,
    V_SCORE, V_COUNT
};

static const char* const NAMES[] = {
    "x", "y", "xstart", "ystart", "xprevious", "yprevious", "hspeed", "vspeed", "speed", "direction", "friction", "gravity", "gravity_direction",
    "sprite_index", "image_index", "image_speed", "image_xscale", "image_yscale", "image_angle", "image_alpha", "image_blend", "image_number",
    "sprite_width", "sprite_height", "sprite_xoffset", "sprite_yoffset", "mask_index", "depth", "visible", "solid", "persistent", "id", "object_index",
    "alarm", "bbox_left", "bbox_right", "bbox_top", "bbox_bottom", "path_index", "path_position", "path_positionprevious", "path_speed", "path_scale",
    "path_orientation", "path_endaction", "room", "room_first", "room_last", "room_width", "room_height", "room_speed", "room_persistent", "room_caption",
    "background_color", "background_showcolor", "view_enabled", "view_current", "view_visible", "view_xview", "view_yview", "view_wview", "view_hview",
    "view_xport", "view_yport", "view_wport", "view_hport", "view_angle", "view_hborder", "view_vborder", "view_hspeed", "view_vspeed", "view_object",
    "background_visible", "background_foreground", "background_index", "background_x", "background_y", "background_width", "background_height",
    "background_htiled", "background_vtiled", "background_xscale", "background_yscale", "background_hspeed", "background_vspeed", "background_blend",
    "background_alpha", "current_time", "current_year", "current_month", "current_day", "current_weekday", "current_hour", "current_minute",
    "current_second", "fps", "fps_real", "os_type", "os_device", "os_browser", "os_version", "application_surface", "keyboard_lastchar",
    "keyboard_lastkey", "keyboard_key", "mouse_x", "mouse_y", "mouse_button", "mouse_lastbutton", "async_load", "working_directory",
    "program_directory", "temp_directory", "game_id", "game_display_name", "game_project_name", "undefined", "argument", "argument_count",
    "argument0", "argument1", "argument2", "argument3", "argument4", "argument5", "argument6", "argument7", "argument8", "argument9", "argument10",
    "argument11", "argument12", "argument13", "argument14", "argument15", "instance_count", "instance_id", "debug_mode", "event_type", "event_number",
    "event_object", "pi", "true", "false", "noone", "layer", "view_camera", "view_surface_id", "delta_time", "infinity", "pointer_null",
    "cursor_sprite", "score",
};

static_assert(sizeof(NAMES) / sizeof(NAMES[0]) == V_COUNT, "builtin names");

int g_async_load = -1;

int builtin_id(const std::string& name) {
    static std::unordered_map<std::string, int> map;
    if (map.empty()) {
        for (int i = 0; i < V_COUNT; i++) map[NAMES[i]] = i;
    }
    auto it = map.find(name);
    return it == map.end() ? -1 : it->second;
}

static int g_score = 0;
static int g_cursor_sprite = -1;

bool builtin_is_array(int bid) {
    switch (bid) {
        case V_VIEW_CAMERA:
        case V_VIEW_SURFACE_ID:
        case V_ALARM:
        case V_VIEW_VISIBLE:
        case V_VIEW_XVIEW:
        case V_VIEW_YVIEW:
        case V_VIEW_WVIEW:
        case V_VIEW_HVIEW:
        case V_VIEW_XPORT:
        case V_VIEW_YPORT:
        case V_VIEW_WPORT:
        case V_VIEW_HPORT:
        case V_VIEW_ANGLE:
        case V_VIEW_HBORDER:
        case V_VIEW_VBORDER:
        case V_VIEW_HSPEED:
        case V_VIEW_VSPEED:
        case V_VIEW_OBJECT:
        case V_BACKGROUND_VISIBLE:
        case V_BACKGROUND_FOREGROUND:
        case V_BACKGROUND_INDEX:
        case V_BACKGROUND_X:
        case V_BACKGROUND_Y:
        case V_BACKGROUND_WIDTH:
        case V_BACKGROUND_HEIGHT:
        case V_BACKGROUND_HTILED:
        case V_BACKGROUND_VTILED:
        case V_BACKGROUND_XSCALE:
        case V_BACKGROUND_YSCALE:
        case V_BACKGROUND_HSPEED:
        case V_BACKGROUND_VSPEED:
        case V_BACKGROUND_BLEND:
        case V_BACKGROUND_ALPHA:
        case V_ARGUMENT: return true;
    }
    return false;
}

static struct tm now_tm() {
    std::time_t t = std::time(nullptr);
    struct tm out;
#if defined(_WIN32)
    localtime_s(&out, &t);
#else
    localtime_r(&t, &out);
#endif
    return out;
}

static double bg_dim(int bg, bool w) {
    if (bg < 0 || bg >= (int)g_game->backgrounds.size()) return 0;
    int t = g_game->backgrounds[bg].tex;
    if (t < 0 || t >= (int)g_game->items.size()) return 0;
    return w ? g_game->items[t].bw : g_game->items[t].bh;
}

const int16_t* builtin_offsets(int& count) {
    static int16_t table[V_COUNT];
    static bool ready = false;
    if (!ready) {
        ready = true;
        for (int16_t& o : table) o = -1;
        alignas(Instance) static char probe[sizeof(Instance)];
        Instance* p = reinterpret_cast<Instance*>(probe);
        auto at = [&](int bid, const double& field) { table[bid] = (int16_t)((const char*)&field - probe); };
        at(V_X, p->x);
        at(V_Y, p->y);
        at(V_XSTART, p->xstart);
        at(V_YSTART, p->ystart);
        at(V_XPREVIOUS, p->xprevious);
        at(V_YPREVIOUS, p->yprevious);
        at(V_HSPEED, p->hspeed);
        at(V_VSPEED, p->vspeed);
        at(V_SPEED, p->speed);
        at(V_DIRECTION, p->direction);
        at(V_IMAGE_INDEX, p->image_index);
        at(V_IMAGE_SPEED, p->image_speed);
        at(V_IMAGE_XSCALE, p->image_xscale);
        at(V_IMAGE_YSCALE, p->image_yscale);
        at(V_IMAGE_ANGLE, p->image_angle);
        at(V_IMAGE_ALPHA, p->image_alpha);
        at(V_DEPTH, p->depth);
    }
    count = V_COUNT;
    return table;
}

bool builtin_get(Frame& f, Instance* i, int bid, int index, Value& out) {
    int k = index < 0 ? 0 : index;
    int v8 = k & 7;
    ViewState& vw = R->views[v8];
    BackgroundState& bg = R->bgs[v8];
    switch (bid) {
        case V_X: out = Value(i->x); return true;
        case V_Y: out = Value(i->y); return true;
        case V_XSTART: out = Value(i->xstart); return true;
        case V_YSTART: out = Value(i->ystart); return true;
        case V_XPREVIOUS: out = Value(i->xprevious); return true;
        case V_YPREVIOUS: out = Value(i->yprevious); return true;
        case V_HSPEED: out = Value(i->hspeed); return true;
        case V_VSPEED: out = Value(i->vspeed); return true;
        case V_SPEED: out = Value(i->speed); return true;
        case V_DIRECTION: out = Value(i->direction); return true;
        case V_FRICTION: out = Value(i->friction); return true;
        case V_GRAVITY: out = Value(i->gravity); return true;
        case V_GRAVITY_DIRECTION: out = Value(i->gravity_direction); return true;
        case V_SPRITE_INDEX: out = Value((double)i->sprite); return true;
        case V_IMAGE_INDEX: out = Value(i->image_index); return true;
        case V_IMAGE_SPEED: out = Value(i->image_speed); return true;
        case V_IMAGE_XSCALE: out = Value(i->image_xscale); return true;
        case V_IMAGE_YSCALE: out = Value(i->image_yscale); return true;
        case V_IMAGE_ANGLE: out = Value(i->image_angle); return true;
        case V_IMAGE_ALPHA: out = Value(i->image_alpha); return true;
        case V_IMAGE_BLEND: out = Value((double)i->image_blend); return true;
        case V_IMAGE_NUMBER: out = Value((double)sprite_frames(i->sprite)); return true;
        case V_SPRITE_WIDTH: out = Value(sprite_width(i->sprite) * i->image_xscale); return true;
        case V_SPRITE_HEIGHT: out = Value(sprite_height(i->sprite) * i->image_yscale); return true;
        case V_SPRITE_XOFFSET: out = Value(i->sprite >= 0 && i->sprite < (int)g_game->sprites.size() ? (double)g_game->sprites[i->sprite].ox : 0.0); return true;
        case V_SPRITE_YOFFSET: out = Value(i->sprite >= 0 && i->sprite < (int)g_game->sprites.size() ? (double)g_game->sprites[i->sprite].oy : 0.0); return true;
        case V_MASK_INDEX: out = Value((double)i->mask); return true;
        case V_DEPTH: out = Value(i->depth); return true;
        case V_LAYER: out = Value((double)i->layer); return true;
        case V_VIEW_CAMERA: out = Value((double)vw.camera); return true;
        case V_VIEW_SURFACE_ID: out = Value((double)vw.surface); return true;
        case V_DELTA_TIME: out = Value(1000000.0 / (R->room_speed > 0 ? R->room_speed : 30)); return true;
        case V_INFINITY: out = Value(HUGE_VAL); return true;
        case V_POINTER_NULL: out = Value::ptr(nullptr); return true;
        case V_CURSOR_SPRITE: out = Value((double)g_cursor_sprite); return true;
        case V_SCORE: out = Value((double)g_score); return true;
        case V_VISIBLE: out = Value(i->visible); return true;
        case V_SOLID: out = Value(i->solid); return true;
        case V_PERSISTENT: out = Value(i->persistent); return true;
        case V_ID: out = Value((double)i->id); return true;
        case V_OBJECT_INDEX: out = Value((double)i->object); return true;
        case V_ALARM: out = Value(k < 12 ? i->alarm[k] : -1.0); return true;
        case V_BBOX_LEFT:
        case V_BBOX_RIGHT:
        case V_BBOX_TOP:
        case V_BBOX_BOTTOM: {
            double l, t, r, b;
            bbox(i, l, t, r, b);
            out = Value(bid == V_BBOX_LEFT ? l : bid == V_BBOX_RIGHT ? r : bid == V_BBOX_TOP ? t : b);
            return true;
        }
        case V_PATH_INDEX: out = Value((double)i->path); return true;
        case V_PATH_POSITION: out = Value(i->path_position); return true;
        case V_PATH_POSITIONPREVIOUS: out = Value(i->path_positionprevious); return true;
        case V_PATH_SPEED: out = Value(i->path_speed); return true;
        case V_PATH_SCALE: out = Value(i->path_scale); return true;
        case V_PATH_ORIENTATION: out = Value(i->path_orientation); return true;
        case V_PATH_ENDACTION: out = Value((double)i->path_endaction); return true;
        case V_ROOM: out = Value((double)R->room); return true;
        case V_ROOM_FIRST: out = Value(g_game->room_order.empty() ? 0.0 : (double)g_game->room_order.front()); return true;
        case V_ROOM_LAST: out = Value(g_game->room_order.empty() ? 0.0 : (double)g_game->room_order.back()); return true;
        case V_ROOM_WIDTH: out = Value((double)R->room_w); return true;
        case V_ROOM_HEIGHT: out = Value((double)R->room_h); return true;
        case V_ROOM_SPEED: out = Value((double)R->room_speed); return true;
        case V_ROOM_PERSISTENT: out = Value(R->room_persistent); return true;
        case V_ROOM_CAPTION: out = Value(R->room >= 0 ? g_game->rooms[R->room].caption : std::string()); return true;
        case V_BACKGROUND_COLOR: out = Value((double)(R->room_color & 0xFFFFFF)); return true;
        case V_BACKGROUND_SHOWCOLOR: out = Value(R->room_draw_color); return true;
        case V_VIEW_ENABLED: out = Value(R->views_enabled); return true;
        case V_VIEW_CURRENT: out = Value((double)R->view_current); return true;
        case V_VIEW_VISIBLE: out = Value(vw.visible); return true;
        case V_VIEW_XVIEW: out = Value(vw.x); return true;
        case V_VIEW_YVIEW: out = Value(vw.y); return true;
        case V_VIEW_WVIEW: out = Value(vw.w); return true;
        case V_VIEW_HVIEW: out = Value(vw.h); return true;
        case V_VIEW_XPORT: out = Value(vw.px); return true;
        case V_VIEW_YPORT: out = Value(vw.py); return true;
        case V_VIEW_WPORT: out = Value(vw.pw); return true;
        case V_VIEW_HPORT: out = Value(vw.ph); return true;
        case V_VIEW_ANGLE: out = Value(vw.angle); return true;
        case V_VIEW_HBORDER: out = Value((double)vw.hborder); return true;
        case V_VIEW_VBORDER: out = Value((double)vw.vborder); return true;
        case V_VIEW_HSPEED: out = Value((double)vw.hspeed); return true;
        case V_VIEW_VSPEED: out = Value((double)vw.vspeed); return true;
        case V_VIEW_OBJECT: out = Value((double)vw.object); return true;
        case V_BACKGROUND_VISIBLE: out = Value(bg.visible); return true;
        case V_BACKGROUND_FOREGROUND: out = Value(bg.foreground); return true;
        case V_BACKGROUND_INDEX: out = Value((double)bg.index); return true;
        case V_BACKGROUND_X: out = Value(bg.x); return true;
        case V_BACKGROUND_Y: out = Value(bg.y); return true;
        case V_BACKGROUND_WIDTH: out = Value(bg_dim(bg.index, true)); return true;
        case V_BACKGROUND_HEIGHT: out = Value(bg_dim(bg.index, false)); return true;
        case V_BACKGROUND_HTILED: out = Value(bg.htiled); return true;
        case V_BACKGROUND_VTILED: out = Value(bg.vtiled); return true;
        case V_BACKGROUND_XSCALE: out = Value(bg.xscale); return true;
        case V_BACKGROUND_YSCALE: out = Value(bg.yscale); return true;
        case V_BACKGROUND_HSPEED: out = Value(bg.hspeed); return true;
        case V_BACKGROUND_VSPEED: out = Value(bg.vspeed); return true;
        case V_BACKGROUND_BLEND: out = Value((double)bg.blend); return true;
        case V_BACKGROUND_ALPHA: out = Value(bg.alpha); return true;
        case V_CURRENT_TIME: out = Value((double)(plat::time_us() / 1000)); return true;
        case V_CURRENT_YEAR: out = Value((double)(now_tm().tm_year + 1900)); return true;
        case V_CURRENT_MONTH: out = Value((double)(now_tm().tm_mon + 1)); return true;
        case V_CURRENT_DAY: out = Value((double)now_tm().tm_mday); return true;
        case V_CURRENT_WEEKDAY: out = Value((double)now_tm().tm_wday); return true;
        case V_CURRENT_HOUR: out = Value((double)now_tm().tm_hour); return true;
        case V_CURRENT_MINUTE: out = Value((double)now_tm().tm_min); return true;
        case V_CURRENT_SECOND: out = Value((double)now_tm().tm_sec); return true;
        case V_FPS: out = Value((double)R->room_speed); return true;
        case V_FPS_REAL: out = Value((double)R->room_speed); return true;
        case V_OS_TYPE: out = Value(0.0); return true;
        case V_OS_DEVICE: out = Value(0.0); return true;
        case V_OS_BROWSER: out = Value(-1.0); return true;
        case V_OS_VERSION: out = Value(0.0); return true;
        case V_APPLICATION_SURFACE: out = Value((double)application_surface_id()); return true;
        case V_KEYBOARD_LASTCHAR: out = Value(std::string()); return true;
        case V_KEYBOARD_LASTKEY: out = Value((double)last_key()); return true;
        case V_KEYBOARD_KEY: out = Value((double)last_key()); return true;
        case V_MOUSE_X:
        case V_MOUSE_Y: out = Value(0.0); return true;
        case V_MOUSE_BUTTON:
        case V_MOUSE_LASTBUTTON: out = Value(0.0); return true;
        case V_ASYNC_LOAD: out = Value((double)g_async_load); return true;
        case V_WORKING_DIRECTORY:
        case V_PROGRAM_DIRECTORY:
        case V_TEMP_DIRECTORY: out = Value(std::string()); return true;
        case V_GAME_ID: out = Value(0.0); return true;
        case V_GAME_DISPLAY_NAME: out = Value(g_game->display_name); return true;
        case V_GAME_PROJECT_NAME: out = Value(g_game->name); return true;
        case V_UNDEFINED: out = Value(); return true;
        case V_ARGUMENT: out = k < f.argc ? f.args[k] : Value(); return true;
        case V_ARGUMENT_COUNT: out = Value((double)f.argc); return true;
        case V_INSTANCE_COUNT: {
            int n = 0;
            for (Instance* x : R->insts) n += !x->dead && x->active;
            out = Value((double)n);
            return true;
        }
        case V_DEBUG_MODE: out = Value(false); return true;
        case V_EVENT_TYPE: out = Value((double)current_event_type()); return true;
        case V_EVENT_NUMBER: out = Value((double)current_event_sub()); return true;
        case V_EVENT_OBJECT: out = Value((double)current_event_object()); return true;
        case V_PI: out = Value(M_PI); return true;
        case V_TRUE: out = Value(1.0); return true;
        case V_FALSE: out = Value(0.0); return true;
        case V_NOONE_VAR: out = Value((double)NOONE); return true;
        default: break;
    }
    if (bid >= V_ARGUMENT0 && bid <= V_ARGUMENT15) {
        int a = bid - V_ARGUMENT0;
        Value v = a < f.argc ? f.args[a] : Value();
        if (index < 0) out = v;
        else out = v.is_arr() ? array_get(v, index) : (index == 0 && !g_flat_arrays ? v : Value());
        return true;
    }
    out = Value();
    return false;
}

bool builtin_set(Frame& f, Instance* i, int bid, int index, const Value& v) {
    int k = index < 0 ? 0 : index;
    int v8 = k & 7;
    ViewState& vw = R->views[v8];
    BackgroundState& bg = R->bgs[v8];
    double d = v.num();
    switch (bid) {
        case V_X: i->x = d; return true;
        case V_Y: i->y = d; return true;
        case V_XSTART: i->xstart = d; return true;
        case V_YSTART: i->ystart = d; return true;
        case V_XPREVIOUS: i->xprevious = d; return true;
        case V_YPREVIOUS: i->yprevious = d; return true;
        case V_HSPEED: set_hspeed(i, d); return true;
        case V_VSPEED: set_vspeed(i, d); return true;
        case V_SPEED: set_speed(i, d); return true;
        case V_DIRECTION: set_direction(i, d); return true;
        case V_FRICTION: i->friction = d; return true;
        case V_GRAVITY: i->gravity = d; return true;
        case V_GRAVITY_DIRECTION: i->gravity_direction = d; return true;
        case V_SPRITE_INDEX: i->sprite = (int)d; return true;
        case V_IMAGE_INDEX: i->image_index = d; return true;
        case V_IMAGE_SPEED: i->image_speed = d; return true;
        case V_IMAGE_XSCALE: i->image_xscale = d; return true;
        case V_IMAGE_YSCALE: i->image_yscale = d; return true;
        case V_IMAGE_ANGLE: i->image_angle = d; return true;
        case V_IMAGE_ALPHA: i->image_alpha = d; return true;
        case V_IMAGE_BLEND: i->image_blend = (uint32_t)v.integer() & 0xFFFFFF; return true;
        case V_MASK_INDEX: i->mask = (int)d; return true;
        case V_DEPTH: layers_set_depth(i, d); return true;
        case V_LAYER:
            if (g_game->gms2() && !i->is_struct) layers_place(i, (int)d);
            return true;
        case V_VIEW_CAMERA: vw.camera = (int)d; return true;
        case V_VIEW_SURFACE_ID: vw.surface = (int)d; return true;
        case V_CURSOR_SPRITE: g_cursor_sprite = (int)d; return true;
        case V_SCORE: g_score = (int)d; return true;
        case V_VISIBLE: i->visible = v.truthy(); return true;
        case V_SOLID: i->solid = v.truthy(); return true;
        case V_PERSISTENT: i->persistent = v.truthy(); return true;
        case V_ALARM:
            if (k < 12) i->alarm[k] = std::trunc(d);
            return true;
        case V_PATH_POSITION: i->path_position = d; return true;
        case V_PATH_SPEED: i->path_speed = d; return true;
        case V_PATH_SCALE: i->path_scale = d; return true;
        case V_PATH_ORIENTATION: i->path_orientation = d; return true;
        case V_PATH_ENDACTION: i->path_endaction = (int)d; return true;
        case V_ROOM: goto_room((int)d); return true;
        case V_ROOM_SPEED:
            R->room_speed = std::max(1, (int)d);
            if (g_game->gms2()) g_game->fps = (float)R->room_speed;
            return true;
        case V_ROOM_PERSISTENT: R->room_persistent = v.truthy(); return true;
        case V_BACKGROUND_COLOR: R->room_color = (uint32_t)v.integer() & 0xFFFFFF; return true;
        case V_BACKGROUND_SHOWCOLOR: R->room_draw_color = v.truthy(); return true;
        case V_VIEW_ENABLED: R->views_enabled = v.truthy(); return true;
        case V_VIEW_VISIBLE: vw.visible = v.truthy(); return true;
        case V_VIEW_XVIEW: vw.x = d; return true;
        case V_VIEW_YVIEW: vw.y = d; return true;
        case V_VIEW_WVIEW: vw.w = d; return true;
        case V_VIEW_HVIEW: vw.h = d; return true;
        case V_VIEW_XPORT: vw.px = d; return true;
        case V_VIEW_YPORT: vw.py = d; return true;
        case V_VIEW_WPORT: vw.pw = d; return true;
        case V_VIEW_HPORT: vw.ph = d; return true;
        case V_VIEW_ANGLE: vw.angle = d; return true;
        case V_VIEW_HBORDER: vw.hborder = (int)d; return true;
        case V_VIEW_VBORDER: vw.vborder = (int)d; return true;
        case V_VIEW_HSPEED: vw.hspeed = (int)d; return true;
        case V_VIEW_VSPEED: vw.vspeed = (int)d; return true;
        case V_VIEW_OBJECT: vw.object = (int)d; return true;
        case V_BACKGROUND_VISIBLE: bg.visible = v.truthy(); return true;
        case V_BACKGROUND_FOREGROUND: bg.foreground = v.truthy(); return true;
        case V_BACKGROUND_INDEX: bg.index = (int)d; return true;
        case V_BACKGROUND_X: bg.x = d; return true;
        case V_BACKGROUND_Y: bg.y = d; return true;
        case V_BACKGROUND_HTILED: bg.htiled = v.truthy(); return true;
        case V_BACKGROUND_VTILED: bg.vtiled = v.truthy(); return true;
        case V_BACKGROUND_XSCALE: bg.xscale = d; return true;
        case V_BACKGROUND_YSCALE: bg.yscale = d; return true;
        case V_BACKGROUND_HSPEED: bg.hspeed = d; return true;
        case V_BACKGROUND_VSPEED: bg.vspeed = d; return true;
        case V_BACKGROUND_BLEND: bg.blend = (uint32_t)v.integer() & 0xFFFFFF; return true;
        case V_BACKGROUND_ALPHA: bg.alpha = d; return true;
        case V_ARGUMENT:
            if (k < f.argc) f.args[k] = v;
            return true;
        default: break;
    }
    if (bid >= V_ARGUMENT0 && bid <= V_ARGUMENT15) {
        int a = bid - V_ARGUMENT0;
        if (a >= f.argc) return true;
        if (index < 0) f.args[a] = v;
        else array_set(f.args[a], index, v, array_owner(f));
        return true;
    }
    return false;
}

}
