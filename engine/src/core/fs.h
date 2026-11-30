#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace fs {

bool mount(const std::string& root);
bool packed();
bool read(const std::string& rel, std::vector<uint8_t>& out);
bool exists(const std::string& rel);
std::vector<std::string> list(const std::string& prefix);

struct Stream;
Stream* open(const std::string& rel);
size_t read(Stream* s, void* dst, size_t size);
bool seek(Stream* s, int64_t pos);
int64_t size(Stream* s);
int64_t tell(Stream* s);
void close(Stream* s);

std::string save_path(const std::string& rel);
bool read_save(const std::string& rel, std::vector<uint8_t>& out);
bool write_save(const std::string& rel, const void* data, size_t size);
bool save_exists(const std::string& rel);
bool remove_save(const std::string& rel);
bool rename_save(const std::string& from, const std::string& to);
void flush_saves();

}
