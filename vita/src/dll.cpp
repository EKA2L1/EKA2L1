// SPDX-License-Identifier: GPL-3.0-or-later
#include "machine.hpp"
#include <cstring>
namespace {
    constexpr uint8_t dll[] = {
#include "vibra.inc"
    };
}
// Only the import-free entry and ordinal 7 of this exact, embedded EKA1 image.
// No global DLL initialization, import resolution or host vibration.
bool Machine::check_dll() {
    using namespace eka2l1;
    Image mod;
    const auto &h = mod.h;
    if (!mod.parse(dll) || h.uid1 != loader::e32_img_type::dll || h.uid3 != 0xee000004 || h.cpu != loader::e32_cpu::armv4 || h.code_base != 0x10000000 || h.compression_type || h.code_offset > sizeof(dll) || h.code_size > sizeof(dll) - h.code_offset || h.export_dir_count != 7 || h.export_dir_offset > sizeof(dll) - 28)
        return false;
    uint32_t ordinal7;
    std::memcpy(&ordinal7, dll + h.export_dir_offset + 24, 4);
    auto fetch = cpu.read_code;
    cpu.read_code = [&](uint32_t a, uint32_t *p) {
        uint32_t off = a - h.code_base;
        if (off > h.code_size - 4)
            return false;
        std::memcpy(p, dll + h.code_offset + off, 4);
        return true;
    };
    auto invoke = [&](uint32_t rva, uint32_t arg, uint32_t expected) {
        if (rva >= h.code_size || rva % 4)
            return false;
        arm::core::thread_context ctx{};
        ctx.cpsr = 0x10;
        ctx.set_pc(h.code_base + rva);
        ctx.set_sp(end - 16);
        ctx.set_lr(0x18000);
        ctx.cpu_registers[0] = arg;
        cpu.load_context(ctx);
        for (int i = 0; i < 8 && !error && cpu.get_pc() != ctx.get_lr(); ++i)
            cpu.step();
        return !error && cpu.get_pc() == ctx.get_lr() && cpu.get_reg(0) == expected;
    };
    bool good = invoke(h.entry_point, 1, 0);
    // CVibraControlImpl::VibraSettings() reads iVibraState at this + 0x24.
    for (uint32_t state : { 1u, 2u, 0u }) {
        std::memcpy(ram.data() + (0x41024 - base), &state, 4);
        good = good && invoke(ordinal7, 0x41000, state);
    }
    cpu.read_code = fetch;
    cpu.clear_instruction_cache();
    return good;
}
