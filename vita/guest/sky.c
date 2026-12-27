// SPDX-License-Identifier: GPL-3.0-or-later
// Freestanding ARMv4T guest. All animation, controls and pixel writes run in Dyncom.
typedef unsigned char u8;
typedef unsigned int u32;
enum { W = 208,
    H = 176 };
#define FB ((u8 *)0x20000)
#define SKY ((u8 *)0x30000)
#define PORT ((volatile u32 *)0x40000)
static inline u32 ticks(void) {
    register u32 t asm("r0");
    asm volatile("swi 0x70" : "=r"(t)::"memory", "cc");
    return t;
}
static int absval(int v) { return v < 0 ? -v : v; }
static void background(void) {
    for (int y = 0; y < H; y++) {
        for (int x = 0; x < W; x++) {
            int a = x - 104, b = y - 70;
            int rad = a * a + b * b;
            int c = 16 + (y >> 3);
            if (rad < 36 * 36 && (b < 0 || (b & 7) < 6))
                c = 32 + ((b + 36) >> 3);
            int ridge = 86 + (absval((x & 63) - 32) >> 1) + ((x * 13 >> 3) & 3);
            if (y > ridge)
                c = 10;
            if (y > 106 + (absval(((x + 34) & 127) - 64) >> 2))
                c = 11;
            if (y >= 128)
                c = 12;
            SKY[y * W + x] = c;
        }
    }
    for (int y = 128; y < H; y++)
        for (int j = -12; j <= 12; j++) {
            int x = 104 + ((j * (y - 118)) >> 1);
            if ((unsigned)x < W)
                SKY[y * W + x] = 13;
        }
}
__attribute__((target("thumb"), noinline)) static int move(int p, int d, int limit) {
    p += d;
    return p < 12 ? 12 : p > limit ? limit
                                   : p;
}
static const char ship[][24] = {
    "           1           ",
    "          121          ",
    "          121          ",
    "         12221         ",
    "         13331         ",
    "        1234321        ",
    "   1   122343221   1   ",
    "   1  12523332521  1   ",
    "  1122255222225522211  ",
    " 112225511555115522211 ",
    "11225551122222115552211",
    "15555  15555551  555551",
    "55     6677766     55  "
};
__attribute__((section(".entry"), noreturn)) void entry(void) {
    int x = 104, y = 134;
    u32 n = 0;
    background();
    for (;; n++) {
        u32 key = PORT[0], t = ticks();
        int speed = (key & 16) ? 3 : 1;
        x = move(x, speed * (((key >> 1) & 1) - (int)(key & 1)), W - 13);
        y = move(y, speed * (((key >> 3) & 1) - (int)((key >> 2) & 1)), H - 22);
        // Copy a static backdrop in aligned chunks.
        u32 *dst = (u32 *)FB, *src = (u32 *)SKY;
        for (int i = 0; i < W * H / 32; i++) {
            asm volatile("ldmia %0!, {r2-r9}\n stmia %1!, {r2-r9}" : "+r"(src), "+r"(dst)::"r2", "r3", "r4", "r5", "r6", "r7", "r8", "r9", "memory");
        }
        for (u32 i = 0; i < 66; i++) {
            int px = (i * 73 + 17) % 206 + 1, py = (i * 31 + (n >> (i % 3))) & 127;
            if (py < 90 && (px - 104) * (px - 104) + (py - 70) * (py - 70) > 1350) {
                FB[py * W + px] = ((i + t) & 15) ? (i & 1 ? 9 : 14) : 2;
                if ((key & 16) && py > 1)
                    FB[(py - 1) * W + px] = 14;
            }
        }
        for (int i = 0; i < 5; i++) {
            int z = (i * 13 + (int)(n & 63)) & 63;
            int line = 128 + (z * z * 3 >> 8);
            for (int j = 0; j < W; j++)
                FB[line * W + j] = 15;
        }
        for (int i = 0; i < 13; i++)
            for (int j = 0; j < 23; j++) {
                int c = ship[i][j] - '0';
                if (c > 0)
                    FB[(y + i - 6) * W + x + j - 11] = c;
            }
        for (int i = 0; i < ((key & 16) ? 12 : 4) + (int)(n & 1); i++) {
            int half = i < 2 ? 2 : i < 5 ? 1
                                         : 0;
            for (int j = -half; j <= half; j++)
                FB[(y + 7 + i) * W + x + j] = i < 2 ? 2 : i < 5 ? 7
                                                                : 6;
        }
        PORT[1] = x;
        PORT[2] = y;
        PORT[3] = n + 1;
        PORT[4] = t;
        asm volatile("swi 0xEA01" ::: "memory", "cc");
    }
}
