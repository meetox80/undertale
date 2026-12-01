#include "../crumb.h"
#include "../platform.h"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include <calico.h>
#include <malloc.h>

namespace plat {

constexpr int HANDLES = 8;
constexpr int64_t NEAR = 2 << 20;
constexpr size_t BLOCK = 4096;
constexpr int64_t KEEP_OPEN = 16 << 20;

struct Handle {
    FILE* f = nullptr;
    int64_t pos = -1;
    uint32_t used = 0;
};

struct Direct;

struct Pool {
    std::string path;
    Direct* direct = nullptr;
    ::Mutex lock = {};
    int refs = 0;
    int64_t size = -1;
    uint32_t clock = 0;
    Handle h[HANDLES];
};

struct File {
    Pool* pool;
    int64_t pos = 0;
    int64_t block_at = -1;
    size_t block_len = 0;
    uint8_t block[BLOCK];
};


namespace {

struct Extent {
    uint32_t first;
    uint32_t count;
    uint32_t sector;
};

struct Volume {
    BlkDevice dev;
    uint32_t fat_start = 0;
    uint32_t data_start = 0;
    uint32_t root_start = 0;
    uint32_t root_sectors = 0;
    uint32_t root_cluster = 0;
    uint32_t spc = 0;
    bool fat32 = false;
    uint8_t* sector = nullptr;
    uint32_t cached = 0xFFFFFFFFu;
};

uint16_t le16(const uint8_t* p) { return (uint16_t)(p[0] | (p[1] << 8)); }
uint32_t le32(const uint8_t* p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }

bool read_sector(Volume& v, uint32_t lba) {
    if (v.cached == lba) return true;
    if (!blkDevReadSectors(v.dev, v.sector, lba, 1)) {
        v.cached = 0xFFFFFFFFu;
        return false;
    }
    v.cached = lba;
    return true;
}

bool mount(Volume& v) {
    v.sector = (uint8_t*)memalign(32, 512);
    if (!v.sector || !read_sector(v, 0)) return false;
    uint32_t vol = 0;
    auto bpb_ok = [&](const uint8_t* b) { return le16(b + 11) == 512 && b[13] && le16(b + 14) && b[16]; };
    if (!bpb_ok(v.sector)) {
        if (v.sector[510] != 0x55 || v.sector[511] != 0xAA) return false;
        vol = le32(v.sector + 0x1BE + 8);
        if (!read_sector(v, vol) || !bpb_ok(v.sector)) return false;
    }
    const uint8_t* b = v.sector;
    uint32_t rsv = le16(b + 14), nfats = b[16], rootent = le16(b + 17);
    uint32_t total = le16(b + 19) ? le16(b + 19) : le32(b + 32);
    uint32_t fatsz = le16(b + 22) ? le16(b + 22) : le32(b + 36);
    v.spc = b[13];
    v.root_sectors = (rootent * 32 + 511) / 512;
    v.fat_start = vol + rsv;
    v.root_start = v.fat_start + nfats * fatsz;
    v.data_start = v.root_start + v.root_sectors;
    uint32_t clusters = (total - (rsv + nfats * fatsz + v.root_sectors)) / v.spc;
    if (clusters < 4085) return false;
    v.fat32 = clusters >= 65525;
    v.root_cluster = v.fat32 ? le32(b + 44) : 0;
    return true;
}

uint32_t next_cluster(Volume& v, uint32_t c) {
    uint32_t off = v.fat32 ? c * 4 : c * 2;
    if (!read_sector(v, v.fat_start + off / 512)) return 0;
    uint32_t n = v.fat32 ? le32(v.sector + off % 512) & 0x0FFFFFFFu : le16(v.sector + off % 512);
    if (v.fat32 ? n >= 0x0FFFFFF8u : n >= 0xFFF8u) return 0;
    return n >= 2 ? n : 0;
}

uint32_t cluster_lba(const Volume& v, uint32_t c) { return v.data_start + (c - 2) * v.spc; }

bool same_name(const std::string& a, const std::string& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); i++) {
        if (std::tolower((unsigned char)a[i]) != std::tolower((unsigned char)b[i])) return false;
    }
    return true;
}

bool find_entry(Volume& v, uint32_t dir, const std::string& want, uint32_t& cluster, uint32_t& size) {
    std::string lfn;
    uint32_t c = dir;
    uint32_t fixed = 0;
    for (;;) {
        uint32_t lba, count;
        if (!v.fat32 && dir == 0) {
            if (fixed >= v.root_sectors) return false;
            lba = v.root_start + fixed;
            count = 1;
            fixed++;
        } else {
            if (!c) return false;
            lba = cluster_lba(v, c);
            count = v.spc;
        }
        for (uint32_t s = 0; s < count; s++) {
            if (!read_sector(v, lba + s)) return false;
            uint8_t sec[512];
            std::memcpy(sec, v.sector, 512);
            for (int e = 0; e < 16; e++) {
                const uint8_t* d = sec + e * 32;
                if (d[0] == 0) return false;
                if (d[0] == 0xE5) {
                    lfn.clear();
                    continue;
                }
                if (d[11] == 0x0F) {
                    static const int at[13] = {1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30};
                    std::string part;
                    for (int k = 0; k < 13; k++) {
                        uint16_t ch = le16(d + at[k]);
                        if (ch == 0 || ch == 0xFFFF) break;
                        part += ch < 128 ? (char)ch : '?';
                    }
                    lfn = (d[0] & 0x40) ? part : part + lfn;
                    continue;
                }
                std::string name = lfn;
                lfn.clear();
                if (name.empty()) {
                    std::string base((const char*)d, 8), ext((const char*)d + 8, 3);
                    while (!base.empty() && base.back() == ' ') base.pop_back();
                    while (!ext.empty() && ext.back() == ' ') ext.pop_back();
                    name = ext.empty() ? base : base + "." + ext;
                }
                if (same_name(name, want)) {
                    cluster = ((uint32_t)le16(d + 20) << 16) | le16(d + 26);
                    if (!v.fat32) cluster &= 0xFFFF;
                    size = le32(d + 28);
                    return true;
                }
            }
        }
        if (!v.fat32 && dir == 0) continue;
        c = next_cluster(v, c);
    }
}

}

struct Direct {
    Volume vol;
    std::vector<Extent> extents;
    uint32_t cluster_bytes = 0;
    uint8_t* bounce = nullptr;
};

static Direct* map_file(const std::string& path) {
    size_t colon = path.find(":/");
    if (colon == std::string::npos) return nullptr;
    std::string drive = path.substr(0, colon);
    BlkDevice dev;
    if (drive == "fat") dev = BlkDevice_Dldi;
    else if (drive == "sd") dev = BlkDevice_TwlSdCard;
    else return nullptr;
    Direct* d = new Direct();
    d->vol.dev = dev;
    bool ok = mount(d->vol);
    uint32_t cluster = d->vol.fat32 ? d->vol.root_cluster : 0, size = 0;
    size_t at = colon + 2;
    while (ok && at < path.size()) {
        size_t slash = path.find('/', at);
        std::string part = path.substr(at, slash == std::string::npos ? std::string::npos : slash - at);
        at = slash == std::string::npos ? path.size() : slash + 1;
        if (part.empty()) continue;
        ok = find_entry(d->vol, cluster, part, cluster, size);
    }
    d->cluster_bytes = d->vol.spc * 512;
    uint32_t index = 0;
    while (ok && cluster >= 2 && (uint64_t)index * d->cluster_bytes < size) {
        uint32_t lba = cluster_lba(d->vol, cluster);
        if (!d->extents.empty() && d->extents.back().sector + d->extents.back().count * d->vol.spc == lba) d->extents.back().count++;
        else d->extents.push_back({index, 1, lba});
        index++;
        cluster = next_cluster(d->vol, cluster);
    }
    d->bounce = (uint8_t*)memalign(32, 4096);
    if (!ok || d->extents.empty() || !d->bounce || (uint64_t)index * d->cluster_bytes < size) {
        free(d->vol.sector);
        free(d->bounce);
        delete d;
        return nullptr;
    }
    std::vector<Extent>(d->extents).swap(d->extents);
    plat::log("file: %s mapped for direct reads, %u extents", path.c_str(), (unsigned)d->extents.size());
    return d;
}

static bool direct_sector(Direct* d, uint32_t file_sector, uint32_t& lba, uint32_t& run) {
    uint32_t cluster = file_sector / d->vol.spc;
    size_t lo = 0, hi = d->extents.size();
    while (hi - lo > 1) {
        size_t mid = (lo + hi) / 2;
        if (d->extents[mid].first <= cluster) lo = mid;
        else hi = mid;
    }
    const Extent& e = d->extents[lo];
    if (cluster < e.first || cluster >= e.first + e.count) return false;
    uint32_t within = file_sector - e.first * d->vol.spc;
    lba = e.sector + within;
    run = e.count * d->vol.spc - within;
    return true;
}

static size_t direct_read(Direct* d, int64_t at, void* dst, size_t size) {
    uint8_t* out = (uint8_t*)dst;
    size_t done = 0;
    while (done < size) {
        int64_t pos = at + (int64_t)done;
        uint32_t fs = (uint32_t)(pos / 512), off = (uint32_t)(pos % 512);
        uint32_t lba, run;
        if (!direct_sector(d, fs, lba, run)) break;
        size_t left = size - done;
        if (off == 0 && left >= 512 && ((uintptr_t)(out + done) & 31) == 0) {
            uint32_t n = (uint32_t)std::min<size_t>(left / 512, run);
            n = std::min<uint32_t>(n, 64);
            if (!blkDevReadSectors(d->vol.dev, out + done, lba, n)) break;
            done += (size_t)n * 512;
            continue;
        }
        uint32_t n = std::min<uint32_t>(run, std::min<uint32_t>(8, (uint32_t)((off + left + 511) / 512)));
        if (!blkDevReadSectors(d->vol.dev, d->bounce, lba, n)) break;
        size_t take = std::min<size_t>(left, (size_t)n * 512 - off);
        std::memcpy(out + done, d->bounce + off, take);
        done += take;
    }
    return done;
}

static std::vector<Pool*> g_pools;

static Handle* pick(Pool* p, int64_t at) {
    Handle* best = nullptr;
    for (Handle& h : p->h) {
        if (h.f && h.pos >= 0 && h.pos <= at && at - h.pos <= NEAR && (!best || h.pos > best->pos)) best = &h;
    }
    if (best) return best;
    Handle* victim = &p->h[0];
    for (Handle& h : p->h) {
        if (!h.f) {
            h.f = std::fopen(p->path.c_str(), "rb");
            if (h.f) {
                std::setvbuf(h.f, nullptr, _IONBF, 0);
                h.pos = 0;
                return &h;
            }
            break;
        }
        if (h.used < victim->used) victim = &h;
    }
    return victim->f ? victim : nullptr;
}

uint32_t g_file_reads = 0, g_file_seeks = 0, g_file_bytes = 0;
uint64_t g_file_us = 0;

static size_t raw_read(Pool* p, int64_t at, void* dst, size_t size) {
    uint64_t t0 = time_us();
    struct Account {
        uint64_t t0;
        int64_t at;
        size_t size;
        ~Account() {
            uint64_t us = time_us() - t0;
            g_file_us += us;
#if defined(PORT_DEV)
            if (us >= 20000) plat::log("file: read of %u bytes at %lld took %u ms (thread %p)", (unsigned)size, (long long)at, (unsigned)(us / 1000), (void*)threadGetSelf());
#endif
        }
    } account{t0, at, size};
    g_file_reads++;
    g_file_bytes += (uint32_t)size;
    struct Hold {
        ::Mutex* m;
        explicit Hold(::Mutex* mm) : m(mm) { mutexLock(m); }
        ~Hold() { mutexUnlock(m); }
    } hold(&p->lock);
    if (p->direct) {
        if (at >= p->size) return 0;
        return direct_read(p->direct, at, dst, (size_t)std::min<int64_t>((int64_t)size, p->size - at));
    }
    Handle* h = pick(p, at);
    if (!h) return 0;
    h->used = ++p->clock;
    if (h->pos != at) {
        g_file_seeks++;
        if (fseeko(h->f, (off_t)at, SEEK_SET) != 0) {
            plat::log("file: seek to %lld failed: %s", (long long)at, std::strerror(errno));
            h->pos = -1;
            return 0;
        }
        h->pos = at;
    }
    size_t got = std::fread(dst, 1, size, h->f);
    if (got != size) {
        std::clearerr(h->f);
        h->pos = -1;
    } else {
        h->pos = at + (int64_t)got;
    }
    return got;
}

File* file_open(const std::string& path) {
    crumb::Io io;
    Pool* pool = nullptr;
    for (Pool* p : g_pools) {
        if (p->path == path) pool = p;
    }
    if (!pool) {
        FILE* fp = std::fopen(path.c_str(), "rb");
        if (!fp) {
            plat::log("file: can't open %s: %s", path.c_str(), std::strerror(errno));
            return nullptr;
        }
        std::setvbuf(fp, nullptr, _IONBF, 0);
        pool = new Pool();
        pool->path = path;
        if (fseeko(fp, 0, SEEK_END) == 0) pool->size = (int64_t)ftello(fp);
        pool->h[0].f = fp;
        pool->h[0].pos = -1;
        if (pool->size >= KEEP_OPEN) pool->direct = map_file(path);
        g_pools.push_back(pool);
    }
    pool->refs++;
    File* f = new File();
    f->pool = pool;
    return f;
}

size_t file_read(File* f, void* dst, size_t size) {
    crumb::Io io;
    uint8_t* out = (uint8_t*)dst;
    size_t done = 0;
    while (done < size) {
        int64_t at = f->pos;
        size_t left = size - done;
        if (f->block_at >= 0 && at >= f->block_at && at < f->block_at + (int64_t)f->block_len) {
            size_t off = (size_t)(at - f->block_at);
            size_t n = std::min(left, f->block_len - off);
            std::memcpy(out + done, f->block + off, n);
            done += n;
            f->pos += (int64_t)n;
            continue;
        }
        if (left >= BLOCK) {
            size_t got = raw_read(f->pool, at, out + done, left);
            done += got;
            f->pos += (int64_t)got;
            break;
        }
        f->block_at = -1;
        size_t got = raw_read(f->pool, at, f->block, BLOCK);
        if (got == 0) break;
        f->block_at = at;
        f->block_len = got;
    }
    if (done != size) plat::log("file: short read, %u of %u bytes at %lld of %lld", (unsigned)done, (unsigned)size, (long long)f->pos, (long long)f->pool->size);
    return done;
}

bool file_seek(File* f, int64_t pos) {
    if (pos < 0) return false;
    f->pos = pos;
    return true;
}

int64_t file_size(File* f) { return f->pool->size; }

void file_close(File* f) {
    if (!f) return;
    Pool* p = f->pool;
    delete f;
    if (--p->refs > 0 || p->size >= KEEP_OPEN) return;
    for (Handle& h : p->h) {
        if (h.f) std::fclose(h.f);
    }
    g_pools.erase(std::remove(g_pools.begin(), g_pools.end(), p), g_pools.end());
    delete p;
}

}
