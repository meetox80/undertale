#pragma once
#include <string>

#include "gm/data.h"

struct MenuEntry {
    std::string logo_dir;
    std::string logo_file;
    const char* logo_sprite;
};

void show_credit(const MenuEntry& entry);
int choose_title(const MenuEntry* entries, int count);
