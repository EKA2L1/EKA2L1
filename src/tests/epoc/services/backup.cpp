// Copyright (c) 2026 EKA2L1 Team.
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch.hpp>

#include <config/app_settings.h>
#include <config/config.h>
#include <kernel/chunk.h>
#include <kernel/kernel.h>
#include <kernel/process.h>
#include <kernel/scheduler.h>
#include <kernel/session.h>
#include <kernel/thread.h>
#include <kernel/timing.h>
#include <mem/mem.h>
#include <services/backup/backup.h>
#include <system/epoc.h>
#include <utils/des.h>
#include <utils/err.h>
#include <utils/reqsts.h>

#include <cstring>

using namespace eka2l1;

TEST_CASE("backup_old_server_implements_eka1_notification_and_state_opcodes", "[services][backup]") {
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

    auto *client_proc = kernel->create<kernel::process>(memory.get(), "backup_client", guest_path{}, u"");
    auto *client_thr = kernel->create<kernel::thread>(memory.get(), kernel->get_ntimer(), client_proc,
        kernel::access_type::local_access, "client_thr", 0, 0x1000, 0, 0, true,
        ptr<void>(0), ptr<void>(0), kernel::priority_normal);
    REQUIRE(client_proc != nullptr);
    REQUIRE(client_thr != nullptr);

    client_thr->resume();
    kernel->get_thread_scheduler()->reschedule();
    REQUIRE(kernel->crr_thread() == client_thr);

    auto *chunk = kernel->create<kernel::chunk>(memory.get(), client_proc, "backup_ipc",
        0, 0x1000, 0x1000, prot_read_write, kernel::chunk_type::normal,
        kernel::chunk_access::local, kernel::chunk_attrib::none);
    REQUIRE(chunk != nullptr);

    const address base = chunk->base(client_proc).ptr_address();
    auto *host = reinterpret_cast<std::uint8_t *>(chunk->host_base());

    auto make_status = [&](const std::uint32_t offset) {
        auto ptr_sts = ptr<epoc::request_status>(base + offset);
        ptr_sts.get(client_proc)->set(epoc::request_status::pending_status, true);
        return ptr_sts;
    };

    std::unique_ptr<service::server> svr_holder = std::make_unique<backup_old_server>(&sys);
    auto *svr = static_cast<backup_old_server *>(svr_holder.get());
    kernel->add_custom_server(svr_holder);
    REQUIRE(svr != nullptr);
    auto *sess = kernel->create<service::session>(svr, 8);
    REQUIRE(sess != nullptr);

    auto send = [&](const int fn, const ipc_arg &args, const std::uint32_t sts_off) {
        auto sts_ptr = make_status(sts_off);
        REQUIRE(sess->send_receive(fn, args, sts_ptr) == 0);
        svr->process_accepted_msg();
        return sts_ptr.get(client_proc);
    };

    // Connect establishes the typical_session using the EKA1 version slot.
    REQUIRE(send(standard_ipc_message_connect, ipc_arg(0, 0), 0x00)->status == epoc::error_none);

    // 0x14 parks lock-change notification until 0x23 stops notifications.
    auto *event_sts = send(0x14, ipc_arg{}, 0x10);
    REQUIRE(event_sts->status == epoc::request_status::pending_status);
    REQUIRE(send(0x23, ipc_arg{}, 0x20)->status == epoc::error_none);
    REQUIRE(event_sts->status == epoc::error_none);

    // 0x1A completes synchronously.
    REQUIRE(send(0x1A, ipc_arg{}, 0x30)->status == epoc::error_none);

    // 0x1F writes a 32-bit running state (0 = not running) to arg 0.
    const address des_addr = base + 0x100;
    auto *des = new (host + 0x100) epoc::buf_static<char, 8>();
    std::memset(des->data, 0x55, 8);
    REQUIRE(send(0x1F, ipc_arg(static_cast<int>(des_addr), 0), 0x40)->status == epoc::error_none);
    REQUIRE(des->get_length() == 4);
    std::int32_t running = -1;
    std::memcpy(&running, des->data, sizeof(running));
    REQUIRE(running == 0);

    // 0x20 completes immediately when no observer is registered, or parks until 0x1E cancels it.
    REQUIRE(send(0x20, ipc_arg{}, 0x50)->status == epoc::error_none);
    REQUIRE(send(0x22, ipc_arg(1, 0), 0x60)->status == epoc::error_none);
    auto *op_event_sts = send(0x20, ipc_arg{}, 0x70);
    REQUIRE(op_event_sts->status == epoc::request_status::pending_status);
    REQUIRE(send(0x1E, ipc_arg{}, 0x80)->status == epoc::error_none);
    REQUIRE(op_event_sts->status == epoc::error_cancel);

    // 0x21 writes two 32-bit fields (backup op file + attributes = {0, 0}) to arg 0.
    std::memset(des->data, 0x55, 8);
    REQUIRE(send(0x21, ipc_arg(static_cast<int>(des_addr), 0), 0x90)->status == epoc::error_none);
    REQUIRE(des->get_length() == 8);
    std::uint32_t attrs[2] = { 1, 1 };
    std::memcpy(attrs, des->data, sizeof(attrs));
    REQUIRE(attrs[0] == 0);
    REQUIRE(attrs[1] == 0);

    // Out-of-range opcodes complete cleanly with KErrNotSupported.
    REQUIRE(send(0x50, ipc_arg{}, 0xA0)->status == epoc::error_not_supported);
}
