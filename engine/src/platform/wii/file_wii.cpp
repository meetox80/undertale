#include "../platform.h"
#include "wii.h"

#include <fat.h>
#include <ogc/usbstorage.h>
#include <sdcard/gcsd.h>
#include <sdcard/wiisd_io.h>

#include <cstdio>
#include <cstdlib>

namespace plat {

constexpr size_t READ_BUFFER = 64 * 1024;

struct File {
    FILE* f;
    char* buf;
};

File* file_open(const std::string& path) {
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return nullptr;
    char* buf = (char*)std::malloc(READ_BUFFER);
    if (buf) std::setvbuf(f, buf, _IOFBF, READ_BUFFER);
    return new File{f, buf};
}

size_t file_read(File* f, void* dst, size_t size) { return std::fread(dst, 1, size, f->f); }

bool file_seek(File* f, int64_t pos) { return pos >= 0 && fseeko(f->f, (off_t)pos, SEEK_SET) == 0; }

int64_t file_size(File* f) {
    off_t at = ftello(f->f);
    if (fseeko(f->f, 0, SEEK_END) != 0) return -1;
    int64_t size = (int64_t)ftello(f->f);
    fseeko(f->f, at, SEEK_SET);
    return size;
}

void file_close(File* f) {
    if (!f) return;
    std::fclose(f->f);
    std::free(f->buf);
    delete f;
}

}

namespace wii {

constexpr unsigned CACHE_PAGES = 16;
constexpr unsigned PAGE_SECTORS = 64;

bool mount_storage() {
    bool sd = fatMount("sd", &__io_wiisd, 0, CACHE_PAGES, PAGE_SECTORS);
    bool usb = fatMount("usb", &__io_usbstorage, 0, CACHE_PAGES, PAGE_SECTORS);
    bool carda = fatMount("carda", &__io_gcsda, 0, CACHE_PAGES, PAGE_SECTORS);
    bool cardb = fatMount("cardb", &__io_gcsdb, 0, CACHE_PAGES, PAGE_SECTORS);
    return sd || usb || carda || cardb;
}

}
