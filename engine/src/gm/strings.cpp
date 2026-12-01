#include "strings.h"

#include <algorithm>
#include <cstring>

#include "../core/bytes.h"
#include "data.h"

namespace gm {

constexpr int BLOCKS = 32;

void StringTable::load_whole(std::vector<uint8_t>&& blob, int64_t base, std::vector<uint32_t>&& offsets) {
    clear();
    m_blob = std::move(blob);
    m_base = base;
    m_len = (int64_t)m_blob.size();
    m_offsets = std::move(offsets);
    m_count = (uint32_t)m_offsets.size();
}

void StringTable::load_paged(Game* g, int64_t base, int64_t len, uint32_t count) {
    clear();
    m_game = g;
    m_base = base;
    m_len = len;
    m_count = count;
    m_paged = true;
}

void StringTable::clear() {
    m_game = nullptr;
    m_base = m_len = 0;
    m_count = 0;
    m_paged = false;
    std::vector<uint8_t>().swap(m_blob);
    std::vector<uint32_t>().swap(m_offsets);
    m_override.clear();
    std::vector<Block>().swap(m_blocks);
}

bool StringTable::read(int64_t at, void* dst, size_t n) const {
    if (at < 0 || at + (int64_t)n > m_len) return false;
    if (!m_paged) {
        std::memcpy(dst, &m_blob[(size_t)at], n);
        return true;
    }
    if (m_blocks.empty()) m_blocks.resize(BLOCKS);
    uint8_t* out = (uint8_t*)dst;
    while (n > 0) {
        int64_t page = at & ~(int64_t)(sizeof(Block::data) - 1);
        Block* hit = nullptr;
        Block* victim = &m_blocks[0];
        for (Block& b : m_blocks) {
            if (b.at == page) {
                hit = &b;
                break;
            }
            if (b.used < victim->used) victim = &b;
        }
        if (!hit) {
            size_t want = (size_t)std::min<int64_t>((int64_t)sizeof(Block::data), m_len - page);
            if (!read_range(*m_game, m_base + page, victim->data, want)) return false;
            victim->at = page;
            hit = victim;
        }
        hit->used = ++m_clock;
        size_t off = (size_t)(at - page);
        size_t take = std::min(n, sizeof(Block::data) - off);
        std::memcpy(out, hit->data + off, take);
        out += take;
        at += (int64_t)take;
        n -= take;
    }
    return true;
}

uint32_t StringTable::u32(int64_t at) const {
    uint8_t b[4];
    return read(at, b, 4) ? bytes::le32(b) : 0;
}

std::string StringTable::text(int64_t at, uint32_t n) const {
    if (at < 0 || at + (int64_t)n > m_len) return std::string();
    std::string s(n, '\0');
    if (n && !read(at, &s[0], n)) return std::string();
    return s;
}

std::string StringTable::at(int index) const {
    if (index < 0 || (uint32_t)index >= m_count) return std::string();
    if (!m_override.empty()) {
        auto it = m_override.find(index);
        if (it != m_override.end()) return it->second;
    }
    int64_t off = m_paged ? (int64_t)u32(4 + (int64_t)index * 4) - m_base : (int64_t)m_offsets[(size_t)index];
    return text(off + 4, u32(off));
}

std::string StringTable::ref(uint32_t ptr) const {
    int64_t at = (int64_t)ptr - m_base;
    if (!ptr || at < 4 || at > m_len) return std::string();
    return text(at, u32(at - 4));
}

int StringTable::find(const char* want) const {
    size_t n = std::strlen(want);
    for (uint32_t i = 0; i < m_count; i++) {
        int64_t off = m_paged ? (int64_t)u32(4 + (int64_t)i * 4) - m_base : (int64_t)m_offsets[i];
        if (u32(off) != n) continue;
        if (text(off + 4, (uint32_t)n) == want) return (int)i;
    }
    return -1;
}

std::vector<int> StringTable::find_all(const std::vector<std::string>& wants) const {
    std::vector<int> out(wants.size(), -1);
    if (!m_paged) {
        for (size_t i = 0; i < wants.size(); i++) out[i] = find(wants[i].c_str());
        return out;
    }
    constexpr uint32_t BATCH = 512;
    std::vector<uint8_t> offsets(BATCH * 4);
    std::string got;
    size_t left = wants.size();
    for (uint32_t first = 0; first < m_count && left > 0; first += BATCH) {
        uint32_t n = std::min(BATCH, m_count - first);
        if (!read(4 + (int64_t)first * 4, offsets.data(), (size_t)n * 4)) break;
        for (uint32_t i = 0; i < n && left > 0; i++) {
            int64_t off = (int64_t)bytes::le32(&offsets[(size_t)i * 4]) - m_base;
            uint32_t len = u32(off);
            for (size_t w = 0; w < wants.size(); w++) {
                if (out[w] >= 0 || wants[w].size() != len) continue;
                got = text(off + 4, len);
                if (got != wants[w]) continue;
                out[w] = (int)(first + i);
                left--;
            }
        }
    }
    return out;
}

void StringTable::replace(int index, const std::string& s) {
    if (index < 0 || (uint32_t)index >= m_count) return;
    m_override[index] = s;
}

}
