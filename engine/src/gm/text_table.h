#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace gm {

struct Game;

struct TextTable {
    Game* game = nullptr;
    int kind = 0;
    std::string name;
    std::string var;
    uint32_t count = 0;
    int64_t base = 0;
    uint32_t records = 0;
    std::vector<uint32_t> index;
};

struct TextHook {
    int code;
    int table;
};

void text_tables_load(Game& g, int64_t base, int64_t len);
int text_find(const TextTable& t, const std::string& key);
bool text_entry(const TextTable& t, int pos, std::string& key, std::string* value);
bool text_get(const TextTable& t, const std::string& key, std::string& value);

}
