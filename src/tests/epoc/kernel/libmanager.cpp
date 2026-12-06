// Copyright (c) 2026 EKA2L1 Team.
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch.hpp>

#include <config/app_settings.h>
#include <config/config.h>
#include <cpu/arm_interface.h>
#include <kernel/chunk.h>
#include <kernel/codeseg.h>
#include <kernel/kernel.h>
#include <kernel/libmanager.h>
#include <kernel/timing.h>
#include <mem/mem.h>
#include <system/epoc.h>
#include <utils/consts.h>

#include <cstring>

using namespace eka2l1;

TEST_CASE("rom_export_patching_uses_svc_trampoline_for_closely_spaced_exports", "[kernel][libmanager]") {
    config::state config;
    config.cpu_backend = "dyncom";
    config.cpu_load_save = false;
    config::app_settings settings(&config);
    std::unique_ptr<memory_system> memory;
    system_create_components components;
    components.conf_ = &config;
    components.settings_ = &settings;

    eka2l1::system sys(components);
    sys.startup();

    auto *kernel = sys.get_kernel_system();
    kernel->get_ntimer()->stop();

    memory = std::make_unique<memory_system>(nullptr, &config, mem::mem_model_type::multiple, false);
    kernel->install_memory(memory.get());
    kernel->set_epoc_version(epocver::epoc7);

    auto *rom_chunk = kernel->create<kernel::chunk>(memory.get(), nullptr, "test_rom",
        0, 0x1000, 0x1000, prot_read_write_exec, kernel::chunk_type::normal,
        kernel::chunk_access::rom, kernel::chunk_attrib::none);
    REQUIRE(rom_chunk != nullptr);

    const address base = rom_chunk->base(nullptr).ptr_address();
    auto *host = reinterpret_cast<std::uint8_t *>(rom_chunk->host_base());
    std::memset(host, 0xAA, 0x1000);

    kernel::codeseg_create_info dest_info{};
    dest_info.full_path = guest_path(u"Z:\\System\\Libs\\ECam.dll");
    dest_info.code_base = base;
    dest_info.code_load_addr = base;
    dest_info.code_size = 0x1000;
    dest_info.text_size = 0x1000;
    dest_info.entry_point = base;
    dest_info.export_table = {
        base + 0x00,       // @1: ARM, 4B before @2 (< 8B ARM trampoline)
        base + 0x04,       // @2: ARM, 28B before @3 (>= 8B)
        (base + 0x20) | 1, // @3: Thumb 4-byte aligned, 10B before @4 (< 12B)
        (base + 0x2A) | 1, // @4: Thumb 2-byte aligned, 12B before @5 (< 14B)
        (base + 0x36) | 1  // @5: Thumb 2-byte aligned, trailing space available
    };

    kernel::codeseg_create_info source_info{};
    source_info.full_path = guest_path(u"Z:\\System\\Libs\\ecam_patch.dll");
    source_info.code_base = base + 0x800;
    source_info.code_load_addr = base + 0x800;
    source_info.code_size = 0x200;
    source_info.text_size = 0x200;
    source_info.entry_point = base + 0x800;
    source_info.export_table = {
        0x52500100,
        0x52500200,
        0x52500301,
        0x52500401,
        0x52500501
    };

    codeseg_ptr dest_seg = kernel->create<kernel::codeseg>("ecam.dll", dest_info);
    codeseg_ptr source_seg = kernel->create<kernel::codeseg>("ecam_patch.dll", source_info);
    REQUIRE(dest_seg != nullptr);
    REQUIRE(source_seg != nullptr);

    kernel->get_lib_manager()->patch_codeseg(dest_seg, source_seg, {
        { 1, 1 }, { 2, 2 }, { 3, 3 }, { 4, 4 }, { 5, 5 }
    });

    // Tight exports must fall back to SVC #0xFF instead of clobbering adjacent exports.
    REQUIRE(*reinterpret_cast<const std::uint32_t *>(host + 0x00) == 0xEF0000FFU);
    REQUIRE(*reinterpret_cast<const std::uint32_t *>(host + 0x04) == 0xE51FF004U);
    REQUIRE(*reinterpret_cast<const std::uint32_t *>(host + 0x08) == 0x52500200U);
    REQUIRE(*reinterpret_cast<const std::uint16_t *>(host + 0x20) == 0xDFFFU);
    REQUIRE(*reinterpret_cast<const std::uint16_t *>(host + 0x2A) == 0xDFFFU);

    arm::core *cpu = kernel->get_cpu();
    REQUIRE(cpu != nullptr);

    // Executing SVC #0xFF on EKA1 must preserve the trampoline destination instead of restoring LR.
    cpu->set_cpsr(0);
    cpu->set_pc(base + 0x00 + 4);
    cpu->set_lr(0x12345678);
    cpu->system_call_handler(0xFF);
    REQUIRE(cpu->get_pc() == 0x52500100U);
    REQUIRE((cpu->get_cpsr() & 0x20U) == 0U);

    cpu->set_cpsr(0x20U);
    cpu->set_pc(base + 0x20 + 2);
    cpu->set_lr(0x12345678);
    cpu->system_call_handler(0xFF);
    REQUIRE(cpu->get_pc() == 0x52500300U);
    REQUIRE((cpu->get_cpsr() & 0x20U) == 0x20U);
}

TEST_CASE("lib_manager_load_resolves_bare_name_from_loaded_codeseg", "[kernel][libmanager]") {
    config::state config;
    config.cpu_backend = "dyncom";
    config.cpu_load_save = false;
    config::app_settings settings(&config);
    std::unique_ptr<memory_system> memory;
    system_create_components components;
    components.conf_ = &config;
    components.settings_ = &settings;

    eka2l1::system sys(components);
    sys.startup();

    auto *kernel = sys.get_kernel_system();
    kernel->get_ntimer()->stop();

    memory = std::make_unique<memory_system>(nullptr, &config, mem::mem_model_type::multiple, false);
    kernel->install_memory(memory.get());
    kernel->set_epoc_version(epocver::epoc7);

    auto *rom_chunk = kernel->create<kernel::chunk>(memory.get(), nullptr, "test_app_rom",
        0, 0x1000, 0x1000, prot_read_write_exec, kernel::chunk_type::normal,
        kernel::chunk_access::rom, kernel::chunk_attrib::none);
    REQUIRE(rom_chunk != nullptr);

    const address base = rom_chunk->base(nullptr).ptr_address();
    kernel::codeseg_create_info magcore_info{};
    magcore_info.full_path = guest_path(u"Z:\\System\\Apps\\STWarrior\\MAGCore.DLL");
    magcore_info.code_base = base;
    magcore_info.code_load_addr = base;
    magcore_info.code_size = 0x100;
    magcore_info.text_size = 0x100;
    magcore_info.entry_point = base;

    codeseg_ptr magcore_cs = kernel->create<kernel::codeseg>("magcore.dll", magcore_info);
    REQUIRE(magcore_cs != nullptr);

    hle::lib_manager *lib_mngr = kernel->get_lib_manager();
    REQUIRE(lib_mngr->load(guest_path(u"MAGCORE.DLL")) == magcore_cs);
    REQUIRE(lib_mngr->load(guest_path(u"")) == nullptr);
    REQUIRE(lib_mngr->load(guest_path(u"C:MAGCORE.DLL")) == nullptr);
    REQUIRE(lib_mngr->load(guest_path(u"Bin\\MAGCORE.DLL")) == nullptr);
}
