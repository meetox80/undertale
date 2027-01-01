#include "value.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace gm {

static const std::string g_empty;

bool g_flat_arrays = false;

String* new_string(std::string s) {
    String* o = new String();
    o->refs = 1;
    o->pinned = false;
    o->s = std::move(s);
    return o;
}

void drop_string(String* s) {
    if (s->pinned) return;
    if (--s->refs <= 0) delete s;
}

Array* new_array() {
    Array* a = new Array();
    a->refs = 0;
    a->owner = 0;
    return a;
}

void drop_array(Array* a) {
    if (--a->refs <= 0) delete a;
}

Method* new_method(int fn, const Value& bound) {
    Method* m = new Method();
    m->refs = 0;
    m->fn = fn;
    m->bound = bound;
    return m;
}

void drop_method(Method* m) {
    if (--m->refs <= 0) delete m;
}

Value new_array_value(int64_t owner) {
    Array* a = new_array();
    a->owner = owner;
    a->rows.resize(1);
    return Value::array(a);
}

std::vector<Value>& array_items(Array* a) {
    if (a->rows.empty()) a->rows.resize(1);
    return a->rows[0];
}

int64_t Value::integer_slow() const {
    switch (k) {
        case Kind::Real: {
            if (std::isnan(r)) return 0;
            if (r >= 9.2e18) return INT64_MAX;
            if (r <= -9.2e18) return INT64_MIN;
            return (int64_t)std::llround(r);
        }
        case Kind::Int64: return i;
        case Kind::Ptr: return (int64_t)(intptr_t)p;
        case Kind::Str: return (int64_t)std::llround(std::strtod(s->s.c_str(), nullptr));
        default: return 0;
    }
}

const std::string& Value::str() const { return k == Kind::Str ? s->s : g_empty; }

int whole_text(double d, char* out) {
    if (!(d == std::floor(d) && std::fabs(d) < 1e15)) return 0;
    int64_t v = (int64_t)d;
    uint64_t u = v < 0 ? (uint64_t)(-v) : (uint64_t)v;
    char tmp[24];
    int n = 0;
    do {
        tmp[n++] = (char)('0' + u % 10);
        u /= 10;
    } while (u);
    int len = 0;
    if (v < 0 || (v == 0 && std::signbit(d))) out[len++] = '-';
    while (n) out[len++] = tmp[--n];
    out[len] = 0;
    return len;
}

std::string real_string(double d) {
    char buf[64];
    if (std::isnan(d)) return "NaN";
    if (std::isinf(d)) return d < 0 ? "-inf" : "inf";
    if (int n = whole_text(d == 0 ? 0.0 : d, buf)) return std::string(buf, (size_t)n);
    std::snprintf(buf, sizeof buf, "%.2f", d);
    if (std::strcmp(buf, "-0.00") == 0) return "0.00";
    return buf;
}

static std::vector<const void*> g_printing;

static bool printing(const void* p) { return std::find(g_printing.begin(), g_printing.end(), p) != g_printing.end(); }

std::string to_string(const Value& v) {
    switch (v.k) {
        case Kind::Real: return real_string(v.r);
        case Kind::Str: return v.s->s;
        case Kind::Int64: return std::to_string(v.i);
        case Kind::Undef: return "undefined";
        case Kind::Ptr: {
            char buf[32];
            std::snprintf(buf, sizeof buf, "%p", v.p);
            return buf;
        }
        case Kind::Arr: {
            if (!g_flat_arrays) return "array";
            if (printing(v.a)) return "\"Warning: Recursive array found\"";
            g_printing.push_back(v.a);
            std::string out = "[ ";
            const auto& items = array_items(v.a);
            for (size_t n = 0; n < items.size(); n++) {
                if (n) out += ",";
                out += items[n].is_str() ? "\"" + items[n].s->s + "\"" : to_string(items[n]);
            }
            g_printing.pop_back();
            return out + " ]";
        }
        case Kind::Struct: {
            if (printing(v.o)) return "\"Warning: Recursive struct found\"";
            g_printing.push_back(v.o);
            std::string out = struct_string(v.o);
            g_printing.pop_back();
            return out;
        }
        case Kind::Method: return method_string(v.m);
    }
    return "";
}

double to_real(const Value& v) {
    if (v.k == Kind::Str) return std::strtod(v.s->s.c_str(), nullptr);
    return v.num();
}

bool equal(const Value& a, const Value& b) {
    if (a.is_str() || b.is_str()) return a.is_str() && b.is_str() && a.s->s == b.s->s;
    if (a.is_undef() || b.is_undef()) return a.is_undef() && b.is_undef();
    if (a.is_arr() || b.is_arr()) return a.is_arr() && b.is_arr() && a.a == b.a;
    if (a.is_struct() || b.is_struct()) return a.is_struct() && b.is_struct() && a.o == b.o;
    if (a.is_method() || b.is_method()) return a.is_method() && b.is_method() && a.m->fn == b.m->fn && equal(a.m->bound, b.m->bound);
    if (a.k == Kind::Int64 && b.k == Kind::Int64) return a.i == b.i;
    return real_cmp(a.num(), b.num()) == 0;
}

static bool text_number(const std::string& s, double& out) {
    auto digit = [&](size_t k) { return k < s.size() && s[k] >= '0' && s[k] <= '9'; };
    size_t from = s.find_first_not_of(" \t\r\n\v\f");
    if (from == std::string::npos) return false;
    size_t at = from;
    if (s[at] == '-' || s[at] == '+') at++;
    const size_t whole = at;
    while (digit(at)) at++;
    if (at < s.size() && s[at] == '.' && digit(at + 1)) {
        at++;
        while (digit(at)) at++;
    }
    if (at == whole) return false;
    if (at < s.size() && (s[at] == 'e' || s[at] == 'E')) {
        size_t power = at + 1;
        if (power < s.size() && (s[power] == '-' || s[power] == '+')) power++;
        if (digit(power)) {
            while (digit(power)) power++;
            at = power;
        }
    }
    out = std::strtod(s.substr(from, at - from).c_str(), nullptr);
    return true;
}

static bool numeric(const Value& v, double& out) {
    if (v.is_str()) return text_number(v.s->s, out);
    if (v.k != Kind::Real && v.k != Kind::Int64) return false;
    out = v.num();
    return true;
}

bool loosely_equal(const Value& a, const Value& b) {
    if (a.is_str() == b.is_str()) return equal(a, b);
    double x, y;
    return numeric(a, x) && numeric(b, y) && real_cmp(x, y) == 0;
}

int compare(const Value& a, const Value& b) {
    if (a.is_str() && b.is_str()) {
        int c = a.s->s.compare(b.s->s);
        return c < 0 ? -1 : (c > 0 ? 1 : 0);
    }
    if (a.is_str() || b.is_str()) {
        double x, y;
        if (numeric(a, x) && numeric(b, y)) return real_cmp(x, y);
        return a.is_str() ? 1 : -1;
    }
    return real_cmp(a.num(), b.num());
}

Value array_get(const Value& arr, int index) {
    if (!arr.is_arr() || index < 0) return Value();
    int row = g_flat_arrays ? 0 : index / 32000, col = g_flat_arrays ? index : index % 32000;
    const auto& rows = arr.a->rows;
    if (row >= (int)rows.size() || col >= (int)rows[row].size()) return Value();
    return rows[row][col];
}

void array_set(Value& slot, int index, const Value& v, int64_t owner) {
    if (index < 0) return;
    if (!slot.is_arr()) {
        Array* a = new_array();
        a->owner = owner;
        slot = Value::array(a);
    } else if (slot.a->owner != owner && slot.a->refs > 1) {
        Array* a = new_array();
        a->owner = owner;
        a->rows = slot.a->rows;
        slot = Value::array(a);
    }
    int row = g_flat_arrays ? 0 : index / 32000, col = g_flat_arrays ? index : index % 32000;
    auto& rows = slot.a->rows;
    if (row >= (int)rows.size()) rows.resize(row + 1);
    auto& r = rows[row];
    if (col >= (int)r.size()) grow_items(r, (size_t)col + 1);
    r[col] = v;
}

int array_length(const Value& arr, int row) {
    if (!arr.is_arr() || row < 0 || row >= (int)arr.a->rows.size()) return 0;
    return (int)arr.a->rows[row].size();
}

}
