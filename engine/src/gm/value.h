#pragma once
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace gm {

struct String {
    int refs;
    bool pinned;
    int8_t ascii = -1;
    std::string s;
};

struct Value;
struct Instance;
struct Method;

struct Array {
    int refs;
    int64_t owner;
    std::vector<std::vector<Value>> rows;
};

enum class Kind : uint8_t { Real, Str, Arr, Undef, Int64, Ptr, Struct, Method };

#if defined(__NDS__)
__attribute__((always_inline)) static inline bool integral_bits(uint32_t hi, uint32_t lo) {
    uint32_t exp = (hi >> 20) & 0x7FF;
    if (exp < 1023) return ((hi << 1) | lo) == 0;
    if (exp >= 1023 + 52) return exp != 0x7FF;
    uint32_t e = exp - 1023;
    if (e < 20) return lo == 0 && (hi & (0xFFFFFu >> e)) == 0;
    return (lo & (0xFFFFFFFFu >> (e - 20))) == 0;
}

__attribute__((always_inline)) static inline bool bits_to_int(uint32_t hi, uint32_t lo, int32_t& out) {
    const uint32_t exp = (hi >> 20) & 0x7FF;
    if (exp < 1023) {
        out = 0;
        return ((hi << 1) | lo) == 0;
    }
    const uint32_t e = exp - 1023;
    if (e > 30) return false;
    const uint32_t mhi = (hi & 0xFFFFFu) | 0x100000u;
    const uint32_t s = 52 - e;
    uint32_t v;
    if (s >= 32) {
        const uint32_t sh = s - 32;
        if (lo != 0 || (mhi & ((1u << sh) - 1)) != 0) return false;
        v = mhi >> sh;
    } else {
        if ((lo & ((1u << s) - 1)) != 0) return false;
        v = (mhi << (32 - s)) | (lo >> s);
    }
    out = (hi >> 31) ? -(int32_t)v : (int32_t)v;
    return true;
}

__attribute__((always_inline)) static inline bool bits_over_half(uint32_t hi, uint32_t lo) {
    if ((int32_t)hi < 0) return false;
    if (hi < 0x7FF00000u) return hi > 0x3FE00000u || (hi == 0x3FE00000u && lo != 0);
    return hi == 0x7FF00000u && lo == 0;
}
#endif

__attribute__((always_inline)) static inline bool real_truthy(double x) {
#if defined(__NDS__)
    uint64_t u;
    std::memcpy(&u, &x, 8);
    return bits_over_half((uint32_t)(u >> 32), (uint32_t)u);
#else
    return x > 0.5;
#endif
}

__attribute__((always_inline)) static inline int real_cmp(double x, double y) {
#if defined(__NDS__)
    uint64_t ux, uy;
    std::memcpy(&ux, &x, 8);
    std::memcpy(&uy, &y, 8);
    if (integral_bits((uint32_t)(ux >> 32), (uint32_t)ux) && integral_bits((uint32_t)(uy >> 32), (uint32_t)uy)) {
        if (ux == uy || ((ux | uy) << 1) == 0) return 0;
        int64_t kx = (int64_t)(((int64_t)ux < 0) ? 0x8000000000000000ULL - ux : ux);
        int64_t ky = (int64_t)(((int64_t)uy < 0) ? 0x8000000000000000ULL - uy : uy);
        return kx < ky ? -1 : 1;
    }
#endif
    double d = x - y;
    return (d < 0.00001 && d > -0.00001) ? 0 : (x < y ? -1 : 1);
}

String* new_string(std::string s);
void drop_string(String* s);
Array* new_array();
void drop_array(Array* a);
void retain_struct(Instance* o);
void release_struct(Instance* o);
void drop_method(Method* m);

extern bool g_flat_arrays;

struct Value {
    union {
        double r;
        int64_t i;
        String* s;
        Array* a;
        void* p;
        Instance* o;
        Method* m;
    };
    Kind k;

    Value() : r(0), k(Kind::Undef) {}
    Value(double v) : r(v), k(Kind::Real) {}
    Value(int v) : r(v), k(Kind::Real) {}
    Value(bool v) : r(v ? 1 : 0), k(Kind::Real) {}
    Value(String* v) : s(v), k(Kind::Str) {
        if (s && !s->pinned) s->refs++;
    }
    Value(const std::string& v) : s(new_string(v)), k(Kind::Str) {}
    Value(const char* v) : s(new_string(v)), k(Kind::Str) {}
    static Value int64(int64_t v) {
        Value o;
        o.i = v;
        o.k = Kind::Int64;
        return o;
    }
    static Value array(Array* a) {
        Value o;
        o.a = a;
        o.k = Kind::Arr;
        a->refs++;
        return o;
    }
    static Value ptr(void* p) {
        Value o;
        o.p = p;
        o.k = Kind::Ptr;
        return o;
    }
    static Value structure(Instance* s) {
        Value o;
        o.o = s;
        o.k = Kind::Struct;
        retain_struct(s);
        return o;
    }
    static Value method(Method* fn);

    Value(const Value& o) : i(o.i), k(o.k) { retain(); }
    Value(Value&& o) noexcept : i(o.i), k(o.k) { o.k = Kind::Undef; }
    Value& operator=(const Value& o) {
        if (this != &o) {
            Value t(o);
            swap(t);
        }
        return *this;
    }
    Value& operator=(Value&& o) noexcept {
        if (this != &o) {
            release();
            i = o.i;
            k = o.k;
            o.k = Kind::Undef;
        }
        return *this;
    }
    ~Value() { release(); }

    void swap(Value& o) {
        std::swap(i, o.i);
        std::swap(k, o.k);
    }
    void retain();
    void release() {
        switch (k) {
            case Kind::Str: drop_string(s); break;
            case Kind::Arr: drop_array(a); break;
            case Kind::Struct: release_struct(o); break;
            case Kind::Method: drop_method(m); break;
            default: break;
        }
        k = Kind::Undef;
    }

    bool is_str() const { return k == Kind::Str; }
    bool is_num() const { return k == Kind::Real || k == Kind::Int64 || k == Kind::Ptr; }
    bool is_undef() const { return k == Kind::Undef; }
    bool is_arr() const { return k == Kind::Arr; }
    bool is_struct() const { return k == Kind::Struct; }
    bool is_method() const { return k == Kind::Method; }

    double num() const {
        switch (k) {
            case Kind::Real: return r;
            case Kind::Int64: return (double)i;
            case Kind::Ptr: return (double)(intptr_t)p;
            default: return 0;
        }
    }
    int64_t integer() const {
#if defined(__NDS__)
        if (k == Kind::Real) {
            uint64_t u;
            std::memcpy(&u, &r, 8);
            int32_t t;
            if (bits_to_int((uint32_t)(u >> 32), (uint32_t)u, t)) return t;
        }
#else
        if (k == Kind::Real && r > -2147483648.0 && r < 2147483648.0) {
            int32_t t = (int32_t)r;
            if ((double)t == r) return t;
        }
#endif
        return integer_slow();
    }
    int64_t integer_slow() const;
    int as_int() const { return (int)integer(); }
    bool truthy() const {
        switch (k) {
            case Kind::Real: return real_truthy(r);
            case Kind::Int64: return i > 0;
            case Kind::Ptr: return p != nullptr;
            case Kind::Struct:
            case Kind::Method:
            case Kind::Arr: return true;
            default: return false;
        }
    }
    const std::string& str() const;
};

inline void grow_items(std::vector<Value>& v, size_t n) {
#if defined(__NDS__)
    if (n > v.capacity() && n > 1024) v.reserve(n > v.capacity() + 1024 ? n : v.capacity() + 1024);
#endif
    v.resize(n, Value(0.0));
}

struct Method {
    int refs;
    int fn;
    Value bound;
};

inline Value Value::method(Method* fn) {
    Value o;
    o.m = fn;
    o.k = Kind::Method;
    fn->refs++;
    return o;
}

inline void Value::retain() {
    switch (k) {
        case Kind::Str:
            if (!s->pinned) s->refs++;
            break;
        case Kind::Arr: a->refs++; break;
        case Kind::Struct: retain_struct(o); break;
        case Kind::Method: m->refs++; break;
        default: break;
    }
}

Method* new_method(int fn, const Value& bound);
std::string to_string(const Value& v);
std::string real_string(double d);
int whole_text(double d, char* out);
std::string struct_string(Instance* o);
std::string method_string(Method* m);
double to_real(const Value& v);
bool equal(const Value& a, const Value& b);
bool loosely_equal(const Value& a, const Value& b);
int compare(const Value& a, const Value& b);

Value array_get(const Value& arr, int index);
void array_set(Value& slot, int index, const Value& v, int64_t owner);
int array_length(const Value& arr, int row);
Value new_array_value(int64_t owner);
std::vector<Value>& array_items(Array* a);

}
