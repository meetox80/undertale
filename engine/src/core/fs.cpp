#include "fs.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string_view>
#include <unordered_map>

#include "bytes.h"
#include "../platform/platform.h"

namespace fs {

struct Entry {
    int64_t offset;
    int64_t size;
    uint32_t name;
    uint32_t len;
};

struct Stream {
    plat::File* f = nullptr;
    int64_t base = 0;
    int64_t size = 0;
    int64_t pos = 0;
};

static std::string g_root;
static bool g_packed = false;
static std::vector<Entry> g_entries;
static std::vector<char> g_entry_names;

static std::string_view entry_name(const Entry& e) { return {g_entry_names.data() + e.name, e.len}; }

static const Entry* find_entry(const std::string& rel) {
    auto it = std::lower_bound(g_entries.begin(), g_entries.end(), std::string_view(rel), [](const Entry& e, std::string_view n) { return entry_name(e) < n; });
    if (it == g_entries.end() || entry_name(*it) != rel) return nullptr;
    return &*it;
}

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
    size_t at = 0, total = 0;
    uint32_t n = 0;
    for (; n < count && at + 18 <= raw.size(); n++) {
        uint16_t len = (uint16_t)(raw[at + 16] | (raw[at + 17] << 8));
        at += 18;
        if (at + len > raw.size()) return false;
        at += len;
        total += len;
    }
    g_entries.reserve(n);
    g_entry_names.reserve(total);
    at = 0;
    for (uint32_t i = 0; i < n; i++) {
        Entry e;
        e.offset = (int64_t)bytes::le64(&raw[at]);
        e.size = (int64_t)bytes::le64(&raw[at + 8]);
        e.len = (uint32_t)(raw[at + 16] | (raw[at + 17] << 8));
        e.name = (uint32_t)g_entry_names.size();
        at += 18;
        g_entry_names.insert(g_entry_names.end(), raw.begin() + (ptrdiff_t)at, raw.begin() + (ptrdiff_t)(at + e.len));
        at += e.len;
        g_entries.push_back(e);
    }
    std::sort(g_entries.begin(), g_entries.end(), [](const Entry& a, const Entry& b) { return entry_name(a) < entry_name(b); });
    return true;
}

bool mount(const std::string& root) {
    g_root = root;
    std::vector<Entry>().swap(g_entries);
    std::vector<char>().swap(g_entry_names);
    g_packed = load_pack(root);
    return true;
}

bool packed() { return g_packed; }

static std::string disk_path(const std::string& rel) { return g_root + "/" + rel; }

Stream* open(const std::string& rel) {
    if (g_packed) {
        const Entry* e = find_entry(rel);
        if (!e) return nullptr;
        plat::File* f = plat::file_open(g_root);
        if (!f) return nullptr;
        Stream* s = new Stream();
        s->f = f;
        s->base = e->offset;
        s->size = e->size;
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
    if (g_packed) return find_entry(rel) != nullptr;
    plat::File* f = plat::file_open(disk_path(rel));
    if (!f) return false;
    plat::file_close(f);
    return true;
}

std::string save_path(const std::string& rel) { return plat::save_root() + "/" + rel; }

void Blocks::append(const char* p, size_t n) {
    size += n;
    while (n) {
        if (parts.empty() || parts.back().size() >= BLOCK) {
            parts.emplace_back();
            parts.back().reserve(BLOCK);
        }
        std::string& b = parts.back();
        size_t take = std::min(n, BLOCK - b.size());
        b.append(p, take);
        p += take;
        n -= take;
    }
}

struct SaveFile {
    std::shared_ptr<const Blocks> data;
    bool exists = false;
    bool dirty = false;
    uint64_t version = 0;
};

static std::unordered_map<std::string, SaveFile> g_saves;
static plat::Mutex* g_save_lock = nullptr;
static volatile bool g_save_thread = false;
static volatile bool g_save_busy = false;

static bool disk_read(const std::string& rel, Blocks& out) {
    FILE* f = std::fopen(save_path(rel).c_str(), "rb");
    if (!f) return false;
    std::setvbuf(f, nullptr, _IONBF, 0);
    std::fseek(f, 0, SEEK_END);
    long size = std::ftell(f);
    std::fseek(f, 0, SEEK_SET);
    if (size < 0) {
        std::fclose(f);
        return false;
    }
    out = Blocks();
    out.parts.reserve(((size_t)size + Blocks::BLOCK - 1) / Blocks::BLOCK);
    size_t left = (size_t)size;
    bool ok = true;
    while (ok && left) {
        size_t n = std::min(left, Blocks::BLOCK);
        out.parts.emplace_back(n, '\0');
        ok = std::fread(&out.parts.back()[0], 1, n, f) == n;
        out.size += n;
        left -= n;
    }
    std::fclose(f);
    return ok;
}

static bool write_blocks(const std::string& path, const Blocks& data) {
    FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) {
        plat::log("save: can't create %s", path.c_str());
        return false;
    }
    std::setvbuf(f, nullptr, _IONBF, 0);
    bool ok = true;
    for (const std::string& p : data.parts) ok = ok && std::fwrite(p.data(), 1, p.size(), f) == p.size();
    ok = (std::fclose(f) == 0) && ok;
    if (!ok) plat::log("save: writing %s failed", path.c_str());
    return ok;
}

static bool disk_write(const std::string& rel, const Blocks& data) {
    std::string path = save_path(rel);
#if defined(__PS2__)
    return write_blocks(path, data);
#else
    std::string tmp = path + ".tmp";
    if (!write_blocks(tmp, data)) return false;
    std::remove(path.c_str());
    if (std::rename(tmp.c_str(), path.c_str()) != 0) {
        plat::log("save: can't rename %s", tmp.c_str());
        return false;
    }
    return true;
#endif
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
    auto data = std::make_shared<Blocks>();
    sf.exists = disk_read(rel, *data);
    if (sf.exists) sf.data = std::move(data);
    return sf;
}

static bool flush_one() {
    std::string rel;
    std::shared_ptr<const Blocks> data;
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
    if (exists && data) ok = disk_write(rel, *data);
    else std::remove(save_path(rel).c_str());
    plat::log("save: %s %s (%u bytes) in %llu ms", exists ? "wrote" : "removed", rel.c_str(), (unsigned)(data ? data->size : 0),
              (unsigned long long)((plat::time_us() - start) / 1000));
    lock_saves();
    data.reset();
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
    bool ok = sf.exists && sf.data;
    if (ok) {
        out.clear();
        out.reserve(sf.data->size);
        for (const std::string& p : sf.data->parts) out.insert(out.end(), p.begin(), p.end());
    }
    unlock_saves();
    return ok;
}

bool read_save(const std::string& rel, Blocks& out) {
    lock_saves();
    SaveFile& sf = cached(rel);
    bool ok = sf.exists && sf.data;
    if (ok) out = *sf.data;
    unlock_saves();
    return ok;
}

bool write_save(const std::string& rel, const void* data, size_t size) {
    Blocks b;
    b.append((const char*)data, size);
    return write_save(rel, std::move(b));
}

bool write_save(const std::string& rel, Blocks&& data) {
    if (!data.parts.empty()) data.parts.back().shrink_to_fit();
    std::shared_ptr<const Blocks> fresh = std::make_shared<const Blocks>(std::move(data));
    lock_saves();
    SaveFile& sf = g_saves[rel];
    sf.data = std::move(fresh);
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
        sf.data.reset();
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
    std::shared_ptr<const Blocks> data = std::move(src.data);
    src.exists = false;
    src.data.reset();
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
