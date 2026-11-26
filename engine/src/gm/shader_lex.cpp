#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <map>
#include <set>

#include "shader_lex.h"

namespace gm {
namespace glsl {

namespace {

struct Cond {
    bool parent;
    bool taken;
    bool live;
};

struct Context {
    std::map<std::string, std::vector<Tok>> macros;
    std::vector<Cond> conds;
    std::string error;
    bool live() const { return conds.empty() || conds.back().live; }
};

std::string strip(const std::string& s) {
    std::string r;
    r.reserve(s.size());
    size_t n = s.size();
    size_t i = 0;
    while (i < n) {
        if (s[i] == '\r') {
            i++;
        } else if (s[i] == '/' && i + 1 < n && s[i + 1] == '/') {
            while (i < n && s[i] != '\n') i++;
        } else if (s[i] == '/' && i + 1 < n && s[i + 1] == '*') {
            i += 2;
            while (i + 1 < n && !(s[i] == '*' && s[i + 1] == '/')) {
                if (s[i] == '\n') r += '\n';
                i++;
            }
            i += 2;
            r += ' ';
        } else if (s[i] == '\\' && i + 1 < n && s[i + 1] == '\n') {
            i += 2;
        } else {
            r += s[i++];
        }
    }
    return r;
}

bool lex(const std::string& s, int line, std::vector<Tok>& out, std::string& error) {
    static const char* const three[] = {"<<=", ">>="};
    static const char* const two[] = {"++", "--", "+=", "-=", "*=", "/=", "%=", "==", "!=", "<=", ">=", "&&", "||", "^^", "<<", ">>"};
    size_t n = s.size();
    size_t i = 0;
    while (i < n) {
        unsigned char c = (unsigned char)s[i];
        if (std::isspace(c)) {
            i++;
            continue;
        }
        Tok t;
        t.line = line;
        if (std::isalpha(c) || c == '_') {
            size_t j = i;
            while (j < n && (std::isalnum((unsigned char)s[j]) || s[j] == '_')) j++;
            t.kind = Tok::ID;
            t.text = s.substr(i, j - i);
            i = j;
        } else if (std::isdigit(c) || (c == '.' && i + 1 < n && std::isdigit((unsigned char)s[i + 1]))) {
            size_t j = i;
            t.kind = Tok::NUM;
            if (c == '0' && j + 1 < n && (s[j + 1] == 'x' || s[j + 1] == 'X')) {
                j += 2;
                size_t from = j;
                while (j < n && std::isxdigit((unsigned char)s[j])) j++;
                t.num = (double)std::strtoul(s.substr(from, j - from).c_str(), nullptr, 16);
                t.is_int = true;
            } else {
                bool real = false;
                while (j < n && std::isdigit((unsigned char)s[j])) j++;
                if (j < n && s[j] == '.') {
                    real = true;
                    j++;
                    while (j < n && std::isdigit((unsigned char)s[j])) j++;
                }
                if (j < n && (s[j] == 'e' || s[j] == 'E')) {
                    size_t k = j + 1;
                    if (k < n && (s[k] == '+' || s[k] == '-')) k++;
                    if (k < n && std::isdigit((unsigned char)s[k])) {
                        real = true;
                        j = k;
                        while (j < n && std::isdigit((unsigned char)s[j])) j++;
                    }
                }
                t.num = std::strtod(s.substr(i, j - i).c_str(), nullptr);
                t.is_int = !real;
                if (j < n && (s[j] == 'f' || s[j] == 'F')) {
                    t.is_int = false;
                    j++;
                } else if (j < n && (s[j] == 'u' || s[j] == 'U')) {
                    j++;
                }
            }
            t.text = s.substr(i, j - i);
            i = j;
        } else {
            t.kind = Tok::PUNCT;
            size_t len = 1;
            for (const char* p : three) {
                if (s.compare(i, 3, p) == 0) len = 3;
            }
            if (len == 1) {
                for (const char* p : two) {
                    if (s.compare(i, 2, p) == 0) len = 2;
                }
            }
            if (len == 1 && !std::strchr("+-*/%<>=!&|^~?:;,.(){}[]", (char)c)) {
                error = "line " + std::to_string(line) + ": unexpected character '" + std::string(1, (char)c) + "'";
                return false;
            }
            t.text = s.substr(i, len);
            i += len;
        }
        out.push_back(std::move(t));
    }
    return true;
}

void expand(const std::vector<Tok>& in, int line, const Context& cx, std::set<std::string>& active, std::vector<Tok>& out) {
    for (const Tok& t : in) {
        if (t.kind == Tok::ID && !active.count(t.text)) {
            auto it = cx.macros.find(t.text);
            if (it != cx.macros.end()) {
                active.insert(t.text);
                expand(it->second, line, cx, active, out);
                active.erase(t.text);
                continue;
            }
        }
        out.push_back(t);
        out.back().line = line;
    }
}

bool directive(const std::string& text, int line, Context& cx) {
    size_t i = text.find('#') + 1;
    while (i < text.size() && std::isspace((unsigned char)text[i])) i++;
    size_t j = i;
    while (j < text.size() && std::isalpha((unsigned char)text[j])) j++;
    std::string word = text.substr(i, j - i);
    std::string rest = text.substr(j);
    size_t a = 0;
    while (a < rest.size() && std::isspace((unsigned char)rest[a])) a++;
    rest = rest.substr(a);
    auto fail = [&](const std::string& why) {
        cx.error = "line " + std::to_string(line) + ": " + why;
        return false;
    };
    if (word == "ifdef" || word == "ifndef") {
        size_t e = 0;
        while (e < rest.size() && (std::isalnum((unsigned char)rest[e]) || rest[e] == '_')) e++;
        bool known = cx.macros.count(rest.substr(0, e)) != 0;
        bool want = word == "ifdef" ? known : !known;
        bool parent = cx.live();
        cx.conds.push_back({parent, want, parent && want});
        return true;
    }
    if (word == "else") {
        if (cx.conds.empty()) return fail("#else without #if");
        Cond& c = cx.conds.back();
        c.live = c.parent && !c.taken;
        c.taken = true;
        return true;
    }
    if (word == "endif") {
        if (cx.conds.empty()) return fail("#endif without #if");
        cx.conds.pop_back();
        return true;
    }
    if (word == "if" || word == "elif") return fail("#" + word + " is not supported");
    if (!cx.live()) return true;
    if (word == "define") {
        size_t e = 0;
        while (e < rest.size() && (std::isalnum((unsigned char)rest[e]) || rest[e] == '_')) e++;
        if (e == 0) return fail("#define needs a name");
        std::string name = rest.substr(0, e);
        if (e < rest.size() && rest[e] == '(') return fail("function-like macro " + name + " is not supported");
        std::vector<Tok> body;
        if (!lex(rest.substr(e), line, body, cx.error)) return false;
        cx.macros[name] = std::move(body);
        return true;
    }
    if (word == "undef") {
        size_t e = 0;
        while (e < rest.size() && (std::isalnum((unsigned char)rest[e]) || rest[e] == '_')) e++;
        cx.macros.erase(rest.substr(0, e));
        return true;
    }
    if (word == "error") return fail("#error " + rest);
    return true;
}

}

bool tokenize(const std::string& source, std::vector<Tok>& out, std::string& error) {
    Context cx;
    std::string clean = strip(source);
    int line = 1;
    size_t at = 0;
    while (at <= clean.size()) {
        size_t end = clean.find('\n', at);
        if (end == std::string::npos) end = clean.size();
        std::string text = clean.substr(at, end - at);
        size_t first = text.find_first_not_of(" \t");
        if (first != std::string::npos && text[first] == '#') {
            if (!directive(text, line, cx)) {
                error = cx.error;
                return false;
            }
        } else if (cx.live() && first != std::string::npos) {
            std::vector<Tok> raw;
            if (!lex(text, line, raw, cx.error)) {
                error = cx.error;
                return false;
            }
            std::set<std::string> active;
            expand(raw, line, cx, active, out);
        }
        at = end + 1;
        line++;
    }
    if (!cx.conds.empty()) {
        error = "missing #endif";
        return false;
    }
    Tok t;
    t.line = line;
    out.push_back(t);
    return true;
}

}
}
