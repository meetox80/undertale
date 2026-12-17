#include "pak.h"

#include <stdlib.h>
#include <string.h>

#include "version.h"

static void put_le32(uint8_t* p, uint32_t v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static void put_le64(uint8_t* p, uint64_t v) {
    put_le32(p, (uint32_t)v);
    put_le32(p + 4, (uint32_t)(v >> 32));
}

static uint32_t get32(const uint8_t* p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

static int sink_write(Pak* p, const void* data, size_t len) {
    if (len && fwrite(data, 1, len, p->f) != len) p->failed = 1;
    p->pos += len;
    return !p->failed;
}

int pak_open(Pak* p, FILE* f) {
    memset(p, 0, sizeof *p);
    p->f = f;
    if (!file_tell(f, &p->base)) return 0;
    uint8_t head[16] = {'U', 'P', 'A', 'K'};
    return sink_write(p, head, 16);
}

static PakEntry* add_entry(Pak* p, const char* name, uint64_t size) {
    p->entries = xrealloc(p->entries, sizeof(PakEntry) * (size_t)(p->count + 1));
    PakEntry* e = &p->entries[p->count++];
    e->name = xstrdup(name);
    e->offset = p->pos;
    e->size = size;
    return e;
}

int pak_align(Pak* p, uint32_t to) {
    static const uint8_t zero[4096];
    while (p->pos % to) {
        uint64_t n = to - p->pos % to;
        if (!sink_write(p, zero, n < sizeof zero ? (size_t)n : sizeof zero)) return 0;
    }
    return 1;
}

int pak_begin(Pak* p, const char* name) {
    add_entry(p, name, 0);
    return !p->failed;
}

int pak_write(Pak* p, const void* data, size_t len) { return sink_write(p, data, len); }

uint64_t pak_entry_len(const Pak* p) { return p->pos - p->entries[p->count - 1].offset; }

int pak_patch(Pak* p, uint64_t at, const void* data, size_t len) {
    uint64_t start = p->base + p->entries[p->count - 1].offset;
    if (!file_seek(p->f, start + at) || fwrite(data, 1, len, p->f) != len || !file_seek(p->f, p->base + p->pos)) p->failed = 1;
    return !p->failed;
}

int pak_end(Pak* p) {
    p->entries[p->count - 1].size = pak_entry_len(p);
    return !p->failed;
}

int pak_add(Pak* p, const char* name, const void* data, size_t len) {
    add_entry(p, name, len);
    return sink_write(p, data, len);
}

int pak_add_file(Pak* p, const char* name, const char* path) {
    FILE* in = file_open(path, "rb");
    if (!in) return 0;
    uint64_t len = 0;
    if (!file_length(in, &len) || !file_seek(in, 0)) {
        fclose(in);
        return 0;
    }
    add_entry(p, name, len);
    uint8_t buf[1 << 16];
    uint64_t left = len;
    while (left) {
        size_t n = fread(buf, 1, left < sizeof buf ? (size_t)left : sizeof buf, in);
        if (!n || !sink_write(p, buf, n)) {
            p->failed = 1;
            break;
        }
        left -= n;
    }
    fclose(in);
    return !p->failed;
}

int pak_finish(Pak* p, uint64_t* total) {
    Buf dir = {0};
    for (int i = 0; i < p->count; i++) {
        uint8_t e[18];
        size_t n = strlen(p->entries[i].name);
        put_le64(e, p->entries[i].offset);
        put_le64(e + 8, p->entries[i].size);
        e[16] = (uint8_t)n;
        e[17] = (uint8_t)(n >> 8);
        buf_put(&dir, e, 18);
        buf_put(&dir, p->entries[i].name, n);
        free(p->entries[i].name);
    }
    free(p->entries);
    p->entries = NULL;
    uint64_t dir_at = p->pos;
    sink_write(p, dir.data, dir.len);
    buf_free(&dir);
    uint8_t head[12];
    put_le32(head, (uint32_t)p->count);
    put_le64(head + 4, dir_at);
    if (!file_seek(p->f, p->base + 4) || fwrite(head, 1, 12, p->f) != 12 || !file_seek(p->f, p->base + p->pos)) p->failed = 1;
    if (total) *total = p->pos;
    return !p->failed;
}

int pbp_read(const uint8_t* data, size_t len, Pbp* out) {
    memset(out, 0, sizeof(*out));
    if (len < 40 || memcmp(data, "\0PBP", 4) != 0) return 0;
    uint32_t off[9];
    for (int i = 0; i < 8; i++) off[i] = get32(data + 8 + i * 4);
    off[8] = (uint32_t)len;
    for (int i = 0; i < 8; i++) {
        if (off[i] > off[i + 1] || off[i + 1] > len) return 0;
        buf_put(&out->part[i], data + off[i], off[i + 1] - off[i]);
    }
    return 1;
}

int pbp_write_head(const Pbp* p, FILE* f) {
    Buf head = {0};
    uint32_t off = 40;
    buf_put(&head, "\0PBP", 4);
    buf_u32(&head, 0x00010000);
    for (int i = 0; i < 8; i++) {
        buf_u32(&head, off);
        if (i < 7) off += (uint32_t)p->part[i].len;
    }
    int ok = fwrite(head.data, 1, head.len, f) == head.len;
    buf_free(&head);
    for (int i = 0; i < 7 && ok; i++) {
        if (p->part[i].len && fwrite(p->part[i].data, 1, p->part[i].len, f) != p->part[i].len) ok = 0;
    }
    return ok;
}

void pbp_free(Pbp* p) {
    for (int i = 0; i < 8; i++) buf_free(&p->part[i]);
}

void sfo_build(const char* title, Buf* out) {
    SfoEntry e[] = {
        {"BOOTABLE", 1, 1, NULL, 0},       {"CATEGORY", 0, 0, "MG", 4},          {"DISC_ID", 0, 0, "UTDR00001", 16},
        {"DISC_VERSION", 0, 0, PORT_VERSION_SFO, 8}, {"MEMSIZE", 1, 1, NULL, 0},           {"PARENTAL_LEVEL", 1, 1, NULL, 0},
        {"PSP_SYSTEM_VER", 0, 0, "1.00", 8}, {"REGION", 1, 32768, NULL, 0},       {"TITLE", 0, 0, title, 128},
    };
    sfo_write(e, (int)(sizeof(e) / sizeof(e[0])), out);
}

void sfo_write(const SfoEntry* e, int n, Buf* out) {
    Buf keys = {0}, vals = {0}, index = {0};
    for (int i = 0; i < n; i++) {
        uint32_t key_off = (uint32_t)keys.len;
        buf_put(&keys, e[i].key, strlen(e[i].key) + 1);
        uint32_t data_off = (uint32_t)vals.len;
        uint16_t fmt;
        uint32_t length, maxlen;
        if (e[i].is_int) {
            buf_u32(&vals, e[i].ival);
            fmt = 0x0404;
            length = maxlen = 4;
        } else {
            length = (uint32_t)strlen(e[i].sval) + 1;
            maxlen = e[i].max ? e[i].max : (length + 3) / 4 * 4;
            buf_put(&vals, e[i].sval, length);
            buf_zero(&vals, maxlen - length);
            fmt = 0x0204;
        }
        buf_u16(&index, (uint16_t)key_off);
        buf_u16(&index, fmt);
        buf_u32(&index, length);
        buf_u32(&index, maxlen);
        buf_u32(&index, data_off);
    }
    while (keys.len % 4) buf_u8(&keys, 0);
    uint32_t key_start = 20 + (uint32_t)index.len;
    uint32_t data_start = key_start + (uint32_t)keys.len;
    buf_put(out, "\0PSF", 4);
    buf_u32(out, 0x00000101);
    buf_u32(out, key_start);
    buf_u32(out, data_start);
    buf_u32(out, (uint32_t)n);
    buf_put(out, index.data, index.len);
    buf_put(out, keys.data, keys.len);
    buf_put(out, vals.data, vals.len);
    buf_free(&keys);
    buf_free(&vals);
    buf_free(&index);
}

int sfo_retitle(const uint8_t* sfo, size_t len, const char* title, Buf* out) {
    if (len < 20 || memcmp(sfo, "\0PSF", 4) != 0) return 0;
    uint32_t key_start = get32(sfo + 8), data_start = get32(sfo + 12), n = get32(sfo + 16);
    if (key_start > len || data_start > len || 20 + (uint64_t)n * 16 > key_start) return 0;
    SfoEntry* e = xcalloc(n ? n : 1, sizeof(SfoEntry));
    char** strs = xcalloc(n ? n : 1, sizeof(char*));
    int ok = 1;
    for (uint32_t i = 0; i < n && ok; i++) {
        const uint8_t* ix = sfo + 20 + i * 16;
        uint32_t key = key_start + (uint32_t)(ix[0] | ix[1] << 8), fmt = (uint32_t)(ix[2] | ix[3] << 8);
        uint32_t used = get32(ix + 4), max = get32(ix + 8), at = data_start + get32(ix + 12);
        ok = key < data_start && memchr(sfo + key, 0, data_start - key) && at <= len && max <= len - at && used <= max;
        if (!ok) break;
        e[i].key = (const char*)sfo + key;
        e[i].max = max;
        if (fmt == 0x0404) {
            e[i].is_int = 1;
            e[i].ival = get32(sfo + at);
        } else {
            int named = !strcmp(e[i].key, "TITLE") || !strcmp(e[i].key, "STITLE");
            strs[i] = named ? xstrdup(title) : xstrndup((const char*)sfo + at, used);
            if (strlen(strs[i]) + 1 > e[i].max) e[i].max = (uint32_t)(strlen(strs[i]) + 4) & ~3u;
            e[i].sval = strs[i];
        }
    }
    if (ok) sfo_write(e, (int)n, out);
    for (uint32_t i = 0; i < n; i++) free(strs[i]);
    free(strs);
    free(e);
    return ok;
}

int x3dsx_read(const uint8_t* data, size_t len, Exe3dsx* out) {
    memset(out, 0, sizeof(*out));
    if (len < 0x20 || memcmp(data, "3DSX", 4) != 0) return 0;
    uint32_t header = (uint32_t)(data[4] | data[5] << 8);
    uint32_t reloc_hdr = (uint32_t)(data[6] | data[7] << 8);
    if (header < 0x20 || reloc_hdr < 8 || header + 3 * reloc_hdr > len) return 0;
    uint64_t code = get32(data + 0x10), rodata = get32(data + 0x14), dat = get32(data + 0x18), bss = get32(data + 0x1C);
    if (bss > dat) return 0;
    uint64_t end = header + 3 * (uint64_t)reloc_hdr + code + rodata + (dat - bss);
    for (int i = 0; i < 3; i++) {
        const uint8_t* r = data + header + (size_t)i * reloc_hdr;
        end += ((uint64_t)get32(r) + get32(r + 4)) * 4;
    }
    if (end > len) return 0;
    buf_put(&out->head, data, 0x20);
    buf_put(&out->body, data + header, (size_t)(end - header));
    return 1;
}

int x3dsx_write(const Exe3dsx* x, const Buf* smdh, FILE* f) {
    uint32_t smdh_at = 0x2C + (uint32_t)x->body.len;
    Buf head = {0};
    buf_put(&head, x->head.data, 0x20);
    head.data[4] = 0x2C;
    head.data[5] = 0;
    buf_u32(&head, smdh_at);
    buf_u32(&head, (uint32_t)smdh->len);
    buf_u32(&head, 0);
    int ok = fwrite(head.data, 1, head.len, f) == head.len;
    buf_free(&head);
    ok = ok && fwrite(x->body.data, 1, x->body.len, f) == x->body.len;
    return ok && (!smdh->len || fwrite(smdh->data, 1, smdh->len, f) == smdh->len);
}

void x3dsx_free(Exe3dsx* x) {
    buf_free(&x->head);
    buf_free(&x->body);
}
