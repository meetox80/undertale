#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "crypto.h"
#include "image.h"
#include "miniz.h"
#include "pak.h"
#include "plnk.h"
#include "ps2disc.h"
#include "ps3pkg.h"
#include "qoi.h"
#include "target.h"
#include "texture.h"
#include "theme.h"
#include "usage.h"
#include "util.h"
#include "version.h"
#include "video.h"
#include "wuhb.h"

static int g_fail = 0, g_run = 0;

#define CHECK(cond)                                                      \
    do {                                                                 \
        g_run++;                                                         \
        if (!(cond)) {                                                   \
            g_fail++;                                                    \
            fprintf(stderr, "fail %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        }                                                                \
    } while (0)

static uint16_t rd16(const uint8_t* p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t rd32(const uint8_t* p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static uint64_t rd64(const uint8_t* p) { return rd32(p) | (uint64_t)rd32(p + 4) << 32; }
static uint32_t be32(const uint8_t* p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

static void unhex(const char* h, uint8_t* out) {
    for (size_t i = 0; h[i * 2]; i++) {
        unsigned v;
        sscanf(h + i * 2, "%2x", &v);
        out[i] = (uint8_t)v;
    }
}

static int read_all(FILE* f, Buf* out) {
    long size = ftell(f);
    rewind(f);
    buf_zero(out, (size_t)size);
    return fread(out->data, 1, (size_t)size, f) == (size_t)size;
}

static void test_crypto(void) {
    uint8_t got[32], want[32];
    sha1("abc", 3, got);
    unhex("a9993e364706816aba3e25717850c26c9cd0d89d", want);
    CHECK(!memcmp(got, want, 20));
    sha256("abc", 3, got);
    unhex("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", want);
    CHECK(!memcmp(got, want, 32));
    Sha1 s;
    sha1_init(&s);
    for (int i = 0; i < 1000; i++) sha1_update(&s, "a", 1);
    sha1_final(&s, got);
    uint8_t whole[1000];
    memset(whole, 'a', sizeof(whole));
    sha1(whole, sizeof(whole), want);
    CHECK(!memcmp(got, want, 20));
}

static void test_3dsx_pack(void) {
    Buf in = {0};
    buf_put(&in, "3DSX", 4);
    buf_u16(&in, 0x20);
    buf_u16(&in, 8);
    buf_u32(&in, 0);
    buf_u32(&in, 0);
    buf_u32(&in, 4);
    buf_u32(&in, 4);
    buf_u32(&in, 8);
    buf_u32(&in, 4);
    buf_u32(&in, 1);
    buf_u32(&in, 0);
    buf_u32(&in, 0);
    buf_u32(&in, 0);
    buf_u32(&in, 0);
    buf_u32(&in, 1);
    buf_put(&in, "codeconsdata", 12);
    buf_put(&in, "rel1rel2", 8);
    size_t body_len = in.len - 0x20;
    buf_put(&in, "trailing", 8);
    Exe3dsx x;
    CHECK(x3dsx_read(in.data, in.len, &x));
    CHECK(x.body.len == body_len);
    Buf smdh = {0};
    buf_put(&smdh, "SMDH", 4);
    buf_zero(&smdh, 0x36C0 - 4);
    FILE* f = tmpfile();
    CHECK(f != NULL);
    CHECK(x3dsx_write(&x, &smdh, f));
    Buf out = {0};
    CHECK(read_all(f, &out));
    fclose(f);
    const uint8_t* h = out.data;
    CHECK(!memcmp(h, "3DSX", 4) && rd16(h + 4) == 0x2C && rd32(h + 0x24) == 0x36C0 && rd32(h + 0x28) == 0);
    CHECK(rd32(h + 0x20) == 0x2C + body_len && out.len == 0x2C + body_len + 0x36C0);
    CHECK(!memcmp(h + rd32(h + 0x20), "SMDH", 4));
    Exe3dsx back;
    CHECK(x3dsx_read(out.data, out.len, &back) && back.body.len == body_len);
    x3dsx_free(&back);
    x3dsx_free(&x);
    buf_free(&smdh);
    buf_free(&in);
    buf_free(&out);
}

static const uint8_t* pak_entry(const uint8_t* t, const char* name, uint64_t* size) {
    uint32_t count = rd32(t + 4);
    const uint8_t* e = t + rd64(t + 8);
    for (uint32_t i = 0; i < count; i++) {
        uint16_t n = rd16(e + 16);
        if (n == strlen(name) && !memcmp(e + 18, name, n)) {
            *size = rd64(e + 8);
            return t + rd64(e);
        }
        e += 18 + n;
    }
    return NULL;
}

static void test_pbp_pack(void) {
    Pbp p;
    memset(&p, 0, sizeof(p));
    sfo_build("Test", &p.part[0]);
    CHECK(!memcmp(p.part[0].data, "\0PSF", 4));
    buf_put(&p.part[6], "elf", 3);
    FILE* f = tmpfile();
    CHECK(f != NULL);
    CHECK(pbp_write_head(&p, f));
    Pak pk;
    CHECK(pak_open(&pk, f));
    CHECK(pak_add(&pk, "undertale/game.win", "bb", 2));
    CHECK(pak_add(&pk, "undertale/mus_menu0.ogg", "a", 1));
    uint64_t pak_len = 0;
    CHECK(pak_finish(&pk, &pak_len));
    Buf out = {0};
    CHECK(read_all(f, &out));
    fclose(f);
    Pbp back;
    CHECK(pbp_read(out.data, out.len, &back));
    CHECK(back.part[0].len == p.part[0].len && !memcmp(back.part[0].data, p.part[0].data, p.part[0].len));
    CHECK(back.part[6].len == 3 && !memcmp(back.part[6].data, "elf", 3));
    CHECK(back.part[7].len == pak_len);
    const uint8_t* t = back.part[7].data;
    CHECK(!memcmp(t, "UPAK", 4) && rd32(t + 4) == 2 && rd64(t + 8) < pak_len);
    uint64_t size = 0;
    const uint8_t* win = pak_entry(t, "undertale/game.win", &size);
    CHECK(win && size == 2 && !memcmp(win, "bb", 2));
    const uint8_t* ogg = pak_entry(t, "undertale/mus_menu0.ogg", &size);
    CHECK(ogg && size == 1 && ogg[0] == 'a');
    pbp_free(&p);
    pbp_free(&back);
    buf_free(&out);
}

static const char* sfo_string(const Buf* b, const char* key) {
    const uint8_t* d = b->data;
    uint32_t keys = rd32(d + 8), data = rd32(d + 12), n = rd32(d + 16);
    for (uint32_t i = 0; i < n; i++) {
        const uint8_t* ix = d + 20 + i * 16;
        if (!strcmp((const char*)d + keys + rd16(ix), key)) return (const char*)d + data + rd32(ix + 12);
    }
    return NULL;
}

static void test_sfo_retitle(void) {
    const SfoEntry e[] = {
        {"APP_VER", 0, 0, PORT_VERSION_SFO, 8},       {"ATTRIBUTE2", 1, 12, NULL, 0}, {"CATEGORY", 0, 0, "gd", 4},
        {"STITLE", 0, 0, "Undertale", 52}, {"TITLE", 0, 0, "Undertale", 128}, {"TITLE_ID", 0, 0, "UTDR00001", 12},
    };
    Buf sfo = {0}, named = {0};
    sfo_write(e, 6, &sfo);
    CHECK(sfo_retitle(sfo.data, sfo.len, "Undertale & Deltarune", &named));
    CHECK(named.len && !strcmp(sfo_string(&named, "TITLE"), "Undertale & Deltarune"));
    CHECK(!strcmp(sfo_string(&named, "STITLE"), "Undertale & Deltarune"));
    CHECK(!strcmp(sfo_string(&named, "TITLE_ID"), "UTDR00001") && !strcmp(sfo_string(&named, "CATEGORY"), "gd"));
    CHECK(rd32((const uint8_t*)sfo_string(&named, "ATTRIBUTE2")) == 12);
    Buf bad = {0};
    CHECK(!sfo_retitle((const uint8_t*)"nope", 4, "x", &bad));
    buf_free(&sfo);
    buf_free(&named);
}

static void fake_ps2_elf(Buf* b) {
    buf_zero(b, 4096);
    memcpy(b->data, "\x7f" "ELF", 4);
    b->data[4] = 1;
    b->data[5] = 1;
    b->data[18] = 8;
}

static void test_ps2_iso(void) {
    Buf elf = {0};
    fake_ps2_elf(&elf);
    CHECK(ps2_elf_check(elf.data, elf.len));
    FILE* f = tmpfile();
    uint64_t pak_at = 0, pak_len = 0;
    CHECK(f && ps2_iso_write_head(f, "UNDERTALE", elf.data, elf.len, &pak_at));
    CHECK(pak_at % 2048 == 0);
    Pak pk;
    CHECK(pak_open(&pk, f));
    CHECK(pak_add(&pk, "undertale/game.win", "game", 4));
    CHECK(pak_finish(&pk, &pak_len));
    CHECK(ps2_iso_write_tail(f, (uint32_t)elf.len, pak_len));
    CHECK(ps2_iso_is_iso(f));
    fseek(f, 0, SEEK_END);
    Buf iso = {0};
    CHECK(read_all(f, &iso));
    fclose(f);
    CHECK(iso.len % 2048 == 0 && iso.len >= pak_at + pak_len);
    const uint8_t* pvd = iso.data + 16 * 2048;
    CHECK(!memcmp(pvd + 1, "CD001", 5) && !memcmp(pvd + 40, "UNDERTALE ", 10) && rd32(pvd + 80) * 2048ull == iso.len);
    const uint8_t* root = iso.data + rd32(pvd + 158) * 2048ull;
    int found_pak = 0, found_elf = 0, found_cnf = 0;
    for (size_t pos = 0; pos < 2048 && root[pos]; pos += root[pos]) {
        const uint8_t* r = root + pos;
        if (r[32] == strlen(PS2_PAK_NAME ";1") && !memcmp(r + 33, PS2_PAK_NAME ";1", r[32])) {
            found_pak = rd32(r + 2) * 2048ull == pak_at && rd32(r + 10) == pak_len && !memcmp(iso.data + pak_at, "UPAK", 4);
        } else if (r[32] == strlen(PS2_BOOT_NAME ";1") && !memcmp(r + 33, PS2_BOOT_NAME ";1", r[32])) {
            found_elf = rd32(r + 10) == elf.len && !memcmp(iso.data + rd32(r + 2) * 2048ull, elf.data, elf.len);
        } else if (r[32] == 12 && !memcmp(r + 33, "SYSTEM.CNF;1", 12)) {
            found_cnf = !memcmp(iso.data + rd32(r + 2) * 2048ull, "BOOT2 = cdrom0:\\" PS2_BOOT_NAME ";1", strlen("BOOT2 = cdrom0:\\" PS2_BOOT_NAME ";1"));
        }
    }
    CHECK(found_pak && found_elf && found_cnf);
    buf_free(&iso);
    buf_free(&elf);
}

static void test_ps3_pkg(void) {
    const char* path = "test_ps3.pkg";
    Ps3Pkg p;
    memset(&p, 0, sizeof(p));
    p.content_id = "UP0001-UTDR00001_00-0000000000000000";
    buf_put(&p.icon0, "icon", 4);
    sfo_build("Undertale", &p.sfo);
    buf_put(&p.pic1, "pic1", 4);
    buf_put(&p.eboot, "eboot data", 10);
    FILE* f = file_open(path, "wb");
    uint64_t pak_at = 0, pak_len = 0;
    CHECK(f && ps3pkg_write_head(&p, f, &pak_at));
    Pak pk;
    CHECK(pak_open(&pk, f));
    CHECK(pak_add(&pk, "undertale/game.win", "game", 4));
    CHECK(pak_finish(&pk, &pak_len));
    CHECK(ps3pkg_write_tail(f, pak_len));
    CHECK(fclose(f) == 0);
    CHECK(ps3pkg_finish(&p, path, pak_len, 2));
    Buf b = {0};
    CHECK(file_read(path, &b));
    CHECK(b.len > 0x140 && ps3pkg_is_pkg(b.data) && be32(b.data + 20) == 6);
    CHECK(!memcmp(b.data + 0x30, p.content_id, strlen(p.content_id)));
    CHECK(memcmp(b.data + pak_at, "UPAK", 4) != 0);
    CHECK(ps3pkg_replace_eboot(path, (const uint8_t*)"new eboot", 9, 2));
    buf_free(&b);
    CHECK(file_read(path, &b) && ps3pkg_is_pkg(b.data) && be32(b.data + 20) == 6);
    buf_free(&b);
    remove(path);
    ps3pkg_free(&p);
}

static void test_wuhb(void) {
    const char* path = "test.wuhb";
    Wuhb w;
    memset(&w, 0, sizeof(w));
    static const uint8_t rpx[64] = {0x7f, 'E', 'L', 'F'};
    w.rpx = rpx;
    w.rpx_len = sizeof(rpx);
    const char meta[] = "[menu]\nlongname=Deltarune\nshortname=Deltarune\nauthor=kotwicha\n";
    buf_put(&w.meta, meta, sizeof(meta) - 1);
    buf_put(&w.icon, "icon", 4);
    CHECK(wuhb_write(path, &w));
    Buf b = {0};
    CHECK(file_read(path, &b) && wuhb_is_wuhb(b.data));
    CHECK(b.len > 0x200 && !memcmp(b.data + 0x200, rpx, 4));
    buf_free(&b);
    CHECK(wuhb_replace_rpx(path, (const uint8_t*)"\x7f" "ELFnew", 7));
    CHECK(file_read(path, &b) && wuhb_is_wuhb(b.data) && !memcmp(b.data + 0x200, "\x7f" "ELFnew", 7));
    int has_meta = 0;
    for (size_t i = 0; i + sizeof(meta) - 1 <= b.len; i++) {
        if (!memcmp(b.data + i, meta, sizeof(meta) - 1)) has_meta = 1;
    }
    CHECK(has_meta);
    buf_free(&b);
    buf_free(&w.meta);
    buf_free(&w.icon);
    remove(path);
}

static void test_texture_order(void) {
    const uint8_t data[] = {'f', 'i', 'o', 'q', 1, 0, 1, 0, 5, 0, 0, 0, 0xFF, 200, 100, 50, 255};
    int w = 0, h = 0;
    uint8_t* px = gm_texture_decode(data, sizeof(data), &w, &h);
    CHECK(px && w == 1 && h == 1);
    if (px) CHECK(px[0] == 200 && px[1] == 100 && px[2] == 50 && px[3] == 255);
    free(px);
}

static const uint8_t PATTERN_BZ2[] = {
    0x42, 0x5A, 0x68, 0x31, 0x31, 0x41, 0x59, 0x26, 0x53, 0x59, 0x52, 0x6C, 0x57, 0xC7, 0x00, 0x5F, 0x34, 0x7F, 0xFF, 0xE8,
    0x00, 0x40, 0x00, 0x40, 0x00, 0x40, 0x04, 0x40, 0x00, 0x40, 0x10, 0x41, 0x20, 0xE0, 0x00, 0x40, 0x00, 0x40, 0x00, 0x40,
    0x00, 0x40, 0x00, 0x40, 0x40, 0x40, 0x00, 0x40, 0x40, 0x40, 0x00, 0xC0, 0x02, 0x7C, 0x00, 0x00, 0x14, 0xD1, 0xA0, 0x0D,
    0x00, 0x00, 0x53, 0x46, 0x80, 0x34, 0x00, 0x01, 0x4D, 0x1A, 0x00, 0xD0, 0x00, 0x01, 0x49, 0x55, 0x34, 0x8D, 0x03, 0x4D,
    0x3D, 0xEA, 0xA6, 0x9E, 0x9A, 0x6A, 0x78, 0x04, 0x5D, 0xBA, 0xF9, 0x20, 0xAE, 0x80, 0x8B, 0xD0, 0x11, 0x7E, 0x01, 0x17,
    0xA8, 0x22, 0xE0, 0x22, 0xF7, 0x04, 0x5D, 0x81, 0x17, 0x70, 0x45, 0xE0, 0x11, 0x7E, 0xC1, 0x17, 0xB0, 0x22, 0xEA, 0x08,
    0xBB, 0x02, 0x2F, 0x80, 0x45, 0xDC, 0x11, 0x7C, 0x82, 0x2F, 0x6F, 0x7D, 0xE3, 0x8A, 0x24, 0xAF, 0xAF, 0x44, 0x15, 0xC4,
    0x15, 0xC4, 0x15, 0xC4, 0x15, 0xC4, 0x15, 0xC8, 0x15, 0xC8, 0x15, 0xC8, 0x15, 0xC8, 0x15, 0xC4, 0x15, 0xC4, 0x15, 0xC4,
    0x15, 0xC4, 0x15, 0xEB, 0x02, 0xB9, 0x02, 0xB9, 0x02, 0xBF, 0x84, 0x2A, 0x3B, 0x75, 0x04, 0x59, 0x05, 0x60, 0x45, 0x90,
    0x56, 0x04, 0x59, 0x05, 0x60, 0x45, 0x90, 0x56, 0x04, 0x59, 0x05, 0x60, 0x45, 0xA0, 0x56, 0x04, 0x5A, 0x05, 0x60, 0x45,
    0xA0, 0x56, 0xAA, 0x85, 0xA0, 0x56, 0x82, 0x2C, 0x82, 0xB0, 0x22, 0xC8, 0x2B, 0x02, 0x2C, 0x82, 0xB0, 0x22, 0xC8, 0x2B,
    0x02, 0x2D, 0x02, 0xB0, 0x22, 0xD0, 0x2B, 0x02, 0x2D, 0x02, 0xBC, 0x90, 0xA8, 0xF8, 0xEF, 0xF3, 0xD1, 0x0A, 0x8F, 0x19,
    0x0A, 0x8F, 0x39, 0x41, 0x51, 0xA4, 0x15, 0x1E, 0x32, 0x0A, 0x8F, 0x4D, 0x05, 0x46, 0xD0, 0x54, 0x7F, 0x50, 0xA8, 0xC8,
    0x54, 0x64, 0x2A, 0x32, 0x15, 0x19, 0x0A, 0x8C, 0x85, 0x46, 0x42, 0xA3, 0x21, 0x51, 0x90, 0xA8, 0xD0, 0x54, 0x68, 0x2A,
    0x34, 0x15, 0x1A, 0x0A, 0x8D, 0x05, 0x46, 0x82, 0xA3, 0xCC, 0xA0, 0xA8, 0xFF, 0x98, 0xA0, 0xAC, 0x93, 0x29, 0xAC, 0xB9,
    0x0B, 0x17, 0x34, 0x00, 0x5D, 0xF9, 0xBF, 0xFF, 0xE0, 0x00, 0x20, 0x00, 0x20, 0x00, 0x20, 0x02, 0x20, 0x00, 0x20, 0x08,
    0x20, 0x00, 0x20, 0x20, 0x20, 0x00, 0x20, 0x00, 0x20, 0x00, 0x22, 0x00, 0x20, 0x00, 0x20, 0x00, 0x20, 0x00, 0x20, 0x00,
    0x60, 0x01, 0x7C, 0x70, 0x00, 0x01, 0x14, 0x0D, 0x34, 0x32, 0x32, 0x62, 0x14, 0x0D, 0x34, 0x32, 0x32, 0x62, 0x09, 0xAA,
    0x94, 0x1A, 0x68, 0x1A, 0x34, 0xDA, 0x81, 0x4A, 0x9E, 0xAA, 0xA9, 0x93, 0x11, 0x86, 0xFD, 0x54, 0xFF, 0x55, 0x19, 0xA9,
    0x50, 0xAC, 0x41, 0x2E, 0x70, 0x4B, 0x48, 0x25, 0xDE, 0x09, 0x7A, 0x82, 0x5B, 0x02, 0x5B, 0x82, 0x5C, 0x02, 0x59, 0x04,
    0xBC, 0x41, 0x2F, 0x30, 0x4B, 0xDC, 0x12, 0xF9, 0x04, 0xB7, 0x82, 0x5F, 0x81, 0x2C, 0xAA, 0x93, 0xE0, 0x85, 0x47, 0x55,
    0x49, 0xE0, 0x45, 0xFC, 0x22, 0xCA, 0xA4, 0xC0, 0x8B, 0x11, 0x65, 0x52, 0x60, 0x45, 0x88, 0xB2, 0xA9, 0x30, 0x22, 0xD4,
    0x2C, 0xAA, 0x4C, 0x08, 0xB5, 0x0B, 0x55, 0x49, 0x81, 0x16, 0xA1, 0x6A, 0xA9, 0x30, 0x22, 0xD4, 0x2D, 0x55, 0x26, 0x04,
    0x5A, 0x85, 0xAA, 0xA4, 0xC0, 0x8B, 0x50, 0xB2, 0xA9, 0x30, 0x22, 0xC4, 0x59, 0x54, 0x98, 0x11, 0x62, 0x2C, 0xAA, 0x4C,
    0x08, 0xB5, 0x0B, 0x2A, 0x93, 0x02, 0x2D, 0x42, 0xCA, 0xA4, 0xC0, 0x8B, 0x50, 0xB5, 0x54, 0x98, 0x11, 0x6A, 0x16, 0xAA,
    0x93, 0x02, 0x2C, 0x45, 0xFE, 0x20, 0xA8, 0xF0, 0x22, 0xF0, 0x22, 0xF0, 0x22, 0xF0, 0x22, 0xF0, 0x22, 0xF0, 0x22, 0xF0,
    0x22, 0xF0, 0x22, 0xF0, 0x22, 0xF0, 0x22, 0xF0, 0x22, 0xF0, 0x22, 0xF0, 0x22, 0xF0, 0x22, 0xF0, 0x22, 0xF0, 0x22, 0xF8,
    0x82, 0xA3, 0xF8, 0xA8, 0x2A, 0x39, 0x22, 0x4A, 0xE9, 0x17, 0x48, 0xBA, 0x45, 0xDA, 0x17, 0x68, 0x5D, 0xA1, 0x76, 0x85,
    0xDA, 0x17, 0x68, 0x5D, 0x22, 0xE9, 0x17, 0x68, 0x5D, 0xA1, 0x76, 0x85, 0xDA, 0x17, 0x68, 0x5F, 0x2F, 0x84, 0x94, 0x17,
    0xDD, 0x0A, 0x8E, 0x21, 0x51, 0xC4, 0x2A, 0x38, 0x85, 0x47, 0x10, 0xA8, 0xE4, 0x15, 0x1C, 0x82, 0xA3, 0x90, 0x54, 0x72,
    0x0A, 0x8E, 0x21, 0x51, 0xC4, 0x2A, 0x38, 0x85, 0x47, 0x10, 0xA8, 0xE2, 0x15, 0x1C, 0x42, 0xA3, 0xA2, 0x50, 0x5B, 0x89,
    0x49, 0x18, 0xC7, 0xF3, 0x14, 0x15, 0x92, 0x65, 0x35, 0x93, 0xF2, 0xFE, 0x54, 0x60, 0x01, 0xF7, 0x77, 0xFF, 0xFC, 0x00,
    0x04, 0x00, 0x04, 0x00, 0x04, 0x00, 0x04, 0x00, 0x04, 0x01, 0x04, 0x00, 0x04, 0x00, 0x04, 0x00, 0x04, 0x00, 0x04, 0x00,
    0x04, 0x40, 0x04, 0x00, 0x04, 0x00, 0x04, 0x00, 0x04, 0x00, 0x0B, 0x00, 0x13, 0xB0, 0x18, 0xA6, 0x4C, 0x4C, 0x83, 0x23,
    0x04, 0xD5, 0x29, 0x00, 0x32, 0x31, 0x02, 0x95, 0x51, 0x80, 0x04, 0xD0, 0xFC, 0x25, 0x03, 0xB4, 0x8A, 0xA4, 0xF5, 0x52,
    0x81, 0xAC, 0x8A, 0xA2, 0xC1, 0x15, 0x57, 0x4A, 0x09, 0x76, 0xA0, 0x97, 0x8A, 0x09, 0x7A, 0x41, 0x2F, 0x88, 0x25, 0xB2,
    0x09, 0x7E, 0x41, 0x2E, 0x10, 0x4B, 0x94, 0x12, 0xD6, 0x82, 0x5B, 0x50, 0x4B, 0xED, 0x04, 0xBF, 0x20, 0x96, 0xE8, 0x25,
    0xC2, 0x09, 0x72, 0x82, 0x5B, 0xD5, 0x11, 0x35, 0xA0, 0x96, 0x50, 0x4B, 0x28, 0x25, 0x94, 0x12, 0xCA, 0x09, 0x65, 0x04,
    0xB8, 0xD1, 0x04, 0xB4, 0x41, 0x2C, 0x41, 0x2C, 0x41, 0x2C, 0x41, 0x2C, 0x41, 0x2C, 0x41, 0x2C, 0x41, 0x2C, 0x41, 0x2D,
    0x29, 0x41, 0x2A, 0x17, 0x72, 0x45, 0x38, 0x50, 0x90, 0x92, 0xB2, 0xE6, 0x8B,
};

typedef struct {
    const uint8_t* p;
    size_t len;
    size_t step;
} Trickle;

static size_t trickle(void* ctx, uint8_t* dst, size_t n) {
    Trickle* t = ctx;
    if (n > t->step) n = t->step;
    if (n > t->len) n = t->len;
    memcpy(dst, t->p, n);
    t->p += n;
    t->len -= n;
    return n;
}

static void test_texture_stream(void) {
    enum { W = 256, H = 200 };
    for (size_t step = 1; step < 100000; step *= 7) {
        Trickle t = {PATTERN_BZ2, sizeof PATTERN_BZ2, step};
        int w = 0, h = 0, wrong = 0;
        uint8_t* px = gm_texture_stream(trickle, &t, &w, &h);
        CHECK(px && w == W && h == H);
        for (int i = 0; px && i < W * H; i++) {
            const uint8_t want[4] = {(uint8_t)(i % 16 * 16), (uint8_t)(i / W / 50 * 60), 90, i % 2 ? 255 : 128};
            wrong += memcmp(px + i * 4, want, 4) != 0;
        }
        CHECK(!wrong);
        free(px);
    }
    Trickle cut = {PATTERN_BZ2, sizeof PATTERN_BZ2 / 2, 64};
    int w, h;
    CHECK(!gm_texture_stream(trickle, &cut, &w, &h));
}

static void put_chunk(Buf* out, const char* name, const uint8_t* p, size_t n) {
    const uint8_t len[4] = {(uint8_t)(n >> 24), (uint8_t)(n >> 16), (uint8_t)(n >> 8), (uint8_t)n};
    buf_put(out, len, 4);
    size_t at = out->len;
    buf_put(out, name, 4);
    buf_put(out, p, n);
    uint32_t crc = (uint32_t)mz_crc32(MZ_CRC32_INIT, out->data + at, n + 4);
    const uint8_t sum[4] = {(uint8_t)(crc >> 24), (uint8_t)(crc >> 16), (uint8_t)(crc >> 8), (uint8_t)crc};
    buf_put(out, sum, 4);
}

static void split_png(const Buf* png, size_t step, Buf* out) {
    buf_put(out, png->data, 8);
    for (size_t at = 8; at + 12 <= png->len;) {
        size_t len = be32(png->data + at);
        char name[5] = {0};
        memcpy(name, png->data + at + 4, 4);
        size_t part = strcmp(name, "IDAT") ? len : step;
        for (size_t done = 0; !done || done < len; done += part) {
            put_chunk(out, name, png->data + at + 8 + done, len - done < part ? len - done : part);
            if (!len) break;
        }
        at += len + 12;
    }
}

static int read_buf(void* ctx, size_t at, uint8_t* dst, size_t n) {
    const Buf* b = ctx;
    if (at + n > b->len) return 0;
    memcpy(dst, b->data + at, n);
    return 1;
}

static void test_png_stream(void) {
    Image* img = img_new(301, 203);
    for (int i = 0; i < img->w * img->h; i++) {
        const uint8_t c[4] = {(uint8_t)(i * 3), (uint8_t)(i / img->w * 5), (uint8_t)((unsigned)i * (unsigned)i >> 7), (uint8_t)(i % 11 * 25)};
        memcpy(img->px + i * 4, c, 4);
    }
    for (int alpha = 0; alpha < 2; alpha++) {
        Buf png = {0};
        CHECK(png_encode(img, alpha, &png));
        for (size_t step = 13; step < 100000; step *= 37) {
            Buf parts = {0};
            split_png(&png, step, &parts);
            int w = 0, h = 0, sw = 0, sh = 0;
            uint8_t* got = texture_decode(read_buf, &parts, parts.len, &w, &h);
            uint8_t* want = gm_texture_decode(png.data, png.len, &sw, &sh);
            CHECK(got && want && w == img->w && h == img->h && sw == w && sh == h);
            CHECK(got && want && !memcmp(got, want, (size_t)w * h * 4));
            CHECK(!alpha || (got && !memcmp(got, img->px, (size_t)w * h * 4)));
            free(got);
            free(want);
            CHECK(!alpha || !texture_decode(read_buf, &parts, parts.len / 2, &w, &h));
            buf_free(&parts);
        }
        buf_free(&png);
    }
    img_free(img);
}

static void test_pak_stream(void) {
    FILE* f = tmpfile();
    Pak p;
    uint64_t total = 0;
    CHECK(f && pak_open(&p, f));
    CHECK(pak_add(&p, "first", "abc", 3));
    CHECK(pak_begin(&p, "second"));
    CHECK(pak_write(&p, "0000", 4) && pak_write(&p, "body", 4));
    CHECK(pak_patch(&p, 0, "head", 4) && pak_write(&p, "tail", 4));
    CHECK(pak_entry_len(&p) == 12 && pak_end(&p));
    CHECK(pak_add(&p, "third", "xyz", 3));
    CHECK(pak_finish(&p, &total));
    fseek(f, 0, SEEK_END);
    Buf b = {0};
    CHECK(read_all(f, &b) && b.len == total && !memcmp(b.data, "UPAK", 4));
    const char* want[3][2] = {{"first", "abc"}, {"second", "headbodytail"}, {"third", "xyz"}};
    const uint8_t* e = b.data + rd64(b.data + 8);
    CHECK(rd32(b.data + 4) == 3);
    for (int i = 0; i < 3; i++) {
        size_t size = strlen(want[i][1]), name = strlen(want[i][0]);
        CHECK(rd64(e + 8) == size && !memcmp(b.data + rd64(e), want[i][1], size));
        CHECK(rd16(e + 16) == name && !memcmp(e + 18, want[i][0], name));
        e += 18 + name;
    }
    buf_free(&b);
    fclose(f);
}

static void test_theme_text(void) {
    const char* raw = "\\E2* Greetings,^1 my child^2.&* Do not worry^1, I did&  not leave you./%%";
    char out[128];
    size_t n = theme_clean_line(raw, strlen(raw), out, sizeof(out));
    CHECK(!strcmp(out, "* Greetings, my child.\n* Do not worry, I did\n  not leave you."));
    CHECK(n == strlen(out));
    const char* colored = "\\W* Howdy^2!&* I'm\\Y FLOWEY\\W.^2 /";
    theme_clean_line(colored, strlen(colored), out, sizeof(out));
    CHECK(!strcmp(out, "* Howdy!\n* I'm FLOWEY."));
    CHECK(theme_hash("a", 1) == 0xe40c292cu);
    int width = 0, fps = 0, quality = 0;
    video_preset(target_get(TARGET_PSP), &width, &fps, &quality);
    CHECK(width == 320 && fps == 15 && quality == 78);
    video_preset(target_get(TARGET_VITA), &width, &fps, &quality);
    CHECK(width == 640 && fps == 24);
}

static void test_video(void) {
    if (!video_tools_found()) return;
    const char* path = "undertale-test-video.mp4";
    int made = system("ffmpeg -v error -y -f lavfi -i testsrc=size=160x120:rate=10 -f lavfi -i sine=frequency=440:duration=1 -t 1 -c:v mpeg4 -c:a aac undertale-test-video.mp4") == 0;
    CHECK(made);
    if (!made) return;
    Buf utv = {0}, ogg = {0};
    CHECK(video_convert(path, target_get(TARGET_PSP), &utv, &ogg));
    CHECK(utv.len > 24 && !memcmp(utv.data, "UTV1", 4));
    if (utv.len > 24) {
        uint32_t frames = rd32(utv.data + 20);
        CHECK(rd16(utv.data + 4) == 160 && rd16(utv.data + 6) == 120);
        CHECK(rd16(utv.data + 8) == 160 && rd16(utv.data + 10) == 120);
        CHECK(rd32(utv.data + 12) == 10 && rd32(utv.data + 16) == 1);
        CHECK(frames == 10);
        CHECK(utv.len > 24 + (size_t)(frames + 1) * 4);
        uint32_t first = rd32(utv.data + 24), end = rd32(utv.data + 24 + (size_t)frames * 4);
        CHECK(first == 24 + (frames + 1) * 4 && end == utv.len);
        CHECK(utv.data[first] == 0xFF && utv.data[first + 1] == 0xD8);
    }
    CHECK(ogg.len > 4 && !memcmp(ogg.data, "OggS", 4));
    buf_free(&utv);
    buf_free(&ogg);
    remove(path);
}

static void put_words(uint8_t* out, const uint32_t* w, int n) {
    for (int i = 0; i < n; i++) {
        out[i * 4] = (uint8_t)w[i];
        out[i * 4 + 1] = (uint8_t)(w[i] >> 8);
        out[i * 4 + 2] = (uint8_t)(w[i] >> 16);
        out[i * 4 + 3] = (uint8_t)(w[i] >> 24);
    }
}

static void test_plnk_fuse(void) {
    const uint32_t words[] = {
        0xC005FFFF, 0xA0000007, 0x840F0003, 0x15220300, 0xB8000004,
        0xC005FFFB, 0xA0000009, 0xC0060000, 0x00000011, 0x15660300, 0xB7000002,
        0xC0050000, 0x00000005, 0x840F0001, 0x15220300, 0xB8000002,
        0xC005FFFE, 0xA0000007, 0x840F0003, 0x15220300, 0xB8000004,
        0xC005FFFF, 0xA0000007, 0xC0060000, 0x00000011, 0x15660100, 0xB8000002,
        0xC1050000, 0xA2000001, 0xC0000000, 0x00000000, 0x40240000, 0x15200600, 0xB7000002,
        0xC2050000, 0xA0000004, 0xC0020000, 0x00000009, 0x15220400, 0xB8000002,
        0xC005FFFF, 0xA0000001, 0x840F0001, 0x0B000000, 0xB8000002,
    };
    enum { N = (int)(sizeof(words) / sizeof(words[0])) };
    const int fused[] = {0, 5, 27, 34};
    uint8_t code[N * 4], want[N * 4];
    put_words(code, words, N);
    memcpy(want, code, sizeof(want));
    for (size_t i = 0; i < sizeof(fused) / sizeof(fused[0]); i++) want[fused[i] * 4 + 3] |= 0x20;
    CHECK(plnk_fuse(code, sizeof(code)) == 4);
    CHECK(!memcmp(code, want, sizeof(code)));
    CHECK(rd32(code) == 0xE005FFFF && rd32(code + 27 * 4) == 0xE1050000 && rd32(code + 34 * 4) == 0xE2050000);
    CHECK(plnk_fuse(code, sizeof(code)) == 0 && !memcmp(code, want, sizeof(code)));
    CHECK(plnk_fuse(code, 12) == 0 && plnk_fuse(code, 0) == 0);
}

static void test_usage(void) {
    const char* text = "room_a 0 3 70\nroom_b 3\nroom_c\n";
    Usage u;
    CHECK(usage_parse(text, strlen(text), 100, &u));
    CHECK(u.nrooms == 3 && u.nitems == 100 && u.words == 1);
    CHECK(usage_item(&u, 0)[0] == 1);
    CHECK(usage_item(&u, 3)[0] == 3);
    CHECK(usage_item(&u, 70)[0] == 1);
    CHECK(usage_item(&u, 5)[0] == 0);
    usage_free(&u);
    CHECK(!usage_parse("", 0, 100, &u));
    CHECK(!usage_parse(text, strlen(text), 0, &u));
    CHECK(usage_parse("r 5 900\n", 8, 10, &u) && usage_item(&u, 5)[0] == 1);
    usage_free(&u);
    CHECK(usage_for("undertale", 60000, &u) && u.nrooms > 300);
    usage_free(&u);
    CHECK(usage_for("deltarune/chapter1_windows", 60000, &u) && u.nrooms > 100);
    usage_free(&u);
    CHECK(!usage_for("deltarune/chapter2_windows", 60000, &u));
}

int main(void) {
    test_crypto();
    test_3dsx_pack();
    test_pbp_pack();
    test_sfo_retitle();
    test_ps2_iso();
    test_ps3_pkg();
    test_wuhb();
    test_texture_order();
    test_texture_stream();
    test_png_stream();
    test_pak_stream();
    test_theme_text();
    test_video();
    test_plnk_fuse();
    test_usage();
    printf("%d checks, %d failed\n", g_run, g_fail);
    return g_fail ? 1 : 0;
}
