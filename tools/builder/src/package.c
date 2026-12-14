#include "package.h"

#include <stdlib.h>
#include <string.h>

#include "assets.h"
#include "banner.h"
#include "cia.h"
#include "ps2disc.h"
#include "ps3pkg.h"
#include "snd0.h"
#include "util.h"
#include "version.h"
#include "vpk.h"
#include "wuhb.h"

typedef struct {
    const unsigned char* data;
    size_t size;
} Blob;

extern const unsigned char embedded_psp_eboot[];
extern const size_t embedded_psp_eboot_size;
extern const unsigned char embedded_vita_eboot[];
extern const size_t embedded_vita_eboot_size;
extern const unsigned char embedded_vita_sfo[];
extern const size_t embedded_vita_sfo_size;
extern const unsigned char embedded_3ds_engine[];
extern const size_t embedded_3ds_engine_size;
extern const unsigned char embedded_3ds_forwarder[];
extern const size_t embedded_3ds_forwarder_size;
extern const unsigned char embedded_wii_dol[];
extern const size_t embedded_wii_dol_size;
extern const unsigned char embedded_wiiu_rpx[];
extern const size_t embedded_wiiu_rpx_size;
extern const unsigned char embedded_ps3_eboot[];
extern const size_t embedded_ps3_eboot_size;
extern const unsigned char embedded_ps2_elf[];
extern const size_t embedded_ps2_elf_size;
extern const unsigned char embedded_nds_engine[];
extern const size_t embedded_nds_engine_size;
extern const unsigned char embedded_xenon_elf[];
extern const size_t embedded_xenon_elf_size;

static Blob embedded(TargetId id) {
    switch (id) {
        case TARGET_PSP: return (Blob){embedded_psp_eboot, embedded_psp_eboot_size};
        case TARGET_VITA: return (Blob){embedded_vita_eboot, embedded_vita_eboot_size};
        case TARGET_3DS: return (Blob){embedded_3ds_engine, embedded_3ds_engine_size};
        case TARGET_WII: return (Blob){embedded_wii_dol, embedded_wii_dol_size};
        case TARGET_WIIU: return (Blob){embedded_wiiu_rpx, embedded_wiiu_rpx_size};
        case TARGET_PS3: return (Blob){embedded_ps3_eboot, embedded_ps3_eboot_size};
        case TARGET_PS2: return (Blob){embedded_ps2_elf, embedded_ps2_elf_size};
        case TARGET_XENON: return (Blob){embedded_xenon_elf, embedded_xenon_elf_size};
        case TARGET_NDS: return (Blob){embedded_nds_engine, embedded_nds_engine_size};
        default: return (Blob){NULL, 0};
    }
}

static Blob embedded_sfo(void) { return (Blob){embedded_vita_sfo, embedded_vita_sfo_size}; }

static Blob embedded_forwarder(void) { return (Blob){embedded_3ds_forwarder, embedded_3ds_forwarder_size}; }

static const uint64_t CIA_TITLE_ID = 0x0004000007D7A500ull;

static const char PS3_CONTENT_ID[] = "UP0001-UTDR00001_00-0000000000000000";

#define PSP_SND0_RATE 44100
#define PSP_SND0_SECONDS 28.0
#define PS3_SND0_RATE 48000
#define PS3_SND0_SECONDS 36.0
#define PS2_ELF_NAME "UNDERTALE.ELF"

struct Package {
    TargetId id;
    int usb;
    int both;
    char* out;
    char* data_path;
    char* summary;
    char* title;
    char* prose;
    Pbp pbp;
    Buf icon0;
    Buf pic1;
    Buf snd0;
    Exe3dsx x3ds;
    Buf smdh;
    Buf forwarder;
    Buf banner;
    Buf eboot;
    Buf sfo;
    Vpk vpk;
    Buf dol;
    Buf icon;
    Ps3Pkg ps3;
    Buf elf;
    Buf icon_sys;
    Buf icon_icn;
    Buf rpx;
    Wuhb wuhb;
    Buf nds;
    uint64_t pak_len;
};

int package_has_engine(TargetId id) {
    if (id == TARGET_VITA && !embedded_sfo().size) return 0;
    return embedded(id).size > 0;
}

static int read_engine(TargetId id, const char* path, Buf* out) {
    if (path) {
        if (file_read(path, out)) return 1;
        fprintf(stderr, "error: cannot read %s\n", path);
        return 0;
    }
    Blob b = embedded(id);
    if (!b.size) {
        fprintf(stderr, "error: this builder was compiled without the %s engine; pass --engine\n", target_get(id)->console);
        return 0;
    }
    buf_put(out, b.data, b.size);
    return 1;
}

static int load_psp(const char* path, Pbp* out) {
    Buf b = {0};
    if (!read_engine(TARGET_PSP, path, &b)) return 0;
    int ok = pbp_read(b.data, b.len, out);
    buf_free(&b);
    if (!ok) fprintf(stderr, "error: the PSP engine is not a valid EBOOT.PBP\n");
    return ok;
}

static int load_3ds(const char* path, Exe3dsx* out) {
    Buf b = {0};
    if (!read_engine(TARGET_3DS, path, &b)) return 0;
    int ok = x3dsx_read(b.data, b.len, out);
    buf_free(&b);
    if (!ok) fprintf(stderr, "error: the 3DS engine is not a valid .3dsx\n");
    return ok;
}

static int load_vita(const char* path, Buf* eboot, Buf* sfo) {
    if (!read_engine(TARGET_VITA, path, eboot)) return 0;
    if (path) {
        char* dir = path_parent(path);
        char* side = path_join(dir, "param.sfo");
        int own = file_read(side, sfo);
        free(side);
        free(dir);
        if (own) return 1;
    }
    Blob b = embedded_sfo();
    if (!b.size) {
        fprintf(stderr, "error: this builder was compiled without the Vita param.sfo; put param.sfo next to the --engine file\n");
        buf_free(eboot);
        return 0;
    }
    buf_put(sfo, b.data, b.size);
    return 1;
}

static int retitle_vita(Buf* sfo, const char* title) {
    Buf named = {0};
    if (!sfo_retitle(sfo->data, sfo->len, title, &named)) {
        fprintf(stderr, "error: the Vita param.sfo is not valid\n");
        return 0;
    }
    buf_free(sfo);
    *sfo = named;
    return 1;
}

static void load_forwarder(const char* engine_path, Buf* out) {
    if (engine_path) {
        char* dir = path_parent(engine_path);
        char* side = path_join(dir, "undertale-forwarder.elf");
        int own = file_read(side, out);
        free(side);
        free(dir);
        if (own) return;
    }
    Blob b = embedded_forwarder();
    if (b.size) buf_put(out, b.data, b.size);
    else log_msg("  warning: the HOME Menu forwarder is missing (put undertale-forwarder.elf next to the --engine file), so there is no undertale.cia");
}

static char* side_path(const char* data_path, const char* name) {
    char* dir = path_parent(data_path);
    char* path = path_join(dir, name);
    free(dir);
    return path;
}

static int write_cia(Package* p) {
    if (!p->forwarder.len || !p->banner.len || !p->smdh.len) return 1;
    CiaApp app = {p->forwarder.data, p->forwarder.len, p->smdh.data, p->smdh.len, p->banner.data, p->banner.len, CIA_TITLE_ID, "Undertale", "CTR-H-UTDR"};
    Buf cia = {0};
    char* path = side_path(p->data_path, "undertale.cia");
    int ok = cia_build(&app, &cia);
    if (ok && !file_write(path, cia.data, cia.len)) {
        fprintf(stderr, "error: cannot write %s\n", path);
        ok = 0;
    }
    if (ok) {
        char* x3dsx = side_path(p->data_path, "undertale.3dsx");
        free(p->summary);
        p->summary = str_fmt("%s, %s and %s", x3dsx, path, p->data_path);
        free(x3dsx);
    }
    buf_free(&cia);
    free(path);
    return ok;
}

static int write_3dsx(Package* p) {
    char* path = side_path(p->data_path, "undertale.3dsx");
    FILE* f = file_open(path, "wb");
    int ok = f && x3dsx_write(&p->x3ds, &p->smdh, f);
    if (f && fclose(f) != 0) ok = 0;
    if (!ok) fprintf(stderr, "error: cannot write %s\n", path);
    p->summary = str_fmt("%s and %s", path, p->data_path);
    free(path);
    return ok && write_cia(p);
}

static int write_eboot(Package* p) {
    Pbp head;
    memset(&head, 0, sizeof(head));
    sfo_build(p->title, &head.part[0]);
    head.part[1] = p->icon0;
    head.part[4] = p->pic1;
    head.part[5] = p->snd0;
    head.part[6] = p->pbp.part[6];
    char* path = side_path(p->data_path, "EBOOT.PBP");
    FILE* f = file_open(path, "wb");
    int ok = f && pbp_write_head(&head, f);
    if (f && fclose(f) != 0) ok = 0;
    if (!ok) fprintf(stderr, "error: cannot write %s\n", path);
    p->summary = path_parent(path);
    buf_free(&head.part[0]);
    free(path);
    return ok;
}

static char* credit(const Package* p) { return str_fmt("%s %s (c) Toby Fox.", p->prose, p->both ? "are" : "is"); }

static char* xml_text(const char* s) {
    Buf b = {0};
    for (; *s; s++) {
        if (*s == '&') buf_put(&b, "&amp;", 5);
        else if (*s == '<') buf_put(&b, "&lt;", 4);
        else if (*s == '>') buf_put(&b, "&gt;", 4);
        else buf_u8(&b, (uint8_t)*s);
    }
    buf_u8(&b, 0);
    return (char*)b.data;
}

static char* wii_meta(const Package* p) {
    char* name = xml_text(p->title);
    char* prose = xml_text(p->prose);
    char* who = credit(p);
    char* m = str_fmt("<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
                      "<app version=\"1\">\n"
                      "  <name>%s</name>\n"
                      "  <coder>kotwicha</coder>\n"
                      "  <version>" PORT_VERSION "</version>\n"
                      "  <short_description>Unofficial port, built from your own copy</short_description>\n"
                      "  <long_description>An unofficial fan port of %s with an engine written from scratch. %s "
                      "This project is not affiliated with or endorsed by Toby Fox.</long_description>\n"
                      "</app>\n",
                      name, prose, who);
    free(name);
    free(prose);
    free(who);
    return m;
}

static void wiiu_meta(const Package* p, Buf* out) {
    char* m = str_fmt("[menu]\nlongname=%s\nshortname=%s\nauthor=kotwicha\n", p->title, p->title);
    buf_put(out, m, strlen(m));
    free(m);
}

static void ps3_sfo(const Package* p, Buf* out) {
    char* who = credit(p);
    char* license = str_fmt("An unofficial fan port of %s with an engine written from scratch, built from your own copy of the game. %s This project is not "
                            "affiliated with or endorsed by Toby Fox or Sony Interactive Entertainment.",
                            p->prose, who);
    const SfoEntry e[] = {
        {"APP_VER", 0, 0, PORT_VERSION_SFO, 8},
        {"ATTRIBUTE", 1, 0, NULL, 0},
        {"BOOTABLE", 1, 1, NULL, 0},
        {"CATEGORY", 0, 0, "HG", 4},
        {"LICENSE", 0, 0, license, 512},
        {"PARENTAL_LEVEL", 1, 0, NULL, 0},
        {"PS3_SYSTEM_VER", 0, 0, "03.5500", 8},
        {"RESOLUTION", 1, 63, NULL, 0},
        {"SOUND_FORMAT", 1, 1, NULL, 0},
        {"TITLE", 0, 0, p->title, 128},
        {"TITLE_ID", 0, 0, "UTDR00001", 16},
        {"VERSION", 0, 0, PORT_VERSION_SFO, 8},
    };
    sfo_write(e, (int)(sizeof(e) / sizeof(e[0])), out);
    free(license);
    free(who);
}

static char* volume_id(const char* title) {
    char* v = xstrdup(title);
    size_t n = 0;
    for (const char* c = title; *c; c++) {
        if (*c >= 'a' && *c <= 'z') v[n++] = (char)(*c - 'a' + 'A');
        else if ((*c >= 'A' && *c <= 'Z') || (*c >= '0' && *c <= '9')) v[n++] = *c;
        else if (n && v[n - 1] != '_') v[n++] = '_';
    }
    v[n] = 0;
    return v;
}

static int wiiu_rpx_check(const uint8_t* d, size_t len) {
    return len >= 52 && !memcmp(d, "\x7f" "ELF", 4) && d[4] == 1 && d[5] == 2 && d[7] == 0xCA && d[8] == 0xFE && d[18] == 0 && d[19] == 20;
}

static int xenon_elf_check(const uint8_t* d, size_t len) {
    return len >= 52 && !memcmp(d, "\x7f" "ELF", 4) && d[4] == 1 && d[5] == 2 && d[18] == 0 && d[19] == 20;
}

#define XENON_PART_BYTES 0x7FFF0000u

static int xenon_split(const char* path, uint64_t len) {
    int parts = (int)((len + XENON_PART_BYTES - 1) / XENON_PART_BYTES);
    int ok = 1;
    if (parts > 1) {
        FILE* f = file_open(path, "rb+");
        ok = f != NULL;
        for (int i = 1; ok && i < parts; i++) {
            uint64_t at = (uint64_t)i * XENON_PART_BYTES;
            uint64_t n = len - at < XENON_PART_BYTES ? len - at : XENON_PART_BYTES;
            char* name = str_fmt("%s.%d", path, i);
            FILE* to = file_open(name, "wb");
            ok = to && file_copy_range(f, at, n, to);
            if (to && fclose(to) != 0) ok = 0;
            free(name);
        }
        ok = ok && file_truncate(f, XENON_PART_BYTES);
        if (f && fclose(f) != 0) ok = 0;
    }
    for (int i = parts > 1 ? parts : 1;; i++) {
        char* name = str_fmt("%s.%d", path, i);
        int stale = file_exists(name);
        if (stale && !file_remove(name)) {
            fprintf(stderr, "error: cannot remove the old %s\n", name);
            ok = 0;
            stale = 0;
        }
        free(name);
        if (!stale) break;
    }
    return ok;
}

static char* data_path(TargetId id, const char* out, const char* title, int usb) {
    switch (id) {
        case TARGET_PSP: return str_fmt("%s/PSP/GAME/UNDERTALE/undertale.pak", out);
        case TARGET_3DS: return str_fmt("%s/3ds/undertale/undertale.pak", out);
        case TARGET_VITA: return str_fmt("%s/data/undertale/undertale.pak", out);
        case TARGET_WII: return str_fmt("%s/apps/undertale/undertale.pak", out);
        case TARGET_WIIU: return str_fmt("%s/wiiu/apps/undertale/undertale.pak", out);
        case TARGET_PS3: return str_ends_with_ci(out, ".pkg") ? xstrdup(out) : str_fmt("%s/%s.pkg", out, title);
        case TARGET_PS2:
            if (usb) return str_fmt("%s/undertale/undertale.pak", out);
            return str_ends_with_ci(out, ".iso") ? xstrdup(out) : str_fmt("%s/%s.iso", out, title);
        case TARGET_XENON: return str_fmt("%s/undertale/undertale.pak", out);
        case TARGET_NDS: return str_fmt("%s/undertale/undertale.pak", out);
        case TARGET_DESKTOP: return str_ends_with_ci(out, ".pak") ? xstrdup(out) : path_join(out, "undertale.pak");
        default: return NULL;
    }
}

static uint32_t rd32le(const uint8_t* p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }

static void wr32le(uint8_t* p, uint32_t v) {
    for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (8 * i));
}

static uint16_t nds_crc16(const uint8_t* p, size_t n) {
    uint16_t crc = 0xFFFF;
    for (size_t i = 0; i < n; i++) {
        crc ^= p[i];
        for (int k = 0; k < 8; k++) crc = (uint16_t)(crc & 1 ? (crc >> 1) ^ 0xA001 : crc >> 1);
    }
    return crc;
}

static int nds_brand(Buf* rom, const Games* g) {
    if (rom->len < 0x200 || nds_crc16(rom->data, 0x15E) != (uint16_t)(rom->data[0x15E] | (rom->data[0x15F] << 8))) {
        fprintf(stderr, "error: the DS engine is not a valid .nds\n");
        return 0;
    }
    uint8_t banner[0x840];
    assets_build_nds_banner(g, banner);
    uint32_t at = rd32le(rom->data + 0x68);
    if (!at || (size_t)at + sizeof banner > rom->len) {
        while (rom->len % 0x200) buf_put(rom, "\0", 1);
        at = (uint32_t)rom->len;
        buf_zero(rom, sizeof banner);
        wr32le(rom->data + 0x68, at);
        wr32le(rom->data + 0x80, (uint32_t)rom->len);
        uint16_t crc = nds_crc16(rom->data, 0x15E);
        rom->data[0x15E] = (uint8_t)crc;
        rom->data[0x15F] = (uint8_t)(crc >> 8);
    }
    memcpy(rom->data + at, banner, sizeof banner);
    const char* name = g->root[GAME_UNDERTALE] ? "Undertale" : "Deltarune";
    memset(rom->data, 0, 12);
    memcpy(rom->data, name, strlen(name));
    uint16_t crc = nds_crc16(rom->data, 0x15E);
    rom->data[0x15E] = (uint8_t)crc;
    rom->data[0x15F] = (uint8_t)(crc >> 8);
    return 1;
}

Package* package_open(const char* out, const char* engine_path, const Games* g, int usb) {
    Package* p = xcalloc(1, sizeof(Package));
    p->id = g_target->id;
    p->usb = usb && p->id == TARGET_PS2;
    p->out = xstrdup(out);
    p->both = games_count(g) > 1;
    p->title = xstrdup(games_title(g));
    p->prose = xstrdup(p->both ? "Undertale and Deltarune" : p->title);
    p->data_path = data_path(p->id, out, p->title, p->usb);
    int ok = p->data_path != NULL;
    switch (p->id) {
        case TARGET_PSP:
            ok = ok && load_psp(engine_path, &p->pbp);
            if (ok) assets_build_icons(g, &p->icon0, &p->pic1);
            if (ok && !snd0_build(g, PSP_SND0_RATE, PSP_SND0_SECONDS, &p->snd0)) log_msg("  no menu music found, the XMB stays silent");
            break;
        case TARGET_3DS:
            ok = ok && load_3ds(engine_path, &p->x3ds);
            if (ok) assets_build_smdh(g, &p->smdh);
            if (ok) load_forwarder(engine_path, &p->forwarder);
            if (ok && p->forwarder.len && p->smdh.len) banner_build(g, &p->banner);
            break;
        case TARGET_VITA:
            ok = ok && load_vita(engine_path, &p->eboot, &p->sfo) && retitle_vita(&p->sfo, p->title);
            ok = ok && assets_build_vita_art(g, &p->vpk.icon0, &p->vpk.bg, &p->vpk.startup);
            break;
        case TARGET_WII:
            ok = ok && read_engine(TARGET_WII, engine_path, &p->dol);
            ok = ok && assets_build_hbc_icon(g, &p->icon);
            break;
        case TARGET_WIIU:
            ok = ok && read_engine(TARGET_WIIU, engine_path, &p->rpx);
            if (ok && !wiiu_rpx_check(p->rpx.data, p->rpx.len)) {
                fprintf(stderr, "error: the Wii U engine is not a valid .rpx\n");
                ok = 0;
            }
            ok = ok && assets_build_wiiu_art(g, &p->wuhb.icon, &p->wuhb.tv, &p->wuhb.drc);
            if (ok) wiiu_meta(p, &p->wuhb.meta);
            break;
        case TARGET_PS3:
            p->ps3.content_id = PS3_CONTENT_ID;
            ok = ok && read_engine(TARGET_PS3, engine_path, &p->ps3.eboot);
            ok = ok && assets_build_ps3_art(g, &p->ps3.icon0, &p->ps3.pic1);
            if (ok) ps3_sfo(p, &p->ps3.sfo);
            if (ok && !snd0_build(g, PS3_SND0_RATE, PS3_SND0_SECONDS, &p->ps3.snd0)) log_msg("  no menu music found, the package has no XMB music");
            break;
        case TARGET_PS2:
            ok = ok && read_engine(TARGET_PS2, engine_path, &p->elf);
            if (ok && !ps2_elf_check(p->elf.data, p->elf.len)) {
                fprintf(stderr, "error: the PS2 engine is not a valid PS2 ELF\n");
                ok = 0;
            }
            ok = ok && assets_build_ps2_icon(g, &p->icon_sys, &p->icon_icn);
            break;
        case TARGET_XENON:
            ok = ok && read_engine(TARGET_XENON, engine_path, &p->elf);
            if (ok && !xenon_elf_check(p->elf.data, p->elf.len)) {
                fprintf(stderr, "error: the Xbox 360 engine is not a valid XeLL ELF\n");
                ok = 0;
            }
            break;
        case TARGET_NDS:
            ok = ok && read_engine(TARGET_NDS, engine_path, &p->nds) && nds_brand(&p->nds, g);
            break;
        case TARGET_DESKTOP: break;
        default: ok = 0; break;
    }
    if (!ok) {
        package_free(p);
        return NULL;
    }
    return p;
}

const char* package_data_path(const Package* p) { return p->data_path; }

void package_add_entries(Package* p, Pak* pak) {
    if (p->id != TARGET_PS2) return;
    pak_add(pak, "ps2/icon.sys", p->icon_sys.data, p->icon_sys.len);
    pak_add(pak, "ps2/icon.icn", p->icon_icn.data, p->icon_icn.len);
}

int package_write_head(Package* p, FILE* f, uint64_t* pak_at) {
    *pak_at = 0;
    if (p->id == TARGET_PS3) return ps3pkg_write_head(&p->ps3, f, pak_at);
    if (p->id == TARGET_PS2 && !p->usb) {
        char* volume = volume_id(p->title);
        int ok = ps2_iso_write_head(f, volume, p->elf.data, p->elf.len, pak_at);
        free(volume);
        return ok;
    }
    return 1;
}

int package_write_tail(Package* p, FILE* f, uint64_t pak_at, uint64_t pak_len) {
    (void)pak_at;
    p->pak_len = pak_len;
    if (p->id == TARGET_PS3) return ps3pkg_write_tail(f, pak_len);
    if (p->id == TARGET_PS2 && !p->usb) return ps2_iso_write_tail(f, (uint32_t)p->elf.len, pak_len);
    return 1;
}

int package_finish(Package* p) {
    if (p->id == TARGET_PSP) return write_eboot(p);
    if (p->id == TARGET_3DS) return write_3dsx(p);
    if (p->id == TARGET_VITA) {
        p->vpk.eboot = p->eboot.data;
        p->vpk.eboot_len = p->eboot.len;
        p->vpk.sfo = p->sfo.data;
        p->vpk.sfo_len = p->sfo.len;
        char* vpk = str_fmt("%s/%s.vpk", p->out, p->title);
        int ok = vpk_write(vpk, &p->vpk);
        if (!ok) fprintf(stderr, "error: cannot write %s\n", vpk);
        p->summary = str_fmt("%s and %s", vpk, p->data_path);
        free(vpk);
        return ok;
    }
    if (p->id == TARGET_WII) {
        char* dir = path_parent(p->data_path);
        char* dol = path_join(dir, "boot.dol");
        char* meta = path_join(dir, "meta.xml");
        char* icon = path_join(dir, "icon.png");
        char* xml = wii_meta(p);
        int ok = file_write(dol, p->dol.data, p->dol.len) && file_write(meta, xml, strlen(xml)) && file_write(icon, p->icon.data, p->icon.len);
        if (!ok) fprintf(stderr, "error: cannot write the files in %s\n", dir);
        p->summary = dir;
        free(dol);
        free(meta);
        free(icon);
        free(xml);
        return ok;
    }
    if (p->id == TARGET_WIIU) {
        char* dir = path_parent(p->data_path);
        char* wuhb = path_join(dir, "undertale.wuhb");
        p->wuhb.rpx = p->rpx.data;
        p->wuhb.rpx_len = p->rpx.len;
        int ok = wuhb_write(wuhb, &p->wuhb);
        if (!ok) fprintf(stderr, "error: cannot write %s\n", wuhb);
        p->summary = dir;
        free(wuhb);
        return ok;
    }
    if (p->id == TARGET_PS3) {
        int ok = ps3pkg_finish(&p->ps3, p->data_path, p->pak_len, cpu_count());
        if (!ok) fprintf(stderr, "error: cannot finish %s\n", p->data_path);
        p->summary = xstrdup(p->data_path);
        return ok;
    }
    if (p->id == TARGET_PS2 && p->usb) {
        char* elf = side_path(p->data_path, PS2_ELF_NAME);
        int ok = file_write(elf, p->elf.data, p->elf.len);
        if (!ok) fprintf(stderr, "error: cannot write %s\n", elf);
        p->summary = path_parent(elf);
        free(elf);
        return ok;
    }
    if (p->id == TARGET_XENON) {
        char* elf = path_join(p->out, "xenon.elf");
        int ok = xenon_split(p->data_path, p->pak_len);
        if (!ok) fprintf(stderr, "error: cannot split %s into parts\n", p->data_path);
        ok = ok && file_write(elf, p->elf.data, p->elf.len);
        if (!ok) fprintf(stderr, "error: cannot write %s\n", elf);
        p->summary = str_fmt("%s and %s", elf, p->data_path);
        free(elf);
        return ok;
    }
    if (p->id == TARGET_NDS) {
        char* rom = path_join(p->out, "undertale.nds");
        int ok = file_write(rom, p->nds.data, p->nds.len);
        if (!ok) fprintf(stderr, "error: cannot write %s\n", rom);
        p->summary = str_fmt("%s and %s", rom, p->data_path);
        free(rom);
        return ok;
    }
    p->summary = xstrdup(p->data_path);
    return 1;
}

const char* package_summary(const Package* p) { return p->summary ? p->summary : p->data_path; }

void package_free(Package* p) {
    if (!p) return;
    free(p->out);
    free(p->data_path);
    free(p->summary);
    free(p->title);
    free(p->prose);
    pbp_free(&p->pbp);
    buf_free(&p->icon0);
    buf_free(&p->pic1);
    buf_free(&p->snd0);
    x3dsx_free(&p->x3ds);
    buf_free(&p->smdh);
    buf_free(&p->forwarder);
    buf_free(&p->banner);
    buf_free(&p->eboot);
    buf_free(&p->sfo);
    buf_free(&p->vpk.icon0);
    buf_free(&p->vpk.bg);
    buf_free(&p->vpk.startup);
    buf_free(&p->dol);
    buf_free(&p->icon);
    ps3pkg_free(&p->ps3);
    buf_free(&p->elf);
    buf_free(&p->icon_sys);
    buf_free(&p->icon_icn);
    buf_free(&p->rpx);
    buf_free(&p->nds);
    buf_free(&p->wuhb.meta);
    buf_free(&p->wuhb.icon);
    buf_free(&p->wuhb.tv);
    buf_free(&p->wuhb.drc);
    free(p);
}

const char* package_write_text(const Package* p) {
    if (p && p->id == TARGET_PS3) return "Writing the PS3 package";
    if (p && p->id == TARGET_PS2 && !p->usb) return "Writing the disc image";
    return "Writing the game data";
}

const char* package_finish_text(const Package* p) {
    switch (p->id) {
        case TARGET_PSP: return "Writing EBOOT.PBP";
        case TARGET_3DS: return "Writing undertale.3dsx";
        case TARGET_VITA: return "Writing the Vita package";
        case TARGET_WII: return "Writing boot.dol";
        case TARGET_WIIU: return "Writing undertale.wuhb";
        case TARGET_PS3: return "Sealing the PS3 package";
        case TARGET_PS2: return p->usb ? "Writing " PS2_ELF_NAME : "Finishing up";
        case TARGET_XENON: return "Writing xenon.elf";
        case TARGET_NDS: return "Writing undertale.nds";
        default: return "Finishing up";
    }
}

static int replace_file(const char* target, const Buf* data) {
    char* tmp = str_fmt("%s.tmp", target);
    int ok = file_write(tmp, data->data, data->len) && file_replace(tmp, target);
    if (!ok) remove(tmp);
    free(tmp);
    return ok;
}

static int update_psp(const char* target, const char* engine_path) {
    Buf old = {0};
    Pbp cur, eng;
    memset(&cur, 0, sizeof(cur));
    memset(&eng, 0, sizeof(eng));
    int ok = file_read(target, &old) && pbp_read(old.data, old.len, &cur) && load_psp(engine_path, &eng);
    buf_free(&old);
    if (ok) {
        buf_free(&cur.part[6]);
        cur.part[6] = eng.part[6];
        memset(&eng.part[6], 0, sizeof(Buf));
        char* tmp = str_fmt("%s.tmp", target);
        FILE* f = file_open(tmp, "wb");
        ok = f && pbp_write_head(&cur, f);
        if (f && fclose(f) != 0) ok = 0;
        ok = ok && file_replace(tmp, target);
        if (!ok) remove(tmp);
        free(tmp);
    }
    pbp_free(&cur);
    pbp_free(&eng);
    return ok;
}

static uint32_t le32(const uint8_t* p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

static int update_3ds(const char* target, const char* engine_path) {
    Buf old = {0}, smdh = {0};
    Exe3dsx eng;
    memset(&eng, 0, sizeof(eng));
    int ok = file_read(target, &old) && old.len >= 0x2C && (old.data[4] | old.data[5] << 8) >= 0x2C;
    uint32_t smdh_at = ok ? le32(old.data + 0x20) : 0, smdh_len = ok ? le32(old.data + 0x24) : 0;
    ok = ok && smdh_at + (uint64_t)smdh_len <= old.len;
    if (ok) buf_put(&smdh, old.data + smdh_at, smdh_len);
    buf_free(&old);
    ok = ok && load_3ds(engine_path, &eng);
    if (ok) {
        char* tmp = str_fmt("%s.tmp", target);
        FILE* f = file_open(tmp, "wb");
        ok = f && x3dsx_write(&eng, &smdh, f);
        if (f && fclose(f) != 0) ok = 0;
        ok = ok && file_replace(tmp, target);
        if (!ok) remove(tmp);
        free(tmp);
    }
    buf_free(&smdh);
    x3dsx_free(&eng);
    return ok;
}

static int update_vita(const char* target, const char* engine_path) {
    Buf eboot = {0}, sfo = {0};
    int ok = load_vita(engine_path, &eboot, &sfo) && vpk_replace_eboot(target, eboot.data, eboot.len);
    buf_free(&eboot);
    buf_free(&sfo);
    return ok;
}

static int update_raw(TargetId id, const char* target, const char* engine_path, int (*check)(const uint8_t*, size_t)) {
    Buf b = {0};
    int ok = read_engine(id, engine_path, &b);
    if (ok && check && !check(b.data, b.len)) {
        fprintf(stderr, "error: the %s engine is not valid\n", target_get(id)->console);
        ok = 0;
    }
    ok = ok && replace_file(target, &b);
    buf_free(&b);
    return ok;
}

int package_update_engine(const char* file, const char* engine_path) {
    FILE* f = file_open(file, "rb");
    uint8_t magic[20];
    if (!f || fread(magic, 1, sizeof(magic), f) != sizeof(magic)) {
        if (f) fclose(f);
        fprintf(stderr, "error: cannot read %s\n", file);
        return 2;
    }
    int iso = str_ends_with_ci(file, ".iso") && ps2_iso_is_iso(f);
    fclose(f);
    int elf = !memcmp(magic, "\x7f" "ELF", 4);
    int ok;
    if (!memcmp(magic, "\0PBP", 4)) {
        target_set(target_get(TARGET_PSP));
        ok = update_psp(file, engine_path);
    } else if (!memcmp(magic, "3DSX", 4)) {
        target_set(target_get(TARGET_3DS));
        ok = update_3ds(file, engine_path);
    } else if (magic[0] == 'P' && magic[1] == 'K' && magic[2] == 3 && magic[3] == 4) {
        target_set(target_get(TARGET_VITA));
        ok = update_vita(file, engine_path);
    } else if (ps3pkg_is_pkg(magic)) {
        target_set(target_get(TARGET_PS3));
        Buf eboot = {0};
        ok = read_engine(TARGET_PS3, engine_path, &eboot) && ps3pkg_replace_eboot(file, eboot.data, eboot.len, cpu_count());
        buf_free(&eboot);
    } else if (iso) {
        target_set(target_get(TARGET_PS2));
        Buf ps2 = {0};
        ok = read_engine(TARGET_PS2, engine_path, &ps2) && ps2_iso_replace_elf(file, ps2.data, ps2.len);
        buf_free(&ps2);
    } else if (wuhb_is_wuhb(magic)) {
        target_set(target_get(TARGET_WIIU));
        Buf rpx = {0};
        ok = read_engine(TARGET_WIIU, engine_path, &rpx) && wiiu_rpx_check(rpx.data, rpx.len) && wuhb_replace_rpx(file, rpx.data, rpx.len);
        buf_free(&rpx);
    } else if (elf && magic[5] == 1 && magic[18] == 8) {
        target_set(target_get(TARGET_PS2));
        ok = update_raw(TARGET_PS2, file, engine_path, ps2_elf_check);
    } else if (elf && str_ends_with_ci(file, ".elf")) {
        target_set(target_get(TARGET_XENON));
        ok = update_raw(TARGET_XENON, file, engine_path, xenon_elf_check);
    } else if (str_ends_with_ci(file, ".dol")) {
        target_set(target_get(TARGET_WII));
        ok = update_raw(TARGET_WII, file, engine_path, NULL);
    } else {
        fprintf(stderr, "error: %s is not a build this builder can update\n", file);
        return 2;
    }
    if (!ok) {
        fprintf(stderr, "error: cannot update the engine in %s\n", file);
        return 2;
    }
    log_msg("engine updated in %s", file);
    return 0;
}

const char* package_out_prompt(int usb) {
    switch (g_target->id) {
        case TARGET_VITA: return "Choose a folder to save it in (a .vpk file and a data folder will be created inside)";
        case TARGET_3DS: return "Choose where to save it: your SD card, or any folder (a 3ds folder will be created inside)";
        case TARGET_WII: return "Choose where to save it: your SD card or USB drive, or any folder (an apps folder will be created inside)";
        case TARGET_WIIU: return "Choose where to save it: your SD card, or any folder (a wiiu folder will be created inside)";
        case TARGET_PS3: return "Choose where to save it: a USB drive formatted as FAT32, or any folder (a .pkg file will be created inside)";
        case TARGET_PS2:
            if (usb) return "Choose where to save it: a USB drive formatted as FAT32, or any folder (an undertale folder will be created inside)";
            return "Choose where to save it: the DVD folder of your Open PS2 Loader drive, or any folder (an .iso file will be created inside)";
        case TARGET_XENON: return "Choose where to save it: a USB drive formatted as FAT32, or any folder (xenon.elf and an undertale folder will be created inside)";
        case TARGET_NDS: return "Choose where to save it: the root of your flashcart's or DSi's SD card, or any folder (undertale.nds and an undertale folder will be created inside)";
        default: return "Choose where to save it: your memory stick, or any folder (a PSP folder will be created inside)";
    }
}

char* package_done_message(const char* out, const char* title, int usb) {
    switch (g_target->id) {
        case TARGET_VITA:
            return str_fmt("Done!\n\nIn %s you will find %s.vpk and a data folder.\n\n1. Copy the data folder to ux0: on your Vita, so the game data ends up at "
                           "ux0:data/undertale/undertale.pak.\n2. Copy %s.vpk to the Vita and install it with VitaShell.",
                           out, title, title);
        case TARGET_WII:
            return str_fmt("Done!\n\nIf you picked your SD card or USB drive, %s is ready to play from the Homebrew Channel. Otherwise copy the apps "
                           "folder from\n%s\nto the root of your SD card or USB drive.",
                           title, out);
        case TARGET_WIIU:
            return str_fmt("Done!\n\nIf you picked your SD card, %s is ready to play from the Wii U Menu with Aroma. Otherwise copy the wiiu folder "
                           "from\n%s\nto the root of your SD card.",
                           title, out);
        case TARGET_PS3:
            return str_fmt("Done!\n\nIn %s you will find %s.pkg.\n\n1. Copy %s.pkg to the root of a FAT32 USB drive, if it is not on one "
                           "already.\n2. Plug the drive into your PS3 and install it from Package Manager, Install Package Files, on the "
                           "XMB. You need a PS3 running CFW or PS3HEN.\n3. %s then shows up under Game. You can delete %s.pkg "
                           "afterwards.",
                           out, title, title, title, title);
        case TARGET_PS2:
            if (usb)
                return str_fmt("Done!\n\nIn %s you will find an undertale folder.\n\n1. Copy it to the root of a FAT32 USB drive, if it is not on one "
                               "already.\n2. Plug the drive into your PS2 and start undertale/" PS2_ELF_NAME " with uLaunchELF. Saves go to the "
                               "memory card in slot 1.",
                               out);
            return str_fmt("Done!\n\nIn %s you will find %s.iso.\n\nPut it in the DVD folder of the USB drive, hard drive or network share you use with "
                           "Open PS2 Loader and start %s from its game list. Saves go to the memory card in slot 1. In PCSX2, open %s.iso with "
                           "Start File.",
                           out, title, title, title);
        case TARGET_XENON:
            return str_fmt("Done!\n\nIn %s you will find xenon.elf and an undertale folder.\n\n1. Copy both to the root of a FAT32 USB drive, if they are "
                           "not on one already.\n2. Plug the drive into an Xbox 360 with RGH or JTAG and boot XeLL. It loads xenon.elf from the drive "
                           "and %s starts. Saves go to the undertale folder on the drive.",
                           out, title);
        case TARGET_NDS:
            return str_fmt("Done!\n\nIn %s you will find undertale.nds and an undertale folder.\n\nIf you picked the root of your SD card, %s is ready to "
                           "start from your flashcart's menu or TWiLight Menu++. Otherwise copy both to the root of the card, so the game data ends up at "
                           "/undertale/undertale.pak.",
                           out, title);
        case TARGET_3DS: {
            char* cia = str_fmt("%s/3ds/undertale/undertale.cia", out);
            int has_cia = file_exists(cia);
            free(cia);
            if (!has_cia)
                return str_fmt("Done!\n\nIf you picked your SD card, %s is ready to play from the Homebrew Launcher. Otherwise copy the 3ds folder "
                               "from\n%s\nto the root of your SD card.",
                               title, out);
            return str_fmt("Done!\n\nIf you picked your SD card, %s is ready to play from the Homebrew Launcher. Otherwise copy the 3ds folder from\n%s\nto "
                           "the root of your SD card.\n\nTo start %s from the HOME Menu instead, install 3ds/undertale/undertale.cia once with FBI. It "
                           "needs Luma3DS and the Homebrew Launcher loader CIA, and opens the undertale.3dsx on your SD card, so leave that where it "
                           "is.",
                           title, out, title);
        }
        default:
            return str_fmt("Done!\n\nIf you picked your memory stick, %s is ready to play. Otherwise copy the PSP folder from\n%s\nto the root of your "
                           "memory stick.",
                           title, out);
    }
}
