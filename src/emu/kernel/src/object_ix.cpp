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

#include <kernel/chunk.h>
#include <kernel/kernel.h>
#include <kernel/object_ix.h>

#include <common/chunkyseri.h>
#include <common/log.h>

#include <algorithm>
#include <stack>

namespace eka2l1::kernel {
    static constexpr std::uint32_t HANDLE_INDEX_MASK = 0b111111111111111;
    static constexpr std::uint32_t HANDLE_NEXT_INSTANCE_MASK = 0b1111111111111;

    handle_inspect_info inspect_handle(std::uint32_t handle) {
        handle_inspect_info info;

        if (handle >> 31 == 1) {
            // Special
            info.special = true;
            info.special_type = static_cast<special_handle_type>(handle);
        } else {
            info.special = false;
        }

        if (((handle >> 30) & 0xf) == 1) {
            info.handle_array_local = true;
        } else {
            info.handle_array_local = false;
        }

        // On emulator, use bit 29 to determine if it's a kernel handle
        if (handle & (1 << 29)) {
            info.handle_array_kernel = true;
        } else {
            info.handle_array_kernel = false;
        }

        info.no_close = handle & 0x8000;
        info.object_ix_next_instance = (handle >> 16) & 0b0001111111111111;
        info.object_ix_index = handle & 0x7FFF;

        return info;
    }

    std::uint32_t object_ix::make_handle(size_t index) {
        std::uint32_t handle = 0;

        handle |= static_cast<std::uint32_t>(next_instance & HANDLE_NEXT_INSTANCE_MASK) << 16;
        handle |= (index & HANDLE_INDEX_MASK);

        if (owner == handle_array_owner::thread) {
            // If handle array owner is thread, the 30th bit must be 1
            handle |= 0x40000000;
        }

        if (owner == handle_array_owner::kernel) {
            handle |= (1 << 29);
        }

        handles.push_back(handle);
        return handle;
    }

    std::uint32_t object_ix::add_object(kernel_obj_ptr obj) {
        auto slot = std::find_if(objects.begin(), objects.end(), [](const object_ix_record &record) {
            return record.free;
        });

        if (slot != objects.end()) {
            next_instance = (next_instance + 1) & HANDLE_NEXT_INSTANCE_MASK;
            std::uint32_t ret_handle = make_handle(slot - objects.begin());

            slot->associated_handle = ret_handle;
            slot->free = false;
            slot->object = obj;

            obj->increase_access_count();

            totals++;
            return ret_handle;
        }

        return INVALID_HANDLE;
    }

    std::uint32_t object_ix::last_handle() {
        if (!handles.size()) {
            return 0;
        }

        std::uint32_t last = handles.back();
        handles.pop_back();

        return last;
    }

    std::uint32_t object_ix::duplicate(std::uint32_t handle) {
        handle_inspect_info info = inspect_handle(handle);

        if (!info.handle_array_local && owner == handle_array_owner::process) {
            return INVALID_HANDLE;
        }

        kernel_obj_ptr obj = get_object(handle);

        if (!obj) {
            return INVALID_HANDLE;
        }

        return add_object(obj);
    }

    kernel_obj_ptr object_ix::get_object(std::uint32_t handle) {
        handle_inspect_info info = inspect_handle(handle);

        if (info.object_ix_index < objects.size()) {
            const object_ix_record &record = objects[info.object_ix_index];
            const std::uint32_t closable_handle = handle & ~0x8000U;
            // EKA1 clients can retain a handle after the emulator has reopened the same
            // object into that slot with a new instance value. EKA2 relies on the instance
            // bits to reject stale handles, so keep the stricter check there.
            if (record.free || (!kern->is_eka1() && (record.associated_handle != closable_handle))) {
                return nullptr;
            }

            return record.object;
        }

        LOG_WARN(KERNEL, "Can't find object with handle: 0x{:x}", handle);

        return nullptr;
    }

    int object_ix::close(std::uint32_t handle) {
        handle_inspect_info info = inspect_handle(handle);
        int ret_value = 0;

        if (info.object_ix_index < objects.size()) {
            object_ix_record &record = objects[info.object_ix_index];

            if (record.free || !record.object
                || (!kern->is_eka1() && (record.associated_handle != handle))) {
                return -1;
            }

            kernel_obj_ptr obj = record.object;
            const std::uint32_t associated_handle = record.associated_handle;
            ret_value = obj->decrease_access_count();
            totals--;

            record.free = true;
            record.object = nullptr;
            record.associated_handle = 0;

            // Find the handle in unclosed handle list
            auto iterator = std::find(handles.begin(), handles.end(), associated_handle);
            if (iterator != handles.end()) {
                handles.erase(iterator);
            }

            return ret_value;
        }

        return -1;
    }

    void object_ix::reset() {
        for (auto &index : objects) {
            if (index.free == false) {
                index.object->decrease_access_count();
                index.free = true;
                index.object = nullptr;
                index.associated_handle = 0;
            }
        }

        handles.clear();
        totals = 0;
    }

    bool object_ix::has(kernel_obj_ptr obj) {
        for (const auto &index : objects) {
            if ((index.object == obj) && (index.free == false)) {
                return true;
            }
        }

        return false;
    }

    std::uint32_t object_ix::count(kernel_obj_ptr obj) {
        std::uint32_t so_far = 0;

        for (const auto &index : objects) {
            if ((index.free == false) && (index.object == obj)) {
                so_far++;
            }
        }

        return so_far;
    }

    object_ix::object_ix(kernel_system *kern, handle_array_owner owner)
        : kern(kern)
        , owner(owner)
        , next_instance(0)
        , uid(kern->next_uid())
        , totals(0) {}

    void object_ix::snapshot_state(state_archive &ar) {
        // The table is large and mostly free, keep only the records in use
        std::vector<std::pair<std::uint32_t, object_ix_record>> used;

        if (!ar.loading()) {
            for (std::uint32_t i = 0; i < objects.size(); i++) {
                if (!objects[i].free) {
                    used.emplace_back(i, objects[i]);
                }
            }
        }

        ar(used, next_instance, handles, totals);

        if (ar.loading()) {
            objects.fill(object_ix_record{});

            for (const auto &[index, record] : used) {
                objects[index] = record;
            }
        }
    }

    void object_ix::do_state(common::chunkyseri &seri) {
        auto s = seri.section("ObjectIx", 1);

        if (!s) {
            return;
        }

        seri.absorb(uid);
        seri.absorb(next_instance);
        seri.absorb(owner);

        std::stack<std::uint16_t> slot_used;
        std::uint32_t slot_count = 0;

        if (seri.get_seri_mode() == common::SERI_MODE_WRITE) {
            for (std::size_t i = 0; i < objects.size(); i++) {
                if (!objects[i].free) {
                    slot_count++;
                    slot_used.push(static_cast<std::uint16_t>(i));
                }
            }
        }

        seri.absorb(slot_count);

        std::uint32_t next_slot_use = 0;

        for (std::uint32_t i = 0; i < slot_count; i++) {
            std::uint64_t obj_id = 0;

            if (seri.get_seri_mode() == common::SERI_MODE_WRITE) {
                next_slot_use = slot_used.top();
                slot_used.pop();

                obj_id = objects[next_slot_use].object->unique_id();
            }

            seri.absorb(next_slot_use);
            seri.absorb(obj_id);
            seri.absorb(objects[next_slot_use].associated_handle);

            if (seri.get_seri_mode() == common::SERI_MODE_READ) {
                // TODO
                //objects[next_slot_use].object = kern->get_kernel_obj_raw(obj_id);
                objects[next_slot_use].free = false;
            }
        }

        // Hey, we need to save last thread handle too
        seri.absorb_container(handles);
    }
}
