#include "machine.hpp"
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#define CHECK(x)                                                 \
    do {                                                         \
        if (!(x)) {                                              \
            std::fprintf(stderr, "FAIL %d: %s\n", __LINE__, #x); \
            std::exit(1);                                        \
        }                                                        \
    } while (0)
int main(int argc, char **argv) {
    Machine m;
    for (unsigned n = 0; n < 600; n++) {
        unsigned keys = n == 0 ? 0 : n < 100 ? 18
            : n < 200                        ? 17
            : n < 300                        ? 20
            : n < 400                        ? 24
                                             : 0;
        if (!m.frame(keys, 80 + n)) {
            std::fprintf(stderr, "%s detail=%08x pc=%08x frame=%u steps=%u calls=%u\n", m.error, m.detail, m.reg(15), n, m.steps, m.calls);
            return 1;
        }
        if (n < 3 || n % 100 == 99)
            std::printf("frame=%u x=%u y=%u tick=%u pc=%08x steps=%u\n", m.port(3), m.port(1), m.port(2), m.port(4), m.reg(15), m.steps);
        CHECK(m.port(3) == n + 1 && m.port(4) == n + 80);
        CHECK(*std::max_element(m.pixels(), m.pixels() + 208 * 176) < 48);
        if (!n)
            CHECK(m.port(1) == 104 && m.port(2) == 134);
        if (n == 99)
            CHECK(m.port(1) == 195);
        if (n == 199)
            CHECK(m.port(1) == 12);
        if (n == 299)
            CHECK(m.port(2) == 12);
        if (n == 399)
            CHECK(m.port(2) == 154);
    }
    unsigned char buf[156]{};
    Image img;
    CHECK(!img.parse(buf));
    CHECK(!img.parse({ buf, 12 }));
    FILE *local = fopen(DLL_FIXTURE, "rb");
    CHECK(local);
    CHECK(fread(buf, 1, sizeof(buf), local) == sizeof(buf));
    fclose(local);
    CHECK(img.parse(buf) && img.h.uid3 == 0xee000004 && img.h.export_dir_count == 7);
    buf[16] ^= 1;
    CHECK(!img.parse(buf));
    buf[16] ^= 1;
    buf[0] ^= 1;
    CHECK(!img.parse(buf));
    buf[0] ^= 1;
    CHECK(!img.parse({ buf, 123 }));
    if (argc > 1) {
        FILE *fp = fopen(argv[1], "rb");
        CHECK(fp);
        auto size = fread(buf, 1, sizeof(buf), fp);
        fclose(fp);
        CHECK(img.parse({ buf, size }));
        printf("External E32 UID3=%08x code=%u libs=%u\n", unsigned(img.h.uid3), unsigned(img.h.code_size), unsigned(img.h.dll_ref_table_count));
        buf[10] ^= 1;
        CHECK(!img.parse({ buf, size }));
    }
    puts("PASS");
}
