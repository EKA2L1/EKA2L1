// SPDX-License-Identifier: GPL-3.0-or-later
#include "display.hpp"
#include <algorithm>
#include <cstdio>
#include <cstring>
namespace {
    constexpr uint32_t rgb(uint32_t c) {
        return 0xff000000u | ((c & 255) << 16) | (c & 0xff00) | ((c >> 16) & 255);
    }
    constexpr auto paper = rgb(0xf3f4ff), muted = rgb(0x98a3c6), cyan = rgb(0x58efda),
                   gold = rgb(0xffc477), bg = rgb(0x0e1120), rule = rgb(0x29304a), warn = rgb(0xff7081);
    constexpr uint32_t colors[] = {
        0x100f2c, 0x85abef, 0xffffff, 0x33edff, 0x2174af, 0x5054a4, 0xff3976, 0xffca5e,
        0xe675e1, 0xcdcaff, 0x432056, 0x25173e, 0x170e31, 0x422074, 0x8784e5, 0x7b38af,
        0x0d0b25, 0x141035, 0x1e1348, 0x271857, 0x351b67, 0x46216e, 0x5d2376, 0x792979,
        0x952e7d, 0xb23d7a, 0xcf4a78, 0xe65e75, 0xff816d, 0xff9877, 0xffad78, 0xffce79,
        0xfff7aa, 0xffed8e, 0xffd46e, 0xffb662, 0xff9256, 0xff6b54, 0xff515b, 0xff3667, 0xff2766, 0xff2266
    };
    constexpr char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-./: +";
    constexpr uint8_t letters[][7] = {
        { 14, 17, 17, 31, 17, 17, 17 }, { 30, 17, 17, 30, 17, 17, 30 }, { 15, 16, 16, 16, 16, 16, 15 },
        { 30, 17, 17, 17, 17, 17, 30 }, { 31, 16, 16, 30, 16, 16, 31 }, { 31, 16, 16, 30, 16, 16, 16 },
        { 15, 16, 16, 23, 17, 17, 15 }, { 17, 17, 17, 31, 17, 17, 17 }, { 31, 4, 4, 4, 4, 4, 31 },
        { 7, 2, 2, 2, 2, 18, 12 }, { 17, 18, 20, 24, 20, 18, 17 }, { 16, 16, 16, 16, 16, 16, 31 },
        { 17, 27, 21, 21, 17, 17, 17 }, { 17, 25, 21, 21, 19, 17, 17 }, { 14, 17, 17, 17, 17, 17, 14 },
        { 30, 17, 17, 30, 16, 16, 16 }, { 14, 17, 17, 17, 21, 18, 13 }, { 30, 17, 17, 30, 20, 18, 17 },
        { 15, 16, 16, 14, 1, 1, 30 }, { 31, 4, 4, 4, 4, 4, 4 }, { 17, 17, 17, 17, 17, 17, 14 },
        { 17, 17, 17, 17, 17, 10, 4 }, { 17, 17, 17, 21, 21, 21, 10 }, { 17, 17, 10, 4, 10, 17, 17 },
        { 17, 17, 10, 4, 4, 4, 4 }, { 31, 1, 2, 4, 8, 16, 31 },
        { 14, 17, 19, 21, 25, 17, 14 }, { 4, 12, 4, 4, 4, 4, 14 }, { 30, 1, 1, 14, 16, 16, 31 },
        { 30, 1, 1, 14, 1, 1, 30 }, { 2, 6, 10, 18, 31, 2, 2 }, { 31, 16, 16, 30, 1, 1, 30 },
        { 14, 16, 16, 30, 17, 17, 14 }, { 31, 1, 2, 4, 8, 8, 8 }, { 14, 17, 17, 14, 17, 17, 14 },
        { 14, 17, 17, 15, 1, 1, 14 }, { 0, 0, 0, 31, 0, 0, 0 }, { 0, 0, 0, 0, 0, 6, 6 },
        { 1, 1, 2, 4, 8, 16, 16 }, { 0, 4, 4, 0, 4, 4, 0 }, {}, { 0, 4, 4, 31, 4, 4, 0 }
    };
    static_assert(sizeof(alphabet) - 1 == std::size(letters));
    struct Canvas {
        uint32_t *p;
        void fill(int x, int y, int w, int h, uint32_t c) {
            for (int j = 0; j < h; j++)
                std::fill_n(p + (y + j) * 960 + x, w, c);
        }
        void text(int x, int y, const char *s, uint32_t color, int z = 2) {
            for (; *s && x + 5 * z <= 960; s++, x += 6 * z) {
                const char *a = std::strchr(alphabet, *s);
                if (!a)
                    continue;
                for (int j = 0; j < 7; j++)
                    for (int i = 0; i < 5; i++)
                        if (letters[a - alphabet][j] & (16 >> i))
                            fill(x + i * z, y + j * z, z, z, color);
            }
        }
        void row(int y, const char *name, const char *value, uint32_t c = paper) {
            text(662, y, name, muted);
            text(938 - 12 * std::strlen(value), y, value, c);
        }
        void number(int y, const char *key, unsigned v, const char *fmt = "%u") {
            char buf[18];
            std::snprintf(buf, sizeof buf, fmt, v);
            row(y, key, buf);
        }
    };
}
void Panel::draw(uint32_t *screen, Machine &m) {
    Canvas c{ screen };
    c.fill(0, 0, 960, 544, bg);
    uint32_t palette[256]{};
    for (unsigned i = 0; i < std::size(colors); i++)
        palette[i] = rgb(colors[i]);
    const uint8_t *pixel = m.pixels();
    for (int y = 0; y < 176; y++) {
        auto line = screen + 960 * (8 + 3 * y) + 8;
        for (int x = 0; x < 208; x++) {
            const auto color = palette[*pixel++];
            line[3 * x] = line[3 * x + 1] = line[3 * x + 2] = color;
        }
        for (int j = 1; j <= 2; j++)
            std::memcpy(line + 960 * j, line, 624 * 4);
    }
    c.text(662, 26, "EKA2L1", paper, 5);
    c.text(862, 46, "V0.1", cyan);
    c.text(662, 78, "VITA  /  DYNCOM", muted);
    c.fill(662, 114, 274, 2, rule);
    const auto signal = m.error ? warn : paused ? gold
                                                : cyan;
    c.fill(662, 140, 12, 12, signal);
    c.text(688, 139, m.error ? m.error : paused ? "PAUSED"
                                                : "RUNNING",
        signal);
    if (!m.error && !paused && fps) {
        char rate[16];
        std::snprintf(rate, sizeof rate, "%u FPS", fps);
        c.text(938 - 12 * std::strlen(rate), 139, rate, cyan);
    }
    if (m.error) {
        c.number(184, "DETAIL", m.detail, "%08X");
        c.number(218, "PC", m.reg(15), "%08X");
    } else if (inspect) {
        if (probe == 1) {
            const auto &h = other.h;
            c.row(182, "E32 HEADER", other.ver == epocver::epoc6 ? "EKA1" : "EKA2", cyan);
            c.number(214, "UID3", h.uid3, "%08X");
            c.number(246, "CODE BYTES", h.code_size);
            c.number(278, "DLLS", h.dll_ref_table_count);
            c.number(310, "ENTRY", h.entry_point, "%08X");
            c.number(342, "COMPRESSION", h.compression_type, "%08X");
        } else {
            c.text(662, 186, probe ? "BAD E32 HEADER" : "NO PROBE FILE", gold);
            c.text(662, 234, "UX0:DATA/EKA2L1/", paper);
            c.text(662, 266, "PROBE.EXE", paper);
            c.text(662, 328, "HEADER ONLY", muted);
        }
    } else {
        c.row(182, "E32 DLL", "PASS", cyan);
        c.row(214, "GUEST", "ARM / THUMB");
        c.number(246, "FRAME", m.port(3));
        c.number(278, "TICK 64 HZ", m.port(4));
        c.number(310, "LAST STEPS", m.steps);
        c.number(342, "PC", m.reg(15), "%08X");
    }
    c.fill(662, 384, 274, 2, rule);
    c.row(410, "D-PAD", "MOVE");
    c.row(441, "CROSS", "BOOST");
    c.row(472, "START", paused ? "RESUME" : "PAUSE");
    c.row(503, "SELECT", inspect ? "BACK" : "E32 INFO");
}
