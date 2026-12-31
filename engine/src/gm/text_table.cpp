#include "text_table.h"

#include <algorithm>
#include <cstring>
#include <new>

#include "../core/bytes.h"
#include "data.h"

namespace gm {

static constexpr uint32_t BLOCK = 64;
static constexpr uint32_t MAX_TABLES = 16;
static constexpr size_t CACHE = 32;

struct Cached {
    const TextTable* table = nullptr;
    uint32_t used = 0;
    bool found = false;
    std::string key;
    std::string value;
};

static std::vector<Cached> g_cache;
static uint32_t g_clock = 0;

static uint32_t hash_of(const std::string& s) {
    uint32_t h = 2166136261u;
    for (char c : s) {
        h ^= (uint8_t)c;
        h *= 16777619u;
    }
    return h;
}

static bool read_at(const TextTable& t, uint32_t off, void* dst, size_t n) {
    if (t.held && off >= t.records && off + n <= t.end) {
        std::memcpy(dst, t.held.get() + (off - t.records), n);
        return true;
    }
    return !n || read_range(*t.game, t.base + off, dst, n);
}

static bool read_text(const TextTable& t, uint32_t off, std::string& out, size_t n) {
    out.resize(n);
    return read_at(t, off, &out[0], n);
}

static bool entry_at(const TextTable& t, uint32_t off, std::string& key, std::string* value, const std::string* want) {
    uint8_t head[6];
    if (!read_at(t, off, head, 6)) return false;
    uint32_t klen = (uint32_t)(head[0] | (head[1] << 8));
    if (want && klen != want->size()) return false;
    if (!read_text(t, off + 6, key, klen)) return false;
    if (want && key != *want) return false;
    if (!value) return true;
    if (!read_text(t, off + 6 + klen, *value, bytes::le32(head + 2))) return false;
    for (const auto& s : t.game->text_swaps) {
        if (*value != s.first) continue;
        *value = s.second;
        break;
    }
    return true;
}

bool text_entry(const TextTable& t, int pos, std::string& key, std::string* value) {
    if (pos < 0 || (uint32_t)pos >= t.count) return false;
    uint8_t record[8];
    return read_at(t, t.records + (uint32_t)pos * 8, record, 8) && entry_at(t, bytes::le32(record + 4), key, value, nullptr);
}

static int search(const TextTable& t, const std::string& key, std::string* value) {
    if (!t.count) return -1;
    uint32_t h = hash_of(key);
    size_t block = (size_t)(std::lower_bound(t.index.begin(), t.index.end(), h) - t.index.begin());
    uint32_t pos = (uint32_t)(block ? block - 1 : 0) * BLOCK;
    std::vector<uint8_t> records(BLOCK * 8);
    std::string found;
    while (pos < t.count) {
        uint32_t n = std::min(BLOCK, t.count - pos);
        if (!read_at(t, t.records + pos * 8, records.data(), (size_t)n * 8)) return -1;
        for (uint32_t i = 0; i < n; i++) {
            uint32_t other = bytes::le32(&records[(size_t)i * 8]);
            if (other > h) return -1;
            if (other == h && entry_at(t, bytes::le32(&records[(size_t)i * 8 + 4]), found, value, &key)) return (int)(pos + i);
        }
        pos += n;
    }
    return -1;
}

int text_find(const TextTable& t, const std::string& key) { return search(t, key, nullptr); }

bool text_get(const TextTable& t, const std::string& key, std::string& value) {
    for (Cached& c : g_cache) {
        if (c.table != &t || c.key != key) continue;
        c.used = ++g_clock;
        if (c.found) value = c.value;
        return c.found;
    }
    Cached* slot = nullptr;
    if (g_cache.size() < CACHE) {
        g_cache.emplace_back();
        slot = &g_cache.back();
    } else {
        slot = &*std::min_element(g_cache.begin(), g_cache.end(), [](const Cached& a, const Cached& b) { return a.used < b.used; });
    }
    slot->table = &t;
    slot->key = key;
    slot->used = ++g_clock;
    slot->found = search(t, key, &slot->value) >= 0;
    if (!slot->found) slot->value.clear();
    else value = slot->value;
    return slot->found;
}

void text_hold(TextTable& t) {
#if !defined(__NDS__)
    if (t.held || t.end <= t.records) return;
    size_t n = t.end - t.records;
    std::unique_ptr<uint8_t[]> data(new (std::nothrow) uint8_t[n]);
    if (data && read_at(t, t.records, data.get(), n)) t.held = std::move(data);
#else
    (void)t;
#endif
}

void text_tables_load(Game& g, int64_t base, int64_t len) {
    g.texts.clear();
    std::vector<Cached>().swap(g_cache);
    uint8_t head[8];
    if (len < 8 || !read_range(g, base, head, 8) || bytes::le32(head) != 1) return;
    uint32_t n = std::min(bytes::le32(head + 4), MAX_TABLES);
    g.texts.reserve(n);
    for (uint32_t i = 0; i < n; i++) {
        uint8_t e[24];
        if (!read_range(g, base + 8 + (int64_t)i * 24, e, 24)) return;
        TextTable t;
        t.game = &g;
        t.base = base;
        t.kind = (int)bytes::le32(e);
        t.count = bytes::le32(e + 12);
        t.records = bytes::le32(e + 16);
        t.end = (uint32_t)len;
        uint32_t names[2] = {bytes::le32(e + 4), bytes::le32(e + 8)};
        if (i) g.texts.back().end = names[0];
        for (int k = 0; k < 2; k++) {
            uint8_t size[2];
            if (!read_at(t, names[k], size, 2)) return;
            if (!read_text(t, names[k] + 2, k ? t.var : t.name, (size_t)(size[0] | (size[1] << 8)))) return;
        }
        std::vector<uint8_t> raw((size_t)((t.count + BLOCK - 1) / BLOCK) * 4);
        if (!read_at(t, bytes::le32(e + 20), raw.data(), raw.size())) return;
        t.index.resize(raw.size() / 4);
        for (size_t k = 0; k < t.index.size(); k++) t.index[k] = bytes::le32(&raw[k * 4]);
        g.texts.push_back(std::move(t));
    }
}

}
