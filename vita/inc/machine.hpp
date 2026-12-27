#pragma once
#include "image.hpp"
#include <cpu/12l1r/exclusive_monitor.h>
#include <cpu/dyncom/arm_dyncom.h>
#include <vector>
class Machine {
    static constexpr uint32_t base = 0x10000, end = 0x50000;
    std::vector<uint8_t> ram;
    eka2l1::arm::r12l1::exclusive_monitor monitor{ 1 };
    eka2l1::arm::dyncom_core cpu{ &monitor, 12 };
    uint32_t now = 0;
    bool presented = false;
    void fail(const char *, uint32_t);
    bool check_dll();

public:
    Machine();
    Machine(const Machine &) = delete;
    Machine &operator=(const Machine &) = delete;
    Image image;
    const char *error = nullptr;
    uint32_t detail = 0, steps = 0, calls = 0;
    bool frame(uint32_t keys, uint32_t ticks);
    uint32_t reg(int n) { return cpu.get_reg(n); }
    uint32_t port(unsigned index) const;
    const uint8_t *pixels() const { return ram.data() + 0x20000 - base; }
};
