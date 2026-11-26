#pragma once
#include <string>
#include <vector>

#include "runtime.h"

namespace gm {

struct NativeGroup {
    explicit NativeGroup(void (*add)(std::vector<Native>& out));
};

struct ResetHook {
    explicit ResetHook(void (*reset)());
};

void run_reset_hooks();

void add_core(std::vector<Native>& out);
void add_world(std::vector<Native>& out);
void add_draw(std::vector<Native>& out);
void add_io(std::vector<Native>& out);

inline double num(const Value& v) { return v.num(); }
inline int inum(const Value& v) { return (int)v.num(); }
inline uint32_t col(const Value& v) { return (uint32_t)v.integer() & 0xFFFFFF; }

std::string utf8(uint32_t cp);
size_t utf8_len(const std::string& s);
size_t utf8_offset(const std::string& s, size_t chars);

int ds_map_new();
bool ds_map_valid(int id);
Value ds_map_get(int id, const Value& key);
void ds_map_put(int id, const Value& key, const Value& v, bool replace);
void ds_map_remove(int id, const Value& key);
void ds_map_free(int id);
int ds_list_new();
void ds_list_push(int id, const Value& v);
std::string json_write(int map);
int json_read(const std::string& s);

}
