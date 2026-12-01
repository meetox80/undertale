#include "ptxt.h"

#include <stdlib.h>
#include <string.h>

#include "util.h"

#define PTXT_VERSION 1
#define PTXT_BLOCK 64
#define MIN_ENTRIES 500
#define MAX_TABLES 16
#define HEAD 16
#define STEP 44
#define OP_CONV 0x07
#define OP_POP 0x45
#define OP_POPZ 0x9E
#define OP_PUSH 0xC0
#define OP_PUSHGLB 0xC2
#define OP_CALL 0xD9
#define T_VARIABLE 5
#define T_STRING 6
#define INST_GLOBAL (-5)

typedef struct {
    char* key;
    char* val;
    uint32_t klen, vlen, hash, order;
} Pair;

typedef struct {
    int kind;
    char* name;
    char* var;
    Pair* pairs;
    uint32_t n, cap;
} Table;

typedef struct {
    const uint8_t* s;
    uint32_t len;
} Name;

static uint32_t rd32(const uint8_t* p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }

static void wr32(uint8_t* p, uint32_t v) {
    for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (8 * i));
}

static uint32_t fnv(const char* s, uint32_t n) {
    uint32_t h = 2166136261u;
    for (uint32_t i = 0; i < n; i++) {
        h ^= (uint8_t)s[i];
        h *= 16777619u;
    }
    return h;
}

static void table_add(Table* t, char* key, uint32_t klen, char* val, uint32_t vlen) {
    if (klen > 0xFFFF) fatal("%s: a text key is longer than 65535 bytes", t->name);
    if (t->n == t->cap) {
        t->cap = t->cap ? t->cap * 2 : 1024;
        t->pairs = xrealloc(t->pairs, sizeof(Pair) * t->cap);
    }
    t->pairs[t->n] = (Pair){key, val, klen, vlen, fnv(key, klen), t->n};
    t->n++;
}

static void table_free(Table* t) {
    for (uint32_t i = 0; i < t->n; i++) {
        free(t->pairs[i].key);
        free(t->pairs[i].val);
    }
    free(t->pairs);
    free(t->name);
    free(t->var);
}

static int cmp_pair(const void* a, const void* b) {
    const Pair* x = a;
    const Pair* y = b;
    if (x->hash != y->hash) return x->hash < y->hash ? -1 : 1;
    return x->order < y->order ? -1 : x->order > y->order;
}

static void table_sort(Table* t) {
    qsort(t->pairs, t->n, sizeof(Pair), cmp_pair);
    uint32_t kept = 0;
    for (uint32_t i = 0; i < t->n; i++) {
        Pair p = t->pairs[i];
        int dup = 0;
        for (uint32_t j = kept; j > 0 && t->pairs[j - 1].hash == p.hash && !dup; j--) {
            dup = t->pairs[j - 1].klen == p.klen && !memcmp(t->pairs[j - 1].key, p.key, p.klen);
        }
        if (dup) {
            free(p.key);
            free(p.val);
            continue;
        }
        t->pairs[kept++] = p;
    }
    t->n = kept;
}

static int blob_name(const Win* w, uint32_t ptr, Name* out) {
    if (ptr < 4 || ptr >= w->data.len) return 0;
    uint32_t n = rd32(w->data.data + ptr - 4);
    if ((size_t)ptr + n > w->data.len) return 0;
    out->s = w->data.data + ptr;
    out->len = n;
    return 1;
}

static int name_is(Name n, const char* want) { return n.s && n.len == strlen(want) && !memcmp(n.s, want, n.len); }

static void walk_refs(const Win* w, Name name, int64_t first, uint32_t occ, size_t from, size_t to, Name* out) {
    int64_t at = first;
    for (uint32_t k = 0; k < occ && at >= 0 && (size_t)at + 8 <= w->data.len; k++) {
        if ((size_t)at >= from && (size_t)at < to) out[((size_t)at - from) / 4] = name;
        uint32_t next = rd32(w->data.data + at + 4) & 0x07FFFFFFu;
        if (!next) break;
        at += next;
    }
}

static Name* region_names(const Win* w, size_t from, size_t to) {
    Name* out = xcalloc((to - from) / 4 + 1, sizeof(Name));
    const WinChunk* vc = win_chunk(w, "VARI");
    const WinChunk* fc = win_chunk(w, "FUNC");
    if (vc) {
        size_t head = w->bytecode >= 15 ? 12 : 0;
        size_t n = vc->len > head ? (vc->len - head) / 20 : 0;
        for (size_t i = 0; i < n; i++) {
            const uint8_t* e = w->data.data + vc->at + head + i * 20;
            Name name;
            if (blob_name(w, rd32(e), &name)) walk_refs(w, name, (int32_t)rd32(e + 16), rd32(e + 12), from, to, out);
        }
    }
    if (fc && fc->len >= 4) {
        uint32_t n = rd32(w->data.data + fc->at);
        for (uint32_t i = 0; i < n && 4 + (i + 1) * 12 <= fc->len; i++) {
            const uint8_t* e = w->data.data + fc->at + 4 + i * 12;
            int64_t first = (int32_t)rd32(e + 8);
            if (w->bytecode >= 17) first -= 4;
            Name name;
            if (blob_name(w, rd32(e), &name)) walk_refs(w, name, first, rd32(e + 4), from, to, out);
        }
    }
    return out;
}

static int is_push_string(uint32_t ins) { return (ins >> 24) == OP_PUSH && ((ins >> 16) & 15) == T_STRING; }

static int is_push_var(uint32_t ins) {
    uint32_t op = ins >> 24;
    return (op == OP_PUSHGLB || op == OP_PUSH) && ((ins >> 16) & 15) == T_VARIABLE;
}

static int script_shape(const uint8_t* c, uint32_t len) {
    if (len < HEAD + MIN_ENTRIES * STEP || (len - HEAD) % STEP) return 0;
    if ((rd32(c) >> 24) != OP_CALL || (rd32(c + 8) >> 24) != OP_POP || (int16_t)(rd32(c + 8) & 0xFFFF) != INST_GLOBAL) return 0;
    for (uint32_t at = HEAD; at < len; at += STEP) {
        const uint8_t* p = c + at;
        if (!is_push_string(rd32(p)) || (rd32(p + 8) >> 24) != OP_CONV) return 0;
        if (!is_push_string(rd32(p + 12)) || (rd32(p + 20) >> 24) != OP_CONV) return 0;
        if (!is_push_var(rd32(p + 24))) return 0;
        if ((rd32(p + 32) >> 24) != OP_CALL || (rd32(p + 32) & 0xFFFF) != 3 || (rd32(p + 40) >> 24) != OP_POPZ) return 0;
    }
    return 1;
}

static char* string_copy(const Win* w, uint32_t index, uint32_t* len) {
    const WinChunk* sc = win_chunk(w, "STRG");
    if (!sc || index >= rd32(w->data.data + sc->at)) return NULL;
    uint32_t p = rd32(w->data.data + sc->at + 4 + (size_t)index * 4);
    Name n;
    if (!blob_name(w, p + 4, &n)) return NULL;
    *len = n.len;
    return xstrndup((const char*)n.s, n.len);
}

static int script_table(const Win* w, Name code, size_t at, uint32_t len, Table* t) {
    const uint8_t* c = w->data.data + at;
    Name* names = region_names(w, at, at + len);
    Name var = names[2];
    int ok = name_is(names[0], "ds_map_create") && var.s;
    for (uint32_t k = HEAD; ok && k < len; k += STEP) {
        Name v = names[(k + 24) / 4];
        ok = name_is(names[(k + 32) / 4], "ds_map_add") && v.s && v.len == var.len && !memcmp(v.s, var.s, var.len);
    }
    if (ok) {
        t->kind = 0;
        t->name = xstrndup((const char*)code.s, code.len);
        t->var = xstrndup((const char*)var.s, var.len);
        for (uint32_t k = HEAD; ok && k < len; k += STEP) {
            uint32_t vlen = 0, klen = 0;
            char* val = string_copy(w, rd32(c + k + 4), &vlen);
            char* key = string_copy(w, rd32(c + k + 16), &klen);
            ok = val && key;
            if (ok) table_add(t, key, klen, val, vlen);
            else {
                free(val);
                free(key);
            }
        }
    }
    free(names);
    return ok;
}

static int find_scripts(const Win* w, Table* tables, int n) {
    const WinChunk* cc = win_chunk(w, "CODE");
    if (!cc || w->bytecode < 15) return n;
    uint32_t ncodes;
    uint32_t* ptrs = win_list(w, cc->at, &ncodes);
    for (uint32_t i = 0; i < ncodes && n < MAX_TABLES; i++) {
        uint32_t p = ptrs[i];
        uint32_t len = win_u32(w, p + 4);
        int64_t at = (int64_t)p + 12 + (int32_t)win_u32(w, p + 12);
        if (win_u32(w, p + 16) || at < 0 || (uint64_t)at + len > w->data.len) continue;
        if (!script_shape(w->data.data + at, len)) continue;
        Name code;
        if (!blob_name(w, win_u32(w, p), &code)) continue;
        Table t = {0};
        if (script_table(w, code, (size_t)at, len, &t)) tables[n++] = t;
        else table_free(&t);
    }
    free(ptrs);
    return n;
}

static void skip_space(const uint8_t* s, size_t n, size_t* i) {
    while (*i < n && (s[*i] == ' ' || s[*i] == '\t' || s[*i] == '\r' || s[*i] == '\n')) (*i)++;
}

static int hex4(const uint8_t* s, size_t n, size_t i, uint32_t* out) {
    if (i + 4 > n) return 0;
    uint32_t v = 0;
    for (int k = 0; k < 4; k++) {
        uint8_t c = s[i + k];
        int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (d < 0) return 0;
        v = v * 16 + (uint32_t)d;
    }
    *out = v;
    return 1;
}

static void put_utf8(Buf* b, uint32_t c) {
    if (c < 0x80) {
        buf_u8(b, (uint8_t)c);
    } else if (c < 0x800) {
        buf_u8(b, (uint8_t)(0xC0 | (c >> 6)));
        buf_u8(b, (uint8_t)(0x80 | (c & 63)));
    } else if (c < 0x10000) {
        buf_u8(b, (uint8_t)(0xE0 | (c >> 12)));
        buf_u8(b, (uint8_t)(0x80 | ((c >> 6) & 63)));
        buf_u8(b, (uint8_t)(0x80 | (c & 63)));
    } else {
        buf_u8(b, (uint8_t)(0xF0 | (c >> 18)));
        buf_u8(b, (uint8_t)(0x80 | ((c >> 12) & 63)));
        buf_u8(b, (uint8_t)(0x80 | ((c >> 6) & 63)));
        buf_u8(b, (uint8_t)(0x80 | (c & 63)));
    }
}

static char* json_string(const uint8_t* s, size_t n, size_t* i, uint32_t* len) {
    if (*i >= n || s[*i] != '"') return NULL;
    (*i)++;
    Buf b = {0};
    while (*i < n && s[*i] != '"') {
        uint8_t c = s[(*i)++];
        if (c != '\\') {
            buf_u8(&b, c);
            continue;
        }
        if (*i >= n) break;
        uint8_t e = s[(*i)++];
        if (e == 'n') buf_u8(&b, '\n');
        else if (e == 't') buf_u8(&b, '\t');
        else if (e == 'r') buf_u8(&b, '\r');
        else if (e == 'b') buf_u8(&b, '\b');
        else if (e == 'f') buf_u8(&b, '\f');
        else if (e == 'u') {
            uint32_t u, low;
            if (!hex4(s, n, *i, &u)) {
                buf_free(&b);
                return NULL;
            }
            *i += 4;
            if (u >= 0xD800 && u < 0xDC00 && *i + 2 <= n && s[*i] == '\\' && s[*i + 1] == 'u' && hex4(s, n, *i + 2, &low) && low >= 0xDC00 && low < 0xE000) {
                u = 0x10000 + ((u - 0xD800) << 10) + (low - 0xDC00);
                *i += 6;
            }
            put_utf8(&b, u);
        } else {
            buf_u8(&b, e);
        }
    }
    if (*i >= n) {
        buf_free(&b);
        return NULL;
    }
    (*i)++;
    *len = (uint32_t)b.len;
    char* out = xstrndup(b.data ? (const char*)b.data : "", b.len);
    buf_free(&b);
    return out;
}

static int json_table(const Buf* in, Table* t) {
    const uint8_t* s = in->data;
    size_t n = in->len, i = n >= 3 && !memcmp(s, "\xEF\xBB\xBF", 3) ? 3 : 0;
    skip_space(s, n, &i);
    if (i >= n || s[i++] != '{') return 0;
    for (;;) {
        skip_space(s, n, &i);
        if (i < n && s[i] == '}') return 1;
        uint32_t klen = 0, vlen = 0;
        char* key = json_string(s, n, &i, &klen);
        skip_space(s, n, &i);
        if (!key || i >= n || s[i++] != ':') {
            free(key);
            return 0;
        }
        skip_space(s, n, &i);
        char* val = json_string(s, n, &i, &vlen);
        if (!val) {
            free(key);
            return 0;
        }
        table_add(t, key, klen, val, vlen);
        skip_space(s, n, &i);
        if (i < n && s[i] == ',') i++;
    }
}

static int cmp_name(const void* a, const void* b) { return strcmp(*(char* const*)a, *(char* const*)b); }

static int find_json(const char* win_path, Table* tables, int n) {
    char* parent = path_parent(win_path);
    char* dir = path_join(parent, "lang");
    free(parent);
    if (dir_exists(dir)) {
        int count = 0;
        char** list = dir_list(dir, &count);
        if (count > 1) qsort(list, (size_t)count, sizeof(char*), cmp_name);
        for (int i = 0; i < count && n < MAX_TABLES; i++) {
            if (!str_ends_with_ci(list[i], ".json")) continue;
            char* path = path_join(dir, list[i]);
            Buf in = {0};
            Table t = {0};
            t.kind = 1;
            t.name = str_fmt("lang/%s", list[i]);
            t.var = xstrdup("");
            if (file_read(path, &in) && json_table(&in, &t)) tables[n++] = t;
            else table_free(&t);
            buf_free(&in);
            free(path);
        }
        str_list_free(list, count);
    }
    free(dir);
    return n;
}

static void put_name(Buf* out, const char* s) {
    size_t n = strlen(s);
    buf_u16(out, (uint16_t)n);
    buf_put(out, s, n);
}

static void write_tables(Buf* out, Table* tables, int n) {
    buf_u32(out, PTXT_VERSION);
    buf_u32(out, (uint32_t)n);
    size_t head = out->len;
    buf_zero(out, (size_t)n * 24);
    for (int i = 0; i < n; i++) {
        Table* t = &tables[i];
        table_sort(t);
        size_t name_at = out->len;
        put_name(out, t->name);
        size_t var_at = out->len;
        put_name(out, t->var);
        while (out->len % 4) buf_u8(out, 0);
        size_t records = out->len;
        buf_zero(out, (size_t)t->n * 8);
        size_t index = out->len;
        buf_zero(out, (size_t)((t->n + PTXT_BLOCK - 1) / PTXT_BLOCK) * 4);
        for (uint32_t k = 0; k < t->n; k++) {
            const Pair* p = &t->pairs[k];
            size_t entry = out->len;
            buf_u16(out, (uint16_t)p->klen);
            buf_u32(out, p->vlen);
            buf_put(out, p->key, p->klen);
            buf_put(out, p->val, p->vlen);
            wr32(out->data + records + (size_t)k * 8, p->hash);
            wr32(out->data + records + (size_t)k * 8 + 4, (uint32_t)entry);
            if (!(k % PTXT_BLOCK)) wr32(out->data + index + (size_t)(k / PTXT_BLOCK) * 4, p->hash);
        }
        uint8_t* h = out->data + head + (size_t)i * 24;
        wr32(h, (uint32_t)t->kind);
        wr32(h + 4, (uint32_t)name_at);
        wr32(h + 8, (uint32_t)var_at);
        wr32(h + 12, t->n);
        wr32(h + 16, (uint32_t)records);
        wr32(h + 20, (uint32_t)index);
    }
    while (out->len % 4) buf_u8(out, 0);
}

int ptxt_build(const Win* w, const char* win_path, Buf* out) {
    Table tables[MAX_TABLES];
    int n = find_scripts(w, tables, 0);
    n = find_json(win_path, tables, n);
    if (n) write_tables(out, tables, n);
    for (int i = 0; i < n; i++) {
        log_msg("%s: %u texts from %s are read from the card", win_path, tables[i].n, tables[i].name);
        table_free(&tables[i]);
    }
    return n;
}
