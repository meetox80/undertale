#include "console_ui.h"

#include <cctype>
#include <cstring>
#include <utility>
#include <vector>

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

static void replace_string(Game& g, int index, const std::string& text) { g.strings.replace(index, text); }

static int find_code(const Game& g, const char* name) {
    for (size_t i = 0; i < g.codes.size(); i++) {
        if (std::strcmp(g.codes[i].name, name) == 0) return (int)i;
    }
    return -1;
}

static bool code_bytes(Game& g, const Code& code, std::vector<uint8_t>& out) {
    out.resize(code.len);
    if (!g.code_blob.empty()) {
        if ((size_t)code.at + code.len > g.code_blob.size()) return false;
        std::memcpy(out.data(), g.code_blob.data() + code.at, code.len);
        return true;
    }
    return code.len == 0 || read_range(g, g.code_base + code.at, out.data(), code.len);
}

static void patch_word(Game& g, uint32_t at, uint32_t v) {
    if ((size_t)at + 4 <= g.code_blob.size()) bytes::put_le32(g.code_blob.data() + at, v);
    g.code_patches.emplace_back(at, v);
}

static void trim_instruction_lines(Game& g) {
    int c = find_code(g, "gml_Script_scr_namingscreen");
    if (c < 0) return;
    const Code& code = g.codes[c];
    std::vector<uint8_t> bytes_buf;
    if (!code_bytes(g, code, bytes_buf)) return;
    const uint8_t* p = bytes_buf.data();
    uint32_t hit = 0;
    int hits = 0;
    for (uint32_t off = 0; off + 20 <= code.len; off += 4) {
        uint32_t push = bytes::le32(p + off);
        if ((push >> 24) != OP_PUSHI || (push & 0xFFFF) != 5) continue;
        if ((bytes::le32(p + off + 4) >> 24) != OP_POP || (bytes::le32(p + off + 12) >> 24) != OP_PUSHGLB) continue;
        hit = off;
        hits++;
    }
    if (hits != 1) return;
    patch_word(g, code.at + hit, (bytes::le32(p + hit) & 0xFFFF0000u) | 3);
}

#if defined(__NDS__)
static void drop_text_glow(Game& g) {
    constexpr uint32_t PUSH_ONE = 0x840F0001, PUSH_TWO = 0x840F0002;
    constexpr uint32_t GLOW_LOW = 0x33333333, GLOW_HIGH = 0x3FD33333;
    constexpr uint8_t OP_CMP = 0x15, OP_POPZ = 0x9E, OP_B = 0xB6, OP_BF = 0xB8, OP_CALL = 0xD9;
    int c = find_code(g, "gml_Object_obj_writer_Draw_0");
    if (c < 0) return;
    const Code& code = g.codes[c];
    std::vector<uint8_t> bytes_buf;
    if (!code_bytes(g, code, bytes_buf)) return;
    const uint8_t* p = bytes_buf.data();
    auto word = [p](uint32_t at) { return bytes::le32(p + at); };
    for (uint32_t off = 4; off + 12 <= code.len; off += 4) {
        if (word(off + 4) != GLOW_LOW || word(off + 8) != GLOW_HIGH) continue;
        if ((word(off) >> 24) != OP_PUSH || ((word(off) >> 16) & 15) != 0 || (word(off - 4) >> 24) != OP_POPZ) continue;
        for (uint32_t j = off - 4; j >= 8; j -= 4) {
            if ((word(j) >> 24) != OP_BF || word(j - 8) != PUSH_TWO || (word(j - 4) >> 24) != OP_CMP || ((word(j - 4) >> 8) & 0xFF) != 3) continue;
            uint32_t next = j + (word(j) & 0x3FFFFF) * 4;
            if (next > code.len || next < off + 32) break;
            uint32_t end = next - 20;
            if (word(end) != PUSH_ONE || (word(end + 8) >> 24) != OP_CALL || (word(end + 8) & 0xFFFF) != 1 || (word(next - 4) >> 24) != OP_POPZ) break;
            patch_word(g, code.at + off, ((uint32_t)OP_B << 24) | ((end - off) / 4));
            return;
        }
    }
}
#endif

static void swap_default_buttons(Game& g) {
    int c = find_code(g, "gml_Script_scr_controls_default");
    if (c < 0) return;
    const Code& code = g.codes[c];
    std::vector<uint8_t> bytes_buf;
    if (!code_bytes(g, code, bytes_buf)) return;
    const uint8_t* p = bytes_buf.data();
    for (uint32_t off = 0; off + 24 <= code.len && off < 64; off += 4) {
        bool first = (bytes::le32(p + off) >> 24) == OP_PUSH && bytes::le32(p + off + 4) == PAD_FACE1;
        bool second = (bytes::le32(p + off + 16) >> 24) == OP_PUSH && bytes::le32(p + off + 20) == PAD_FACE2;
        if (!first || !second) continue;
        patch_word(g, code.at + off + 4, PAD_FACE2);
        patch_word(g, code.at + off + 20, PAD_FACE1);
        return;
    }
}

void apply_console_ui(Game& g) {
#if defined(__NDS__)
    drop_text_glow(g);
#endif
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
    std::vector<std::string> wants;
    for (const auto& s : swaps) wants.push_back(s.first);
    std::vector<int> found = g.strings.find_all(wants);
    for (size_t i = 0; i < found.size(); i++) {
        if (found[i] >= 0) replace_string(g, found[i], swaps[i].second);
    }
    g.text_swaps.clear();
    for (const auto& s : swaps) g.text_swaps.emplace_back(s.first, s.second);
    trim_instruction_lines(g);
}

}
