#include "dialogue.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

#include "../platform/platform.h"
#include "natives.h"

namespace gm {

namespace {

constexpr int MAX_ROWS = 24;
constexpr int HOLD_FRAMES = 8;
constexpr double LINE_TOLERANCE = 5.0;
constexpr double SHADOW_TOLERANCE = 3.0;

struct Glyph {
    int inst;
    double x, y;
    int order;
    std::string s;
};

struct ObjectCache {
    const Game* game = nullptr;
    int writer = -1;
    std::vector<int8_t> known;
};

ObjectCache g_cache;
std::vector<Glyph> g_glyphs;
std::vector<std::string> g_shown;
int g_absent = 0;
bool g_present = false;

bool lower_equals(const std::string& a, const char* b) {
    size_t n = std::strlen(b);
    if (a.size() != n) return false;
    for (size_t i = 0; i < n; i++) {
        char c = a[i];
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
        if (c != b[i]) return false;
    }
    return true;
}

bool is_writer(const Instance* self) {
    if (!self || !R || !R->game) return false;
    const Game& g = *R->game;
    if (g_cache.game != &g) {
        g_cache.game = &g;
        g_cache.writer = -1;
        g_cache.known.assign(g.objects.size(), -1);
        for (size_t i = 0; i < g.objects.size(); i++) {
            if (lower_equals(g.objects[i].name, "obj_writer")) g_cache.writer = (int)i;
        }
    }
    if (g_cache.writer < 0 || self->object < 0 || self->object >= (int)g_cache.known.size()) return false;
    int8_t& k = g_cache.known[(size_t)self->object];
    if (k < 0) k = object_is(self->object, g_cache.writer) ? 1 : 0;
    return k == 1;
}

void reset_cache() {
    g_cache = ObjectCache();
    g_glyphs.clear();
    g_shown.clear();
    g_absent = 0;
    g_present = false;
}

ResetHook g_reset(reset_cache);

void fold(const std::string& in, std::string& out) {
    for (size_t i = 0; i < in.size();) {
        unsigned char c = (unsigned char)in[i];
        if (c < 0x80) {
            if (c >= 32 && c < 127) out += (char)c;
            i++;
            continue;
        }
        size_t len = c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : c >= 0xC0 ? 2 : 1;
        if (len == 3 && i + 2 < in.size() && (unsigned char)in[i] == 0xE2 && (unsigned char)in[i + 1] == 0x80) {
            unsigned char t = (unsigned char)in[i + 2];
            if (t == 0x98 || t == 0x99) out += '\'';
            else if (t == 0x9C || t == 0x9D) out += '"';
            else if (t == 0x93 || t == 0x94) out += '-';
            else if (t == 0xA6) out += "...";
        }
        i += len;
    }
}

void build_lines(std::vector<std::string>& out) {
    std::vector<int> insts;
    for (const Glyph& g : g_glyphs) {
        if (std::find(insts.begin(), insts.end(), g.inst) == insts.end()) insts.push_back(g.inst);
    }
    for (int inst : insts) {
        std::vector<const Glyph*> mine;
        for (const Glyph& g : g_glyphs) {
            if (g.inst == inst) mine.push_back(&g);
        }
        std::sort(mine.begin(), mine.end(), [](const Glyph* a, const Glyph* b) { return a->y != b->y ? a->y < b->y : a->order < b->order; });
        size_t i = 0;
        while (i < mine.size()) {
            double top = mine[i]->y;
            size_t j = i;
            while (j < mine.size() && mine[j]->y - top <= LINE_TOLERANCE) j++;
            std::vector<const Glyph*> row(mine.begin() + (long)i, mine.begin() + (long)j);
            std::sort(row.begin(), row.end(), [](const Glyph* a, const Glyph* b) { return a->x != b->x ? a->x < b->x : a->order < b->order; });
            std::vector<const Glyph*> kept;
            for (const Glyph* g : row) {
                if (!kept.empty() && std::fabs(g->x - kept.back()->x) < SHADOW_TOLERANCE) {
                    if (g->order > kept.back()->order) kept.back() = g;
                } else {
                    kept.push_back(g);
                }
            }
            std::string line;
            for (const Glyph* g : kept) fold(g->s, line);
            size_t end = line.find_last_not_of(' ');
            line = end == std::string::npos ? std::string() : line.substr(0, end + 1);
            if (!line.empty()) out.push_back(line);
            i = j;
        }
    }
    if ((int)out.size() > MAX_ROWS) out.erase(out.begin(), out.end() - MAX_ROWS);
}

}

void dialogue_text(const Frame& f, double x, double y, const std::string& s) {
    if (!is_writer(f.self)) return;
    g_glyphs.push_back({f.self->id, x, y, (int)g_glyphs.size(), s});
}

void dialogue_commit() {
    std::vector<std::string> lines;
    if (!g_glyphs.empty()) build_lines(lines);
    g_glyphs.clear();
    if (!lines.empty()) {
        g_absent = 0;
        g_shown = lines;
        g_present = true;
    } else if (g_present && ++g_absent > HOLD_FRAMES) {
        g_shown.clear();
        g_present = false;
        g_absent = 0;
        plat::bottom_text(nullptr, 0);
        return;
    }
    if (g_present) plat::bottom_text(g_shown.data(), (int)g_shown.size());
}

}
