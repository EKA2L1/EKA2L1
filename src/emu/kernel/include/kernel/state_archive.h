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

#include <any>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <type_traits>
#include <vector>

namespace eka2l1::kernel {
    /**
     * @brief In-memory copy of object fields, written and read back by the same visitor.
     *
     * Host pointers are stored as they are, so the content is only valid for the very objects
     * it was taken from. Fields must be visited in the same order when loading.
     */
    class state_archive {
        std::vector<std::uint8_t> raw_;
        std::vector<std::any> values_;

        std::size_t raw_cursor_ = 0;
        std::size_t value_cursor_ = 0;
        bool loading_ = false;

        void visit_raw(void *data, const std::size_t size) {
            if (loading_) {
                std::memcpy(data, raw_.data() + raw_cursor_, size);
                raw_cursor_ += size;
            } else {
                const std::uint8_t *bytes = reinterpret_cast<const std::uint8_t *>(data);
                raw_.insert(raw_.end(), bytes, bytes + size);
            }
        }

        template <typename T>
        void visit(T &field) {
            if constexpr (std::is_trivially_copyable_v<T>) {
                visit_raw(&field, sizeof(T));
            } else if (loading_) {
                field = std::any_cast<const T &>(values_[value_cursor_++]);
            } else {
                values_.emplace_back(field);
            }
        }

        template <typename T>
        void visit(std::atomic<T> &field) {
            T value = field.load();
            visit(value);

            if (loading_) {
                field.store(value);
            }
        }

    public:
        bool loading() const {
            return loading_;
        }

        void start_loading() {
            loading_ = true;
            raw_cursor_ = 0;
            value_cursor_ = 0;
        }

        std::size_t size() const {
            return raw_.size();
        }

        template <typename... Ts>
        void operator()(Ts &...fields) {
            (visit(fields), ...);
        }
    };
}
