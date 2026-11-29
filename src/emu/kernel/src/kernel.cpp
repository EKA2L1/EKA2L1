/*
 * Copyright (c) 2018 EKA2L1 Team.
 * 
 * This file is part of EKA2L1 project 
 * (see bentokun.github.com/EKA2L1).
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
 * along with this program. If not, see <http://www.gnu.org/licenses/>.
 */

#include <common/path_types.h>
#include <algorithm>
#include <atomic>
#include <cstring>
#include <queue>
#include <thread>

#include <cpu/arm_analyser.h>
#include <cpu/arm_interface.h>
#include <cpu/arm_utils.h>

#include <common/algorithm.h>
#include <common/armemitter.h>
#include <common/buffer.h>
#include <common/common.h>
#include <common/chunkyseri.h>
#include <common/configure.h>
#include <common/cvt.h>
#include <common/fileutils.h>
#include <common/log.h>
#include <common/path.h>
#include <common/virtualmem.h>

#include <disasm/disasm.h>

#include <kernel/kernel.h>
#include <kernel/libmanager.h>
#include <kernel/guomen_process.h>
#include <kernel/scheduler.h>
#include <kernel/thread.h>
#include <loader/romimage.h>
#include <mem/control.h>
#include <mem/mem.h>
#include <mem/page.h>
#include <mem/ptr.h>
#include <utils/err.h>
#include <vfs/vfs.h>

#include <loader/e32img.h>
#include <loader/rom.h>
#include <loader/romimage.h>

#include <re2/re2.h>

#include <common/time.h>
#include <config/config.h>

namespace eka2l1 {
    void kernel_global_data::reset() {
        // Reset all these to 0
        char_set_.char_data_set_ = 0;
        char_set_.collation_data_set_ = 0;
    }

    kernel_system::kernel_system(system *esys, ntimer *timing, io_system *io_sys,
        config::state *old_conf, config::app_settings *settings, loader::rom *rom_info, arm::core *cpu, disasm *disassembler)
        : btrace_inst_(nullptr)
        , lib_mngr_(nullptr)
        , thr_sch_(nullptr)
        , timing_(timing)
        , io_(io_sys)
        , sys_(esys)
        , conf_(old_conf)
        , app_settings_(settings)
        , disassembler_(disassembler)
        , cpu_(cpu)
        , rom_info_(rom_info)
        , kernel_handles_(this, kernel::handle_array_owner::kernel)
        , realtime_ipc_signal_evt_(0)
        , uid_counter_(0)
        , rom_map_(nullptr)
        , rom_map_size_(0)
        , kern_ver_(epocver::epoc94)
        , lang_(language::en)
        , global_data_chunk_(nullptr)
        , static_data_chunk_(nullptr)
        , static_data_chunk_cursor_(0)
        , dll_global_data_chunk_(nullptr)
        , dll_global_data_last_offset_(0)
        , inactivity_starts_(0)
        , nanokern_pr_(nullptr)
        , custom_code_chunk(nullptr)
        , wiping_(false) {
        reset();
    }

    kernel_system::~kernel_system() {
        wipeout();
    }

    void kernel_system::wipeout() {
        wiping_ = true;
        queued_boot_servers_.clear();
        starting_boot_server_ = 0;
        processes_awaiting_boot_.clear();
        timing_->remove_event(realtime_ipc_signal_evt_);

#define OBJECT_CONTAINER_CLEANUP(container) \
    for (auto &obj : container) {           \
        if (obj)                            \
            obj->destroy();                 \
    }                                       \
    container.clear();

#define OBJECT_CONTAINER_CLEANUP_KEEP_OBJECTS(container) \
    for (auto &obj : container) {           \
        if (obj)                            \
            obj->destroy();                 \
    }

#define OBJECT_CONTAINER_CLEAR(container) \
    container.clear();

        // Delete one by one in order. Do not change the order
        OBJECT_CONTAINER_CLEANUP(sessions_);
        OBJECT_CONTAINER_CLEANUP(servers_);
        OBJECT_CONTAINER_CLEANUP(timers_);
        OBJECT_CONTAINER_CLEANUP(condvars_);
        OBJECT_CONTAINER_CLEANUP(mutexes_);
        OBJECT_CONTAINER_CLEANUP(semas_);
        OBJECT_CONTAINER_CLEANUP(change_notifiers_);
        OBJECT_CONTAINER_CLEANUP(undertakers_);
        OBJECT_CONTAINER_CLEANUP(prop_refs_);
        OBJECT_CONTAINER_CLEANUP(props_);

        for (std::size_t i = 0; i < msgs_.size(); i++) {
            if (msgs_[i]) {
                // Sessions and servers are gone by now, so a message leaked with a
                // non-zero reference count must not run its unref side effects
                // against them, nor against an owner thread a stale completion may
                // have destroyed early. Neutralise it so ~ipc_msg tears it down
                // without touching those pointers.
                msgs_[i]->own_thr = nullptr;
                msgs_[i]->msg_session = nullptr;
                msgs_[i]->ref_count = 0;
            }

            msgs_[i].reset();
        }

        OBJECT_CONTAINER_CLEANUP_KEEP_OBJECTS(threads_);
        OBJECT_CONTAINER_CLEANUP_KEEP_OBJECTS(processes_);
        // Chunks must outlive processes: killing a process destroys its memory
        // model, whose destructor walks the still-attached chunks (the global and
        // DLL-static ones opened into it) to detach its mappings.
        OBJECT_CONTAINER_CLEANUP(chunks_);
        OBJECT_CONTAINER_CLEANUP(libraries_);
        OBJECT_CONTAINER_CLEANUP(codesegs_);

        // The collector outlives a reboot, but its intrusive lists point into the
        // codesegs and attached infos destroyed just above. Forget them, or the
        // first clean after the reboot walks freed memory.
        codedump_collector_.wipe();
        OBJECT_CONTAINER_CLEANUP(message_queues_)
        OBJECT_CONTAINER_CLEANUP(logical_channels_);
        OBJECT_CONTAINER_CLEANUP(logical_devices_);

        OBJECT_CONTAINER_CLEAR(threads_);
        OBJECT_CONTAINER_CLEAR(processes_);

        if (btrace_inst_)
            btrace_inst_->close_trace_session();

        cpu_->clear_instruction_cache();

        // Release ROM backing after its chunk mappings are gone.
        unmap_rom();

        wiping_ = false;
    }

    void kernel_system::reset() {
        wipeout();

        thr_sch_ = std::make_unique<kernel::thread_scheduler>(this, timing_, cpu_);

        // Instantiate btrace
        btrace_inst_ = std::make_unique<kernel::btrace>(this, io_);

        // Create real time IPC event
        realtime_ipc_signal_evt_ = timing_->register_event("RealTimeIpc", [this](std::uint64_t userdata, std::uint64_t cycles_late) {
            kernel::thread *thr = get_by_id<kernel::thread>(static_cast<kernel::uid>(userdata));
            assert(thr);

            lock();
            thr->signal_request();
            unlock();
        });

        // Get base time
        base_time_ = common::get_current_utc_time_in_microseconds_since_0ad();
        utc_offset_ = common::get_current_utc_offset();
        cpu_hz_ = DEFAULT_EMULATED_CPU_HZ;

        locale_ = std::make_unique<std::locale>();

        dll_global_data_chunk_ = nullptr;
        custom_code_chunk = nullptr;
        global_data_chunk_ = nullptr;
        static_data_chunk_ = nullptr;
        static_data_chunk_cursor_ = 0;

        dll_global_data_offset_.clear();

        // Clear CPU caches. No reason to keep it.
        cpu_->clear_instruction_cache();
    }

    void kernel_system::cpu_exception_thread_handle(arm::core *core) {
        std::uint8_t *pc_data = reinterpret_cast<std::uint8_t *>(crr_process()->get_ptr_on_addr_space(core->get_pc()));

        if (pc_data) {
            const std::string disassemble_inst = disassembler_->disassemble(pc_data,
                (core->get_cpsr() & 0x20) ? 2 : 4, core->get_pc(),
                (core->get_cpsr() & 0x20) ? true : false);

            LOG_TRACE(KERNEL, "Last instruction: {} (0x{:x})", disassemble_inst, (core->get_cpsr() & 0x20) ? *reinterpret_cast<std::uint16_t *>(pc_data) : *reinterpret_cast<std::uint32_t *>(pc_data));
        }

        pc_data = reinterpret_cast<std::uint8_t *>(crr_process()->get_ptr_on_addr_space(core->get_lr()));

        if (pc_data) {
            const std::string disassemble_inst = disassembler_->disassemble(pc_data,
                core->get_lr() % 2 != 0 ? 2 : 4, core->get_lr() - core->get_lr() % 2,
                core->get_lr() % 2 != 0 ? true : false);

            LOG_TRACE(KERNEL, "LR instruction: {} (0x{:x})", disassemble_inst, (core->get_lr() % 2 != 0) ? *reinterpret_cast<std::uint16_t *>(pc_data) : *reinterpret_cast<std::uint32_t *>(pc_data));
        }

        kernel::thread *target_to_stop = crr_thread();

        core->stop();

        core->save_context(target_to_stop->get_thread_context());
        arm::dump_context(target_to_stop->get_thread_context());

        target_to_stop->kill(kernel::entity_exit_type::terminate, u"KERN-EXEC", 3);
    }

    bool kernel_system::cpu_exception_handle_unpredictable(arm::core *core, const address occurred) {
        auto read_crr_func = [&](const address addr) -> std::uint32_t {
            const std::uint32_t *val = reinterpret_cast<std::uint32_t *>(crr_process()->get_ptr_on_addr_space(addr));
            return val ? *val : 0;
        };

        std::uint32_t inst_value = read_crr_func(occurred & ~1);
        if (occurred & 1) {
            // Take only the thumb part
            inst_value >>= 16;
        }

        // Find entry in cache
        auto result_find = cache_inters_.find(inst_value);
        if (result_find != cache_inters_.end()) {
            if (result_find->second(core)) {
                // Increase PC
                core->set_pc(occurred + ((occurred & 1) ? 2 : 4));
            }

            return true;
        }

        if (!analyser_) {
            analyser_ = arm::make_analyser(arm::arm_disassembler_backend::capstone, read_crr_func);
        }

        auto inst = analyser_->next_instruction(occurred);
        if (!inst) {
            return false;
        }

        switch (inst->iname) {
        case arm::instruction::MOV: {
            if ((inst->ops.size() != 2) || (inst->ops[0].type != arm::arm_op_type::op_reg) || (inst->ops[1].type != arm::arm_op_type::op_reg)) {
                return false;
            }

            const std::uint32_t source_reg = static_cast<int>(inst->ops[1].reg) - static_cast<int>(arm::reg::R0);
            const std::uint32_t dest_reg = static_cast<int>(inst->ops[0].reg) - static_cast<int>(arm::reg::R0);

            auto func_generated = [=](arm::core *core) -> bool {
                auto source_val = core->get_reg(source_reg);

                if (dest_reg == 15) {
                    core->set_cpsr((source_val & 1) ? (core->get_cpsr() | 0x20) : (core->get_cpsr() & ~0x20));
                }

                core->set_reg(dest_reg, source_val);
                return (dest_reg == 15) ? false : true;
            };

            func_generated(core);

            cache_inters_.emplace(inst_value, func_generated);
            break;
        }

        // Glimmerati: POP { R4 - LR }
        case arm::instruction::POP: {
            std::uint16_t reg_list = 0;

            for (std::size_t i = 0; i < inst->ops.size(); i++) {
                reg_list |= 1 << (static_cast<std::uint32_t>(inst->ops[i].reg) - static_cast<std::uint32_t>(arm::reg::R0));
            }

            auto func_generated = [reg_list](arm::core *core) -> bool {
                // Skip, don't read SP for this instruction
                address base_read = core->get_reg(13);
                bool sp_got_written = false;

                int count = 0;
                int index = 0;

                while (index <= 15) {
                    if (reg_list & (1 << index)) {
                        std::uint32_t val = 0;

                        if (!core->read_32bit(base_read + count * 4, &val)) {
                            LOG_WARN(KERNEL, "Failed to read DWORD for POP at address 0x{:X}", base_read + count * 4);
                        } else {
                            if (index == 13) {
                                sp_got_written = true;
                            }

                            core->set_reg(index, val);
                        }

                        count++;
                    }

                    index++;
                }

                core->set_reg(13, base_read + count * 4);
                return true;
            };

            func_generated(core);

            // Increase PC
            core->set_pc(occurred + ((occurred & 1) ? 2 : 4));
            cache_inters_.emplace(inst_value, func_generated);
            break;
        }

        default:
            return false;
        }

        return true;
    }

    bool kernel_system::cpu_handle_access_violation(arm::core *core, const address occurred, const bool read) {
        if (is_eka1()) {
            if ((occurred >= mem::kern_mapping_eka1) && (occurred <= mem::kern_mapping_eka1_end)) {
                setup_stub_io_mapping(occurred);
                return true;
            }
        } else {
            // Some firmware DLLs are linked against a hardcoded address for a shared user-data
            // area just below the shared data region. RM-409's s2gvariantclient.dll zeroes a
            // table at 0x3FFB4000 while Maps starts, and the real kernel has a chunk mapped
            // there. EKA2L1 leaves that 1MB window unmapped, so the first write terminates the
            // app with KERN-EXEC 3. Give the guest the scratch mapping instead; nothing in the
            // emulator writes to this area, so the DLL just sees zeroed shared data.
            static constexpr std::uint32_t SHARED_WINDOW_SIZE = common::MB(1);
            const address window_base = mem::shared_data - SHARED_WINDOW_SIZE;

            if ((occurred >= window_base) && (occurred < mem::shared_data)) {
                if (!hardcoded_shared_chunk_) {
                    hardcoded_shared_chunk_ = create<kernel::chunk>(mem_, nullptr, "StubSharedUserDataMapping", 0,
                        SHARED_WINDOW_SIZE, SHARED_WINDOW_SIZE, prot_read_write, kernel::chunk_type::normal,
                        kernel::chunk_access::kernel_mapping, kernel::chunk_attrib::none, 0, false, window_base, nullptr);
                }

                if (hardcoded_shared_chunk_) {
                    LOG_WARN(KERNEL, "Mapped hardcoded shared user data window at 0x{:X} for thread {}", window_base, crr_thread()->name());
                    return true;
                }
            }
        }

        return false;
    }

    bool kernel_system::cpu_exception_handler(arm::core *core, arm::exception_type exception_type, const std::uint32_t exception_data) {
        switch (exception_type) {
        case arm::exception_type_access_violation_read:
        case arm::exception_type_access_violation_write:
            if (cpu_handle_access_violation(core, exception_data, exception_type == arm::exception_type_access_violation_read)) {
                return true;
            }

            // Name the image behind the faulting PC. Without it an access violation in a system
            // application only says that some guest code wrote somewhere it should not have, and
            // the log gives no way to find that guest code.
            {
                // A fault while running on a corrupted trap handler is reported here with the
                // handler value and its first bytes: the guest only sees KERN-EXEC 3 otherwise.
                kernel::thread *crash_thr = crr_thread();
                kernel::process *crash_pr = crash_thr ? crash_thr->owning_process() : nullptr;
                kernel::thread_local_data *ldata = crash_thr ? crash_thr->get_local_data() : nullptr;
                const address th = ldata ? ldata->trap_handler.ptr_address() : 0;
                std::uint32_t th_words[4] = { 0, 0, 0, 0 };

                if (th && crash_pr) {
                    std::uint32_t *th_ptr = reinterpret_cast<std::uint32_t *>(crash_pr->get_ptr_on_addr_space(th));

                    if (th_ptr) {
                        std::memcpy(th_words, th_ptr, sizeof(th_words));
                    }
                }

                LOG_ERROR(KERNEL, "Access violation {} address 0x{:X} in thread {} (pc=0x{:X}, faulting module: {})",
                    (exception_type == arm::exception_type_access_violation_read) ? "reading" : "writing", exception_data,
                    crash_thr ? crash_thr->name() : "", core->get_pc(),
                    get_lib_manager()->describe_code_address(core->get_pc(), crr_process()));
                LOG_ERROR(KERNEL, "  crash context: process {}, trap_handler=0x{:X}, handler bytes=0x{:X} 0x{:X} 0x{:X} 0x{:X}",
                    crash_pr ? crash_pr->name() : "", th, th_words[0], th_words[1], th_words[2], th_words[3]);
                LOG_ERROR(KERNEL, "  registers: r0=0x{:X} r1=0x{:X} r2=0x{:X} r3=0x{:X} lr=0x{:X} sp=0x{:X} cpsr=0x{:X}",
                    core->get_reg(0), core->get_reg(1), core->get_reg(2), core->get_reg(3), core->get_reg(14),
                    core->get_reg(13), core->get_cpsr());
                std::uint32_t code_words[4] = { 0, 0, 0, 0 };
                if (crash_pr) {
                    std::uint32_t *code_ptr = reinterpret_cast<std::uint32_t *>(crash_pr->get_ptr_on_addr_space(core->get_pc() & ~1u));
                    if (code_ptr) {
                        std::memcpy(code_words, code_ptr, sizeof(code_words));
                    }
                }
                LOG_ERROR(KERNEL, "  code at pc: 0x{:X} 0x{:X} 0x{:X} 0x{:X}", code_words[0], code_words[1],
                    code_words[2], code_words[3]);

                const address crash_sp = core->get_reg(13);
                std::uint32_t stack_words[32] = { 0 };
                if (crash_pr && crash_sp) {
                    std::uint32_t *stack_ptr = reinterpret_cast<std::uint32_t *>(crash_pr->get_ptr_on_addr_space(crash_sp));
                    if (stack_ptr) {
                        std::memcpy(stack_words, stack_ptr, sizeof(stack_words));
                    }
                }

                for (int line = 0; line < 4; line++) {
                    LOG_ERROR(KERNEL, "  stack+0x{:02X}: 0x{:X} 0x{:X} 0x{:X} 0x{:X} 0x{:X} 0x{:X} 0x{:X} 0x{:X}",
                        line * 32, stack_words[line * 8 + 0], stack_words[line * 8 + 1], stack_words[line * 8 + 2],
                        stack_words[line * 8 + 3], stack_words[line * 8 + 4], stack_words[line * 8 + 5],
                        stack_words[line * 8 + 6], stack_words[line * 8 + 7]);
                }

                // Print every loaded image with its runtime range so a return address in the
                // stack can be attributed to a module without a disassembler session.
                for (auto &seg_obj : codesegs_) {
                    codeseg_ptr seg = static_cast<kernel::codeseg *>(seg_obj.get());
                    if (!seg) {
                        continue;
                    }

                    const address seg_base = seg->get_code_run_addr(crash_pr);
                    if (seg_base) {
                        LOG_ERROR(KERNEL, "  module {} base=0x{:X} end=0x{:X}", seg->name(), seg_base,
                            seg_base + seg->get_code_size());
                    }
                }
            }
            break;

        case arm::exception_type_undefined_inst:
            LOG_ERROR(KERNEL, "Undefined instruction encountered in thread {}", crr_thread()->name());
            break;

        case arm::exception_type_unimplemented_behaviour:
            LOG_ERROR(KERNEL, "Unimplemented instruction behaviour in thread {}", crr_thread()->name());
            break;

        case arm::exception_type_unpredictable:
            if (!cpu_exception_handle_unpredictable(core, exception_data)) {
                break;
            }

            return true;

        case arm::exception_type_breakpoint:
            for (auto &breakpoint_callback_func : breakpoint_callbacks_) {
                breakpoint_callback_func(core, crr_thread(), exception_data);
            }

            return true;

        default:
            LOG_ERROR(KERNEL, "Unknown exception encountered in thread {}", crr_thread()->name());
            break;
        }

        cpu_exception_thread_handle(core);
        return false;
    }

    void kernel_system::setup_nanokern_controller() {
        if (!is_eka1()) {
            return;
        }

        static const char *SUPERVISOR_THREAD_NAME = "Supervisor";
        static const char *KERN_PROCESS_NAME = "ekern";
        static const char16_t *KERN_EXE_NAME = u"ekern.exe";
        static const std::uint32_t BOOTLOADER_UID = 0x100000B9;
        static constexpr std::size_t SPACE_RESERVED = 0x2000000;
        static constexpr std::size_t SPACE_RESERVED_START_OFFSET = 0x2000000;

        // Create kernel process. This process will be forever queued
        nanokern_pr_ = create<kernel::process>(mem_, KERN_PROCESS_NAME, guest_path(KERN_EXE_NAME), u"");
        if (nanokern_pr_) {
            nanokern_pr_->set_is_kernel_process(true);

            // Try to set to the bootloader UID? (Wait is this the one)
            auto current_uid_type = nanokern_pr_->get_uid_type();
            std::get<2>(current_uid_type) = BOOTLOADER_UID;

            nanokern_pr_->set_uid_type(current_uid_type);

            // Create supervisor thread
            create<kernel::thread>(mem_, timing_, nanokern_pr_, kernel::access_type::local_access,
                SUPERVISOR_THREAD_NAME, 0, 1000, 0, 1000, false);

            // Reserve some spaces for loader like BinPDA to relocate their patch code
            create<kernel::chunk>(mem_, nullptr, "SpaceReservePatchROM",
                0, 0, SPACE_RESERVED, prot_read_write, kernel::chunk_type::normal,
                kernel::chunk_access::rom, kernel::chunk_attrib::none, 0, false,
                mem::rom_eka1 + SPACE_RESERVED_START_OFFSET);
        }
    }

    void kernel_system::setup_stub_io_mapping(const address addr) {
        // Just safety measures :D
        static constexpr std::size_t IO_MAPPING_SIZE = common::MB(1);

        // Some roms just hardcoded IO mapping, what the fuck
        create<kernel::chunk>(mem_, nullptr, "StubIOMapping", 0, static_cast<address>(IO_MAPPING_SIZE),
            IO_MAPPING_SIZE, prot_read_write, kernel::chunk_type::normal, kernel::chunk_access::kernel_mapping,
            kernel::chunk_attrib::none, 0, false, addr, nullptr);
    }

    void kernel_system::start_bootload() {
        // Disable these
        setup_nanokern_controller();
        // setup_stub_io_mapping();
    }

    void kernel_system::setup_custom_code() {
        static constexpr std::uint32_t CUSTOM_CODE_SIZE = 0x1000;
        custom_code_chunk = create<kernel::chunk>(mem_, nullptr, "Custom advance code", 0, CUSTOM_CODE_SIZE,
            CUSTOM_CODE_SIZE, prot_read_write_exec, kernel::chunk_type::normal, kernel::chunk_access::rom,
            kernel::chunk_attrib::none, 0x00);

        if (custom_code_chunk) {
            common::cpu_info info;
            info.bARMv7 = false;

            common::armgen::armx_emitter emitter(reinterpret_cast<std::uint8_t *>(custom_code_chunk->host_base()), info);
            exception_handler_guard_ = static_cast<std::uint32_t>(emitter.get_code_pointer() - reinterpret_cast<std::uint8_t *>(custom_code_chunk->host_base()));

            // R0 = reason, R1 = handler.
            // We already push some variables onto the stack beforehand in the system call, so we just
            // need to pop now
            emitter.SUB(common::armgen::R_SP, common::armgen::R_SP, 4);
            emitter.BL(common::armgen::R1);
            emitter.MOV(common::armgen::R_LR, common::armgen::R_PC);
            emitter.SVC(0xC20000);
            emitter.ADD(common::armgen::R_SP, common::armgen::R_SP, 4);
            emitter.POP(7, common::armgen::R0, common::armgen::R1, common::armgen::R2, common::armgen::R3, common::armgen::R12, common::armgen::R14, common::armgen::R15);

            emitter.flush_lit_pool();
        }
    }

    void kernel_system::install_memory(memory_system *new_mem) {
        mem_ = new_mem;
    }

    bool kernel_system::is_address_in_rom(const address addr) const {
        const address rom_start = rom_info_->header.rom_base;
        return (addr >= rom_start) && (addr - rom_start < rom_info_->header.rom_size);
    }

    // For user-provided EPOC version
    void kernel_system::set_epoc_version(const epocver ver) {
        kern_ver_ = ver;
        lib_mngr_ = std::make_unique<hle::lib_manager>(this, io_, mem_);

        // Set CPU SVC handler
        cpu_->system_call_handler = [this](const std::uint32_t ordinal) {
            // crr_thread()->add_last_syscall(ordinal);
            // 9.1 ROM stubs leave their return address in r12.
            if ((kern_ver_ == epocver::epoc91) && (ordinal != 0xFF)
                && is_address_in_rom(cpu_->get_pc())) {
                const std::uint32_t jump_back = cpu_->get_reg(12);
                std::uint32_t cpsr = cpu_->get_cpsr() & ~0x20;

                if (jump_back & 0b1) {
                    cpsr |= 0x20;
                }

                cpu_->set_pc(jump_back & ~0b1);
                cpu_->set_cpsr(cpsr);
            }

            get_lib_manager()->call_svc(ordinal);

            // EKA1 does not use BX LR to jump back, they let kernel do it
            if (is_eka1()) {
                const std::uint32_t jump_back = cpu_->get_lr();
                std::uint32_t cpsr = cpu_->get_cpsr() & ~0x20;

                if (jump_back & 0b1) {
                    cpsr |= 0x20;
                }

                // Set pc and ARM/thumb flag
                cpu_->set_pc(jump_back & ~0b1);
                cpu_->set_cpsr(cpsr);
            }
        };

        cpu_->exception_handler = [this](arm::exception_type exception_type, const std::uint32_t data) -> bool {
            return cpu_exception_handler(cpu_, exception_type, data);
        };
    }

    eka2l1::ptr<kernel_global_data> kernel_system::get_global_user_data_pointer() {
        if (!global_data_chunk_) {
            // Make global data
            static constexpr std::uint32_t GLOBAL_DATA_SIZE = 0x1000;
            global_data_chunk_ = create<kernel::chunk>(mem_, nullptr, "Kernel global data", 0, GLOBAL_DATA_SIZE,
                GLOBAL_DATA_SIZE, prot_read_write, kernel::chunk_type::normal, kernel::chunk_access::rom,
                kernel::chunk_attrib::none, 0x00);

            if (global_data_chunk_) {
                kernel_global_data *data = reinterpret_cast<kernel_global_data *>(global_data_chunk_->host_base());
                data->reset();

                if (is_eka1()) {
                    // Fill default table info for EKA1
                    data->char_set_.collation_data_set_ = global_data_chunk_->base(nullptr).ptr_address() + sizeof(kernel_global_data);
                    kernel::collation_data_set *colset = reinterpret_cast<kernel::collation_data_set*>(reinterpret_cast<std::uint8_t*>(global_data_chunk_->host_base()) + sizeof(kernel_global_data));
                    colset->collation_datas_ = data->char_set_.collation_data_set_ + sizeof(kernel::collation_data_set);
                    colset->count_ = 1;

                    kernel::collation_data *coldata = reinterpret_cast<kernel::collation_data*>(reinterpret_cast<std::uint8_t*>(global_data_chunk_->host_base()) + sizeof(kernel_global_data) + sizeof(kernel::collation_data_set));
                    coldata->id_ = 0;
                    coldata->main_table_ = 0;
                    coldata->override_table_ = 0;
                    coldata->flags_ = 0;
                }
            }
        }

        return global_data_chunk_->base(nullptr).cast<kernel_global_data>();
    }

    void kernel_system::setup_custom_static_data_chunk() {
        if (static_data_chunk_) {
            return;
        }
        static constexpr std::uint32_t STATIC_DATA_CHUNK_SIZE = 0x20000;
        static_data_chunk_ = create<kernel::chunk>(mem_, nullptr, "Global static kernel data", 0, STATIC_DATA_CHUNK_SIZE,
            STATIC_DATA_CHUNK_SIZE, prot_read_write, kernel::chunk_type::normal, kernel::chunk_access::rom,
            kernel::chunk_attrib::none, 0x00);
        static_data_chunk_cursor_ = 0;
    }

    address kernel_system::put_global_kernel_string(const std::string &variable) {
        if (!static_data_chunk_) {
            setup_custom_static_data_chunk();
        }

        std::uint8_t *data = reinterpret_cast<std::uint8_t*>(static_data_chunk_->host_base()) + static_data_chunk_cursor_;
        std::memcpy(data, variable.data(), variable.length());
        data[variable.length()] = '\0';

        address returnee = static_cast<address>(static_data_chunk_->base(nullptr).ptr_address() + static_data_chunk_cursor_);
        static_data_chunk_cursor_ = common::align(static_data_chunk_cursor_ + variable.length() + 1, 4);

        return returnee;
    }

    address kernel_system::put_static_array(address *addrs, const std::size_t addr_count) {
        return put_global_kernel_binary(reinterpret_cast<std::uint8_t*>(addrs), addr_count * sizeof(address));
    }

    address kernel_system::put_global_kernel_binary(const std::uint8_t *bin, const std::size_t bin_count) {
        if (!static_data_chunk_) {
            setup_custom_static_data_chunk();
        }
        
        std::uint8_t *data = reinterpret_cast<std::uint8_t*>(static_data_chunk_->host_base()) + static_data_chunk_cursor_;
        std::memcpy(data, bin, bin_count);

        address returnee = static_cast<address>(static_data_chunk_->base(nullptr).ptr_address() + static_data_chunk_cursor_);
        static_data_chunk_cursor_ = common::align(static_data_chunk_cursor_ + bin_count, 4);

        return returnee;
    }

    kernel::thread *kernel_system::crr_thread() {
        return thr_sch_->current_thread();
    }

    kernel::process *kernel_system::crr_process() {
        return thr_sch_->current_process();
    }

    arm::core *kernel_system::get_cpu() {
        return cpu_;
    }

    void kernel_system::reschedule() {
        lock();
        thr_sch_->reschedule();
        unlock();
    }

    void kernel_system::unschedule_wakeup() {
        thr_sch_->unschedule_wakeup();
    }

    void kernel_system::prepare_reschedule() {
        get_cpu()->stop();
    }

    void kernel_system::call_ipc_send_callbacks(const std::string &server_name, const int ord, const ipc_arg &args,
        address reqsts_addr, kernel::thread *callee) {
        for (auto &ipc_send_callback_func : ipc_send_callbacks_) {
            ipc_send_callback_func(server_name, ord, args, reqsts_addr, callee);
        }
    }

    void kernel_system::call_ipc_complete_callbacks(ipc_msg *msg, const int complete_code) {
        for (auto &ipc_complete_callback_func : ipc_complete_callbacks_) {
            ipc_complete_callback_func(msg, complete_code);
        }
    }

    void kernel_system::call_thread_kill_callbacks(kernel::thread *target, const std::string &category, const std::int32_t reason) {
        for (auto &thread_kill_callback_func : thread_kill_callbacks_) {
            if (thread_kill_callback_func)
                thread_kill_callback_func(target, category, reason);
        }
    }

    void kernel_system::call_process_switch_callbacks(arm::core *run_core, kernel::process *old, kernel::process *new_one) {
        for (auto &process_switch_callback_func : process_switch_callback_funcs_) {
            if (process_switch_callback_func)
                process_switch_callback_func(run_core, old, new_one);
        }
    }

    void kernel_system::run_codeseg_loaded_callback(const std::string &lib_name, kernel::process *attacher, codeseg_ptr target) {
        for (auto &codeseg_loaded_callback_func : codeseg_loaded_callback_funcs_) {
            if (codeseg_loaded_callback_func)
                codeseg_loaded_callback_func(lib_name, attacher, target);
        }
    }

    void kernel_system::run_imb_range_callback(kernel::process *caller, address range_addr, const std::size_t range_size) {
        for (auto &imb_range_callback_func : imb_range_callback_funcs_) {
            if (imb_range_callback_func)
                imb_range_callback_func(caller, range_addr, range_size);
        }
    }

    void kernel_system::run_uid_of_process_change_callback(kernel::process *aff, kernel::process_uid_type type) {
        for (auto &uid_callback_func : uid_of_process_callback_funcs_) {
            if (uid_callback_func)
                uid_callback_func(aff, type);
        }
    }

    void kernel_system::call_process_exit_callbacks(kernel::process *pr) {
        for (auto &process_exit_callback_func : process_exit_callback_funcs_) {
            if (process_exit_callback_func)
                process_exit_callback_func(pr);
        }
    }

    std::size_t kernel_system::register_process_switch_callback(process_switch_callback callback) {
        return process_switch_callback_funcs_.add(callback);
    }

    std::size_t kernel_system::register_ipc_send_callback(ipc_send_callback callback) {
        return ipc_send_callbacks_.add(callback);
    }

    std::size_t kernel_system::register_ipc_complete_callback(ipc_complete_callback callback) {
        return ipc_complete_callbacks_.add(callback);
    }

    std::size_t kernel_system::register_thread_kill_callback(thread_kill_callback callback) {
        return thread_kill_callbacks_.add(callback);
    }

    std::size_t kernel_system::register_breakpoint_hit_callback(breakpoint_callback callback) {
        return breakpoint_callbacks_.add(callback);
    }

    std::size_t kernel_system::register_codeseg_loaded_callback(codeseg_loaded_callback callback) {
        return codeseg_loaded_callback_funcs_.add(callback);
    }

    std::size_t kernel_system::register_imb_range_callback(imb_range_callback callback) {
        return imb_range_callback_funcs_.add(callback);
    }

    std::size_t kernel_system::register_ldd_factory_request_callback(ldd_factory_request_callback callback) {
        return ldd_factory_req_callback_funcs_.add(callback);
    }

    std::size_t kernel_system::register_uid_process_change_callback(uid_of_process_change_callback callback) {
        return uid_of_process_callback_funcs_.add(callback);
    }
    
    std::size_t kernel_system::register_guomen_process_run_callback(guomen_process_run_callback callback) {
        return guomen_process_run_callback_funcs_.add(callback);
    }

    std::size_t kernel_system::register_process_exit_callback(process_exit_callback callback) {
        return process_exit_callback_funcs_.add(callback);
    }

    bool kernel_system::unregister_ipc_send_callback(const std::size_t handle) {
        return ipc_send_callbacks_.remove(handle);
    }

    bool kernel_system::unregister_ipc_complete_callback(const std::size_t handle) {
        return ipc_complete_callbacks_.remove(handle);
    }

    bool kernel_system::unregister_thread_kill_callback(const std::size_t handle) {
        return thread_kill_callbacks_.remove(handle);
    }

    bool kernel_system::unregister_breakpoint_hit_callback(const std::size_t handle) {
        return breakpoint_callbacks_.remove(handle);
    }

    bool kernel_system::unregister_process_switch_callback(const std::size_t handle) {
        return process_switch_callback_funcs_.remove(handle);
    }

    bool kernel_system::unregister_codeseg_loaded_callback(const std::size_t handle) {
        return codeseg_loaded_callback_funcs_.remove(handle);
    }

    bool kernel_system::unregister_imb_range_callback(const std::size_t handle) {
        return imb_range_callback_funcs_.remove(handle);
    }

    bool kernel_system::unregister_ldd_factory_request_callback(const std::size_t handle) {
        return ldd_factory_req_callback_funcs_.remove(handle);
    }

    bool kernel_system::unregister_uid_of_process_change_callback(const std::size_t handle) {
        return uid_of_process_callback_funcs_.remove(handle);
    }
    
    bool kernel_system::unregister_guomen_process_run_callback(const std::size_t handle) {
        return guomen_process_run_callback_funcs_.remove(handle);
    }

    bool kernel_system::unregister_process_exit_callback(const std::size_t handle) {
        return process_exit_callback_funcs_.remove(handle);
    }

    ldd::factory_instantiate_func kernel_system::suitable_ldd_instantiate_func(const char *name) {
        for (auto &ldd_factory_req_callback_func : ldd_factory_req_callback_funcs_) {
            auto res = ldd_factory_req_callback_func(name);
            if (res) {
                return res;
            }
        }

        return nullptr;
    }

    ipc_msg_ptr kernel_system::create_msg(kernel::owner_type owner) {
        auto slot_free = std::find_if(msgs_.begin(), msgs_.end(),
            [](auto &slot) { return !slot || slot->is_free(); });

        if (slot_free != msgs_.end()) {
            if (!*slot_free) {
                std::unique_ptr<ipc_msg> msg = std::make_unique<ipc_msg>(crr_thread());
                *slot_free = std::move(msg);
            }

            slot_free->get()->own_thr = crr_thread();
            slot_free->get()->id = static_cast<std::uint32_t>(slot_free - msgs_.begin()) + 1;

            return slot_free->get();
        }

        return nullptr;
    }

    ipc_msg_ptr kernel_system::get_msg(int handle) {
        if ((msgs_.size() < handle) || (handle <= 0)) {
            return nullptr;
        }

        ipc_msg_ptr msg = msgs_[handle - 1].get();
        if (!msg || msg->is_free()) {
            // A stale handle can survive on a server after its client completed or
            // died. Rejecting the recycled-free slot keeps the caller from taking a
            // reference on an owner that may already be gone.
            return nullptr;
        }

        return msg;
    }

    static bool destroy_object_in_container(std::vector<kernel_obj_unq_ptr> &container, kernel_obj_ptr obj) {
        auto locate = [&]() {
            return std::lower_bound(container.begin(), container.end(), obj, [](const auto &lhs, const auto &rhs) {
                return lhs->unique_id() < rhs->unique_id();
            });
        };

        auto res = locate();

        // lower_bound lands on the first object with a greater or equal uid, so an
        // object that is not (or no longer) in this container resolves to an
        // unrelated live one. Destroying and erasing that one leaves everybody still
        // referencing it with a dangling pointer, paid for much later.
        if ((res == container.end()) || (res->get() != obj)) {
            return false;
        }

        obj->destroy();

        // destroy() can destroy other objects of the same type: a codeseg drops the
        // references it holds on its dependencies, a thread releases its owner. Each
        // of those erases an element of this very vector, so the iterator taken above
        // may now address a different - live - object. Locate the slot again.
        res = locate();

        if ((res != container.end()) && (res->get() == obj)) {
            container.erase(res);
        }

        return true;
    }

    bool kernel_system::destroy(kernel_obj_ptr obj) {
        if (!obj || wiping_) {
            return true;
        }

        switch (obj->get_object_type()) {
#define OBJECT_SEARCH(obj_type, obj_map)                  \
    case kernel::object_type::obj_type: {                 \
        return destroy_object_in_container(obj_map, obj); \
    }

            OBJECT_SEARCH(mutex, mutexes_)
            OBJECT_SEARCH(sema, semas_)
            OBJECT_SEARCH(condvar, condvars_)
            OBJECT_SEARCH(chunk, chunks_)
            OBJECT_SEARCH(thread, threads_)
            OBJECT_SEARCH(process, processes_)
            OBJECT_SEARCH(change_notifier, change_notifiers_)
            OBJECT_SEARCH(library, libraries_)
            OBJECT_SEARCH(codeseg, codesegs_)
            OBJECT_SEARCH(server, servers_)
            OBJECT_SEARCH(prop, props_)
            OBJECT_SEARCH(prop_ref, prop_refs_)
            OBJECT_SEARCH(session, sessions_)
            OBJECT_SEARCH(timer, timers_)
            OBJECT_SEARCH(msg_queue, message_queues_)
            OBJECT_SEARCH(logical_device, logical_devices_)
            OBJECT_SEARCH(logical_channel, logical_channels_)
            OBJECT_SEARCH(undertaker, undertakers_)

#undef OBJECT_SEARCH

        default:
            break;
        }

        return false;
    }

    // We can support also ELF!
    process_ptr kernel_system::spawn_new_process(const guest_path &path, const std::u16string &cmd_arg, const kernel::uid promised_uid3,
        const std::uint32_t stack_size, int *error) {
        if (error) {
            *error = epoc::error_not_found;
        }

        if (path == kernel::BRIDAGED_EXECUTABLE_NAME) {
            // Spawn a fake process that's linked to a real process
            return create<kernel::guomen_process>(mem_, cmd_arg);
        }

        // NOTE: Workaround for launching game on S^3 or more with keeping the path same for both applist and system calls
        // For ID3works games
        guest_path corrected_path(path);

        if (get_epoc_version() >= epocver::epoc95) {
            auto root_path = eka2l1::root_path(corrected_path, true);
            auto rel_path = eka2l1::file_directory(corrected_path, true);
            if (!root_path.empty() && (root_path == rel_path)) {
                corrected_path.erase(2, 1);
            }
        }

        guest_path full_path;
        auto imgs = lib_mngr_->try_search_and_parse(corrected_path, &full_path);

        if (!imgs.first && !imgs.second) {
            return nullptr;
        }

        std::string path8 = common::ucs2_to_utf8(path);
        std::string process_name = eka2l1::replace_extension(eka2l1::filename(path8), "");

        /* Create process through kernel system. */
        process_ptr pr = create<kernel::process>(mem_, process_name, path, cmd_arg);

        if (!pr) {
            return nullptr;
        }

        codeseg_ptr cs = nullptr;

        std::uint32_t new_stack_size = (stack_size == 0) ? 0xFFFFFFFF : stack_size;
        kernel::process_priority pri = kernel::process_priority::high;
        std::uint32_t heap_min = 0;
        std::uint32_t heap_max = 0;

        if (imgs.first) {
            auto &eimg = imgs.first;

            if (promised_uid3 != 0 && eimg->header.uid3 != promised_uid3) {
                return nullptr;
            }

            // Load and add to cache
            if (stack_size == 0) {
                new_stack_size = imgs.first->header.stack_size;
            } else {
                new_stack_size = std::max<std::uint32_t>(imgs.first->header.stack_size, stack_size);
            }

            pri = static_cast<kernel::process_priority>(imgs.first->header.priority);
            heap_min = imgs.first->header.heap_size_min;
            heap_max = imgs.first->header.heap_size_max;

            // Insert search path (mainly for EKA1)
            lib_mngr_->search_paths.insert(lib_mngr_->search_paths.begin(), eka2l1::file_directory(full_path, true));
            cs = lib_mngr_->load_as_e32img(*eimg, full_path);
            lib_mngr_->search_paths.erase(lib_mngr_->search_paths.begin());
        }

        // Rom image
        if (!cs && imgs.second) {
            if (promised_uid3 != 0 && imgs.second->header.uid3 != promised_uid3) {
                return nullptr;
            }

            if (stack_size == 0) {
                new_stack_size = imgs.second->header.stack_size;
            } else {
                new_stack_size = std::max<std::uint32_t>(imgs.second->header.stack_size, stack_size);
            }

            pri = static_cast<kernel::process_priority>(imgs.second->header.priority);
            heap_min = imgs.second->header.heap_minimum_size;
            heap_max = imgs.second->header.heap_maximum_size;

            cs = lib_mngr_->load_as_romimg(*imgs.second, full_path);
        }

        if (!cs) {
            destroy(pr);
            return nullptr;
        }

        if (cs->fixed_data_owner()) {
            if (error) {
                *error = epoc::error_already_exists;
            }
            destroy(pr);
            return nullptr;
        }

        LOG_TRACE(KERNEL, "Spawned process: {}, entry point = 0x{:X}", process_name, cs->get_code_run_addr(&(*pr)));
        
        if (eka2l1::has_root_name(path, true)) {
            cs->set_full_path(path);
        }

        pr->construct_with_codeseg(cs, new_stack_size, heap_min, heap_max, pri);

        return pr;
    }

    bool kernel_system::start_boot_server(const guest_path &path, const bool wait_for_start) {
        if (starting_boot_server_) {
            queued_boot_servers_.emplace_back(path, wait_for_start);
            return true;
        }

        process_ptr server_process = spawn_new_process(path);
        if (!server_process) {
            return false;
        }

        if (wait_for_start) {
            starting_boot_server_ = server_process->unique_id();
        }

        if (!server_process->run()) {
            starting_boot_server_ = 0;
            return false;
        }
        return true;
    }

    bool kernel_system::run_after_boot_servers(process_ptr pr) {
        if (!starting_boot_server_) {
            return pr->run();
        }

        processes_awaiting_boot_.push_back(pr->unique_id());
        return true;
    }

    void kernel_system::boot_server_settled(kernel::process *server_process) {
        if (!starting_boot_server_ || (server_process->unique_id() != starting_boot_server_)) {
            return;
        }

        starting_boot_server_ = 0;

        while (!starting_boot_server_ && !queued_boot_servers_.empty()) {
            const auto [next, wait_for_start] = std::move(queued_boot_servers_.front());
            queued_boot_servers_.erase(queued_boot_servers_.begin());
            start_boot_server(next, wait_for_start);
        }

        if (starting_boot_server_) {
            return;
        }

        for (const kernel::uid waiting : std::exchange(processes_awaiting_boot_, {})) {
            if (kernel::process *pr = get_by_id<kernel::process>(waiting)) {
                pr->run();
            }
        }
    }

    int kernel_system::close(std::uint32_t handle) {
        kernel::handle_inspect_info info = kernel::inspect_handle(handle);

        if (info.no_close) {
            return -1;
        }

        if (info.handle_array_local) {
            return crr_thread()->thread_handles.close(handle);
        }

        if (info.handle_array_kernel) {
            return kernel_handles_.close(handle);
        }

        return crr_process()->process_handles.close(handle);
    }

    kernel_obj_ptr kernel_system::get_kernel_obj_raw(uint32_t handle, kernel::thread *target) {
        if ((handle & ~0x8000) == 0xFFFF0000) {
            return reinterpret_cast<kernel::kernel_obj *>(get_by_id<kernel::process>(
                crr_process()->unique_id()));
        } else if ((handle & ~0x8000) == 0xFFFF0001) {
            return reinterpret_cast<kernel::kernel_obj *>(get_by_id<kernel::thread>(
                crr_thread()->unique_id()));
        }

        kernel::handle_inspect_info info = kernel::inspect_handle(handle);

        if (info.handle_array_local) {
            return target->thread_handles.get_object(handle);
        }

        if (info.handle_array_kernel) {
            return kernel_handles_.get_object(handle);
        }

        return target->owning_process()->process_handles.get_object(handle);
    }

    bool kernel_system::get_info(kernel_obj_ptr the_object, kernel::handle_info &info) {
        if (!the_object) {
            return false;
        }

        kernel::thread *current_thread = crr_thread();
        kernel::process *current_process = crr_process();

        info.num_open_in_current_thread_ = current_thread->thread_handles.count(the_object);
        info.num_open_in_current_process_ = current_process->process_handles.count(the_object);
        info.num_threads_using_ = 0;
        info.num_processes_using_ = 0;

        for (std::size_t i = 0; i < threads_.size(); i++) {
            kernel::thread *thr = reinterpret_cast<kernel::thread *>(threads_[i].get());

            if (thr->thread_handles.has(the_object)) {
                info.num_threads_using_++;
            }

            if (thr->owning_process() == current_process) {
                info.num_open_in_current_process_++;
            }
        }

        for (std::size_t i = 0; i < processes_.size(); i++) {
            kernel::process *pr = reinterpret_cast<kernel::process *>(processes_[i].get());

            if (pr->process_handles.has(the_object)) {
                info.num_processes_using_++;
            }
        }

        return true;
    }

    void kernel_system::complete_undertakers(kernel::thread *literally_dies) {
        for (auto &kobj : undertakers_) {
            kernel::undertaker *utaker = reinterpret_cast<kernel::undertaker *>(kobj.get());
            utaker->complete(literally_dies);
        }
    }

    void kernel_system::free_msg(ipc_msg_ptr msg) {
        // A message that is still referenced belongs to an in-flight exchange: a
        // server has yet to complete it while the client thread dies with its sync
        // message pending. Forcing the slot free lets create_msg recycle it, and the
        // late completion then unrefs the new owner - which loses an access count it
        // still needs, is destroyed while other messages point at it, and takes the
        // kernel teardown down with a dangling own_thr. Let the final unref release
        // the message instead.
        if (msg->ref_count > 0) {
            return;
        }

        msg->type = ipc_message_type_wild;
        msg->ref_count = 0;
        // The slot is reusable now, but keep no pointer into the thread/session
        // that used to own it: both may already be destroyed by the time an old
        // SVC handle is looked up again.
        msg->own_thr = nullptr;
        msg->request_sts = 0;
    }

    /*! \brief Completely destroy a message. */
    void kernel_system::destroy_msg(ipc_msg_ptr msg) {
        (msgs_.begin() + msg->id - 1)->reset();
    }

    property_ptr kernel_system::get_prop(int category, int key) {
        auto prop_res = std::find_if(props_.begin(), props_.end(),
            [=](const auto &prop_obj) {
                property_ptr prop = reinterpret_cast<property_ptr>(prop_obj.get());
                if (prop->first == category && prop->second == key) {
                    return true;
                }

                return false;
            });

        if (prop_res == props_.end()) {
            return property_ptr(nullptr);
        }

        return reinterpret_cast<property_ptr>(prop_res->get());
    }

    property_ptr kernel_system::delete_prop(int category, int key) {
        auto prop_res = std::find_if(props_.begin(), props_.end(),
            [=](const auto &prop_obj) {
                property_ptr prop = reinterpret_cast<property_ptr>(prop_obj.get());
                if (prop->first == category && prop->second == key) {
                    return true;
                }

                return false;
            });

        if (prop_res == props_.end()) {
            return property_ptr(nullptr);
        }

        property_ptr prop_ptr = reinterpret_cast<property_ptr>(prop_res->get());
        props_.erase(prop_res);

        return prop_ptr;
    }

    kernel::handle kernel_system::mirror(kernel::thread *own_thread, kernel::handle handle, kernel::owner_type owner) {
        kernel_obj_ptr target_obj = get_kernel_obj_raw(handle, crr_thread());
        kernel::handle_inspect_info info = kernel::inspect_handle(handle);

        kernel::handle h = kernel::INVALID_HANDLE;

        switch (owner) {
        case kernel::owner_type::kernel:
            return kernel_handles_.add_object(target_obj);

        case kernel::owner_type::thread: {
            if (!own_thread) {
                return kernel::INVALID_HANDLE;
            }

            h = own_thread->thread_handles.add_object(target_obj);
            break;
        }

        case kernel::owner_type::process: {
            h = own_thread->owning_process()->process_handles.add_object(target_obj);
            break;
        }

        default:
            break;
        }

        if (h != kernel::INVALID_HANDLE) {
            target_obj->open_to(own_thread->owning_process());
        }

        return h;
    }

    uint32_t kernel_system::mirror(kernel_obj_ptr obj, kernel::owner_type owner) {
        kernel::handle h = kernel::INVALID_HANDLE;

        switch (owner) {
        case kernel::owner_type::kernel:
            return kernel_handles_.add_object(obj);

        case kernel::owner_type::thread: {
            h = crr_thread()->thread_handles.add_object(obj);
            break;
        }

        case kernel::owner_type::process: {
            h = crr_process()->process_handles.add_object(obj);
            break;
        }

        default:
            return kernel::INVALID_HANDLE;
        }

        if (h != kernel::INVALID_HANDLE) {
            obj->open_to(crr_process());
        }

        return h;
    }

    kernel::handle kernel_system::open_handle(kernel_obj_ptr obj, kernel::owner_type owner) {
        return open_handle_with_thread(crr_thread(), obj, owner);
    }

    kernel::handle kernel_system::open_handle_with_thread(kernel::thread *thr, kernel_obj_ptr obj, kernel::owner_type owner) {
        kernel::handle h = kernel::INVALID_HANDLE;

        switch (owner) {
        case kernel::owner_type::kernel:
            return kernel_handles_.add_object(obj);

        case kernel::owner_type::thread: {
            h = thr->thread_handles.add_object(obj);
            break;
        }

        case kernel::owner_type::process: {
            h = thr->owning_process()->process_handles.add_object(obj);
            break;
        }

        default:
            break;
        }

        if (h != kernel::INVALID_HANDLE) {
            obj->open_to(thr->owning_process());
        }

        return h;
    }

    kernel::uid kernel_system::next_uid() const {
        ++uid_counter_;
        return uid_counter_.load();
    }

    void kernel_system::setup_new_process(process_ptr pr) {
        // TODO(pent0): Hope i can enable this server again, it's currently buggy
        // std::unique_ptr<service::server> ps_srv = std::make_unique<eka2l1::posix_server>(sys, pr);
        // add_custom_server(ps_srv);
    }

    codeseg_ptr kernel_system::pull_codeseg_by_ep(const address ep) {
        auto res = std::find_if(codesegs_.begin(), codesegs_.end(), [=](const auto &cs) -> bool {
            return reinterpret_cast<codeseg_ptr>(cs.get())->get_entry_point(nullptr) == ep;
        });

        if (res == codesegs_.end()) {
            return nullptr;
        }

        return reinterpret_cast<codeseg_ptr>(res->get());
    }

    codeseg_ptr kernel_system::pull_codeseg_by_uids(const kernel::uid uid0, const kernel::uid uid1,
        const kernel::uid uid2) {
        auto res = std::find_if(codesegs_.begin(), codesegs_.end(), [=](const auto &cs) -> bool {
            return reinterpret_cast<codeseg_ptr>(cs.get())->get_uids() == std::make_tuple(uid0, uid1, uid2);
        });

        if (res == codesegs_.end()) {
            return nullptr;
        }

        return reinterpret_cast<codeseg_ptr>(res->get());
    }

    std::optional<find_handle> kernel_system::find_object(const std::string &name, int start, kernel::object_type type, const bool use_full_name) {
        find_handle handle_find_info;
        RE2 filter(common::wildcard_to_regex_string(name, false));
        start = (start & FIND_HANDLE_IDX_MASK) + 1;

        // NOTE: See about the starting index of find handle info in the struct's document!
        switch (type) {
#define OBJECT_SEARCH(obj_type, obj_map)                                                           \
    case kernel::object_type::obj_type: {                                                          \
        auto res = std::find_if(obj_map.begin() + start - 1, obj_map.end(), [&](const auto &rhs) { \
            std::string to_compare = "";                                                           \
            if (use_full_name) {                                                                   \
                rhs->full_name(to_compare);                                                        \
            } else {                                                                               \
                to_compare = rhs->name();                                                          \
            }                                                                                      \
            return RE2::FullMatch(to_compare, filter);                                           \
        });                                                                                        \
        if (res == obj_map.end())                                                                  \
            return std::nullopt;                                                                   \
        handle_find_info.index = ((static_cast<std::uint32_t>(std::distance(obj_map.begin(),       \
                                       res))                                                       \
                                      + 1)                                                         \
                                     & FIND_HANDLE_IDX_MASK)                                       \
            | (static_cast<std::uint32_t>(type) << FIND_HANDLE_OBJ_TYPE_SHIFT);                    \
        handle_find_info.object_id = (*res)->unique_id();                                          \
        handle_find_info.obj = reinterpret_cast<kernel_obj_ptr>(res->get());                       \
        return handle_find_info;                                                                   \
    }

            OBJECT_SEARCH(mutex, mutexes_)
            OBJECT_SEARCH(sema, semas_)
            OBJECT_SEARCH(condvar, condvars_)
            OBJECT_SEARCH(chunk, chunks_)
            OBJECT_SEARCH(thread, threads_)
            OBJECT_SEARCH(process, processes_)
            OBJECT_SEARCH(change_notifier, change_notifiers_)
            OBJECT_SEARCH(library, libraries_)
            OBJECT_SEARCH(codeseg, codesegs_)
            OBJECT_SEARCH(server, servers_)
            OBJECT_SEARCH(prop, props_)
            OBJECT_SEARCH(prop_ref, prop_refs_)
            OBJECT_SEARCH(session, sessions_)
            OBJECT_SEARCH(timer, timers_)
            OBJECT_SEARCH(msg_queue, message_queues_)
            OBJECT_SEARCH(logical_device, logical_devices_)
            OBJECT_SEARCH(logical_channel, logical_channels_)
            OBJECT_SEARCH(undertaker, undertakers_)

#undef OBJECT_SEARCH

        default:
            break;
        }

        return std::nullopt;
    }

    kernel_obj_ptr kernel_system::get_object_from_find_handle(const std::uint32_t find_handle) {
        const std::uint32_t index = (find_handle & FIND_HANDLE_IDX_MASK) - 1;
        const kernel::object_type objtype = static_cast<kernel::object_type>(find_handle >> FIND_HANDLE_OBJ_TYPE_SHIFT);

        switch (objtype) {
#define GET_OBJECT(typename, container)   \
    case kernel::object_type::typename: { \
        if (index >= container.size())    \
            return nullptr;               \
        return container[index].get();    \
    }
            GET_OBJECT(mutex, mutexes_)
            GET_OBJECT(sema, semas_)
            GET_OBJECT(condvar, condvars_)
            GET_OBJECT(chunk, chunks_)
            GET_OBJECT(thread, threads_)
            GET_OBJECT(process, processes_)
            GET_OBJECT(change_notifier, change_notifiers_)
            GET_OBJECT(library, libraries_)
            GET_OBJECT(codeseg, codesegs_)
            GET_OBJECT(server, servers_)
            GET_OBJECT(prop, props_)
            GET_OBJECT(prop_ref, prop_refs_)
            GET_OBJECT(session, sessions_)
            GET_OBJECT(timer, timers_)
            GET_OBJECT(msg_queue, message_queues_)

        default:
            break;

#undef GET_OBJECT
        }

        return nullptr;
    }

    bool kernel_system::should_terminate() {
        return thr_sch_->should_terminate();
    }

    bool kernel_system::map_rom(const mem::vm_address addr, const host_path &path) {
        const std::size_t rom_size = common::file_size(eka2l1::host_path{path});

        // The multiple model needs padding before an unaligned ROM base.
        mem::vm_address chunk_base = addr;
        std::size_t rebase_offset = 0;

        if (mem_->get_model_type() == mem::mem_model_type::multiple) {
            chunk_base = addr & ~mem_->get_control()->chunk_mask_;
            rebase_offset = addr - chunk_base;
        }

        if (rebase_offset == 0) {
            rom_map_ = common::map_file(path, prot_read_write, 0, true);
            rom_map_size_ = 0;

            if (!rom_map_) {
                return false;
            }
        } else {
            LOG_INFO(KERNEL, "ROM base 0x{:X} is not chunk-aligned, mapping the ROM at offset 0x{:X} of a chunk at 0x{:X}",
                addr, rebase_offset, chunk_base);

            rom_map_size_ = rebase_offset + rom_size;
            rom_map_ = common::map_memory(rom_map_size_);

            if (!rom_map_) {
                return false;
            }

            // The 5500 reads the zero-filled section prefix during boot.
            if (!common::commit(rom_map_, rom_map_size_, prot_read_write)) {
                unmap_rom();
                return false;
            }

            void *rom_file_map = common::map_file(path, prot_read, 0, true);

            if (!rom_file_map) {
                unmap_rom();
                return false;
            }

            std::memcpy(reinterpret_cast<std::uint8_t *>(rom_map_) + rebase_offset, rom_file_map, rom_size);
            common::unmap_file(rom_file_map);
        }

        LOG_TRACE(KERNEL, "Rom mapped to address: 0x{:x}", reinterpret_cast<std::uint64_t>(rom_map_));

        const std::size_t chunk_size = rebase_offset + rom_size;

        // Don't care about the result as long as it's not null.
        kernel::chunk *rom_chunk = create<kernel::chunk>(mem_, nullptr, "ROM", 0,
            static_cast<address>(chunk_size), chunk_size, prot_read_write_exec, kernel::chunk_type::normal,
            kernel::chunk_access::rom, kernel::chunk_attrib::none, 0x00, false, chunk_base, rom_map_);

        if (!rom_chunk) {
            LOG_ERROR(KERNEL, "Can't create ROM chunk!");

            unmap_rom();
            return false;
        }

        return true;
    }

    void kernel_system::unmap_rom() {
        if (rom_map_) {
            if (rom_map_size_) {
                common::unmap_memory(rom_map_, rom_map_size_);
            } else {
                common::unmap_file(rom_map_);
            }
        }

        rom_map_ = nullptr;
        rom_map_size_ = 0;
    }

    void kernel_system::stop_cores_idling() {
        if (should_core_idle_when_inactive()) {
            thr_sch_->stop_idling();
        }
    }

    bool kernel_system::should_core_idle_when_inactive() {
        return conf_->cpu_load_save;
    }

    void kernel_system::set_current_language(const language new_lang) {
        lang_ = new_lang;
    }

    address kernel_system::get_global_dll_space(const address handle, std::uint8_t **data_ptr, std::uint32_t *size_of_data) {
        if (!dll_global_data_chunk_) {
            return 0;
        }

        auto find_result = dll_global_data_offset_.find(handle);
        if (find_result == dll_global_data_offset_.end()) {
            return 0;
        }

        if (data_ptr) {
            *data_ptr = reinterpret_cast<std::uint8_t *>(dll_global_data_chunk_->host_base()) + static_cast<std::uint32_t>(find_result->second);
        }

        if (size_of_data) {
            *size_of_data = static_cast<std::uint32_t>(find_result->second >> 32);
        }

        return static_cast<std::uint32_t>(find_result->second) + dll_global_data_chunk_->base(nullptr).ptr_address();
    }

    bool kernel_system::allocate_global_dll_space(const address handle, const std::uint32_t size,
        address &data_ptr_guest, std::uint8_t **data_ptr_host) {
        static constexpr std::uint32_t GLOBAL_DLL_DATA_CHUNK_SIZE = 0x100000;

        if (!dll_global_data_chunk_) {
            dll_global_data_chunk_ = create<kernel::chunk>(mem_, nullptr, "EKA1_DllGlobalDataChunk",
                0, GLOBAL_DLL_DATA_CHUNK_SIZE, static_cast<std::size_t>(GLOBAL_DLL_DATA_CHUNK_SIZE), prot_read_write,
                kernel::chunk_type::normal, kernel::chunk_access::global, kernel::chunk_attrib::none, 0);
        }

        auto find_result = dll_global_data_offset_.find(handle);
        if (find_result != dll_global_data_offset_.end()) {
            return false;
        }

        if (dll_global_data_last_offset_ + size > GLOBAL_DLL_DATA_CHUNK_SIZE) {
            return false;
        }

        dll_global_data_offset_.emplace(handle, (static_cast<std::uint64_t>(size) << 32) | dll_global_data_last_offset_);
        data_ptr_guest = dll_global_data_chunk_->base(nullptr).ptr_address() + dll_global_data_last_offset_;

        if (data_ptr_host) {
            *data_ptr_host = reinterpret_cast<std::uint8_t *>(dll_global_data_chunk_->host_base()) + dll_global_data_last_offset_;
        }

        dll_global_data_last_offset_ += size;
        return true;
    }

    bool kernel_system::handle_guomen_process_run(kernel::process *guomen_process) {
        for (auto func: guomen_process_run_callback_funcs_) {
            if (func(guomen_process)) {
                return true;
            }
        }

        return false;
    }
    
    bool kernel_system::should_panic_be_blocked(kernel::thread *thr, const std::string &category, const std::int32_t code) {
        if (!thr || !thr->owning_process()) {
            return false;
        }

        return panic_blacklist_.should_be_blocked(thr->owning_process()->raw_name(), thr->name(), category, code);
    }

    address kernel_system::get_exception_handler_guard() {
        if (!custom_code_chunk) {
            setup_custom_code();
        }

        return custom_code_chunk->base(nullptr).ptr_address() + exception_handler_guard_;
    }

    struct kernel_info {
        std::uint32_t total_chunks{ 0 };
        std::uint32_t total_mutex{ 0 };
        std::uint32_t total_semaphore{ 0 };
        std::uint32_t total_thread{ 0 };
        std::uint32_t total_timer{ 0 };
        std::uint32_t total_prop{ 0 };
        std::uint32_t total_process{ 0 };

        kernel_info() {}
    };

    void kernel_system::do_state(common::chunkyseri &seri) {
        auto s = seri.section("Kernel", 1);

        if (!s) {
            return;
        }
    }

    std::uint64_t kernel_system::universal_time() {
        const std::uint64_t raw = base_time_ + timing_->microseconds();

        // On EKA1 the kernel only refreshes the system clock from the 64Hz tick
        // interrupt, so User::UTCTime() and TTime::HomeTime() advance in whole tick
        // periods. Code written for that granularity assumes two reads inside one
        // tick return the same value: N-Gage Call of Duty computes
        // frames * 100000 / (elapsed_us / 1000) during view startup, guards only on
        // elapsed_us != 0, and divides by zero for any elapsed_us under a
        // millisecond. EKA2L1 otherwise sources a continuous microsecond clock.
        // EKA2 backs the clock with the fast counter and really is fine grained, so
        // it is left alone.
        if (is_eka1()) {
            const std::uint64_t tick_us = common::microsecs_per_sec / epoc::TICK_TIMER_HZ;
            return raw / tick_us * tick_us;
        }

        return raw;
    }

    std::uint64_t kernel_system::home_time() {
        return universal_time() + utc_offset_ * common::microsecs_per_sec;
    }

    std::int32_t kernel_system::utc_offset() {
        return utc_offset_;
    }

    void kernel_system::set_base_time(std::uint64_t time) {
        base_time_ = time;
    }

    std::uint32_t kernel_system::inactivity_time() {
        if (!inactivity_starts_) {
            inactivity_starts_ = timing_->microseconds();
        }

        return static_cast<std::uint32_t>((timing_->microseconds() - inactivity_starts_) / common::microsecs_per_sec);
    }

    void kernel_system::reset_inactivity_time() {
        inactivity_starts_ = timing_->microseconds();
    }
}
