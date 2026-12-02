#include "testing.h"

#include <cstdio>
#include <cstdlib>
#include <cctype>
#include <set>
#include <utility>

namespace testing {

struct Press {
    uint64_t frame;
    uint32_t mask;
    int duration;
};

static std::vector<Press> g_script;

struct Tap {
    uint64_t frame = 0;
    int x = 0, y = 0;
};

static std::vector<Tap> g_taps;
static std::set<uint64_t> g_shots;
static uint64_t g_exit_at = UINT64_MAX;
static std::vector<std::pair<uint64_t, std::string>> g_rooms;
static size_t g_room_next = 0;
static std::vector<std::pair<uint64_t, std::string>> g_calls;
static size_t g_call_next = 0;
static uint64_t g_shot_every = 0;

static std::vector<std::string> split(const std::string& s, char sep) {
    std::vector<std::string> out;
    size_t start = 0;
    for (size_t i = 0; i <= s.size(); i++) {
        if (i == s.size() || s[i] == sep) {
            out.push_back(s.substr(start, i - start));
            start = i + 1;
        }
    }
    return out;
}

static std::vector<std::string> words(const std::string& s) {
    std::vector<std::string> out;
    size_t i = 0;
    while (i < s.size()) {
        while (i < s.size() && std::isspace((unsigned char)s[i])) i++;
        size_t start = i;
        while (i < s.size() && !std::isspace((unsigned char)s[i])) i++;
        if (i > start) out.push_back(s.substr(start, i - start));
    }
    return out;
}

static uint32_t parse_buttons(const std::string& s) {
    uint32_t m = 0;
    for (const std::string& tok : split(s, '+')) {
        if (tok == "up") m |= BTN_UP;
        else if (tok == "down") m |= BTN_DOWN;
        else if (tok == "left") m |= BTN_LEFT;
        else if (tok == "right") m |= BTN_RIGHT;
        else if (tok == "ok") m |= BTN_OK;
        else if (tok == "cancel") m |= BTN_CANCEL;
        else if (tok == "menu") m |= BTN_MENU;
        else if (tok == "start") m |= BTN_START;
        else if (tok == "select") m |= BTN_SELECT;
        else if (tok == "l") m |= BTN_L;
        else if (tok == "r") m |= BTN_R;
    }
    return m;
}

void parse_args(plat::Options& opt, const std::vector<std::string>& args) {
    for (size_t i = 0; i < args.size(); i++) {
        const std::string& a = args[i];
        auto next = [&]() -> std::string { return i + 1 < args.size() ? args[++i] : ""; };
        if (a == "--data") opt.data_root = next();
        else if (a == "--saves") opt.save_root = next();
        else if (a == "--game") opt.game = next();
        else if (a == "--scale") opt.scale = std::atoi(next().c_str());
        else if (a == "--headless") opt.headless = true;
        else if (a == "--fast") opt.fast = true;
        else if (a == "--circle") opt.circle = true;
        else if (a == "--frames") opt.max_frames = std::atoi(next().c_str());
        else if (a == "--input") opt.input_script = next();
        else if (a == "--shot-prefix") opt.shot_prefix = next();
        else if (a == "--shots") opt.shot_frames = next();
        else if (a == "--room") opt.start_room = next();
        else if (a == "--trace") opt.trace = true;
        else if (a == "--tour") opt.tour = std::atoi(next().c_str());
        else if (a == "--tour-start") opt.tour_start = std::atoi(next().c_str());
        else if (a == "--usage") opt.usage = next();
        else if (a == "--shader-ns") opt.shader_ns = std::atof(next().c_str());
    }
}

void setup(const plat::Options& opt) {
    if (!opt.input_script.empty()) {
        std::string text;
        if (FILE* f = std::fopen(opt.input_script.c_str(), "rb")) {
            char buf[4096];
            size_t n;
            while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) text.append(buf, n);
            std::fclose(f);
        }
        uint64_t at = 0;
        for (const std::string& line : split(text, '\n')) {
            std::vector<std::string> w = words(line);
            if (w.empty() || w[0][0] == '#') continue;
            const std::string& word = w[0];
            auto num = [&](size_t k, int fallback) { return k < w.size() ? std::atoi(w[k].c_str()) : fallback; };
            auto arg = [&](size_t k) { return k < w.size() ? w[k] : std::string(); };
            if (word == "wait") {
                at += num(1, 0);
            } else if (word == "exit") {
                g_exit_at = at;
            } else if (word == "room") {
                g_rooms.push_back({at, arg(1)});
            } else if (word == "call") {
                g_calls.push_back({at, arg(1)});
            } else if (word == "tap") {
                Tap t;
                t.frame = at;
                t.x = num(1, 0);
                t.y = num(2, 0);
                g_taps.push_back(t);
                at += 6;
            } else if (word == "shot") {
                g_shots.insert(at);
            } else {
                int hold = num(1, 2), gap = num(2, 2);
                g_script.push_back({at, parse_buttons(word), hold});
                at += hold + gap;
            }
        }
    }
    for (const std::string& tok : split(opt.shot_frames, ',')) {
        if (tok.empty()) continue;
        if (tok[0] == '/') g_shot_every = std::strtoull(tok.c_str() + 1, nullptr, 10);
        else g_shots.insert(std::strtoull(tok.c_str(), nullptr, 10));
    }
}

bool touch(uint64_t frame, int& x, int& y) {
    for (const Tap& t : g_taps) {
        if (frame >= t.frame && frame < t.frame + 4) {
            x = t.x;
            y = t.y;
            return true;
        }
    }
    return false;
}

uint32_t buttons(uint64_t frame) {
    uint32_t m = 0;
    for (const Press& p : g_script) {
        if (frame >= p.frame && frame < p.frame + (uint64_t)p.duration) m |= p.mask;
    }
    return m;
}

bool exit_due(uint64_t frame) { return frame > g_exit_at; }

bool call_due(uint64_t frame, std::string& script) {
    if (g_call_next >= g_calls.size() || g_calls[g_call_next].first > frame) return false;
    script = g_calls[g_call_next++].second;
    return true;
}

bool room_due(uint64_t frame, std::string& room) {
    if (g_room_next >= g_rooms.size() || g_rooms[g_room_next].first > frame) return false;
    room = g_rooms[g_room_next++].second;
    return true;
}

bool shot_due(uint64_t frame) { return g_shots.count(frame) || (g_shot_every && frame && frame % g_shot_every == 0); }

std::string shot_path(const plat::Options& opt, uint64_t frame, const char* ext) {
    char buf[64];
    std::snprintf(buf, sizeof buf, "_%06llu.%s", (unsigned long long)frame, ext);
    return opt.shot_prefix + buf;
}

}
