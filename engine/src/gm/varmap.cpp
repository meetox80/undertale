#include "runtime.h"

namespace gm {

static inline uint32_t hash(int key) { return (uint32_t)key * 2654435761u; }

Value* VarMap::find(int key) const {
    if (!cap) return nullptr;
    uint32_t mask = (uint32_t)cap - 1;
    for (uint32_t i = hash(key) & mask;; i = (i + 1) & mask) {
        if (slots[i].key == key) return &slots[i].v;
        if (slots[i].key == -1) return nullptr;
    }
}

Value& VarMap::get(int key) {
    if ((count + 1) * 4 > cap * 3) {
        int ncap = cap ? cap * 2 : 16;
        Slot* old = slots;
        int ocap = cap;
        slots = new Slot[ncap];
        cap = ncap;
        for (int i = 0; i < ncap; i++) slots[i].key = -1;
        uint32_t mask = (uint32_t)cap - 1;
        count = 0;
        for (int i = 0; i < ocap; i++) {
            if (old[i].key < 0) continue;
            uint32_t j = hash(old[i].key) & mask;
            while (slots[j].key != -1) j = (j + 1) & mask;
            slots[j].key = old[i].key;
            slots[j].v = std::move(old[i].v);
            count++;
        }
        delete[] old;
    }
    uint32_t mask = (uint32_t)cap - 1;
    uint32_t i = hash(key) & mask;
    int tomb = -1;
    for (;; i = (i + 1) & mask) {
        if (slots[i].key == key) return slots[i].v;
        if (slots[i].key == -2 && tomb < 0) tomb = (int)i;
        if (slots[i].key == -1) break;
    }
    if (tomb >= 0) i = (uint32_t)tomb;
    slots[i].key = key;
    slots[i].v = Value();
    count++;
    return slots[i].v;
}

void VarMap::erase(int key) {
    if (!cap) return;
    uint32_t mask = (uint32_t)cap - 1;
    for (uint32_t i = hash(key) & mask;; i = (i + 1) & mask) {
        if (slots[i].key == key) {
            slots[i].key = -2;
            slots[i].v = Value();
            return;
        }
        if (slots[i].key == -1) return;
    }
}

void VarMap::clear() {
    delete[] slots;
    slots = nullptr;
    cap = 0;
    count = 0;
}

}
