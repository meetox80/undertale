#include "fs.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <unordered_map>

#include "bytes.h"
#include "../platform/platform.h"

namespace fs {

struct Entry {
    int64_t offset;
    int64_t size;
};

struct Stream {
    plat::File* f = nullptr;
    int64_t base = 0;
    int64_t size = 0;
    int64_t pos = 0;
};

static std::string g_root;
static bool g_packed = false;
static std::unordered_map<std::string, Entry> g_entries;
static std::vector<std::string> g_names;

static bool load_pack(const std::string& path) {
    plat::File* f = plat::file_open(path);
    if (!f) return false;
    uint8_t h[16];
    if (plat::file_read(f, h, 16) != 16 || std::memcmp(h, "UPAK", 4) != 0) {
        plat::file_close(f);
        return false;
    }
    uint32_t count = bytes::le32(h + 4);
    int64_t dir = (int64_t)bytes::le64(h + 8);
    std::vector<uint8_t> raw;
    int64_t end = plat::file_size(f);
    if (dir <= 0 || dir > end) {
        plat::file_close(f);
        return false;
    }
    raw.resize((size_t)(end - dir));
    plat::file_seek(f, dir);
    bool ok = plat::file_read(f, raw.data(), raw.size()) == raw.size();
    plat::file_close(f);
    if (!ok) return false;
    size_t at = 0;
    for (uint32_t i = 0; i < count && at + 18 <= raw.size(); i++) {
        int64_t off = (int64_t)bytes::le64(&raw[at]);
        int64_t size = (int64_t)bytes::le64(&raw[at + 8]);
        uint16_t len = (uint16_t)(raw[at + 16] | (raw[at + 17] << 8));
        at += 18;
        if (at + len > raw.size()) return false;
        std::string name((const char*)&raw[at], len);
        at += len;
        g_entries[name] = {off, size};
        g_names.push_back(name);
    }
    return true;
}

bool mount(const std::string& root) {
    g_root = root;
    g_entries.clear();
    g_names.clear();
    g_packed = load_pack(root);
    return true;
}

bool packed() { return g_packed; }

static std::string disk_path(const std::string& rel) { return g_root + "/" + rel; }

Stream* open(const std::string& rel) {
    if (g_packed) {
        auto it = g_entries.find(rel);
        if (it == g_entries.end()) return nullptr;
        plat::File* f = plat::file_open(g_root);
        if (!f) return nullptr;
        Stream* s = new Stream();
        s->f = f;
        s->base = it->second.offset;
        s->size = it->second.size;
        plat::file_seek(f, s->base);
        return s;
    }
    plat::File* f = plat::file_open(disk_path(rel));
    if (!f) return nullptr;
    Stream* s = new Stream();
    s->f = f;
    s->size = plat::file_size(f);
    return s;
}

size_t read(Stream* s, void* dst, size_t size) {
    if (s->pos >= s->size) return 0;
    size = (size_t)std::min<int64_t>((int64_t)size, s->size - s->pos);
    size_t got = plat::file_read(s->f, dst, size);
    s->pos += (int64_t)got;
    return got;
}

bool seek(Stream* s, int64_t pos) {
    if (pos < 0 || pos > s->size) return false;
    if (!plat::file_seek(s->f, s->base + pos)) return false;
    s->pos = pos;
    return true;
}

int64_t size(Stream* s) { return s->size; }
int64_t tell(Stream* s) { return s->pos; }

void close(Stream* s) {
    if (!s) return;
    plat::file_close(s->f);
    delete s;
}

bool read(const std::string& rel, std::vector<uint8_t>& out) {
    Stream* s = open(rel);
    if (!s) return false;
    out.resize((size_t)s->size);
    bool ok = read(s, out.data(), out.size()) == out.size();
    close(s);
    return ok;
}

bool exists(const std::string& rel) {
    if (g_packed) return g_entries.count(rel) != 0;
    plat::File* f = plat::file_open(disk_path(rel));
    if (!f) return false;
    plat::file_close(f);
    return true;
}

std::vector<std::string> list(const std::string& prefix) {
    std::vector<std::string> out;
    for (const std::string& n : g_names) {
        if (n.compare(0, prefix.size(), prefix) == 0) out.push_back(n);
    }
    return out;
}

std::string save_path(const std::string& rel) { return plat::save_root() + "/" + rel; }

bool read_save(const std::string& rel, std::vector<uint8_t>& out) {
    FILE* f = std::fopen(save_path(rel).c_str(), "rb");
    if (!f) return false;
    std::fseek(f, 0, SEEK_END);
    long size = std::ftell(f);
    std::fseek(f, 0, SEEK_SET);
    if (size < 0) {
        std::fclose(f);
        return false;
    }
    out.resize((size_t)size);
    size_t got = size ? std::fread(out.data(), 1, (size_t)size, f) : 0;
    std::fclose(f);
    return got == (size_t)size;
}

bool write_save(const std::string& rel, const void* data, size_t size) {
    std::string path = save_path(rel);
    std::string tmp = path + ".tmp";
    FILE* f = std::fopen(tmp.c_str(), "wb");
    if (!f) return false;
    bool ok = std::fwrite(data, 1, size, f) == size;
    ok = (std::fclose(f) == 0) && ok;
    if (!ok) return false;
    std::remove(path.c_str());
    return std::rename(tmp.c_str(), path.c_str()) == 0;
}

bool save_exists(const std::string& rel) {
    FILE* f = std::fopen(save_path(rel).c_str(), "rb");
    if (!f) return false;
    std::fclose(f);
    return true;
}

bool remove_save(const std::string& rel) { return std::remove(save_path(rel).c_str()) == 0; }

bool rename_save(const std::string& from, const std::string& to) {
    std::remove(save_path(to).c_str());
    return std::rename(save_path(from).c_str(), save_path(to).c_str()) == 0;
}

}
