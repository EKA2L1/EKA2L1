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

#include <dispatch/libraries/egl/snapshot.h>
#include <dispatch/libraries/gles2/def.h>

#include <drivers/graphics/graphics.h>
#include <services/window/screen.h>
#include <services/window/surface.h>

#include <common/log.h>

#include <atomic>
#include <limits>
#include <mutex>

namespace eka2l1::dispatch {
    std::uint64_t next_egl_object_id() {
        static std::atomic<std::uint64_t> last_id{ 0 };
        return ++last_id;
    }

    void egl_copy_batch::add(const drivers::object_copy::kind kind, const drivers::handle source, drivers::handle &dest) {
        copies_.push_back({ kind, source, dest });
        dests_.push_back(&dest);
    }

    bool egl_copy_batch::run(drivers::graphics_driver *driver) {
        const bool result = drivers::copy_objects(driver, copies_);

        for (std::size_t i = 0; i < copies_.size(); i++) {
            *dests_[i] = copies_[i].dest_;
        }

        return result;
    }

    static bool get_copy_kind(const gles_object_type type, drivers::object_copy::kind &kind) {
        switch (type) {
        case GLES_OBJECT_TEXTURE:
            kind = drivers::object_copy::kind_texture;
            return true;

        case GLES_OBJECT_BUFFER:
            kind = drivers::object_copy::kind_buffer;
            return true;

        case GLES_OBJECT_RENDERBUFFER:
            kind = drivers::object_copy::kind_renderbuffer;
            return true;

        default:
            return false;
        }
    }

    static bool is_fragment_shader(const gles_driver_object &object) {
        return (object.object_type() == GLES_OBJECT_SHADER)
            && (static_cast<const gles_shader_object &>(object).get_shader_module_type() == drivers::shader_module_type::fragment);
    }

    static std::unique_ptr<gles_driver_object> make_object(const gles_namespace_snapshot::object_entry &entry,
        egl_context_es_shared &context) {
        switch (entry.type_) {
        case GLES_OBJECT_TEXTURE:
            return std::make_unique<gles_driver_texture>(context);

        case GLES_OBJECT_BUFFER:
            return std::make_unique<gles_driver_buffer>(context);

        case GLES_OBJECT_SHADER:
            return std::make_unique<gles_shader_object>(context, entry.fragment_shader_ ? drivers::shader_module_type::fragment
                                                                                        : drivers::shader_module_type::vertex);

        case GLES_OBJECT_PROGRAM:
            return std::make_unique<gles_program_object>(context);

        case GLES_OBJECT_RENDERBUFFER:
            return std::make_unique<gles_renderbuffer_object>(context);

        case GLES_OBJECT_FRAMEBUFFER:
            return std::make_unique<gles_framebuffer_object>(context);

        default:
            return nullptr;
        }
    }

    static void capture_object(gles_driver_object &object, gles_namespace_snapshot::object_entry &entry, egl_copy_batch &batch) {
        entry.type_ = object.object_type();
        entry.fragment_shader_ = is_fragment_shader(object);

        object.snapshot_state(entry.state_);
        object.snapshot_links(entry.links_);

        drivers::object_copy::kind kind;

        if (object.handle_value() && get_copy_kind(entry.type_, kind)) {
            batch.add(kind, object.handle_value(), entry.copy_);
        }
    }

    // Whether the living object can take the saved content in place
    static bool matches(const gles_driver_object *object, const gles_namespace_snapshot::object_entry &entry) {
        drivers::object_copy::kind kind;

        return object && (object->object_type() == entry.type_) && (is_fragment_shader(*object) == entry.fragment_shader_)
            && (!get_copy_kind(entry.type_, kind) || entry.copy_ || !object->handle_value());
    }

    static void restore_object(gles_driver_object &object, gles_namespace_snapshot::object_entry &entry, egl_copy_batch &batch) {
        entry.state_.start_loading();
        object.snapshot_state(entry.state_);

        drivers::object_copy::kind kind;

        if (entry.copy_ && get_copy_kind(entry.type_, kind)) {
            batch.add(kind, entry.copy_, object.handle_slot());
        }
    }

    std::uint32_t gles_object_namespace::name_of(const gles_driver_object *object) {
        const auto &entries = objects_.entries();

        for (std::size_t i = 0; object && (i < entries.size()); i++) {
            if (entries[i].get() == object) {
                return static_cast<std::uint32_t>(i + 1);
            }
        }

        return 0;
    }

    gles_driver_object *gles_object_namespace::object_named(const std::uint32_t name) {
        gles_driver_object_instance *instance = objects_.get(name);
        return instance ? instance->get() : nullptr;
    }

    void gles_object_namespace::capture(gles_namespace_snapshot &snapshot, egl_copy_batch &batch) {
        const auto &entries = objects_.entries();
        snapshot.objects_.resize(entries.size());

        for (std::size_t i = 0; i < entries.size(); i++) {
            if (entries[i]) {
                capture_object(*entries[i], snapshot.objects_[i], batch);
            }
        }

        for (auto &[name, buffer] : buffers_) {
            auto &entry = snapshot.buffers_[name];

            if (buffer) {
                capture_object(*buffer, entry, batch);
            }
        }
    }

    void gles_object_namespace::restore(gles_namespace_snapshot &snapshot, egl_copy_batch &batch) {
        for (auto &object : objects_) {
            if (object) {
                object->drop_links();
            }
        }

        const std::size_t count = snapshot.objects_.size();

        // Objects reach this namespace while being destroyed, so none may die inside the resize
        for (std::size_t name = objects_.entries().size(); name > count; name--) {
            objects_.remove(name);
        }

        objects_.resize(count);

        for (std::size_t i = 0; i < count; i++) {
            auto &entry = snapshot.objects_[i];
            auto &object = *objects_.get(i + 1);

            if (!matches(object.get(), entry)) {
                object = make_object(entry, *issuer_);
            }

            if (object) {
                object->assign_client_handle(static_cast<std::uint32_t>(i + 1));
                restore_object(*object, entry, batch);
            }
        }

        for (auto &entry : snapshot.objects_) {
            entry.links_.start_loading();
            const auto index = static_cast<std::uint32_t>(&entry - snapshot.objects_.data());

            if (gles_driver_object *object = object_named(index + 1)) {
                object->snapshot_links(entry.links_);
            }
        }

        for (auto ite = buffers_.begin(); ite != buffers_.end();) {
            ite = snapshot.buffers_.count(ite->first) ? std::next(ite) : buffers_.erase(ite);
        }

        for (auto &[name, entry] : snapshot.buffers_) {
            auto &buffer = buffers_[name];

            if (entry.type_ == GLES_OBJECT_UNDEFINED) {
                buffer.reset();
                continue;
            }

            if (!matches(buffer.get(), entry)) {
                buffer = std::make_unique<gles_driver_buffer>(*issuer_);
            }

            restore_object(*buffer, entry, batch);
        }
    }

    bool gles_object_namespace::finish_restore(drivers::graphics_driver *driver) {
        bool result = true;

        for (auto &object : objects_) {
            if (object) {
                result = object->finish_restore(driver) && result;
            }
        }

        return result;
    }

    void egl_context::snapshot_state(kernel::state_archive &ar) {
        ar(read_surface_, draw_surface_, read_surface_handle_, draw_surface_handle_, associated_thread_uid_, dead_pending_);
    }

    void egl_surface::snapshot_state(kernel::state_archive &ar) {
        ar(config_, dimension_, associated_thread_uid_, dead_pending_, current_scale_, bounded_context_, texture_format_, wait_for_vsync_);
    }

    egl_snapshot::~egl_snapshot() {
        if (!driver_) {
            return;
        }

        drivers::graphics_command_builder builder;

        for (const auto &surface : surfaces_) {
            for (const drivers::handle copy : { surface.copy_, surface.presented_copy_ }) {
                if (copy) {
                    builder.destroy_bitmap(copy);
                }
            }
        }

        for (const auto &context : contexts_) {
            for (const drivers::object_copy &copy : context.texture_copies_) {
                if (!copy.dest_) {
                    continue;
                }
                if (copy.kind_ == drivers::object_copy::kind_bitmap) {
                    builder.destroy_bitmap(copy.dest_);
                } else {
                    builder.destroy(copy.dest_);
                }
            }
        }

        for (const auto &shared : namespaces_) {
            for (const auto &object : shared.second.objects_) {
                if (object.copy_) {
                    builder.destroy(object.copy_);
                }
            }

            for (const auto &buffer : shared.second.buffers_) {
                if (buffer.second.copy_) {
                    builder.destroy(buffer.second.copy_);
                }
            }
        }

        drivers::command_list commands = builder.retrieve_command_list();

        if (commands.size_) {
            driver_->submit_command_list(commands);
        }
    }

    std::vector<std::uint64_t> egl_controller::snapshot_shape() const {
        std::vector<std::uint64_t> shape;

        for (const auto &context : contexts_.entries()) {
            shape.push_back(context ? context->unique_id_ : 0);
        }

        // Keeps a context slot from being taken for a surface one
        shape.push_back(std::numeric_limits<std::uint64_t>::max());

        for (const auto &surface : dsurfaces_.entries()) {
            shape.push_back(surface ? surface->unique_id_ : 0);
        }

        return shape;
    }

    static egl_context_es_shared *as_es_context(egl_context *context) {
        if (!context || (context->context_type() == EGL_VG_CONTEXT)) {
            return nullptr;
        }

        return static_cast<egl_context_es_shared *>(context);
    }

    std::shared_ptr<egl_snapshot> egl_controller::capture_snapshot() {
        auto snapshot = std::make_shared<egl_snapshot>(driver_);
        egl_copy_batch batch;

        snapshot->shape_ = snapshot_shape();
        snapshot->active_context_ = active_context_;
        snapshot->error_map_ = error_map_;
        snapshot->egl_error_map_ = egl_error_map_;
        snapshot->images_ = images_;

        for (const auto &[handle, endpoint] : endpoints_) {
            snapshot->endpoints_.emplace(handle, *endpoint);
        }

        // The batch points into the entries
        snapshot->contexts_.reserve(contexts_.entries().size());

        for (auto &instance : contexts_) {
            egl_context *context = instance.get();

            if (!context) {
                continue;
            }

            // What the guest has drawn so far must be in the objects that are copied
            if (context->draw_surface_ && context->read_surface_ && !context->dead_pending_) {
                context->flush_to_driver(*this, driver_);
            }

            snapshot->contexts_.push_back({ context });
            auto &entry = snapshot->contexts_.back();

            context->snapshot_state(entry.state_);

            const std::vector<egl_texture_slot> textures = context->snapshot_textures();
            entry.texture_copies_.resize(textures.size());

            for (std::size_t i = 0; i < textures.size(); i++) {
                entry.texture_copies_[i] = { textures[i].kind_, *textures[i].handle_, 0 };

                if (*textures[i].handle_) {
                    batch.add(textures[i].kind_, *textures[i].handle_, entry.texture_copies_[i].dest_);
                }
            }
        }

        for (const auto &entry : snapshot->contexts_) {
            egl_context_es_shared *context = as_es_context(entry.context_);
            gles_object_namespace *shared = context ? context->namespace_.get() : nullptr;

            if (shared && !snapshot->namespaces_.count(shared)) {
                shared->capture(snapshot->namespaces_[shared], batch);
            }
        }

        snapshot->surfaces_.reserve(dsurfaces_.entries().size());

        for (auto &surface : dsurfaces_) {
            if (!surface) {
                continue;
            }

            snapshot->surfaces_.push_back({ surface.get(), {} });
            auto &entry = snapshot->surfaces_.back();

            surface->snapshot_state(entry.state_);

            if (surface->handle_) {
                batch.add(drivers::object_copy::kind_bitmap, surface->handle_, entry.copy_);
            }

            if (surface->presented_ && surface->presented_->bitmap()) {
                entry.presented_size_ = surface->presented_->size();
                batch.add(drivers::object_copy::kind_bitmap, surface->presented_->bitmap(), entry.presented_copy_);
            }
        }

        if (!batch.run(driver_)) {
            LOG_ERROR(HLE_DISPATCHER, "Some graphics objects can't be copied!");
            return nullptr;
        }

        return snapshot;
    }

    bool egl_controller::can_restore(const egl_snapshot &snapshot) const {
        return (snapshot.driver_ == driver_) && (snapshot.shape_ == snapshot_shape());
    }

    bool egl_controller::restore_snapshot(egl_snapshot &snapshot) {
        return can_restore(snapshot) && apply_snapshot(snapshot);
    }

    bool egl_controller::apply_snapshot(egl_snapshot &snapshot) {
        egl_copy_batch batch;
        std::map<gles_object_namespace *, egl_context_es_shared *> issuers;

        for (auto &entry : snapshot.contexts_) {
            egl_context_es_shared *context = as_es_context(entry.context_);

            if (!context) {
                // Brings back the owners of the textures to fill
                entry.state_.start_loading();
                entry.context_->snapshot_state(entry.state_);

                const std::vector<egl_texture_slot> textures = entry.context_->snapshot_textures();

                for (std::size_t i = 0; i < entry.texture_copies_.size(); i++) {
                    if (entry.texture_copies_[i].dest_) {
                        batch.add(entry.texture_copies_[i].kind_, entry.texture_copies_[i].dest_, *textures[i].handle_);
                    }
                }

                continue;
            }

            egl_context_es_shared *&issuer = issuers[context->namespace_.get()];

            // Only an ES2 context can take back the objects ES2 adds
            if (!issuer || (context->context_type() == EGL_GLES2_CONTEXT)) {
                issuer = context;
            }
        }

        for (auto &[shared, issuer] : issuers) {
            issuer->make_object_issuer();
            shared->restore(snapshot.namespaces_[shared], batch);
        }

        for (auto &entry : snapshot.surfaces_) {
            entry.state_.start_loading();
            entry.surface_->snapshot_state(entry.state_);

            if (entry.copy_) {
                batch.add(drivers::object_copy::kind_bitmap, entry.copy_, entry.surface_->handle_);
            }

            if (entry.presented_copy_ && entry.surface_->presented_) {
                batch.add(drivers::object_copy::kind_bitmap, entry.presented_copy_, entry.surface_->presented_->bitmap_slot());
            }
        }

        bool result = batch.run(driver_);

        for (auto &shared : issuers) {
            result = shared.first->finish_restore(driver_) && result;
        }

        for (auto &entry : snapshot.surfaces_) {
            if (!entry.presented_copy_ || !entry.surface_->backed_window_) {
                continue;
            }

            const std::lock_guard<std::mutex> guard(entry.surface_->backed_screen_->screen_mutex);

            entry.surface_->presented_->republish(entry.presented_size_);
            entry.surface_->backed_window_->content_changed(true);
        }

        active_context_ = snapshot.active_context_;
        error_map_ = snapshot.error_map_;
        egl_error_map_ = snapshot.egl_error_map_;
        images_ = snapshot.images_;

        endpoints_.clear();
        for (const auto &[handle, endpoint] : snapshot.endpoints_) {
            endpoints_.emplace(handle, std::make_unique<egl_endpoint>(endpoint));
        }

        for (auto &entry : snapshot.contexts_) {
            if (as_es_context(entry.context_)) {
                entry.state_.start_loading();
                entry.context_->snapshot_state(entry.state_);
            }

            if (entry.context_->draw_surface_ && entry.context_->read_surface_ && !entry.context_->dead_pending_) {
                entry.context_->on_restored(*this, driver_);
            }
        }

        return result;
    }
}
