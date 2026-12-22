/*
 * Copyright (c) 2019 EKA2L1 Team.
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

#include <common/algorithm.h>
#include <common/log.h>
#include <kernel/codeseg.h>
#include <kernel/kernel.h>
#include <loader/common.h>
#include <xxHash/xxhash.h>
#include <utils/consts.h>

#include <algorithm>
#include <unordered_set>

namespace eka2l1::kernel {
    static bool is_fixed_process_data(kernel_system *kern, const address data_base) {
        return !kern->is_eka1() && (kern->get_epoc_version() < epocver::epoc95) && (data_base >= mem::shared_data) && (data_base < mem::ram_code_addr);
    }

    codeseg::codeseg(kernel_system *kern, const std::string &name, codeseg_create_info &info)
        : kernel_obj(kern, name, nullptr, kernel::access_type::global_access)
        , patched_(false)
        , code_chunk_shared(nullptr)
        , hash_(0)
        , hash_inited_(false) {
        obj_type = kernel::object_type::codeseg;

        std::copy(info.uids, info.uids + 3, uids);
        code_base = info.code_base;
        data_base = info.data_base;

        code_size = info.code_size;
        data_size = info.data_size;
        bss_size = info.bss_size;
        text_size = info.text_size;

        exception_descriptor = info.exception_descriptor;

        sinfo = std::move(info.sinfo);

        ep = info.entry_point;

        export_table = std::move(info.export_table);
        full_path = std::move(info.full_path);

        code_addr = info.code_load_addr;
        data_addr = info.data_load_addr;

        if (info.data_size) {
            constant_data = std::make_unique<std::uint8_t[]>(info.data_size);
            std::copy(info.constant_data, info.constant_data + info.data_size, constant_data.get());
        }

        if (code_addr == 0) {
            code_data = std::make_unique<std::uint8_t[]>(info.code_size);
            std::copy(info.code_data, info.code_data + info.code_size, code_data.get());
        }

        relocation_list = info.relocation_list;
    }

    int codeseg::destroy() {
        if (code_chunk_shared) {
            kern->destroy(code_chunk_shared);
        }

        clear_dependencies();

        return 0;
    }

    void codeseg::clear_dependencies() {
        auto released = std::move(dependencies);
        dependencies.clear();
        for (auto &dep : released) {
            dep.dep_->decrease_access_count();
        }
    }

    int codeseg::decrease_access_count() {
        // The loader owns pending segments until dependency resolution finishes.
        if (loading_) {
            --access_count;
            return 0;
        }
        return kernel_obj::decrease_access_count();
    }

    // Shared code keeps the import addresses patched for the first process, so every
    // codeseg it reaches must also be shared. The walk ignores mark, which attach() reuses.
    bool codeseg::eligible_for_codeseg_reuse() {
        memory_system *mem = kern->get_memory_system();

        std::vector<codeseg *> pending{ this };
        std::unordered_set<codeseg *> visited{ this };

        while (!pending.empty()) {
            codeseg *seg = pending.back();
            pending.pop_back();

            const auto data_size_align = common::align(seg->data_size + seg->bss_size, mem->get_page_size());
            if ((data_size_align != 0) && !seg->is_rom()) {
                return false;
            }

            for (auto &dep : seg->dependencies) {
                if (visited.insert(dep.dep_).second) {
                    pending.push_back(dep.dep_);
                }
            }
        }

        return true;
    }

    void codeseg::apply_relocations(std::uint8_t *code_base_ptr, std::uint8_t *data_base_ptr,
        const address code_run_addr, const address data_run_addr, const bool data_only) {
        const std::uint32_t code_delta = code_run_addr - code_base;
        const std::uint32_t data_delta = data_run_addr - data_base;

        for (const std::uint64_t relocate_info : relocation_list) {
            const loader::relocation_type rel_type = static_cast<loader::relocation_type>((relocate_info >> 32) & 0xFFFF);
            const loader::relocate_section sect_type = static_cast<loader::relocate_section>((relocate_info >> 48) & 0xFFFF);

            if (data_only && (sect_type != loader::relocate_section_data)) {
                continue;
            }

            const std::uint32_t offset_to_relocate = static_cast<std::uint32_t>(relocate_info);
            std::uint8_t *base_ptr = nullptr;

            switch (sect_type) {
            case loader::relocate_section_text:
                base_ptr = code_base_ptr;
                break;

            case loader::relocate_section_data:
                base_ptr = data_base_ptr;
                break;

            default:
                continue;
            }

            address the_delta = 0;
            switch (rel_type) {
            case loader::relocation_type::data:
                the_delta = data_delta;
                break;

            case loader::relocation_type::text:
                the_delta = code_delta;
                break;

            case loader::relocation_type::inferred: {
                const std::uint32_t val = *reinterpret_cast<std::uint32_t *>(&base_ptr[offset_to_relocate]);

                // Same rule as the Symbian loader: text only if inside [code_base, code_base + code_size),
                // anything else is data. The data section often starts right at code_base + code_size.
                the_delta = ((val - code_base) < code_size) ? code_delta : data_delta;

                break;
            }

            case loader::relocation_type::reserved:
                continue;

            default:
                LOG_ERROR(KERNEL, "Unknown code relocation type {}", static_cast<std::uint32_t>(rel_type));
                break;
            }

            std::uint32_t *to_relocate_ptr = reinterpret_cast<std::uint32_t *>(&base_ptr[offset_to_relocate]);
            *to_relocate_ptr += the_delta;
        }
    }

    bool codeseg::attach(kernel::process *new_foe, const bool forcefully) {
        kern->code_layout_changed();
        if (!new_foe && !forcefully) {
            return false;
        }

        if (!forcefully) {
            auto att = common::find_and_ret_if(attaches, [=](const std::unique_ptr<attached_info> &info) {
                return info->attached_process == new_foe;
            });

            if (att) {
                if (!mark) {
                    if (att->get()->use_count == 0) {
                        // Clear setting flag from previous use
                        att->get()->flags = 0;

                        if (!att->get()->garbage_link.alone()) {
                            kern->get_codedump_collector().remove(*(att->get()));
                        }
                        
                        if (!att->get()->closing_lib_link.alone()) {
                            att->get()->closing_lib_link.deque();
                        }

                        // Redo data and bss if it exists
                        std::uint32_t add_offset = 0;
                        if ((data_addr != 0) && !((data_base >= mem::local_data) && (data_base <= (kern->is_eka1() ? mem::shared_data_eka1 : mem::dll_static_data)))) {
                            add_offset = data_base - att->get()->data_chunk->base(new_foe).ptr_address();
                        }

                        if (bss_size != 0) {
                            std::uint8_t *bss_base = reinterpret_cast<std::uint8_t *>(att->get()->data_chunk->host_base()) + add_offset + data_size;
                            std::fill(bss_base, bss_base + bss_size, 0); // .bss
                        }

                        if (data_size != 0) {
                            std::uint8_t *data_base_ptr = reinterpret_cast<std::uint8_t *>(att->get()->data_chunk->host_base()) + add_offset;
                            std::copy(constant_data.get(), constant_data.get() + data_size, data_base_ptr); // .data

                            // The saved image contains link-time addresses. Restoring it
                            // after a detach must repeat data relocations just like the
                            // initial attachment, while leaving the retained code alone.
                            const address data_run_addr = att->get()->data_chunk->base(new_foe).ptr_address() + add_offset;
                            apply_relocations(nullptr, data_base_ptr, get_code_run_addr(new_foe), data_run_addr, true);
                        }
                    }

                    att->get()->use_count++;
                    mark = true;

                    for (auto &dep : dependencies) {
                        dep.dep_->attach(new_foe, forcefully);
                    }
                }

                return false;
            }
        }

        // Allocate new data chunk for this!
        memory_system *mem = kern->get_memory_system();
        const auto data_size_align = common::align(data_size + bss_size, mem->get_page_size());
        const auto code_size_align = common::align(code_size, mem->get_page_size());

        chunk_ptr code_chunk = nullptr;
        chunk_ptr dt_chunk = nullptr;

        address the_addr_of_code_run = 0;
        address the_addr_of_data_run = 0;

        std::uint8_t *code_base_ptr = nullptr;
        std::uint8_t *data_base_ptr = nullptr;

        bool code_chunk_for_reuse = eligible_for_codeseg_reuse();
        bool need_patch_and_reloc = true;

        unmark();
        increase_access_count();

        if (code_addr == 0) {
            // EKA1 try to reuse code segment...
            if (code_chunk_shared) {
                code_chunk = code_chunk_shared;
                need_patch_and_reloc = false;

                code_chunk->open_to(new_foe);
                the_addr_of_code_run = code_chunk->base(new_foe).ptr_address();
            } else {
                code_chunk = kern->create<kernel::chunk>(mem, code_chunk_for_reuse ? nullptr : new_foe, "", 0, code_size_align, code_size_align, prot_read_write_exec, kernel::chunk_type::normal,
                    kernel::chunk_access::code, kernel::chunk_attrib::none);

                if (!code_chunk_for_reuse) {    
                    code_chunk->open_to(new_foe);
                }

                the_addr_of_code_run = code_chunk->base(new_foe).ptr_address();

                // Copy data
                code_base_ptr = reinterpret_cast<std::uint8_t *>(code_chunk->host_base());
                std::copy(code_data.get(), code_data.get() + code_size, code_base_ptr); // .code

                if (code_chunk_for_reuse) {
                    code_chunk_shared = code_chunk;
                }
            }
        } else {
            the_addr_of_code_run = code_addr;
            code_base_ptr = reinterpret_cast<std::uint8_t *>(kern->get_memory_system()->get_real_pointer(code_addr));
        }

        if (data_size_align != 0) {
            std::uint32_t add_offset = 0;

            if (!data_addr) {
                dt_chunk = kern->create<kernel::chunk>(mem, new_foe, "", 0, data_size_align, data_size_align,
                    prot_read_write, kernel::chunk_type::normal, kernel::chunk_access::local, kernel::chunk_attrib::anonymous);
            } else {
                kernel::chunk_access acc = kernel::chunk_access::dll_static_data;

                // TODO: Remove this specific stuff
                if ((data_base >= mem::local_data) && (data_base <= (kern->is_eka1() ? mem::shared_data_eka1 : mem::dll_static_data))) {
                    acc = kernel::chunk_access::local;

                    dt_chunk = kern->create<kernel::chunk>(mem, new_foe, "", 0, data_size_align, data_size_align,
                        prot_read_write, kernel::chunk_type::normal, acc, kernel::chunk_attrib::anonymous,
                        0x00, false, data_base, nullptr);
                } else if (is_fixed_process_data(kern, data_base)) {
                    // The moving model links the data of a fixed ROM process into the kernel section, mapped in every process.
                    dt_chunk = kern->create<kernel::chunk>(mem, new_foe, "", 0, data_size_align, data_size_align,
                        prot_read_write, kernel::chunk_type::normal, kernel::chunk_access::global, kernel::chunk_attrib::anonymous,
                        0x00, false, data_base, nullptr);
                } else {
                    dt_chunk = new_foe->get_rom_bss_chunk(data_base);
                    if (!dt_chunk) {
                        return false;
                    }

                    add_offset = data_base - dt_chunk->base(new_foe).ptr_address();

                    if (!dt_chunk->commit(add_offset, data_size_align)) {
                        LOG_WARN(KERNEL, "Unable to alloc BSS data from process {} for codeseg {}", new_foe->name(), name());
                    }
                }
            }

            if (!dt_chunk) {
                return false;
            }

            data_base_ptr = reinterpret_cast<std::uint8_t *>(dt_chunk->host_base()) + add_offset;
            the_addr_of_data_run = dt_chunk->base(new_foe).ptr_address() + add_offset;

            // Confirmed that if data is in ROM, only BSS is reserved
            std::copy(constant_data.get(), constant_data.get() + data_size, data_base_ptr); // .data

            const std::uint32_t bss_off = data_size;
            std::fill(data_base_ptr + bss_off, data_base_ptr + bss_off + bss_size, 0); // .bss
        } else {
            the_addr_of_data_run = data_addr;
            data_base_ptr = reinterpret_cast<std::uint8_t *>(kern->get_memory_system()->get_real_pointer(data_addr));
        }

        LOG_INFO(KERNEL, "{} (UID3=0x{:X}) runtime code: 0x{:x}", name(), uids[2], the_addr_of_code_run);
        LOG_INFO(KERNEL, "{} (UID3=0x{:X}) runtime data: 0x{:x}", name(), uids[2], the_addr_of_data_run);

        if (attaches.empty()) {
            if (!garbage_link.alone()) {
                // Drops the collector's reference on this deceased codeseg. Safe only
                // because we already hold our own (increase_access_count() above).
                kern->get_codedump_collector().remove(this);
            }
        }

        attaches.emplace_back(std::make_unique<attached_info>(this, new_foe, dt_chunk, code_chunk));

        // Attach all of its dependencies
        for (auto &dependency : dependencies) {
            dependency.dep_->attach(new_foe);

            // Patch what imports we need
            if (need_patch_and_reloc) {
                if ((code_addr && forcefully) || !code_addr) {
                    for (const std::uint64_t import : dependency.import_info_) {
                        const std::uint16_t ord = (import & 0xFFFF);
                        const std::uint16_t adj = (import >> 16) & 0xFFFF;
                        const std::uint32_t offset_to_apply = (import >> 32) & 0xFFFFFFFF;

                        const address addr = dependency.dep_->lookup(new_foe, ord);
                        if (!addr) {
                            // The import is left pointing at address zero, so the first call
                            // through it runs off into unmapped memory. Name the importer and
                            // where the veneer lives: that is what makes such a fault, which
                            // surfaces far away as a wild PC, traceable back to here.
                            LOG_ERROR(KERNEL, "Invalid ordinal {} (of {}), requested from {} by {}, patched at code+0x{:X}",
                                ord, dependency.dep_->get_export_table_raw().size(), dependency.dep_->name(),
                                name(), offset_to_apply);
                        }

                        *reinterpret_cast<std::uint32_t *>(&code_base_ptr[offset_to_apply]) = addr + adj;
                    }
                }
            }
        }

        if (need_patch_and_reloc && !relocation_list.empty()) {
            apply_relocations(code_base_ptr, data_base_ptr, the_addr_of_code_run, the_addr_of_data_run, false);
        }

        if (new_foe)
            new_foe->codeseg_list.push(&attaches.back()->process_link);

        kern->run_codeseg_loaded_callback(obj_name, new_foe, this);

        return true;
    }

    void codeseg::free_attached_data(attached_info &info) {
        auto ite = std::find_if(attaches.begin(), attaches.end(), [&](const std::unique_ptr<attached_info> &ptr) {
            return ptr.get() == &info;
        });

        if (ite == attaches.end()) {
            LOG_ERROR(KERNEL, "Unable to locate the attached info in the attach list!");
            return;
        }

        if (info.data_chunk) {
            if (info.data_chunk->position_access() != kernel::chunk_access::dll_static_data) {
                kern->destroy(info.data_chunk);
            } else {
                memory_system *mem = kern->get_memory_system();

                const std::uint32_t offset = data_base - info.data_chunk->base(info.attached_process).ptr_address();
                const auto data_size_align = common::align(data_size + bss_size, mem->get_page_size());

                info.data_chunk->decommit(offset, data_size_align);
            }
        }

        if (!code_chunk_shared && info.code_chunk) {
            kern->destroy(info.code_chunk);
        }

        // An earlier non-fatal detach may have parked this attach info in the
        // codedump collector; erasing it below while its garbage link is still
        // enqueued leaves the collector walking freed memory on its next clean.
        kern->get_codedump_collector().remove(info);

        info.closing_lib_link.deque();
        info.process_link.deque();

        attaches.erase(ite);

        if (attaches.empty()) {
            // No muda, add to collector for potential reuse
            kern->get_codedump_collector().add(this);
        }

        decrease_access_count();
    }

    bool codeseg::detach(kernel::process *de_foe, const bool process_dead) {
        kern->code_layout_changed();
        if (mark) {
            return true;
        }

        auto attach_info_ptr = common::find_and_ret_if(attaches, [=](const std::unique_ptr<attached_info> &info) {
            return info->attached_process == de_foe;
        });

        if (attach_info_ptr == nullptr) {
            return false;
        }

        attached_info *attach_info = attach_info_ptr->get();

        // Free the chunk data
        if (!kern->wipeout_in_progress()) {
            if (process_dead) {
                free_attached_data(*attach_info);
            } else {    
                kern->get_codedump_collector().add(*attach_info);
            }
        }

        return true;
    }

    void codeseg::dump_collected(attached_info *info) {
        free_attached_data(*info);
    }

    bool codeseg::attached_report(kernel::process *foe) {
        auto attach_info_ptr = common::find_and_ret_if(attaches, [=](const std::unique_ptr<attached_info> &info) {
            return info->attached_process == foe;
        });

        if (!attach_info_ptr) {
            return false;
        }

        attached_info *attach_info = attach_info_ptr->get();

        if (attach_info->state == codeseg_state_attached) {
            return true;
        }

        attach_info->state = codeseg_state_attached;
        for (auto &dep : dependencies) {
            if (!dep.dep_->attached_report(foe)) {
                return false;
            }
        }

        return true;
    }

    bool codeseg::detaching_report(kernel::process *foe) {
        auto attach_info_ptr = common::find_and_ret_if(attaches, [=](const std::unique_ptr<attached_info> &info) {
            return info->attached_process == foe;
        });

        if (!attach_info_ptr) {
            return false;
        }

        attached_info *attach_info = attach_info_ptr->get();

        if (attach_info->state == codeseg_state_detatching) {
            return true;
        }

        attach_info->state = codeseg_state_detatching;
        for (auto &dep : dependencies) {
            if (!dep.dep_->detaching_report(foe)) {
                return false;
            }
        }

        return true;
    }

    void codeseg::deref(kernel::thread *foe_thr) {
        if (!foe_thr) {
            return;
        }

        auto attach_info_ptr = common::find_and_ret_if(attaches, [=](const std::unique_ptr<attached_info> &info) {
            return info->attached_process == foe_thr->owning_process();
        });

        if (!attach_info_ptr) {
            return;
        }

        attached_info *attach_info = attach_info_ptr->get();

        if (!mark) {
            mark = true;

            attach_info->use_count--;

            if (attach_info->use_count == 0) {
                if (!kern->wipeout_in_progress()) {
                    foe_thr->closing_libs.push(&attach_info->closing_lib_link);
                }

                for (std::size_t i = 0; i < dependencies.size(); i++) {
                    dependencies[i].dep_->deref(foe_thr);
                }
            }
        }
    }

    kernel::process *codeseg::fixed_data_owner() {
        if (attaches.empty() || !is_rom() || !(data_size || bss_size) || !is_fixed_process_data(kern, data_base)) {
            return nullptr;
        }

        return attaches.front()->attached_process;
    }

    codeseg_state codeseg::state_with(kernel::process *foe) {
        auto attach_info = common::find_and_ret_if(attaches, [=](const std::unique_ptr<attached_info> &info) {
            return info->attached_process == foe;
        });

        // if nothing in attach info, or it's in garbage link list, return as detached
        if (!attach_info || !attach_info->get()->garbage_link.alone()) {
            return codeseg_state_detached;
        }

        return attach_info->get()->state;
    }

    address codeseg::get_code_run_addr(kernel::process *pr, std::uint8_t **base) {
        if (code_addr != 0) {
            if (base) {
                *base = reinterpret_cast<std::uint8_t *>(kern->get_memory_system()->get_real_pointer(code_addr));
            }

            return code_addr;
        }

        // Find our stuffs
        auto attach_info_ptr = common::find_and_ret_if(attaches, [=](const std::unique_ptr<attached_info> &info) {
            return info->attached_process == pr;
        });

        if (attach_info_ptr == nullptr) {
            return 0;
        }

        attached_info *attach_info = attach_info_ptr->get();

        if (base) {
            *base = reinterpret_cast<std::uint8_t *>(attach_info->code_chunk->host_base());
        }

        return attach_info->code_chunk->base(pr).ptr_address();
    }

    address codeseg::get_data_run_addr(kernel::process *pr, std::uint8_t **base) {
        if ((data_size == 0) && (bss_size == 0)) {
            return 0;
        }

        if (data_addr != 0) {
            // Intentional, in this case it's ROM
            if (base) {
                *base = reinterpret_cast<std::uint8_t *>(kern->get_memory_system()->get_real_pointer(data_base));
            }

            return data_base;
        }

        // Find our stuffs
        auto attach_info_ptr = common::find_and_ret_if(attaches, [=](const std::unique_ptr<attached_info> &info) {
            return info->attached_process == pr;
        });

        if ((attach_info_ptr == nullptr) || (!attach_info_ptr->get()->data_chunk)) {
            return 0;
        }

        attached_info *attach_info = attach_info_ptr->get();

        if (base) {
            *base = reinterpret_cast<std::uint8_t *>(attach_info->data_chunk->host_base());
        }

        return attach_info->data_chunk->base(pr).ptr_address();
    }

    std::uint32_t codeseg::get_exception_descriptor(kernel::process *pr) {
        if (code_addr != 0) {
            return exception_descriptor;
        }

        // Find our stuffs
        auto attach_info_ptr = common::find_and_ret_if(attaches, [=](const std::unique_ptr<attached_info> &info) {
            return info->attached_process == pr;
        });

        if (attach_info_ptr == nullptr) {
            return 0;
        }

        attached_info *attach_info = attach_info_ptr->get();
        return attach_info->code_chunk->base(pr).ptr_address() + exception_descriptor;
    }

    address codeseg::get_entry_point(kernel::process *pr) {
        if ((code_addr != 0) || patched_) {
            return ep;
        }

        // Find our stuffs
        auto attach_info = common::find_and_ret_if(attaches, [=](const std::unique_ptr<attached_info> &info) {
            return info->attached_process == pr;
        });

        if (attach_info == nullptr) {
            return 0;
        }

        return attach_info->get()->code_chunk->base(pr).ptr_address() + ep;
    }

    address codeseg::lookup_no_relocate(const std::uint32_t ord) {
        if (ord > export_table.size() || ord == 0) {
            return 0;
        }

        return export_table[ord - 1];
    }

    address codeseg::lookup(kernel::process *pr, const std::uint32_t ord) {
        const address lookup_res = lookup_no_relocate(ord);

        if (code_addr != 0 || !lookup_res || ((ord <= absolute_exports_.size()) && absolute_exports_[ord - 1])) {
            return lookup_res;
        }

        auto attach_info = common::find_and_ret_if(attaches, [=](const std::unique_ptr<attached_info> &info) {
            return info->attached_process == pr;
        });

        if (attach_info == nullptr) {
            return 0;
        }

        if ((lookup_res >= data_base) && (lookup_res < data_base + data_size + bss_size)) {
            if (attach_info->get()->data_chunk) {
                return attach_info->get()->data_chunk->base(pr).ptr_address() + lookup_res - data_base;
            } else {
                LOG_ERROR(KERNEL, "Export address is based on .data, but no data chunk is available!");
                return 0;
            }
        }

        return attach_info->get()->code_chunk->base(pr).ptr_address() + lookup_res - code_base;
    }

    void codeseg::snapshot_state(state_archive &ar) {
        kernel_obj::snapshot_state(ar);
        ar(mark, garbage_link);

        for (auto &info : attaches) {
            ar(info->use_count, info->state, info->closing_lib_link, info->process_link, info->garbage_link, info->flags);
        }
    }

    void codeseg::snapshot_shape(std::vector<std::uint64_t> &shape) const {
        for (const auto &info : attaches) {
            shape.push_back(reinterpret_cast<std::uintptr_t>(info.get()));
        }
    }

    void codeseg::queries_call_list(kernel::process *pr, std::vector<std::uint32_t> &call_list, const bool for_init, const bool include_entry) {
        // Add forced entry points
        call_list.insert(call_list.end(), premade_eps.begin(), premade_eps.end());

        // Iterate through dependency first
        for (auto &dependency : dependencies) {
            if (!dependency.dep_->mark) {
                dependency.dep_->mark = true;
                // An imported executable supplies exports, not a DLL entry point.
                dependency.dep_->queries_call_list(pr, call_list, for_init, dependency.dep_->uids[0] != epoc::EXECUTABLE_UID);
            }
        }

        // Add our last. Don't change order, this is how it supposed to be
        if (!ep_disabled_ && include_entry) {
            auto attach_info = common::find_and_ret_if(attaches, [=](const std::unique_ptr<attached_info> &info) {
                return info->attached_process == pr;
            });

            if (attach_info != nullptr) {
                bool can_push = false;
                if (for_init) {
                    if ((attach_info->get()->flags & attached_info::FLAG_EP_QUERIED) == 0) {
                        attach_info->get()->flags |= attached_info::FLAG_EP_QUERIED;
                        can_push = true;
                    }
                } else {
                    can_push = true;
                }

                if (can_push) {
                    if ((code_addr != 0) || patched_) {
                        call_list.push_back(ep);
                    } else {
                        call_list.push_back(attach_info->get()->code_chunk->base(pr).ptr_address() + ep);
                    }
                }
            }
        }
    }

    void codeseg::unmark() {
        mark = false;

        for (auto &dependency : dependencies) {
            if (dependency.dep_->mark) {
                dependency.dep_->mark = false;
                dependency.dep_->unmark();
            }
        }
    }

    bool codeseg::add_dependency(const codeseg_dependency_info &codeseg) {
        // Check if this codeseg is unique first (no duplicate)
        // We don't check the UID though (TODO)
        auto result = std::find_if(dependencies.begin(), dependencies.end(),
            [&](const codeseg_dependency_info &codeseg_ite) { return codeseg_ite.dep_->unique_id() == codeseg.dep_->unique_id(); });

        if (result == dependencies.end()) {
            codeseg.dep_->increase_access_count();
            dependencies.push_back(std::move(codeseg));
        } else {
            result->import_info_.insert(result->import_info_.end(), codeseg.import_info_.begin(),
                codeseg.import_info_.end());
        }

        return true;
    }

    std::vector<std::uint32_t> codeseg::get_export_table(kernel::process *pr) {
        if (code_addr != 0) {
            return export_table;
        }

        auto attach_info = common::find_and_ret_if(attaches, [=](const std::unique_ptr<attached_info> &info) {
            return info->attached_process == pr;
        });

        if (attach_info == nullptr) {
            return {};
        }

        std::vector<std::uint32_t> new_table = export_table;

        const std::uint32_t delta_code = attach_info->get()->code_chunk->base(pr).ptr_address() - code_base;
        std::uint32_t delta_data = 0;
        bool delta_data_calced = false;

        for (auto &entry : new_table) {
            if ((entry >= data_base) && (entry < data_base + data_size + bss_size)) {
                if (!delta_data_calced) {
                    if (attach_info->get()->data_chunk) {
                        delta_data = attach_info->get()->data_chunk->base(pr).ptr_address() - data_base;
                    } else {
                        LOG_ERROR(KERNEL, "Export address is based on .data, but no data chunk is available!");
                    }
                    delta_data_calced = true;
                }

                entry += delta_data;
            } else {
                entry += delta_code;
            }
        }

        return new_table;
    }

    void codeseg::set_export(const std::uint32_t ordinal, eka2l1::ptr<void> address) {
        if ((ordinal == 0) || (export_table.size() < ordinal)) {
            return;
        }

        export_table[ordinal - 1] = address.ptr_address();

        if (absolute_exports_.size() < export_table.size()) {
            absolute_exports_.resize(export_table.size(), false);
        }
        absolute_exports_[ordinal - 1] = true;
    }

    void codeseg::set_entry_point(eka2l1::ptr<void> address) {
        ep = address.ptr_address();
    }

    void codeseg::set_patched() {
        patched_ = true;
    }

    void codeseg::set_entry_point_disabled() {
        ep_disabled_ = true;
    }

    bool codeseg::add_premade_entry_point(const address addr) {
        if (std::find(premade_eps.begin(), premade_eps.end(), addr) == premade_eps.end()) {
            premade_eps.push_back(addr);
            return true;
        }

        return false;
    }

    address codeseg::relocate(kernel::process *pr, const address addr_on_base) {
        return addr_on_base - get_code_base() + get_code_run_addr(pr, nullptr);
    }

    std::vector<kernel::process*> codeseg::attached_processes() const {
        std::vector<kernel::process*> processes;
        for (std::size_t i = 0; i < attaches.size(); i++) {
            processes.push_back(attaches.at(i)->attached_process);
        }

        return processes;
    }

    void codeseg::calculate_hash() {
        XXH32_state_t *state = XXH32_createState();
        std::uint8_t *mapped_code = nullptr;
        if (is_rom()) {
            get_code_run_addr(nullptr, &mapped_code);
        }

        XXH32_reset(state, 0x5B001101);
        XXH32_update(state, is_rom() ? mapped_code : code_data.get(), code_size);

        hash_ = XXH32_digest(state);
        XXH32_freeState(state);
    }

    std::uint32_t codeseg::get_hash() {
        if (!hash_inited_) {
            calculate_hash();
            hash_inited_ = true;
        }

        return hash_;
    }
}
