#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "../platform.h"

namespace testing {

void parse_args(plat::Options& opt, const std::vector<std::string>& args);
void setup(const plat::Options& opt);
uint32_t buttons(uint64_t frame);
bool touch(uint64_t frame, int& x, int& y);
bool exit_due(uint64_t frame);
bool shot_due(uint64_t frame);
bool room_due(uint64_t frame, std::string& room);
bool call_due(uint64_t frame, std::string& script);
std::string shot_path(const plat::Options& opt, uint64_t frame, const char* ext);

}
