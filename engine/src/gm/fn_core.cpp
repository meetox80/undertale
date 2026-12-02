#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <ctime>
#include <map>

#include "../platform/platform.h"
#include "natives.h"

namespace gm {

std::string utf8(uint32_t cp) {
    std::string s;
    if (cp < 0x80) {
        s.push_back((char)cp);
    } else if (cp < 0x800) {
        s.push_back((char)(0xC0 | (cp >> 6)));
        s.push_back((char)(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
        s.push_back((char)(0xE0 | (cp >> 12)));
        s.push_back((char)(0x80 | ((cp >> 6) & 0x3F)));
        s.push_back((char)(0x80 | (cp & 0x3F)));
    } else {
        s.push_back((char)(0xF0 | (cp >> 18)));
        s.push_back((char)(0x80 | ((cp >> 12) & 0x3F)));
        s.push_back((char)(0x80 | ((cp >> 6) & 0x3F)));
        s.push_back((char)(0x80 | (cp & 0x3F)));
    }
    return s;
}

size_t utf8_len(const std::string& s) {
    size_t n = 0;
    for (unsigned char c : s) n += (c & 0xC0) != 0x80;
    return n;
}

size_t utf8_offset(const std::string& s, size_t chars) {
    size_t i = 0;
    while (i < s.size() && chars > 0) {
        i++;
        while (i < s.size() && ((unsigned char)s[i] & 0xC0) == 0x80) i++;
        chars--;
    }
    return i;
}

static uint32_t first_cp(const std::string& s) {
    if (s.empty()) return 0;
    unsigned char c = (unsigned char)s[0];
    if (c < 0x80) return c;
    int extra = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : 1;
    uint32_t cp = c & (0x3F >> extra);
    for (int k = 1; k <= extra && k < (int)s.size(); k++) cp = (cp << 6) | ((unsigned char)s[k] & 0x3F);
    return cp;
}

static std::string substr_chars(const std::string& s, int start, int count) {
    if (count <= 0) return std::string();
    size_t a = utf8_offset(s, (size_t)std::max(0, start));
    size_t b = a;
    for (; b < s.size() && count > 0; count--) {
        b++;
        while (b < s.size() && ((unsigned char)s[b] & 0xC0) == 0x80) b++;
    }
    return s.substr(a, b - a);
}

static std::string lower(std::string s) {
    for (char& c : s) {
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
    }
    return s;
}

static std::string upper(std::string s) {
    for (char& c : s) {
        if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
    }
    return s;
}

static double dir_of(double x1, double y1, double x2, double y2) {
    double d = std::atan2(-(y2 - y1), x2 - x1) * 180.0 / M_PI;
    if (d < 0) d += 360.0;
    return d;
}

static uint32_t hsv(double h, double s, double v) {
    h = std::fmod(h, 256.0) / 255.0 * 360.0;
    s /= 255.0;
    v /= 255.0;
    double c = v * s, x = c * (1 - std::fabs(std::fmod(h / 60.0, 2) - 1)), m = v - c;
    double r = 0, g = 0, b = 0;
    if (h < 60) r = c, g = x;
    else if (h < 120) r = x, g = c;
    else if (h < 180) g = c, b = x;
    else if (h < 240) g = x, b = c;
    else if (h < 300) r = x, b = c;
    else r = c, b = x;
    int R8 = (int)std::lround((r + m) * 255), G8 = (int)std::lround((g + m) * 255), B8 = (int)std::lround((b + m) * 255);
    return (uint32_t)R8 | ((uint32_t)G8 << 8) | ((uint32_t)B8 << 16);
}

static uint32_t merge(uint32_t a, uint32_t b, double t) {
    uint32_t out = 0;
    for (int s = 0; s < 24; s += 8) {
        double x = (a >> s) & 255, y = (b >> s) & 255;
        out |= (uint32_t)std::lround(x + (y - x) * t) << s;
    }
    return out;
}

static double gm_date() {
    std::time_t t = std::time(nullptr);
    struct tm lt;
#if defined(_WIN32)
    localtime_s(&lt, &t);
#else
    localtime_r(&t, &lt);
#endif
    int y = lt.tm_year + 1900, m = lt.tm_mon + 1, d = lt.tm_mday;
    int a = (14 - m) / 12, yy = y + 4800 - a, mm = m + 12 * a - 3;
    long jdn = d + (153 * mm + 2) / 5 + 365L * yy + yy / 4 - yy / 100 + yy / 400 - 32045;
    double days = (double)(jdn - 2415019);
    return days + (lt.tm_hour * 3600 + lt.tm_min * 60 + lt.tm_sec) / 86400.0;
}

static Value v_abs(Frame&, Value* a, int) { return Value(std::fabs(num(a[0]))); }
static Value v_ceil(Frame&, Value* a, int) { return Value(std::ceil(num(a[0]))); }
static Value v_floor(Frame&, Value* a, int) { return Value(std::floor(num(a[0]))); }
static Value v_round(Frame&, Value* a, int) { return Value(std::nearbyint(num(a[0]))); }
static Value v_sin(Frame&, Value* a, int) { return Value(std::sin(num(a[0]))); }
static Value v_cos(Frame&, Value* a, int) { return Value(std::cos(num(a[0]))); }
static Value v_sqrt(Frame&, Value* a, int) { return Value(std::sqrt(std::max(0.0, num(a[0])))); }
static Value v_sqr(Frame&, Value* a, int) { return Value(num(a[0]) * num(a[0])); }
static Value v_power(Frame&, Value* a, int) { return Value(std::pow(num(a[0]), num(a[1]))); }
static Value v_degtorad(Frame&, Value* a, int) { return Value(num(a[0]) * M_PI / 180.0); }
static Value v_radtodeg(Frame&, Value* a, int) { return Value(num(a[0]) * 180.0 / M_PI); }
static Value v_darctan2(Frame&, Value* a, int) { return Value(std::atan2(num(a[0]), num(a[1])) * 180.0 / M_PI); }
static Value v_dsin(Frame&, Value* a, int) { return Value(std::sin(num(a[0]) * M_PI / 180.0)); }
static Value v_dcos(Frame&, Value* a, int) { return Value(std::cos(num(a[0]) * M_PI / 180.0)); }
static Value v_sign(Frame&, Value* a, int) { return Value(num(a[0]) > 0 ? 1.0 : num(a[0]) < 0 ? -1.0 : 0.0); }
static Value v_frac(Frame&, Value* a, int) { return Value(num(a[0]) - std::trunc(num(a[0]))); }
static Value v_clamp(Frame&, Value* a, int) { return Value(std::max(num(a[1]), std::min(num(a[2]), num(a[0])))); }
static Value v_lerp(Frame&, Value* a, int) { return Value(num(a[0]) + (num(a[1]) - num(a[0])) * num(a[2])); }

static Value v_max(Frame&, Value* a, int n) {
    if (n <= 0) return Value(0.0);
    double m = num(a[0]);
    for (int i = 1; i < n; i++) m = std::max(m, num(a[i]));
    return Value(m);
}

static Value v_min(Frame&, Value* a, int n) {
    if (n <= 0) return Value(0.0);
    double m = num(a[0]);
    for (int i = 1; i < n; i++) m = std::min(m, num(a[i]));
    return Value(m);
}

static Value v_choose(Frame&, Value* a, int n) {
    if (n <= 0) return Value(0.0);
    int k = (int)random_real(n);
    return a[std::min(k, n - 1)];
}

static Value v_random(Frame&, Value* a, int) { return Value(random_real(num(a[0]))); }
static Value v_irandom(Frame&, Value* a, int) { return Value(std::floor(random_real(std::floor(num(a[0])) + 1))); }
static Value v_random_range(Frame&, Value* a, int) { return Value(num(a[0]) + random_real(num(a[1]) - num(a[0]))); }

static Value v_irandom_range(Frame&, Value* a, int) {
    double lo = std::floor(num(a[0])), hi = std::floor(num(a[1]));
    if (hi < lo) std::swap(lo, hi);
    return Value(lo + std::floor(random_real(hi - lo + 1)));
}

static Value v_randomize(Frame&, Value*, int) {
    if (plat::options().headless) {
        random_seed(0x5EEDu);
        return Value(0.0);
    }
    random_seed((uint32_t)(plat::time_us() ^ (uint64_t)std::time(nullptr)));
    return Value(0.0);
}

static Value v_random_set_seed(Frame&, Value* a, int) {
    random_seed((uint32_t)a[0].integer());
    return Value(0.0);
}

static Value v_random_get_seed(Frame&, Value*, int) { return Value((double)random_get_seed()); }

static Value v_lengthdir_x(Frame&, Value* a, int) { return Value(num(a[0]) * std::cos(num(a[1]) * M_PI / 180.0)); }
static Value v_lengthdir_y(Frame&, Value* a, int) { return Value(-num(a[0]) * std::sin(num(a[1]) * M_PI / 180.0)); }
static Value v_point_direction(Frame&, Value* a, int) { return Value(dir_of(num(a[0]), num(a[1]), num(a[2]), num(a[3]))); }

static Value v_point_distance(Frame&, Value* a, int) {
    double dx = num(a[2]) - num(a[0]), dy = num(a[3]) - num(a[1]);
    return Value(std::sqrt(dx * dx + dy * dy));
}

static Value v_angle_difference(Frame&, Value* a, int) {
    double d = std::fmod(num(a[0]) - num(a[1]) + 540.0, 360.0) - 180.0;
    return Value(d);
}

static Value v_make_color_rgb(Frame&, Value* a, int) {
    return Value((double)((uint32_t)(inum(a[0]) & 255) | ((uint32_t)(inum(a[1]) & 255) << 8) | ((uint32_t)(inum(a[2]) & 255) << 16)));
}

static Value v_make_color_hsv(Frame&, Value* a, int) { return Value((double)hsv(num(a[0]), num(a[1]), num(a[2]))); }
static Value v_merge_color(Frame&, Value* a, int) { return Value((double)merge(col(a[0]), col(a[1]), num(a[2]))); }
static Value v_color_get_red(Frame&, Value* a, int) { return Value((double)(col(a[0]) & 255)); }
static Value v_color_get_green(Frame&, Value* a, int) { return Value((double)((col(a[0]) >> 8) & 255)); }
static Value v_color_get_blue(Frame&, Value* a, int) { return Value((double)((col(a[0]) >> 16) & 255)); }

static std::string text(const Value& v) { return v.is_str() ? v.str() : to_string(v); }

static Value v_string(Frame&, Value* a, int) { return Value(to_string(a[0])); }
static Value v_real(Frame&, Value* a, int) { return Value(to_real(a[0])); }

static Value v_chr(Frame&, Value* a, int) { return Value(utf8((uint32_t)std::max(0, inum(a[0])))); }
static Value v_ord(Frame&, Value* a, int) { return Value((double)first_cp(text(a[0]))); }
static Value v_string_length(Frame&, Value* a, int) { return Value((double)utf8_len(text(a[0]))); }
static Value v_string_byte_length(Frame&, Value* a, int) { return Value((double)text(a[0]).size()); }
static Value v_string_lower(Frame&, Value* a, int) { return Value(lower(text(a[0]))); }
static Value v_string_upper(Frame&, Value* a, int) { return Value(upper(text(a[0]))); }

static String* ascii_char(unsigned char c) {
    static String* table[128];
    String*& t = table[c];
    if (!t) {
        t = new_string(std::string(1, (char)c));
        t->pinned = true;
    }
    return t;
}

static bool is_ascii(String* s) {
    if (s->ascii < 0) {
        bool ok = true;
        for (unsigned char c : s->s) {
            if (c & 0x80) {
                ok = false;
                break;
            }
        }
        s->ascii = ok ? 1 : 0;
    }
    return s->ascii == 1;
}

static Value v_string_char_at(Frame&, Value* a, int) {
    int i = inum(a[1]);
    if (i < 1) i = 1;
    if (a[0].is_str() && is_ascii(a[0].s)) {
        const std::string& t = a[0].s->s;
        if ((size_t)i > t.size()) return Value(std::string());
        return Value(ascii_char((unsigned char)t[(size_t)(i - 1)]));
    }
    std::string made;
    if (!a[0].is_str()) made = to_string(a[0]);
    const std::string& s = a[0].is_str() ? a[0].str() : made;
    return Value(substr_chars(s, i - 1, 1));
}

static Value v_string_copy(Frame&, Value* a, int) {
    int i = inum(a[1]), n = inum(a[2]);
    if (i < 1) i = 1;
    return Value(substr_chars(text(a[0]), i - 1, n));
}

static Value v_string_delete(Frame&, Value* a, int) {
    std::string s = text(a[0]);
    int i = inum(a[1]), n = inum(a[2]);
    if (i < 1 || n <= 0) return Value(s);
    size_t at = utf8_offset(s, (size_t)(i - 1));
    size_t end = utf8_offset(s.substr(at), (size_t)n) + at;
    return Value(s.substr(0, at) + s.substr(end));
}

static Value v_string_insert(Frame&, Value* a, int) {
    std::string sub = text(a[0]), s = text(a[1]);
    int i = std::max(1, inum(a[2]));
    size_t at = utf8_offset(s, (size_t)(i - 1));
    return Value(s.substr(0, at) + sub + s.substr(at));
}

static Value v_string_pos(Frame&, Value* a, int) {
    std::string sub = text(a[0]), s = text(a[1]);
    if (sub.empty()) return Value(0.0);
    size_t at = s.find(sub);
    if (at == std::string::npos) return Value(0.0);
    return Value((double)utf8_len(s.substr(0, at)) + 1);
}

static Value v_string_repeat(Frame&, Value* a, int) {
    std::string s = text(a[0]), out;
    int n = inum(a[1]);
    for (int i = 0; i < n; i++) out += s;
    return Value(out);
}

static Value v_string_replace_all(Frame&, Value* a, int) {
    std::string s = text(a[0]), from = text(a[1]), to = text(a[2]);
    if (from.empty()) return Value(s);
    std::string out;
    size_t i = 0;
    while (true) {
        size_t at = s.find(from, i);
        if (at == std::string::npos) break;
        out.append(s, i, at - i);
        out += to;
        i = at + from.size();
    }
    out.append(s, i, std::string::npos);
    return Value(out);
}

static Value v_string_replace(Frame&, Value* a, int) {
    std::string s = text(a[0]), from = text(a[1]);
    size_t at = from.empty() ? std::string::npos : s.find(from);
    if (at != std::string::npos) s.replace(at, from.size(), text(a[2]));
    return Value(s);
}

static Value v_string_count(Frame&, Value* a, int) {
    std::string sub = text(a[0]), s = text(a[1]);
    if (sub.empty()) return Value(0.0);
    int n = 0;
    for (size_t at = s.find(sub); at != std::string::npos; at = s.find(sub, at + 1)) n++;
    return Value((double)n);
}

static Value v_string_digits(Frame&, Value* a, int) {
    std::string out;
    for (char c : text(a[0])) {
        if (c >= '0' && c <= '9') out.push_back(c);
    }
    return Value(out);
}

static Value v_string_letters(Frame&, Value* a, int) {
    std::string out;
    for (char c : text(a[0])) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')) out.push_back(c);
    }
    return Value(out);
}

static Value v_string_format(Frame&, Value* a, int) {
    char buf[400];
    std::snprintf(buf, sizeof buf, "%.*f", std::max(0, std::min(inum(a[2]), 40)), num(a[0]));
    std::string s = buf;
    int pad = inum(a[1]) - (int)std::min(s.find('.'), s.size());
    return Value(pad > 0 ? std::string((size_t)pad, ' ') + s : s);
}

static Value v_is_undefined(Frame&, Value* a, int) { return Value(a[0].is_undef()); }
static Value v_is_string(Frame&, Value* a, int) { return Value(a[0].is_str()); }
static Value v_is_real(Frame&, Value* a, int) { return Value(a[0].k == Kind::Real); }
static Value v_is_array(Frame&, Value* a, int) { return Value(a[0].is_arr()); }

static Value v_variable_global_exists(Frame&, Value* a, int) {
    int id = g_vars.names.find(a[0].str());
    if (id < 0) return Value(false);
    return Value(R->global_self.vars.find(id) != nullptr);
}

static Value v_variable_global_get(Frame&, Value* a, int) {
    int id = g_vars.names.find(a[0].str());
    if (id < 0) return Value();
    Value* v = R->global_self.vars.find(id);
    return v ? *v : Value();
}

static Value v_variable_global_set(Frame&, Value* a, int) {
    R->global_self.vars.get(var_id(a[0].str())) = a[1];
    return Value(0.0);
}

static Value v_date_current_datetime(Frame&, Value*, int) { return Value(gm_date()); }
static Value v_os_get_language(Frame&, Value*, int) { return Value("en"); }
static Value v_os_get_region(Frame&, Value*, int) { return Value("US"); }
static Value v_zero(Frame&, Value*, int) { return Value(0.0); }
static Value v_minus_one(Frame&, Value*, int) { return Value(-1.0); }
static Value v_false(Frame&, Value*, int) { return Value(false); }

static Value v_window_get_fullscreen(Frame&, Value*, int) { return Value(plat::fullscreen()); }

static Value v_window_set_fullscreen(Frame&, Value* a, int n) {
    if (n > 0) plat::set_fullscreen(a[0].truthy());
    return Value(0.0);
}
static Value v_window_width(Frame&, Value*, int) { return Value((double)g_game->window_w); }
static Value v_window_height(Frame&, Value*, int) { return Value((double)g_game->window_h); }

static Value v_game_end(Frame&, Value*, int) {
    R->end_game = true;
    return Value(0.0);
}

static Value v_game_restart(Frame&, Value*, int) {
    game_restart();
    return Value(0.0);
}

static Value v_show_debug_message(Frame&, Value* a, int) {
    plat::log("%s", to_string(a[0]).c_str());
    return Value(0.0);
}

static Value v_get_timer(Frame&, Value*, int) { return Value((double)plat::time_us()); }

void add_core(std::vector<Native>& out) {
    static const Native table[] = {
        {"abs", v_abs},
        {"ceil", v_ceil},
        {"floor", v_floor},
        {"round", v_round},
        {"sin", v_sin},
        {"cos", v_cos},
        {"sqrt", v_sqrt},
        {"sqr", v_sqr},
        {"power", v_power},
        {"degtorad", v_degtorad},
        {"radtodeg", v_radtodeg},
        {"darctan2", v_darctan2},
        {"dsin", v_dsin},
        {"dcos", v_dcos},
        {"sign", v_sign},
        {"frac", v_frac},
        {"clamp", v_clamp},
        {"lerp", v_lerp},
        {"max", v_max},
        {"min", v_min},
        {"choose", v_choose},
        {"random", v_random},
        {"irandom", v_irandom},
        {"random_range", v_random_range},
        {"irandom_range", v_irandom_range},
        {"randomize", v_randomize},
        {"randomise", v_randomize},
        {"random_set_seed", v_random_set_seed},
        {"random_get_seed", v_random_get_seed},
        {"lengthdir_x", v_lengthdir_x},
        {"lengthdir_y", v_lengthdir_y},
        {"point_direction", v_point_direction},
        {"point_distance", v_point_distance},
        {"angle_difference", v_angle_difference},
        {"make_color_rgb", v_make_color_rgb},
        {"make_colour_rgb", v_make_color_rgb},
        {"make_color_hsv", v_make_color_hsv},
        {"make_colour_hsv", v_make_color_hsv},
        {"merge_color", v_merge_color},
        {"merge_colour", v_merge_color},
        {"color_get_red", v_color_get_red},
        {"color_get_green", v_color_get_green},
        {"color_get_blue", v_color_get_blue},
        {"colour_get_red", v_color_get_red},
        {"colour_get_green", v_color_get_green},
        {"colour_get_blue", v_color_get_blue},
        {"string", v_string},
        {"real", v_real},
        {"chr", v_chr},
        {"ord", v_ord},
        {"string_length", v_string_length},
        {"string_byte_length", v_string_byte_length},
        {"string_lower", v_string_lower},
        {"string_upper", v_string_upper},
        {"string_char_at", v_string_char_at},
        {"string_copy", v_string_copy},
        {"string_delete", v_string_delete},
        {"string_insert", v_string_insert},
        {"string_pos", v_string_pos},
        {"string_repeat", v_string_repeat},
        {"string_replace_all", v_string_replace_all},
        {"string_replace", v_string_replace},
        {"string_count", v_string_count},
        {"string_digits", v_string_digits},
        {"string_letters", v_string_letters},
        {"string_format", v_string_format},
        {"is_undefined", v_is_undefined},
        {"is_string", v_is_string},
        {"is_real", v_is_real},
        {"is_array", v_is_array},
        {"variable_global_exists", v_variable_global_exists},
        {"variable_global_get", v_variable_global_get},
        {"variable_global_set", v_variable_global_set},
        {"date_current_datetime", v_date_current_datetime},
        {"os_get_language", v_os_get_language},
        {"os_get_region", v_os_get_region},
        {"os_is_paused", v_false},
        {"window_get_fullscreen", v_window_get_fullscreen},
        {"window_set_fullscreen", v_window_set_fullscreen},
        {"window_set_caption", v_zero},
        {"window_set_position", v_zero},
        {"window_set_size", v_zero},
        {"window_center", v_zero},
        {"window_set_cursor", v_zero},
        {"window_enable_borderless_fullscreen", v_zero},
        {"window_get_x", v_zero},
        {"window_get_y", v_zero},
        {"window_get_width", v_window_width},
        {"window_get_height", v_window_height},
        {"display_get_width", v_window_width},
        {"display_get_height", v_window_height},
        {"game_end", v_game_end},
        {"game_restart", v_game_restart},
        {"extension_stubfunc_real", v_zero},
        {"steam_initialised", v_false},
        {"steam_file_exists", v_false},
        {"steam_file_write_file", v_zero},
        {"steam_file_delete", v_zero},
        {"get_string_async", v_minus_one},
        {"show_debug_message", v_show_debug_message},
        {"get_timer", v_get_timer},
        {"code_is_compiled", v_false},
        {"debug_mode", v_false},
        {"os_lock_orientation", v_zero},
        {"display_reset", v_zero},
        {"display_set_gui_size", v_zero},
    };
    out.insert(out.end(), std::begin(table), std::end(table));
}

}
