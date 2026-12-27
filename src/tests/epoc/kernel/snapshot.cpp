// Copyright (c) 2026 EKA2L1 Team.
// SPDX-License-Identifier: GPL-3.0-or-later
#include <catch2/catch.hpp>

#include <config/app_settings.h>
#include <config/config.h>
#include <kernel/chunk.h>
#include <kernel/kernel.h>
#include <kernel/process.h>
#include <kernel/scheduler.h>
#include <kernel/sema.h>
#include <kernel/snapshot.h>
#include <kernel/thread.h>
#include <kernel/timing.h>
#include <mem/mem.h>
#include <system/epoc.h>

#include <mutex>

using namespace eka2l1;

TEST_CASE("a snapshot brings back memory, objects and the clock", "[snapshot]") {
    const auto model = GENERATE(mem::mem_model_type::multiple, mem::mem_model_type::flexible);

    config::state config;
    config.cpu_backend = "dyncom";
    config.cpu_load_save = false;
    config::app_settings settings(&config);
    std::unique_ptr<memory_system> memory;
    system_create_components components;
    components.conf_ = &config;
    components.settings_ = &settings;
    eka2l1::system system(components);
    system.startup();
    auto *kernel = system.get_kernel_system();
    auto *timing = kernel->get_ntimer();
    memory = std::make_unique<memory_system>(nullptr, &config, model, false);
    kernel->install_memory(memory.get());
    auto *process = kernel->create<kernel::process>(memory.get(), "snapshot test", guest_path{}, u"");
    auto *thread = kernel->create<kernel::thread>(memory.get(), timing, process, kernel::access_type::local_access,
        "main", 0, 0x1000, 0, 0, true, ptr<void>(0), ptr<void>(0), kernel::priority_normal);
    auto *chunk = kernel->create<kernel::chunk>(memory.get(), process, "data", 0, 0x2000, 0x10000, prot_read_write,
        kernel::chunk_type::normal, kernel::chunk_access::local, kernel::chunk_attrib::none);
    auto *sema = kernel->create<kernel::semaphore>(process, "kept", 3, kernel::access_type::local_access);
    const auto sema_id = sema->unique_id();
    auto *trampolines = kernel->create<kernel::chunk>(memory.get(), nullptr, "trampolines", 0, 0x1000, 0x1000, prot_read_write_exec,
        kernel::chunk_type::normal, kernel::chunk_access::rom, kernel::chunk_attrib::none);
    trampolines->set_host_managed();

    thread->resume();
    kernel->get_thread_scheduler()->reschedule();
    REQUIRE(kernel->crr_thread() == thread);

    std::uint8_t *data = reinterpret_cast<std::uint8_t *>(chunk->host_base());
    data[0x10] = 0x5A;

    kernel::snapshot_error err = kernel::snapshot_error::none;

    REQUIRE(kernel->capture_snapshot(err) == nullptr);
    REQUIRE(err == kernel::snapshot_error::not_paused);

    timing->set_paused(true);

    auto snap = kernel->capture_snapshot(err);
    REQUIRE(snap);
    const std::uint64_t saved_time = timing->microseconds();

    SECTION("memory content and committed size") {
        data[0x10] = 0xFF;
        data[0x1010] = 0xFF;
        REQUIRE(chunk->adjust(0x4000));
        data[0x3000] = 1;

        REQUIRE(kernel->restore_snapshot(*snap) == kernel::snapshot_error::none);
        REQUIRE(data[0x10] == 0x5A);
        REQUIRE(data[0x1010] == 0);
        REQUIRE(chunk->committed() == 0x2000);

        REQUIRE(chunk->adjust(0x1000));
        REQUIRE(kernel->restore_snapshot(*snap) == kernel::snapshot_error::none);
        REQUIRE(chunk->committed() == 0x2000);
        REQUIRE(data[0x10] == 0x5A);
    }

    SECTION("what the host put in its own chunk after the save stays") {
        std::uint8_t *code = reinterpret_cast<std::uint8_t *>(trampolines->host_base());
        code[0x20] = 0x5A;

        REQUIRE(kernel->restore_snapshot(*snap) == kernel::snapshot_error::none);
        REQUIRE(code[0x20] == 0x5A);
    }

    SECTION("objects destroyed and created after the save") {
        REQUIRE(kernel->destroy(sema));
        REQUIRE(kernel->get_by_id<kernel::semaphore>(sema_id) == nullptr);
        const auto extra_id = kernel->create<kernel::semaphore>(process, "extra", 0, kernel::access_type::local_access)->unique_id();

        for (int i = 0; i < 2; i++) {
            REQUIRE(kernel->restore_snapshot(*snap) == kernel::snapshot_error::none);
            REQUIRE(kernel->get_by_id<kernel::semaphore>(sema_id) == sema);
            REQUIRE(kernel->get_by_id<kernel::semaphore>(extra_id) == nullptr);
            REQUIRE(sema->count() == 3);
            REQUIRE(kernel->destroy(sema));
        }
    }

    SECTION("a later snapshot survives loading an earlier one") {
        auto *later = kernel->create<kernel::semaphore>(process, "later", 7, kernel::access_type::local_access);
        auto second = kernel->capture_snapshot(err);
        REQUIRE(second);
        REQUIRE(kernel->restore_snapshot(*snap) == kernel::snapshot_error::none);
        REQUIRE(kernel->restore_snapshot(*second) == kernel::snapshot_error::none);
        REQUIRE(kernel->get_by_id<kernel::semaphore>(later->unique_id()) == later);
        REQUIRE(later->count() == 7);
    }

    SECTION("the thread context and state") {
        thread->get_thread_context().cpu_registers[4] = 0x1234;
        thread->set_exit_reason(-5);
        REQUIRE(kernel->restore_snapshot(*snap) == kernel::snapshot_error::none);
        REQUIRE(thread->get_thread_context().cpu_registers[4] != 0x1234);
        REQUIRE(thread->get_exit_reason() != -5);
        REQUIRE(kernel->crr_thread() == thread);
    }

    SECTION("elapsed time and the wall clock both go back") {
        const std::uint64_t saved_wall = kernel->universal_time();
        timing->set_paused(false);
        while (timing->microseconds() < saved_time + 2000) {
        }
        timing->set_paused(true);
        kernel->advance_base_time(3600000000ULL);
        REQUIRE(kernel->restore_snapshot(*snap) == kernel::snapshot_error::none);
        REQUIRE(timing->microseconds() == saved_time);
        REQUIRE(kernel->universal_time() == saved_wall);
    }

    SECTION("a changed set of objects is refused and left alone") {
        kernel->create<kernel::chunk>(memory.get(), process, "new", 0, 0x1000, 0x1000, prot_read_write,
            kernel::chunk_type::normal, kernel::chunk_access::local, kernel::chunk_attrib::none);
        data[0x10] = 0xFF;
        REQUIRE(kernel->restore_snapshot(*snap) == kernel::snapshot_error::objects_changed);
        REQUIRE(data[0x10] == 0xFF);
    }

    timing->set_paused(false);
    timing->stop();
}
