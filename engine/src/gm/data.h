#pragma once
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "../core/fs.h"
#include "strings.h"
#include "text_table.h"

namespace gm {

enum EventType {
    EV_CREATE = 0,
    EV_DESTROY = 1,
    EV_ALARM = 2,
    EV_STEP = 3,
    EV_COLLISION = 4,
    EV_KEYBOARD = 5,
    EV_MOUSE = 6,
    EV_OTHER = 7,
    EV_DRAW = 8,
    EV_KEYPRESS = 9,
    EV_KEYRELEASE = 10,
    EV_TRIGGER = 11,
    EV_CLEANUP = 12,
    EV_GESTURE = 13,
    EV_PRECREATE = 14,
    EV_COUNT = 15,
};

struct TexItem {
    uint16_t sx, sy, sw, sh;
    uint16_t tx, ty, tw, th;
    uint16_t bw, bh;
    int16_t page;
};

struct Sprite {
    std::string name;
    int w = 0, h = 0;
    int left = 0, right = 0, bottom = 0, top = 0;
    int bbox_mode = 0;
    int ox = 0, oy = 0;
    float speed = 1;
    int speed_type = 1;
    bool smooth = false;
    bool sep_masks = false;
    bool masks_loaded = false;
    bool dynamic = false;
    std::vector<int> frames;
    int64_t mask_at = 0;
    int mask_count = 0;
    int mask_w = 0, mask_h = 0;
    std::vector<std::vector<uint8_t>> masks;
    std::vector<void*> owned;
};

struct Background {
    std::string name;
    bool smooth = false;
    int tex = -1;
    int tile_w = 0, tile_h = 0, tile_count = 0, tile_columns = 0, out_border_x = 0, out_border_y = 0;
    int tile_frames = 1;
    int64_t frame_us = 0;
    std::vector<uint32_t> tile_ids;
};

struct Game;

struct Glyph {
    uint16_t ch;
    uint16_t x, y, w, h;
    int16_t shift, offset;
};

struct Font {
    std::string name;
    std::string display;
    float size = 0;
    bool bold = false, italic = false;
    int first = 0, last = 0;
    int tex = -1;
    float sx = 1, sy = 1;
    int ascender_offset = 0;
    int ascender = 0;
    int line_height = 0;
    mutable int tallest = -1;
    Game* source = nullptr;
    int64_t glyph_at = 0;
    mutable bool glyphs_loaded = true;
    mutable std::vector<Glyph> glyphs;
    const Glyph* find(uint32_t ch) const;
    const std::vector<Glyph>& glyph_list() const;
};

struct Sound {
    std::string name;
    uint32_t flags = 0;
    std::string type;
    std::string file;
    float volume = 1, pitch = 1;
    int group = 0;
    int audio = -1;
};

struct PathPoint {
    float x, y, speed;
};

struct Path {
    std::string name;
    bool smooth = false, closed = false;
    int precision = 4;
    std::vector<PathPoint> points;
};

struct Script {
    std::string name;
    int code = -1;
    bool constructor = false;
};

struct Event {
    int subtype;
    int code;
};

struct EventSpan {
    const Event* first;
    const Event* last;
    const Event* begin() const { return first; }
    const Event* end() const { return last; }
    size_t size() const { return (size_t)(last - first); }
    bool empty() const { return first == last; }
};

struct Object {
    std::string name;
    int sprite = -1;
    int depth = 0;
    int parent = -1;
    int mask = -1;
    bool visible = true, solid = false;
    bool persistent = false;
    bool managed = true;
    std::unique_ptr<Event[]> event_list;
    uint16_t event_end[EV_COUNT] = {};
    EventSpan events(int type) const {
        const Event* b = event_list.get();
        return {b + (type ? event_end[type - 1] : 0), b + event_end[type]};
    }
};

struct RoomBackground {
    bool enabled = false, foreground = false;
    int bg = -1;
    int x = 0, y = 0;
    bool htiled = false, vtiled = false;
    int hspeed = 0, vspeed = 0;
    bool stretch = false;
};

struct RoomView {
    bool enabled = false;
    int x = 0, y = 0, w = 0, h = 0;
    int px = 0, py = 0, pw = 0, ph = 0;
    int hborder = 0, vborder = 0, hspeed = 0, vspeed = 0;
    int object = -1;
};

struct RoomLayout {
    RoomBackground bgs[8];
    RoomView views[8];
};

struct RoomInstance {
    int x, y, object, id, code;
    float sx, sy;
    float image_speed, image_index;
    uint32_t color;
    float rotation;
    int pre_code;
};

struct RoomTile {
    int x, y, bg, sx, sy, w, h, depth, id;
    float scx, scy;
    uint32_t color;
};

template <typename T, size_t N>
class Chunked {
public:
    class const_iterator {
    public:
        const_iterator(const Chunked* c, size_t i) : c_(c), i_(i) {}
        const T& operator*() const { return c_->parts_[i_ / N][i_ % N]; }
        const_iterator& operator++() {
            i_++;
            return *this;
        }
        bool operator!=(const const_iterator& o) const { return i_ != o.i_; }

    private:
        const Chunked* c_;
        size_t i_;
    };
    void push_back(const T& v) {
        if (n_ == parts_.size() * N) parts_.emplace_back(new T[N]);
        parts_[n_ / N][n_ % N] = v;
        n_++;
    }
    size_t size() const { return n_; }
    bool empty() const { return n_ == 0; }
    void clear() {
        parts_.clear();
        n_ = 0;
    }
    void shrink_to_fit() { parts_.shrink_to_fit(); }
    const_iterator begin() const { return const_iterator(this, 0); }
    const_iterator end() const { return const_iterator(this, n_); }

private:
    std::vector<std::unique_ptr<T[]>> parts_;
    size_t n_ = 0;
};

enum LayerType { LAYER_PATH = 0, LAYER_BACKGROUND = 1, LAYER_INSTANCES = 2, LAYER_ASSETS = 3, LAYER_TILES = 4, LAYER_EFFECT = 6 };

struct LayerSprite {
    std::string name;
    int sprite;
    int x, y;
    float sx, sy;
    uint32_t color;
    float speed;
    int speed_type;
    float frame;
    float rotation;
};

struct RoomLayer {
    std::string name;
    int id = 0;
    int type = 0;
    int depth = 0;
    float x = 0, y = 0, hspeed = 0, vspeed = 0;
    bool visible = true;
    std::string effect;
    bool bg_visible = true, bg_foreground = false;
    int bg_sprite = -1;
    bool htiled = false, vtiled = false, stretch = false;
    uint32_t bg_color = 0xFFFFFFFF;
    float bg_frame = 0, bg_speed = 0;
    int bg_speed_type = 0;
    std::vector<int> inst_ids;
    int tileset = -1;
    int tiles_w = 0, tiles_h = 0;
    std::vector<uint32_t> cells;
    Chunked<RoomTile, 64> tiles;
    std::vector<LayerSprite> sprites;
};

struct Room {
    std::string name;
    std::string caption;
    int w = 0, h = 0, speed = 30;
    bool persistent = false;
    uint32_t color = 0;
    bool draw_color = true;
    int code = -1;
    uint32_t flags = 0;
    int64_t at = 0;
    int64_t end = 0;
    bool loaded = false;
    std::unique_ptr<RoomLayout> layout;
    std::vector<RoomInstance> insts;
    Chunked<RoomTile, 64> tiles;
    std::vector<RoomLayer> layers;
};

struct Code {
    const char* name = "";
    uint32_t at = 0;
    uint32_t start = 0;
    uint32_t len = 0;
    int root = -1;
    int locals = 0;
    int args = 0;
    int slots = 0;
};

struct MenuArt {
    int index = -1;
    int sheet = -1;
    int x = 0, y = 0;
    int w = 0, h = 0;
};

struct Page {
    int lw = 0, lh = 0;
    int w = 0, h = 0;
    int64_t at = 0;
    int64_t size = 0;
    int format = 0;
    int stride = 0;
    int rows = 0;
    int64_t pal_at = 0;
    int64_t raw = 0;
    bool png = true;
};

struct Piece {
    uint16_t x, y, w, h;
    uint16_t sx, sy;
    int16_t page;
};

struct AudioBlob {
    int64_t at;
    uint32_t size;
};

struct Shader {
    std::string name;
    std::string vertex;
    std::string fragment;
};

struct TextureGroup {
    std::string name;
    std::vector<int> pages;
};

struct CurvePoint {
    float x, y;
    float bx0, by0, bx1, by1;
};

struct CurveChannel {
    std::string name;
    int type = 0;
    int iterations = 16;
    std::vector<CurvePoint> points;
};

struct AnimCurve {
    std::string name;
    std::vector<CurveChannel> channels;
};

struct Game {
    std::string dir;
    std::string file;
    fs::Stream* stream = nullptr;
    int bytecode = 0;
    int major = 1, minor = 0, release = 0, build = 0;
    std::string name;
    std::string display_name;
    int window_w = 640, window_h = 480;
    std::vector<int> room_order;
    std::vector<TexItem> items;
    std::vector<Sprite> sprites;
    std::vector<Background> backgrounds;
    std::vector<Font> fonts;
    std::vector<Sound> sounds;
    std::vector<Path> paths;
    std::vector<Script> scripts;
    std::vector<Object> objects;
    std::vector<Room> rooms;
    std::vector<Page> pages;
    std::vector<MenuArt> menu_fonts;
    std::vector<MenuArt> menu_sprites;
    std::vector<std::vector<Piece>> splits;
    std::vector<AudioBlob> audio;
    std::vector<std::string> audio_groups;
    std::vector<Shader> shaders;
    std::vector<TextureGroup> texture_groups;
    std::vector<AnimCurve> curves;
    int last_obj = 0;
    float fps = 30;
    std::vector<Code> codes;
    std::vector<char> code_names;
    std::vector<TextTable> texts;
    std::vector<TextHook> text_hooks;
    std::vector<std::pair<std::string, std::string>> text_swaps;
    std::vector<uint8_t> code_blob;
    StringTable strings;
    int64_t code_base = 0;
    std::vector<uint8_t> vari;
    int64_t vari_base = 0;
    std::vector<uint8_t> func;
    int64_t func_base = 0;
    std::vector<uint8_t> plnk;
    uint32_t code_len = 0;
    uint32_t vari_len = 0;
    uint32_t func_len = 0;
    int64_t plnk_base = 0;
    uint32_t plnk_len = 0;
    std::vector<std::pair<uint32_t, uint32_t>> code_patches;
    std::vector<int> global_init;
    bool v2022_8 = false;
    bool lts = true;
    bool gms2() const { return major >= 2; }
    bool gml23() const { return bytecode >= 17; }
};

extern Game* g_game;

bool load_game(Game& g, const std::string& dir, const std::string& file, bool assets_only = false);
void close_game(Game& g);
bool load_room(Game& g, Room& r);
void unload_room(Room& r);
bool load_masks(Game& g, Sprite& s);
bool read_range(Game& g, int64_t at, void* dst, size_t size);
std::string string_at(Game& g, int index);
std::string string_ref(Game& g, uint32_t ptr);

}
