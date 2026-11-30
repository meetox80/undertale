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

struct SaveFile {
    std::vector<uint8_t> data;
    bool exists = false;
    bool dirty = false;
    uint64_t version = 0;
};

static std::unordered_map<std::string, SaveFile> g_saves;
static plat::Mutex* g_save_lock = nullptr;
static volatile bool g_save_thread = false;
static volatile bool g_save_busy = false;

static bool disk_read(const std::string& rel, std::vector<uint8_t>& out) {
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

static bool disk_write(const std::string& rel, const std::vector<uint8_t>& data) {
    std::string path = save_path(rel);
    std::string tmp = path + ".tmp";
    FILE* f = std::fopen(tmp.c_str(), "wb");
    if (!f) {
        plat::log("save: can't create %s", tmp.c_str());
        return false;
    }
    bool ok = data.empty() || std::fwrite(data.data(), 1, data.size(), f) == data.size();
    ok = (std::fclose(f) == 0) && ok;
    if (!ok) {
        plat::log("save: writing %s failed", tmp.c_str());
        return false;
    }
    std::remove(path.c_str());
    if (std::rename(tmp.c_str(), path.c_str()) != 0) {
        plat::log("save: can't rename %s", tmp.c_str());
        return false;
    }
    return true;
}

static void lock_saves() {
    if (!g_save_lock) g_save_lock = plat::mutex_create();
    plat::mutex_lock(g_save_lock);
}

static void unlock_saves() { plat::mutex_unlock(g_save_lock); }

static SaveFile& cached(const std::string& rel) {
    auto it = g_saves.find(rel);
    if (it != g_saves.end()) return it->second;
    SaveFile& sf = g_saves[rel];
    sf.exists = disk_read(rel, sf.data);
    if (!sf.exists) sf.data.clear();
    return sf;
}

static bool flush_one() {
    std::string rel;
    std::vector<uint8_t> data;
    bool exists = false;
    uint64_t version = 0;
    lock_saves();
    for (auto& kv : g_saves) {
        if (!kv.second.dirty) continue;
        rel = kv.first;
        data = kv.second.data;
        exists = kv.second.exists;
        version = kv.second.version;
        break;
    }
    g_save_busy = !rel.empty();
    unlock_saves();
    if (rel.empty()) return false;
    uint64_t start = plat::time_us();
    bool ok = true;
    if (exists) ok = disk_write(rel, data);
    else std::remove(save_path(rel).c_str());
    plat::log("save: %s %s (%u bytes) in %llu ms", exists ? "wrote" : "removed", rel.c_str(), (unsigned)data.size(),
              (unsigned long long)((plat::time_us() - start) / 1000));
    lock_saves();
    auto it = g_saves.find(rel);
    if (it != g_saves.end() && it->second.version == version && ok) it->second.dirty = false;
    g_save_busy = false;
    unlock_saves();
    return ok;
}

static void save_worker() {
    for (;;) {
        while (flush_one()) {
        }
        plat::sleep_ms(15);
    }
}

static void mark_dirty(SaveFile& sf) {
    sf.dirty = true;
    sf.version++;
    if (!g_save_thread) g_save_thread = plat::start_thread(save_worker);
}

void flush_saves() {
    if (!g_save_thread) {
        while (flush_one()) {
        }
        return;
    }
    for (int i = 0; i < 1000; i++) {
        lock_saves();
        bool pending = g_save_busy;
        for (auto& kv : g_saves) pending = pending || kv.second.dirty;
        unlock_saves();
        if (!pending) return;
        plat::sleep_ms(5);
    }
}

bool read_save(const std::string& rel, std::vector<uint8_t>& out) {
    lock_saves();
    SaveFile& sf = cached(rel);
    bool ok = sf.exists;
    if (ok) out = sf.data;
    unlock_saves();
    return ok;
}

bool write_save(const std::string& rel, const void* data, size_t size) {
    lock_saves();
    SaveFile& sf = g_saves[rel];
    sf.data.assign((const uint8_t*)data, (const uint8_t*)data + size);
    sf.exists = true;
    mark_dirty(sf);
    unlock_saves();
    if (!g_save_thread) flush_saves();
    return true;
}

bool save_exists(const std::string& rel) {
    lock_saves();
    bool ok = cached(rel).exists;
    unlock_saves();
    return ok;
}

bool remove_save(const std::string& rel) {
    lock_saves();
    SaveFile& sf = cached(rel);
    bool had = sf.exists;
    if (had) {
        sf.exists = false;
        sf.data.clear();
        mark_dirty(sf);
    }
    unlock_saves();
    if (had && !g_save_thread) flush_saves();
    return had;
}

bool rename_save(const std::string& from, const std::string& to) {
    lock_saves();
    SaveFile& src = cached(from);
    if (!src.exists) {
        unlock_saves();
        return false;
    }
    std::vector<uint8_t> data = src.data;
    src.exists = false;
    src.data.clear();
    mark_dirty(src);
    SaveFile& dst = g_saves[to];
    dst.data = std::move(data);
    dst.exists = true;
    mark_dirty(dst);
    unlock_saves();
    if (!g_save_thread) flush_saves();
    return true;
}

}
