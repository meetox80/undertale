#pragma once
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace gm {

struct Game;

class StringTable {
public:
    void load_whole(std::vector<uint8_t>&& blob, int64_t base, std::vector<uint32_t>&& offsets);
    void load_paged(Game* g, int64_t base, int64_t len, uint32_t count);
    void clear();
    int count() const { return (int)m_count; }
    std::string at(int index) const;
    std::string ref(uint32_t ptr) const;
    int find(const char* text) const;
    std::vector<int> find_all(const std::vector<std::string>& wants) const;
    void replace(int index, const std::string& text);

private:
    struct Block {
        int64_t at = -1;
        uint32_t used = 0;
        uint8_t data[2048];
    };
    bool read(int64_t at, void* dst, size_t n) const;
    uint32_t u32(int64_t at) const;
    std::string text(int64_t at, uint32_t n) const;

    Game* m_game = nullptr;
    int64_t m_base = 0;
    int64_t m_len = 0;
    uint32_t m_count = 0;
    bool m_paged = false;
    std::vector<uint8_t> m_blob;
    std::vector<uint32_t> m_offsets;
    std::unordered_map<int, std::string> m_override;
    mutable std::vector<Block> m_blocks;
    mutable uint32_t m_clock = 0;
};

}
