/*
 * Copyright (c) 2026 EKA2L1 Team.
 *
 * This file is part of EKA2L1 project.
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

#include <catch2/catch.hpp>

#include <config/app_settings.h>
#include <config/config.h>
#include <cpu/arm_interface.h>
#include <kernel/chunk.h>
#include <kernel/kernel.h>
#include <kernel/process.h>
#include <kernel/scheduler.h>
#include <kernel/session.h>
#include <kernel/server.h>
#include <kernel/svc.h>
#include <kernel/thread.h>
#include <kernel/timing.h>
#include <mem/mem.h>
#include <system/epoc.h>
#include <utils/err.h>
#include <utils/reqsts.h>

using namespace eka2l1;

TEST_CASE("symbian3_flash_support_svcs_use_the_sdk_numbers", "[kernel_svc]") {
    REQUIRE(epoc::svc_register_funcs_v10.at(0x79).name == "process_rename");
    REQUIRE(epoc::svc_register_funcs_v10.at(0x5B).name == "set_exception_handler");
}

TEST_CASE("symbian91_locked_atomics_use_the_rom_fast_exec_numbers", "[kernel_svc]") {
    const auto &symbian91 = epoc::svc_register_funcs_v91_diff;
    REQUIRE(symbian91.at(0x0080000A).name == "locked_inc_32");
    REQUIRE(symbian91.at(0x0080000B).name == "locked_dec_32");
    REQUIRE(epoc::svc_register_funcs_v10.at(0x0080000A).name == "debug_mask");
    REQUIRE(epoc::svc_register_funcs_v10.at(0x0080000B).name == "debug_mask_index");
}

TEST_CASE("library_memory_info_uses_the_sdk_slow_exec_numbers", "[kernel_svc]") {
    REQUIRE(epoc::svc_register_funcs_v93.at(0x5F).name == "library_get_memory_info");
    REQUIRE(epoc::svc_register_funcs_v94.at(0x60).name == "library_get_memory_info");
    REQUIRE(epoc::svc_register_funcs_v10.at(0x60).name == "library_get_memory_info");
}

TEST_CASE("thread_exit_information_uses_the_rom_slow_exec_numbers", "[kernel_svc]") {
    for (const auto *table : { &epoc::svc_register_funcs_v93, &epoc::svc_register_funcs_v94, &epoc::svc_register_funcs_v10 }) {
        REQUIRE(table->at(0x31).name == "thread_exit_type");
        REQUIRE(table->at(0x32).name == "thread_exit_reason");
        REQUIRE(table->at(0x33).name == "thread_exit_category");
    }
}

TEST_CASE("after_and_after_high_res_use_separate_svc_handlers", "[kernel_svc]") {
    REQUIRE(epoc::svc_register_funcs_v93.at(0x40).name == "after");
    REQUIRE(epoc::svc_register_funcs_v93.at(0x85).name == "after_high_res");
    REQUIRE(epoc::svc_register_funcs_v94.at(0x40).name == "after");
    REQUIRE(epoc::svc_register_funcs_v94.at(0x86).name == "after_high_res");
    REQUIRE(epoc::svc_register_funcs_v10.at(0x3F).name == "after");
    REQUIRE(epoc::svc_register_funcs_v10.at(0x87).name == "after_high_res");
    REQUIRE(epoc::svc_register_funcs_v10_belle_fp2.at(0x41).name == "after");
    REQUIRE(epoc::svc_register_funcs_v10_belle_fp2.at(0x89).name == "after_high_res");
    REQUIRE(epoc::svc_register_funcs_v6.at(0xC0005E).name == "after");
    REQUIRE(epoc::svc_register_funcs_v80.at(0xC0005E).name == "after");
    REQUIRE(epoc::svc_register_funcs_v81a.at(0xC0005E).name == "after");
}

namespace {
    // Minimal EKA1-era kernel: one process with one resumed thread, so SVC
    // bridge functions running under a current thread/process context (message
    // slot creation, session send) have a valid environment. Mirrors the
    // harness in epoc/kernel/session.cpp.
    struct eka1_svc_env {
        config::state conf;
        config::app_settings settings{&conf};
        system_create_components components;
        std::unique_ptr<memory_system> memory;
        std::unique_ptr<eka2l1::system> sys;
        kernel_system *kernel = nullptr;
        kernel::process *proc = nullptr;
        kernel::thread *thr = nullptr;
        arm::core *cpu = nullptr;

        eka1_svc_env() {
            conf.cpu_backend = "dyncom";
            conf.cpu_load_save = false;

            components.conf_ = &conf;
            components.settings_ = &settings;

            sys = std::make_unique<eka2l1::system>(components);
            sys->startup();

            kernel = sys->get_kernel_system();
            kernel->set_epoc_version(epocver::epoc7);

            auto *timing = kernel->get_ntimer();
            timing->stop();

            memory = std::make_unique<memory_system>(nullptr, &conf, mem::mem_model_type::multiple, false);
            kernel->install_memory(memory.get());

            proc = kernel->create<kernel::process>(memory.get(), "svc_env_proc", guest_path{}, u"");
            thr = kernel->create<kernel::thread>(memory.get(), timing, proc, kernel::access_type::local_access,
                "svc_env_thr", 0, 0x1000, 0, 0, true, ptr<void>(0), ptr<void>(0), kernel::priority_normal);

            thr->resume();
            kernel->get_thread_scheduler()->reschedule();
            REQUIRE(kernel->get_thread_scheduler()->current_thread() == thr);

            cpu = kernel->get_cpu();
        }
    };

    // Invokes SVC 0xC0006B (message_complete_eka1) and returns the r0 result.
    // pr defaults to the client process; pass the server process when completing
    // from a server context, as epoc/kernel/session.cpp does.
    std::int32_t svc_message_complete_eka1(eka1_svc_env &env, std::int32_t handle, std::int32_t code,
        kernel::process *pr = nullptr) {
        const auto &fn = epoc::svc_register_funcs_v80.at(0xC0006B).func;
        env.cpu->set_reg(0, static_cast<std::uint32_t>(handle));
        env.cpu->set_reg(1, static_cast<std::uint32_t>(code));
        fn(env.kernel, pr ? pr : env.proc, env.cpu);
        return static_cast<std::int32_t>(env.cpu->get_reg(0));
    }

    // Invokes the raw completion SVC (0x41 in the v10 table, i.e. message_complete
    // itself, without the EKA1 wrapper). The bridge is void: there is no return
    // contract, so the assertion is that the call is refused cleanly.
    void svc_message_complete_raw(eka1_svc_env &env, std::int32_t handle, std::int32_t code) {
        const auto &fn = epoc::svc_register_funcs_v10.at(0x41).func;
        env.cpu->set_reg(0, static_cast<std::uint32_t>(handle));
        env.cpu->set_reg(1, static_cast<std::uint32_t>(code));
        fn(env.kernel, env.proc, env.cpu);
    }

    // Invokes the handle-completion SVC (0x42 in the v10 table, i.e.
    // message_complete_handle; 0x43 in the v93/v94 tables). The bridge is void:
    // the assertions are the side effects (status block, request signal, thread
    // handle table) and the absence of a crash. 0xFFFF0001 is the current-thread
    // special handle, so the mirror argument always resolves in these tests.
    void svc_message_complete_handle_raw(eka1_svc_env &env, std::int32_t msg_handle, std::int32_t handle) {
        const auto &fn = epoc::svc_register_funcs_v10.at(0x42).func;
        env.cpu->set_reg(0, static_cast<std::uint32_t>(msg_handle));
        env.cpu->set_reg(1, static_cast<std::uint32_t>(handle));
        fn(env.kernel, env.proc, env.cpu);
    }

    // Invokes SVC 0xC000BF (session_send_sync_eka1) and returns the r0 result.
    // The argument and status blocks default to null: a rejected send must work
    // on the handle alone. A healthy send passes the guest address of an
    // initialized four-word argument block, as a real EKA1 client passes
    // TAny*[4] — otherwise session_send_general zero-fills the words and leaves
    // the argument flag uninitialized.
    std::int32_t svc_session_send_sync_eka1(eka1_svc_env &env, std::uint32_t session_handle, std::int32_t ord,
        std::uint32_t args_addr = 0) {
        const auto &fn = epoc::svc_register_funcs_v80.at(0xC000BF).func;
        env.cpu->set_reg(0, session_handle);
        env.cpu->set_reg(1, static_cast<std::uint32_t>(ord));
        env.cpu->set_reg(2, args_addr);
        env.cpu->set_reg(3, 0);
        fn(env.kernel, env.proc, env.cpu);
        return static_cast<std::int32_t>(env.cpu->get_reg(0));
    }
}

TEST_CASE("message_complete_eka1_rejects_handles_that_resolve_to_no_message", "[kernel_svc]") {
    eka1_svc_env env;

    // Handle 0 and negative values are never message slots.
    REQUIRE(svc_message_complete_eka1(env, 0, epoc::error_none) == epoc::error_bad_handle);
    REQUIRE(svc_message_complete_eka1(env, -1, epoc::error_none) == epoc::error_bad_handle);
    // Past the end of the 0x1000-slot message array.
    REQUIRE(svc_message_complete_eka1(env, 0x1001, epoc::error_none) == epoc::error_bad_handle);
    // Inside the array, but a slot that was never armed.
    REQUIRE(svc_message_complete_eka1(env, 0x1000, epoc::error_none) == epoc::error_bad_handle);

    // The raw completion entry (message_complete itself) must refuse the same
    // unresolvable handles; it is void, so a null dereference would fail the run.
    svc_message_complete_raw(env, 0, epoc::error_none);
    svc_message_complete_raw(env, -1, epoc::error_none);
}

TEST_CASE("message_complete_eka1_rejects_a_freed_message_slot", "[kernel_svc]") {
    eka1_svc_env env;

    ipc_msg *msg = env.kernel->create_msg(kernel::owner_type::process);
    REQUIRE(msg != nullptr);

    // Arm the slot with a client status block, then release it: freeing keeps the
    // slot and its fields, so both completion entries must refuse the freed state
    // without signalling through the stale status pointer.
    auto *status_chunk = env.kernel->create<kernel::chunk>(env.memory.get(), env.proc, "sts_chunk", 0, 0x1000, 0x1000,
        prot_read_write, kernel::chunk_type::normal, kernel::chunk_access::local, kernel::chunk_attrib::none);
    REQUIRE(status_chunk != nullptr);

    auto sts_ref = status_chunk->base(env.proc).cast<epoc::request_status>();
    auto *sts_host = sts_ref.get(env.proc);
    REQUIRE(sts_host != nullptr);

    constexpr std::int32_t sentinel = 0x54535453;
    sts_host->status = sentinel;
    sts_host->flags = sentinel;

    msg->request_sts = sts_ref;
    env.kernel->free_msg(msg);
    REQUIRE(msg->is_free());

    // The slot is still allocated (freeing keeps it), so the guard must catch
    // the released state, not just a missing slot.
    REQUIRE(env.kernel->get_msg(static_cast<int>(msg->id)) == msg);

    REQUIRE(svc_message_complete_eka1(env, static_cast<std::int32_t>(msg->id), epoc::error_none) == epoc::error_bad_handle);

    // Raw entry: same refusal, and the stale status block must stay untouched.
    svc_message_complete_raw(env, static_cast<std::int32_t>(msg->id), epoc::error_none);
    REQUIRE(sts_host->status == sentinel);
    REQUIRE(sts_host->flags == sentinel);
}

TEST_CASE("message_complete_eka1_completes_a_live_message", "[kernel_svc]") {
    eka1_svc_env env;

    ipc_msg *msg = env.kernel->create_msg(kernel::owner_type::process);
    REQUIRE(msg != nullptr);

    msg->ref(); // In-flight message: the slot is armed, hence not free.
    REQUIRE_FALSE(msg->is_free());

    REQUIRE(svc_message_complete_eka1(env, static_cast<std::int32_t>(msg->id), epoc::error_none) == epoc::error_none);

    // The completion path unreferenced the message on its way out.
    REQUIRE(msg->ref_count == 0);
}

TEST_CASE("session_send_sync_eka1_rejects_handles_that_resolve_to_no_session", "[kernel_svc]") {
    eka1_svc_env env;

    // Handle values that were never opened: they resolve to no session, so the
    // send must be rejected with KErrBadHandle.
    REQUIRE(svc_session_send_sync_eka1(env, 0x12345678, 1) == epoc::error_bad_handle);
    REQUIRE(svc_session_send_sync_eka1(env, 0xFFFF, 2) == epoc::error_bad_handle);
}

TEST_CASE("session_send_sync_eka1_admits_a_live_session_handle", "[kernel_svc]") {
    eka1_svc_env env;

    // Server side: a second process/thread whose guest chunk holds the
    // async-receive status block and the message slot. The even address tells
    // EKA1 server::accept() to deliver legacy service::message1.
    auto *server_proc = env.kernel->create<kernel::process>(env.memory.get(), "f2_server_proc", guest_path{}, u"");
    REQUIRE(server_proc != nullptr);

    auto *server_thr = env.kernel->create<kernel::thread>(env.memory.get(), env.kernel->get_ntimer(), server_proc,
        kernel::access_type::local_access, "f2_server_thr", 0, 0x1000, 0, 0, true, ptr<void>(0), ptr<void>(0),
        kernel::priority_normal);
    REQUIRE(server_thr != nullptr);

    auto *ipc_chunk = env.kernel->create<kernel::chunk>(env.memory.get(), server_proc, "f2_ipc", 0, 0x1000, 0x1000,
        prot_read_write, kernel::chunk_type::normal, kernel::chunk_access::local, kernel::chunk_attrib::none);
    REQUIRE(ipc_chunk != nullptr);

    auto ipc_base = ipc_chunk->base(server_proc);
    auto sts_ptr = ipc_base.cast<epoc::request_status>();
    auto msg1_ptr = eka2l1::ptr<service::message1>(ipc_base.ptr_address() + 0x20);
    auto *msg1 = msg1_ptr.get(server_proc);
    REQUIRE(msg1 != nullptr);

    // Client side: an initialized four-word argument block, as a real EKA1
    // client passes TAny*[4]. A null block would make session_send_general
    // zero-fill the words and leave the argument flag uninitialized.
    auto *args_chunk = env.kernel->create<kernel::chunk>(env.memory.get(), env.proc, "f2_args", 0, 0x1000, 0x1000,
        prot_read_write, kernel::chunk_type::normal, kernel::chunk_access::local, kernel::chunk_attrib::none);
    REQUIRE(args_chunk != nullptr);

    auto args_base = args_chunk->base(env.proc);
    auto *args_host = args_base.cast<std::uint32_t>().get(env.proc);
    REQUIRE(args_host != nullptr);

    const std::uint32_t arg_words[4] = { 0x11111111, 0x22222222, 0x33333333, 0x44444444 };
    for (std::size_t i = 0; i < 4; i++) {
        args_host[i] = arg_words[i];
    }

    auto switch_to = [&](kernel::thread *target) {
        kernel::thread *prev = env.kernel->get_thread_scheduler()->current_thread();
        target->resume();
        if (prev && prev != target) {
            prev->suspend();
        }
        env.kernel->get_thread_scheduler()->reschedule();
        REQUIRE(env.kernel->get_thread_scheduler()->current_thread() == target);
    };

    switch_to(server_thr);
    auto *svr = env.kernel->create<service::server>(env.sys.get(), server_thr, "F2TestSvr", false, false,
        service::SHARE_MODE_GLOBAL_SHAREABLE);
    REQUIRE(svr != nullptr);

    // The server waits for one message asynchronously.
    svr->receive_async_lle(sts_ptr, msg1_ptr.cast<service::message2>());

    switch_to(env.thr);
    // A shareable session belongs to the client process, mirroring the real
    // session_create flow; this is the handle the send below must be allowed through.
    auto session_and_handle = env.kernel->create_and_add<service::session>(kernel::owner_type::process, svr, 4);
    const std::uint32_t session_handle = session_and_handle.first;
    REQUIRE(session_handle != kernel::INVALID_HANDLE);
    REQUIRE(session_and_handle.second != nullptr);

    // The moved bad-session check must ADMIT a valid session: the sync send
    // completes with KErrNone, not KErrBadHandle.
    constexpr std::int32_t ord = 7;
    REQUIRE(svc_session_send_sync_eka1(env, session_handle, ord, args_base.ptr_address()) == epoc::error_none);

    switch_to(server_thr);
    // The server received the message under the ordinal the client sent, with
    // the initialized argument block copied through word for word.
    REQUIRE(msg1->function == ord);
    REQUIRE(msg1->ipc_msg_handle != 0);
    REQUIRE(msg1->args[0] == arg_words[0]);
    REQUIRE(msg1->args[1] == arg_words[1]);
    REQUIRE(msg1->args[2] == arg_words[2]);
    REQUIRE(msg1->args[3] == arg_words[3]);

    // Complete the received message from the SERVER context, as epoc/kernel/
    // session.cpp does: the live slot (referenced by the send) must answer
    // KErrNone, leaving the slot reserved for the client thread's reuse.
    REQUIRE(svc_message_complete_eka1(env, static_cast<std::int32_t>(msg1->ipc_msg_handle), epoc::error_none, server_proc) == epoc::error_none);
}

TEST_CASE("message_completion_rejects_a_released_but_reserved_message", "[kernel_svc]") {
    eka1_svc_env env;

    // Status block standing in for the teardown result: a late completion must
    // not overwrite it.
    auto *status_chunk = env.kernel->create<kernel::chunk>(env.memory.get(), env.proc, "rrs_status", 0, 0x1000, 0x1000,
        prot_read_write, kernel::chunk_type::normal, kernel::chunk_access::local, kernel::chunk_attrib::none);
    REQUIRE(status_chunk != nullptr);

    auto sts_ref = status_chunk->base(env.proc).cast<epoc::request_status>();
    auto *sts_host = sts_ref.get(env.proc);
    REQUIRE(sts_host != nullptr);

    constexpr std::int32_t teardown_result = 0x52525354;
    sts_host->status = teardown_result;
    sts_host->flags = teardown_result;

    ipc_msg *msg = env.kernel->create_msg(kernel::owner_type::process);
    REQUIRE(msg != nullptr);

    // Recreate the released-but-reserved state a session teardown leaves behind:
    // a sync message whose live owner has released it (ref() then unref() drops
    // the count to zero) but whose slot stays reserved (type != wild — the sync
    // case in unref() keeps it for a live owner).
    msg->type = ipc_message_type_sync;
    msg->own_thr = env.thr;
    msg->request_sts = sts_ref;
    msg->ref();
    msg->unref();

    // This is exactly the state is_free() misses: not free (type != wild), yet
    // nothing references it any more.
    REQUIRE_FALSE(msg->is_free());
    REQUIRE(msg->ref_count == 0);

    const std::int32_t signals_before = env.thr->request_count();

    // The completion SVC must refuse the late completion (ref_count == 0 guard)...
    REQUIRE(svc_message_complete_eka1(env, static_cast<std::int32_t>(msg->id), epoc::error_none) == epoc::error_bad_handle);

    // ...on both entries, so the teardown result in the status block survives
    // and the owner thread is not re-signalled.
    svc_message_complete_raw(env, static_cast<std::int32_t>(msg->id), epoc::error_none);

    REQUIRE(sts_host->status == teardown_result);
    REQUIRE(sts_host->flags == teardown_result);
    REQUIRE(env.thr->request_count() == signals_before);
}

TEST_CASE("message_complete_handle_refuses_unresolvable_and_released_messages", "[kernel_svc]") {
    eka1_svc_env env;

    // Released-but-reserved sync message (ref_count == 0, type stays sync for
    // the live owner — the exact state is_free() misses): a late completion
    // must not overwrite the teardown result in the status block, must not
    // re-signal the owner, and must not allocate a duplicated handle.
    auto *status_chunk = env.kernel->create<kernel::chunk>(env.memory.get(), env.proc, "mch_status", 0, 0x1000, 0x1000,
        prot_read_write, kernel::chunk_type::normal, kernel::chunk_access::local, kernel::chunk_attrib::none);
    REQUIRE(status_chunk != nullptr);

    auto sts_ref = status_chunk->base(env.proc).cast<epoc::request_status>();
    auto *sts_host = sts_ref.get(env.proc);
    REQUIRE(sts_host != nullptr);

    constexpr std::int32_t teardown_result = 0x4D434831;
    sts_host->status = teardown_result;
    sts_host->flags = teardown_result;

    ipc_msg *msg = env.kernel->create_msg(kernel::owner_type::process);
    REQUIRE(msg != nullptr);

    msg->type = ipc_message_type_sync;
    msg->own_thr = env.thr;
    msg->request_sts = sts_ref;
    msg->ref();
    msg->unref();

    REQUIRE_FALSE(msg->is_free());
    REQUIRE(msg->ref_count == 0);

    const std::int32_t signals_before = env.thr->request_count();
    const std::size_t handles_before = env.thr->get_total_open_handles();

    // 0xFFFF0001 resolves, so were the guard missing, the mirror would succeed,
    // allocate a duplicated handle and the completion would write it over the
    // sentinel.
    svc_message_complete_handle_raw(env, static_cast<std::int32_t>(msg->id), 0xFFFF0001);

    // Refusing must not allocate a handle: a completion that runs would have
    // bumped the owner thread's open-handle count.
    REQUIRE(env.thr->get_total_open_handles() == handles_before);

    // The teardown result in the status block must survive, and the owner must
    // not be re-signalled.
    REQUIRE(sts_host->status == teardown_result);
    REQUIRE(sts_host->flags == teardown_result);
    REQUIRE(env.thr->request_count() == signals_before);

    // Unresolvable message slots: the guard must refuse without dereferencing
    // own_thr. The bridge is void, so a null dereference would fail the run.
    svc_message_complete_handle_raw(env, 0, 0xFFFF0001);
    svc_message_complete_handle_raw(env, -1, 0xFFFF0001);
}

TEST_CASE("message_complete_handle_duplicates_the_handle_for_a_live_message", "[kernel_svc]") {
    eka1_svc_env env;

    auto *status_chunk = env.kernel->create<kernel::chunk>(env.memory.get(), env.proc, "mch_live", 0, 0x1000, 0x1000,
        prot_read_write, kernel::chunk_type::normal, kernel::chunk_access::local, kernel::chunk_attrib::none);
    REQUIRE(status_chunk != nullptr);

    auto sts_ref = status_chunk->base(env.proc).cast<epoc::request_status>();
    auto *sts_host = sts_ref.get(env.proc);
    REQUIRE(sts_host != nullptr);

    constexpr std::int32_t pending = 0x50454E44;
    sts_host->status = pending;
    sts_host->flags = pending;

    ipc_msg *msg = env.kernel->create_msg(kernel::owner_type::process);
    REQUIRE(msg != nullptr);

    msg->request_sts = sts_ref;
    msg->ref(); // In-flight: the slot is armed, hence not free.
    REQUIRE(msg->ref_count == 1);
    REQUIRE_FALSE(msg->is_free());

    const std::int32_t signals_before = env.thr->request_count();
    const std::size_t handles_before = env.thr->get_total_open_handles();

    // The completion duplicates the handle into the owner thread's table,
    // stores the new handle in the client status and signals the owner.
    svc_message_complete_handle_raw(env, static_cast<std::int32_t>(msg->id), 0xFFFF0001);

    REQUIRE(sts_host->status != pending);

    // The stored value must BE the duplicated handle: a valid thread handle of
    // the current process resolving to the intended thread — not an unrelated
    // status value.
    REQUIRE(env.kernel->get_kernel_obj_raw(static_cast<std::uint32_t>(sts_host->status), env.thr) == env.thr);

    REQUIRE(env.thr->request_count() == signals_before + 1);
    REQUIRE(env.thr->get_total_open_handles() == handles_before + 1);

    // The stored value must BE the duplicate just allocated in the owner
    // thread's table: make_handle() records every created handle, so
    // last_handle() is the newest one. A completion that wrote the input
    // handle instead would fail this check.
    REQUIRE(static_cast<kernel::handle>(sts_host->status) == env.thr->last_handle());

    REQUIRE(msg->ref_count == 0);
}
