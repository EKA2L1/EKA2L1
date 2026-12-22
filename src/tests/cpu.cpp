// Copyright (c) 2026 EKA2L1 Team.
// SPDX-License-Identifier: GPL-3.0-or-later
#include <catch2/catch.hpp>
#include <cpu/arm_factory.h>

#include <cstdint>
#include <vector>

using namespace eka2l1;

TEST_CASE("Dynarmic exclusive access belongs to the running context", "[cpu]") {
    constexpr auto backend = arm_emulator_type::dynarmic;
    if (arm::resolve_emulator_type(backend) != backend) {
        return;
    }

    auto monitor = arm::create_exclusive_monitor(backend, 1);
    auto cpu = arm::create_core(monitor.get(), backend);
    cpu->set_core_number(0);
    std::uint32_t word = 2;
    cpu->read_code = [](address addr, std::uint32_t *value) {
        // LDREX r1, [r0] / STREX r2, r3, [r0] / B .
        *value = addr == 0 ? 0xe1901f9f : addr == 4 ? 0xe1802f93 : 0xeafffffe;
        return true;
    };
    cpu->read_32bit = [&](address, std::uint32_t *value) {
        *value = word;
        return true;
    };
    cpu->exclusive_write_32bit = [&](address, std::uint32_t value, std::uint32_t expected) {
        if (word != expected) {
            return 0;
        }
        word = value;
        return 1;
    };

    arm::core::thread_context context{};
    context.cpsr = 0x10;
    context.cpu_registers[0] = 0x1000;
    context.cpu_registers[3] = 7;
    cpu->load_context(context);
    cpu->step();
    REQUIRE(cpu->get_reg(1) == 2);

    SECTION("uninterrupted") {
        cpu->step();
        REQUIRE(cpu->get_reg(2) == 0);
        REQUIRE(word == 7);
    }

    SECTION("another thread resumes at the store") {
        context.set_pc(4);
        cpu->load_context(context);
        cpu->step();
        REQUIRE(cpu->get_reg(2) == 1);
        REQUIRE(word == 2);
    }
}

TEST_CASE("Dynarmic invalidates every translated block overlapping a code write", "[cpu][imb]") {
    constexpr auto backend = arm_emulator_type::dynarmic;
    if (arm::resolve_emulator_type(backend) != backend) {
        return;
    }

    auto monitor = arm::create_exclusive_monitor(backend, 1);
    auto cpu = arm::create_core(monitor.get(), backend);
    cpu->set_core_number(0);
    constexpr address base = 0x2000;
    // MOV r0,#1 / CMP r0,#1 / MOVEQ r1,#2 / MOVNE r1,#3 / MOV r2,#4 / BX lr.
    // The condition changes split a single IMB range into multiple translations.
    std::uint32_t code[] = { 0xe3a00001, 0xe3500001, 0x03a01002, 0x13a01003, 0xe3a02004, 0xe12fff1e };
    cpu->read_code = [&](address addr, std::uint32_t *value) {
        *value = addr - base < sizeof(code) ? code[(addr - base) / 4] : 0xeafffffe;
        return true;
    };

    auto execute = [&] {
        cpu->set_cpsr(0x10);
        cpu->set_pc(base);
        cpu->set_lr(0x3000);
        cpu->run(50);
        REQUIRE(cpu->get_pc() == 0x3000);
    };
    execute();
    REQUIRE(cpu->get_reg(0) == 1);
    REQUIRE(cpu->get_reg(1) == 2);
    REQUIRE(cpu->get_reg(2) == 4);

    code[0] = 0xe3a00005;
    code[4] = 0xe3a02006;
    cpu->imb_range(base, sizeof(code));
    execute();
    REQUIRE(cpu->get_reg(0) == 5);
    REQUIRE(cpu->get_reg(1) == 3);
    REQUIRE(cpu->get_reg(2) == 6);
}

TEST_CASE("Dynarmic handles repeated overlapping code replacement", "[cpu][imb]") {
    constexpr auto backend = arm_emulator_type::dynarmic;
    if (arm::resolve_emulator_type(backend) != backend) {
        return;
    }
    auto monitor = arm::create_exclusive_monitor(backend, 1);
    auto cpu = arm::create_core(monitor.get(), backend);
    cpu->set_core_number(0);
    constexpr address base = 0x20000;
    std::vector<std::uint32_t> code(32768);
    cpu->read_code = [&](address addr, std::uint32_t *value) {
        *value = addr - base < code.size() * 4 ? code[(addr - base) / 4] : 0xeafffffe;
        return true;
    };
    unsigned seed = 0;
    for (unsigned round = 1; round <= 7; ++round) {
        for (unsigned start = 0, size = 0; start + 50 < code.size(); start += (size + 7) & ~7u) {
            size = 2 + ((seed = seed * 1664525 + 1013904223) >> 27);
            for (unsigned i = 0; i < size - 1; ++i) {
                code[start + i] = 0xe3a00000 | round;
            }
            code[start + size - 1] = 0xe12fff1e;
            cpu->imb_range(base + start * 4, size * 4);
            cpu->set_cpsr(0x10);
            cpu->set_pc(base + start * 4);
            cpu->set_lr(0x3000);
            cpu->run(80);
            INFO("round " << round << " start " << start);
            REQUIRE(cpu->get_reg(0) == round);
        }
    }
}

TEST_CASE("Dynarmic invalidates cached user memory translations", "[cpu][tlb]") {
    constexpr auto backend = arm_emulator_type::dynarmic;
    if (arm::resolve_emulator_type(backend) != backend) {
        return;
    }
    auto monitor = arm::create_exclusive_monitor(backend, 1);
    auto cpu = arm::create_core(monitor.get(), backend);
    cpu->set_core_number(0);
    cpu->read_code = [](address addr, std::uint32_t *value) {
        *value = addr == 0 ? 0xe5901004 : 0xeafffffe; // LDR r1, [r0, #4]
        return true;
    };
    cpu->read_32bit = [](address addr, std::uint32_t *value) {
        *value = 99;
        return addr == 0x1004;
    };
    std::uint32_t first[1024]{ 0, 11 }, second[1024]{ 0, 22 };
    auto execute = [&] {
        cpu->set_cpsr(0x10);
        cpu->set_pc(0);
        cpu->set_reg(0, 0x1000);
        cpu->run(5);
        return cpu->get_reg(1);
    };
    cpu->set_tlb_page(0x1000, reinterpret_cast<std::uint8_t *>(first), prot_read_write);
    REQUIRE(execute() == 11);
    cpu->dirty_tlb_page(0x1000);
    REQUIRE(execute() == 99);
    cpu->set_tlb_page(0x1000, reinterpret_cast<std::uint8_t *>(second), prot_read_write_exec);
    REQUIRE(execute() == 22);
    cpu->flush_tlb();
    REQUIRE(execute() == 99);
}

TEST_CASE("Dynarmic indirect branches respect mode changes and range invalidation", "[cpu][imb]") {
    constexpr auto backend = arm_emulator_type::dynarmic;
    if (arm::resolve_emulator_type(backend) != backend) {
        return;
    }
    auto monitor = arm::create_exclusive_monitor(backend, 1);
    auto cpu = arm::create_core(monitor.get(), backend);
    cpu->set_core_number(0);
    std::uint32_t body = 0xe3a02007; // ARM MOV r2,#7 or Thumb MOVS r0,#7 / B ...
    cpu->read_code = [&](address addr, std::uint32_t *value) {
        *value = addr == 0 ? 0xe12fff11 : addr == 0x2000 ? body : 0xeafffffe;
        if (addr >= 0x2010) *value = 0xe7fee7fe;
        return true;
    };
    auto jump = [&](address target) {
        cpu->set_cpsr(0x10);
        cpu->set_pc(0);
        cpu->set_reg(0, 0);
        cpu->set_reg(1, target);
        cpu->set_reg(2, 0);
        cpu->run(15);
    };
    for (int i = 0; i < 3; ++i) {
        jump(0x2000);
        REQUIRE(cpu->get_reg(2) == 7);
        jump(0x2001);
        REQUIRE(cpu->get_reg(0) == 7);
    }
    body = 0xe3a02009;
    cpu->imb_range(0x2000, 4);
    jump(0x2001);
    REQUIRE(cpu->get_reg(0) == 9);
    jump(0x2000);
    REQUIRE(cpu->get_reg(2) == 9);
}

TEST_CASE("Dynarmic folds literals only from read-only memory", "[cpu][imb]") {
    constexpr auto backend = arm_emulator_type::dynarmic;
    if (arm::resolve_emulator_type(backend) != backend) {
        return;
    }
    auto monitor = arm::create_exclusive_monitor(backend, 1);
    auto cpu = arm::create_core(monitor.get(), backend);
    cpu->set_core_number(0);
    std::uint32_t literal = 1;
    bool read_only = false;
    cpu->read_code = [](address addr, std::uint32_t *value) {
        *value = addr == 0 ? 0xe59f00f8 : 0xeafffffe; // LDR r0, [pc, #0xf8] / B .
        return true;
    };
    cpu->read_32bit = [&](address addr, std::uint32_t *value) {
        *value = literal;
        return addr == 0x100;
    };
    cpu->is_read_only = [&](std::uint32_t addr) { return read_only && addr == 0x100; };
    auto execute = [&] {
        cpu->set_cpsr(0x10);
        cpu->set_pc(0);
        cpu->run(5);
        return cpu->get_reg(0);
    };

    REQUIRE(execute() == 1);
    literal = 2;
    REQUIRE(execute() == 2);

    read_only = true;
    cpu->clear_instruction_cache();
    REQUIRE(execute() == 2);
    literal = 3;
    cpu->imb_range(0x100, 4);
    REQUIRE(execute() == 3);
}
