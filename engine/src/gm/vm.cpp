#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <new>
#include <unordered_map>
#include <unordered_set>

#include "../core/bytes.h"
#include "../platform/crumb.h"
#include "../platform/hot.h"
#include "../platform/platform.h"
#include "draw.h"
#include "runtime.h"
#include "sound.h"

namespace gm {

enum Op : uint8_t {
    OP_CONV = 0x07,
    OP_MUL = 0x08,
    OP_DIV = 0x09,
    OP_REM = 0x0A,
    OP_MOD = 0x0B,
    OP_ADD = 0x0C,
    OP_SUB = 0x0D,
    OP_AND = 0x0E,
    OP_OR = 0x0F,
    OP_XOR = 0x10,
    OP_NEG = 0x11,
    OP_NOT = 0x12,
    OP_SHL = 0x13,
    OP_SHR = 0x14,
    OP_CMP = 0x15,
    OP_POP = 0x45,
    OP_PUSHI = 0x84,
    OP_DUP = 0x86,
    OP_CALLV = 0x99,
    OP_RET = 0x9C,
    OP_EXIT = 0x9D,
    OP_POPZ = 0x9E,
    OP_B = 0xB6,
    OP_BT = 0xB7,
    OP_BF = 0xB8,
    OP_PUSHENV = 0xBA,
    OP_POPENV = 0xBB,
    OP_PUSH = 0xC0,
    OP_PUSHLOC = 0xC1,
    OP_PUSHGLB = 0xC2,
    OP_PUSHBLTN = 0xC3,
    OP_FUSED_FIRST = 0xE0,
    OP_FUSED_LAST = 0xE3,
    OP_CALL = 0xD9,
    OP_BREAK = 0xFF,
};

enum Type : uint8_t { T_DOUBLE = 0, T_FLOAT = 1, T_INT = 2, T_LONG = 3, T_BOOL = 4, T_VAR = 5, T_STRING = 6, T_FUNC = 9, T_SHORT = 15 };

static const uint8_t SIZE[16] = {8, 4, 4, 8, 4, 16, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4};

enum VarClass : uint32_t { VC_NORMAL = 0, VC_BUILTIN = 1, VC_LOCAL = 2 };

constexpr uint32_t VT_ARRAY = 0x00;
constexpr uint32_t VT_MULTI = 0x10;
constexpr uint32_t VT_STACKTOP = 0x80;
constexpr uint32_t VT_MULTIPOP = 0x90;

static std::vector<std::unordered_map<int, int>> g_local_ids;

struct LocalList {
    bool built = false;
    std::vector<std::pair<int, int>> ids;
};
static std::vector<LocalList> g_local_list;

enum Ext : int16_t {
    X_CHKINDEX = -1,
    X_PUSHAF = -2,
    X_POPAF = -3,
    X_PUSHAC = -4,
    X_SETOWNER = -5,
    X_ISSTATICOK = -6,
    X_SETSTATIC = -7,
    X_SAVEAREF = -8,
    X_RESTOREAREF = -9,
    X_CHKNULLISH = -10,
    X_PUSHREF = -11,
};

struct FuncRef {
    std::string name;
    Builtin native = nullptr;
    int script = -1;
};

VarInfo g_vars;
static std::vector<FuncRef> g_funcs;
static std::unordered_map<std::string, int> g_func_index;
static std::vector<int> g_script_func;
#if defined(__NDS__)
static std::unordered_map<int, String*> g_consts;
static int g_const_count = 0;
#else
static std::vector<String*> g_consts;
#endif
struct ConstSlot {
    int index;
    String* s;
};
static ConstSlot g_const_cache[256];
static void const_cache_reset() {
    for (ConstSlot& c : g_const_cache) c = {-1, nullptr};
}
static const int16_t* g_boff = nullptr;
static int g_boff_count = 0;
static std::vector<Native> g_natives;
static std::vector<int> g_native_index;
static std::vector<int> g_builtin_var;
static std::unordered_map<int, Instance*> g_statics;
static int g_static_count = 0;
static std::vector<uint8_t> g_static_ok;
static int64_t g_owner = 0;

#if defined(__NDS__)
constexpr int STACK = 768;
#define PORT_FAST_DATA __attribute__((section(".dtcm.vm")))
#else
constexpr int STACK = 32768;
#define PORT_FAST_DATA
#endif
static Value g_stack[STACK] PORT_FAST_DATA;
static uint8_t g_size[STACK] PORT_FAST_DATA;
static int g_sp PORT_FAST_DATA = 0;
static int g_floor PORT_FAST_DATA = 0;
static int g_depth = 0;
static std::vector<std::pair<int, uint32_t>> g_where;

static uint32_t name_hash(std::string_view s) {
    uint32_t h = 2166136261u;
    for (char c : s) h = (h ^ (uint8_t)c) * 16777619u;
    return h;
}

int VarNames::find(std::string_view s) const {
    if (m_table.empty()) return -1;
    size_t mask = m_table.size() - 1;
    for (size_t i = name_hash(s) & mask;; i = (i + 1) & mask) {
        int e = m_table[i];
        if (!e) return -1;
        if ((*this)[e - 1] == s) return e - 1;
    }
}

const char* VarNames::store(std::string_view s) {
    constexpr size_t BLOCK = 4096;
    size_t need = s.size() + 1;
    if (need > m_left) {
        size_t size = need > BLOCK ? need : BLOCK;
        m_blocks.push_back(new char[size]);
        m_at = m_blocks.back();
        m_left = size;
    }
    char* out = m_at;
    std::memcpy(out, s.data(), s.size());
    out[s.size()] = 0;
    m_at += need;
    m_left -= need;
    return out;
}

void VarNames::grow() {
    size_t cap = m_table.empty() ? 1024 : m_table.size() * 2;
    while ((m_entries.size() + 1) * 4 > cap * 3) cap *= 2;
    std::vector<int> table(cap, 0);
    size_t mask = cap - 1;
    for (size_t k = 0; k < m_entries.size(); k++) {
        size_t i = name_hash((*this)[(int)k]) & mask;
        while (table[i]) i = (i + 1) & mask;
        table[i] = (int)k + 1;
    }
    m_table.swap(table);
}

int VarNames::add(std::string_view s) {
    if ((m_entries.size() + 1) * 4 > m_table.size() * 3) grow();
    if (m_entries.size() == m_entries.capacity()) m_entries.reserve(m_entries.size() + m_entries.size() / 8 + 64);
    int id = (int)m_entries.size();
    m_entries.push_back({store(s), (uint32_t)s.size()});
    size_t mask = m_table.size() - 1;
    size_t i = name_hash(s) & mask;
    while (m_table[i]) i = (i + 1) & mask;
    m_table[i] = id + 1;
    return id;
}

int var_id(const std::string& name) {
    int id = g_vars.names.find(name);
    if (id >= 0) return id;
    id = g_vars.names.add(name);
    if (g_vars.builtin.size() == g_vars.builtin.capacity()) g_vars.builtin.reserve(g_vars.builtin.size() + g_vars.builtin.size() / 8 + 64);
    g_vars.builtin.push_back(builtin_id(name));
    return id;
}

static void vm_natives(std::vector<Native>& out);

const Native* find_native(const std::string& name) {
    if (g_natives.empty()) {
        register_natives(g_natives);
        vm_natives(g_natives);
        g_native_index.resize(g_natives.size());
        for (size_t i = 0; i < g_natives.size(); i++) g_native_index[i] = (int)i;
        std::sort(g_native_index.begin(), g_native_index.end(), [](int a, int b) {
            int c = std::strcmp(g_natives[a].name, g_natives[b].name);
            return c != 0 ? c < 0 : a > b;
        });
        auto last = std::unique(g_native_index.begin(), g_native_index.end(), [](int a, int b) { return std::strcmp(g_natives[a].name, g_natives[b].name) == 0; });
        g_native_index.erase(last, g_native_index.end());
        std::vector<int>(g_native_index).swap(g_native_index);
    }
    auto it = std::lower_bound(g_native_index.begin(), g_native_index.end(), name, [](int a, const std::string& n) { return std::strcmp(g_natives[a].name, n.c_str()) < 0; });
    return it != g_native_index.end() && name == g_natives[*it].name ? &g_natives[*it] : nullptr;
}

int function_count() { return (int)g_funcs.size(); }

int function_index(const std::string& name) {
    auto it = g_func_index.find(name);
    if (it != g_func_index.end()) return it->second;
    FuncRef f;
    f.name = name;
    for (size_t i = 0; i < g_game->scripts.size(); i++) {
        if (g_game->scripts[i].name == name) {
            f.script = (int)i;
            break;
        }
    }
    if (f.script < 0) {
        const Native* n = find_native(name);
        if (!n) return -1;
        f.native = n->fn;
    }
    int idx = (int)g_funcs.size();
    g_funcs.push_back(f);
    g_func_index[name] = idx;
    return idx;
}

int script_function(int script) {
    if (script < 0 || script >= (int)g_game->scripts.size()) return -1;
    if ((int)g_script_func.size() < (int)g_game->scripts.size()) g_script_func.resize(g_game->scripts.size(), -1);
    int& f = g_script_func[script];
    if (f < 0) {
        auto it = g_func_index.find(g_game->scripts[script].name);
        if (it != g_func_index.end()) {
            f = it->second;
        } else {
            FuncRef r;
            r.name = g_game->scripts[script].name;
            r.script = script;
            f = (int)g_funcs.size();
            g_funcs.push_back(r);
            g_func_index[r.name] = f;
        }
    }
    return f;
}

const std::string& function_name(int fn) {
    static const std::string none;
    return fn >= 0 && fn < (int)g_funcs.size() ? g_funcs[fn].name : none;
}

static inline uint32_t word(const uint8_t* p) { return bytes::le32(p); }

static inline uint32_t iword(const uint8_t* p) {
#if defined(__NDS__)
    return *(const uint32_t*)__builtin_assume_aligned(p, 4);
#else
    return bytes::le32(p);
#endif
}

static std::string blob_string(Game& g, uint32_t ptr) { return string_ref(g, ptr); }

void retain_struct(Instance* o) { o->refs++; }

void release_struct(Instance* o) {
    if (--o->refs == 0) delete o;
}

Instance* new_struct() {
    Instance* s = new Instance();
    s->is_struct = true;
    s->id = 0;
    s->object = -1;
    s->visible = false;
    return s;
}

std::string struct_string(Instance* o) {
    if (o == &R->global_self) return "global";
    std::string out = "{ ";
    bool first = true;
    o->vars.each([&](int key, const Value& v) {
        if (!first) out += ", ";
        first = false;
        out += std::string(g_vars.names[key]) + " : " + (v.is_str() ? "\"" + v.s->s + "\"" : to_string(v));
    });
    return out + " }";
}

std::string method_string(Method* m) { return "function " + function_name(m->fn); }

static Instance* static_of(int code) {
    if (code < 0 || code >= g_static_count) return nullptr;
    Instance*& s = g_statics[code];
    if (!s) {
        s = new_struct();
        s->refs = 1;
    }
    return s;
}

#if defined(__NDS__)
namespace {
void pager_reset();
}
#endif

void unlink_game() {
    g_local_list.clear();
#if defined(__NDS__)
    pager_reset();
#endif
    for (auto& kv : g_statics) {
        if (kv.second) release_struct(kv.second);
    }
    std::unordered_map<int, Instance*>().swap(g_statics);
    g_static_count = 0;
    g_static_ok.clear();
    g_funcs.clear();
    g_func_index.clear();
    g_script_func.clear();
#if defined(__NDS__)
    for (auto& kv : g_consts) delete kv.second;
#else
    for (String* s : g_consts) delete s;
#endif
    g_consts.clear();
    const_cache_reset();
}

namespace {

struct Plnk {
    const uint8_t* d = nullptr;
    size_t n = 0;
    uint32_t at(size_t o) const { return o + 4 <= n ? bytes::le32(d + o) : 0; }
};

bool plnk_names(const Plnk& p, uint32_t count, uint32_t at, bool flagged, std::vector<std::string>& names, std::vector<uint8_t>* flags) {
    size_t o = at;
    names.resize(count);
    if (flags) flags->resize(count);
    for (uint32_t i = 0; i < count; i++) {
        if (flagged) {
            if (o + 1 > p.n) return false;
            if (flags) (*flags)[i] = p.d[o];
            o++;
        }
        if (o + 2 > p.n) return false;
        size_t len = (size_t)p.d[o] | ((size_t)p.d[o + 1] << 8);
        o += 2;
        if (o + len > p.n) return false;
        names[i].assign((const char*)p.d + o, len);
        o += len;
    }
    return true;
}

}

static bool link_prelinked(Game& g) {
    Plnk p{g.plnk.data(), g.plnk.size()};
    if (p.n < 64 || p.at(0) != 2) return false;
    if (p.at(4) != g.code_blob.size() || p.at(8) != g.vari.size() || p.at(12) != g.func.size() || p.at(16) != g.codes.size()) return false;
    std::vector<std::string> names, funcs;
    std::vector<uint8_t> flags;
    if (!plnk_names(p, p.at(24), p.at(28), true, names, &flags) || !plnk_names(p, p.at(32), p.at(36), false, funcs, nullptr)) return false;
    uint32_t nroots = p.at(40), roots = p.at(44);
    if ((size_t)roots + (size_t)nroots * 32 > p.n || (size_t)p.at(20) + g.codes.size() * 2 > p.n) return false;
    for (uint32_t r = 0; r < nroots; r++) {
        size_t e = roots + (size_t)r * 32;
        uint32_t code = p.at(e), at = p.at(e + 4), len = p.at(e + 8);
        if (code >= g.codes.size() || (size_t)at + len > g.code_blob.size() || (size_t)p.at(e + 12) + len > p.n) return false;
        if ((size_t)p.at(e + 16) + (size_t)p.at(e + 20) * 8 > p.n || (size_t)p.at(e + 24) + (size_t)p.at(e + 28) * 8 > p.n) return false;
    }
    for (size_t i = 0; i < funcs.size(); i++) {
        int idx = function_index(funcs[i]);
        if (idx < 0) {
            log_once("missing function " + funcs[i]);
            FuncRef f;
            f.name = funcs[i];
            idx = (int)g_funcs.size();
            g_funcs.push_back(f);
            g_func_index[funcs[i]] = idx;
        }
        if (idx != (int)i) return false;
    }
    std::vector<int> ids(names.size());
    for (size_t k = 0; k < names.size(); k++) {
        ids[k] = var_id(names[k]);
        int bid = g_vars.builtin[ids[k]];
        if ((flags[k] & 1) && bid >= 0) {
            if ((int)g_builtin_var.size() <= bid) g_builtin_var.resize(bid + 1, -1);
            g_builtin_var[bid] = ids[k];
        }
    }
    uint32_t slots = p.at(20);
    for (size_t c = 0; c < g.codes.size(); c++) g.codes[c].slots = (int)(p.d[slots + c * 2] | (p.d[slots + c * 2 + 1] << 8));
    g_local_ids.assign(g.codes.size(), {});
    uint8_t* code = g.code_blob.data();
    for (uint32_t r = 0; r < nroots; r++) {
        size_t e = roots + (size_t)r * 32;
        uint32_t c = p.at(e), at = p.at(e + 4), len = p.at(e + 8);
        std::memcpy(code + at, p.d + p.at(e + 12), len);
        size_t fix = p.at(e + 16);
        for (uint32_t i = 0; i < p.at(e + 20); i++) {
            uint32_t off = p.at(fix + i * 8), key = p.at(fix + i * 8 + 4);
            uint32_t k = key & 0x7FFFFFFFu;
            if (k >= ids.size() || (size_t)off + 8 > len) continue;
            int bid = g_vars.builtin[ids[k]];
            uint32_t v = (key >> 31) && bid >= 0 ? ((VC_BUILTIN << 24) | (uint32_t)bid) : (uint32_t)ids[k];
            uint8_t* w = code + at + off + 4;
            bytes::put_le32(w, (bytes::le32(w) & 0xF8000000u) | (v & 0x07FFFFFFu));
        }
        size_t loc = p.at(e + 24);
        for (uint32_t i = 0; i < p.at(e + 28); i++) {
            uint32_t k = p.at(loc + i * 8);
            if (k < ids.size()) g_local_ids[c][ids[k]] = (int)p.at(loc + i * 8 + 4);
        }
    }
    for (auto& w : g.code_patches) {
        if ((size_t)w.first + 4 <= g.code_blob.size()) bytes::put_le32(code + w.first, w.second);
    }
    return true;
}

static void link_setup(Game& g) {
    unlink_game();
    g_flat_arrays = g.gml23();
    g_boff = builtin_offsets(g_boff_count);
#if defined(__NDS__)
    g_consts.clear();
    g_const_count = g.strings.count();
#else
    g_consts.assign(g.strings.count(), nullptr);
#endif
    g_static_count = (int)g.codes.size();
    g_static_ok.assign(g.codes.size(), 0);
    find_native("");
}

static bool link_runtime(Game& g);

static bool plnk_matches(Game& g) {
    std::vector<uint8_t> blob = g.code_blob, vari = g.vari, func = g.func;
    link_setup(g);
    link_runtime(g);
    std::vector<uint8_t> want_code = g.code_blob;
    std::vector<int> want_slots;
    for (auto& c : g.codes) want_slots.push_back(c.slots);
    std::vector<std::unordered_map<int, int>> want_locals = g_local_ids;
    std::vector<int> want_builtin = g_builtin_var;
    std::vector<std::string> want_funcs;
    for (auto& f : g_funcs) want_funcs.push_back(f.name);
    g.code_blob = blob;
    g.vari = vari;
    g.func = func;
    link_setup(g);
    if (!link_prelinked(g)) {
        plat::log("plnk check: the prelinked tables were rejected");
        return false;
    }
    std::vector<std::string> got_funcs;
    for (auto& f : g_funcs) got_funcs.push_back(f.name);
    size_t diff = 0;
    for (size_t i = 0; i < want_code.size(); i++) {
        const uint8_t got = g.code_blob[i];
        const bool fused = (i & 3) == 3 && got >= OP_FUSED_FIRST && got <= OP_FUSED_LAST && want_code[i] == got - 0x20;
        diff += want_code[i] != got && !fused;
    }
    bool slots_ok = true;
    for (size_t c = 0; c < g.codes.size(); c++) slots_ok = slots_ok && g.codes[c].slots == want_slots[c];
    bool ok = !diff && slots_ok && g_local_ids == want_locals && g_builtin_var == want_builtin && got_funcs == want_funcs;
    plat::log("plnk check: %s (code bytes differing %zu, slots %s, locals %s, builtins %s, functions %s)", ok ? "identical" : "different", diff,
              slots_ok ? "ok" : "differ", g_local_ids == want_locals ? "ok" : "differ", g_builtin_var == want_builtin ? "ok" : "differ",
              got_funcs == want_funcs ? "ok" : "differ");
    return ok;
}

#if defined(__NDS__)
namespace {

struct PagedRoot {
    int code = -1;
    uint32_t at = 0;
    uint32_t len = 0;
    uint32_t held = 0;
    uint32_t used = 0;
    int pins = 0;
    uint8_t* bytes = nullptr;
    bool windowed = false;
    uint32_t data_at = 0;
    uint32_t fix_at = 0;
    uint32_t fix_n = 0;
    std::vector<uint32_t> fix_marks;
    std::vector<std::pair<int, int>> locals;
};

struct CodeWindow {
    int code = -1;
    uint32_t start = 0;
    uint32_t n = 0;
    uint32_t used = 0;
    int pins = 0;
    uint8_t* buf = nullptr;
};

constexpr size_t PAGE_CACHE = 160u << 10;
constexpr uint32_t WIN_BYTES = 8192;
constexpr uint32_t WIN_SLACK = 64;
constexpr uint32_t WINDOW_ALWAYS = 64u << 10;
constexpr size_t WINDOW_CACHE = 4;
constexpr uint32_t FIX_MARK = 64;

struct Pager {
    Game* g = nullptr;
    uint32_t roots_at = 0;
    uint32_t nroots = 0;
    std::vector<uint16_t> entry_of_code;
    std::vector<uint32_t> fix_value;
    std::vector<int> name_id;
    std::vector<PagedRoot*> cache;
    std::vector<CodeWindow*> windows;
    size_t bytes = 0;
    uint32_t clock = 0;
    uint32_t misses = 0;
    bool growing = false;
};

Pager g_pager;

void pager_reset() {
    for (PagedRoot* r : g_pager.cache) {
        std::free(r->bytes);
        delete r;
    }
    for (CodeWindow* w : g_pager.windows) {
        std::free(w->buf);
        delete w;
    }
    g_pager = Pager();
}

bool pager_read(uint32_t at, void* dst, size_t n) { return n == 0 || read_range(*g_pager.g, g_pager.g->plnk_base + at, dst, n); }

uint32_t pager_u32(const uint8_t* p) { return bytes::le32(p); }

void pager_evict(size_t need) {
    while (g_pager.bytes + need > PAGE_CACHE) {
        int best = -1;
        for (size_t i = 0; i < g_pager.cache.size(); i++) {
            PagedRoot* r = g_pager.cache[i];
            if (r->pins > 0) continue;
            if (best < 0 || r->used < g_pager.cache[best]->used) best = (int)i;
        }
        if (best < 0) return;
        PagedRoot* r = g_pager.cache[best];
        g_pager.bytes -= r->held;
        std::free(r->bytes);
        delete r;
        g_pager.cache.erase(g_pager.cache.begin() + best);
    }
}

bool drop_window() {
    int best = -1;
    for (size_t i = 0; i < g_pager.windows.size(); i++) {
        CodeWindow* w = g_pager.windows[i];
        if (w->pins > 0) continue;
        if (best < 0 || w->used < g_pager.windows[best]->used) best = (int)i;
    }
    if (best < 0) return false;
    CodeWindow* w = g_pager.windows[best];
    g_pager.bytes -= WIN_BYTES + WIN_SLACK;
    std::free(w->buf);
    delete w;
    g_pager.windows.erase(g_pager.windows.begin() + best);
    return true;
}

size_t pager_trim(size_t want) {
    if (g_pager.growing) return 0;
    size_t freed = 0;
    while (freed < want && drop_window()) freed += WIN_BYTES + WIN_SLACK;
    while (freed < want) {
        int best = -1;
        for (size_t i = 0; i < g_pager.cache.size(); i++) {
            PagedRoot* r = g_pager.cache[i];
            if (r->pins > 0) continue;
            if (best < 0 || r->used < g_pager.cache[best]->used) best = (int)i;
        }
        if (best < 0) break;
        PagedRoot* r = g_pager.cache[best];
        g_pager.bytes -= r->held;
        freed += r->held;
        std::free(r->bytes);
        delete r;
        g_pager.cache.erase(g_pager.cache.begin() + best);
    }
    return freed;
}

bool apply_fixes(uint8_t* dst, uint32_t start, uint32_t n, uint32_t fix_at, uint32_t first, uint32_t fix_n, bool sorted) {
    uint8_t buf[256];
    for (uint32_t i = first; i < fix_n; i += 32) {
        uint32_t m = std::min<uint32_t>(32, fix_n - i);
        if (!pager_read(fix_at + i * 8, buf, m * 8)) return false;
        for (uint32_t j = 0; j < m; j++) {
            uint32_t off = pager_u32(buf + j * 8), k = pager_u32(buf + j * 8 + 4);
            if (sorted && (size_t)off >= (size_t)start + n) return true;
            bool flag = k >> 31;
            k &= 0x7FFFFFFFu;
            if (k >= g_pager.name_id.size() || (size_t)off + 4 < start || (size_t)off + 8 > (size_t)start + n) continue;
            uint32_t v = flag ? g_pager.fix_value[k] : (uint32_t)g_pager.name_id[k];
            uint8_t* w = dst + ((int64_t)off + 4 - (int64_t)start);
            bytes::put_le32(w, (bytes::le32(w) & 0xF8000000u) | (v & 0x07FFFFFFu));
        }
    }
    return true;
}

void apply_patches(uint8_t* dst, uint32_t at, uint32_t n) {
    for (auto& w : g_pager.g->code_patches) {
        if (w.first >= at && (size_t)w.first + 4 <= (size_t)at + n) bytes::put_le32(dst + (w.first - at), w.second);
    }
}

bool mark_fixes(PagedRoot* r) {
    std::vector<uint8_t> buf(2048);
    uint32_t last = 0;
    r->fix_marks.reserve(r->fix_n / FIX_MARK + 1);
    for (uint32_t i = 0; i < r->fix_n; i += 256) {
        uint32_t m = std::min<uint32_t>(256, r->fix_n - i);
        if (!pager_read(r->fix_at + i * 8, buf.data(), m * 8)) return false;
        for (uint32_t j = 0; j < m; j++) {
            uint32_t off = pager_u32(buf.data() + j * 8);
            if (off < last) return false;
            last = off;
            if ((i + j) % FIX_MARK == 0) r->fix_marks.push_back(off);
        }
    }
    return true;
}

template <typename T>
void keep(std::vector<T*>& list, T* item) {
    g_pager.growing = true;
    try {
        list.push_back(item);
    } catch (...) {
        g_pager.growing = false;
        throw;
    }
    g_pager.growing = false;
}

PagedRoot* pager_fetch(int code) {
    for (size_t i = 0; i < g_pager.cache.size(); i++) {
        PagedRoot* r = g_pager.cache[i];
        if (r->code != code) continue;
        r->used = ++g_pager.clock;
        if (i) std::swap(g_pager.cache[i], g_pager.cache[i / 2]);
        return r;
    }
    if (code < 0 || code >= (int)g_pager.entry_of_code.size() || g_pager.entry_of_code[code] == 0xFFFF) return nullptr;
    uint8_t e[32];
    if (!pager_read(g_pager.roots_at + (uint32_t)g_pager.entry_of_code[code] * 32, e, 32)) return nullptr;
    uint32_t at = pager_u32(e + 4), len = pager_u32(e + 8), data_at = pager_u32(e + 12);
    uint32_t fix_at = pager_u32(e + 16), fix_n = pager_u32(e + 20), loc_at = pager_u32(e + 24), loc_n = pager_u32(e + 28);
    std::unique_ptr<PagedRoot> r(new (std::nothrow) PagedRoot());
    if (!r) return nullptr;
    r->code = code;
    r->at = at;
    r->len = len;
    r->data_at = data_at;
    r->fix_at = fix_at;
    r->fix_n = fix_n;
    if (len <= WINDOW_ALWAYS) {
        pager_evict(len);
        r->bytes = (uint8_t*)std::malloc(len ? len : 4);
    }
    bool ok = false;
    if (!r->bytes) {
        r->windowed = mark_fixes(r.get());
        ok = r->windowed;
        if (!ok && len > WINDOW_ALWAYS) {
            std::vector<uint32_t>().swap(r->fix_marks);
            pager_evict(len);
            r->bytes = (uint8_t*)std::malloc(len);
        }
        if (!ok && !r->bytes) plat::log("bytecode for code %d is too big to load and can't be read in pieces", code);
    }
    if (r->bytes) {
        r->held = len;
        ok = pager_read(data_at, r->bytes, len) && apply_fixes(r->bytes, 0, len, fix_at, 0, fix_n, false);
        if (ok) apply_patches(r->bytes, at, len);
    }
    uint8_t buf[256];
    r->locals.reserve(loc_n);
    for (uint32_t i = 0; ok && i < loc_n; i += 32) {
        uint32_t n = std::min<uint32_t>(32, loc_n - i);
        ok = pager_read(loc_at + i * 8, buf, n * 8);
        for (uint32_t j = 0; ok && j < n; j++) {
            uint32_t k = pager_u32(buf + j * 8);
            if (k < g_pager.name_id.size()) r->locals.emplace_back(g_pager.name_id[k], (int)pager_u32(buf + j * 8 + 4));
        }
    }
    if (!ok) {
        std::free(r->bytes);
        return nullptr;
    }
    r->used = ++g_pager.clock;
    try {
        keep(g_pager.cache, r.get());
    } catch (...) {
        std::free(r->bytes);
        throw;
    }
    g_pager.bytes += r->held;
    g_pager.misses++;
    return r.release();
}

CodeWindow* window_get(PagedRoot* r, uint32_t off) {
    uint32_t start = off & ~(WIN_BYTES - 1);
    for (CodeWindow* w : g_pager.windows) {
        if (w->code != r->code || w->start != start) continue;
        w->used = ++g_pager.clock;
        w->pins++;
        return w;
    }
    while (g_pager.windows.size() >= WINDOW_CACHE && drop_window()) {
    }
    uint32_t n = std::min<uint32_t>(WIN_BYTES + WIN_SLACK, r->len - start);
    pager_evict(WIN_BYTES + WIN_SLACK);
    std::unique_ptr<CodeWindow> w(new (std::nothrow) CodeWindow());
    if (!w) return nullptr;
    w->buf = (uint8_t*)std::malloc(WIN_BYTES + WIN_SLACK);
    if (!w->buf) return nullptr;
    w->code = r->code;
    w->start = start;
    w->n = n;
    uint32_t target = start >= 4 ? start - 4 : 0;
    size_t m = (size_t)(std::lower_bound(r->fix_marks.begin(), r->fix_marks.end(), target) - r->fix_marks.begin());
    uint32_t first = (uint32_t)(m > 0 ? m - 1 : 0) * FIX_MARK;
    if (!pager_read(r->data_at + start, w->buf, n) || !apply_fixes(w->buf, start, n, r->fix_at, first, r->fix_n, true)) {
        std::free(w->buf);
        return nullptr;
    }
    apply_patches(w->buf, r->at + start, n);
    w->used = ++g_pager.clock;
    w->pins = 1;
    try {
        keep(g_pager.windows, w.get());
    } catch (...) {
        std::free(w->buf);
        throw;
    }
    g_pager.bytes += WIN_BYTES + WIN_SLACK;
    g_pager.misses++;
    return w.release();
}

struct PagePin {
    PagedRoot* r = nullptr;
    explicit PagePin(PagedRoot* root) : r(root) {
        if (r) r->pins++;
    }
    ~PagePin() {
        if (r) r->pins--;
    }
};

}

size_t memory_trim(size_t want) {
    size_t freed = pager_trim(want);
    if (freed < want) freed += sound_cache_trim(want - freed);
    if (freed < want) freed += tile_bake_trim();
    return freed;
}

static void trim_on_exhaustion() {
    if (memory_trim(64u << 10) > 0) return;
#if defined(PORT_DEV)
    plat::log("out of memory in %s (%s), heap used %u KB, script cache %u KB", crumb::g_phase ? crumb::g_phase : "", crumb::g_code ? crumb::g_code : "",
              (unsigned)(plat::heap_used() >> 10), (unsigned)(g_pager.bytes >> 10));
#endif
    throw std::bad_alloc();
}

static bool link_paged(Game& g) {
    pager_reset();
    g_pager.g = &g;
    uint8_t h[64];
    g.plnk.clear();
    if (g.plnk_len < 64 || !read_range(g, g.plnk_base, h, 64)) return false;
    Plnk hp{h, 64};
    if (hp.at(0) != 2 || hp.at(4) != g.code_len || hp.at(8) != g.vari_len || hp.at(12) != g.func_len || hp.at(16) != g.codes.size()) return false;
    uint32_t roots_at = hp.at(44), nroots = hp.at(40);
    if (roots_at > g.plnk_len || (size_t)roots_at + (size_t)nroots * 32 > g.plnk_len) return false;
    struct Reader {
        Game& g;
        uint32_t limit;
        uint32_t pos = 0;
        uint32_t have_at = 0, have = 0;
        uint8_t buf[2048];
        bool fill(uint32_t at, uint32_t n) {
            if (at < have_at || at + n > have_at + have) {
                if (at + n > limit || n > sizeof(buf)) return false;
                have_at = at;
                have = std::min<uint32_t>((uint32_t)sizeof(buf), limit - at);
                if (!read_range(g, g.plnk_base + at, buf, have)) {
                    have = 0;
                    return false;
                }
            }
            return true;
        }
        bool bytes(void* dst, uint32_t n) {
            uint8_t* out = (uint8_t*)dst;
            while (n) {
                uint32_t take = std::min<uint32_t>(n, 512);
                if (!fill(pos, take)) return false;
                std::memcpy(out, buf + (pos - have_at), take);
                out += take;
                pos += take;
                n -= take;
            }
            return true;
        }
        bool names(uint32_t count, uint32_t at, bool flagged, std::vector<std::string>& out, std::vector<uint8_t>* flags) {
            pos = at;
            out.resize(count);
            if (flags) flags->resize(count);
            for (uint32_t i = 0; i < count; i++) {
                uint8_t f = 0, len[2];
                if (flagged && !bytes(&f, 1)) return false;
                if (flags) (*flags)[i] = f;
                if (!bytes(len, 2)) return false;
                out[i].resize((size_t)len[0] | ((size_t)len[1] << 8));
                if (!out[i].empty() && !bytes(&out[i][0], (uint32_t)out[i].size())) return false;
            }
            return true;
        }
    };
    Reader rd{g, roots_at};
    std::vector<std::string> names, funcs;
    std::vector<uint8_t> flags;
    if (!rd.names(hp.at(24), hp.at(28), true, names, &flags) || !rd.names(hp.at(32), hp.at(36), false, funcs, nullptr)) return false;
    if ((size_t)hp.at(20) + g.codes.size() * 2 > roots_at) return false;
    for (size_t i = 0; i < funcs.size(); i++) {
        int idx = function_index(funcs[i]);
        if (idx < 0) {
            log_once("missing function " + funcs[i]);
            FuncRef f;
            f.name = funcs[i];
            idx = (int)g_funcs.size();
            g_funcs.push_back(f);
            g_func_index[funcs[i]] = idx;
        }
        if (idx != (int)i) return false;
    }
    g_pager.name_id.resize(names.size());
    g_pager.fix_value.resize(names.size());
    for (size_t k = 0; k < names.size(); k++) {
        int id = var_id(names[k]);
        int bid = g_vars.builtin[id];
        g_pager.name_id[k] = id;
        g_pager.fix_value[k] = bid >= 0 ? ((VC_BUILTIN << 24) | (uint32_t)bid) : (uint32_t)id;
        if ((flags[k] & 1) && bid >= 0) {
            if ((int)g_builtin_var.size() <= bid) g_builtin_var.resize(bid + 1, -1);
            g_builtin_var[bid] = id;
        }
    }
    rd.pos = hp.at(20);
    for (size_t c = 0; c < g.codes.size(); c++) {
        uint8_t sl[2];
        if (!rd.bytes(sl, 2)) return false;
        g.codes[c].slots = (int)(sl[0] | (sl[1] << 8));
    }
    std::vector<std::string>().swap(names);
    std::vector<std::string>().swap(funcs);
    g_pager.entry_of_code.assign(g.codes.size(), 0xFFFF);
    uint8_t buf[32 * 64];
    for (uint32_t r = 0; r < nroots; r += 64) {
        uint32_t n = std::min<uint32_t>(64, nroots - r);
        if (!read_range(g, g.plnk_base + roots_at + (int64_t)r * 32, buf, n * 32)) return false;
        for (uint32_t j = 0; j < n; j++) {
            const uint8_t* e = buf + j * 32;
            uint32_t code = bytes::le32(e), at = bytes::le32(e + 4), len = bytes::le32(e + 8), data_at = bytes::le32(e + 12);
            if (code >= g.codes.size() || (size_t)at + len > g.code_len || (size_t)data_at + len > g.plnk_len) return false;
            if ((size_t)bytes::le32(e + 16) + (size_t)bytes::le32(e + 20) * 8 > g.plnk_len) return false;
            if ((size_t)bytes::le32(e + 24) + (size_t)bytes::le32(e + 28) * 8 > g.plnk_len) return false;
            g_pager.entry_of_code[code] = (uint16_t)(r + j);
        }
    }
    g_pager.roots_at = roots_at;
    g_pager.nroots = nroots;
    g_pager.cache.reserve(256);
    g_pager.windows.reserve(16);
    std::set_new_handler(trim_on_exhaustion);
    return true;
}
#else

size_t memory_trim(size_t) { return 0; }

#endif

bool link_game(Game& g) {
#if defined(__NDS__)
    if (g.code_blob.empty() && g.plnk_len) {
        link_setup(g);
        if (link_paged(g)) {
            plat::log("bytecode paged from the card: %u roots, %u names", g_pager.nroots, (unsigned)g_pager.name_id.size());
            return true;
        }
        plat::log("prelinked code doesn't match this data, and the DS can't link it at load");
        return false;
    }
#else
    if (!g.plnk.empty() && std::getenv("UNDERTALE_PLNK_CHECK")) plnk_matches(g);
#endif
    link_setup(g);
    if (!g.plnk.empty()) {
        if (link_prelinked(g)) {
            std::vector<uint8_t>().swap(g.vari);
            std::vector<uint8_t>().swap(g.func);
            std::vector<uint8_t>().swap(g.plnk);
            return true;
        }
        plat::log("prelinked code doesn't match this data, linking at load instead");
        link_setup(g);
    }
    return link_runtime(g);
}

static bool link_runtime(Game& g) {
    std::vector<int> roots;
    for (size_t i = 0; i < g.codes.size(); i++) {
        if (g.codes[i].root == (int)i || g.codes[i].root < 0) roots.push_back((int)i);
    }
    std::sort(roots.begin(), roots.end(), [&](int a, int b) { return g.codes[a].at != g.codes[b].at ? g.codes[a].at < g.codes[b].at : g.codes[a].len < g.codes[b].len; });
    auto root_at = [&](uint32_t off) {
        auto it = std::upper_bound(roots.begin(), roots.end(), off, [&](uint32_t o, int c) { return o < g.codes[c].at; });
        if (it == roots.begin()) return -1;
        int c = *(it - 1);
        if (off >= g.codes[c].at + g.codes[c].len) return -1;
        return c;
    };
    std::vector<std::unordered_map<std::string, int>> locals(g.codes.size());
    g_local_ids.assign(g.codes.size(), {});
    uint8_t* code = g.code_blob.data();
    size_t code_size = g.code_blob.size();
    auto patch = [&](int64_t addr, uint32_t occurrences, auto value) {
        for (uint32_t k = 0; k < occurrences; k++) {
            int64_t at = addr - g.code_base;
            if (at < 0 || (size_t)at + 8 > code_size) break;
            uint32_t ref = word(code + at + 4);
            uint32_t v = value((uint32_t)at);
            bytes::put_le32(code + at + 4, (ref & 0xF8000000u) | (v & 0x07FFFFFFu));
            addr += ref & 0x07FFFFFFu;
        }
    };
    if (g.vari.size() >= 12) {
        size_t head = g.bytecode >= 15 ? 12 : 0;
        size_t count = (g.vari.size() - head) / 20;
        for (size_t i = 0; i < count; i++) {
            const uint8_t* e = &g.vari[head + i * 20];
            std::string name = blob_string(g, word(e));
            int32_t inst = (int32_t)word(e + 4);
            int32_t vid = (int32_t)word(e + 8);
            uint32_t occ = word(e + 12);
            int32_t first = (int32_t)word(e + 16);
            if (occ == 0 || first < 0) continue;
            if (inst == LOCAL) {
                patch(first, occ, [&](uint32_t at) -> uint32_t {
                    int c = root_at(at);
                    if (c < 0) return VC_LOCAL << 24;
                    auto& m = locals[c];
                    auto it = m.find(name);
                    int idx;
                    if (it == m.end()) {
                        idx = (int)m.size();
                        m[name] = idx;
                    } else {
                        idx = it->second;
                    }
                    g_local_ids[c][var_id(name)] = idx;
                    return (VC_LOCAL << 24) | (uint32_t)idx;
                });
                continue;
            }
            int id = var_id(name);
            int bid = g_vars.builtin[id];
            bool builtin = vid == -6 && bid >= 0;
            if (vid == -6 && bid < 0 && !g.gml23()) log_once("missing builtin variable " + name);
            if (builtin) {
                if ((int)g_builtin_var.size() <= bid) g_builtin_var.resize(bid + 1, -1);
                g_builtin_var[bid] = id;
            }
            uint32_t v = builtin ? ((VC_BUILTIN << 24) | (uint32_t)bid) : (uint32_t)id;
            patch(first, occ, [&](uint32_t) { return v; });
        }
    }
    for (size_t c = 0; c < g.codes.size(); c++) g.codes[c].slots = (int)locals[c].size();
    if (g.func.size() >= 4) {
        uint32_t count = word(&g.func[0]);
        for (uint32_t i = 0; i < count && 4 + (i + 1) * 12 <= g.func.size(); i++) {
            const uint8_t* e = &g.func[4 + i * 12];
            std::string name = blob_string(g, word(e));
            int idx = function_index(name);
            if (idx < 0) {
                log_once("missing function " + name);
                FuncRef f;
                f.name = name;
                idx = (int)g_funcs.size();
                g_funcs.push_back(f);
                g_func_index[name] = idx;
            }
            uint32_t occ = word(e + 4);
            int32_t first = (int32_t)word(e + 8);
            if (g.bytecode >= 17) first -= 4;
            if (!occ || first < 0) continue;
            int64_t addr = first;
            for (uint32_t k = 0; k < occ; k++) {
                int64_t at = addr - g.code_base;
                if (at < 0 || (size_t)at + 8 > code_size) break;
                uint32_t w = word(code + at);
                uint32_t ref = word(code + at + 4);
                bytes::put_le32(code + at + 4, (ref & 0xF8000000u) | ((uint32_t)idx & 0x07FFFFFFu));
                if ((w >> 24) == OP_PUSH && ((w >> 16) & 15) == T_INT) bytes::put_le32(code + at, (w & 0xFFF0FFFFu) | ((uint32_t)T_FUNC << 16));
                addr += ref & 0x07FFFFFFu;
            }
        }
    }
    std::vector<uint8_t>().swap(g.vari);
    std::vector<uint8_t>().swap(g.func);
    return true;
}

static String* const_string(int index) {
#if defined(__NDS__)
    if (index < 0 || index >= g_const_count) return nullptr;
#else
    if (index < 0 || index >= (int)g_consts.size()) return nullptr;
#endif
    ConstSlot& c = g_const_cache[index & 255];
    if (c.s && c.index == index) return c.s;
    String*& s = g_consts[index];
    if (!s) {
        s = new_string(string_at(*g_game, index));
        s->pinned = true;
    }
    c = {index, s};
    return s;
}

std::string current_location() {
    if (g_where.empty() || !g_game) return "";
    auto& w = g_where.back();
    if (w.first < 0 || w.first >= (int)g_game->codes.size()) return "";
    char buf[32];
    std::snprintf(buf, sizeof buf, "+%x", (unsigned)w.second);
    return std::string(g_game->codes[w.first].name) + buf;
}

static Instance* target_of(Frame& f, int inst) {
    switch (inst) {
        case SELF:
        case BUILTIN: return f.self;
        case OTHER: return f.other;
        case ALL: return R->insts.empty() ? nullptr : first_of(-1);
        case NOONE: return nullptr;
        case GLOBAL: return &R->global_self;
        case STATIC: return static_of(f.code);
        default:
            if (inst >= FIRST_ID) return find_instance(inst);
            if (inst >= 0) return first_of(inst);
            return nullptr;
    }
}

Instance* value_target(Frame& f, const Value& v) {
    if (v.is_struct()) return v.o;
    if (v.is_undef() || v.is_str() || v.is_arr() || v.is_method()) return nullptr;
    return target_of(f, v.as_int());
}

Value self_value(Instance* i) {
    if (!i) return Value((double)NOONE);
    if (i->is_struct) return Value::structure(i);
    return Value((double)i->id);
}

Value* struct_find(Instance* s, int id) {
    for (Instance* p = s; p; p = p->proto) {
        if (Value* v = p->vars.find(id)) return v;
    }
    return nullptr;
}

static inline bool plain_struct(Instance* t) { return t && t->is_struct && t != &R->global_self; }

static inline int builtin_var(int bid) { return bid >= 0 && bid < (int)g_builtin_var.size() ? g_builtin_var[bid] : -1; }

int64_t array_owner(Frame& f) { return g_flat_arrays ? g_owner : (int64_t)(intptr_t)f.self; }

static inline int64_t owner_for(const void* p) { return g_flat_arrays ? g_owner : (int64_t)(intptr_t)p; }

static constexpr int ARG_UNKNOWN = -3;
static constexpr int ARG_INDEXED = -2;
static std::vector<int> g_arg_kind;

static int arg_kind(int id) {
    std::string_view n = g_vars.names[id];
    if (n.size() < 8 || n.compare(0, 8, "argument") != 0) return -1;
    if (n.size() == 8) return ARG_INDEXED;
    int k = 0;
    for (size_t i = 8; i < n.size(); i++) {
        if (n[i] < '0' || n[i] > '9') return -1;
        k = k * 10 + (n[i] - '0');
    }
    return k;
}

static int arg_slot(int id, int index) {
    if (id >= (int)g_arg_kind.size()) g_arg_kind.resize((size_t)g_vars.names.size(), ARG_UNKNOWN);
    int& k = g_arg_kind[id];
    if (k == ARG_UNKNOWN) k = arg_kind(id);
    return k == ARG_INDEXED ? index : k;
}

static Value* local_by_id(Frame& f, uint32_t cls, uint32_t id) {
    if (cls != VC_NORMAL || f.code < 0 || f.code >= (int)g_game->codes.size()) return nullptr;
    const Code& c = g_game->codes[f.code];
    int root = c.root >= 0 ? c.root : f.code;
#if defined(__NDS__)
    if (g_game->code_blob.empty()) {
        PagedRoot* r = pager_fetch(root);
        if (!r) return nullptr;
        for (auto& kv : r->locals) {
            if (kv.first == (int)id) return &f.locals[kv.second];
        }
        return nullptr;
    }
#endif
    if (root >= (int)g_local_ids.size()) return nullptr;
    if (g_local_list.size() != g_local_ids.size()) g_local_list.assign(g_local_ids.size(), LocalList());
    LocalList& l = g_local_list[root];
    if (!l.built) {
        l.ids.assign(g_local_ids[root].begin(), g_local_ids[root].end());
        l.built = true;
    }
    for (const auto& p : l.ids) {
        if (p.first == (int)id) return &f.locals[p.second];
    }
    return nullptr;
}

static inline Value index_of(const Value& v, int index) {
    if (index < 0) return v;
    return v.is_arr() ? array_get(v, index) : (index == 0 && !g_flat_arrays ? v : Value());
}

static Value* var_slot(Frame& f, Instance* t, uint32_t cls, uint32_t id, bool create) {
    if (!t) return nullptr;
    if (cls == VC_BUILTIN) {
        if (!plain_struct(t)) return nullptr;
        int vid = builtin_var((int)id);
        if (vid < 0) return nullptr;
        id = (uint32_t)vid;
    }
    if (t->is_struct && t != &R->global_self && !create) return struct_find(t, (int)id);
    return create ? &t->vars.get((int)id) : t->vars.find((int)id);
}

static Value get_var(Frame& f, const Value& who, uint32_t ref, int index) {
    uint32_t cls = (ref >> 24) & 7;
    uint32_t id = ref & 0xFFFFFF;
    if (cls == VC_LOCAL) return index_of(f.locals[id], index);
    int inst = who.is_num() ? who.as_int() : SELF;
    if (who.is_num()) {
        if (inst == LOCAL) {
            Value* l = local_by_id(f, cls, id);
            if (!l && f.self) l = var_slot(f, f.self, cls, id, false);
            return l ? index_of(*l, index) : Value();
        }
        if (inst == ARGUMENT) {
            if (cls == VC_BUILTIN) {
                Value out;
                builtin_get(f, f.self, (int)id, index, out);
                return out;
            }
            int slot = arg_slot((int)id, index);
            if (slot < 0) return Value();
            Value v = slot < f.argc ? f.args[slot] : Value();
            return g_vars.names[id].size() == 8 ? v : index_of(v, index);
        }
    }
    Instance* t = value_target(f, who);
    if (cls == VC_BUILTIN) {
        if (plain_struct(t)) {
            Value* v = var_slot(f, t, cls, id, false);
            return v ? index_of(*v, index) : Value();
        }
        Value out;
        builtin_get(f, t ? t : &R->global_self, (int)id, index, out);
        return out;
    }
    if (!t) return Value();
    Value* v = t->is_struct && t != &R->global_self ? struct_find(t, (int)id) : t->vars.find((int)id);
    if (!v && who.is_num() && inst == BUILTIN && t != &R->global_self) v = R->global_self.vars.find((int)id);
    if (!v) {
        if (plat::options().trace) log_once("read unset " + std::string(g_vars.names[id]) + " at " + current_location());
        return Value();
    }
    return index_of(*v, index);
}

static void assign(Value& slot, int index, const Value& v, int64_t owner) {
    if (index >= 0) array_set(slot, index, v, owner);
    else slot = v;
}

static void set_on(Frame& f, Instance* t, uint32_t cls, uint32_t id, int index, const Value& v) {
    if (cls == VC_BUILTIN && !plain_struct(t)) {
        builtin_set(f, t, (int)id, index, v);
        return;
    }
    Value* slot = var_slot(f, t, cls, id, true);
    if (slot) assign(*slot, index, v, owner_for(t == &R->global_self ? (const void*)&R->global_self.vars : (const void*)t));
}

static void set_var(Frame& f, const Value& who, uint32_t ref, int index, const Value& v) {
    uint32_t cls = (ref >> 24) & 7;
    uint32_t id = ref & 0xFFFFFF;
    if (cls == VC_LOCAL) {
        assign(f.locals[id], index, v, owner_for(f.locals));
        return;
    }
    if (who.is_struct()) {
        set_on(f, who.o, cls, id, index, v);
        return;
    }
    if (!who.is_num()) return;
    int inst = who.as_int();
    switch (inst) {
        case SELF:
        case BUILTIN:
            if (f.self) set_on(f, f.self, cls, id, index, v);
            return;
        case OTHER:
            if (f.other) set_on(f, f.other, cls, id, index, v);
            return;
        case GLOBAL:
            if (cls == VC_BUILTIN) builtin_set(f, &R->global_self, (int)id, index, v);
            else assign(R->global_self.vars.get((int)id), index, v, owner_for(&R->global_self.vars));
            return;
        case STATIC:
            set_on(f, static_of(f.code), cls, id, index, v);
            return;
        case ARGUMENT: {
            if (cls == VC_BUILTIN) {
                builtin_set(f, f.self, (int)id, index, v);
                return;
            }
            int slot = arg_slot((int)id, index);
            if (slot < 0 || slot >= f.cap) return;
            while (f.argc <= slot) new (&f.args[f.argc++]) Value();
            if (g_vars.names[id].size() == 8) f.args[slot] = v;
            else assign(f.args[slot], index, v, owner_for(f.args));
            return;
        }
        case LOCAL:
            if (Value* l = local_by_id(f, cls, id)) assign(*l, index, v, owner_for(f.locals));
            else if (f.self) set_on(f, f.self, cls, id, index, v);
            return;
        case NOONE: return;
        default: break;
    }
    if (inst >= FIRST_ID) {
        if (Instance* t = find_instance(inst)) set_on(f, t, cls, id, index, v);
        return;
    }
    std::vector<Instance*> list;
    collect(inst, f, list);
    for (Instance* t : list) set_on(f, t, cls, id, index, v);
}

static Value* write_slot(Frame& f, const Value& who, uint32_t ref) {
    uint32_t cls = (ref >> 24) & 7;
    uint32_t id = ref & 0xFFFFFF;
    if (cls == VC_LOCAL) return &f.locals[id];
    if (who.is_num()) {
        int inst = who.as_int();
        if (inst == ARGUMENT) {
            int slot = arg_slot((int)id, 0);
            if (slot < 0 || slot >= f.cap) return nullptr;
            while (f.argc <= slot) new (&f.args[f.argc++]) Value();
            return &f.args[slot];
        }
        if (inst == GLOBAL && cls != VC_BUILTIN) return &R->global_self.vars.get((int)id);
        if (inst == LOCAL) {
            if (Value* l = local_by_id(f, cls, id)) return l;
            return f.self ? var_slot(f, f.self, cls, id, true) : nullptr;
        }
    }
    return var_slot(f, value_target(f, who), cls, id, true);
}

static Value arith(uint8_t op, const Value& a, const Value& b) {
    if (op == OP_ADD && (a.is_str() || b.is_str())) {
        if (a.is_str() && b.is_str()) return Value(a.s->s + b.s->s);
        return Value(to_string(a) + to_string(b));
    }
    if (op == OP_MUL && a.is_str() && b.is_num()) {
        std::string out;
        for (int64_t n = b.integer(); n > 0; n--) out += a.s->s;
        return Value(out);
    }
    if (op == OP_AND || op == OP_OR || op == OP_XOR || op == OP_SHL || op == OP_SHR) {
        int64_t x = a.integer(), y = b.integer(), r = 0;
        switch (op) {
            case OP_AND: r = x & y; break;
            case OP_OR: r = x | y; break;
            case OP_XOR: r = x ^ y; break;
            case OP_SHL: r = y >= 64 ? 0 : (int64_t)((uint64_t)x << y); break;
            case OP_SHR: r = y >= 64 ? (x < 0 ? -1 : 0) : (x >> y); break;
        }
        if (a.k == Kind::Int64 || b.k == Kind::Int64) return Value::int64(r);
        return Value((double)r);
    }
    if (a.k == Kind::Int64 && b.k == Kind::Int64 && op != OP_DIV) {
        int64_t x = a.i, y = b.i;
        switch (op) {
            case OP_ADD: return Value::int64(x + y);
            case OP_SUB: return Value::int64(x - y);
            case OP_MUL: return Value::int64(x * y);
            case OP_REM: return Value::int64(y ? x / y : 0);
            case OP_MOD: return Value::int64(y ? x % y : 0);
        }
    }
    double x = to_real(a), y = to_real(b);
    switch (op) {
        case OP_ADD: return Value(x + y);
        case OP_SUB: return Value(x - y);
        case OP_MUL: return Value(x * y);
        case OP_DIV: return Value(y != 0 ? x / y : 0.0);
        case OP_REM: return Value(y != 0 ? std::trunc(x / y) : 0.0);
        case OP_MOD: return Value(y != 0 ? std::fmod(x, y) : 0.0);
    }
    return Value();
}

// Text that holds a number, such as "5".
static bool numeric_text(const Value& v, double& out) {
    const char* p = v.s->s.c_str();
    while (*p == ' ' || (*p >= '\t' && *p <= '\r')) p++;
    const char* digit = p + (*p == '-' || *p == '+');
    if (*digit == '.') digit++;
    if (*digit < '0' || *digit > '9') return false;
    char* end;
    out = std::strtod(p, &end);
    while (*end == ' ' || (*end >= '\t' && *end <= '\r')) end++;
    return *end == 0;
}

static bool cmp(int kind, const Value& a, const Value& b) {
    // GameMaker orders a number and text that holds a number by their values. DELTARUNE waits on timer >= "5" in cutscenes.
    if (kind != 3 && kind != 4 && a.is_str() != b.is_str()) {
        const Value& other = a.is_str() ? b : a;
        double n;
        if ((other.k == Kind::Real || other.k == Kind::Int64) && numeric_text(a.is_str() ? a : b, n)) return a.is_str() ? cmp(kind, Value(n), b) : cmp(kind, a, Value(n));
    }
    switch (kind) {
        case 1: return compare(a, b) < 0;
        case 2: return compare(a, b) <= 0;
        case 3: return equal(a, b);
        case 4: return !equal(a, b);
        case 5: return compare(a, b) >= 0;
        case 6: return compare(a, b) > 0;
    }
    return false;
}

struct Env {
    std::vector<Instance*> list;
    size_t at;
    Instance* self;
    Instance* other;
    Value hold;
};

__attribute__((noinline, cold)) static void stack_underflow() { log_once("stack underflow at " + current_location()); }

__attribute__((noinline, cold)) static void stack_overflow() { plat::log("stack overflow at %s", current_location().c_str()); }

__attribute__((always_inline)) static inline Value pop() {
    if (__builtin_expect(g_sp <= g_floor, 0)) {
        stack_underflow();
        return Value();
    }
    return std::move(g_stack[--g_sp]);
}

__attribute__((always_inline)) static inline void push(Value v, uint8_t size = 16) {
    if (__builtin_expect(g_sp >= STACK, 0)) {
        stack_overflow();
        return;
    }
    g_size[g_sp] = size;
    g_stack[g_sp++] = std::move(v);
}

static inline Value pop_target() {
    Value v = pop();
    if (v.is_num() && v.as_int() == STACKTOP) return pop();
    return v;
}

static int slots_for(int bytes, int floor) {
    int n = 0;
    int i = g_sp - 1;
    while (bytes > 0 && i >= floor) {
        bytes -= g_size[i--];
        n++;
    }
    return n;
}

static void dup_swap(int top, int below, int floor) {
    int a = slots_for(top, floor);
    int b = slots_for(top + below, floor) - a;
    if (a <= 0 || b <= 0 || g_sp - a - b < floor) return;
    int base = g_sp - a - b;
    std::rotate(g_stack + base, g_stack + base + b, g_stack + g_sp);
    std::rotate(g_size + base, g_size + base + b, g_size + g_sp);
}

static int branch_target(uint32_t w, uint32_t pc) {
    int32_t off = (int32_t)(w & 0x7FFFFF);
    if (off & 0x400000) off -= 0x800000;
    return (int)pc + off * 4;
}

static void push_array_var(Frame& f, uint32_t ref) {
    int index = (int)pop().integer();
    Value who = pop_target();
    uint32_t cls = (ref >> 24) & 7;
    uint32_t id = ref & 0xFFFFFF;
    const Value* hit = nullptr;
    if (cls == VC_LOCAL) hit = &f.locals[id];
    else if (cls == VC_NORMAL && who.k == Kind::Real) {
        int wi = who.as_int();
        if (wi == GLOBAL) hit = R->global_self.vars.find((int)id);
        else if (wi == SELF && f.self && !plain_struct(f.self)) hit = f.self->vars.find((int)id);
    }
    if (hit) push(index_of(*hit, index));
    else push(get_var(f, who, ref, index));
}

static void push_stacktop_var(Frame& f, uint32_t ref) {
    Value who = pop_target();
    push(get_var(f, who, ref, -1));
}

static void pop_var_general(Frame& f, uint32_t t1, int lo, uint32_t ref, uint32_t vt) {
    Value v;
    if (t1 == T_INT) v = pop();
    Value who((double)lo);
    int index = -1;
    if (vt == VT_ARRAY) {
        index = (int)pop().integer();
        who = pop_target();
    } else if (vt == VT_STACKTOP) {
        who = pop_target();
    }
    if (t1 != T_INT) v = pop();
    set_var(f, who, ref, index, v);
}

static void break_op(uint32_t w, const uint8_t* base, uint32_t pc, int code) {
    switch ((int16_t)(w & 0xFFFF)) {
        case X_PUSHAF:
        case X_PUSHAC: {
            int index = (int)pop().integer();
            Value arr = pop();
            push(arr.is_arr() ? array_get(arr, index) : Value());
            break;
        }
        case X_POPAF: {
            int index = (int)pop().integer();
            Value arr = pop();
            Value v = pop();
            if (arr.is_arr() && index >= 0) {
                auto& items = array_items(arr.a);
                if (index >= (int)items.size()) grow_items(items, (size_t)index + 1);
                items[index] = std::move(v);
            }
            break;
        }
        case X_SETOWNER: g_owner = pop().integer(); break;
        case X_ISSTATICOK: push(Value(code < (int)g_static_ok.size() && g_static_ok[code] != 0), 4); break;
        case X_SETSTATIC:
            if (code < (int)g_static_ok.size()) g_static_ok[code] = 1;
            break;
        case X_CHKNULLISH: {
            bool nullish = true;
            if (g_sp > g_floor) {
                const Value& v = g_stack[g_sp - 1];
                nullish = v.is_undef() || (v.k == Kind::Ptr && !v.p);
            }
            push(Value(nullish), 4);
            break;
        }
        case X_PUSHREF: push(Value((double)(int32_t)(iword(base + pc + 4) & 0xFFFFFF)), 4); break;
        default: break;
    }
}

static void call_direct(uint32_t w, const uint8_t* base, uint32_t pc, Frame& f);

static uint8_t g_hot_size[16] PORT_FAST_DATA = {8, 4, 4, 8, 4, 16, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4};

#if defined(__NDS__)
#define HOT_FN PORT_HOT __attribute__((optimize("no-jump-tables")))
#else
#define HOT_FN __attribute__((noinline))
#endif

__attribute__((always_inline)) static inline bool same_text(const std::string& a, const std::string& b) {
    const size_t n = a.size();
    if (n != b.size()) return false;
    if (n == 0) return true;
    if (a[0] != b[0]) return false;
    return n == 1 || std::memcmp(a.data() + 1, b.data() + 1, n - 1) == 0;
}

constexpr uint32_t PC_END = 0xFFFFFFFFu;

HOT_FN static uint32_t hot_run(const uint8_t* base, uint32_t pc, uint32_t lo, uint32_t len, Frame& f) {
    Value* const stk = g_stack;
    uint8_t* const sz = g_size;
    int sp = g_sp;
    const int floor = g_floor;
    Value* const locals = f.locals;
    Instance* const self = f.self;
    const bool self_ok = self && !plain_struct(self);
    const int16_t* const boff = g_boff;
    const int boff_count = g_boff_count;
    const uint32_t span = len - lo;
    while (pc - lo < span) {
        const uint32_t w = iword(base + pc);
        const uint32_t t1 = (w >> 16) & 15;
        switch (w >> 24) {
            case OP_PUSH:
            case OP_PUSHLOC:
            case OP_PUSHGLB:
            case OP_PUSHBLTN:
            case OP_PUSHI: {
                if (sp >= STACK) goto out;
                Value& d = stk[sp];
                switch (t1) {
                    case T_SHORT:
                        d.r = (double)(int16_t)(w & 0xFFFF);
                        sz[sp] = 4;
                        pc += 4;
                        break;
                    case T_INT:
                    case T_BOOL:
                        d.r = (double)(int32_t)iword(base + pc + 4);
                        sz[sp] = 4;
                        pc += 8;
                        break;
                    case T_FLOAT: {
                        uint32_t b = iword(base + pc + 4);
                        float fl;
                        std::memcpy(&fl, &b, 4);
                        d.r = (double)fl;
                        sz[sp] = 4;
                        pc += 8;
                        break;
                    }
                    case T_DOUBLE: {
                        uint64_t b = (uint64_t)iword(base + pc + 4) | ((uint64_t)iword(base + pc + 8) << 32);
                        std::memcpy(&d.r, &b, 8);
                        sz[sp] = 8;
                        pc += 12;
                        break;
                    }
                    case T_STRING: {
                        String* str = const_string((int)iword(base + pc + 4));
                        if (!str) goto out;
                        d.s = str;
                        d.k = Kind::Str;
                        sz[sp] = 4;
                        sp++;
                        pc += 8;
                        continue;
                    }
                    case T_VAR: {
                        const uint32_t ref = iword(base + pc + 4);
                        const uint32_t vt = (ref >> 24) & 0xF8;
                        const uint32_t op = w >> 24;
                        const int inst = op == OP_PUSHLOC ? LOCAL : (op == OP_PUSHGLB ? GLOBAL : (int)(int16_t)(w & 0xFFFF));
                        if (vt == VT_MULTI || vt == VT_MULTIPOP) goto out;
                        if (vt == VT_ARRAY || vt == VT_STACKTOP || inst == STACKTOP) {
                            g_where.back().second = pc;
                            g_sp = sp;
                            if (vt == VT_ARRAY) push_array_var(f, ref);
                            else push_stacktop_var(f, ref);
                            sp = g_sp;
                            pc += 8;
                            continue;
                        }
                        const uint32_t cls = (ref >> 24) & 7;
                        const int id = (int)(ref & 0xFFFFFF);
                        const Value* hit;
                        if (cls == VC_LOCAL) hit = &locals[id];
                        else if (cls == VC_NORMAL) {
                            if (inst == GLOBAL) hit = R->global_self.vars.find(id);
                            else if (inst == SELF && self_ok) hit = self->vars.find(id);
                            else if (inst == ARGUMENT) {
                                if ((size_t)id >= g_arg_kind.size()) goto out;
                                const int k = g_arg_kind[id];
                                if (k < 0) goto out;
                                if (k >= f.argc) {
                                    d.r = 0;
                                    d.k = Kind::Undef;
                                    sz[sp] = 16;
                                    sp++;
                                    pc += 8;
                                    continue;
                                }
                                hit = &f.args[k];
                            } else goto out;
                        } else if (cls == VC_BUILTIN) {
                            if (inst != SELF || !self_ok || id >= boff_count || boff[id] < 0) goto out;
                            d.r = *(const double*)((const char*)self + boff[id]);
                            d.k = Kind::Real;
                            sz[sp] = 16;
                            sp++;
                            pc += 8;
                            continue;
                        } else goto out;
                        if (!hit) goto out;
                        d.i = hit->i;
                        d.k = hit->k;
                        if (d.k != Kind::Real) d.retain();
                        sz[sp] = 16;
                        sp++;
                        pc += 8;
                        continue;
                    }
                    default: goto out;
                }
                d.k = Kind::Real;
                sp++;
                break;
            }
            case OP_FUSED_FIRST:
            case OP_FUSED_FIRST + 1:
            case OP_FUSED_FIRST + 2:
            case OP_FUSED_LAST: {
                const uint32_t ref = iword(base + pc + 4);
                const uint32_t op = (w >> 24) - 0x20;
                const int inst = op == OP_PUSHLOC ? LOCAL : (op == OP_PUSHGLB ? GLOBAL : (int)(int16_t)(w & 0xFFFF));
                const uint32_t cls = (ref >> 24) & 7;
                const int id = (int)(ref & 0xFFFFFF);
                const Value* hit = nullptr;
                double builtin_value = 0;
                if (cls == VC_LOCAL) hit = &locals[id];
                else if (cls == VC_NORMAL) {
                    if (inst == GLOBAL) hit = R->global_self.vars.find(id);
                    else if (inst == SELF && self_ok) hit = self->vars.find(id);
                    if (!hit) goto out;
                } else if (cls == VC_BUILTIN) {
                    if (inst != SELF || !self_ok || id >= boff_count || boff[id] < 0) goto out;
                    builtin_value = *(const double*)((const char*)self + boff[id]);
                } else goto out;
                const uint32_t cw = iword(base + pc + 8);
                const uint32_t ct = (cw >> 16) & 15;
                uint32_t n;
                bool res;
                if (ct == T_STRING) {
                    String* const c = const_string((int)iword(base + pc + 12));
                    if (!hit || hit->k != Kind::Str || !c) goto out;
                    const String* const x = hit->s;
                    n = 8;
                    res = (x == c || same_text(x->s, c->s)) == (((iword(base + pc + 8 + n) >> 8) & 0xFF) == 3);
                } else {
                    double y;
                    if (ct == T_SHORT) {
                        y = (double)(int16_t)(cw & 0xFFFF);
                        n = 4;
                    } else if (ct == T_INT || ct == T_BOOL) {
                        y = (double)(int32_t)iword(base + pc + 12);
                        n = 8;
                    } else {
                        const uint64_t b = (uint64_t)iword(base + pc + 12) | ((uint64_t)iword(base + pc + 16) << 32);
                        std::memcpy(&y, &b, 8);
                        n = 12;
                    }
                    if (hit && hit->k != Kind::Real) goto out;
                    const double x = hit ? hit->r : builtin_value;
                    const int c = real_cmp(x, y);
                    switch ((iword(base + pc + 8 + n) >> 8) & 0xFF) {
                        case 1: res = c < 0; break;
                        case 2: res = c <= 0; break;
                        case 3: res = c == 0; break;
                        case 4: res = c != 0; break;
                        case 5: res = c >= 0; break;
                        case 6: res = c > 0; break;
                        default: res = false; break;
                    }
                }
                const uint32_t bw = iword(base + pc + 12 + n);
                pc = res == ((bw >> 24) == OP_BT) ? branch_target(bw, pc + 12 + n) : pc + 16 + n;
                break;
            }
            case OP_POP: {
                if (t1 == T_SHORT || sp <= floor) goto out;
                const uint32_t ref = iword(base + pc + 4);
                const uint32_t vt = (ref >> 24) & 0xF8;
                const int inst = (int16_t)(w & 0xFFFF);
                if (vt != VT_ARRAY && vt != VT_STACKTOP && t1 != T_INT) {
                    const uint32_t cls = (ref >> 24) & 7;
                    const int id = (int)(ref & 0xFFFFFF);
                    Value* slot = nullptr;
                    if (cls == VC_LOCAL) slot = &locals[id];
                    else if (cls == VC_NORMAL && inst == GLOBAL) slot = &R->global_self.vars.get(id);
                    else if (cls == VC_NORMAL && inst == SELF) slot = &self->vars.get(id);
                    if (slot) {
                        Value& top = stk[--sp];
                        if (slot->k != Kind::Real) slot->release();
                        slot->i = top.i;
                        slot->k = top.k;
                        top.k = Kind::Undef;
                        pc += 8;
                        break;
                    }
                }
                g_where.back().second = pc;
                g_sp = sp;
                pop_var_general(f, t1, inst, ref, vt);
                sp = g_sp;
                pc += 8;
                break;
            }
            case OP_POPZ: {
                if (sp <= floor) goto out;
                Value& top = stk[--sp];
                if (top.k != Kind::Real) top.release();
                pc += 4;
                break;
            }
            case OP_CONV: {
                if (sp <= floor || stk[sp - 1].k != Kind::Real) goto out;
                Value& v = stk[sp - 1];
                const uint32_t t2 = (w >> 20) & 15;
                if (t2 == T_BOOL) v.r = real_truthy(v.r) ? 1 : 0;
                else if (t2 == T_INT || t2 == T_LONG) {
                    if (!(v.r > -2147483648.0 && v.r < 2147483648.0 && (double)(int32_t)v.r == v.r)) v.r = __builtin_trunc(v.r);
                }
                sz[sp - 1] = g_hot_size[t2];
                pc += 4;
                break;
            }
            case OP_ADD:
            case OP_SUB:
            case OP_MUL:
            case OP_DIV: {
                if (sp - 2 < floor || stk[sp - 1].k != Kind::Real || stk[sp - 2].k != Kind::Real) goto out;
                const double y = stk[sp - 1].r;
                double& x = stk[sp - 2].r;
                const uint32_t op = w >> 24;
                if (op == OP_ADD) x = x + y;
                else if (op == OP_SUB) x = x - y;
                else if (op == OP_MUL) x = x * y;
                else x = y != 0 ? x / y : 0.0;
                sp--;
                const uint8_t a = g_hot_size[t1], b = g_hot_size[(w >> 20) & 15];
                sz[sp - 1] = a > b ? a : b;
                pc += 4;
                break;
            }
            case OP_CMP: {
                if (sp - 2 < floor) goto out;
                Value& rb = stk[sp - 1];
                Value& ra = stk[sp - 2];
                const uint32_t kind = (w >> 8) & 0xFF;
                bool res;
                if (ra.k == Kind::Real && rb.k == Kind::Real) {
                    const double x = ra.r, y = rb.r;
                    const int c = real_cmp(x, y);
                    switch (kind) {
                        case 1: res = c < 0; break;
                        case 2: res = c <= 0; break;
                        case 3: res = c == 0; break;
                        case 4: res = c != 0; break;
                        case 5: res = c >= 0; break;
                        case 6: res = c > 0; break;
                        default: res = false; break;
                    }
                } else if (ra.k == Kind::Str && rb.k == Kind::Str && (kind == 3 || kind == 4)) {
                    String* const x = ra.s;
                    String* const y = rb.s;
                    res = (x == y || same_text(x->s, y->s)) == (kind == 3);
                    if (!y->pinned) drop_string(y);
                    if (!x->pinned) drop_string(x);
                    rb.k = Kind::Undef;
                } else {
                    res = cmp((int)kind, ra, rb);
                    rb.release();
                    ra.release();
                }
                sp--;
                stk[sp - 1].r = res ? 1 : 0;
                stk[sp - 1].k = Kind::Real;
                sz[sp - 1] = 4;
                pc += 4;
                break;
            }
            case OP_B: pc = branch_target(w, pc); break;
            case OP_BT:
            case OP_BF: {
                if (sp <= floor) goto out;
                Value& top = stk[--sp];
                bool t;
                if (top.k == Kind::Real) {
                    t = real_truthy(top.r);
                } else {
                    t = top.truthy();
                    top.release();
                }
                pc = t == ((w >> 24) == OP_BT) ? branch_target(w, pc) : pc + 4;
                break;
            }
            case OP_DUP: {
                int size = g_hot_size[t1];
                int n = w & 0xFF;
                int swap = ((w >> 8) & 0x7F) >> 3;
                if (t1 == T_SHORT) {
                    size = 16;
                    const int tmp = n;
                    n = swap;
                    swap = tmp;
                }
                if (swap) goto out;
                int bytes = (n + 1) * size, count = 0, i = sp - 1;
                while (bytes > 0 && i >= floor) {
                    bytes -= sz[i--];
                    count++;
                }
                if (sp + count > STACK) goto out;
                const int from = sp - count;
                for (int k = 0; k < count; k++) {
                    Value& src = stk[from + k];
                    Value& dst = stk[sp + k];
                    dst.i = src.i;
                    dst.k = src.k;
                    if (dst.k != Kind::Real) dst.retain();
                    sz[sp + k] = sz[from + k];
                }
                sp += count;
                pc += 4;
                break;
            }
            case OP_CALL:
                g_where.back().second = pc;
                g_sp = sp;
                call_direct(w, base, pc, f);
                sp = g_sp;
                pc += 8;
                break;
            case OP_BREAK:
                g_where.back().second = pc;
                g_sp = sp;
                break_op(w, base, pc, f.code);
                sp = g_sp;
                pc += t1 == T_INT ? 8 : 4;
                break;
            case OP_EXIT:
                pc = PC_END;
                goto out;
            default: goto out;
        }
    }
out:
    g_sp = sp;
    return pc;
}

class CallArgs {
    union {
        Value small[16];
    };
    std::vector<Value> big;
    int used = 0;

public:
    Value* data;

    explicit CallArgs(int count) {
        if (count > 16) {
            big.resize(count);
            data = big.data();
            return;
        }
        for (Value& v : small) new (&v) Value();
        used = count;
        data = small;
    }

    ~CallArgs() {
        for (int i = 0; i < used; i++) small[i].~Value();
    }
};

static void call_direct(uint32_t w, const uint8_t* base, uint32_t pc, Frame& f) {
    const int count = (int)(w & 0xFFFF);
    const int fn = (int)(iword(base + pc + 4) & 0xFFFFFF);
    if (__builtin_expect(count > g_sp - g_floor, 0)) {
        CallArgs call_args(count);
        Value* av = call_args.data;
        for (int i = 0; i < count; i++) av[i] = pop();
        push(call_function(fn, f, av, count));
        return;
    }
    Value* args = &g_stack[g_sp - count];
    for (int a = 0, b = count - 1; a < b; a++, b--) args[a].swap(args[b]);
    Value r = call_function(fn, f, args, count);
    for (int i = 0; i < count; i++) args[i].release();
    g_sp -= count;
    push(std::move(r));
}

Value call_function(int fn, Frame& f, Value* args, int argc) {
    if (fn < 0 || fn >= (int)g_funcs.size()) return Value();
    FuncRef& r = g_funcs[fn];
    if (r.script >= 0) return call_script(r.script, f, args, argc);
    if (r.native) return r.native(f, args, argc);
    log_once("unimplemented function " + r.name + " called");
    return Value();
}

Value call_script(int script, Frame& f, Value* args, int argc) {
    if (script < 0 || script >= (int)g_game->scripts.size()) return Value();
    int code = g_game->scripts[script].code;
    return run_code(code, f.self, f.other, args, argc);
}

bool callable(const Value& fn) {
    if (fn.is_method()) return fn.m->fn >= 0 && fn.m->fn < (int)g_funcs.size();
    if (fn.is_num()) return fn.as_int() >= 0 && fn.as_int() < (int)g_game->scripts.size();
    return false;
}

Value call_value_on(Frame& f, const Value& fn, Instance* self, Value* args, int argc) {
    Frame g = f;
    if (fn.is_method()) {
        Method* m = fn.m;
        Instance* s = self;
        if (m->bound.is_struct()) {
            if (m->bound.o != &R->global_self) s = m->bound.o;
        } else if (m->bound.is_num()) {
            if (Instance* b = find_instance(m->bound.as_int())) s = b;
        }
        g.other = f.self;
        g.self = s ? s : f.self;
        return call_function(m->fn, g, args, argc);
    }
    if (fn.is_num()) {
        if (self) g.self = self;
        return call_script(fn.as_int(), g, args, argc);
    }
    return Value();
}

Value call_value(Frame& f, const Value& fn, Value* args, int argc) { return call_value_on(f, fn, nullptr, args, argc); }

static int fn_of(const Value& v) {
    if (v.is_method()) return v.m->fn;
    if (v.is_num()) return script_function(v.as_int());
    return -1;
}

static int code_of_fn(int fn) {
    if (fn < 0 || fn >= (int)g_funcs.size() || g_funcs[fn].script < 0) return -1;
    return g_game->scripts[g_funcs[fn].script].code;
}

Value run_code(int code, Instance* self, Instance* other, Value* args, int argc) {
    if (code < 0 || code >= (int)g_game->codes.size()) return Value();
    if (g_depth > 400) {
        plat::log("recursion too deep in %s", g_game->codes[code].name);
        return Value();
    }
    for (const TextHook& h : g_game->text_hooks) {
        if (h.code != code) continue;
        Value out;
        if (run_text_hook(h.table, args, argc, out)) return out;
        break;
    }
    const Code& c = g_game->codes[code];
    crumb::Code running(c.name);
#if defined(PORT_DEV)
    struct SlowScript {
        const Code& c;
        uint64_t start;
        bool outer;
        ~SlowScript() {
            if (!outer) return;
            uint64_t us = plat::time_us() - start;
            if (us < 30000) return;
#if defined(__NDS__)
            static std::unordered_set<const char*> told;
            if (!told.insert(c.name).second) return;
#endif
            plat::log("slow script: %s took %llu ms", c.name, (unsigned long long)(us / 1000));
        }
    } slow_script{c, g_depth == 0 ? plat::time_us() : 0, g_depth == 0};
#endif
    if (plat::options().trace) log_once(std::string("run ") + c.name);
    const Code& root = g_game->codes[c.root >= 0 ? c.root : code];
#if defined(__NDS__)
    PagedRoot* paged = g_game->code_blob.empty() ? pager_fetch(c.root >= 0 ? c.root : code) : nullptr;
    if (g_game->code_blob.empty() && !paged) {
        plat::log("can't read bytecode for %s", c.name);
        return Value();
    }
    PagePin pin(paged);
    struct WindowPin {
        CodeWindow* w = nullptr;
        ~WindowPin() {
            if (w) w->pins--;
        }
    } wpin;
    const uint32_t coff = paged ? c.at - paged->at : 0;
    const uint8_t* base = paged ? (paged->windowed ? nullptr : paged->bytes + coff) : g_game->code_blob.data() + c.at;
#else
    const uint8_t* base = g_game->code_blob.data() + c.at;
#endif
    uint32_t len = c.len;
    int stack_base = g_sp;
    int slots = root.slots;
    if (g_sp + slots + 64 >= STACK) return Value();
    Value* locals = &g_stack[g_sp];
    for (int i = 0; i < slots; i++) g_size[g_sp + i] = 16;
    g_sp += slots;
#if defined(PORT_DEV)
    {
        static int peak = 0;
        if (g_sp > peak + 31) {
            peak = g_sp;
            plat::log("value stack peak %d slots, depth %d, in %s", peak, g_depth, c.name);
        }
    }
#endif
    int frame_base = g_sp;
    int outer_floor = g_floor;
    g_floor = frame_base;
    int cap = std::max(std::max(argc, c.args), 16);
    alignas(Value) unsigned char small[16 * sizeof(Value)];
    std::unique_ptr<unsigned char[]> big;
    Value* argv = reinterpret_cast<Value*>(small);
    if (cap > 16) {
        big.reset(new unsigned char[(size_t)cap * sizeof(Value)]);
        argv = reinterpret_cast<Value*>(big.get());
    }
    for (int i = 0; i < argc; i++) new (&argv[i]) Value(args[i]);
    Frame f{self ? self : &R->global_self, other ? other : &R->global_self, locals, argv, argc, code, cap};
    struct ArgGuard {
        Frame& f;
        ~ArgGuard() {
            for (int i = 0; i < f.argc; i++) f.args[i].release();
        }
    } arg_guard{f};
    std::vector<Env> envs;
    Value result(0.0);
    if (g_flat_arrays) result = Value();
    g_depth++;
    g_where.push_back({code, 0});
#define SYNC() (g_where.back().second = pc)
    uint32_t pc = c.start;
#if defined(__NDS__)
    uint32_t win_lo = 0, win_hi = paged && paged->windowed ? 0 : len;
#endif
    while (pc < len) {
#if defined(__NDS__)
        if (pc < win_lo || pc >= win_hi) {
            CodeWindow* w = window_get(paged, coff + pc);
            if (!w) {
                plat::log("can't read bytecode for %s at +%x", c.name, (unsigned)pc);
                break;
            }
            if (wpin.w) wpin.w->pins--;
            wpin.w = w;
            win_lo = w->start > coff ? w->start - coff : 0;
            win_hi = std::min(len, std::min(w->start + WIN_BYTES, paged->len) - coff);
            base = w->buf + ((int64_t)coff - (int64_t)w->start);
        }
        pc = hot_run(base, pc, win_lo, win_hi, f);
        if (pc >= len) break;
        if (pc < win_lo || pc >= win_hi) continue;
#else
        pc = hot_run(base, pc, 0, len, f);
        if (pc >= len) break;
#endif
        uint32_t w = iword(base + pc);
        if ((w >> 26) == (OP_FUSED_FIRST >> 2)) w -= 0x20000000u;
        uint8_t op = (uint8_t)(w >> 24);
        uint8_t t1 = (w >> 16) & 15;
        uint8_t t2 = (w >> 20) & 15;
        int16_t lo = (int16_t)(w & 0xFFFF);
        switch (op) {
            case OP_PUSH:
            case OP_PUSHLOC:
            case OP_PUSHGLB:
            case OP_PUSHBLTN:
            case OP_PUSHI: {
                switch (t1) {
                    case T_SHORT:
                        push(Value((double)lo), 4);
                        pc += 4;
                        break;
                    case T_INT:
                    case T_BOOL:
                        push(Value((double)(int32_t)iword(base + pc + 4)), 4);
                        pc += 8;
                        break;
                    case T_FUNC: {
                        int fn = (int)(iword(base + pc + 4) & 0x07FFFFFF);
                        push(Value::method(new_method(fn, Value())), 4);
                        pc += 8;
                        break;
                    }
                    case T_FLOAT: {
                        uint32_t b = iword(base + pc + 4);
                        float fl;
                        std::memcpy(&fl, &b, 4);
                        push(Value((double)fl), 4);
                        pc += 8;
                        break;
                    }
                    case T_DOUBLE: {
                        uint64_t b = (uint64_t)iword(base + pc + 4) | ((uint64_t)iword(base + pc + 8) << 32);
                        double d;
                        std::memcpy(&d, &b, 8);
                        push(Value(d), 8);
                        pc += 12;
                        break;
                    }
                    case T_LONG: {
                        uint64_t b = (uint64_t)iword(base + pc + 4) | ((uint64_t)iword(base + pc + 8) << 32);
                        push(Value::int64((int64_t)b), 8);
                        pc += 12;
                        break;
                    }
                    case T_STRING:
                        push(Value(const_string((int)iword(base + pc + 4))), 4);
                        pc += 8;
                        break;
                    case T_VAR: {
                        uint32_t ref = iword(base + pc + 4);
                        uint32_t vt = (ref >> 24) & 0xF8;
                        int inst = lo;
                        if (op == OP_PUSHLOC) inst = LOCAL;
                        else if (op == OP_PUSHGLB) inst = GLOBAL;
                        if (vt == VT_ARRAY) {
                            SYNC();
                            push_array_var(f, ref);
                        } else if (vt == VT_STACKTOP) {
                            SYNC();
                            push_stacktop_var(f, ref);
                        } else if (vt == VT_MULTI) {
                            SYNC();
                            int index = (int)pop().integer();
                            Value who = pop_target();
                            Value whole = get_var(f, who, ref, -1);
                            push(whole.is_arr() ? array_get(whole, index) : Value());
                        } else if (vt == VT_MULTIPOP) {
                            SYNC();
                            int index = (int)pop().integer();
                            Value who = pop_target();
                            Value* slot = write_slot(f, who, ref);
                            Value sub;
                            if (slot && index >= 0) {
                                if (!slot->is_arr()) *slot = new_array_value(g_owner);
                                else if (slot->a->owner != g_owner && slot->a->refs > 1) {
                                    Array* a = new_array();
                                    a->owner = g_owner;
                                    a->rows = slot->a->rows;
                                    *slot = Value::array(a);
                                }
                                auto& items = array_items(slot->a);
                                if (index >= (int)items.size()) grow_items(items, (size_t)index + 1);
                                Value& e = items[index];
                                if (!e.is_arr()) e = new_array_value(g_owner);
                                else if (e.a->owner != g_owner && e.a->refs > 1) {
                                    Array* a = new_array();
                                    a->owner = g_owner;
                                    a->rows = e.a->rows;
                                    e = Value::array(a);
                                }
                                sub = e;
                            }
                            push(std::move(sub));
                        } else if (inst == STACKTOP) {
                            SYNC();
                            push_stacktop_var(f, ref);
                        } else {
                            uint32_t cls = (ref >> 24) & 7;
                            uint32_t id = ref & 0xFFFFFF;
                            const Value* hit = nullptr;
                            if (cls == VC_LOCAL) hit = &f.locals[id];
                            else if (cls == VC_NORMAL && inst == GLOBAL) hit = R->global_self.vars.find((int)id);
                            else if (cls == VC_NORMAL && inst == SELF && f.self && !plain_struct(f.self)) hit = f.self->vars.find((int)id);
                            if (hit) {
                                push(*hit);
                            } else {
                                SYNC();
                                push(get_var(f, Value((double)inst), ref, -1));
                            }
                        }
                        pc += 8;
                        break;
                    }
                    default: pc += 4; break;
                }
                break;
            }
            case OP_POP: {
                if (t1 == T_SHORT) {
                    int n = lo == 5 ? 3 : 4;
                    if (g_sp - n >= frame_base) {
                        int b = g_sp - n;
                        Value e1 = std::move(g_stack[g_sp - 1]);
                        uint8_t s1 = g_size[g_sp - 1];
                        for (int k = g_sp - 1; k > b; k--) {
                            g_stack[k] = std::move(g_stack[k - 1]);
                            g_size[k] = g_size[k - 1];
                        }
                        g_stack[b] = std::move(e1);
                        g_size[b] = s1;
                    }
                    pc += 4;
                    break;
                }
                uint32_t ref = iword(base + pc + 4);
                uint32_t vt = (ref >> 24) & 0xF8;
                if (vt != VT_ARRAY && vt != VT_STACKTOP && t1 != T_INT) {
                    uint32_t cls = (ref >> 24) & 7;
                    uint32_t id = ref & 0xFFFFFF;
                    Value* slot = nullptr;
                    if (cls == VC_LOCAL) slot = &f.locals[id];
                    else if (cls == VC_NORMAL && lo == GLOBAL) slot = &R->global_self.vars.get((int)id);
                    else if (cls == VC_NORMAL && lo == SELF && f.self) slot = &f.self->vars.get((int)id);
                    if (slot) {
                        *slot = pop();
                        pc += 8;
                        break;
                    }
                }
                SYNC();
                pop_var_general(f, t1, lo, ref, vt);
                pc += 8;
                break;
            }
            case OP_POPZ:
                if (g_sp > g_floor && g_stack[g_sp - 1].k == Kind::Real) {
                    g_sp--;
                } else {
                    SYNC();
                    pop();
                }
                pc += 4;
                break;
            case OP_DUP: {
                int size = SIZE[t1];
                int n = lo & 0xFF;
                int swap = ((lo >> 8) & 0x7F) >> 3;
                if (t1 == T_SHORT) {
                    size = 16;
                    std::swap(n, swap);
                }
                if (swap) {
                    if (!(t1 == T_VAR && n == 0)) dup_swap(n * size, swap * size, frame_base);
                } else {
                    int count = slots_for((n + 1) * size, frame_base);
                    int from = g_sp - count;
                    for (int i = 0; i < count; i++) push(g_stack[from + i], g_size[from + i]);
                }
                pc += 4;
                break;
            }
            case OP_CONV: {
                if (g_sp > frame_base) {
                    Value& v = g_stack[g_sp - 1];
                    if (t2 == T_BOOL && !v.is_str()) v = Value(v.truthy());
                    else if ((t2 == T_INT || t2 == T_LONG) && v.k == Kind::Real) {
                        if (!(v.r > -2147483648.0 && v.r < 2147483648.0 && (double)(int32_t)v.r == v.r)) v.r = std::trunc(v.r);
                    }
                    else if (t2 == T_DOUBLE && v.k == Kind::Int64) v = Value((double)v.i);
                    g_size[g_sp - 1] = SIZE[t2];
                }
                pc += 4;
                break;
            }
            case OP_MUL:
            case OP_DIV:
            case OP_REM:
            case OP_MOD:
            case OP_ADD:
            case OP_SUB:
            case OP_AND:
            case OP_OR:
            case OP_XOR:
            case OP_SHL:
            case OP_SHR: {
                if ((op == OP_ADD || op == OP_SUB || op == OP_MUL) && g_sp - 2 >= g_floor && g_stack[g_sp - 1].k == Kind::Real &&
                    g_stack[g_sp - 2].k == Kind::Real) {
                    double y = g_stack[g_sp - 1].r;
                    double& x = g_stack[g_sp - 2].r;
                    x = op == OP_ADD ? x + y : (op == OP_SUB ? x - y : x * y);
                    g_sp--;
                    g_size[g_sp - 1] = std::max(SIZE[t1], SIZE[t2]);
                    pc += 4;
                    break;
                }
                SYNC();
                Value b = pop();
                Value a = pop();
                push(arith(op, a, b), std::max(SIZE[t1], SIZE[t2]));
                pc += 4;
                break;
            }
            case OP_NEG: {
                SYNC();
                Value a = pop();
                push(a.k == Kind::Int64 ? Value::int64(-a.i) : Value(-to_real(a)), SIZE[t1]);
                pc += 4;
                break;
            }
            case OP_NOT: {
                SYNC();
                Value a = pop();
                if (t1 == T_BOOL) push(Value(!a.truthy()), 4);
                else if (a.k == Kind::Int64) push(Value::int64(~a.i), 8);
                else push(Value((double)~a.integer()), SIZE[t1]);
                pc += 4;
                break;
            }
            case OP_CMP: {
                if (g_sp - 2 >= g_floor && g_stack[g_sp - 1].k == Kind::Real && g_stack[g_sp - 2].k == Kind::Real) {
                    double x = g_stack[g_sp - 2].r, y = g_stack[g_sp - 1].r;
                    int c = real_cmp(x, y);
                    bool res = false;
                    switch ((w >> 8) & 0xFF) {
                        case 1: res = c < 0; break;
                        case 2: res = c <= 0; break;
                        case 3: res = c == 0; break;
                        case 4: res = c != 0; break;
                        case 5: res = c >= 0; break;
                        case 6: res = c > 0; break;
                    }
                    g_sp--;
                    g_stack[g_sp - 1].r = res ? 1 : 0;
                    g_size[g_sp - 1] = 4;
                    pc += 4;
                    break;
                }
                SYNC();
                Value b = pop();
                Value a = pop();
                push(Value(cmp((w >> 8) & 0xFF, a, b)), 4);
                pc += 4;
                break;
            }
            case OP_B: pc = branch_target(w, pc); break;
            case OP_BT:
            case OP_BF: {
                bool t;
                if (g_sp > g_floor && g_stack[g_sp - 1].k == Kind::Real) {
                    t = real_truthy(g_stack[--g_sp].r);
                } else {
                    SYNC();
                    t = pop().truthy();
                }
                pc = t == (op == OP_BT) ? branch_target(w, pc) : pc + 4;
                break;
            }
            case OP_PUSHENV: {
                SYNC();
                Value target = pop_target();
                Env e;
                e.at = 0;
                e.self = f.self;
                e.other = f.other;
                if (target.is_struct()) {
                    e.hold = target;
                    e.list.push_back(target.o);
                } else if (target.is_num()) {
                    int t = target.as_int();
                    if (t == SELF) e.list.push_back(f.self);
                    else if (t == OTHER) e.list.push_back(f.other);
                    else if (t == GLOBAL) e.list.push_back(&R->global_self);
                    else collect(t, f, e.list);
                }
                if (e.list.empty() || !e.list[0]) {
                    pc = branch_target(w, pc);
                    break;
                }
                f.other = f.self;
                f.self = e.list[0];
                envs.push_back(std::move(e));
                pc += 4;
                break;
            }
            case OP_POPENV: {
                if (envs.empty()) {
                    pc += 4;
                    break;
                }
                Env& e = envs.back();
                if ((w & 0xFFFFFF) == 0xF00000) {
                    f.self = e.self;
                    f.other = e.other;
                    envs.pop_back();
                    pc += 4;
                    break;
                }
                e.at++;
                while (e.at < e.list.size() && !e.list[e.at]->is_struct && (e.list[e.at]->dead || !e.list[e.at]->active)) e.at++;
                if (e.at < e.list.size()) {
                    f.self = e.list[e.at];
                    pc = branch_target(w, pc);
                } else {
                    f.self = e.self;
                    f.other = e.other;
                    envs.pop_back();
                    pc += 4;
                }
                break;
            }
            case OP_CALL:
                SYNC();
                call_direct(w, base, pc, f);
                pc += 8;
                break;
            case OP_CALLV: {
                SYNC();
                int count = (uint16_t)lo;
                Value fnv = pop();
                Value selfv = pop();
                CallArgs call_args(count);
                Value* av = call_args.data;
                for (int i = 0; i < count; i++) av[i] = pop();
                push(call_value_on(f, fnv, value_target(f, selfv), av, count));
                pc += 4;
                break;
            }
            case OP_RET:
                SYNC();
                result = pop();
                pc = len;
                break;
            case OP_EXIT: pc = len; break;
            case OP_BREAK:
                SYNC();
                break_op(w, base, pc, code);
                pc += t1 == T_INT ? 8 : 4;
                break;
            default:
                SYNC();
                plat::log("bad opcode %02x at %s", op, current_location().c_str());
                pc = len;
                break;
        }
    }
#undef SYNC
    while (g_sp > stack_base) g_stack[--g_sp].release();
    g_floor = outer_floor;
    g_where.pop_back();
    g_depth--;
    return result;
}

static Value v_method(Frame& f, Value* a, int n) {
    if (n < 2) return Value();
    int fn = fn_of(a[1]);
    if (fn < 0) return Value();
    Value bound;
    if (a[0].is_struct()) {
        if (a[0].o != &R->global_self) bound = a[0];
    } else if (a[0].is_num()) {
        int t = a[0].as_int();
        Instance* i = t == STATIC ? nullptr : value_target(f, a[0]);
        if (i && i != &R->global_self) bound = self_value(i);
    }
    return Value::method(new_method(fn, bound));
}

static Value v_this(Frame& f, Value*, int) { return self_value(f.self); }
static Value v_other(Frame& f, Value*, int) { return self_value(f.other); }
static Value v_null_object(Frame&, Value*, int) { return Value(); }
static Value v_try(Frame&, Value*, int) { return Value(); }

static Value v_get_instance(Frame& f, Value* a, int n) {
    if (n < 1) return Value((double)NOONE);
    if (a[0].is_struct()) return a[0];
    Instance* i = value_target(f, a[0]);
    return self_value(i);
}

static Value v_new_array(Frame&, Value* a, int n) {
    Value out = new_array_value(g_owner);
    auto& items = array_items(out.a);
    items.assign(a, a + n);
    return out;
}

static Value v_new_object(Frame& f, Value* a, int n) {
    if (n < 1) return Value();
    int fn = fn_of(a[0]);
    Instance* s = new_struct();
    Value out = Value::structure(s);
    int code = code_of_fn(fn);
    if (code >= 0) s->proto = static_of(code);
    Frame g = f;
    g.other = f.self;
    g.self = s;
    call_function(fn, g, a + 1, n - 1);
    return out;
}

static Value v_method_get_index(Frame&, Value* a, int n) {
    if (n < 1 || !a[0].is_method()) return Value();
    return Value::method(new_method(a[0].m->fn, Value()));
}

static Value v_method_get_self(Frame&, Value* a, int n) {
    if (n < 1 || !a[0].is_method()) return Value();
    return a[0].m->bound;
}

static Value v_is_method(Frame&, Value* a, int n) { return Value(n > 0 && a[0].is_method()); }
static Value v_is_struct(Frame&, Value* a, int n) { return Value(n > 0 && a[0].is_struct()); }
static Value v_is_callable(Frame&, Value* a, int n) { return Value(n > 0 && callable(a[0])); }

static Value v_script_execute(Frame& f, Value* a, int n) {
    if (n < 1) return Value();
    return call_value(f, a[0], a + 1, n - 1);
}

static Value v_script_exists(Frame&, Value* a, int n) { return Value(n > 0 && callable(a[0])); }

static Value v_script_get_name(Frame&, Value* a, int n) {
    if (n < 1) return Value("");
    if (a[0].is_method()) return Value(function_name(a[0].m->fn));
    int s = a[0].as_int();
    if (s < 0 || s >= (int)g_game->scripts.size()) return Value("<undefined>");
    return Value(g_game->scripts[s].name);
}

static void vm_natives(std::vector<Native>& out) {
    static const Native list[] = {
        {"method", v_method},
        {"@@This@@", v_this},
        {"@@Other@@", v_other},
        {"@@NullObject@@", v_null_object},
        {"@@GetInstance@@", v_get_instance},
        {"@@NewGMLArray@@", v_new_array},
        {"@@NewGMLObject@@", v_new_object},
        {"@@try_hook@@", v_try},
        {"@@try_unhook@@", v_try},
        {"@@finish_catch@@", v_try},
        {"method_get_index", v_method_get_index},
        {"method_get_self", v_method_get_self},
        {"is_method", v_is_method},
        {"is_struct", v_is_struct},
        {"is_callable", v_is_callable},
        {"script_execute", v_script_execute},
        {"script_exists", v_script_exists},
        {"script_get_name", v_script_get_name},
    };
    for (const Native& n : list) {
        auto it = std::find_if(out.begin(), out.end(), [&](const Native& o) { return std::strcmp(o.name, n.name) == 0; });
        if (it != out.end()) *it = n;
        else out.push_back(n);
    }
}

void log_once(const std::string& msg) {
    static std::unordered_set<std::string> seen;
    if (seen.insert(msg).second) plat::log("%s", msg.c_str());
}

}
