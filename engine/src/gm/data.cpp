#include "data.h"

#include <algorithm>
#include <cstring>
#include <unordered_map>

#include "../core/bytes.h"
#include "../platform/platform.h"
#include "console_ui.h"

namespace gm {

Game* g_game = nullptr;

constexpr int64_t CACHE_BLOCK = 4096;
constexpr int CACHE_BLOCKS = 16;

struct LoadCache {
    std::vector<uint8_t> data;
    int64_t at[CACHE_BLOCKS];
    uint32_t len[CACHE_BLOCKS] = {};
    uint32_t used[CACHE_BLOCKS] = {};
    uint32_t clock = 0;
    fs::Stream* stream = nullptr;
};

static LoadCache* g_load_cache = nullptr;

struct Chunk {
    Game* g = nullptr;
    int64_t base = 0;
    int64_t len = 0;
    std::vector<uint8_t> d;
    bool whole = false;
    mutable int64_t win_at = -1;
    mutable std::vector<uint8_t> win;
    mutable int64_t prev_at = -1;
    mutable std::vector<uint8_t> prev;
    bool has(int64_t p, size_t n) const { return p >= base && p + (int64_t)n <= base + len; }
    const uint8_t* at(int64_t p, size_t n) const {
        if (whole) return &d[(size_t)(p - base)];
        if (win_at < 0 || p < win_at || p + (int64_t)n > win_at + (int64_t)win.size()) {
            win.swap(prev);
            std::swap(win_at, prev_at);
        }
        if (win_at < 0 || p < win_at || p + (int64_t)n > win_at + (int64_t)win.size()) {
            int64_t start = p & ~(CACHE_BLOCK - 1);
            if (start < base) start = base;
            int64_t reach = g_load_cache ? CACHE_BLOCK : 4 * CACHE_BLOCK;
            int64_t end = std::min(base + len, std::max(start + reach, p + (int64_t)n));
            win.resize((size_t)(end - start));
            if (!read_range(*g, start, win.data(), win.size())) {
                win_at = -1;
                return nullptr;
            }
            win_at = start;
        }
        return &win[(size_t)(p - win_at)];
    }
    uint32_t u32(int64_t p) const {
        if (!has(p, 4)) return 0;
        const uint8_t* q = at(p, 4);
        return q ? bytes::le32(q) : 0;
    }
    int32_t i32(int64_t p) const { return (int32_t)u32(p); }
    uint16_t u16(int64_t p) const {
        if (!has(p, 2)) return 0;
        const uint8_t* q = at(p, 2);
        return q ? (uint16_t)(q[0] | (q[1] << 8)) : 0;
    }
    int16_t i16(int64_t p) const { return (int16_t)u16(p); }
    uint8_t u8(int64_t p) const {
        if (!has(p, 1)) return 0;
        const uint8_t* q = at(p, 1);
        return q ? q[0] : 0;
    }
    float f32(int64_t p) const {
        uint32_t b = u32(p);
        float f;
        std::memcpy(&f, &b, 4);
        return f;
    }
    std::vector<uint32_t> list(int64_t p) const {
        std::vector<uint32_t> out;
        uint32_t n = u32(p);
        if (!has(p, 4 + (size_t)n * 4)) return out;
        out.reserve(n);
        for (uint32_t i = 0; i < n;) {
            uint32_t k = std::min<uint32_t>(n - i, 1024);
            const uint8_t* b = at(p + 4 + (int64_t)i * 4, (size_t)k * 4);
            if (!b) {
                for (; i < n; i++) out.push_back(u32(p + 4 + (int64_t)i * 4));
                break;
            }
            for (uint32_t j = 0; j < k; j++) out.push_back(bytes::le32(b + j * 4));
            i += k;
        }
        return out;
    }
};

struct Fields {
    const Chunk& c;
    int64_t q;
    const uint8_t* b;
    Fields(const Chunk& chunk, int64_t at, size_t n) : c(chunk), q(at), b(chunk.has(at, n) ? chunk.at(at, n) : nullptr) {}
    uint32_t u32(int k) const { return b ? bytes::le32(b + k) : c.u32(q + k); }
    int32_t i32(int k) const { return (int32_t)u32(k); }
    float f32(int k) const {
        uint32_t v = u32(k);
        float f;
        std::memcpy(&f, &v, 4);
        return f;
    }
};

struct Loader {
    Game& g;
    std::unordered_map<uint32_t, std::pair<int64_t, uint32_t>> dir;
    Chunk strg;
    std::vector<std::pair<uint32_t, int>> items;

    explicit Loader(Game& game) : g(game) {}

    bool chunk(const char* name, Chunk& c, bool whole = false) {
        uint32_t key;
        std::memcpy(&key, name, 4);
        auto it = dir.find(key);
        if (it == dir.end()) return false;
        c = Chunk();
        c.g = &g;
        c.base = it->second.first;
        c.len = it->second.second;
        c.whole = whole;
        if (!whole) return true;
        c.d.resize((size_t)c.len);
        constexpr size_t PIECE = 256u << 10;
        for (size_t done = 0; done < c.d.size(); done += PIECE) {
            if (!read_range(g, c.base + (int64_t)done, c.d.data() + done, std::min(PIECE, c.d.size() - done))) return false;
        }
        return true;
    }

    bool has_chunk(const char* name) {
        uint32_t key;
        std::memcpy(&key, name, 4);
        return dir.count(key) != 0;
    }

    std::string str(uint32_t p) {
        if (!p || !strg.has(p - 4, 4)) return std::string();
        uint32_t n = strg.u32(p - 4);
        if (!strg.has(p, n)) return std::string();
        return std::string((const char*)strg.at(p, n), n);
    }

    int item(uint32_t p) {
        auto it = std::lower_bound(items.begin(), items.end(), p, [](const std::pair<uint32_t, int>& a, uint32_t v) { return a.first < v; });
        return it == items.end() || it->first != p ? -1 : it->second;
    }
};

static int64_t g_load_total = 0;
static int64_t g_load_done = 0;

static void count_read(size_t size) {
    if (g_load_total <= 0) return;
    g_load_done += (int64_t)size;
    plat::progress_set((float)((double)g_load_done / (double)g_load_total));
}

static bool read_direct(Game& g, int64_t at, void* dst, size_t size) {
    if (!fs::seek(g.stream, at) || fs::read(g.stream, dst, size) != size) return false;
    count_read(size);
    return true;
}

static bool read_cached(LoadCache& c, int64_t at, uint8_t* dst, size_t size) {
    while (size > 0) {
        int64_t block = at & ~(CACHE_BLOCK - 1);
        int hit = -1, victim = 0;
        for (int i = 0; i < CACHE_BLOCKS; i++) {
            if (c.len[i] && c.at[i] == block) {
                hit = i;
                break;
            }
            if (c.used[i] < c.used[victim]) victim = i;
        }
        if (hit < 0) {
            if (!fs::seek(c.stream, block)) return false;
            size_t got = fs::read(c.stream, &c.data[(size_t)victim * CACHE_BLOCK], CACHE_BLOCK);
            if (got == 0) return false;
            c.at[victim] = block;
            c.len[victim] = (uint32_t)got;
            count_read(got);
            hit = victim;
        }
        c.used[hit] = ++c.clock;
        size_t off = (size_t)(at - block);
        if (off >= c.len[hit]) return false;
        size_t take = std::min(size, (size_t)c.len[hit] - off);
        std::memcpy(dst, &c.data[(size_t)hit * CACHE_BLOCK + off], take);
        dst += take;
        at += (int64_t)take;
        size -= take;
    }
    return true;
}

bool read_range(Game& g, int64_t at, void* dst, size_t size) {
    if (!g.stream) return false;
    if (g_load_cache && g_load_cache->stream == g.stream && size <= (size_t)(4 * CACHE_BLOCK)) return read_cached(*g_load_cache, at, (uint8_t*)dst, size);
    return read_direct(g, at, dst, size);
}

const std::vector<Glyph>& Font::glyph_list() const {
    if (glyphs_loaded) return glyphs;
    glyphs_loaded = true;
    uint8_t head[4];
    if (!source || !read_range(*source, glyph_at, head, 4)) return glyphs;
    uint32_t n = bytes::le32(head);
    if (!n) return glyphs;
    std::vector<uint8_t> ptrs((size_t)n * 4);
    if (!read_range(*source, glyph_at + 4, ptrs.data(), ptrs.size())) return glyphs;
    uint32_t lo = UINT32_MAX, hi = 0;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t p = bytes::le32(&ptrs[(size_t)i * 4]);
        lo = std::min(lo, p);
        hi = std::max(hi, p);
    }
    std::vector<uint8_t> block((size_t)(hi - lo) + 14);
    if (!read_range(*source, lo, block.data(), block.size())) return glyphs;
    glyphs.reserve(n);
    for (uint32_t i = 0; i < n; i++) {
        const uint8_t* q = &block[bytes::le32(&ptrs[(size_t)i * 4]) - lo];
        Glyph gl;
        gl.ch = (uint16_t)(q[0] | (q[1] << 8));
        gl.x = (uint16_t)(q[2] | (q[3] << 8));
        gl.y = (uint16_t)(q[4] | (q[5] << 8));
        gl.w = (uint16_t)(q[6] | (q[7] << 8));
        gl.h = (uint16_t)(q[8] | (q[9] << 8));
        gl.shift = (int16_t)(q[10] | (q[11] << 8));
        gl.offset = (int16_t)(q[12] | (q[13] << 8));
        glyphs.push_back(gl);
    }
    std::sort(glyphs.begin(), glyphs.end(), [](const Glyph& a, const Glyph& b) { return a.ch < b.ch; });
    return glyphs;
}

const Glyph* Font::find(uint32_t ch) const {
    glyph_list();
    if (!glyphs.empty() && ch >= glyphs.front().ch) {
        size_t at = ch - glyphs.front().ch;
        if (at < glyphs.size() && glyphs[at].ch == ch) return &glyphs[at];
    }
    auto it = std::lower_bound(glyphs.begin(), glyphs.end(), ch, [](const Glyph& a, uint32_t c) { return a.ch < c; });
    if (it == glyphs.end() || it->ch != ch) return nullptr;
    return &*it;
}

static void load_gen8(Loader& L, Chunk& c) {
    Game& g = L.g;
    int64_t b = c.base;
    g.bytecode = c.u8(b + 1);
    g.last_obj = (int)c.u32(b + 12);
    g.name = L.str(c.u32(b + 40));
    g.major = (int)c.u32(b + 44);
    g.minor = (int)c.u32(b + 48);
    g.release = (int)c.u32(b + 52);
    g.build = (int)c.u32(b + 56);
    g.window_w = (int)c.u32(b + 60);
    g.window_h = (int)c.u32(b + 64);
    g.display_name = L.str(c.u32(b + 100));
    int64_t p = b + (g.bytecode >= 14 ? 128 : 124);
    uint32_t n = c.u32(p);
    for (uint32_t i = 0; i < n && c.has(p + 4 + i * 4, 4); i++) g.room_order.push_back((int)c.u32(p + 4 + i * 4));
    if (g.major >= 2) {
        float fps = c.f32(p + 4 + (int64_t)n * 4 + 40);
        if (fps > 0 && fps < 1000) g.fps = fps;
    }
}

static void load_tpag(Loader& L, Chunk& c) {
    std::vector<uint32_t> ptrs = c.list(c.base);
    L.g.items.reserve(L.g.items.size() + ptrs.size());
    L.items.reserve(L.items.size() + ptrs.size());
    for (uint32_t p : ptrs) {
        TexItem t;
        t.sx = c.u16(p);
        t.sy = c.u16(p + 2);
        t.sw = c.u16(p + 4);
        t.sh = c.u16(p + 6);
        t.tx = c.u16(p + 8);
        t.ty = c.u16(p + 10);
        t.tw = c.u16(p + 12);
        t.th = c.u16(p + 14);
        t.bw = c.u16(p + 16);
        t.bh = c.u16(p + 18);
        t.page = c.i16(p + 20);
        L.items.push_back({p, (int)L.g.items.size()});
        L.g.items.push_back(t);
    }
    std::sort(L.items.begin(), L.items.end());
}

static void load_sprt(Loader& L, Chunk& c) {
    std::vector<uint32_t> ptrs = c.list(c.base);
    L.g.sprites.reserve(L.g.sprites.size() + ptrs.size());
    for (uint32_t p : ptrs) {
        Sprite s;
        s.name = L.str(c.u32(p));
        s.w = c.i32(p + 4);
        s.h = c.i32(p + 8);
        s.left = c.i32(p + 12);
        s.right = c.i32(p + 16);
        s.bottom = c.i32(p + 20);
        s.top = c.i32(p + 24);
        s.smooth = c.u32(p + 32) != 0;
        s.bbox_mode = c.i32(p + 40);
        s.sep_masks = c.u32(p + 44) != 0;
        s.ox = c.i32(p + 48);
        s.oy = c.i32(p + 52);
        int64_t q = p + 56;
        if (c.i32(q) == -1) {
            int version = c.i32(q + 4);
            q += 12;
            if (L.g.gms2()) {
                s.speed = c.f32(q);
                s.speed_type = c.i32(q + 4);
                q += 8;
                if (version >= 2) q += 4;
                if (version >= 3) q += 4;
            }
        }
        std::vector<uint32_t> frames = c.list(q);
        s.frames.reserve(frames.size());
        for (uint32_t t : frames) s.frames.push_back(L.item(t));
        q += 4 + (int64_t)s.frames.size() * 4;
        s.mask_count = (int)c.u32(q);
        s.mask_w = s.w;
        s.mask_h = s.h;
        s.mask_at = q + 4;
        L.g.sprites.push_back(std::move(s));
    }
}

static void load_bgnd(Loader& L, Chunk& c) {
    for (uint32_t p : c.list(c.base)) {
        Background b;
        b.name = L.str(c.u32(p));
        b.smooth = c.u32(p + 8) != 0;
        b.tex = L.item(c.u32(p + 16));
        if (L.g.gms2()) {
            b.tile_w = (int)c.u32(p + 24);
            b.tile_h = (int)c.u32(p + 28);
            b.out_border_x = (int)c.u32(p + 32);
            b.out_border_y = (int)c.u32(p + 36);
            b.tile_columns = (int)c.u32(p + 40);
            b.tile_frames = std::max(1, (int)c.u32(p + 44));
            b.tile_count = (int)c.u32(p + 48);
            b.frame_us = (int64_t)((uint64_t)c.u32(p + 56) | ((uint64_t)c.u32(p + 60) << 32));
            size_t n = (size_t)b.tile_count * (size_t)b.tile_frames;
            if (c.has(p + 64, n * 4)) {
                b.tile_ids.resize(n);
                for (size_t i = 0; i < n; i++) b.tile_ids[i] = c.u32(p + 64 + (int64_t)i * 4);
            }
        }
        L.g.backgrounds.push_back(std::move(b));
    }
}

static void load_path(Loader& L, Chunk& c) {
    for (uint32_t p : c.list(c.base)) {
        Path a;
        a.name = L.str(c.u32(p));
        a.smooth = c.u32(p + 4) != 0;
        a.closed = c.u32(p + 8) != 0;
        a.precision = (int)c.u32(p + 12);
        uint32_t n = c.u32(p + 16);
        for (uint32_t i = 0; i < n; i++) {
            int64_t q = p + 20 + i * 12;
            a.points.push_back({c.f32(q), c.f32(q + 4), c.f32(q + 8)});
        }
        L.g.paths.push_back(std::move(a));
    }
}

static void load_scpt(Loader& L, Chunk& c) {
    for (uint32_t p : c.list(c.base)) {
        Script s;
        s.name = L.str(c.u32(p));
        int32_t id = c.i32(p + 4);
        s.constructor = id < -1;
        s.code = id < -1 ? (int)(id & 0x7FFFFFFF) : id;
        L.g.scripts.push_back(std::move(s));
    }
}

static int64_t glyph_list(Chunk& c, int64_t p) {
    for (int64_t q = p + 40; q <= p + 56; q += 4) {
        uint32_t n = c.u32(q);
        if (!n || n > 0xFFFF || !c.has(q + 4, (size_t)n * 4)) continue;
        int64_t at = q + 4 + (int64_t)n * 4;
        if (c.u32(q + 4) != (uint32_t)at) continue;
        std::vector<uint32_t> ptrs = c.list(q);
        bool ok = ptrs.size() == n;
        for (uint32_t i = 0; i < n && ok; i++) {
            if (ptrs[i] != (uint32_t)at) ok = false;
            else at += 16 + (int64_t)c.u16(at + 14) * 4;
        }
        if (ok) return q;
    }
    return p + 40;
}

static void load_font(Loader& L, Chunk& c) {
    for (uint32_t p : c.list(c.base)) {
        Font f;
        f.name = L.str(c.u32(p));
        f.display = L.str(c.u32(p + 4));
        uint32_t em = c.u32(p + 8);
        if (em & 0x80000000u) {
            uint32_t bits = em & 0x7FFFFFFFu;
            std::memcpy(&f.size, &bits, 4);
            f.size = -f.size;
        } else {
            f.size = (float)em;
        }
        f.bold = c.u32(p + 12) != 0;
        f.italic = c.u32(p + 16) != 0;
        f.first = c.u16(p + 20);
        f.last = (int)c.u32(p + 24);
        f.tex = L.item(c.u32(p + 28));
        f.sx = c.f32(p + 32);
        f.sy = c.f32(p + 36);
        int64_t q = glyph_list(c, p);
        if (q >= p + 44) f.ascender_offset = c.i32(p + 40);
        if (q >= p + 48) f.ascender = c.i32(p + 44);
        if (q >= p + 56) f.line_height = c.i32(p + 52);
        f.source = &L.g;
        f.glyph_at = q;
        f.glyphs_loaded = false;
        L.g.fonts.push_back(std::move(f));
    }
}

static void load_objt(Loader& L, Chunk& c) {
    std::vector<uint32_t> ptrs = c.list(c.base);
    L.g.objects.reserve(L.g.objects.size() + ptrs.size());
    std::vector<Event> events;
    for (uint32_t p : ptrs) {
        Object o;
        o.name = L.str(c.u32(p));
        o.sprite = c.i32(p + 4);
        int64_t q = p + 8;
        o.visible = c.u32(q) != 0;
        q += 4;
        if (L.g.v2022_8) {
            o.managed = c.u32(q) != 0;
            q += 4;
        }
        o.solid = c.u32(q) != 0;
        o.depth = c.i32(q + 4);
        o.persistent = c.u32(q + 8) != 0;
        int parent = c.i32(q + 12);
        o.parent = parent >= 0 ? parent : -1;
        o.mask = c.i32(q + 16);
        q += 20;
        uint32_t verts = c.u32(q + 32);
        q += 48 + (int64_t)verts * 8;
        std::vector<uint32_t> types = c.list(q);
        events.clear();
        for (size_t t = 0; t < EV_COUNT; t++) {
            if (t < types.size()) {
                for (uint32_t ep : c.list(types[t])) {
                    Event e;
                    e.subtype = (int)c.u32(ep);
                    e.code = -1;
                    for (uint32_t ap : c.list(ep + 4)) {
                        int code = c.i32(ap + 32);
                        if (code >= 0 && e.code < 0) e.code = code;
                    }
                    events.push_back(e);
                }
            }
            o.event_end[t] = (uint16_t)events.size();
        }
        if (!events.empty()) {
            o.event_list.reset(new Event[events.size()]);
            std::copy(events.begin(), events.end(), o.event_list.get());
        }
        L.g.objects.push_back(std::move(o));
    }
}

static void load_room_list(Loader& L, Chunk& c) {
    std::vector<uint32_t> ptrs = c.list(c.base);
    L.g.rooms.reserve(L.g.rooms.size() + ptrs.size());
    for (size_t i = 0; i < ptrs.size(); i++) {
        uint32_t p = ptrs[i];
        Room r;
        r.name = L.str(c.u32(p));
        r.caption = L.str(c.u32(p + 4));
        r.w = (int)c.u32(p + 8);
        r.h = (int)c.u32(p + 12);
        r.speed = (int)c.u32(p + 16);
        r.persistent = c.u32(p + 20) != 0;
        r.color = c.u32(p + 24);
        r.draw_color = c.u32(p + 28) != 0;
        r.code = c.i32(p + 32);
        r.flags = c.u32(p + 36);
        r.at = p;
        L.g.rooms.push_back(std::move(r));
    }
    for (size_t i = 0; i < L.g.rooms.size(); i++) {
        int64_t end = c.base + c.len;
        for (uint32_t p : ptrs) {
            if (p > L.g.rooms[i].at && p < end) end = p;
        }
        L.g.rooms[i].end = end;
    }
}

static void load_sond(Loader& L, Chunk& c) {
    std::vector<uint32_t> ptrs = c.list(c.base);
    L.g.sounds.reserve(L.g.sounds.size() + ptrs.size());
    for (uint32_t p : ptrs) {
        Sound s;
        s.name = L.str(c.u32(p));
        s.flags = c.u32(p + 4);
        s.type = L.str(c.u32(p + 8));
        s.file = L.str(c.u32(p + 12));
        s.volume = c.f32(p + 20);
        s.pitch = c.f32(p + 24);
        s.group = c.i32(p + 28);
        s.audio = c.i32(p + 32);
        L.g.sounds.push_back(std::move(s));
    }
}

static void load_audo(Loader& L, Chunk& c) {
    for (uint32_t p : c.list(c.base)) L.g.audio.push_back({(int64_t)p + 4, c.u32(p)});
}

static void load_agrp(Loader& L, Chunk& c) {
    for (uint32_t p : c.list(c.base)) L.g.audio_groups.push_back(L.str(c.u32(p)));
}

static void load_shdr(Loader& L, Chunk& c) {
    for (uint32_t p : c.list(c.base)) {
        Shader sh;
        sh.name = L.str(c.u32(p));
        if (L.g.gml23() && c.has(p, 16)) {
            sh.vertex = L.str(c.u32(p + 8));
            sh.fragment = L.str(c.u32(p + 12));
        }
        L.g.shaders.push_back(std::move(sh));
    }
}

static void load_tgin(Loader& L, Chunk& c) {
    for (uint32_t p : c.list(c.base + 4)) {
        TextureGroup t;
        t.name = L.str(c.u32(p));
        int64_t q = p + (L.g.v2022_8 ? 16 : 4);
        for (uint32_t id : c.list(c.u32(q))) t.pages.push_back((int)id);
        L.g.texture_groups.push_back(std::move(t));
    }
}

static void load_acrv(Loader& L, Chunk& c) {
    int64_t b = c.base;
    while (b & 3) b++;
    for (uint32_t p : c.list(b + 4)) {
        AnimCurve a;
        a.name = L.str(c.u32(p));
        int64_t q = p + 8;
        uint32_t n = c.u32(q);
        q += 4;
        for (uint32_t i = 0; i < n && c.has(q, 16); i++) {
            CurveChannel ch;
            ch.name = L.str(c.u32(q));
            ch.type = (int)c.u32(q + 4);
            ch.iterations = (int)c.u32(q + 8);
            uint32_t np = c.u32(q + 12);
            q += 16;
            for (uint32_t k = 0; k < np; k++, q += 24) {
                ch.points.push_back({c.f32(q), c.f32(q + 4), c.f32(q + 8), c.f32(q + 12), c.f32(q + 16), c.f32(q + 20)});
            }
            a.channels.push_back(std::move(ch));
        }
        L.g.curves.push_back(std::move(a));
    }
}

static int64_t png_length(Game& g, int64_t at, int64_t limit) {
    int64_t p = at + 8;
    uint8_t h[8];
    while (p + 12 <= limit) {
        if (!read_range(g, p, h, 8)) return -1;
        uint32_t len = ((uint32_t)h[0] << 24) | ((uint32_t)h[1] << 16) | ((uint32_t)h[2] << 8) | h[3];
        p += 12 + (int64_t)len;
        if (std::memcmp(h + 4, "IEND", 4) == 0) return p - at;
    }
    return -1;
}

static void load_txtr(Loader& L, Chunk& c) {
    std::vector<uint32_t> ptrs = c.list(c.base);
    int stride = L.g.gms2() ? 12 : 8;
    if (ptrs.size() >= 2) stride = (int)(ptrs[1] - ptrs[0]);
    int64_t limit = c.base + c.len;
    std::vector<int64_t> starts;
    for (uint32_t p : ptrs) starts.push_back(c.u32(p + stride - 4));
    std::vector<int64_t> sorted = starts;
    std::sort(sorted.begin(), sorted.end());
    for (size_t i = 0; i < ptrs.size(); i++) {
        Page pg;
        int64_t data = starts[i];
        pg.at = data;
        pg.png = true;
        auto next = std::upper_bound(sorted.begin(), sorted.end(), data);
        pg.size = (next == sorted.end() ? limit : *next) - data;
        uint8_t h[24];
        if (read_range(L.g, data, h, 24)) {
            if (std::memcmp(h, "\x89PNG", 4) == 0) {
                pg.w = (int)(((uint32_t)h[16] << 24) | (h[17] << 16) | (h[18] << 8) | h[19]);
                pg.h = (int)(((uint32_t)h[20] << 24) | (h[21] << 16) | (h[22] << 8) | h[23]);
                pg.size = png_length(L.g, data, limit);
            } else if (std::memcmp(h, "2zoq", 4) == 0 || std::memcmp(h, "fioq", 4) == 0) {
                pg.w = h[4] | (h[5] << 8);
                pg.h = h[6] | (h[7] << 8);
            }
        }
        pg.lw = pg.w;
        pg.lh = pg.h;
        L.g.pages.push_back(pg);
    }
}

static void load_ptex(Loader& L, Chunk& c) {
    uint32_t n = c.u32(c.base);
    for (uint32_t i = 0; i < n; i++) {
        int64_t q = c.base + 4 + i * 48;
        Page pg;
        pg.png = false;
        pg.lw = (int)c.u32(q);
        pg.lh = (int)c.u32(q + 4);
        pg.w = (int)c.u32(q + 8);
        pg.h = (int)c.u32(q + 12);
        pg.format = (int)c.u32(q + 16);
        pg.stride = (int)c.u32(q + 20);
        pg.rows = (int)c.u32(q + 24);
        pg.at = c.u32(q + 28);
        pg.size = c.u32(q + 32);
        pg.raw = c.u32(q + 36);
        pg.pal_at = c.u32(q + 40);
        L.g.pages.push_back(pg);
    }
}

static void load_pspl(Loader& L, Chunk& c) {
    uint32_t n = c.u32(c.base);
    int64_t q = c.base + 4;
    L.g.splits.resize(n);
    for (uint32_t i = 0; i < n; i++) {
        uint32_t count = c.u32(q);
        q += 4;
        for (uint32_t k = 0; k < count; k++, q += 16) {
            Piece p;
            p.x = c.u16(q);
            p.y = c.u16(q + 2);
            p.w = c.u16(q + 4);
            p.h = c.u16(q + 6);
            p.sx = c.u16(q + 8);
            p.sy = c.u16(q + 10);
            p.page = c.i16(q + 12);
            L.g.splits[i].push_back(p);
        }
    }
}

static void load_code(Loader& L, Chunk& c) {
    std::vector<uint32_t> ptrs = c.list(c.base);
    size_t first = L.g.codes.size();
    size_t chars = L.g.code_names.size();
    for (uint32_t p : ptrs) {
        uint32_t s = c.u32(p);
        chars += (s && L.strg.has(s - 4, 4) ? L.strg.u32(s - 4) : 0) + 1;
    }
    std::vector<uint32_t> name_at;
    name_at.reserve(ptrs.size());
    L.g.code_names.reserve(chars);
    L.g.codes.reserve(first + ptrs.size());
    for (uint32_t p : ptrs) {
        Code k;
        std::string name = L.str(c.u32(p));
        name_at.push_back((uint32_t)L.g.code_names.size());
        L.g.code_names.insert(L.g.code_names.end(), name.begin(), name.end());
        L.g.code_names.push_back(0);
        k.len = c.u32(p + 4);
        k.locals = c.u16(p + 8);
        k.args = c.u16(p + 10) & 0x7FFF;
        int64_t rel = c.i32(p + 12);
        k.at = (uint32_t)(p + 12 + rel - c.base);
        k.start = c.u32(p + 16);
        L.g.codes.push_back(k);
    }
    for (size_t i = 0; i < name_at.size(); i++) L.g.codes[first + i].name = L.g.code_names.data() + name_at[i];
    std::vector<uint32_t> order(ptrs.size());
    for (size_t i = 0; i < order.size(); i++) order[i] = (uint32_t)(first + i);
    std::stable_sort(order.begin(), order.end(), [&](uint32_t a, uint32_t b) { return L.g.codes[a].at < L.g.codes[b].at; });
    for (size_t i = 0; i < order.size();) {
        size_t j = i;
        int cur = -1;
        for (; j < order.size() && L.g.codes[order[j]].at == L.g.codes[order[i]].at; j++) {
            Code& k = L.g.codes[order[j]];
            if (cur < 0 || (L.g.codes[cur].len == 0 && k.len > 0)) cur = (int)order[j];
            k.root = cur;
        }
        i = j;
    }
    L.g.code_base = c.base;
    L.g.code_blob.swap(c.d);
}

static void load_glob(Loader& L, Chunk& c) {
    uint32_t n = c.u32(c.base);
    for (uint32_t i = 0; i < n; i++) L.g.global_init.push_back(c.i32(c.base + 4 + i * 4));
}

static void keep_strings(Loader& L) {
    Game& g = L.g;
    if (!L.strg.whole) {
        g.strings.load_paged(&g, L.strg.base, L.strg.len, L.strg.u32(L.strg.base));
        return;
    }
    std::vector<uint32_t> sp = L.strg.list(L.strg.base);
    std::vector<uint32_t> offsets;
    offsets.reserve(sp.size());
    for (uint32_t p : sp) offsets.push_back((uint32_t)(p - L.strg.base));
    g.strings.load_whole(std::move(L.strg.d), L.strg.base, std::move(offsets));
}

static void load_texts(Game& g, int64_t base, int64_t len) {
    text_tables_load(g, base, len);
    g.text_hooks.clear();
    bool json = false;
    for (size_t i = 0; i < g.texts.size(); i++) {
        const TextTable& t = g.texts[i];
        if (t.kind == 1 && json) continue;
        const char* want = t.kind == 1 ? "gml_Script_scr_84_load_map_json" : t.name.c_str();
        json = json || t.kind == 1;
        for (size_t c = 0; c < g.codes.size(); c++) {
            if (std::strcmp(g.codes[c].name, want) == 0) g.text_hooks.push_back({(int)c, t.kind == 1 ? -1 : (int)i});
        }
    }
}

bool load_game(Game& g, const std::string& dir, const std::string& file, bool assets_only) {
    g.dir = dir;
    g.file = file;
    g.stream = fs::open(dir.empty() ? file : dir + "/" + file);
    if (!g.stream) {
        plat::log("can't open %s/%s", dir.c_str(), file.c_str());
        return false;
    }
    LoadCache cache;
    cache.data.resize((size_t)CACHE_BLOCK * CACHE_BLOCKS);
    cache.stream = g.stream;
    struct UseCache {
        explicit UseCache(LoadCache& c) { g_load_cache = &c; }
        ~UseCache() { g_load_cache = nullptr; }
    } use_cache(cache);
    uint8_t h[8];
    if (!read_range(g, 0, h, 8) || std::memcmp(h, "FORM", 4) != 0) return false;
    Loader L(g);
    g_load_total = 0;
    g_load_done = 0;
    struct LoadDone {
        ~LoadDone() {
            g_load_total = 0;
            plat::progress_set(1.0f);
        }
    } load_done;
    int64_t end = 8 + (int64_t)bytes::le32(h + 4);
    for (int64_t p = 8; p + 8 <= end;) {
        if (!read_range(g, p, h, 8)) return false;
        uint32_t key;
        std::memcpy(&key, h, 4);
        uint32_t len = bytes::le32(h + 4);
        L.dir[key] = {p + 8, len};
        if (std::memcmp(h, "TXTR", 4) != 0 && std::memcmp(h, "AUDO", 4) != 0 && std::memcmp(h, "PTXT", 4) != 0) g_load_total += len;
        p += 8 + (int64_t)len;
    }
#if defined(__NDS__)
    if (!L.chunk("STRG", L.strg, false)) return false;
#else
    if (!L.chunk("STRG", L.strg, true)) return false;
#endif
    g.v2022_8 = L.has_chunk("FEAT");
    g.lts = !L.has_chunk("PSEM");
    Chunk c;
    if (L.chunk("GEN8", c)) load_gen8(L, c);
    if (L.chunk("TPAG", c)) load_tpag(L, c);
    if (L.chunk("SPRT", c)) load_sprt(L, c);
    if (L.chunk("BGND", c)) load_bgnd(L, c);
    if (L.chunk("FONT", c)) load_font(L, c);
    for (int kind = 0; kind < 2; kind++) {
        if (!L.chunk(kind ? "PSPR" : "PFNT", c, true)) continue;
        uint32_t n = c.u32(c.base);
        int64_t size = kind ? 16 : 12;
        for (uint32_t i = 0; i < n; i++) {
            int64_t q = c.base + 4 + (int64_t)i * size;
            MenuArt m;
            m.index = (int)c.u32(q);
            m.sheet = (int)c.u32(q + 4);
            m.x = c.u16(q + 8);
            m.y = c.u16(q + 10);
            if (kind) {
                m.w = c.u16(q + 12);
                m.h = c.u16(q + 14);
            }
            (kind ? g.menu_sprites : g.menu_fonts).push_back(m);
        }
    }
    if (assets_only) {
        if (L.chunk("PTEX", c)) load_ptex(L, c);
        if (L.chunk("PSPL", c)) load_pspl(L, c);
        else if (L.chunk("TXTR", c)) load_txtr(L, c);
        keep_strings(L);
        return true;
    }
    if (L.chunk("PATH", c)) load_path(L, c);
    if (L.chunk("SCPT", c)) load_scpt(L, c);
    if (L.chunk("OBJT", c)) load_objt(L, c);
    if (L.chunk("ROOM", c)) load_room_list(L, c);
    if (L.chunk("SOND", c)) load_sond(L, c);
    if (L.chunk("GLOB", c)) load_glob(L, c);
    if (L.chunk("AGRP", c)) load_agrp(L, c);
    if (L.chunk("SHDR", c)) load_shdr(L, c);
    if (L.chunk("TGIN", c)) load_tgin(L, c);
    if (L.chunk("ACRV", c)) load_acrv(L, c);
    if (L.chunk("AUDO", c)) load_audo(L, c);
    if (L.chunk("PTEX", c)) load_ptex(L, c);
    if (L.chunk("PSPL", c)) load_pspl(L, c);
    else if (L.chunk("TXTR", c)) load_txtr(L, c);
#if defined(__NDS__)
    const bool paged = L.has_chunk("PLNK");
#else
    const bool paged = false;
#endif
    if (L.chunk("CODE", c, !paged)) {
        g.code_len = (uint32_t)c.len;
        load_code(L, c);
    }
    Chunk v;
    if (L.chunk("VARI", v, !paged)) {
        g.vari_base = v.base;
        g.vari_len = (uint32_t)v.len;
        g.vari.swap(v.d);
    }
    Chunk f;
    if (L.chunk("FUNC", f, !paged)) {
        g.func_base = f.base;
        g.func_len = (uint32_t)f.len;
        g.func.swap(f.d);
    }
    Chunk pl;
    if (L.chunk("PLNK", pl, !paged)) {
        g.plnk_base = pl.base;
        g.plnk_len = (uint32_t)pl.len;
        g.plnk.swap(pl.d);
    }
    keep_strings(L);
    Chunk tables;
    if (L.chunk("PTXT", tables)) load_texts(g, tables.base, tables.len);
    apply_console_ui(g);
    return true;
}

void close_game(Game& g) {
    fs::close(g.stream);
    g.stream = nullptr;
}

std::string string_ref(Game& g, uint32_t ptr) { return g.strings.ref(ptr); }

std::string string_at(Game& g, int index) { return g.strings.at(index); }

bool load_room(Game& g, Room& r) {
    if (r.loaded) return true;
    Chunk c;
    c.g = &g;
    c.base = r.at;
    c.len = r.end - r.at;
#if !defined(__NDS__)
    c.whole = true;
    c.d.resize((size_t)c.len);
    if (!read_range(g, c.base, c.d.data(), c.d.size())) return false;
#endif
    auto in_room = [&](uint32_t p) { return p >= r.at && p < r.end; };
    auto list = [&](uint32_t p) {
        std::vector<uint32_t> out;
        if (!in_room(p)) return out;
        return c.list(p);
    };
    int64_t p = r.at;
    r.layout.reset(new RoomLayout());
    std::vector<uint32_t> bgs = list(c.u32(p + 40));
    for (size_t i = 0; i < bgs.size() && i < 8; i++) {
        int64_t q = bgs[i];
        RoomBackground& b = r.layout->bgs[i];
        b.enabled = c.u32(q) != 0;
        b.foreground = c.u32(q + 4) != 0;
        b.bg = c.i32(q + 8);
        b.x = c.i32(q + 12);
        b.y = c.i32(q + 16);
        b.htiled = c.u32(q + 20) != 0;
        b.vtiled = c.u32(q + 24) != 0;
        b.hspeed = c.i32(q + 28);
        b.vspeed = c.i32(q + 32);
        b.stretch = c.u32(q + 36) != 0;
    }
    std::vector<uint32_t> views = list(c.u32(p + 44));
    for (size_t i = 0; i < views.size() && i < 8; i++) {
        int64_t q = views[i];
        RoomView& v = r.layout->views[i];
        v.enabled = c.u32(q) != 0;
        v.x = c.i32(q + 4);
        v.y = c.i32(q + 8);
        v.w = c.i32(q + 12);
        v.h = c.i32(q + 16);
        v.px = c.i32(q + 20);
        v.py = c.i32(q + 24);
        v.pw = c.i32(q + 28);
        v.ph = c.i32(q + 32);
        v.hborder = c.i32(q + 36);
        v.vborder = c.i32(q + 40);
        v.hspeed = c.i32(q + 44);
        v.vspeed = c.i32(q + 48);
        v.object = c.i32(q + 52);
    }
    bool image_fields = g.v2022_8 || g.major > 2 || (g.major == 2 && (g.minor > 2 || (g.minor == 2 && g.release >= 2)));
    std::vector<uint32_t> inst_list = list(c.u32(p + 48));
    r.insts.reserve(inst_list.size());
    for (uint32_t q : inst_list) {
        Fields f(c, q, 40 + (image_fields ? 8 : 0));
        RoomInstance in;
        in.x = f.i32(0);
        in.y = f.i32(4);
        in.object = f.i32(8);
        in.id = f.i32(12);
        in.code = f.i32(16);
        in.sx = f.f32(20);
        in.sy = f.f32(24);
        in.image_speed = 1;
        in.image_index = 0;
        int k = 28;
        if (image_fields) {
            in.image_speed = f.f32(k);
            in.image_index = (float)f.i32(k + 4);
            k += 8;
        }
        in.color = f.u32(k);
        in.rotation = f.f32(k + 4);
        in.pre_code = g.bytecode >= 16 ? f.i32(k + 8) : -1;
        r.insts.push_back(in);
    }
    auto read_tile = [&](int64_t q) {
        Fields f(c, q, 48);
        RoomTile t;
        t.x = f.i32(0);
        t.y = f.i32(4);
        t.bg = f.i32(8);
        t.sx = f.i32(12);
        t.sy = f.i32(16);
        t.w = f.i32(20);
        t.h = f.i32(24);
        t.depth = f.i32(28);
        t.id = f.i32(32);
        t.scx = f.f32(36);
        t.scy = f.f32(40);
        t.color = f.u32(44);
        return t;
    };
    std::vector<uint32_t> tile_list = list(c.u32(p + 52));
    for (uint32_t q : tile_list) r.tiles.push_back(read_tile(q));
    if (g.gms2()) {
        std::vector<uint32_t> layer_list = list(c.u32(p + 88));
        r.layers.reserve(layer_list.size());
        for (uint32_t lp : layer_list) {
            RoomLayer l;
            l.name = string_ref(g, c.u32(lp));
            l.id = c.i32(lp + 4);
            l.type = c.i32(lp + 8);
            l.depth = c.i32(lp + 12);
            l.x = c.f32(lp + 16);
            l.y = c.f32(lp + 20);
            l.hspeed = c.f32(lp + 24);
            l.vspeed = c.f32(lp + 28);
            l.visible = c.u32(lp + 32) != 0;
            int64_t q = lp + 36;
            if (g.v2022_8) {
                l.effect = string_ref(g, c.u32(q + 4));
                q += 12 + (int64_t)c.u32(q + 8) * 12;
            }
            switch (l.type) {
                case LAYER_BACKGROUND:
                    l.bg_visible = c.u32(q) != 0;
                    l.bg_foreground = c.u32(q + 4) != 0;
                    l.bg_sprite = c.i32(q + 8);
                    l.htiled = c.u32(q + 12) != 0;
                    l.vtiled = c.u32(q + 16) != 0;
                    l.stretch = c.u32(q + 20) != 0;
                    l.bg_color = c.u32(q + 24);
                    l.bg_frame = c.f32(q + 28);
                    l.bg_speed = c.f32(q + 32);
                    l.bg_speed_type = c.i32(q + 36);
                    break;
                case LAYER_INSTANCES: {
                    uint32_t n = c.u32(q);
                    if (c.has(q + 4, (size_t)n * 4)) l.inst_ids.reserve(n);
                    for (uint32_t i = 0; i < n && c.has(q + 4 + i * 4, 4); i++) l.inst_ids.push_back(c.i32(q + 4 + i * 4));
                    break;
                }
                case LAYER_TILES: {
                    l.tileset = c.i32(q);
                    l.tiles_w = (int)c.u32(q + 4);
                    l.tiles_h = (int)c.u32(q + 8);
                    size_t n = (size_t)l.tiles_w * (size_t)l.tiles_h;
                    if (c.has(q + 12, n * 4)) {
                        l.cells.resize(n);
                        for (size_t i = 0; i < n;) {
                            size_t k = std::min<size_t>(n - i, 1024);
                            const uint8_t* b = c.at(q + 12 + (int64_t)i * 4, k * 4);
                            if (!b) {
                                for (; i < n; i++) l.cells[i] = c.u32(q + 12 + (int64_t)i * 4);
                                break;
                            }
                            for (size_t j = 0; j < k; j++) l.cells[i + j] = bytes::le32(b + j * 4);
                            i += k;
                        }
                    }
                    break;
                }
                case LAYER_ASSETS: {
                    std::vector<uint32_t> asset_tiles = list(c.u32(q));
                    for (uint32_t tp : asset_tiles) l.tiles.push_back(read_tile(tp));
                    std::vector<uint32_t> asset_sprites = list(c.u32(q + 4));
                    l.sprites.reserve(asset_sprites.size());
                    for (uint32_t sp : asset_sprites) {
                        Fields f(c, sp, 44);
                        LayerSprite e;
                        e.name = string_ref(g, f.u32(0));
                        e.sprite = f.i32(4);
                        e.x = f.i32(8);
                        e.y = f.i32(12);
                        e.sx = f.f32(16);
                        e.sy = f.f32(20);
                        e.color = f.u32(24);
                        e.speed = f.f32(28);
                        e.speed_type = f.i32(32);
                        e.frame = f.f32(36);
                        e.rotation = f.f32(40);
                        l.sprites.push_back(e);
                    }
                    break;
                }
                default: break;
            }
            r.layers.push_back(std::move(l));
        }
    }
    r.loaded = true;
    return true;
}

void unload_room(Room& r) {
    r.insts.clear();
    r.insts.shrink_to_fit();
    r.tiles.clear();
    r.tiles.shrink_to_fit();
    r.layers.clear();
    r.layers.shrink_to_fit();
    r.layout.reset();
    r.loaded = false;
}

bool load_masks(Game& g, Sprite& s) {
    if (s.masks_loaded) return true;
    s.masks_loaded = true;
    if (s.mask_count <= 0) return false;
    size_t per = (size_t)((s.mask_w + 7) / 8) * (size_t)s.mask_h;
    std::vector<uint8_t> raw(per * (size_t)s.mask_count);
    if (!read_range(g, s.mask_at, raw.data(), raw.size())) return false;
    s.masks.resize(s.mask_count);
    for (int i = 0; i < s.mask_count; i++) s.masks[i].assign(raw.begin() + per * i, raw.begin() + per * (i + 1));
    return true;
}

}
