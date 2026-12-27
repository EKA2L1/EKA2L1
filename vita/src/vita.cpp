// SPDX-License-Identifier: GPL-3.0-or-later
#include "display.hpp"
#include <cstdio>
#include <cstring>
#include <psp2/ctrl.h>
#include <psp2/display.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/sysmem.h>
extern "C" {
unsigned int _newlib_heap_size_user = 24 * 1024 * 1024;
}
namespace {
    void logline(const char *line, bool reset = false) {
        auto fd = sceIoOpen("ux0:data/eka2l1/vita-demo.log", SCE_O_WRONLY | SCE_O_CREAT | (reset ? SCE_O_TRUNC : SCE_O_APPEND), 0666);
        if (fd < 0)
            return;
        sceIoWrite(fd, line, std::strlen(line));
        sceIoWrite(fd, "\n", 1);
        sceIoClose(fd);
    }
    void probe(Panel &panel) {
        panel.probe = 0;
        auto fd = sceIoOpen("ux0:data/eka2l1/probe.exe", SCE_O_RDONLY, 0);
        if (fd < 0)
            return;
        uint8_t buf[156]{};
        auto n = sceIoRead(fd, buf, sizeof(buf));
        sceIoClose(fd);
        panel.probe = (n > 0 && panel.other.parse({ buf, size_t(n) })) ? 1 : 2;
    }
}
int main() {
    sceIoMkdir("ux0:data", 0777);
    sceIoMkdir("ux0:data/eka2l1", 0777);
    logline("EKA2L1 Vita 0.1 / start", true);
    auto block = sceKernelAllocMemBlock("EkaScreen", SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW, 4 * 1024 * 1024, nullptr);
    void *memory = nullptr;
    if (block < 0 || sceKernelGetMemBlockBase(block, &memory) < 0 || !memory) {
        logline("CDRAM allocation failed");
        return 1;
    }
    logline("CDRAM ready / starting Dyncom");
    auto m = std::make_unique<Machine>();
    if (!m->error)
        logline("E32Dll and ordinal 7 passed / starting guest");
    Panel panel;
    sceCtrlSetSamplingMode(SCE_CTRL_MODE_ANALOG);
    uint32_t old = 0;
    int page = 0;
    bool reported = false;
    auto origin = sceKernelGetProcessTimeWide();
    auto last = origin;
    unsigned sampled = 0;
    for (;;) {
        SceCtrlData pad{};
        if (sceCtrlPeekBufferPositive(0, &pad, 1) <= 0)
            pad.lx = pad.ly = 128;
        auto b = pad.buttons, pressed = b & ~old;
        old = b;
        if (pressed & SCE_CTRL_START)
            panel.paused = !panel.paused;
        if (pressed & SCE_CTRL_SELECT) {
            panel.inspect = !panel.inspect;
            if (panel.inspect)
                probe(panel);
        }
        uint32_t key = 0;
        if ((b & SCE_CTRL_LEFT) || pad.lx < 56)
            key |= 1;
        if ((b & SCE_CTRL_RIGHT) || pad.lx > 200)
            key |= 2;
        if ((b & SCE_CTRL_UP) || pad.ly < 56)
            key |= 4;
        if ((b & SCE_CTRL_DOWN) || pad.ly > 200)
            key |= 8;
        if (b & SCE_CTRL_CROSS)
            key |= 16;
        auto now = sceKernelGetProcessTimeWide();
        if (!panel.paused && !m->error) {
            if (m->frame(key, uint32_t((now - origin) * 64 / 1000000))) {
                ++sampled;
                if (m->port(3) == 1)
                    logline("First guest frame OK");
                if (m->port(3) == 600)
                    logline("600 guest frames OK");
            }
        }
        if (now - last >= 1000000) {
            panel.fps = unsigned((sampled * 1000000ull + (now - last) / 2) / (now - last));
            sampled = 0;
            last = now;
        }
        if (m->error && !reported) {
            char fault[128];
            std::snprintf(fault, sizeof fault, "%s detail=%08X pc=%08X frame=%u", m->error,
                unsigned(m->detail), unsigned(m->reg(15)), unsigned(m->port(3)));
            logline(fault);
            reported = true;
        }
        auto ptr = static_cast<uint32_t *>(memory) + page * 512 * 1024;
        panel.draw(ptr, *m);
        SceDisplayFrameBuf fb{ sizeof(fb), ptr, 960, SCE_DISPLAY_PIXELFORMAT_A8B8G8R8, 960, 544 };
        if (sceDisplaySetFrameBuf(&fb, SCE_DISPLAY_SETBUF_NEXTFRAME) < 0) {
            logline("Display submit failed");
            return 2;
        }
        sceDisplayWaitVblankStart();
        page ^= 1;
    }
}
