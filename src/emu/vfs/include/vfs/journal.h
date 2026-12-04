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

#include <common/path_types.h>

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <vector>

namespace eka2l1 {
    class io_system;

    /**
     * @brief Remembers what guest files held before they changed, so that they can be brought back.
     *
     * Each mark sees every change made after it. Only changes announced with touch() or
     * touch_move() are known, host-side writes such as package installation are left alone.
     */
    class file_journal {
        enum class entry_kind {
            absent,
            file,
            directory
        };

        struct record {
            entry_kind kind = entry_kind::absent;
            std::vector<std::uint8_t> data;
            std::optional<std::int64_t> modified;
        };

        using record_map = std::map<guest_path, record>;

        struct layer {
            std::weak_ptr<const void> mark;
            record_map records;
        };

        io_system &io_;
        std::vector<layer> layers_;

        void collect();
        void keep(const guest_path &path);
        void keep_tree(const guest_path &source, const guest_path *target);
        void restore(const record_map &records);

    public:
        using mark_type = std::shared_ptr<const void>;

        explicit file_journal(io_system &io);

        // The state of now stays reachable for as long as the mark is kept.
        mark_type mark();
        bool rollback(const mark_type &mark);

        void touch(const guest_path &path);
        void touch_move(const guest_path &source, const guest_path &target);
    };
}
