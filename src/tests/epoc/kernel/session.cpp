// Copyright (c) 2026 EKA2L1 Team.
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch.hpp>

#include <config/app_settings.h>
#include <config/config.h>
#include <cpu/arm_interface.h>
#include <kernel/chunk.h>
#include <kernel/kernel.h>
#include <kernel/process.h>
#include <kernel/scheduler.h>
#include <kernel/server.h>
#include <kernel/session.h>
#include <kernel/svc.h>
#include <kernel/thread.h>
#include <kernel/timing.h>
#include <mem/mem.h>
#include <system/epoc.h>
#include <utils/err.h>

using namespace eka2l1;

TEST_CASE("eka1_ipcv1_client_thread_handle_persists_for_session_lifetime", "[kernel][session]") {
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
    kernel->set_epoc_version(epocver::epoc7);
    auto *timing = kernel->get_ntimer();
    timing->stop();

    memory = std::make_unique<memory_system>(nullptr, &config, mem::mem_model_type::multiple, false);
    kernel->install_memory(memory.get());

    auto *server_proc = kernel->create<kernel::process>(memory.get(), "svr_proc", guest_path{}, u"");
    auto *client_a_proc = kernel->create<kernel::process>(memory.get(), "client_a_proc", guest_path{}, u"");
    auto *client_b_proc = kernel->create<kernel::process>(memory.get(), "client_b_proc", guest_path{}, u"");

    auto make_thread = [&](kernel::process *pr, const char *name) {
        return kernel->create<kernel::thread>(memory.get(), timing, pr, kernel::access_type::local_access,
            name, 0, 0x1000, 0, 0, true, ptr<void>(0), ptr<void>(0), kernel::priority_normal);
    };

    auto *server_thr = make_thread(server_proc, "svr_thr");
    auto *server_worker_thr = make_thread(server_proc, "svr_worker_thr");
    auto *client_a_thr = make_thread(client_a_proc, "client_a_thr");
    auto *client_b_thr = make_thread(client_b_proc, "client_b_thr");
    auto *scheduler = kernel->get_thread_scheduler();

    auto switch_to = [&](kernel::thread *target) {
        kernel::thread *prev = scheduler->current_thread();
        target->resume();
        if (prev && prev != target) {
            prev->suspend();
        }
        scheduler->reschedule();
        REQUIRE(scheduler->current_thread() == target);
    };

    auto *srv_chunk = kernel->create<kernel::chunk>(memory.get(), server_proc, "srv_ipc", 0, 0x1000, 0x1000,
        prot_read_write, kernel::chunk_type::normal, kernel::chunk_access::local, kernel::chunk_attrib::none);
    auto srv_base = srv_chunk->base(server_proc);
    auto srv_sts_ptr = srv_base.cast<epoc::request_status>();
    // Even address tells EKA1 server::accept() to deliver legacy service::message1.
    eka2l1::ptr<service::message1> msg1_ptr(srv_base.ptr_address() + 0x20);
    auto *msg1 = msg1_ptr.get(server_proc);
    REQUIRE(msg1 != nullptr);

    switch_to(server_thr);
    auto *svr = kernel->create<service::server>(&sys, server_thr, "TestEka1Svr", false, false,
        service::SHARE_MODE_GLOBAL_SHAREABLE);
    REQUIRE(svr != nullptr);

    switch_to(client_a_thr);
    auto *sess_a = kernel->create<service::session>(svr, 4);
    REQUIRE(sess_a != nullptr);

    switch_to(client_b_thr);
    auto *sess_b = kernel->create<service::session>(svr, 4);
    REQUIRE(sess_b != nullptr);

    // 1. Client A sends first message; server accepts IPCv1 message1.
    switch_to(server_thr);
    svr->receive_async_lle(srv_sts_ptr, msg1_ptr.cast<service::message2>());

    switch_to(client_a_thr);
    REQUIRE(sess_a->send_receive_sync(1, ipc_arg{}, 0) == epoc::error_none);

    switch_to(server_thr);
    const kernel::handle handle_a = msg1->client_thread_handle;
    REQUIRE((handle_a & 0x8000U) != 0);
    REQUIRE((handle_a & 0x40000000U) == 0);
    REQUIRE(kernel->get_kernel_obj_raw(handle_a, server_thr) == client_a_thr);
    REQUIRE(kernel->get_kernel_obj_raw(handle_a, server_worker_thr) == client_a_thr);

    ipc_msg *accepted_a1 = kernel->get_msg(msg1->ipc_msg_handle);
    REQUIRE(accepted_a1 != nullptr);
    REQUIRE(accepted_a1->thread_handle_low == 0);

    // 2. Completing Client A's message keeps handle_a alive, and Close() refuses KHandleNoClose.
    arm::core *cpu = kernel->get_cpu();
    const auto &complete_msg_fn = epoc::svc_register_funcs_v80.at(0xC0006B).func;
    auto complete_msg = [&](std::int32_t handle, std::int32_t code) {
        cpu->set_reg(0, handle);
        cpu->set_reg(1, code);
        complete_msg_fn(kernel, server_proc, cpu);
    };
    complete_msg(msg1->ipc_msg_handle, epoc::error_none);

    REQUIRE(kernel->close(handle_a) == -1);
    REQUIRE(kernel->get_kernel_obj_raw(handle_a, server_thr) == client_a_thr);

    // 3. Client B sends a message on a different session; its handle must not alias Client A's.
    svr->receive_async_lle(srv_sts_ptr, msg1_ptr.cast<service::message2>());
    switch_to(client_b_thr);
    REQUIRE(sess_b->send_receive_sync(1, ipc_arg{}, 0) == epoc::error_none);

    switch_to(server_thr);
    const kernel::handle handle_b = msg1->client_thread_handle;
    REQUIRE((handle_b & 0x8000U) != 0);
    REQUIRE(handle_b != handle_a);
    REQUIRE(kernel->get_kernel_obj_raw(handle_a, server_thr) == client_a_thr);
    REQUIRE(kernel->get_kernel_obj_raw(handle_b, server_thr) == client_b_thr);

    complete_msg(msg1->ipc_msg_handle, epoc::error_none);

    // 4. Subsequent messages on Session A reuse the same cached handle.
    svr->receive_async_lle(srv_sts_ptr, msg1_ptr.cast<service::message2>());
    switch_to(client_a_thr);
    REQUIRE(sess_a->send_receive_sync(2, ipc_arg{}, 0) == epoc::error_none);

    switch_to(server_thr);
    REQUIRE(msg1->client_thread_handle == handle_a);
    complete_msg(msg1->ipc_msg_handle, epoc::error_none);

    // 5. Closing Session A sends EDisConnect (with client handle 0) and closes handle_a only.
    svr->receive_async_lle(srv_sts_ptr, msg1_ptr.cast<service::message2>());
    switch_to(client_a_thr);
    REQUIRE(kernel->destroy(sess_a));

    switch_to(server_thr);
    REQUIRE(msg1->function == standard_ipc_message_disconnect);
    REQUIRE(msg1->client_thread_handle == 0);
    REQUIRE(kernel->get_kernel_obj_raw(handle_a, server_thr) == nullptr);
    REQUIRE(kernel->get_kernel_obj_raw(handle_b, server_thr) == client_b_thr);

    complete_msg(msg1->ipc_msg_handle, epoc::error_none);
}
