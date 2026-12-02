#include <algorithm>
#include <cctype>
#include <climits>
#include <cmath>
#include <cstring>
#include <deque>
#include <unordered_map>
#include <unordered_set>

#include "../platform/platform.h"
#include "natives.h"

namespace gm {

static std::string text(const Value& v) { return v.is_str() ? v.str() : to_string(v); }
static int ds_id(const Value& v) { return v.is_num() ? (int)v.num() : -1; }
static std::vector<Value>* items_of(const Value& v) { return v.is_arr() ? &array_items(v.a) : nullptr; }

template <class T>
struct Pool {
    std::vector<T*> items;
    int add() {
        for (size_t i = 0; i < items.size(); i++) {
            if (!items[i]) {
                items[i] = new T();
                return (int)i;
            }
        }
        items.push_back(new T());
        return (int)items.size() - 1;
    }
    T* get(int id) const { return id >= 0 && id < (int)items.size() ? items[id] : nullptr; }
    T* get(const Value& v) const { return get(ds_id(v)); }
    T* take(int id) {
        T* t = get(id);
        if (t) items[id] = nullptr;
        return t;
    }
    void clear() {
        for (T* t : items) delete t;
        items.clear();
    }
};

enum Mark : uint8_t { MARK_NONE, MARK_MAP, MARK_LIST, MARK_GONE };

struct Slot {
    Value v;
    uint8_t mark = MARK_NONE;
};

static std::string key_of(const Value& k) {
    std::string out(1, k.is_str() ? 's' : k.is_num() ? 'n' : 'p');
    if (k.is_str()) return out + k.str();
    if (k.is_num()) {
        double d = k.num() + 0.0;
        out.append((const char*)&d, sizeof d);
    } else {
        const void* p = k.is_undef() ? nullptr : k.p;
        out.append((const char*)&p, sizeof p);
    }
    return out;
}

struct DsMap {
    std::vector<std::pair<Value, Slot>> items;
    std::unordered_map<std::string, int> index;
    const TextTable* text = nullptr;
    int at(const Value& key) const {
        auto it = index.find(key_of(key));
        return it == index.end() ? -1 : it->second;
    }
    Slot* find(const Value& key) {
        int i = at(key);
        return i < 0 ? nullptr : &items[i].second;
    }
    Slot& put(const Value& key) {
        auto r = index.emplace(key_of(key), (int)items.size());
        if (r.second) items.push_back({key, Slot()});
        return items[r.first->second].second;
    }
    void erase(int i) {
        index.erase(key_of(items[i].first));
        items.erase(items.begin() + i);
        for (size_t k = i; k < items.size(); k++) index[key_of(items[k].first)] = (int)k;
    }
    int table_pos(const Value& key) const { return text && key.is_str() ? text_find(*text, key.str()) : -1; }
    int table_count() const { return text ? (int)text->count : 0; }
    bool gone(const Value& key) const {
        int i = at(key);
        return i >= 0 && items[i].second.mark == MARK_GONE;
    }
    bool has(const Value& key) const {
        int i = at(key);
        if (i >= 0) return items[i].second.mark != MARK_GONE;
        std::string value;
        return text && key.is_str() && text_get(*text, key.str(), value);
    }
    bool get(const Value& key, Value& out) const {
        int i = at(key);
        if (i >= 0) {
            if (items[i].second.mark == MARK_GONE) return false;
            out = items[i].second.v;
            return true;
        }
        std::string value;
        if (!text || !key.is_str() || !text_get(*text, key.str(), value)) return false;
        out = Value(value);
        return true;
    }
    void remove(const Value& key) {
        if (table_pos(key) >= 0) {
            put(key) = {Value(), MARK_GONE};
            return;
        }
        int i = at(key);
        if (i >= 0) erase(i);
    }
    size_t size() const {
        if (!text) return items.size();
        size_t n = text->count;
        for (const auto& e : items) {
            bool in_table = table_pos(e.first) >= 0;
            if (e.second.mark == MARK_GONE) n -= in_table;
            else n += !in_table;
        }
        return n;
    }
    int span() const { return table_count() + (int)items.size(); }
    bool key_at(int pos, Value& key) const {
        if (pos < 0 || pos >= span()) return false;
        if (pos < table_count()) {
            std::string name;
            if (!text_entry(*text, pos, name, nullptr)) return false;
            key = Value(name);
            return !gone(key);
        }
        const auto& e = items[(size_t)(pos - table_count())];
        if (e.second.mark == MARK_GONE || table_pos(e.first) >= 0) return false;
        key = e.first;
        return true;
    }
    int pos_of(const Value& key) const {
        int p = table_pos(key);
        if (p >= 0) return p;
        int i = at(key);
        return i < 0 ? -1 : table_count() + i;
    }
    Value seek(int from, int step) const {
        Value key;
        for (int p = from; p >= 0 && p < span(); p += step) {
            if (key_at(p, key)) return key;
        }
        return Value();
    }
    template <class F>
    void each(F fn) const {
        if (!text) {
            for (const auto& e : items) fn(e.first, e.second);
            return;
        }
        Value key;
        for (int p = 0; p < span(); p++) {
            if (!key_at(p, key)) continue;
            int i = at(key);
            if (i >= 0) {
                fn(key, items[i].second);
                continue;
            }
            std::string name, value;
            if (text_entry(*text, p, name, &value)) fn(key, Slot{Value(value), MARK_NONE});
        }
    }
};

struct DsList {
    std::vector<Slot> items;
};

struct DsGrid {
    int w = 0, h = 0;
    std::vector<Value> cells;
    Value* at(int x, int y) { return x >= 0 && y >= 0 && x < w && y < h ? &cells[(size_t)y * w + x] : nullptr; }
};

struct DsPriority {
    std::vector<std::pair<Value, Value>> items;
};

struct DsQueue {
    std::deque<Value> items;
};

struct DsStack {
    std::vector<Value> items;
};

static Pool<DsMap> g_maps;
static Pool<DsList> g_lists;
static Pool<DsGrid> g_grids;
static Pool<DsPriority> g_prios;
static Pool<DsQueue> g_queues;
static Pool<DsStack> g_stacks;

static void free_map(int id);
static void free_list(int id);

static void free_marked(const Slot& s) {
    if (s.mark == MARK_MAP) free_map(ds_id(s.v));
    else if (s.mark == MARK_LIST) free_list(ds_id(s.v));
}

static void free_map(int id) {
    DsMap* m = g_maps.take(id);
    if (!m) return;
    for (auto& e : m->items) free_marked(e.second);
    delete m;
}

static void free_list(int id) {
    DsList* l = g_lists.take(id);
    if (!l) return;
    for (auto& s : l->items) free_marked(s);
    delete l;
}

int ds_map_new() { return g_maps.add(); }

static int ds_map_new_text(const TextTable& table) {
    int id = g_maps.add();
    g_maps.get(id)->text = &table;
    return id;
}

static bool path_ends(const std::string& path, const std::string& tail) {
    if (path.size() < tail.size()) return false;
    size_t at = path.size() - tail.size();
    for (size_t i = 0; i < tail.size(); i++) {
        char c = path[at + i] == '\\' ? '/' : path[at + i];
        if (std::tolower((unsigned char)c) != std::tolower((unsigned char)tail[i])) return false;
    }
    return at == 0 || path[at - 1] == '/' || path[at - 1] == '\\';
}

bool run_text_hook(int table, Value* args, int argc, Value& out) {
    const std::vector<TextTable>& texts = g_game->texts;
    if (table >= 0) {
        const TextTable& t = texts[(size_t)table];
        R->global_self.vars.get(var_id(t.var)) = Value((double)ds_map_new_text(t));
        out = Value();
        return true;
    }
    if (argc < 1 || !args[0].is_str()) return false;
    std::string path = args[0].str();
    for (const TextTable& t : texts) {
        if (t.kind != 1 || !path_ends(path, t.name)) continue;
        out = Value((double)ds_map_new_text(t));
        return true;
    }
    return false;
}
bool ds_map_valid(int id) { return g_maps.get(id) != nullptr; }

Value ds_map_get(int id, const Value& key) {
    DsMap* m = g_maps.get(id);
    Value out;
    if (m) m->get(key, out);
    return out;
}

void ds_map_put(int id, const Value& key, const Value& v, bool replace) {
    DsMap* m = g_maps.get(id);
    if (!m || (!replace && m->has(key))) return;
    Slot& s = m->put(key);
    s.v = v;
    s.mark = MARK_NONE;
}

void ds_map_remove(int id, const Value& key) {
    if (DsMap* m = g_maps.get(id)) m->remove(key);
}

void ds_map_free(int id) { free_map(id); }
int ds_list_new() { return g_lists.add(); }

void ds_list_push(int id, const Value& v) {
    if (DsList* l = g_lists.get(id)) l->items.push_back({v, MARK_NONE});
}

struct Packer {
    std::vector<uint8_t> b;
    void u32(uint32_t v) {
        for (int k = 0; k < 4; k++) b.push_back((uint8_t)(v >> (k * 8)));
    }
    void u64(uint64_t v) {
        for (int k = 0; k < 8; k++) b.push_back((uint8_t)(v >> (k * 8)));
    }
    void f64(double d) {
        uint64_t u;
        std::memcpy(&u, &d, 8);
        u64(u);
    }
    void value(const Value& v) {
        switch (v.k) {
            case Kind::Real:
                u32(0);
                f64(v.r);
                break;
            case Kind::Str:
                u32(1);
                u32((uint32_t)v.str().size());
                b.insert(b.end(), v.str().begin(), v.str().end());
                break;
            case Kind::Arr: {
                const auto& items = array_items(v.a);
                u32(2);
                u32((uint32_t)items.size());
                for (const Value& x : items) value(x);
                break;
            }
            case Kind::Int64:
                u32(10);
                u64((uint64_t)v.i);
                break;
            case Kind::Ptr:
                u32(3);
                u64((uint64_t)(uintptr_t)v.p);
                break;
            default: u32(5); break;
        }
    }
    Value hex() const {
        static const char digits[] = "0123456789ABCDEF";
        std::string out;
        out.reserve(b.size() * 2);
        for (uint8_t c : b) {
            out.push_back(digits[c >> 4]);
            out.push_back(digits[c & 15]);
        }
        return Value(out);
    }
};

static int hex_digit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

struct Unpacker {
    std::vector<uint8_t> b;
    size_t pos = 0;
    int version = 0;
    int64_t owner = 0;
    bool ok = true;
    bool open(const Value& src, int base) {
        std::string s = text(src);
        for (size_t i = 0; i + 1 < s.size(); i += 2) {
            int hi = hex_digit(s[i]), lo = hex_digit(s[i + 1]);
            if (hi < 0 || lo < 0) break;
            b.push_back((uint8_t)(hi * 16 + lo));
        }
        int id = s32();
        if (!ok) return false;
        if (id == base + 2) version = 3;
        else if (id != base + 3) return false;
        return true;
    }
    uint64_t raw(size_t n) {
        if (pos + n > b.size()) {
            ok = false;
            pos = b.size();
            return 0;
        }
        uint64_t u = 0;
        for (size_t k = 0; k < n; k++) u |= (uint64_t)b[pos + k] << (k * 8);
        pos += n;
        return u;
    }
    int32_t s32() { return (int32_t)(uint32_t)raw(4); }
    double f64() {
        uint64_t u = raw(8);
        double d;
        std::memcpy(&d, &u, 8);
        return d;
    }
    void fill(std::vector<Value>& items, int n) {
        for (int k = 0; k < n && ok; k++) items.push_back(value());
    }
    Value array() {
        Value out = new_array_value(owner);
        if (version != 3) {
            fill(array_items(out.a), s32());
            return out;
        }
        int rows = s32();
        if (rows == 1) {
            fill(array_items(out.a), s32());
            return out;
        }
        for (int r = 0; r < rows && ok; r++) {
            if (!g_flat_arrays) {
                if ((int)out.a->rows.size() <= r) out.a->rows.resize(r + 1);
                fill(out.a->rows[r], s32());
                continue;
            }
            Value row = new_array_value(owner);
            fill(array_items(row.a), s32());
            array_items(out.a).push_back(row);
        }
        return out;
    }
    Value value() {
        switch (s32()) {
            case 0: return Value(f64());
            case 1: {
                int32_t n = s32();
                if (n < 0 || pos + (size_t)n > b.size()) {
                    ok = false;
                    return Value(std::string());
                }
                std::string s((const char*)b.data() + pos, (size_t)n);
                pos += (size_t)n;
                return Value(s);
            }
            case 2: return array();
            case 3: return Value::ptr((void*)(uintptr_t)raw(8));
            case 7: return Value((double)s32());
            case 10: return Value::int64((int64_t)raw(8));
            case 13: return Value(f64() != 0);
            default: return Value();
        }
    }
};

static void json_text(const std::string& s, std::string& out) {
    out.push_back('"');
    for (char c : s) {
        if (c == '"' || c == '\\') {
            out.push_back('\\');
            out.push_back(c);
        } else if (c == '\n') {
            out += "\\n";
        } else if (c == '\r') {
            out += "\\r";
        } else if (c == '\t') {
            out += "\\t";
        } else {
            out.push_back(c);
        }
    }
    out.push_back('"');
}

static void json_value(const Slot& s, std::string& out);

static void json_map(int id, std::string& out) {
    out += "{";
    if (DsMap* m = g_maps.get(id)) {
        bool first = true;
        m->each([&](const Value& key, const Slot& slot) {
            if (!first) out += ",";
            first = false;
            json_text(text(key), out);
            out += ":";
            json_value(slot, out);
        });
    }
    out += "}";
}

static void json_list(int id, std::string& out) {
    out += "[";
    if (DsList* l = g_lists.get(id)) {
        for (size_t i = 0; i < l->items.size(); i++) {
            if (i) out += ",";
            json_value(l->items[i], out);
        }
    }
    out += "]";
}

static void json_value(const Slot& s, std::string& out) {
    if (s.mark == MARK_MAP) return json_map(ds_id(s.v), out);
    if (s.mark == MARK_LIST) return json_list(ds_id(s.v), out);
    const Value& v = s.v;
    if (v.is_str()) {
        json_text(v.str(), out);
    } else if (v.is_undef()) {
        out += "null";
    } else if (v.is_arr()) {
        out += "[";
        const auto& items = array_items(v.a);
        for (size_t i = 0; i < items.size(); i++) {
            if (i) out += ",";
            json_value({items[i], MARK_NONE}, out);
        }
        out += "]";
    } else {
        char buf[64];
        std::snprintf(buf, sizeof buf, "%.15g", v.num());
        out += buf;
    }
}

std::string json_write(int map) {
    std::string out;
    json_map(map, out);
    return out;
}

struct JsonReader {
    const std::string& s;
    size_t i = 0;
    void ws() {
        while (i < s.size() && (s[i] == ' ' || s[i] == '\n' || s[i] == '\r' || s[i] == '\t')) i++;
    }
    std::string str() {
        std::string out;
        i++;
        while (i < s.size() && s[i] != '"') {
            if (s[i] == '\\' && i + 1 < s.size()) {
                char c = s[++i];
                if (c == 'n') out.push_back('\n');
                else if (c == 't') out.push_back('\t');
                else if (c == 'r') out.push_back('\r');
                else if (c == 'b') out.push_back('\b');
                else if (c == 'f') out.push_back('\f');
                else if (c == 'u' && i + 4 < s.size()) {
                    out += utf8((uint32_t)std::strtoul(s.substr(i + 1, 4).c_str(), nullptr, 16));
                    i += 4;
                } else out.push_back(c);
            } else {
                out.push_back(s[i]);
            }
            i++;
        }
        i++;
        return out;
    }
    Slot value() {
        ws();
        if (i >= s.size()) return Slot();
        char c = s[i];
        if (c == '{') return {Value((double)object()), MARK_MAP};
        if (c == '[') return {Value((double)array()), MARK_LIST};
        if (c == '"') return {Value(str()), MARK_NONE};
        if (s.compare(i, 4, "true") == 0) {
            i += 4;
            return {Value(1.0), MARK_NONE};
        }
        if (s.compare(i, 5, "false") == 0) {
            i += 5;
            return {Value(0.0), MARK_NONE};
        }
        if (s.compare(i, 4, "null") == 0) {
            i += 4;
            return Slot();
        }
        char* end = nullptr;
        double d = std::strtod(s.c_str() + i, &end);
        i = end == s.c_str() + i ? i + 1 : (size_t)(end - s.c_str());
        return {Value(d), MARK_NONE};
    }
    int array() {
        int list = g_lists.add();
        i++;
        ws();
        while (i < s.size() && s[i] != ']') {
            Slot v = value();
            if (DsList* l = g_lists.get(list)) l->items.push_back(v);
            ws();
            if (i < s.size() && s[i] == ',') i++;
            ws();
        }
        i++;
        return list;
    }
    int object() {
        int map = g_maps.add();
        i++;
        ws();
        while (i < s.size() && s[i] == '"') {
            std::string key = str();
            ws();
            if (i < s.size() && s[i] == ':') i++;
            Slot v = value();
            if (DsMap* m = g_maps.get(map)) m->put(Value(key)) = v;
            ws();
            if (i < s.size() && s[i] == ',') i++;
            ws();
        }
        if (i < s.size() && s[i] == '}') i++;
        return map;
    }
};

int json_read(const std::string& s) {
    JsonReader r{s};
    r.ws();
    if (r.i >= s.size()) return -1;
    if (s[r.i] == '{') return r.object();
    if (s[r.i] != '[') return -1;
    int map = g_maps.add();
    int list = r.array();
    g_maps.get(map)->put(Value("default")) = {Value((double)list), MARK_LIST};
    return map;
}

static Value v_json_encode(Frame&, Value* a, int) { return Value(json_write(ds_id(a[0]))); }
static Value v_json_decode(Frame&, Value* a, int) { return Value((double)json_read(text(a[0]))); }

static DsMap* map_of(const Value& v) { return g_maps.get(v); }

static Value v_ds_map_create(Frame&, Value*, int) { return Value((double)g_maps.add()); }

static Value v_ds_map_destroy(Frame&, Value* a, int) {
    free_map(ds_id(a[0]));
    return Value(0.0);
}

static Value v_ds_map_clear(Frame&, Value* a, int) {
    if (DsMap* m = map_of(a[0])) {
        std::vector<std::pair<Value, Slot>> old;
        old.swap(m->items);
        m->index.clear();
        m->text = nullptr;
        for (auto& e : old) free_marked(e.second);
    }
    return Value(0.0);
}

static Value map_add(Value* a, uint8_t mark) {
    DsMap* m = map_of(a[0]);
    if (!m || m->has(a[1])) return Value(false);
    m->put(a[1]) = {a[2], mark};
    return Value(true);
}

static Value map_set(Value* a, uint8_t mark) {
    DsMap* m = map_of(a[0]);
    if (!m) return Value();
    Value old;
    m->get(a[1], old);
    m->put(a[1]) = {a[2], mark};
    return old;
}

static Value v_ds_map_add(Frame&, Value* a, int) { return map_add(a, MARK_NONE); }
static Value v_ds_map_add_list(Frame&, Value* a, int) { return map_add(a, MARK_LIST); }
static Value v_ds_map_add_map(Frame&, Value* a, int) { return map_add(a, MARK_MAP); }

static Value v_ds_map_set(Frame&, Value* a, int) {
    map_set(a, MARK_NONE);
    return Value(0.0);
}

static Value v_ds_map_set_pre(Frame&, Value* a, int) {
    map_set(a, MARK_NONE);
    return a[2];
}

static Value v_ds_map_set_post(Frame&, Value* a, int) { return map_set(a, MARK_NONE); }

static Value v_ds_map_replace_list(Frame&, Value* a, int) {
    map_set(a, MARK_LIST);
    return Value(0.0);
}

static Value v_ds_map_replace_map(Frame&, Value* a, int) {
    map_set(a, MARK_MAP);
    return Value(0.0);
}

static Value v_ds_map_find_value(Frame&, Value* a, int) {
    DsMap* m = map_of(a[0]);
    Value out;
    if (m) m->get(a[1], out);
    return out;
}

static Value v_ds_map_exists(Frame&, Value* a, int) {
    DsMap* m = map_of(a[0]);
    return Value(m && m->has(a[1]));
}

static Value v_ds_map_is_map(Frame&, Value* a, int) {
    DsMap* m = map_of(a[0]);
    Slot* s = m ? m->find(a[1]) : nullptr;
    return Value(s && s->mark == MARK_MAP);
}

static Value v_ds_map_is_list(Frame&, Value* a, int) {
    DsMap* m = map_of(a[0]);
    Slot* s = m ? m->find(a[1]) : nullptr;
    return Value(s && s->mark == MARK_LIST);
}

static Value v_ds_map_delete(Frame&, Value* a, int) {
    ds_map_remove(ds_id(a[0]), a[1]);
    return Value(0.0);
}

static Value v_ds_map_size(Frame&, Value* a, int) {
    DsMap* m = map_of(a[0]);
    return Value(m ? (double)m->size() : 0.0);
}

static Value v_ds_map_empty(Frame&, Value* a, int) {
    DsMap* m = map_of(a[0]);
    return Value(!m || !m->size());
}

static Value v_ds_map_find_first(Frame&, Value* a, int) {
    DsMap* m = map_of(a[0]);
    return m ? m->seek(0, 1) : Value();
}

static Value v_ds_map_find_last(Frame&, Value* a, int) {
    DsMap* m = map_of(a[0]);
    return m ? m->seek(m->span() - 1, -1) : Value();
}

static Value v_ds_map_find_next(Frame&, Value* a, int) {
    DsMap* m = map_of(a[0]);
    int i = m ? m->pos_of(a[1]) : -1;
    return i >= 0 ? m->seek(i + 1, 1) : Value();
}

static Value v_ds_map_find_previous(Frame&, Value* a, int) {
    DsMap* m = map_of(a[0]);
    int i = m ? m->pos_of(a[1]) : -1;
    return i > 0 ? m->seek(i - 1, -1) : Value();
}

static Value map_to_array(Frame& f, Value* a, int n, bool keys) {
    Value out = n > 1 && a[1].is_arr() ? a[1] : new_array_value(array_owner(f));
    auto& items = array_items(out.a);
    if (DsMap* m = map_of(a[0])) {
        m->each([&](const Value& key, const Slot& slot) { items.push_back(keys ? key : slot.v); });
    }
    return out;
}

static Value v_ds_map_keys_to_array(Frame& f, Value* a, int n) { return map_to_array(f, a, n, true); }
static Value v_ds_map_values_to_array(Frame& f, Value* a, int n) { return map_to_array(f, a, n, false); }

static Value v_ds_map_copy(Frame&, Value* a, int) {
    DsMap* d = map_of(a[0]);
    DsMap* s = map_of(a[1]);
    if (!d || !s || d == s) return Value(0.0);
    d->items.clear();
    d->index = s->index;
    d->text = s->text;
    for (auto& e : s->items) d->items.push_back({e.first, {e.second.v, e.second.mark == MARK_GONE ? MARK_GONE : MARK_NONE}});
    return Value(0.0);
}

static Value v_ds_map_write(Frame&, Value* a, int) {
    DsMap* m = map_of(a[0]);
    if (!m) return Value(std::string());
    Packer p;
    p.u32(403);
    p.u32((uint32_t)m->size());
    m->each([&](const Value& key, const Slot& slot) {
        p.value(key);
        p.value(slot.v);
    });
    return p.hex();
}

static Value v_ds_map_read(Frame& f, Value* a, int) {
    DsMap* m = map_of(a[0]);
    Unpacker u;
    u.owner = array_owner(f);
    if (!m || !u.open(a[1], 400)) return Value(false);
    v_ds_map_clear(f, a, 1);
    for (int n = u.s32(); n > 0 && u.ok; n--) {
        Value key = u.value();
        Value v = u.value();
        if (u.ok && !m->has(key)) m->put(key) = {v, MARK_NONE};
    }
    return Value(u.ok);
}

static DsList* list_of(const Value& v) { return g_lists.get(v); }

static Value v_ds_list_create(Frame&, Value*, int) { return Value((double)g_lists.add()); }

static Value v_ds_list_destroy(Frame&, Value* a, int) {
    free_list(ds_id(a[0]));
    return Value(0.0);
}

static Value v_ds_list_clear(Frame&, Value* a, int) {
    if (DsList* l = list_of(a[0])) {
        std::vector<Slot> old;
        old.swap(l->items);
        for (auto& s : old) free_marked(s);
    }
    return Value(0.0);
}

static Value v_ds_list_add(Frame&, Value* a, int n) {
    if (DsList* l = list_of(a[0])) {
        for (int i = 1; i < n; i++) l->items.push_back({a[i], MARK_NONE});
    }
    return Value(0.0);
}

static Value v_ds_list_size(Frame&, Value* a, int) {
    DsList* l = list_of(a[0]);
    return Value(l ? (double)l->items.size() : 0.0);
}

static Value v_ds_list_empty(Frame&, Value* a, int) {
    DsList* l = list_of(a[0]);
    return Value(!l || l->items.empty());
}

static Slot* list_slot(const Value& id, const Value& pos) {
    DsList* l = list_of(id);
    int i = inum(pos);
    return l && i >= 0 && i < (int)l->items.size() ? &l->items[i] : nullptr;
}

static Value v_ds_list_find_value(Frame&, Value* a, int) {
    Slot* s = list_slot(a[0], a[1]);
    return s ? s->v : Value();
}

static Value v_ds_list_find_index(Frame&, Value* a, int) {
    if (DsList* l = list_of(a[0])) {
        for (size_t i = 0; i < l->items.size(); i++) {
            if (equal(l->items[i].v, a[1])) return Value((double)i);
        }
    }
    return Value(-1.0);
}

static Value v_ds_list_insert(Frame&, Value* a, int) {
    DsList* l = list_of(a[0]);
    int i = inum(a[1]);
    if (l && i >= 0 && i <= (int)l->items.size()) l->items.insert(l->items.begin() + i, {a[2], MARK_NONE});
    return Value(0.0);
}

static Value v_ds_list_replace(Frame&, Value* a, int) {
    if (Slot* s = list_slot(a[0], a[1])) *s = {a[2], MARK_NONE};
    return Value(0.0);
}

static Value v_ds_list_delete(Frame&, Value* a, int) {
    DsList* l = list_of(a[0]);
    int i = inum(a[1]);
    if (l && i >= 0 && i < (int)l->items.size()) l->items.erase(l->items.begin() + i);
    return Value(0.0);
}

static Value list_set(Value* a) {
    DsList* l = list_of(a[0]);
    int i = inum(a[1]);
    if (!l || i < 0) return Value();
    if (i >= (int)l->items.size()) l->items.resize(i + 1, {Value(0.0), MARK_NONE});
    Value old = l->items[i].v;
    l->items[i] = {a[2], MARK_NONE};
    return old;
}

static Value v_ds_list_set(Frame&, Value* a, int) {
    list_set(a);
    return Value(0.0);
}

static Value v_ds_list_set_pre(Frame&, Value* a, int) {
    list_set(a);
    return a[2];
}

static Value v_ds_list_set_post(Frame&, Value* a, int) { return list_set(a); }

static Value v_ds_list_copy(Frame&, Value* a, int) {
    DsList* d = list_of(a[0]);
    DsList* s = list_of(a[1]);
    if (!d || !s || d == s) return Value(0.0);
    d->items.clear();
    for (auto& x : s->items) d->items.push_back({x.v, MARK_NONE});
    return Value(0.0);
}

template <class T>
static void shuffle(std::vector<T>& v) {
    for (size_t i = v.size(); i > 1; i--) {
        size_t j = std::min((size_t)random_real((double)i), i - 1);
        std::swap(v[i - 1], v[j]);
    }
}

static Value v_ds_list_shuffle(Frame&, Value* a, int) {
    if (DsList* l = list_of(a[0])) shuffle(l->items);
    return Value(0.0);
}

static Value v_ds_list_sort(Frame&, Value* a, int) {
    if (DsList* l = list_of(a[0])) {
        bool up = a[1].truthy();
        std::stable_sort(l->items.begin(), l->items.end(), [up](const Slot& x, const Slot& y) { return up ? compare(x.v, y.v) < 0 : compare(y.v, x.v) < 0; });
    }
    return Value(0.0);
}

static Value v_ds_list_mark_as_list(Frame&, Value* a, int) {
    if (Slot* s = list_slot(a[0], a[1])) s->mark = MARK_LIST;
    return Value(0.0);
}

static Value v_ds_list_mark_as_map(Frame&, Value* a, int) {
    if (Slot* s = list_slot(a[0], a[1])) s->mark = MARK_MAP;
    return Value(0.0);
}

static Value v_ds_list_is_list(Frame&, Value* a, int) {
    Slot* s = list_slot(a[0], a[1]);
    return Value(s && s->mark == MARK_LIST);
}

static Value v_ds_list_is_map(Frame&, Value* a, int) {
    Slot* s = list_slot(a[0], a[1]);
    return Value(s && s->mark == MARK_MAP);
}

static Value v_ds_list_write(Frame&, Value* a, int) {
    DsList* l = list_of(a[0]);
    if (!l) return Value(std::string());
    Packer p;
    p.u32(303);
    p.u32((uint32_t)l->items.size());
    for (auto& s : l->items) p.value(s.v);
    return p.hex();
}

static Value v_ds_list_read(Frame& f, Value* a, int) {
    DsList* l = list_of(a[0]);
    Unpacker u;
    u.owner = array_owner(f);
    if (!l || !u.open(a[1], 300)) return Value(false);
    std::vector<Slot> items;
    for (int n = u.s32(); n > 0 && u.ok; n--) {
        Value v = u.value();
        if (u.ok) items.push_back({v, MARK_NONE});
    }
    v_ds_list_clear(f, a, 1);
    l->items.swap(items);
    return Value(u.ok);
}

static DsGrid* grid_of(const Value& v) { return g_grids.get(v); }

static void grid_init(DsGrid& g, int w, int h) {
    g.w = std::max(0, w);
    g.h = std::max(0, h);
    g.cells.assign((size_t)g.w * g.h, Value(0.0));
}

static void cell_add(Value& d, const Value& v) {
    if (d.is_num() && v.is_num()) d = Value(d.num() + v.num());
    else if (d.is_str() && v.is_str()) d = Value(d.str() + v.str());
    else d = v;
}

static void cell_mul(Value& d, const Value& v) {
    if (!d.is_str() && !v.is_str()) d = Value(d.num() * v.num());
}

template <class F>
static void each_region(DsGrid* g, Value* a, F fn) {
    int x1 = inum(a[0]), y1 = inum(a[1]), x2 = inum(a[2]), y2 = inum(a[3]);
    if (x1 > x2) std::swap(x1, x2);
    if (y1 > y2) std::swap(y1, y2);
    x1 = std::max(x1, 0);
    y1 = std::max(y1, 0);
    x2 = std::min(x2, g->w - 1);
    y2 = std::min(y2, g->h - 1);
    for (int y = y1; y <= y2; y++) {
        for (int x = x1; x <= x2; x++) {
            if (fn(x, y, g->cells[(size_t)y * g->w + x])) return;
        }
    }
}

template <class F>
static void each_disk(DsGrid* g, Value* a, F fn) {
    double cx = num(a[0]), cy = num(a[1]), r = num(a[2]);
    int x1 = (int)std::max(0.0, std::floor(cx - r)), x2 = (int)std::min(g->w - 1.0, std::ceil(cx + r));
    int y1 = (int)std::max(0.0, std::floor(cy - r)), y2 = (int)std::min(g->h - 1.0, std::ceil(cy + r));
    for (int x = x1; x <= x2; x++) {
        for (int y = y1; y <= y2; y++) {
            if ((x - cx) * (x - cx) + (y - cy) * (y - cy) <= r * r && fn(x, y, g->cells[(size_t)y * g->w + x])) return;
        }
    }
}

static Value v_ds_grid_create(Frame&, Value* a, int) {
    int id = g_grids.add();
    grid_init(*g_grids.get(id), inum(a[0]), inum(a[1]));
    return Value((double)id);
}

static Value v_ds_grid_destroy(Frame&, Value* a, int) {
    delete g_grids.take(ds_id(a[0]));
    return Value(0.0);
}

static Value v_ds_grid_width(Frame&, Value* a, int) {
    DsGrid* g = grid_of(a[0]);
    return g ? Value((double)g->w) : Value();
}

static Value v_ds_grid_height(Frame&, Value* a, int) {
    DsGrid* g = grid_of(a[0]);
    return g ? Value((double)g->h) : Value();
}

static Value v_ds_grid_resize(Frame&, Value* a, int) {
    DsGrid* g = grid_of(a[0]);
    if (!g || inum(a[1]) < 0 || inum(a[2]) < 0) return Value(0.0);
    DsGrid n;
    grid_init(n, inum(a[1]), inum(a[2]));
    for (int y = 0; y < std::min(g->h, n.h); y++) {
        for (int x = 0; x < std::min(g->w, n.w); x++) *n.at(x, y) = *g->at(x, y);
    }
    *g = std::move(n);
    return Value(0.0);
}

static Value v_ds_grid_clear(Frame&, Value* a, int) {
    if (DsGrid* g = grid_of(a[0])) std::fill(g->cells.begin(), g->cells.end(), a[1]);
    return Value(0.0);
}

static Value* grid_cell(Value* a) {
    DsGrid* g = grid_of(a[0]);
    return g ? g->at(inum(a[1]), inum(a[2])) : nullptr;
}

static Value v_ds_grid_get(Frame&, Value* a, int) {
    Value* c = grid_cell(a);
    return c ? *c : Value();
}

static Value v_ds_grid_set(Frame&, Value* a, int) {
    if (Value* c = grid_cell(a)) *c = a[3];
    return Value(0.0);
}

static Value v_ds_grid_set_pre(Frame&, Value* a, int) {
    if (Value* c = grid_cell(a)) *c = a[3];
    return a[3];
}

static Value v_ds_grid_set_post(Frame&, Value* a, int) {
    Value* c = grid_cell(a);
    if (!c) return a[3];
    Value old = *c;
    *c = a[3];
    return old;
}

static Value v_ds_grid_add(Frame&, Value* a, int) {
    if (Value* c = grid_cell(a)) cell_add(*c, a[3]);
    return Value(0.0);
}

static Value v_ds_grid_multiply(Frame&, Value* a, int) {
    if (Value* c = grid_cell(a)) cell_mul(*c, a[3]);
    return Value(0.0);
}

static Value v_ds_grid_set_region(Frame&, Value* a, int) {
    if (DsGrid* g = grid_of(a[0])) each_region(g, a + 1, [&](int, int, Value& c) {
        c = a[5];
        return false;
    });
    return Value(0.0);
}

static Value v_ds_grid_add_region(Frame&, Value* a, int) {
    if (DsGrid* g = grid_of(a[0])) each_region(g, a + 1, [&](int, int, Value& c) {
        cell_add(c, a[5]);
        return false;
    });
    return Value(0.0);
}

static Value v_ds_grid_multiply_region(Frame&, Value* a, int) {
    if (DsGrid* g = grid_of(a[0])) each_region(g, a + 1, [&](int, int, Value& c) {
        cell_mul(c, a[5]);
        return false;
    });
    return Value(0.0);
}

static Value v_ds_grid_set_disk(Frame&, Value* a, int) {
    if (DsGrid* g = grid_of(a[0])) each_disk(g, a + 1, [&](int, int, Value& c) {
        c = a[4];
        return false;
    });
    return Value(0.0);
}

static Value v_ds_grid_add_disk(Frame&, Value* a, int) {
    if (DsGrid* g = grid_of(a[0])) each_disk(g, a + 1, [&](int, int, Value& c) {
        cell_add(c, a[4]);
        return false;
    });
    return Value(0.0);
}

static Value v_ds_grid_multiply_disk(Frame&, Value* a, int) {
    if (DsGrid* g = grid_of(a[0])) each_disk(g, a + 1, [&](int, int, Value& c) {
        cell_mul(c, a[4]);
        return false;
    });
    return Value(0.0);
}

template <class F>
static void grid_blit(Value* a, F fn) {
    DsGrid* d = grid_of(a[0]);
    DsGrid* s = grid_of(a[1]);
    if (!d || !s) return;
    int x1 = inum(a[2]), y1 = inum(a[3]), x2 = inum(a[4]), y2 = inum(a[5]), xp = inum(a[6]), yp = inum(a[7]);
    if (x1 > x2) std::swap(x1, x2);
    if (y1 > y2) std::swap(y1, y2);
    if (x1 < 0) xp -= x1, x1 = 0;
    if (y1 < 0) yp -= y1, y1 = 0;
    x2 = std::min(x2, s->w - 1);
    y2 = std::min(y2, s->h - 1);
    if (x1 > x2 || y1 > y2) return;
    std::vector<Value> src;
    src.reserve((size_t)(x2 - x1 + 1) * (y2 - y1 + 1));
    for (int y = y1; y <= y2; y++) {
        for (int x = x1; x <= x2; x++) src.push_back(*s->at(x, y));
    }
    size_t k = 0;
    for (int y = y1; y <= y2; y++) {
        for (int x = x1; x <= x2; x++, k++) {
            if (Value* c = d->at(xp + x - x1, yp + y - y1)) fn(*c, src[k]);
        }
    }
}

static Value v_ds_grid_set_grid_region(Frame&, Value* a, int) {
    grid_blit(a, [](Value& c, const Value& v) { c = v; });
    return Value(0.0);
}

static Value v_ds_grid_add_grid_region(Frame&, Value* a, int) {
    grid_blit(a, cell_add);
    return Value(0.0);
}

static Value v_ds_grid_multiply_grid_region(Frame&, Value* a, int) {
    grid_blit(a, cell_mul);
    return Value(0.0);
}

static Value v_ds_grid_copy(Frame&, Value* a, int) {
    DsGrid* d = grid_of(a[0]);
    DsGrid* s = grid_of(a[1]);
    if (d && s && d != s) *d = *s;
    return Value(0.0);
}

enum Stat { STAT_SUM, STAT_MAX, STAT_MIN, STAT_MEAN };

static Value grid_stat(Value* a, bool disk, Stat what) {
    DsGrid* g = grid_of(a[0]);
    if (!g) return Value(0.0);
    Value lo(0.0), hi(0.0);
    double sum = 0;
    int count = 0;
    auto add = [&](int, int, Value& v) {
        if (!count) lo = hi = v;
        if (compare(v, lo) < 0) lo = v;
        if (compare(v, hi) > 0) hi = v;
        if (!v.is_str()) sum += v.num();
        count++;
        return false;
    };
    if (disk) each_disk(g, a + 1, add);
    else each_region(g, a + 1, add);
    switch (what) {
        case STAT_SUM: return Value(sum);
        case STAT_MAX: return hi;
        case STAT_MIN: return lo;
        case STAT_MEAN: return Value(count ? sum / count : 0.0);
    }
    return Value(0.0);
}

static Value v_ds_grid_get_sum(Frame&, Value* a, int) { return grid_stat(a, false, STAT_SUM); }
static Value v_ds_grid_get_max(Frame&, Value* a, int) { return grid_stat(a, false, STAT_MAX); }
static Value v_ds_grid_get_min(Frame&, Value* a, int) { return grid_stat(a, false, STAT_MIN); }
static Value v_ds_grid_get_mean(Frame&, Value* a, int) { return grid_stat(a, false, STAT_MEAN); }
static Value v_ds_grid_get_disk_sum(Frame&, Value* a, int) { return grid_stat(a, true, STAT_SUM); }
static Value v_ds_grid_get_disk_max(Frame&, Value* a, int) { return grid_stat(a, true, STAT_MAX); }
static Value v_ds_grid_get_disk_min(Frame&, Value* a, int) { return grid_stat(a, true, STAT_MIN); }
static Value v_ds_grid_get_disk_mean(Frame&, Value* a, int) { return grid_stat(a, true, STAT_MEAN); }

static bool grid_find(Value* a, bool disk, int& fx, int& fy) {
    fx = fy = -1;
    DsGrid* g = grid_of(a[0]);
    if (!g) return false;
    const Value& want = a[disk ? 4 : 5];
    auto test = [&](int x, int y, Value& v) {
        if (!equal(v, want)) return false;
        fx = x;
        fy = y;
        return true;
    };
    if (disk) each_disk(g, a + 1, test);
    else each_region(g, a + 1, test);
    return fx >= 0;
}

static Value v_ds_grid_value_exists(Frame&, Value* a, int) {
    int x, y;
    return Value(grid_find(a, false, x, y));
}

static Value v_ds_grid_value_x(Frame&, Value* a, int) {
    int x, y;
    grid_find(a, false, x, y);
    return Value((double)x);
}

static Value v_ds_grid_value_y(Frame&, Value* a, int) {
    int x, y;
    grid_find(a, false, x, y);
    return Value((double)y);
}

static Value v_ds_grid_value_disk_exists(Frame&, Value* a, int) {
    int x, y;
    return Value(grid_find(a, true, x, y));
}

static Value v_ds_grid_value_disk_x(Frame&, Value* a, int) {
    int x, y;
    grid_find(a, true, x, y);
    return Value((double)x);
}

static Value v_ds_grid_value_disk_y(Frame&, Value* a, int) {
    int x, y;
    grid_find(a, true, x, y);
    return Value((double)y);
}

static Value v_ds_grid_shuffle(Frame&, Value* a, int) {
    if (DsGrid* g = grid_of(a[0])) shuffle(g->cells);
    return Value(0.0);
}

static Value v_ds_grid_sort(Frame&, Value* a, int) {
    DsGrid* g = grid_of(a[0]);
    int column = inum(a[1]);
    if (!g || column < 0 || column >= g->w) return Value(0.0);
    bool up = a[2].truthy();
    std::vector<int> rows(g->h);
    for (int y = 0; y < g->h; y++) rows[y] = y;
    std::stable_sort(rows.begin(), rows.end(), [&](int p, int q) {
        const Value& x = *g->at(column, p);
        const Value& y = *g->at(column, q);
        return up ? compare(x, y) < 0 : compare(y, x) < 0;
    });
    std::vector<Value> cells;
    cells.reserve(g->cells.size());
    for (int r : rows) {
        for (int x = 0; x < g->w; x++) cells.push_back(*g->at(x, r));
    }
    g->cells.swap(cells);
    return Value(0.0);
}

static Value v_ds_grid_write(Frame&, Value* a, int) {
    DsGrid* g = grid_of(a[0]);
    if (!g) return Value(std::string());
    Packer p;
    p.u32(603);
    p.u32((uint32_t)g->w);
    p.u32((uint32_t)g->h);
    for (int x = 0; x < g->w; x++) {
        for (int y = 0; y < g->h; y++) p.value(*g->at(x, y));
    }
    return p.hex();
}

static Value v_ds_grid_read(Frame& f, Value* a, int) {
    DsGrid* g = grid_of(a[0]);
    Unpacker u;
    u.owner = array_owner(f);
    if (!g || !u.open(a[1], 600)) return Value(false);
    int w = u.s32(), h = u.s32();
    if (!u.ok || w < 0 || h < 0 || (size_t)w * h > u.b.size()) return Value(false);
    DsGrid n;
    grid_init(n, w, h);
    for (int x = 0; x < w && u.ok; x++) {
        for (int y = 0; y < h && u.ok; y++) *n.at(x, y) = u.value();
    }
    if (u.ok) *g = std::move(n);
    return Value(u.ok);
}

static DsPriority* prio_of(const Value& v) { return g_prios.get(v); }

static void prio_add(DsPriority& q, const Value& v, const Value& p) {
    auto at = std::upper_bound(q.items.begin(), q.items.end(), p, [](const Value& x, const std::pair<Value, Value>& e) { return compare(x, e.second) < 0; });
    q.items.insert(at, {v, p});
}

static int prio_find(DsPriority& q, const Value& v) {
    for (size_t i = 0; i < q.items.size(); i++) {
        if (equal(q.items[i].first, v)) return (int)i;
    }
    return -1;
}

static Value v_ds_priority_create(Frame&, Value*, int) { return Value((double)g_prios.add()); }

static Value v_ds_priority_destroy(Frame&, Value* a, int) {
    delete g_prios.take(ds_id(a[0]));
    return Value(0.0);
}

static Value v_ds_priority_clear(Frame&, Value* a, int) {
    if (DsPriority* q = prio_of(a[0])) q->items.clear();
    return Value(0.0);
}

static Value v_ds_priority_copy(Frame&, Value* a, int) {
    DsPriority* d = prio_of(a[0]);
    DsPriority* s = prio_of(a[1]);
    if (d && s) d->items = s->items;
    return Value(0.0);
}

static Value v_ds_priority_size(Frame&, Value* a, int) {
    DsPriority* q = prio_of(a[0]);
    return Value(q ? (double)q->items.size() : 0.0);
}

static Value v_ds_priority_empty(Frame&, Value* a, int) {
    DsPriority* q = prio_of(a[0]);
    return Value(!q || q->items.empty());
}

static Value v_ds_priority_add(Frame&, Value* a, int) {
    if (DsPriority* q = prio_of(a[0])) prio_add(*q, a[1], a[2]);
    return Value(0.0);
}

static Value v_ds_priority_change_priority(Frame&, Value* a, int) {
    DsPriority* q = prio_of(a[0]);
    int i = q ? prio_find(*q, a[1]) : -1;
    if (i < 0) return Value(0.0);
    Value v = q->items[i].first;
    q->items.erase(q->items.begin() + i);
    prio_add(*q, v, a[2]);
    return Value(0.0);
}

static Value v_ds_priority_find_priority(Frame&, Value* a, int) {
    DsPriority* q = prio_of(a[0]);
    int i = q ? prio_find(*q, a[1]) : -1;
    return i >= 0 ? q->items[i].second : Value();
}

static Value v_ds_priority_delete_value(Frame&, Value* a, int) {
    DsPriority* q = prio_of(a[0]);
    int i = q ? prio_find(*q, a[1]) : -1;
    if (i >= 0) q->items.erase(q->items.begin() + i);
    return Value(0.0);
}

static Value prio_take(const Value& id, bool max, bool remove) {
    DsPriority* q = prio_of(id);
    if (!q) return Value();
    if (q->items.empty()) return remove ? Value(0.0) : Value();
    auto at = max ? q->items.end() - 1 : q->items.begin();
    Value v = at->first;
    if (remove) q->items.erase(at);
    return v;
}

static Value v_ds_priority_delete_min(Frame&, Value* a, int) { return prio_take(a[0], false, true); }
static Value v_ds_priority_delete_max(Frame&, Value* a, int) { return prio_take(a[0], true, true); }
static Value v_ds_priority_find_min(Frame&, Value* a, int) { return prio_take(a[0], false, false); }
static Value v_ds_priority_find_max(Frame&, Value* a, int) { return prio_take(a[0], true, false); }

static Value v_ds_priority_write(Frame&, Value* a, int) {
    DsPriority* q = prio_of(a[0]);
    if (!q) return Value(std::string());
    Packer p;
    p.u32(503);
    p.u32((uint32_t)q->items.size());
    for (auto& e : q->items) p.value(e.second);
    for (auto& e : q->items) p.value(e.first);
    return p.hex();
}

static Value v_ds_priority_read(Frame& f, Value* a, int) {
    DsPriority* q = prio_of(a[0]);
    Unpacker u;
    u.owner = array_owner(f);
    if (!q || !u.open(a[1], 500)) return Value(false);
    int n = u.s32();
    std::vector<Value> prios, vals;
    for (int i = 0; i < n && u.ok; i++) prios.push_back(u.value());
    for (int i = 0; i < n && u.ok; i++) vals.push_back(u.value());
    if (!u.ok) return Value(false);
    q->items.clear();
    for (int i = 0; i < n; i++) prio_add(*q, vals[i], prios[i]);
    return Value(true);
}

static DsQueue* queue_of(const Value& v) { return g_queues.get(v); }

static Value v_ds_queue_create(Frame&, Value*, int) { return Value((double)g_queues.add()); }

static Value v_ds_queue_destroy(Frame&, Value* a, int) {
    delete g_queues.take(ds_id(a[0]));
    return Value(0.0);
}

static Value v_ds_queue_clear(Frame&, Value* a, int) {
    if (DsQueue* q = queue_of(a[0])) q->items.clear();
    return Value(0.0);
}

static Value v_ds_queue_copy(Frame&, Value* a, int) {
    DsQueue* d = queue_of(a[0]);
    DsQueue* s = queue_of(a[1]);
    if (d && s) d->items = s->items;
    return Value(0.0);
}

static Value v_ds_queue_size(Frame&, Value* a, int) {
    DsQueue* q = queue_of(a[0]);
    return Value(q ? (double)q->items.size() : 0.0);
}

static Value v_ds_queue_empty(Frame&, Value* a, int) {
    DsQueue* q = queue_of(a[0]);
    return Value(!q || q->items.empty());
}

static Value v_ds_queue_enqueue(Frame&, Value* a, int n) {
    if (DsQueue* q = queue_of(a[0])) {
        for (int i = 1; i < n; i++) q->items.push_back(a[i]);
    }
    return Value(0.0);
}

static Value v_ds_queue_dequeue(Frame&, Value* a, int) {
    DsQueue* q = queue_of(a[0]);
    if (!q || q->items.empty()) return Value();
    Value v = q->items.front();
    q->items.pop_front();
    return v;
}

static Value v_ds_queue_head(Frame&, Value* a, int) {
    DsQueue* q = queue_of(a[0]);
    return q && !q->items.empty() ? q->items.front() : Value();
}

static Value v_ds_queue_tail(Frame&, Value* a, int) {
    DsQueue* q = queue_of(a[0]);
    return q && !q->items.empty() ? q->items.back() : Value();
}

static Value v_ds_queue_write(Frame&, Value* a, int) {
    DsQueue* q = queue_of(a[0]);
    if (!q) return Value(std::string());
    Packer p;
    p.u32(203);
    p.u32((uint32_t)q->items.size());
    p.u32(0);
    p.u32((uint32_t)q->items.size());
    for (auto& v : q->items) p.value(v);
    return p.hex();
}

static Value v_ds_queue_read(Frame& f, Value* a, int) {
    DsQueue* q = queue_of(a[0]);
    Unpacker u;
    u.owner = array_owner(f);
    if (!q || !u.open(a[1], 200)) return Value(false);
    int last = u.s32(), first = u.s32();
    u.s32();
    std::deque<Value> items;
    for (int i = 0; i < last && u.ok; i++) {
        Value v = u.value();
        if (i >= first) items.push_back(v);
    }
    if (u.ok) q->items.swap(items);
    return Value(u.ok);
}

static DsStack* stack_of(const Value& v) { return g_stacks.get(v); }

static Value v_ds_stack_create(Frame&, Value*, int) { return Value((double)g_stacks.add()); }

static Value v_ds_stack_destroy(Frame&, Value* a, int) {
    delete g_stacks.take(ds_id(a[0]));
    return Value(0.0);
}

static Value v_ds_stack_clear(Frame&, Value* a, int) {
    if (DsStack* s = stack_of(a[0])) s->items.clear();
    return Value(0.0);
}

static Value v_ds_stack_copy(Frame&, Value* a, int) {
    DsStack* d = stack_of(a[0]);
    DsStack* s = stack_of(a[1]);
    if (d && s) d->items = s->items;
    return Value(0.0);
}

static Value v_ds_stack_size(Frame&, Value* a, int) {
    DsStack* s = stack_of(a[0]);
    return Value(s ? (double)s->items.size() : 0.0);
}

static Value v_ds_stack_empty(Frame&, Value* a, int) {
    DsStack* s = stack_of(a[0]);
    return Value(!s || s->items.empty());
}

static Value v_ds_stack_push(Frame&, Value* a, int n) {
    if (DsStack* s = stack_of(a[0])) {
        for (int i = 1; i < n; i++) s->items.push_back(a[i]);
    }
    return Value(0.0);
}

static Value v_ds_stack_pop(Frame&, Value* a, int) {
    DsStack* s = stack_of(a[0]);
    if (!s || s->items.empty()) return Value();
    Value v = s->items.back();
    s->items.pop_back();
    return v;
}

static Value v_ds_stack_top(Frame&, Value* a, int) {
    DsStack* s = stack_of(a[0]);
    return s && !s->items.empty() ? s->items.back() : Value();
}

static Value v_ds_stack_write(Frame&, Value* a, int) {
    DsStack* s = stack_of(a[0]);
    if (!s) return Value(std::string());
    Packer p;
    p.u32(103);
    p.u32((uint32_t)s->items.size());
    for (auto& v : s->items) p.value(v);
    return p.hex();
}

static Value v_ds_stack_read(Frame& f, Value* a, int) {
    DsStack* s = stack_of(a[0]);
    Unpacker u;
    u.owner = array_owner(f);
    if (!s || !u.open(a[1], 100)) return Value(false);
    std::vector<Value> items;
    for (int n = u.s32(); n > 0 && u.ok; n--) items.push_back(u.value());
    if (u.ok) s->items.swap(items);
    return Value(u.ok);
}

static Value v_ds_exists(Frame&, Value* a, int) {
    int id = ds_id(a[0]);
    switch (inum(a[1])) {
        case 1: return Value(g_maps.get(id) != nullptr);
        case 2: return Value(g_lists.get(id) != nullptr);
        case 3: return Value(g_stacks.get(id) != nullptr);
        case 4: return Value(g_queues.get(id) != nullptr);
        case 5: return Value(g_grids.get(id) != nullptr);
        case 6: return Value(g_prios.get(id) != nullptr);
    }
    return Value(false);
}

static Value v_array_create(Frame& f, Value* a, int n) {
    Value out = new_array_value(array_owner(f));
    array_items(out.a).assign((size_t)std::max(0, n > 0 ? inum(a[0]) : 0), n > 1 ? a[1] : Value(0.0));
    return out;
}

static Value v_array_length(Frame&, Value* a, int) {
    std::vector<Value>* items = items_of(a[0]);
    return Value(items ? (double)items->size() : 0.0);
}

static Value v_array_height_2d(Frame&, Value* a, int) {
    if (!a[0].is_arr()) return Value(0.0);
    return Value((double)(g_flat_arrays ? array_items(a[0].a).size() : a[0].a->rows.size()));
}

static Value v_array_length_2d(Frame&, Value* a, int) {
    if (!g_flat_arrays) return Value((double)array_length(a[0], inum(a[1])));
    std::vector<Value>* items = items_of(a[0]);
    int i = inum(a[1]);
    if (!items || i < 0 || i >= (int)items->size()) return Value(0.0);
    std::vector<Value>* row = items_of((*items)[i]);
    return Value(row ? (double)row->size() : 0.0);
}

static Value v_array_get(Frame&, Value* a, int) {
    std::vector<Value>* items = items_of(a[0]);
    int i = inum(a[1]);
    return items && i >= 0 && i < (int)items->size() ? (*items)[i] : Value();
}

static Value v_array_set(Frame&, Value* a, int) {
    std::vector<Value>* items = items_of(a[0]);
    int i = inum(a[1]);
    if (!items || i < 0) return Value();
    if (i >= (int)items->size()) items->resize(i + 1, Value(0.0));
    (*items)[i] = a[2];
    return Value();
}

static Value v_array_resize(Frame&, Value* a, int) {
    if (std::vector<Value>* items = items_of(a[0])) items->resize((size_t)std::max(0, inum(a[1])), Value(0.0));
    return Value();
}

static Value v_array_push(Frame&, Value* a, int n) {
    if (std::vector<Value>* items = items_of(a[0])) items->insert(items->end(), a + 1, a + std::max(1, n));
    return Value();
}

static Value v_array_pop(Frame&, Value* a, int) {
    std::vector<Value>* items = items_of(a[0]);
    if (!items || items->empty()) return Value();
    Value v = items->back();
    items->pop_back();
    return v;
}

static Value v_array_insert(Frame&, Value* a, int n) {
    std::vector<Value>* items = items_of(a[0]);
    if (!items) return Value();
    int len = (int)items->size(), i = inum(a[1]);
    if (i < 0) i = std::max(0, len + i);
    if (i > len) items->resize(i, Value(0.0));
    items->insert(items->begin() + i, a + 2, a + std::max(2, n));
    return Value();
}

static Value v_array_delete(Frame&, Value* a, int) {
    std::vector<Value>* items = items_of(a[0]);
    if (!items) return Value();
    int len = (int)items->size(), i = inum(a[1]), count = inum(a[2]);
    if (count < 0) {
        i += count + 1;
        count = -count;
    }
    i = i < 0 ? std::max(0, len + i) : std::min(i, len);
    count = std::min(count, len - i);
    items->erase(items->begin() + i, items->begin() + i + count);
    return Value();
}

static Value v_array_copy(Frame&, Value* a, int) {
    std::vector<Value>* dest = items_of(a[0]);
    std::vector<Value>* src = items_of(a[2]);
    if (!dest || !src || src->empty()) return Value();
    int len = (int)src->size(), from = std::min(std::max(inum(a[3]), -len), len - 1), count = inum(a[4]);
    if (from < 0) from += len;
    int step = count < 0 ? -1 : 1;
    int loops = count < 0 ? std::min(from + 1, -count) : std::min(from + count, len) - from;
    if (loops <= 0) return Value();
    std::vector<Value> part;
    for (int k = 0; k < loops; k++) part.push_back((*src)[from + k * step]);
    int to = std::max(inum(a[1]), -(int)dest->size());
    if (to < 0) to += (int)dest->size();
    if ((int)dest->size() < to + loops) dest->resize(to + loops, Value(0.0));
    std::copy(part.begin(), part.end(), dest->begin() + to);
    return Value();
}

static Value v_array_sort(Frame& f, Value* a, int n) {
    std::vector<Value>* items = items_of(a[0]);
    if (!items) return Value();
    std::vector<Value> sorted = *items;
    if (n > 1 && a[1].is_method()) {
        Value fn = a[1];
        std::stable_sort(sorted.begin(), sorted.end(), [&](const Value& x, const Value& y) {
            Value args[2] = {x, y};
            return call_value(f, fn, args, 2).num() < 0;
        });
    } else {
        bool up = n < 2 || a[1].truthy();
        std::stable_sort(sorted.begin(), sorted.end(), [up](const Value& x, const Value& y) { return up ? compare(x, y) < 0 : compare(y, x) < 0; });
    }
    array_items(a[0].a).swap(sorted);
    return Value();
}

static Value v_string_split(Frame& f, Value* a, int n) {
    std::string s = text(a[0]), delim = text(a[1]);
    bool drop = n > 2 && a[2].truthy();
    int limit = n > 3 ? inum(a[3]) : INT_MAX;
    Value out = new_array_value(array_owner(f));
    auto& items = array_items(out.a);
    size_t at = 0, k = 0;
    while (!delim.empty() && limit-- > 0 && (k = s.find(delim, at)) != std::string::npos) {
        if (!drop || k > at) items.push_back(Value(s.substr(at, k - at)));
        at = k + delim.size();
    }
    if (!drop || at < s.size()) items.push_back(Value(s.substr(at)));
    return out;
}

static Value v_string_starts_with(Frame&, Value* a, int) {
    std::string s = text(a[0]), start = text(a[1]);
    return Value(s.compare(0, start.size(), start) == 0);
}

static Value v_string_trim_start(Frame&, Value* a, int n) {
    std::string s = text(a[0]);
    size_t at = 0;
    if (n < 2 || !a[1].is_arr()) {
        while (at < s.size() && s[at] && std::strchr(" \t\n\v\f\r", s[at])) at++;
        return Value(s.substr(at));
    }
    std::vector<std::string> subs;
    for (const Value& v : array_items(a[1].a)) {
        if (!text(v).empty()) subs.push_back(text(v));
    }
    for (bool hit = true; hit;) {
        hit = false;
        for (const std::string& sub : subs) {
            if (s.compare(at, sub.size(), sub) == 0) {
                at += sub.size();
                hit = true;
                break;
            }
        }
    }
    return Value(s.substr(at));
}

static Value v_string_hash_to_newline(Frame&, Value* a, int) {
    if (a[0].is_str() && a[0].str().find('#') == std::string::npos) return a[0];
    std::string s = text(a[0]), out;
    out.reserve(s.size() + 8);
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] != '#') out.push_back(s[i]);
        else if (i > 0 && s[i - 1] == '\\') out.back() = '#';
        else out += "\r\n";
    }
    return Value(out);
}

static const std::unordered_set<std::string>& inst_vars() {
    static const std::unordered_set<std::string> names = {
        "x", "y", "xstart", "ystart", "xprevious", "yprevious", "hspeed", "vspeed", "speed", "direction", "friction", "gravity",
        "gravity_direction", "sprite_index", "image_index", "image_speed", "image_xscale", "image_yscale", "image_angle", "image_alpha",
        "image_blend", "image_number", "sprite_width", "sprite_height", "sprite_xoffset", "sprite_yoffset", "mask_index", "depth",
        "visible", "solid", "persistent", "id", "object_index", "alarm", "bbox_left", "bbox_right", "bbox_top", "bbox_bottom",
        "path_index", "path_position", "path_positionprevious", "path_speed", "path_scale", "path_orientation", "path_endaction", "layer",
    };
    return names;
}

static bool plain(Instance* t) { return t->is_struct && t != &R->global_self; }

static int builtin_of(Instance* t, const std::string& name) {
    if (plain(t) || (t == &R->global_self) == (inst_vars().count(name) != 0)) return -1;
    return builtin_id(name);
}

static Value* user_var(Instance* t, const std::string& name) {
    int id = g_vars.names.find(name);
    if (id < 0) return nullptr;
    return plain(t) ? struct_find(t, id) : t->vars.find(id);
}

static Value v_variable_get(Frame& f, Value* a, int) {
    Instance* t = value_target(f, a[0]);
    if (!t) return Value();
    std::string name = text(a[1]);
    int bid = builtin_of(t, name);
    Value out;
    if (bid >= 0) {
        builtin_get(f, t, bid, -1, out);
        return out;
    }
    Value* v = user_var(t, name);
    return v ? *v : out;
}

static Value v_variable_set(Frame& f, Value* a, int) {
    Instance* t = value_target(f, a[0]);
    std::string name = text(a[1]);
    if (!t || name.empty()) return Value();
    int bid = builtin_of(t, name);
    if (bid >= 0) builtin_set(f, t, bid, -1, a[2]);
    else t->vars.get(var_id(name)) = a[2];
    return Value();
}

static Value v_variable_exists(Frame& f, Value* a, int) {
    Instance* t = value_target(f, a[0]);
    if (!t) return Value(false);
    std::string name = text(a[1]);
    if (!plain(t) && t != &R->global_self && inst_vars().count(name)) return Value(true);
    return Value(user_var(t, name) != nullptr);
}

static Value v_variable_get_names(Frame& f, Value* a, int) {
    Value out = new_array_value(array_owner(f));
    auto& items = array_items(out.a);
    if (Instance* t = value_target(f, a[0])) t->vars.each([&](int key, const Value&) { items.push_back(Value(std::string(g_vars.names[key]))); });
    return out;
}

static Value v_is_numeric(Frame&, Value* a, int) { return Value(a[0].k == Kind::Real || a[0].k == Kind::Int64); }

static Game* g_asset_game = nullptr;

namespace {

enum AssetKind : uint32_t { AK_OBJECT, AK_SPRITE, AK_ROOM, AK_SOUND, AK_BACKGROUND, AK_PATH, AK_FONT, AK_SCRIPT_SHORT, AK_SCRIPT, AK_SHADER, AK_CURVE };

struct AssetIndex {
    std::vector<uint32_t> table;
    void clear() { std::vector<uint32_t>().swap(table); }
};

AssetIndex g_assets;

uint32_t asset_hash(std::string_view s) {
    uint32_t h = 2166136261u;
    for (char c : s) h = (h ^ (uint8_t)c) * 16777619u;
    return h;
}

std::string_view asset_name(const Game& g, uint32_t entry) {
    size_t i = entry & 0xFFFFFF;
    switch (entry >> 24) {
        case AK_OBJECT: return g.objects[i].name;
        case AK_SPRITE: return g.sprites[i].name;
        case AK_ROOM: return g.rooms[i].name;
        case AK_SOUND: return g.sounds[i].name;
        case AK_BACKGROUND: return g.backgrounds[i].name;
        case AK_PATH: return g.paths[i].name;
        case AK_FONT: return g.fonts[i].name;
        case AK_SCRIPT_SHORT: return std::string_view(g.scripts[i].name).substr(11);
        case AK_SCRIPT: return g.scripts[i].name;
        case AK_SHADER: return g.shaders[i].name;
        default: return g.curves[i].name;
    }
}

void asset_add(const Game& g, AssetKind kind, size_t index) {
    uint32_t entry = ((uint32_t)kind << 24) | (uint32_t)index;
    std::string_view name = asset_name(g, entry);
    size_t mask = g_assets.table.size() - 1;
    for (size_t i = asset_hash(name) & mask;; i = (i + 1) & mask) {
        uint32_t at = g_assets.table[i];
        if (!at) {
            g_assets.table[i] = entry + 1;
            return;
        }
        if (asset_name(g, at - 1) == name) return;
    }
}

template <class T>
void asset_add_all(const Game& g, AssetKind kind, const std::vector<T>& list) {
    for (size_t i = 0; i < list.size(); i++) asset_add(g, kind, i);
}

int asset_find(const Game& g, std::string_view name) {
    if (g_assets.table.empty()) return -1;
    size_t mask = g_assets.table.size() - 1;
    for (size_t i = asset_hash(name) & mask;; i = (i + 1) & mask) {
        uint32_t at = g_assets.table[i];
        if (!at) return -1;
        if (asset_name(g, at - 1) == name) return (int)((at - 1) & 0xFFFFFF);
    }
}

}

static void index_assets() {
    Game& g = *g_game;
    g_asset_game = g_game;
    size_t total = g.objects.size() + g.sprites.size() + g.rooms.size() + g.sounds.size() + g.backgrounds.size() + g.paths.size() + g.fonts.size() +
                   g.scripts.size() * 2 + g.shaders.size() + g.curves.size();
    size_t cap = 1024;
    while (cap < total * 2) cap *= 2;
    g_assets.table.assign(cap, 0);
    asset_add_all(g, AK_OBJECT, g.objects);
    asset_add_all(g, AK_SPRITE, g.sprites);
    asset_add_all(g, AK_ROOM, g.rooms);
    asset_add_all(g, AK_SOUND, g.sounds);
    asset_add_all(g, AK_BACKGROUND, g.backgrounds);
    asset_add_all(g, AK_PATH, g.paths);
    asset_add_all(g, AK_FONT, g.fonts);
    for (size_t i = 0; i < g.scripts.size() && g.gml23(); i++) {
        if (g.scripts[i].name.compare(0, 11, "gml_Script_") == 0) asset_add(g, AK_SCRIPT_SHORT, i);
    }
    asset_add_all(g, AK_SCRIPT, g.scripts);
    asset_add_all(g, AK_SHADER, g.shaders);
    asset_add_all(g, AK_CURVE, g.curves);
}

static Value v_asset_get_index(Frame&, Value* a, int) {
    if (!g_game) return Value(-1.0);
    if (g_asset_game != g_game) index_assets();
    return Value((double)asset_find(*g_game, text(a[0])));
}

static Value v_tan(Frame&, Value* a, int) { return Value(std::tan(num(a[0]))); }
static Value v_arctan2(Frame&, Value* a, int) { return Value(std::atan2(num(a[0]), num(a[1]))); }

static double unit(double v) {
    if (std::fabs(v - 1) < 1e-10) return 1;
    if (std::fabs(v + 1) < 1e-10) return -1;
    return v;
}

static Value v_arcsin(Frame&, Value* a, int) { return Value(std::asin(unit(num(a[0])))); }
static Value v_arccos(Frame&, Value* a, int) { return Value(std::acos(unit(num(a[0])))); }
static Value v_log2(Frame&, Value* a, int) { return Value(std::log(num(a[0])) / std::log(2.0)); }
static Value v_log10(Frame&, Value* a, int) { return Value(std::log10(num(a[0]))); }
static Value v_logn(Frame&, Value* a, int) { return Value(std::log(num(a[1])) / std::log(num(a[0]))); }

static Value v_mean(Frame&, Value* a, int n) {
    double sum = 0;
    for (int i = 0; i < n; i++) sum += num(a[i]);
    return Value(n ? sum / n : 0.0);
}

static Value v_median(Frame&, Value* a, int n) {
    if (n <= 0) return Value(0.0);
    std::vector<double> v;
    for (int i = 0; i < n; i++) v.push_back(num(a[i]));
    std::sort(v.begin(), v.end());
    return Value(v[(n - 1) / 2]);
}

static Value v_dot_product(Frame&, Value* a, int) { return Value(num(a[0]) * num(a[2]) + num(a[1]) * num(a[3])); }

static Value v_point_distance_3d(Frame&, Value* a, int) {
    double dx = num(a[3]) - num(a[0]), dy = num(a[4]) - num(a[1]), dz = num(a[5]) - num(a[2]);
    return Value(std::sqrt(dx * dx + dy * dy + dz * dz));
}

static bool inside(double x, double y, double x1, double y1, double x2, double y2) { return x >= x1 && x <= x2 && y >= y1 && y <= y2; }

static Value v_point_in_rectangle(Frame&, Value* a, int) { return Value(inside(num(a[0]), num(a[1]), num(a[2]), num(a[3]), num(a[4]), num(a[5]))); }

static Value v_rectangle_in_rectangle(Frame&, Value* a, int) {
    double sx1 = num(a[0]), sy1 = num(a[1]), sx2 = num(a[2]), sy2 = num(a[3]);
    double dx1 = num(a[4]), dy1 = num(a[5]), dx2 = num(a[6]), dy2 = num(a[7]);
    if (sx1 > sx2) std::swap(sx1, sx2);
    if (sy1 > sy2) std::swap(sy1, sy2);
    if (dx1 > dx2) std::swap(dx1, dx2);
    if (dy1 > dy2) std::swap(dy1, dy2);
    int corners = inside(sx1, sy1, dx1, dy1, dx2, dy2) + inside(sx2, sy1, dx1, dy1, dx2, dy2) + inside(sx2, sy2, dx1, dy1, dx2, dy2) + inside(sx1, sy2, dx1, dy1, dx2, dy2);
    if (corners == 4) return Value(1.0);
    if (corners > 0) return Value(2.0);
    bool cross = inside(dx1, dy1, sx1, sy1, sx2, sy2) || inside(dx2, dy1, sx1, sy1, sx2, sy2) || inside(dx2, dy2, sx1, sy1, sx2, sy2) || inside(dx1, dy2, sx1, sy1, sx2, sy2);
    cross = cross || inside(dx1, sy1, sx1, dy1, sx2, dy2) || inside(dx2, sy1, sx1, dy1, sx2, dy2) || inside(dx2, sy2, sx1, dy1, sx2, dy2) || inside(dx1, sy2, sx1, dy1, sx2, dy2);
    cross = cross || inside(sx1, dy1, dx1, sy1, dx2, sy2) || inside(sx2, dy1, dx1, sy1, dx2, sy2) || inside(sx2, dy2, dx1, sy1, dx2, sy2) || inside(sx1, dy2, dx1, sy1, dx2, sy2);
    return Value(cross ? 2.0 : 0.0);
}

struct Date {
    int year, month, day, hour, minute, second;
};

static Date date_of(double dt) {
    double days = std::floor(dt);
    long long ms = std::llround((dt - days) * 86400000.0);
    long long jdn = (long long)days + 2415019;
    if (ms >= 86400000) {
        ms -= 86400000;
        jdn++;
    }
    long long a = jdn + 32044, b = (4 * a + 3) / 146097, c = a - 146097 * b / 4;
    long long d = (4 * c + 3) / 1461, e = c - 1461 * d / 4, m = (5 * e + 2) / 153;
    long long secs = ms / 1000;
    return {(int)(100 * b + d - 4800 + m / 10), (int)(m + 3 - 12 * (m / 10)), (int)(e - (153 * m + 2) / 5 + 1), (int)(secs / 3600), (int)(secs / 60 % 60), (int)(secs % 60)};
}

static Value v_date_get_year(Frame&, Value* a, int) { return Value((double)date_of(num(a[0])).year); }
static Value v_date_get_month(Frame&, Value* a, int) { return Value((double)date_of(num(a[0])).month); }
static Value v_date_get_day(Frame&, Value* a, int) { return Value((double)date_of(num(a[0])).day); }
static Value v_date_get_hour(Frame&, Value* a, int) { return Value((double)date_of(num(a[0])).hour); }
static Value v_date_get_minute(Frame&, Value* a, int) { return Value((double)date_of(num(a[0])).minute); }
static Value v_date_get_second(Frame&, Value* a, int) { return Value((double)date_of(num(a[0])).second); }

static void color_hsv(uint32_t c, double& h, double& s, double& v) {
    double r = (c & 255) / 255.0, g = ((c >> 8) & 255) / 255.0, b = ((c >> 16) & 255) / 255.0;
    double lo = std::min(std::min(r, g), b), hi = std::max(std::max(r, g), b), d = hi - lo;
    double sat = hi == 0 ? 0 : d / hi, hue = 0;
    if (sat != 0) {
        if (r == hi) hue = 60 * (g - b) / d;
        else if (g == hi) hue = 120 + 60 * (b - r) / d;
        else hue = 240 + 60 * (r - g) / d;
    }
    if (hue < 0) hue += 360;
    h = std::min(255.0, std::max(0.0, hue * 255.0 / 360.0));
    s = std::min(255.0, std::max(0.0, sat * 255.0));
    v = std::min(255.0, std::max(0.0, hi * 255.0));
}

static Value v_color_get_hue(Frame&, Value* a, int) {
    double h, s, v;
    color_hsv(col(a[0]), h, s, v);
    return Value(h);
}

static Value v_color_get_saturation(Frame&, Value* a, int) {
    double h, s, v;
    color_hsv(col(a[0]), h, s, v);
    return Value(s);
}

static Value v_color_get_value(Frame&, Value* a, int) {
    double h, s, v;
    color_hsv(col(a[0]), h, s, v);
    return Value(v);
}

static Value v_game_get_speed(Frame&, Value* a, int) {
    double fps = std::max(1, R->room_speed);
    return Value(inum(a[0]) == 1 ? 1000000.0 / fps : fps);
}

static Value v_environment_get_variable(Frame&, Value*, int) { return Value(std::string()); }
static Value v_os_get_config(Frame&, Value*, int) { return Value("Default"); }
static Value v_os_get_info(Frame&, Value*, int) { return Value(-1.0); }

static Value v_show_message(Frame&, Value* a, int) {
    plat::log("%s", text(a[0]).c_str());
    return Value(0.0);
}

static Value v_show_error(Frame&, Value* a, int n) {
    bool fatal = n > 1 && a[1].truthy();
    plat::log("%s at %s: %s", fatal ? "fatal error" : "error", current_location().c_str(), text(a[0]).c_str());
    if (fatal) R->end_game = true;
    return Value(0.0);
}

static void reset_lang() {
    g_maps.clear();
    g_lists.clear();
    g_grids.clear();
    g_prios.clear();
    g_queues.clear();
    g_stacks.clear();
    g_assets.clear();
    g_asset_game = nullptr;
}

static void add_lang(std::vector<Native>& out) {
    static const Native table[] = {
        {"json_encode", v_json_encode},
        {"json_decode", v_json_decode},
        {"ds_exists", v_ds_exists},
        {"ds_map_create", v_ds_map_create},
        {"ds_map_destroy", v_ds_map_destroy},
        {"ds_map_clear", v_ds_map_clear},
        {"ds_map_add", v_ds_map_add},
        {"ds_map_add_list", v_ds_map_add_list},
        {"ds_map_add_map", v_ds_map_add_map},
        {"ds_map_set", v_ds_map_set},
        {"ds_map_set_pre", v_ds_map_set_pre},
        {"ds_map_set_post", v_ds_map_set_post},
        {"ds_map_replace", v_ds_map_set},
        {"ds_map_replace_list", v_ds_map_replace_list},
        {"ds_map_replace_map", v_ds_map_replace_map},
        {"ds_map_find_value", v_ds_map_find_value},
        {"ds_map_exists", v_ds_map_exists},
        {"ds_map_is_map", v_ds_map_is_map},
        {"ds_map_is_list", v_ds_map_is_list},
        {"ds_map_delete", v_ds_map_delete},
        {"ds_map_size", v_ds_map_size},
        {"ds_map_empty", v_ds_map_empty},
        {"ds_map_find_first", v_ds_map_find_first},
        {"ds_map_find_last", v_ds_map_find_last},
        {"ds_map_find_next", v_ds_map_find_next},
        {"ds_map_find_previous", v_ds_map_find_previous},
        {"ds_map_keys_to_array", v_ds_map_keys_to_array},
        {"ds_map_values_to_array", v_ds_map_values_to_array},
        {"ds_map_copy", v_ds_map_copy},
        {"ds_map_write", v_ds_map_write},
        {"ds_map_read", v_ds_map_read},
        {"ds_list_create", v_ds_list_create},
        {"ds_list_destroy", v_ds_list_destroy},
        {"ds_list_clear", v_ds_list_clear},
        {"ds_list_add", v_ds_list_add},
        {"ds_list_size", v_ds_list_size},
        {"ds_list_empty", v_ds_list_empty},
        {"ds_list_find_value", v_ds_list_find_value},
        {"ds_list_find_index", v_ds_list_find_index},
        {"ds_list_insert", v_ds_list_insert},
        {"ds_list_replace", v_ds_list_replace},
        {"ds_list_delete", v_ds_list_delete},
        {"ds_list_set", v_ds_list_set},
        {"ds_list_set_pre", v_ds_list_set_pre},
        {"ds_list_set_post", v_ds_list_set_post},
        {"ds_list_copy", v_ds_list_copy},
        {"ds_list_shuffle", v_ds_list_shuffle},
        {"ds_list_sort", v_ds_list_sort},
        {"ds_list_mark_as_list", v_ds_list_mark_as_list},
        {"ds_list_mark_as_map", v_ds_list_mark_as_map},
        {"ds_list_is_list", v_ds_list_is_list},
        {"ds_list_is_map", v_ds_list_is_map},
        {"ds_list_write", v_ds_list_write},
        {"ds_list_read", v_ds_list_read},
        {"ds_grid_create", v_ds_grid_create},
        {"ds_grid_destroy", v_ds_grid_destroy},
        {"ds_grid_width", v_ds_grid_width},
        {"ds_grid_height", v_ds_grid_height},
        {"ds_grid_resize", v_ds_grid_resize},
        {"ds_grid_clear", v_ds_grid_clear},
        {"ds_grid_get", v_ds_grid_get},
        {"ds_grid_set", v_ds_grid_set},
        {"ds_grid_set_pre", v_ds_grid_set_pre},
        {"ds_grid_set_post", v_ds_grid_set_post},
        {"ds_grid_add", v_ds_grid_add},
        {"ds_grid_multiply", v_ds_grid_multiply},
        {"ds_grid_set_region", v_ds_grid_set_region},
        {"ds_grid_add_region", v_ds_grid_add_region},
        {"ds_grid_multiply_region", v_ds_grid_multiply_region},
        {"ds_grid_set_disk", v_ds_grid_set_disk},
        {"ds_grid_add_disk", v_ds_grid_add_disk},
        {"ds_grid_multiply_disk", v_ds_grid_multiply_disk},
        {"ds_grid_set_grid_region", v_ds_grid_set_grid_region},
        {"ds_grid_add_grid_region", v_ds_grid_add_grid_region},
        {"ds_grid_multiply_grid_region", v_ds_grid_multiply_grid_region},
        {"ds_grid_copy", v_ds_grid_copy},
        {"ds_grid_get_sum", v_ds_grid_get_sum},
        {"ds_grid_get_max", v_ds_grid_get_max},
        {"ds_grid_get_min", v_ds_grid_get_min},
        {"ds_grid_get_mean", v_ds_grid_get_mean},
        {"ds_grid_get_disk_sum", v_ds_grid_get_disk_sum},
        {"ds_grid_get_disk_max", v_ds_grid_get_disk_max},
        {"ds_grid_get_disk_min", v_ds_grid_get_disk_min},
        {"ds_grid_get_disk_mean", v_ds_grid_get_disk_mean},
        {"ds_grid_value_exists", v_ds_grid_value_exists},
        {"ds_grid_value_x", v_ds_grid_value_x},
        {"ds_grid_value_y", v_ds_grid_value_y},
        {"ds_grid_value_disk_exists", v_ds_grid_value_disk_exists},
        {"ds_grid_value_disk_x", v_ds_grid_value_disk_x},
        {"ds_grid_value_disk_y", v_ds_grid_value_disk_y},
        {"ds_grid_shuffle", v_ds_grid_shuffle},
        {"ds_grid_sort", v_ds_grid_sort},
        {"ds_grid_write", v_ds_grid_write},
        {"ds_grid_read", v_ds_grid_read},
        {"ds_priority_create", v_ds_priority_create},
        {"ds_priority_destroy", v_ds_priority_destroy},
        {"ds_priority_clear", v_ds_priority_clear},
        {"ds_priority_copy", v_ds_priority_copy},
        {"ds_priority_size", v_ds_priority_size},
        {"ds_priority_empty", v_ds_priority_empty},
        {"ds_priority_add", v_ds_priority_add},
        {"ds_priority_change_priority", v_ds_priority_change_priority},
        {"ds_priority_find_priority", v_ds_priority_find_priority},
        {"ds_priority_delete_value", v_ds_priority_delete_value},
        {"ds_priority_delete_min", v_ds_priority_delete_min},
        {"ds_priority_delete_max", v_ds_priority_delete_max},
        {"ds_priority_find_min", v_ds_priority_find_min},
        {"ds_priority_find_max", v_ds_priority_find_max},
        {"ds_priority_write", v_ds_priority_write},
        {"ds_priority_read", v_ds_priority_read},
        {"ds_queue_create", v_ds_queue_create},
        {"ds_queue_destroy", v_ds_queue_destroy},
        {"ds_queue_clear", v_ds_queue_clear},
        {"ds_queue_copy", v_ds_queue_copy},
        {"ds_queue_size", v_ds_queue_size},
        {"ds_queue_empty", v_ds_queue_empty},
        {"ds_queue_enqueue", v_ds_queue_enqueue},
        {"ds_queue_dequeue", v_ds_queue_dequeue},
        {"ds_queue_head", v_ds_queue_head},
        {"ds_queue_tail", v_ds_queue_tail},
        {"ds_queue_write", v_ds_queue_write},
        {"ds_queue_read", v_ds_queue_read},
        {"ds_stack_create", v_ds_stack_create},
        {"ds_stack_destroy", v_ds_stack_destroy},
        {"ds_stack_clear", v_ds_stack_clear},
        {"ds_stack_copy", v_ds_stack_copy},
        {"ds_stack_size", v_ds_stack_size},
        {"ds_stack_empty", v_ds_stack_empty},
        {"ds_stack_push", v_ds_stack_push},
        {"ds_stack_pop", v_ds_stack_pop},
        {"ds_stack_top", v_ds_stack_top},
        {"ds_stack_write", v_ds_stack_write},
        {"ds_stack_read", v_ds_stack_read},
        {"array_create", v_array_create},
        {"array_length", v_array_length},
        {"array_length_1d", v_array_length},
        {"array_length_2d", v_array_length_2d},
        {"array_height_2d", v_array_height_2d},
        {"array_get", v_array_get},
        {"array_set", v_array_set},
        {"array_resize", v_array_resize},
        {"array_push", v_array_push},
        {"array_pop", v_array_pop},
        {"array_insert", v_array_insert},
        {"array_delete", v_array_delete},
        {"array_copy", v_array_copy},
        {"array_sort", v_array_sort},
        {"string_split", v_string_split},
        {"string_starts_with", v_string_starts_with},
        {"string_trim_start", v_string_trim_start},
        {"string_hash_to_newline", v_string_hash_to_newline},
        {"variable_instance_get", v_variable_get},
        {"variable_instance_set", v_variable_set},
        {"variable_instance_exists", v_variable_exists},
        {"variable_instance_get_names", v_variable_get_names},
        {"variable_struct_get", v_variable_get},
        {"variable_struct_set", v_variable_set},
        {"variable_struct_exists", v_variable_exists},
        {"variable_struct_get_names", v_variable_get_names},
        {"is_numeric", v_is_numeric},
        {"asset_get_index", v_asset_get_index},
        {"tan", v_tan},
        {"arcsin", v_arcsin},
        {"arccos", v_arccos},
        {"arctan2", v_arctan2},
        {"log2", v_log2},
        {"log10", v_log10},
        {"logn", v_logn},
        {"mean", v_mean},
        {"median", v_median},
        {"dot_product", v_dot_product},
        {"point_distance_3d", v_point_distance_3d},
        {"point_in_rectangle", v_point_in_rectangle},
        {"rectangle_in_rectangle", v_rectangle_in_rectangle},
        {"date_get_year", v_date_get_year},
        {"date_get_month", v_date_get_month},
        {"date_get_day", v_date_get_day},
        {"date_get_hour", v_date_get_hour},
        {"date_get_minute", v_date_get_minute},
        {"date_get_second", v_date_get_second},
        {"color_get_hue", v_color_get_hue},
        {"colour_get_hue", v_color_get_hue},
        {"color_get_saturation", v_color_get_saturation},
        {"colour_get_saturation", v_color_get_saturation},
        {"color_get_value", v_color_get_value},
        {"colour_get_value", v_color_get_value},
        {"game_get_speed", v_game_get_speed},
        {"environment_get_variable", v_environment_get_variable},
        {"os_get_config", v_os_get_config},
        {"os_get_info", v_os_get_info},
        {"show_message", v_show_message},
        {"show_error", v_show_error},
    };
    out.insert(out.end(), std::begin(table), std::end(table));
}

static NativeGroup g_group(add_lang);
static ResetHook g_reset(reset_lang);

}
