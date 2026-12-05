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
 * along with this program. If not, see <http://www.gnu.org/licenses/>.
 */
#pragma once

#include <kernel/common.h>
#include <kernel/state_archive.h>
#include <kernel/timing.h>

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace eka2l1 {
    class kernel_system;
}

namespace eka2l1::kernel {
    /**
     * @brief Guest memory, CPU and kernel object state at one point of the current session.
     *
     * It refers to live kernel objects by address, so it dies with the kernel it was taken from.
     */
    class snapshot {
        friend class eka2l1::kernel_system;

        struct object_shape {
            uid id;
            std::string name;
            std::vector<std::uint64_t> shape;
        };

        struct chunk_image {
            enum page_kind : std::uint8_t {
                page_absent,
                page_zero,
                page_filled
            };

            uid id;
            std::uint32_t bottom;
            std::uint32_t top;
            std::vector<page_kind> pages;
            std::vector<std::uint8_t> data;
        };

        std::uint32_t session_ = 0;
        std::uint64_t time_us_ = 0;
        std::uint64_t base_time_us_ = 0;

        state_archive objects_;
        std::vector<event> events_;
        std::vector<object_shape> shapes_;
        std::vector<chunk_image> chunks_;
        std::array<bool, 0x1000> msg_slots_{};

        // Sorted ids of the objects the guest may create and destroy between a save and a load
        std::vector<uid> dynamic_objects_;

    public:
        bool holds(const uid id) const;
        std::size_t memory_size() const;
    };

    enum class snapshot_error {
        none,
        not_paused,
        busy,
        stale,
        objects_changed,
        unsupported
    };

    const char *snapshot_error_to_string(const snapshot_error err);
}
