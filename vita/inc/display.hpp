#pragma once
#include "machine.hpp"
struct Panel {
    bool paused = false, inspect = false;
    unsigned fps = 0;
    int probe = 0;
    Image other;
    void draw(uint32_t *screen, Machine &m);
};
