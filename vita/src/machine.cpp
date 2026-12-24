// SPDX-License-Identifier: GPL-3.0-or-later
#include "machine.hpp"
#include <cstring>
namespace {
    constexpr unsigned char program[] = {
#include "sky.inc"
    };
}
void Machine::fail(const char *message, uint32_t value) {
    if (!error) {
        error = message;
        detail = value;
    }
    cpu.stop();
}
Machine::Machine()
    : ram(end - base) {
    using namespace eka2l1;
    using namespace eka2l1::loader;
    const auto &h = image.h;
    // Only the built-in program is executable. No untrusted binary enters Dyncom.
    if (!image.parse(program) || image.ver != epocver::epoc6 || h.uid1 != e32_img_type::exe || h.cpu != e32_cpu::armv4 || h.code_base != base || h.code_offset < 124 || h.code_offset > sizeof(program) || h.code_size > sizeof(program) - h.code_offset || h.code_size > 65536 || h.entry_point >= h.code_size || h.entry_point % 4 || h.dll_ref_table_count || h.compression_type || h.data_size || h.code_reloc_offset) {
        fail("BAD E32", h.sig);
        return;
    }
    std::memcpy(ram.data(), program + h.code_offset, h.code_size);
    cpu.set_core_number(0);
    auto read = [this](uint32_t a, auto *v) {
        if (a < base || a > end - sizeof(*v))
            return false;
        std::memcpy(v, ram.data() + (a - base), sizeof(*v));
        return true;
    };
    auto write = [this](uint32_t a, auto *v) {
        if (a < 0x20000 || a > end - sizeof(*v))
            return false;
        std::memcpy(ram.data() + (a - base), v, sizeof(*v));
        return true;
    };
    cpu.read_8bit = read;
    cpu.read_16bit = read;
    cpu.read_32bit = read;
    cpu.read_64bit = read;
    cpu.write_8bit = write;
    cpu.write_16bit = write;
    cpu.write_32bit = write;
    cpu.write_64bit = write;
    cpu.read_code = [read](uint32_t a, uint32_t *v) { return a < 0x20000 && read(a, v); };
    cpu.exception_handler = [this](arm::exception_type type, uint32_t addr) {
        fail(type == arm::exception_type_access_violation_read ? "READ FAULT" : type == arm::exception_type_access_violation_write ? "WRITE FAULT"
                                                                                                                                   : "CPU FAULT",
            addr);
        return false;
    };
    cpu.system_call_handler = [this](uint32_t id) {
        switch (id) {
        case 0x70:
            cpu.set_reg(0, now);
            ++calls;
            break; // EKA1 TickCount
        case 0xea01:
            presented = true;
            cpu.stop();
            break; // private demo yield
        default:
            fail("UNKNOWN SVC", id);
        }
    };
    for (uint32_t a = 0x20000; a < end; a += 4096)
        cpu.set_tlb_page(a, ram.data() + (a - base), prot_read_write);
    if (!check_dll()) {
        fail("DLL TEST", cpu.get_pc());
        return;
    }
    arm::core::thread_context ctx{};
    ctx.cpsr = 0x10;
    ctx.set_pc(base + h.entry_point);
    ctx.set_sp(end - 16);
    cpu.load_context(ctx);
}
uint32_t Machine::port(unsigned i) const {
    uint32_t value;
    std::memcpy(&value, ram.data() + (0x40000 - base) + i * 4, 4);
    return value;
}
bool Machine::frame(uint32_t keys, uint32_t ticks) {
    if (error)
        return false;
    const auto prior = port(3);
    now = ticks;
    presented = false;
    std::memcpy(ram.data() + (0x40000 - base), &keys, 4);
    cpu.run(prior ? 250000 : 3000000);
    steps = cpu.get_num_instruction_executed();
    if (!presented)
        fail("NO PRESENT", cpu.get_pc());
    if (port(3) != prior + 1 || port(4) != ticks || calls != port(3))
        fail("BAD RESPONSE", port(3));
    return !error;
}
