#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace gm {
namespace glsl {

struct Tok {
    enum Kind : uint8_t { END, ID, NUM, PUNCT };
    Kind kind = END;
    bool is_int = false;
    int line = 0;
    double num = 0;
    std::string text;
};

bool tokenize(const std::string& source, std::vector<Tok>& out, std::string& error);

}
}
