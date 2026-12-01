#pragma once
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace gm {

struct String {
    int refs;
    bool pinned;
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
        if (k == Kind::Real && r > -2147483648.0 && r < 2147483648.0) {
            int32_t t = (int32_t)r;
            if ((double)t == r) return t;
        }
        return integer_slow();
    }
    int64_t integer_slow() const;
    int as_int() const { return (int)integer(); }
    bool truthy() const {
        switch (k) {
            case Kind::Real: return r > 0.5;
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
int compare(const Value& a, const Value& b);

Value array_get(const Value& arr, int index);
void array_set(Value& slot, int index, const Value& v, int64_t owner);
int array_length(const Value& arr, int row);
Value new_array_value(int64_t owner);
std::vector<Value>& array_items(Array* a);

}
