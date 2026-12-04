/*
 * Copyright (c) 2020 EKA2L1 Team.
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
 * along with this program. If not, see <http://www.gnu.org/licenses/>.
 */

#pragma once

#include <mem/chunk.h>
#include <mem/model/flexible/mapping.h>
#include <mem/model/flexible/memobj.h>

#include <common/algorithm.h>
#include <common/allocator.h>

namespace eka2l1::mem::flexible {
    struct flexible_mem_model_process;

    struct flexible_mem_model_chunk : public mem_model_chunk {
    protected:
        friend struct flexible_mem_model_process;

        std::uint32_t max_size_;
        std::uint32_t committed_;
        std::uint32_t flags_;

        flexible_mem_model_process *owner_;

        /**
         * @brief Processes that currently hold an attachment (and therefore a mapping) to this
         *        chunk.
         *
         * A chunk is not owned by the process that created it: a global chunk stays alive as long
         * as a handle to it exists, and any process opening that handle gets its own mapping. Each
         * attach info in flexible_mem_model_process::attachs_ points straight at this struct, so
         * this struct has to know who to tell before it dies.
         */
        std::vector<flexible_mem_model_process *> attachers_;

        std::unique_ptr<memory_object> mem_obj_;
        std::unique_ptr<common::bitmap_allocator> page_bma_;

        vm_address fixed_addr_;
        std::unique_ptr<mapping> fixed_mapping_;
        bool is_addr_shared_;

        void remove_attacher(flexible_mem_model_process *process);

    public:
        explicit flexible_mem_model_chunk(control_base *control, const asid id);
        ~flexible_mem_model_chunk() override;

        const vm_address base(mem_model_process *process) override;

        void *host_base() override;

        bool is_external() const override;
        bool is_page_committed(const std::size_t page_index) override;

        const std::size_t committed() const override {
            return committed_;
        }

        const std::size_t max() const override {
            return max_size_;
        }

        int do_create(const mem_model_chunk_creation_info &create_info) override;

        std::size_t commit(const vm_address offset, const std::size_t size, bool ignore_committed = true) override;
        void decommit(const vm_address offset, const std::size_t size) override;

        std::int32_t allocate(const std::size_t size) override;

        void unmap_from_cpu(mem_model_process *pr, mmu_base *mmu) override;
        void map_to_cpu(mem_model_process *pr, mmu_base *mmu) override;
    };
}