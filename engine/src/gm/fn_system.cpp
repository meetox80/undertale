#include <cctype>

#include "natives.h"
#include "runtime.h"

namespace gm {

std::vector<std::string> g_params;

void set_params(const std::string& line) {
    g_params.clear();
    size_t i = 0;
    while (i < line.size()) {
        while (i < line.size() && std::isspace((unsigned char)line[i])) i++;
        size_t start = i;
        while (i < line.size() && !std::isspace((unsigned char)line[i])) i++;
        if (i > start) g_params.push_back(line.substr(start, i - start));
    }
}

static Value v_game_change(Frame&, Value* a, int n) {
    request_game_change(n > 0 ? to_string(a[0]) : std::string(), n > 1 ? to_string(a[1]) : std::string());
    return Value(0.0);
}

static Value v_parameter_count(Frame&, Value*, int) { return Value((double)g_params.size()); }

static Value v_parameter_string(Frame&, Value* a, int) {
    int k = inum(a[0]);
    if (k == 0) return Value(g_game->name);
    if (k < 1 || k > (int)g_params.size()) return Value(std::string());
    return Value(g_params[k - 1]);
}

static Value v_display_set_gui_size(Frame&, Value* a, int) {
    R->gui_w = inum(a[0]);
    R->gui_h = inum(a[1]);
    return Value(0.0);
}

static Value v_display_get_gui_width(Frame&, Value*, int) { return Value((double)(R->gui_w > 0 ? R->gui_w : g_game->window_w)); }
static Value v_display_get_gui_height(Frame&, Value*, int) { return Value((double)(R->gui_h > 0 ? R->gui_h : g_game->window_h)); }

static Value v_application_get_position(Frame&, Value*, int) {
    Value out = new_array_value(0);
    auto& items = array_items(out.a);
    items = {Value(0.0), Value(0.0), Value((double)g_game->window_w), Value((double)g_game->window_h)};
    return out;
}

static Value v_mouse_none(Frame&, Value*, int) { return Value(false); }

struct TimeSource {
    bool alive = false;
    double left = 0, period = 0;
    int units = 0;
    bool repeat = false;
    Value fn;
};

static std::vector<TimeSource> g_sources;

void time_sources_step() {
    double fps = R->room_speed > 0 ? R->room_speed : 30;
    Frame f{&R->global_self, &R->global_self, nullptr, nullptr, 0, -1, 0};
    for (size_t i = 0; i < g_sources.size(); i++) {
        if (!g_sources[i].alive) continue;
        g_sources[i].left -= g_sources[i].units == 1 ? 1.0 : 1.0 / fps;
        if (g_sources[i].left > 0) continue;
        Value fn = g_sources[i].fn;
        if (g_sources[i].repeat) g_sources[i].left += g_sources[i].period;
        else g_sources[i] = TimeSource();
        call_value(f, fn, nullptr, 0);
    }
}

static Value v_call_later(Frame&, Value* a, int n) {
    TimeSource t;
    t.alive = true;
    t.period = t.left = num(a[0]);
    t.units = inum(a[1]);
    t.fn = a[2];
    t.repeat = n > 3 && a[3].truthy();
    for (size_t i = 0; i < g_sources.size(); i++) {
        if (!g_sources[i].alive) {
            g_sources[i] = t;
            return Value((double)i);
        }
    }
    g_sources.push_back(t);
    return Value((double)(g_sources.size() - 1));
}

static Value v_call_cancel(Frame&, Value* a, int) {
    size_t k = (size_t)inum(a[0]);
    if (k < g_sources.size()) g_sources[k] = TimeSource();
    return Value(0.0);
}

static void reset_system() {
    g_sources.clear();
    g_params.clear();
}

static ResetHook g_reset(reset_system);

static void add_system(std::vector<Native>& out) {
    static const Native list[] = {
        {"game_change", v_game_change},
        {"call_later", v_call_later},
        {"call_cancel", v_call_cancel},
        {"parameter_count", v_parameter_count},
        {"parameter_string", v_parameter_string},
        {"display_set_gui_size", v_display_set_gui_size},
        {"display_get_gui_width", v_display_get_gui_width},
        {"display_get_gui_height", v_display_get_gui_height},
        {"application_get_position", v_application_get_position},
        {"mouse_check_button", v_mouse_none},
        {"mouse_check_button_pressed", v_mouse_none},
        {"mouse_check_button_released", v_mouse_none},
        {"device_mouse_check_button", v_mouse_none},
    };
    out.insert(out.end(), std::begin(list), std::end(list));
}

static NativeGroup g_group(add_system);

}
