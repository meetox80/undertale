#include "console_ui.h"

#include <cctype>
#include <cstring>
#include <utility>

#include "../core/bytes.h"
#include "../platform/gfx.h"
#include "../platform/platform.h"

namespace gm {

constexpr uint8_t OP_POP = 0x45;
constexpr uint8_t OP_PUSHI = 0x84;
constexpr uint8_t OP_PUSH = 0xC0;
constexpr uint8_t OP_PUSHGLB = 0xC2;
constexpr uint32_t PAD_FACE1 = 32769;
constexpr uint32_t PAD_FACE2 = 32770;

struct Names {
    std::string confirm, cancel, menu;
};

static Names button_names() {
    Names n{profile::CONFIRM_NAME, profile::CANCEL_NAME, profile::MENU_NAME};
    if (plat::circle_confirms()) std::swap(n.confirm, n.cancel);
    return n;
}

static std::string upper(std::string s) {
    for (char& c : s) c = (char)std::toupper((unsigned char)c);
    return s;
}

static int find_string(const Game& g, const char* text) {
    size_t want = std::strlen(text);
    for (size_t i = 0; i < g.strings.size(); i++) {
        uint32_t at = g.strings[i];
        if (at + 4 > g.strings_blob.size()) continue;
        uint32_t n = bytes::le32(&g.strings_blob[at]);
        if (n == want && at + 4 + n <= g.strings_blob.size() && !std::memcmp(&g.strings_blob[at + 4], text, n)) return (int)i;
    }
    return -1;
}

static void replace_string(Game& g, int index, const std::string& text) {
    uint32_t at = (uint32_t)g.strings_blob.size();
    uint32_t n = (uint32_t)text.size();
    for (int k = 0; k < 4; k++) g.strings_blob.push_back((uint8_t)(n >> (8 * k)));
    g.strings_blob.insert(g.strings_blob.end(), text.begin(), text.end());
    g.strings_blob.push_back(0);
    g.strings[index] = at;
}

static int find_code(const Game& g, const char* name) {
    for (size_t i = 0; i < g.codes.size(); i++) {
        if (g.codes[i].name == name) return (int)i;
    }
    return -1;
}

static void patch_word(Game& g, uint8_t* at, uint32_t v) {
    bytes::put_le32(at, v);
    g.code_patches.emplace_back((uint32_t)(at - g.code_blob.data()), v);
}

static void trim_instruction_lines(Game& g) {
    int c = find_code(g, "gml_Script_scr_namingscreen");
    if (c < 0) return;
    const Code& code = g.codes[c];
    if ((size_t)code.at + code.len > g.code_blob.size()) return;
    uint8_t* p = g.code_blob.data() + code.at;
    uint8_t* hit = nullptr;
    int hits = 0;
    for (uint32_t off = 0; off + 20 <= code.len; off += 4) {
        uint32_t push = bytes::le32(p + off);
        if ((push >> 24) != OP_PUSHI || (push & 0xFFFF) != 5) continue;
        if ((bytes::le32(p + off + 4) >> 24) != OP_POP || (bytes::le32(p + off + 12) >> 24) != OP_PUSHGLB) continue;
        hit = p + off;
        hits++;
    }
    if (hits != 1) return;
    patch_word(g, hit, (bytes::le32(hit) & 0xFFFF0000u) | 3);
}

static void swap_default_buttons(Game& g) {
    int c = find_code(g, "gml_Script_scr_controls_default");
    if (c < 0) return;
    const Code& code = g.codes[c];
    if ((size_t)code.at + code.len > g.code_blob.size()) return;
    uint8_t* p = g.code_blob.data() + code.at;
    for (uint32_t off = 0; off + 24 <= code.len && off < 64; off += 4) {
        bool first = (bytes::le32(p + off) >> 24) == OP_PUSH && bytes::le32(p + off + 4) == PAD_FACE1;
        bool second = (bytes::le32(p + off + 16) >> 24) == OP_PUSH && bytes::le32(p + off + 20) == PAD_FACE2;
        if (!first || !second) continue;
        patch_word(g, p + off + 4, PAD_FACE2);
        patch_word(g, p + off + 20, PAD_FACE1);
        return;
    }
}

void apply_console_ui(Game& g) {
    if (find_code(g, "gml_Script_scr_replace_buttons_pc") < 0) {
        if (plat::circle_confirms()) swap_default_buttons(g);
        return;
    }
    Names n = button_names();
    std::string confirm = "[" + n.confirm + "]", cancel = "[" + n.cancel + "]", menu = "[" + n.menu + "]";
    const std::pair<const char*, std::string> swaps[] = {
        {"[Z]", confirm},
        {"[X]", cancel},
        {"[C]", menu},
        {"[Z or ENTER]", confirm},
        {"[X or SHIFT]", cancel},
        {"[C or CTRL]", menu},
        {"[Z / ENTER]", confirm},
        {"[X / SHIFT]", cancel},
        {"[C / CTRL]", menu},
        {"[PRESS Z OR ENTER]", "[PRESS " + upper(n.confirm) + "]"},
    };
    for (const auto& s : swaps) {
        int index = find_string(g, s.first);
        if (index >= 0) replace_string(g, index, s.second);
    }
    trim_instruction_lines(g);
}

}
