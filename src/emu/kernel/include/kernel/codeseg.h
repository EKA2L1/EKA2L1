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

#pragma once
#include <common/path_types.h>

#include <common/linked.h>
#include <kernel/kernel_obj.h>
#include <mem/ptr.h>
#include <utils/sec.h>

#include <tuple>
#include <vector>

namespace eka2l1 {
    namespace kernel {
        class chunk;
        class process;
        class codeseg;
        class thread;
    }

    using codeseg_ptr = kernel::codeseg *;
    using chunk_ptr = kernel::chunk *;
}

namespace eka2l1::kernel {
    struct codeseg_dependency_info {
        codeseg_ptr dep_;

        // Bits 0 - 15:   Ordinal to fixup
        // Bits 16 - 31:  Adjustment
        // Bit  32 - 63:  Offset to apply fixup
        std::vector<std::uint64_t> import_info_;
    };

    inline std::uint64_t make_import_info(const std::uint32_t offset_to_apply, const std::uint16_t ord, const std::uint16_t adj = 0) {
        return (ord) | (adj << 16) | (static_cast<std::uint64_t>(offset_to_apply) << 32);
    }

    struct codeseg_create_info {
        guest_path full_path;

        std::uint32_t uids[3];
        std::uint32_t code_base = 0;
        std::uint32_t data_base = 0;

        std::uint32_t code_size = 0;
        std::uint32_t data_size = 0;
        std::uint32_t text_size = 0;
        std::uint32_t bss_size = 0;

        // Offset to exception descriptor
        std::uint32_t exception_descriptor = 0;

        address code_load_addr = 0;
        address data_load_addr = 0;

        // Offset from code address
        std::uint32_t entry_point = 0;

        std::vector<std::uint32_t> export_table;
        std::vector<std::uint64_t> relocation_list;

        epoc::security_info sinfo;

        std::uint8_t *constant_data;
        std::uint8_t *code_data;
    };

    enum codeseg_state {
        codeseg_state_none,
        codeseg_state_attaching,
        codeseg_state_attached,
        codeseg_state_detatching,
        codeseg_state_detached
    };

    class codeseg : public kernel::kernel_obj {
    public:
        struct attached_info {
            kernel::process *attached_process;
            kernel::codeseg *parent_seg;

            std::uint32_t use_count;

            chunk_ptr data_chunk;
            chunk_ptr code_chunk;

            codeseg_state state;

            common::double_linked_queue_element closing_lib_link;
            common::double_linked_queue_element process_link;
            common::double_linked_queue_element garbage_link;

            std::uint32_t flags = 0;

            enum {
                FLAG_EP_QUERIED = 1 << 0
            };

            explicit attached_info(kernel::codeseg *parentseg, kernel::process *pr, chunk_ptr dtc, chunk_ptr cc)
                : attached_process(pr)
                , parent_seg(parentseg)
                , use_count(1)
                , data_chunk(dtc)
                , code_chunk(cc)
                , state(codeseg_state_attaching) {
            }
        };

    private:
        friend class codedump_collector;

        std::uint32_t uids[3];

        std::uint32_t code_addr;
        std::uint32_t data_addr;

        std::uint32_t code_base;
        std::uint32_t data_base;

        std::uint32_t code_size;
        std::uint32_t text_size;
        std::uint32_t data_size;
        std::uint32_t bss_size;

        std::uint32_t ep;
        std::uint32_t exception_descriptor;

        // Full path (if there is)
        guest_path full_path;

        std::vector<std::uint32_t> export_table;
        std::vector<codeseg_dependency_info> dependencies;

        epoc::security_info sinfo;

        std::unique_ptr<std::uint8_t[]> constant_data;
        std::unique_ptr<std::uint8_t[]> code_data;

        bool mark{ false };
        bool loading_ = false;

        std::vector<std::unique_ptr<attached_info>> attaches;
        std::vector<address> premade_eps;

        chunk_ptr code_chunk_shared;

        std::vector<std::uint64_t> relocation_list;
        std::uint32_t hash_;

        // Ordinals whose export holds an absolute address set by set_export.
        std::vector<bool> absolute_exports_;
        bool patched_{ false };
        bool ep_disabled_{ false };
        bool hash_inited_{ false };

        common::double_linked_queue_element garbage_link;

        void calculate_hash();
        void free_attached_data(attached_info &info);
        void apply_relocations(std::uint8_t *code_base_ptr, std::uint8_t *data_base_ptr,
            address code_run_addr, address data_run_addr, bool data_only);

    public:
        /*! \brief Create a new codeseg
         *
         * code_load_addr and data_load_addr will be replace with load address.
         * 
         * Ideally, apps can use this to create a code portion that will resides in RAM code address.
         * Don't pass relocation table, export table, and import table, no data size and only code base with random numbers.
         * UID should be unique too, which you can choose any numbers that is far from 0x20000000 (UID0). After that, call 
         * CodesegCreate and the code_addr should be return for you.
        */
        explicit codeseg(kernel_system *kern, const std::string &name,
            codeseg_create_info &info);

        virtual ~codeseg() {}
        int destroy() override;

        void queries_call_list(kernel::process *pr, std::vector<std::uint32_t> &call_list, const bool for_init = true, const bool include_entry = true);
        void unmark();

        /**
         * @brief  Directly add an entry point to list of future entry point.
         * 
         * This call forces an entry point to get in query list despite not being a dependency of this
         * codeseg. Used in EKA1 ROM Image.
         * 
         * @param   addr      Entry point address.
         * @returns True on success.
         */
        bool add_premade_entry_point(const address addr);

        bool attach(kernel::process *new_foe, const bool forcefully = false);
        bool detach(kernel::process *de_foe, const bool process_dead = false);
        void dump_collected(attached_info *info);

        bool attached_report(kernel::process *foe);
        bool detaching_report(kernel::process *foe);

        codeseg_state state_with(kernel::process *foe);

        // The process holding this executable's fixed data address, which admits one instance. Null when the data is not fixed.
        kernel::process *fixed_data_owner();

        void deref(kernel::thread *foe_thread);

        /*! \brief Add new dependency.
        */
        bool add_dependency(const codeseg_dependency_info &codeseg);
        void clear_dependencies();
        void set_loading(const bool loading) { loading_ = loading; }
        int decrease_access_count() override;

        void snapshot_state(state_archive &ar) override;
        void snapshot_shape(std::vector<std::uint64_t> &shape) const override;

        /*! \brief Lookup for export.
        */
        address lookup(kernel::process *pr, const std::uint32_t ord);
        address lookup_no_relocate(const std::uint32_t ord);

        bool eligible_for_codeseg_reuse();

        void set_full_path(const guest_path &seg_full_path) {
            full_path = seg_full_path;
        }

        guest_path get_full_path() {
            return full_path;
        }

        address get_code_run_addr(kernel::process *pr, std::uint8_t **base = nullptr);
        address get_data_run_addr(kernel::process *pr, std::uint8_t **base = nullptr);

        std::uint32_t get_bss_size() const {
            return bss_size;
        }

        std::uint32_t get_code_size() const {
            return code_size;
        }

        std::uint32_t get_data_size() const {
            return data_size;
        }

        std::uint64_t get_used_memory_size() const {
            return bss_size + (is_rom() ? 0 : (code_size + data_size));
        }

        std::uint32_t get_text_size() const {
            return text_size;
        }

        address get_code_base() const {
            return code_base;
        }

        address get_data_base() const {
            return data_base;
        }

        bool is_rom() const {
            return code_addr != 0;
        }

        std::uint32_t get_exception_descriptor(kernel::process *pr);
        address get_entry_point(kernel::process *pr);

        epoc::security_info &get_sec_info() {
            return sinfo;
        }

        std::uint32_t export_count() const {
            return static_cast<std::uint32_t>(export_table.size());
        }

        std::tuple<std::uint32_t, std::uint32_t, std::uint32_t> get_uids() {
            return std::make_tuple(uids[0], uids[1], uids[2]);
        }

        std::vector<std::uint32_t> get_export_table(kernel::process *pr);
        std::vector<std::uint32_t> &get_export_table_raw() {
            return export_table;
        }

        std::vector<kernel::process*> attached_processes() const;
        std::uint32_t get_hash();

        // Use for patching
        void set_export(const std::uint32_t ordinal, eka2l1::ptr<void> address);
        void set_entry_point(eka2l1::ptr<void> address);
        void set_patched();
        void set_entry_point_disabled();

        address relocate(kernel::process *pr, const address addr_on_base);
    };
}
