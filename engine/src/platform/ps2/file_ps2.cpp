#include "../platform.h"

#include <fcntl.h>
#include <unistd.h>

#include <algorithm>
#include <cstring>
#include <vector>

namespace plat {

constexpr size_t READ_AHEAD = 32 * 1024;
constexpr size_t PIECE = 128 * 1024;

struct Source {
    std::string path;
    int fd = -1;
    int refs = 0;
    int64_t size = 0;
};

struct File {
    Source* src;
    int64_t pos;
    int64_t buf_at;
    size_t buf_len;
    uint8_t buf[READ_AHEAD];
};

static Mutex* g_lock = nullptr;
static std::vector<Source*> g_sources;

static size_t read_at(Source* s, int64_t at, void* dst, size_t size) {
    if (at < 0 || at >= s->size) return 0;
    size = (size_t)std::min<int64_t>((int64_t)size, s->size - at);
    uint8_t* out = (uint8_t*)dst;
    size_t done = 0;
    while (done < size) {
        size_t piece = std::min(PIECE, size - done);
        int64_t pos = at + (int64_t)done;
        size_t got = 0;
        mutex_lock(g_lock);
        if (lseek(s->fd, (off_t)pos, SEEK_SET) == (off_t)pos) {
            while (got < piece) {
                ssize_t n = read(s->fd, out + done + got, piece - got);
                if (n <= 0) break;
                got += (size_t)n;
            }
        }
        mutex_unlock(g_lock);
        done += got;
        if (got < piece) break;
    }
    return done;
}

static Source* open_source(const std::string& path) {
    for (Source* s : g_sources) {
        if (s->path == path) {
            s->refs++;
            return s;
        }
    }
    int fd = open(path.c_str(), O_RDONLY);
    if (fd < 0) return nullptr;
    off_t end = lseek(fd, 0, SEEK_END);
    if (end < 0) {
        close(fd);
        return nullptr;
    }
    Source* s = new Source();
    s->path = path;
    s->fd = fd;
    s->refs = 1;
    s->size = (int64_t)end;
    g_sources.push_back(s);
    return s;
}

File* file_open(const std::string& path) {
    if (!g_lock) g_lock = mutex_create();
    mutex_lock(g_lock);
    Source* s = open_source(path);
    mutex_unlock(g_lock);
    if (!s) return nullptr;
    File* f = new File;
    f->src = s;
    f->pos = 0;
    f->buf_at = 0;
    f->buf_len = 0;
    return f;
}

size_t file_read(File* f, void* dst, size_t size) {
    uint8_t* out = (uint8_t*)dst;
    size_t done = 0;
    while (done < size) {
        if (f->pos >= f->buf_at && f->pos < f->buf_at + (int64_t)f->buf_len) {
            size_t at = (size_t)(f->pos - f->buf_at);
            size_t n = std::min(f->buf_len - at, size - done);
            std::memcpy(out + done, f->buf + at, n);
            done += n;
            f->pos += (int64_t)n;
            continue;
        }
        size_t want = size - done;
        if (want >= READ_AHEAD) {
            size_t got = read_at(f->src, f->pos, out + done, want);
            if (got == 0) break;
            done += got;
            f->pos += (int64_t)got;
            continue;
        }
        size_t got = read_at(f->src, f->pos, f->buf, READ_AHEAD);
        if (got == 0) break;
        f->buf_at = f->pos;
        f->buf_len = got;
    }
    return done;
}

bool file_seek(File* f, int64_t pos) {
    if (pos < 0) return false;
    f->pos = pos;
    return true;
}

int64_t file_size(File* f) { return f->src->size; }

void file_close(File* f) {
    if (!f) return;
    mutex_lock(g_lock);
    Source* s = f->src;
    if (--s->refs == 0) {
        g_sources.erase(std::remove(g_sources.begin(), g_sources.end(), s), g_sources.end());
        close(s->fd);
        delete s;
    }
    mutex_unlock(g_lock);
    delete f;
}

}
