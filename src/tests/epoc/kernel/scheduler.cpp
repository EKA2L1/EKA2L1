// Copyright (c) 2026 EKA2L1 Team.
// SPDX-License-Identifier: GPL-3.0-or-later
#include <catch2/catch.hpp>

#include <config/app_settings.h>
#include <config/config.h>
#include <cpu/arm_interface.h>
#include <kernel/chunk.h>
#include <kernel/condvar.h>
#include <kernel/kernel.h>
#include <kernel/libmanager.h>
#include <kernel/mutex.h>
#include <kernel/process.h>
#include <kernel/scheduler.h>
#include <kernel/thread.h>
#include <kernel/timing.h>
#include <mem/mem.h>
#include <system/epoc.h>
#include <utils/err.h>
#include <utils/reqsts.h>

using namespace eka2l1;

TEST_CASE("timeslices preserve strict priority and rotate equal-priority threads", "[scheduler]") {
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
    timing->stop();
    memory = std::make_unique<memory_system>(nullptr, &config, mem::mem_model_type::multiple, false);
    kernel->install_memory(memory.get());
    auto *process = kernel->create<kernel::process>(memory.get(), "scheduler test", guest_path{}, u"");
    auto make_thread = [&](const char *name, kernel::thread_priority priority) {
        return kernel->create<kernel::thread>(memory.get(), timing, process, kernel::access_type::local_access,
            name, 0, 0x1000, 0, 0, true, ptr<void>(0), ptr<void>(0), priority);
    };
    auto *low = make_thread("low", kernel::priority_absolute_low);
    auto *high = make_thread("high", kernel::priority_real_time);
    auto *scheduler = kernel->get_thread_scheduler();
    low->resume();
    high->resume();
    scheduler->reschedule();
    REQUIRE(scheduler->current_thread() == high);

    SECTION("a thread has no CPU time before its first dispatch") {
        REQUIRE(low->get_real_active_time() == 0);
        REQUIRE(low->get_real_time_active_begin() == 0);
    }

    SECTION("an expired high-priority thread keeps running ahead of lower priorities") {
        for (int i = 0; i < 3; ++i) {
            high->add_ticks(high->get_remaining_screenticks());
            scheduler->reschedule();
            REQUIRE(scheduler->current_thread() == high);
            REQUIRE(high->get_remaining_screenticks() == 0);
            REQUIRE(high->get_execution_budget() > 0);
        }
        high->suspend();
        scheduler->reschedule();
        REQUIRE(scheduler->current_thread() == low);
    }

    SECTION("an expired lone thread yields as soon as an equal-priority peer becomes ready") {
        high->add_ticks(high->get_remaining_screenticks());
        scheduler->reschedule();
        REQUIRE(scheduler->current_thread() == high);
        REQUIRE(high->get_remaining_screenticks() == 0);
        auto *peer = make_thread("peer", kernel::priority_real_time);
        peer->resume();
        scheduler->reschedule();
        REQUIRE(scheduler->current_thread() == peer);
        REQUIRE(high->get_remaining_screenticks() > 0);
    }

    SECTION("an expired thread rotates among its equal-priority peers") {
        auto *peer = make_thread("peer", kernel::priority_real_time);
        peer->resume();
        high->add_ticks(high->get_remaining_screenticks());
        scheduler->reschedule();
        REQUIRE(scheduler->current_thread() == peer);
        peer->add_ticks(peer->get_remaining_screenticks());
        scheduler->reschedule();
        REQUIRE(scheduler->current_thread() == high);
    }
}

// Fixtures follow DMutex and DCondVar::UnBlockThread in the Symbian kernel (skernel.cpp).
TEST_CASE("mutex ownership and condition variable wakeups", "[scheduler][mutex]") {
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
    timing->stop();
    memory = std::make_unique<memory_system>(nullptr, &config, mem::mem_model_type::multiple, false);
    kernel->install_memory(memory.get());
    auto *process = kernel->create<kernel::process>(memory.get(), "mutex test", guest_path{}, u"");
    auto make_thread = [&](const char *name, kernel::thread_priority priority) {
        return kernel->create<kernel::thread>(memory.get(), timing, process, kernel::access_type::local_access,
            name, 0, 0x1000, 0, 0, true, ptr<void>(0), ptr<void>(0), priority);
    };
    auto *scheduler = kernel->get_thread_scheduler();
    auto *mutex = kernel->create<kernel::mutex>(timing, process, "mutex", false, kernel::access_type::local_access);
    auto *low = make_thread("low", kernel::priority_absolute_low);
    auto *high = make_thread("high", kernel::priority_real_time);

    SECTION("a woken waiter owns the mutex once") {
        low->resume();
        scheduler->reschedule();
        mutex->wait(low);
        high->resume();
        scheduler->reschedule();
        REQUIRE(scheduler->current_thread() == high);
        mutex->wait(high);
        scheduler->reschedule();
        REQUIRE(scheduler->current_thread() == low);

        REQUIRE(mutex->signal(low));
        REQUIRE(mutex->holder() == high);

        // A nested wait needs its own signal.
        mutex->wait(high);
        REQUIRE(mutex->signal(high));
        REQUIRE(mutex->holder() == high);
        REQUIRE(mutex->signal(high));
        REQUIRE(mutex->holder() == nullptr);
    }

    SECTION("a signalled thread stays blocked while another thread holds the mutex") {
        auto *cond = kernel->create<kernel::condvar>(timing, process, "cond", kernel::access_type::local_access);
        high->resume();
        scheduler->reschedule();
        mutex->wait(high);
        REQUIRE(cond->wait(high, mutex, 0));
        low->resume();
        scheduler->reschedule();
        REQUIRE(scheduler->current_thread() == low);

        mutex->wait(low);
        cond->signal();
        scheduler->reschedule();
        REQUIRE(scheduler->current_thread() == low);
        REQUIRE(high->current_state() == kernel::thread_state::wait_mutex);

        REQUIRE(mutex->signal(low));
        scheduler->reschedule();
        REQUIRE(scheduler->current_thread() == high);
        REQUIRE(mutex->holder() == high);
    }
}

TEST_CASE("Exec::After and Exec::AfterHighRes follow kernel timer queues", "[scheduler][timer]") {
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
    timing->stop();
    memory = std::make_unique<memory_system>(nullptr, &config, mem::mem_model_type::multiple, false);
    kernel->install_memory(memory.get());
    kernel->set_epoc_version(epocver::epoc94);
    auto *process = kernel->create<kernel::process>(memory.get(), "after test", guest_path{}, u"");
    auto make_thread = [&](const char *name, kernel::thread_priority priority) {
        return kernel->create<kernel::thread>(memory.get(), timing, process, kernel::access_type::local_access,
            name, 0, 0x1000, 0, 0, true, ptr<void>(0), ptr<void>(0), priority);
    };
    auto *low = make_thread("low", kernel::priority_absolute_low);
    auto *high = make_thread("high", kernel::priority_real_time);
    auto *scheduler = kernel->get_thread_scheduler();
    low->resume();
    high->resume();
    scheduler->reschedule();
    REQUIRE(scheduler->current_thread() == high);

    auto stack = high->get_stack_chunk();
    REQUIRE(stack != nullptr);
    const address sts_addr = stack->base(process).ptr_address();
    auto *sts = reinterpret_cast<epoc::request_status *>(stack->host_base());

    auto call_exec_after = [&](std::uint32_t svc, std::int32_t interval) {
        sts->set(epoc::request_status::pending_status, false);
        system.get_cpu()->set_reg(0, static_cast<std::uint32_t>(interval));
        system.get_cpu()->set_reg(1, sts_addr);
        REQUIRE(kernel->get_lib_manager()->call_svc(svc));
    };

    const std::int32_t before = high->request_count();

    SECTION("After(<= 0) completes immediately and rotates equal-priority peers") {
        auto *peer = make_thread("peer", kernel::priority_real_time);
        peer->resume();

        call_exec_after(0x40, 0);
        REQUIRE(sts->status == epoc::error_none);
        REQUIRE((sts->flags & epoc::request_status::pending) == 0);
        REQUIRE(high->request_count() == before + 1);
        REQUIRE_FALSE(timing->advance().has_value());
        scheduler->reschedule();
        REQUIRE(scheduler->current_thread() == peer);
        REQUIRE(high->get_remaining_screenticks() > 0);

        peer->yield();
        scheduler->reschedule();
        REQUIRE(scheduler->current_thread() == high);

        call_exec_after(0x40, -1);
        REQUIRE(sts->status == epoc::error_none);
        REQUIRE((sts->flags & epoc::request_status::pending) == 0);
        REQUIRE(high->request_count() == before + 2);
        REQUIRE_FALSE(timing->advance().has_value());
        scheduler->reschedule();
        REQUIRE(scheduler->current_thread() == peer);
    }

    SECTION("After(0) on a lone thread completes without yielding to lower priorities") {
        call_exec_after(0x40, 0);
        REQUIRE(sts->status == epoc::error_none);
        REQUIRE(high->request_count() == before + 1);
        REQUIRE_FALSE(timing->advance().has_value());
        scheduler->reschedule();
        REQUIRE(scheduler->current_thread() == high);
    }

    SECTION("After(> 0) waits for the 64 Hz tick queue boundary") {
        timing->rewind(1000, {});
        call_exec_after(0x40, 25);
        REQUIRE(sts->status == epoc::request_status::pending_status);
        REQUIRE(high->request_count() == before);
        REQUIRE(timing->advance() == std::optional<std::uint64_t>(14625));

        timing->rewind(15625, timing->snapshot_events());
        REQUIRE_FALSE(timing->advance().has_value());
        REQUIRE(sts->status == epoc::error_none);
        REQUIRE(high->request_count() == before + 1);
    }

    SECTION("AfterHighRes waits on 1000 Hz nanokernel tick boundaries including zero") {
        timing->rewind(250, {});
        call_exec_after(0x86, 0);
        REQUIRE(sts->status == epoc::request_status::pending_status);
        REQUIRE(high->request_count() == before);
        REQUIRE(timing->advance() == std::optional<std::uint64_t>(750));

        timing->rewind(1000, timing->snapshot_events());
        REQUIRE_FALSE(timing->advance().has_value());
        REQUIRE(sts->status == epoc::error_none);
        REQUIRE(high->request_count() == before + 1);

        timing->rewind(250, {});
        call_exec_after(0x86, 25);
        REQUIRE(sts->status == epoc::request_status::pending_status);
        REQUIRE(high->request_count() == before + 1);
        REQUIRE(timing->advance() == std::optional<std::uint64_t>(1750));

        timing->rewind(2000, timing->snapshot_events());
        REQUIRE_FALSE(timing->advance().has_value());
        REQUIRE(sts->status == epoc::error_none);
        REQUIRE(high->request_count() == before + 2);

        timing->rewind(250, {});
        call_exec_after(0x86, -5);
        REQUIRE(sts->status == epoc::request_status::pending_status);
        REQUIRE(timing->advance() == std::optional<std::uint64_t>(750));

        timing->rewind(1000, timing->snapshot_events());
        REQUIRE_FALSE(timing->advance().has_value());
        REQUIRE(sts->status == epoc::error_none);
        REQUIRE(high->request_count() == before + 3);
    }
}
