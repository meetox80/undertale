#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>

#include "../core/fs.h"
#include "../platform/platform.h"
#include "input.h"
#include "natives.h"
#include "sound.h"

namespace gm {

extern int g_async_load;
std::string g_save_dir;

static std::string save_name(const std::string& name) {
    std::string n = name;
    for (char& c : n) {
        if (c == '\\') c = '/';
    }
    size_t slash = n.find_last_of('/');
    if (slash != std::string::npos) n = n.substr(slash + 1);
    return g_save_dir.empty() ? n : g_save_dir + "/" + n;
}

static std::string bundle_name(const std::string& name) {
    std::string n = name;
    for (char& c : n) {
        if (c == '\\') c = '/';
    }
    while (!n.empty() && n[0] == '/') n.erase(0, 1);
    while (n.compare(0, 2, "./") == 0) n.erase(0, 2);
    return g_game && !g_game->dir.empty() ? g_game->dir + "/" + n : n;
}

static bool read_any(const std::string& name, std::vector<uint8_t>& raw) {
    if (fs::read_save(save_name(name), raw)) return true;
    return fs::read(bundle_name(name), raw);
}

static bool read_any(const std::string& name, fs::Blocks& out) {
    if (fs::read_save(save_name(name), out)) return true;
    fs::Stream* s = fs::open(bundle_name(name));
    if (!s) return false;
    out = fs::Blocks();
    int64_t left = fs::size(s);
    bool ok = left >= 0;
    while (ok && left > 0) {
        size_t n = (size_t)std::min<int64_t>(left, (int64_t)fs::Blocks::BLOCK);
        out.parts.emplace_back(n, '\0');
        ok = fs::read(s, &out.parts.back()[0], n) == n;
        out.size += n;
        left -= (int64_t)n;
    }
    fs::close(s);
    return ok;
}

static bool exists_any(const std::string& name) { return fs::save_exists(save_name(name)) || fs::exists(bundle_name(name)); }

struct TextFile {
    bool alive = false;
    bool write = false;
    std::string path;
    fs::Blocks data;
    size_t part = 0;
    size_t pos = 0;

    int peek_at(size_t& p, size_t& q) const {
        while (p < data.parts.size() && q >= data.parts[p].size()) {
            p++;
            q = 0;
        }
        return p < data.parts.size() ? (unsigned char)data.parts[p][q] : -1;
    }

    int peek() { return peek_at(part, pos); }

    template <typename Stop>
    std::string take_until(Stop stop) {
        std::string s;
        while (peek() >= 0) {
            const std::string& p = data.parts[part];
            size_t end = pos;
            while (end < p.size() && !stop((unsigned char)p[end])) end++;
            s.append(p, pos, end - pos);
            pos = end;
            if (end < p.size()) break;
        }
        return s;
    }

    void append(const std::string& s) { data.append(s.data(), s.size()); }
};

static std::vector<TextFile> g_files;

static int file_slot() {
    for (size_t i = 0; i < g_files.size(); i++) {
        if (!g_files[i].alive) return (int)i;
    }
    g_files.emplace_back();
    return (int)g_files.size() - 1;
}

static TextFile* file_of(const Value& v) {
    int id = (int)v.num();
    if (id < 0 || id >= (int)g_files.size() || !g_files[id].alive) return nullptr;
    return &g_files[id];
}

static Value v_file_text_open_read(Frame&, Value* a, int) {
    fs::Blocks data;
    std::string path = save_name(a[0].str());
    if (!read_any(a[0].str(), data)) return Value(-1.0);
    int id = file_slot();
    TextFile& f = g_files[id];
    f = TextFile();
    f.alive = true;
    f.path = path;
    f.data = std::move(data);
    return Value((double)id);
}

static Value open_write(const Value& name, bool append) {
    int id = file_slot();
    TextFile& f = g_files[id];
    f = TextFile();
    f.alive = true;
    f.write = true;
    f.path = save_name(name.str());
    if (append) fs::read_save(f.path, f.data);
    return Value((double)id);
}

static Value v_file_text_open_write(Frame&, Value* a, int) { return open_write(a[0], false); }
static Value v_file_text_open_append(Frame&, Value* a, int) { return open_write(a[0], true); }

static Value v_file_text_close(Frame&, Value* a, int) {
    TextFile* f = file_of(a[0]);
    if (!f) return Value(0.0);
    if (f->write) fs::write_save(f->path, std::move(f->data));
    *f = TextFile();
    return Value(0.0);
}

static Value v_file_text_eof(Frame&, Value* a, int) {
    TextFile* f = file_of(a[0]);
    return Value(!f || f->peek() < 0);
}

static Value v_file_text_read_string(Frame&, Value* a, int) {
    TextFile* f = file_of(a[0]);
    if (!f) return Value(std::string());
    return Value(f->take_until([](int c) { return c == '\n' || c == '\r'; }));
}

static Value v_file_text_read_real(Frame&, Value* a, int) {
    TextFile* f = file_of(a[0]);
    if (!f) return Value(0.0);
    for (int c = f->peek(); c == ' ' || c == '\t' || c == '\r' || c == '\n'; c = f->peek()) f->pos++;
    char buf[512];
    size_t n = 0;
    bool word = false;
    size_t p = f->part, q = f->pos;
    for (int c = f->peek_at(p, q); c >= 0 && n + 1 < sizeof buf; c = f->peek_at(p, q)) {
        bool space = std::isspace(c);
        if (word && space) break;
        word = word || !space;
        buf[n++] = (char)c;
        q++;
    }
    buf[n] = 0;
    char* end = nullptr;
    double d = std::strtod(buf, &end);
    for (size_t used = (size_t)(end - buf); used > 0 && f->peek() >= 0; used--) f->pos++;
    return Value(d);
}

static Value v_file_text_readln(Frame&, Value* a, int) {
    TextFile* f = file_of(a[0]);
    if (!f) return Value(std::string());
    std::string s = f->take_until([](int c) { return c == '\n'; });
    if (f->peek() >= 0) f->pos++;
    return Value(s);
}

static Value v_file_text_write_string(Frame&, Value* a, int) {
    if (TextFile* f = file_of(a[0])) f->append(a[1].is_str() ? a[1].str() : to_string(a[1]));
    return Value(0.0);
}

static Value v_file_text_write_real(Frame&, Value* a, int) {
    if (TextFile* f = file_of(a[0])) {
        char buf[64];
        double d = a[1].num();
        int n = whole_text(d, buf);
        if (n) f->data.append(buf, (size_t)n);
        else {
            std::snprintf(buf, sizeof buf, "%.15g", d);
            f->data.append(buf, std::strlen(buf));
        }
    }
    return Value(0.0);
}

static Value v_file_text_writeln(Frame&, Value* a, int) {
    if (TextFile* f = file_of(a[0])) f->data.append("\r\n", 2);
    return Value(0.0);
}

static Value v_file_exists(Frame&, Value* a, int) { return Value(exists_any(a[0].str())); }

static Value v_file_delete(Frame&, Value* a, int) { return Value(fs::remove_save(save_name(a[0].str()))); }

static Value v_file_rename(Frame&, Value* a, int) { return Value(fs::rename_save(save_name(a[0].str()), save_name(a[1].str()))); }

static Value v_file_copy(Frame&, Value* a, int) {
    std::vector<uint8_t> bytes;
    if (!fs::read_save(save_name(a[0].str()), bytes) && !fs::read(bundle_name(a[0].str()), bytes)) return Value(0.0);
    return Value(fs::write_save(save_name(a[1].str()), bytes.data(), bytes.size()));
}

struct Ini {
    bool open = false;
    bool from_file = false;
    bool dirty = false;
    std::string path;
    std::vector<std::pair<std::string, std::vector<std::pair<std::string, std::string>>>> sections;
};

static Ini g_ini;

static std::string trim(const std::string& s) {
    size_t a = s.find_first_not_of(" \t\r\n");
    if (a == std::string::npos) return std::string();
    size_t b = s.find_last_not_of(" \t\r\n");
    return s.substr(a, b - a + 1);
}

static void ini_parse(const std::string& text) {
    g_ini.sections.clear();
    size_t i = 0;
    int cur = -1;
    while (i <= text.size()) {
        size_t end = text.find('\n', i);
        if (end == std::string::npos) end = text.size();
        std::string line = trim(text.substr(i, end - i));
        i = end + 1;
        if (line.empty() || line[0] == ';' || line[0] == '#') continue;
        if (line[0] == '[') {
            size_t close = line.find(']');
            g_ini.sections.push_back({line.substr(1, close == std::string::npos ? std::string::npos : close - 1), {}});
            cur = (int)g_ini.sections.size() - 1;
            continue;
        }
        size_t eq = line.find('=');
        if (eq == std::string::npos || cur < 0) continue;
        std::string key = trim(line.substr(0, eq)), val = trim(line.substr(eq + 1));
        if (val.size() >= 2 && val.front() == '"' && val.back() == '"') val = val.substr(1, val.size() - 2);
        g_ini.sections[cur].second.push_back({key, val});
    }
}

static std::string ini_text() {
    std::string out;
    for (auto& s : g_ini.sections) {
        out += "[" + s.first + "]\r\n";
        for (auto& kv : s.second) out += kv.first + "=\"" + kv.second + "\"\r\n";
    }
    return out;
}

static std::string* ini_find(const std::string& sec, const std::string& key) {
    for (auto& s : g_ini.sections) {
        if (s.first != sec) continue;
        for (auto& kv : s.second) {
            if (kv.first == key) return &kv.second;
        }
    }
    return nullptr;
}

static void ini_put(const std::string& sec, const std::string& key, const std::string& val) {
    g_ini.dirty = true;
    if (std::string* v = ini_find(sec, key)) {
        *v = val;
        return;
    }
    for (auto& s : g_ini.sections) {
        if (s.first == sec) {
            s.second.push_back({key, val});
            return;
        }
    }
    g_ini.sections.push_back({sec, {{key, val}}});
}

static Value v_ini_open(Frame&, Value* a, int) {
    g_ini = Ini();
    g_ini.open = true;
    g_ini.from_file = true;
    g_ini.path = save_name(a[0].str());
    std::vector<uint8_t> raw;
    if (read_any(a[0].str(), raw)) ini_parse(std::string(raw.begin(), raw.end()));
    return Value(0.0);
}

static Value v_ini_open_from_string(Frame&, Value* a, int) {
    g_ini = Ini();
    g_ini.open = true;
    ini_parse(a[0].str());
    return Value(0.0);
}

static Value v_ini_close(Frame&, Value*, int) {
    std::string text = ini_text();
    if (g_ini.open && g_ini.from_file && g_ini.dirty) fs::write_save(g_ini.path, text.data(), text.size());
    g_ini = Ini();
    return Value(text);
}

static Value v_ini_read_string(Frame&, Value* a, int) {
    std::string* v = ini_find(to_string(a[0]), to_string(a[1]));
    if (!v) return a[2].is_str() ? a[2] : Value(to_string(a[2]));
    return Value(*v);
}

static Value v_ini_read_real(Frame&, Value* a, int) {
    std::string* v = ini_find(to_string(a[0]), to_string(a[1]));
    if (!v) return Value(a[2].num());
    char* end = nullptr;
    double d = std::strtod(v->c_str(), &end);
    if (end == v->c_str()) return Value(a[2].num());
    return Value(d);
}

static Value v_ini_write_string(Frame&, Value* a, int) {
    ini_put(to_string(a[0]), to_string(a[1]), a[2].is_str() ? a[2].str() : to_string(a[2]));
    return Value(0.0);
}

static Value v_ini_write_real(Frame&, Value* a, int) {
    char buf[64];
    std::snprintf(buf, sizeof buf, "%.6f", a[2].num());
    ini_put(to_string(a[0]), to_string(a[1]), buf);
    return Value(0.0);
}

static Value v_ini_section_exists(Frame&, Value* a, int) {
    std::string sec = to_string(a[0]);
    for (auto& s : g_ini.sections) {
        if (s.first == sec) return Value(true);
    }
    return Value(false);
}

static Value v_ini_key_exists(Frame&, Value* a, int) { return Value(ini_find(to_string(a[0]), to_string(a[1])) != nullptr); }

struct Buffer {
    bool alive = false;
    int type = 1;
    int align = 1;
    std::vector<uint8_t> data;
    size_t pos = 0;
};

static std::vector<Buffer> g_buffers;

static Buffer* buf_of(const Value& v) {
    int id = (int)v.num();
    if (id < 0 || id >= (int)g_buffers.size() || !g_buffers[id].alive) return nullptr;
    return &g_buffers[id];
}

static int buffer_new(size_t size, int type, int align) {
    int id = -1;
    for (size_t i = 0; i < g_buffers.size(); i++) {
        if (!g_buffers[i].alive) {
            id = (int)i;
            break;
        }
    }
    if (id < 0) {
        g_buffers.emplace_back();
        id = (int)g_buffers.size() - 1;
    }
    Buffer& b = g_buffers[id];
    b = Buffer();
    b.alive = true;
    b.type = type;
    b.align = std::max(1, align);
    b.data.assign(size, 0);
    return id;
}

static Value v_buffer_create(Frame&, Value* a, int) { return Value((double)buffer_new((size_t)std::max(0, inum(a[0])), inum(a[1]), inum(a[2]))); }

static Value v_buffer_delete(Frame&, Value* a, int) {
    if (Buffer* b = buf_of(a[0])) *b = Buffer();
    return Value(0.0);
}

static Value v_buffer_get_size(Frame&, Value* a, int) {
    Buffer* b = buf_of(a[0]);
    return Value(b ? (double)b->data.size() : 0.0);
}

static Value v_buffer_seek(Frame&, Value* a, int) {
    Buffer* b = buf_of(a[0]);
    if (!b) return Value(0.0);
    long base = inum(a[1]) == 0 ? 0 : inum(a[1]) == 1 ? (long)b->pos : (long)b->data.size();
    long to = base + inum(a[2]);
    b->pos = (size_t)std::max(0L, std::min(to, (long)b->data.size()));
    return Value(0.0);
}

static Value v_buffer_tell(Frame&, Value* a, int) {
    Buffer* b = buf_of(a[0]);
    return Value(b ? (double)b->pos : 0.0);
}

static size_t type_size(int t) {
    switch (t) {
        case 1:
        case 2:
        case 10: return 1;
        case 3:
        case 4:
        case 7: return 2;
        case 5:
        case 6:
        case 8: return 4;
        case 9:
        case 12: return 8;
    }
    return 0;
}

static bool buf_room(Buffer& b, size_t n) {
    if (b.pos + n <= b.data.size()) return true;
    if (b.type == 1) {
        b.data.resize(b.pos + n);
        return true;
    }
    if (b.type == 2 && !b.data.empty()) {
        b.pos %= b.data.size();
        return b.pos + n <= b.data.size();
    }
    return false;
}

static Value v_buffer_write(Frame&, Value* a, int) {
    Buffer* b = buf_of(a[0]);
    if (!b) return Value(-1.0);
    int t = inum(a[1]);
    if (t == 11 || t == 13) {
        std::string s = a[2].is_str() ? a[2].str() : to_string(a[2]);
        size_t n = s.size() + (t == 11 ? 1 : 0);
        if (!buf_room(*b, n)) return Value(-1.0);
        std::memcpy(&b->data[b->pos], s.data(), s.size());
        if (t == 11) b->data[b->pos + s.size()] = 0;
        b->pos += n;
        return Value(0.0);
    }
    size_t n = type_size(t);
    if (!n || !buf_room(*b, n)) return Value(-1.0);
    uint8_t tmp[8] = {};
    double d = a[2].num();
    int64_t iv = a[2].integer();
    switch (t) {
        case 1:
        case 2:
        case 10: tmp[0] = (uint8_t)iv; break;
        case 3:
        case 4:
            tmp[0] = (uint8_t)iv;
            tmp[1] = (uint8_t)(iv >> 8);
            break;
        case 5:
        case 6:
            for (int k = 0; k < 4; k++) tmp[k] = (uint8_t)(iv >> (k * 8));
            break;
        case 8: {
            float fl = (float)d;
            uint32_t bits;
            std::memcpy(&bits, &fl, 4);
            for (int k = 0; k < 4; k++) tmp[k] = (uint8_t)(bits >> (k * 8));
            break;
        }
        case 9: {
            uint64_t bits;
            std::memcpy(&bits, &d, 8);
            for (int k = 0; k < 8; k++) tmp[k] = (uint8_t)(bits >> (k * 8));
            break;
        }
        case 12:
            for (int k = 0; k < 8; k++) tmp[k] = (uint8_t)((uint64_t)iv >> (k * 8));
            break;
    }
    std::memcpy(&b->data[b->pos], tmp, n);
    b->pos += n;
    return Value(0.0);
}

static Value v_buffer_read(Frame&, Value* a, int) {
    Buffer* b = buf_of(a[0]);
    if (!b) return Value();
    int t = inum(a[1]);
    if (t == 11 || t == 13) {
        size_t end = b->pos;
        while (end < b->data.size() && b->data[end] != 0) end++;
        std::string s((const char*)b->data.data() + b->pos, end - b->pos);
        b->pos = std::min(end + 1, b->data.size());
        return Value(s);
    }
    size_t n = type_size(t);
    if (!n || b->pos + n > b->data.size()) return Value();
    const uint8_t* p = &b->data[b->pos];
    b->pos += n;
    uint64_t u = 0;
    for (size_t k = 0; k < n; k++) u |= (uint64_t)p[k] << (k * 8);
    switch (t) {
        case 1: return Value((double)(uint8_t)u);
        case 2: return Value((double)(int8_t)u);
        case 10: return Value((double)(u != 0));
        case 3: return Value((double)(uint16_t)u);
        case 4: return Value((double)(int16_t)u);
        case 5: return Value((double)(uint32_t)u);
        case 6: return Value((double)(int32_t)u);
        case 8: {
            uint32_t bits = (uint32_t)u;
            float fl;
            std::memcpy(&fl, &bits, 4);
            return Value((double)fl);
        }
        case 9: {
            double d;
            std::memcpy(&d, &u, 8);
            return Value(d);
        }
        case 12: return Value::int64((int64_t)u);
    }
    return Value();
}

static Value v_buffer_save(Frame&, Value* a, int) {
    Buffer* b = buf_of(a[0]);
    if (!b) return Value(0.0);
    fs::write_save(save_name(a[1].str()), b->data.data(), b->data.size());
    return Value(0.0);
}

static Value v_buffer_load(Frame&, Value* a, int) {
    std::vector<uint8_t> raw;
    if (!read_any(a[0].str(), raw)) return Value(-1.0);
    int id = buffer_new(0, 1, 1);
    g_buffers[id].data = std::move(raw);
    return Value((double)id);
}

static Value v_buffer_exists(Frame&, Value* a, int) { return Value(a[0].is_num() && buf_of(a[0]) != nullptr); }

static Value v_buffer_copy(Frame&, Value* a, int) {
    Buffer* src = buf_of(a[0]);
    Buffer* dst = buf_of(a[3]);
    if (!src || !dst || src->data.empty()) return Value(0.0);
    long size = (long)src->data.size(), from = inum(a[1]), n = inum(a[2]), to = inum(a[4]);
    if (n < 0) n = size;
    if (src->type == 2) {
        from = (from % size + size) % size;
    } else {
        from = std::max(0L, std::min(from, size - 1));
        n = std::min(n, size - from);
    }
    std::vector<uint8_t> part((size_t)n);
    for (long k = 0; k < n; k++) part[k] = src->data[(from + k) % size];
    bool grow = dst->type == 1 || dst->data.empty(), wrap = dst->type == 2 && !grow;
    long room = (long)dst->data.size();
    if (grow) {
        to = std::max(0L, to);
        if (to + n > room) dst->data.resize((size_t)(to + n));
    } else if (wrap) {
        to = (to % room + room) % room;
    } else {
        to = std::max(0L, std::min(to, room - 1));
        n = std::min(n, room - to);
    }
    room = (long)dst->data.size();
    for (long k = 0; k < n; k++) dst->data[wrap ? (to + k) % room : to + k] = part[k];
    return Value(0.0);
}

static std::string md5_hex(const uint8_t* p, size_t n) {
    static const uint32_t K[64] = {
        0xd76aa478, 0xe8c7b756, 0x242070db, 0xc1bdceee, 0xf57c0faf, 0x4787c62a, 0xa8304613, 0xfd469501,
        0x698098d8, 0x8b44f7af, 0xffff5bb1, 0x895cd7be, 0x6b901122, 0xfd987193, 0xa679438e, 0x49b40821,
        0xf61e2562, 0xc040b340, 0x265e5a51, 0xe9b6c7aa, 0xd62f105d, 0x02441453, 0xd8a1e681, 0xe7d3fbc8,
        0x21e1cde6, 0xc33707d6, 0xf4d50d87, 0x455a14ed, 0xa9e3e905, 0xfcefa3f8, 0x676f02d9, 0x8d2a4c8a,
        0xfffa3942, 0x8771f681, 0x6d9d6122, 0xfde5380c, 0xa4beea44, 0x4bdecfa9, 0xf6bb4b60, 0xbebfbc70,
        0x289b7ec6, 0xeaa127fa, 0xd4ef3085, 0x04881d05, 0xd9d4d039, 0xe6db99e5, 0x1fa27cf8, 0xc4ac5665,
        0xf4292244, 0x432aff97, 0xab9423a7, 0xfc93a039, 0x655b59c3, 0x8f0ccc92, 0xffeff47d, 0x85845dd1,
        0x6fa87e4f, 0xfe2ce6e0, 0xa3014314, 0x4e0811a1, 0xf7537e82, 0xbd3af235, 0x2ad7d2bb, 0xeb86d391,
    };
    static const int S[16] = {7, 12, 17, 22, 5, 9, 14, 20, 4, 11, 16, 23, 6, 10, 15, 21};
    std::vector<uint8_t> m(p, p + n);
    m.push_back(0x80);
    while (m.size() % 64 != 56) m.push_back(0);
    for (int k = 0; k < 8; k++) m.push_back((uint8_t)((uint64_t)n * 8 >> (k * 8)));
    uint32_t h[4] = {0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476};
    for (size_t at = 0; at < m.size(); at += 64) {
        uint32_t w[16];
        for (int k = 0; k < 16; k++) {
            const uint8_t* q = &m[at + k * 4];
            w[k] = (uint32_t)q[0] | ((uint32_t)q[1] << 8) | ((uint32_t)q[2] << 16) | ((uint32_t)q[3] << 24);
        }
        uint32_t a = h[0], b = h[1], c = h[2], d = h[3];
        for (int i = 0; i < 64; i++) {
            uint32_t f;
            int g;
            if (i < 16) f = (b & c) | (~b & d), g = i;
            else if (i < 32) f = (d & b) | (~d & c), g = (5 * i + 1) % 16;
            else if (i < 48) f = b ^ c ^ d, g = (3 * i + 5) % 16;
            else f = c ^ (b | ~d), g = (7 * i) % 16;
            uint32_t x = a + f + K[i] + w[g];
            int r = S[(i / 16) * 4 + i % 4];
            a = d;
            d = c;
            c = b;
            b += (x << r) | (x >> (32 - r));
        }
        h[0] += a;
        h[1] += b;
        h[2] += c;
        h[3] += d;
    }
    static const char digits[] = "0123456789abcdef";
    std::string out;
    for (uint32_t v : h) {
        for (int k = 0; k < 4; k++) {
            uint8_t byte = (uint8_t)(v >> (k * 8));
            out.push_back(digits[byte >> 4]);
            out.push_back(digits[byte & 15]);
        }
    }
    return out;
}

static Value v_buffer_md5(Frame&, Value* a, int) {
    Buffer* b = buf_of(a[0]);
    if (!b || b->data.empty()) return Value();
    long size = (long)b->data.size(), from = inum(a[1]), n = inum(a[2]);
    if (n < 0) n = size;
    if (b->type == 2) {
        from = (from % size + size) % size;
    } else {
        from = std::max(0L, std::min(from, size - 1));
        n = std::min(n, size - from);
    }
    if (n > size - from) return Value(std::string());
    return Value(md5_hex(b->data.data() + from, (size_t)n));
}

static void reset_buffers() { g_buffers.clear(); }

static ResetHook g_buffer_reset(reset_buffers);

static int g_async_next = 1;

static void fire_async(int id, bool ok) {
    int map = ds_map_new();
    ds_map_put(map, Value("id"), Value((double)id), true);
    ds_map_put(map, Value("status"), Value(ok), true);
    int prev = g_async_load;
    g_async_load = map;
    for (Instance* i : std::vector<Instance*>(R->insts)) {
        if (!i->dead && i->active) perform_event(i, i, EV_OTHER, 72);
    }
    g_async_load = prev;
    ds_map_free(map);
}

static Value v_buffer_save_async(Frame&, Value* a, int) {
    Buffer* b = buf_of(a[0]);
    int id = g_async_next++;
    bool ok = false;
    if (b) {
        size_t off = (size_t)std::max(0, inum(a[2]));
        size_t n = std::min((size_t)std::max(0, inum(a[3])), b->data.size() > off ? b->data.size() - off : 0);
        ok = fs::write_save(save_name(a[1].str()), b->data.data() + off, n);
    }
    fire_async(id, ok);
    return Value((double)id);
}

static Value v_buffer_load_async(Frame&, Value* a, int) {
    Buffer* b = buf_of(a[0]);
    int id = g_async_next++;
    std::vector<uint8_t> raw;
    bool ok = b && read_any(a[1].str(), raw);
    if (ok) {
        size_t off = (size_t)std::max(0, inum(a[2]));
        if (b->data.size() < off + raw.size()) b->data.resize(off + raw.size());
        std::memcpy(b->data.data() + off, raw.data(), raw.size());
    }
    fire_async(id, ok);
    return Value((double)id);
}

static Value v_buffer_async_group_end(Frame&, Value*, int) {
    int id = g_async_next++;
    fire_async(id, true);
    return Value((double)id);
}

static Value v_nothing(Frame&, Value*, int) { return Value(0.0); }
static Value v_false(Frame&, Value*, int) { return Value(false); }
static Value v_keyboard_check(Frame&, Value* a, int) { return Value(key_down(inum(a[0]))); }
static Value v_keyboard_check_pressed(Frame&, Value* a, int) { return Value(key_pressed(inum(a[0]))); }
static Value v_keyboard_check_released(Frame&, Value* a, int) { return Value(key_released(inum(a[0]))); }

static Value v_keyboard_clear(Frame&, Value* a, int) {
    key_clear(inum(a[0]));
    return Value(0.0);
}

static Value v_keyboard_key_press(Frame&, Value* a, int) {
    key_press(inum(a[0]));
    return Value(0.0);
}

static Value v_keyboard_key_release(Frame&, Value* a, int) {
    key_release(inum(a[0]));
    return Value(0.0);
}

static Value v_joystick_direction(Frame&, Value*, int) { return Value(101.0); }
static Value v_joystick_pov(Frame&, Value*, int) { return Value(-1.0); }

void add_io(std::vector<Native>& out) {
    static const Native table[] = {
        {"file_text_open_read", v_file_text_open_read},
        {"file_text_open_write", v_file_text_open_write},
        {"file_text_open_append", v_file_text_open_append},
        {"file_text_close", v_file_text_close},
        {"file_text_eof", v_file_text_eof},
        {"file_text_read_string", v_file_text_read_string},
        {"file_text_read_real", v_file_text_read_real},
        {"file_text_readln", v_file_text_readln},
        {"file_text_write_string", v_file_text_write_string},
        {"file_text_write_real", v_file_text_write_real},
        {"file_text_writeln", v_file_text_writeln},
        {"file_exists", v_file_exists},
        {"file_delete", v_file_delete},
        {"file_rename", v_file_rename},
        {"file_copy", v_file_copy},
        {"ini_open", v_ini_open},
        {"ini_open_from_string", v_ini_open_from_string},
        {"ini_close", v_ini_close},
        {"ini_read_string", v_ini_read_string},
        {"ini_read_real", v_ini_read_real},
        {"ini_write_string", v_ini_write_string},
        {"ini_write_real", v_ini_write_real},
        {"ini_section_exists", v_ini_section_exists},
        {"ini_key_exists", v_ini_key_exists},
        {"buffer_create", v_buffer_create},
        {"buffer_delete", v_buffer_delete},
        {"buffer_get_size", v_buffer_get_size},
        {"buffer_seek", v_buffer_seek},
        {"buffer_tell", v_buffer_tell},
        {"buffer_write", v_buffer_write},
        {"buffer_read", v_buffer_read},
        {"buffer_save", v_buffer_save},
        {"buffer_load", v_buffer_load},
        {"buffer_exists", v_buffer_exists},
        {"buffer_copy", v_buffer_copy},
        {"buffer_md5", v_buffer_md5},
        {"buffer_save_async", v_buffer_save_async},
        {"buffer_load_async", v_buffer_load_async},
        {"buffer_async_group_begin", v_nothing},
        {"buffer_async_group_option", v_nothing},
        {"buffer_async_group_end", v_buffer_async_group_end},
        {"keyboard_check", v_keyboard_check},
        {"keyboard_check_direct", v_keyboard_check},
        {"keyboard_check_pressed", v_keyboard_check_pressed},
        {"keyboard_check_released", v_keyboard_check_released},
        {"keyboard_clear", v_keyboard_clear},
        {"keyboard_key_press", v_keyboard_key_press},
        {"keyboard_key_release", v_keyboard_key_release},
        {"joystick_exists", v_false},
        {"joystick_xpos", v_nothing},
        {"joystick_ypos", v_nothing},
        {"joystick_buttons", v_nothing},
        {"joystick_check_button", v_false},
        {"joystick_has_pov", v_false},
        {"joystick_pov", v_joystick_pov},
        {"joystick_direction", v_joystick_direction},
    };
    out.insert(out.end(), std::begin(table), std::end(table));
}

static std::vector<void (*)(std::vector<Native>&)>& groups() {
    static std::vector<void (*)(std::vector<Native>&)> list;
    return list;
}

NativeGroup::NativeGroup(void (*add)(std::vector<Native>& out)) { groups().push_back(add); }

static std::vector<void (*)()>& resets() {
    static std::vector<void (*)()> list;
    return list;
}

ResetHook::ResetHook(void (*reset)()) { resets().push_back(reset); }

void run_reset_hooks() {
    for (auto reset : resets()) reset();
}

void register_natives(std::vector<Native>& out) {
    add_core(out);
    add_world(out);
    add_draw(out);
    add_io(out);
    add_layers(out);
    for (auto add : groups()) add(out);
}

}
