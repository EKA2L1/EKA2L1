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

#include <kernel/kernel.h>
#include <kernel/snapshot.h>

#include <common/log.h>
#include <common/virtualmem.h>
#include <mem/chunk.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <iterator>

namespace eka2l1::kernel {
    bool snapshot::holds(const uid id) const {
        return std::binary_search(dynamic_objects_.begin(), dynamic_objects_.end(), id);
    }

    std::size_t snapshot::memory_size() const {
        std::size_t total = objects_.size();

        for (const chunk_image &image : chunks_) {
            total += image.pages.size() + image.data.size();
        }

        return total;
    }

    const char *snapshot_error_to_string(const snapshot_error err) {
        switch (err) {
        case snapshot_error::none:
            return "none";
        case snapshot_error::not_paused:
            return "not paused";
        case snapshot_error::busy:
            return "busy";
        case snapshot_error::stale:
            return "stale";
        case snapshot_error::objects_changed:
            return "objects changed";
        case snapshot_error::unsupported:
            return "unsupported";
        }

        return "unknown";
    }

    static bool is_zero(const std::uint8_t *data, const std::size_t size) {
        return (data[0] == 0) && (std::memcmp(data, data + 1, size - 1) == 0);
    }
}

namespace eka2l1 {
    static bool is_dynamic(const kernel::object_type type) {
        return (type == kernel::object_type::mutex) || (type == kernel::object_type::sema)
            || (type == kernel::object_type::timer);
    }

    template <typename F>
    void kernel_system::for_each_object_container(F &&func) {
        for (auto *container : { &processes_, &threads_, &chunks_, &codesegs_, &libraries_, &servers_, &sessions_,
                 &props_, &prop_refs_, &mutexes_, &semas_, &condvars_, &timers_, &change_notifiers_,
                 &message_queues_, &logical_devices_, &logical_channels_, &undertakers_ }) {
            func(*container);
        }
    }

    bool kernel_system::held_by_snapshot(const kernel::uid id) const {
        return std::any_of(snapshots_.begin(), snapshots_.end(), [id](const auto &weak) {
            const auto snap = weak.lock();
            return snap && snap->holds(id);
        });
    }

    void kernel_system::retire_object(kernel_obj_unq_ptr obj) {
        if (snapshots_.empty() || !is_dynamic(obj->get_object_type())) {
            return;
        }

        if (held_by_snapshot(obj->unique_id())) {
            retained_.push_back(std::move(obj));
            return;
        }

        const auto expired = [](const auto &weak) { return weak.expired(); };
        const auto alive_end = std::remove_if(snapshots_.begin(), snapshots_.end(), expired);

        if (alive_end != snapshots_.end()) {
            snapshots_.erase(alive_end, snapshots_.end());

            retained_.erase(std::remove_if(retained_.begin(), retained_.end(), [this](const auto &kept) {
                return !held_by_snapshot(kept->unique_id());
            }), retained_.end());
        }
    }

    void kernel_system::drop_snapshots() {
        static std::atomic<std::uint32_t> session_counter{ 0 };

        snapshot_session_ = ++session_counter;

        // What they share with the drivers must not outlive this session
        for (const auto &weak : snapshots_) {
            if (const auto snap = weak.lock()) {
                snap->objects_ = {};
                snap->chunks_.clear();
            }
        }

        snapshots_.clear();
        retained_.clear();
    }

    std::vector<kernel::snapshot::object_shape> kernel_system::snapshot_shapes() {
        std::vector<kernel::snapshot::object_shape> shapes;

        for_each_object_container([&](std::vector<kernel_obj_unq_ptr> &container) {
            for (auto &obj : container) {
                if (!is_dynamic(obj->get_object_type())) {
                    kernel::snapshot::object_shape shape{ obj->unique_id(), obj->name(), {} };
                    obj->snapshot_shape(shape.shape);
                    shapes.push_back(std::move(shape));
                }
            }
        });

        return shapes;
    }

    void kernel_system::snapshot_objects(kernel::snapshot &snap) {
        kernel::state_archive &ar = snap.objects_;

        for_each_object_container([&](std::vector<kernel_obj_unq_ptr> &container) {
            for (auto &obj : container) {
                obj->snapshot_state(ar);
            }
        });

        for (std::size_t i = 0; i < msgs_.size(); i++) {
            ipc_msg *msg = msgs_[i].get();

            if (!ar.loading()) {
                snap.msg_slots_[i] = (msg != nullptr);
            } else if (!snap.msg_slots_[i]) {
                // Allocated after the save: hand the slot back as if it was never used
                if (msg) {
                    msg->own_thr = nullptr;
                    msg->msg_session = nullptr;
                    msg->msg_status = ipc_message_status::none;
                    msg->ref_count = 0;
                    msg->type = ipc_message_type_wild;
                    msg->session_msg_link = {};
                    msg->delivered_msg_link = {};
                }

                continue;
            }

            if (msg) {
                ar(msg->own_thr, msg->function, msg->args, msg->msg_session, msg->session_ptr_lle, msg->request_sts,
                    msg->msg_status, msg->id, msg->thread_handle_low, msg->ref_count, msg->type,
                    msg->session_msg_link, msg->delivered_msg_link);
            }
        }

        kernel_handles_.snapshot_state(ar);
        codedump_collector_.snapshot_state(ar);
        thr_sch_->snapshot_state(ar);

        ar(inactivity_starts_, dll_global_data_offset_, dll_global_data_last_offset_);
    }

    void kernel_system::snapshot_memory(kernel::snapshot &snap) {
        using image_type = kernel::snapshot::chunk_image;

        for (auto &obj : chunks_) {
            kernel::chunk *source = reinterpret_cast<kernel::chunk *>(obj.get());
            mem::mem_model_chunk *model = source->get_mem_model();

            if (!model || model->is_external() || source->is_host_managed()) {
                continue;
            }

            const std::size_t page_size = model->page_size();
            const std::uint8_t *base = reinterpret_cast<const std::uint8_t *>(model->host_base());

            image_type image;
            image.id = obj->unique_id();
            image.bottom = model->bottom();
            image.top = model->top();
            image.pages.resize(model->max() / page_size, image_type::page_absent);

            for (std::size_t i = 0; i < image.pages.size(); i++) {
                if (!model->is_page_committed(i)) {
                    continue;
                }

                const std::uint8_t *page = base + i * page_size;

                if (kernel::is_zero(page, page_size)) {
                    image.pages[i] = image_type::page_zero;
                } else {
                    image.pages[i] = image_type::page_filled;
                    image.data.insert(image.data.end(), page, page + page_size);
                }
            }

            snap.chunks_.push_back(std::move(image));
        }
    }

    void kernel_system::restore_memory(const kernel::snapshot &snap) {
        using image_type = kernel::snapshot::chunk_image;

        for (const image_type &image : snap.chunks_) {
            mem::mem_model_chunk *model = get_by_id<kernel::chunk>(image.id)->get_mem_model();

            const std::size_t page_size = model->page_size();
            const std::size_t page_count = image.pages.size();
            std::uint8_t *base = reinterpret_cast<std::uint8_t *>(model->host_base());

            // Whole runs, so that a host page larger than the guest one is handled at once. The
            // commit state is read before the bounds change: it can be derived from them.
            std::vector<bool> committed(page_count);

            for (std::size_t i = 0; i < page_count; i++) {
                committed[i] = model->is_page_committed(i);
            }

            for (std::size_t i = 0; i < page_count;) {
                const bool wanted = (image.pages[i] != image_type::page_absent);

                if (wanted == committed[i]) {
                    i++;
                    continue;
                }

                const std::size_t begin = i;

                while ((i < page_count) && (committed[i] != wanted)
                    && ((image.pages[i] != image_type::page_absent) == wanted)) {
                    i++;
                }

                const address offset = static_cast<address>(begin * page_size);
                const std::size_t size = (i - begin) * page_size;

                if (wanted) {
                    model->commit(offset, size);
                } else {
                    model->decommit(offset, size);
                }
            }

            model->set_bounds(image.bottom, image.top);

            const bool writable = (model->permission_ & prot_write) != 0;
            const std::uint8_t *source = image.data.data();

            for (std::size_t i = 0; i < page_count; i++) {
                if (image.pages[i] == image_type::page_absent) {
                    continue;
                }

                std::uint8_t *page = base + i * page_size;
                const bool filled = (image.pages[i] == image_type::page_filled);
                const bool same = filled ? (std::memcmp(page, source, page_size) == 0) : kernel::is_zero(page, page_size);

                if (!same) {
                    if (!writable) {
                        common::change_protection(page, page_size, prot_read_write);
                    }

                    if (filled) {
                        std::memcpy(page, source, page_size);
                    } else {
                        std::memset(page, 0, page_size);
                    }

                    if (!writable) {
                        common::change_protection(page, page_size, model->permission_);
                    }
                }

                if (filled) {
                    source += page_size;
                }
            }
        }
    }

    std::shared_ptr<kernel::snapshot> kernel_system::capture_snapshot(kernel::snapshot_error &err) {
        if (!timing_->is_paused()) {
            err = kernel::snapshot_error::not_paused;
            return nullptr;
        }

        if (starting_boot_server_ != 0) {
            err = kernel::snapshot_error::busy;
            return nullptr;
        }

        auto snap = std::make_shared<kernel::snapshot>();
        snap->session_ = snapshot_session_;
        snap->time_us_ = timing_->microseconds();
        snap->base_time_us_ = base_time_;

        thr_sch_->save_current_context();

        snap->shapes_ = snapshot_shapes();

        for (auto *container : { &mutexes_, &semas_, &timers_ }) {
            for (auto &obj : *container) {
                snap->dynamic_objects_.push_back(obj->unique_id());
            }
        }

        std::sort(snap->dynamic_objects_.begin(), snap->dynamic_objects_.end());

        snapshot_objects(*snap);
        snapshot_memory(*snap);
        snap->events_ = timing_->snapshot_events();

        snapshots_.push_back(snap);
        err = kernel::snapshot_error::none;

        return snap;
    }

    kernel::snapshot_error kernel_system::restore_snapshot(kernel::snapshot &snap) {
        if (!timing_->is_paused()) {
            return kernel::snapshot_error::not_paused;
        }

        if (snap.session_ != snapshot_session_) {
            return kernel::snapshot_error::stale;
        }

        if (starting_boot_server_ != 0) {
            return kernel::snapshot_error::busy;
        }

        const auto shapes = snapshot_shapes();

        const auto differ = std::mismatch(shapes.begin(), shapes.end(), snap.shapes_.begin(), snap.shapes_.end(),
            [](const auto &lhs, const auto &rhs) {
                return (lhs.id == rhs.id) && (lhs.shape == rhs.shape);
            });

        if ((differ.first != shapes.end()) || (differ.second != snap.shapes_.end())) {
            LOG_WARN(KERNEL, "Snapshot refused, objects differ from {} (saved {})",
                (differ.first != shapes.end()) ? differ.first->name : "(none)",
                (differ.second != snap.shapes_.end()) ? differ.second->name : "(none)");

            return kernel::snapshot_error::objects_changed;
        }

        // Objects the save does not know are only freed once nothing points to them anymore
        std::vector<kernel_obj_unq_ptr> dropped;
        std::vector<kernel_obj_unq_ptr> pool = std::move(retained_);
        retained_.clear();

        for (auto *container : { &mutexes_, &semas_, &timers_ }) {
            std::move(container->begin(), container->end(), std::back_inserter(pool));
            container->clear();
        }

        for (auto &obj : pool) {
            if (snap.holds(obj->unique_id())) {
                switch (obj->get_object_type()) {
                case kernel::object_type::mutex:
                    mutexes_.push_back(std::move(obj));
                    break;
                case kernel::object_type::sema:
                    semas_.push_back(std::move(obj));
                    break;
                default:
                    timers_.push_back(std::move(obj));
                    break;
                }
            } else if (held_by_snapshot(obj->unique_id())) {
                retained_.push_back(std::move(obj));
            } else {
                dropped.push_back(std::move(obj));
            }
        }

        for (auto *container : { &mutexes_, &semas_, &timers_ }) {
            std::sort(container->begin(), container->end(), [](const auto &lhs, const auto &rhs) {
                return lhs->unique_id() < rhs->unique_id();
            });
        }

        for (auto &thr : threads_) {
            reinterpret_cast<kernel::thread *>(thr.get())->destroy_tls_slots();
        }

        restore_memory(snap);

        for (auto &thr : threads_) {
            reinterpret_cast<kernel::thread *>(thr.get())->create_tls_slots();
        }

        snap.objects_.start_loading();
        snapshot_objects(snap);

        // The guest clock goes back too, so games pacing by it do not catch up on the gap
        base_time_ = snap.base_time_us_;
        timing_->rewind(snap.time_us_, snap.events_);

        thr_sch_->reload_current_context();

        for (auto &svr : servers_) {
            reinterpret_cast<service::server *>(svr.get())->on_snapshot_restored();
        }

        return kernel::snapshot_error::none;
    }
}
