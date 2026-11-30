#include <ctime>
#include <string>
#include <vector>

#include "core/fs.h"
#include "gm/draw.h"
#include "gm/runtime.h"
#include "gm/sound.h"
#include "menu.h"
#include "platform/crumb.h"
#include "platform/platform.h"

namespace gm {
extern std::string g_save_dir;
void set_params(const std::string& line);
}

struct Title {
    const char* tag;
    const char* dir;
    const char* file;
    const char* logo_dir;
    const char* logo_sprite;
};

static const Title RAW[] = {
    {"undertale", "Undertale", "data.win", "Undertale", "spr_undertaletitle"},
    {"deltarune", "DELTARUNE", "data.win", "DELTARUNE/chapter1_windows", "IMAGE_LOGO"},
};

static const Title PACKED[] = {
    {"undertale", "undertale", "game.win", "undertale", "spr_undertaletitle"},
    {"deltarune", "deltarune", "game.win", "deltarune/chapter1_windows", "IMAGE_LOGO"},
};

static std::string join_dir(const std::string& base, const std::string& rel) {
    std::vector<std::string> parts;
    std::string path = base + "/" + rel;
    std::string cur;
    for (size_t i = 0; i <= path.size(); i++) {
        char c = i < path.size() ? path[i] : '/';
        if (c != '/' && c != '\\') {
            cur += c;
            continue;
        }
        if (cur == "..") {
            if (!parts.empty()) parts.pop_back();
        } else if (!cur.empty() && cur != ".") {
            parts.push_back(cur);
        }
        cur.clear();
    }
    std::string out;
    for (const std::string& p : parts) out += (out.empty() ? "" : "/") + p;
    return out;
}

static std::string game_file(const std::string& args, const char* fallback) {
    size_t at = args.find("-game ");
    if (at == std::string::npos) return fallback;
    size_t b = args.find_first_not_of(' ', at + 6);
    size_t e = args.find(' ', b);
    std::string f = args.substr(b, e == std::string::npos ? std::string::npos : e - b);
    size_t slash = f.find_last_of('/');
    if (slash != std::string::npos) f = f.substr(slash + 1);
    if (fs::packed() && f == "data.win") f = "game.win";
    return f.empty() ? fallback : f;
}

static int run_title(const Title& t, const std::string& sub) {
    std::string dir = sub.empty() ? std::string(t.dir) : join_dir(t.dir, sub), file = t.file;
    if (!sub.empty()) gm::set_params(std::string("-game ") + t.file + " launcher");
    for (;;) {
        gm::Game* game = new gm::Game();
        gm::g_game = game;
        plat::progress_span(0.0f, 0.9f);
        crumb::phase("game: load");
        if (!gm::load_game(*game, dir, file)) {
            plat::log("can't load %s/%s", dir.c_str(), file.c_str());
            return 1;
        }
        plat::log("%s: bytecode %d, gm %d.%d.%d.%d, %u rooms, %u objects, %u code", dir.c_str(), game->bytecode, game->major, game->minor, game->release,
                  game->build, (unsigned)game->rooms.size(), (unsigned)game->objects.size(), (unsigned)game->codes.size());
        gm::g_save_dir = t.tag;
        plat::make_dir(fs::save_path(t.tag));
        plat::progress_span(0.9f, 1.0f);
        crumb::phase("game: boot");
        if (!gm::boot(*game)) return 1;
        plat::progress_set(1.0f);
        gm::sound_init();
        gm::random_seed((uint32_t)std::time(nullptr));
        gm::run_game();
        std::string next, args;
        bool change = gm::take_game_change(next, args);
        crumb::phase("game: unload");
        gm::sound_shutdown();
        gm::shutdown_game();
        gm::close_game(*game);
        delete game;
        gm::g_game = nullptr;
        if (!change || !plat::running()) return 0;
        dir = join_dir(dir, next);
        file = game_file(args, t.file);
        gm::set_params(args);
    }
}

int main(int argc, char** argv) {
    if (!plat::init(argc, argv)) return 1;
    fs::mount(plat::data_root());
    const Title* titles = fs::packed() ? PACKED : RAW;
    std::string want = plat::options().game, sub;
    size_t slash = want.find('/');
    if (slash != std::string::npos) {
        sub = want.substr(slash + 1);
        want.resize(slash);
    }
    std::vector<int> found;
    std::vector<MenuEntry> entries;
    for (int i = 0; i < 2; i++) {
        if (!want.empty() && want != titles[i].tag) continue;
        std::string root = sub.empty() ? std::string(titles[i].dir) : join_dir(titles[i].dir, sub);
        if (!fs::exists(root + "/" + titles[i].file)) continue;
        found.push_back(i);
        entries.push_back({titles[i].logo_dir, titles[i].file, titles[i].logo_sprite});
    }
    if (found.empty()) {
        plat::log("no game data in %s", plat::data_root().c_str());
        plat::shutdown();
        return 1;
    }
    show_credit(entries[0]);
    if (!plat::running()) {
        plat::shutdown();
        return 0;
    }
    int pick = found[choose_title(entries.data(), (int)entries.size())];
    if (!plat::running()) {
        plat::shutdown();
        return 0;
    }
    int rc = run_title(titles[pick], sub);
    fs::flush_saves();
    plat::shutdown();
    return rc;
}
