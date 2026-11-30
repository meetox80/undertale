#include "../crumb.h"
#include "../platform.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdint>
#include <cstring>

namespace plat {

#if defined(PSP)
static constexpr size_t BLOCK = 16 * 1024;
#else
static constexpr size_t BLOCK = 16 * 1024;
#endif
static constexpr int SLOTS = 4;

struct Block {
    uint8_t* data = nullptr;
    int64_t at = -1;
    size_t len = 0;
    uint32_t used = 0;
};

struct File {
    FILE* f;
    int64_t pos = 0;
    int64_t phys = -1;
    int64_t size = -1;
    uint32_t clock = 0;
    Block blocks[SLOTS];
};

static bool seek_to(FILE* f, int64_t pos, int whence) {
#if defined(_WIN32)
    return _fseeki64(f, pos, whence) == 0;
#elif defined(PSP)
    return std::fseek(f, (long)pos, whence) == 0;
#else
    return fseeko(f, (off_t)pos, whence) == 0;
#endif
}

static int64_t tell(FILE* f) {
#if defined(_WIN32)
    return _ftelli64(f);
#elif defined(PSP)
    return std::ftell(f);
#else
    return (int64_t)ftello(f);
#endif
}

static bool place(File* f, int64_t at) {
    if (f->phys == at) return true;
    errno = 0;
    if (!seek_to(f->f, at, SEEK_SET)) {
        plat::log("file: seek to %lld failed: %s", (long long)at, errno ? std::strerror(errno) : "no errno");
        f->phys = -1;
        return false;
    }
    f->phys = at;
    return true;
}

static size_t raw_read(File* f, int64_t at, void* dst, size_t size) {
    if (!place(f, at)) return 0;
    errno = 0;
    size_t got = std::fread(dst, 1, size, f->f);
    f->phys = at + (int64_t)got;
    if (got != size && std::ferror(f->f)) {
        plat::log("file: read of %u bytes at %lld failed after %u: %s", (unsigned)size, (long long)at, (unsigned)got, errno ? std::strerror(errno) : "no errno");
        std::clearerr(f->f);
        f->phys = -1;
    } else if (got != size) {
        std::clearerr(f->f);
    }
    return got;
}

File* file_open(const std::string& path) {
    crumb::Io io;
    FILE* fp = std::fopen(path.c_str(), "rb");
    if (!fp) {
        plat::log("file: can't open %s: %s", path.c_str(), std::strerror(errno));
        return nullptr;
    }
    std::setvbuf(fp, nullptr, _IONBF, 0);
    File* f = new File();
    f->f = fp;
    if (seek_to(fp, 0, SEEK_END)) f->size = tell(fp);
    return f;
}

static Block* find_block(File* f, int64_t at) {
    for (Block& b : f->blocks) {
        if (b.len && at >= b.at && at < b.at + (int64_t)b.len) return &b;
    }
    return nullptr;
}

static Block* load_block(File* f, int64_t at) {
    int64_t start = at - at % (int64_t)BLOCK;
    Block* victim = &f->blocks[0];
    for (Block& b : f->blocks) {
        if (!b.data) {
            victim = &b;
            break;
        }
        if (b.used < victim->used) victim = &b;
    }
    if (!victim->data) victim->data = new uint8_t[BLOCK];
    victim->len = 0;
    size_t got = raw_read(f, start, victim->data, BLOCK);
    if (got <= (size_t)(at - start)) return nullptr;
    victim->at = start;
    victim->len = got;
    return victim;
}

size_t file_read(File* f, void* dst, size_t size) {
    crumb::Io io;
    uint8_t* out = (uint8_t*)dst;
    size_t done = 0;
    while (done < size) {
        int64_t at = f->pos;
        size_t left = size - done;
        Block* b = find_block(f, at);
        if (!b && left >= BLOCK) {
            size_t got = raw_read(f, at, out + done, left);
            done += got;
            f->pos += (int64_t)got;
            break;
        }
        if (!b) b = load_block(f, at);
        if (!b) break;
        b->used = ++f->clock;
        size_t off = (size_t)(at - b->at);
        size_t n = std::min(left, b->len - off);
        std::memcpy(out + done, b->data + off, n);
        done += n;
        f->pos += (int64_t)n;
    }
    if (done != size) {
        plat::log("file: short read, %u of %u bytes at %lld of %lld", (unsigned)done, (unsigned)size, (long long)(f->pos), (long long)f->size);
    }
    return done;
}

bool file_seek(File* f, int64_t pos) {
    if (pos < 0) return false;
    f->pos = pos;
    return true;
}

int64_t file_size(File* f) { return f->size; }

void file_close(File* f) {
    if (!f) return;
    std::fclose(f->f);
    for (Block& b : f->blocks) delete[] b.data;
    delete f;
}

}
