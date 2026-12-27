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

#include <dispatch/libraries/gles_shared/def.h>
#include <drivers/itc.h>
#include <kernel/state_archive.h>

#include <cstdint>
#include <map>
#include <memory>
#include <vector>

namespace eka2l1::dispatch {
    // Driver objects to copy at once. The destination handles must stay in place until it ran.
    class egl_copy_batch {
        std::vector<drivers::object_copy> copies_;
        std::vector<drivers::handle *> dests_;

    public:
        void add(const drivers::object_copy::kind kind, const drivers::handle source, drivers::handle &dest);
        bool run(drivers::graphics_driver *driver);
    };

    struct gles_namespace_snapshot {
        struct object_entry {
            gles_object_type type_ = GLES_OBJECT_UNDEFINED;
            bool fragment_shader_ = false;

            kernel::state_archive state_;
            kernel::state_archive links_;

            // Owned by the snapshot
            drivers::handle copy_ = 0;
        };

        // Indexed by name minus one; a free name has an undefined type
        std::vector<object_entry> objects_;

        // A name that was generated but never bound has an undefined type
        std::map<std::uint32_t, object_entry> buffers_;
    };

    class egl_snapshot {
        friend struct egl_controller;

        struct context_entry {
            egl_context *context_;
            kernel::state_archive state_;
            // The destination holds the copy
            std::vector<drivers::object_copy> texture_copies_;
        };

        struct surface_entry {
            egl_surface *surface_;
            kernel::state_archive state_;
            drivers::handle copy_ = 0;
            drivers::handle presented_copy_ = 0;
            eka2l1::vec2 presented_size_{ 0, 0 };
        };

        drivers::graphics_driver *driver_;
        std::vector<std::uint64_t> shape_;

        std::vector<context_entry> contexts_;
        std::vector<surface_entry> surfaces_;
        std::map<gles_object_namespace *, gles_namespace_snapshot> namespaces_;

        std::map<kernel::uid, egl_context *> active_context_;
        std::map<kernel::uid, std::uint32_t> error_map_;
        std::map<kernel::uid, std::uint32_t> egl_error_map_;

        std::map<std::uint32_t, egl_endpoint> endpoints_;
        // Images never change after their creation, so the snapshot shares them.
        std::map<std::uint32_t, std::shared_ptr<egl_image>> images_;

    public:
        explicit egl_snapshot(drivers::graphics_driver *driver)
            : driver_(driver) {
        }

        ~egl_snapshot();

        egl_snapshot(const egl_snapshot &) = delete;
        egl_snapshot &operator=(const egl_snapshot &) = delete;

        // The driver is going away along with everything it holds
        void forget_driver() {
            driver_ = nullptr;

            for (auto &[handle, image] : images_) {
                image->driver_ = nullptr;
            }
        }
    };
}
