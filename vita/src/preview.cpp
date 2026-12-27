#include "display.hpp"
#include <cstdio>
int main() {
    Machine m;
    for (unsigned i = 0; i < 123; i++)
        if (!m.frame(i >= 117 ? 16 : 0, i * 64 / 60))
            return 1;
    static uint32_t screen[960 * 544];
    Panel panel;
    panel.draw(screen, m);
    printf("P6\n960 544\n255\n");
    for (auto &p : screen)
        fwrite(&p, 1, 3, stdout);
}
