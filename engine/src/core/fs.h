#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace fs {

bool mount(const std::string& root);
bool packed();
bool read(const std::string& rel, std::vector<uint8_t>& out);
bool exists(const std::string& rel);

struct Stream;
Stream* open(const std::string& rel);
size_t read(Stream* s, void* dst, size_t size);
bool seek(Stream* s, int64_t pos);
int64_t size(Stream* s);
int64_t tell(Stream* s);
void close(Stream* s);

struct Blocks {
    static constexpr size_t BLOCK = 4096;
    std::vector<std::string> parts;
    size_t size = 0;
    void append(const char* p, size_t n);
};

std::string save_path(const std::string& rel);
bool read_save(const std::string& rel, std::vector<uint8_t>& out);
bool read_save(const std::string& rel, Blocks& out);
bool write_save(const std::string& rel, const void* data, size_t size);
bool write_save(const std::string& rel, Blocks&& data);
bool save_exists(const std::string& rel);
bool remove_save(const std::string& rel);
bool rename_save(const std::string& from, const std::string& to);
void flush_saves();

}
