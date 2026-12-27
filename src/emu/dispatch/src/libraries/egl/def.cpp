/*
 * Copyright (c) 2021 EKA2L1 Team.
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

#include <dispatch/libraries/egl/def.h>
#include <drivers/graphics/graphics.h>
#include <services/window/screen.h>
#include <services/window/classes/winuser.h>

#include <common/log.h>
#include <kernel/kernel.h>

namespace eka2l1::dispatch {
    static const std::uint32_t RED_SIZE_CONFIG_LOOKUP_TABLE[4] = { 0, 5, 8, 8 };
    static const std::uint32_t GREEN_SIZE_CONFIG_LOOKUP_TABLE[4] = { 0, 6, 8, 8 };
    static const std::uint32_t BLUE_SIZE_CONFIG_LOOKUP_TABLE[4] = { 0, 5, 8, 8 };
    static const std::uint32_t ALPHA_SIZE_CONFIG_LOOKUP_TABLE[4] = { 0, 0, 0, 8 };

    egl_context::egl_context()
        : draw_surface_(nullptr)
        , read_surface_(nullptr)
        , read_surface_handle_(0)
        , draw_surface_handle_(0)
        , associated_thread_uid_(0)
        , my_id_(0)
        , dead_pending_(false) {
    }

    egl_surface::egl_surface(epoc::canvas_base *backed_window, epoc::screen *screen, eka2l1::vec2 dim,
        drivers::handle h, egl_config config)
        : handle_(h)
        , config_(config)
        , backed_screen_(screen)
        , backed_window_(backed_window)
        , dimension_(dim)
        , associated_thread_uid_(0)
        , dead_pending_(false)
        , current_scale_(1.0f)
        , bounded_context_(nullptr) {
        if (screen) {
            current_scale_ = screen->display_scale_factor;
        }

        if (backed_window_) {
            const std::lock_guard<std::mutex> guard(backed_screen_->screen_mutex);
            presented_ = std::make_shared<epoc::window_surface>();
            epoc::surface_configuration configuration;
            configuration.native_orientation = true;
            backed_window_->attach_surface(presented_, configuration);
            backed_window_->add_canvas_observer(this);
        }
    }
    
    egl_surface::~egl_surface() {
        if (backed_window_) {
            const std::lock_guard<std::mutex> guard(backed_screen_->screen_mutex);
            backed_window_->detach_surface(presented_);
            backed_window_->remove_canvas_observer(this);
        }
    }
    
    void egl_surface::on_window_size_changed(epoc::canvas_interface *interface) {
        dimension_ = backed_window_->size_for_egl_surface();
        current_scale_ = 0.0f;
    }

    void egl_surface::on_window_destroyed(epoc::canvas_interface *interface) {
        // The window dies before this surface does when its owner exits
        // without eglDestroySurface; every other user of the pointer already
        // handles it being null.
        backed_window_ = nullptr;
    }

    void egl_surface::scale(egl_context *context, drivers::graphics_driver *drv) {
        if (!backed_window_) {
            return;
        }
        if (current_scale_ != backed_screen_->display_scale_factor) {
            // Silently resize and scale
            float new_display_factor = backed_screen_->display_scale_factor;
            eka2l1::vec2 new_scaled_size = dimension_ * new_display_factor;

            drivers::handle new_surface = drivers::create_bitmap(drv, new_scaled_size, 32, config_.depth_bits());

            context->cmd_builder_.bind_bitmap(new_surface);
            context->cmd_builder_.draw_bitmap(handle_, 0, eka2l1::rect(eka2l1::vec2(0, 0), new_scaled_size),
                eka2l1::rect(eka2l1::vec2(0, 0), eka2l1::vec2(0, 0)));
            context->cmd_builder_.destroy_bitmap(handle_);

            handle_ = new_surface;
            current_scale_ = backed_screen_->display_scale_factor;

            if (context->draw_surface_ == this) {
                context->on_draw_surface_resized(drv);
            }
        }
    }

    void egl_surface::release_bitmap(drivers::graphics_command_builder &builder) {
        if (!client_buffer_) {
            builder.destroy_bitmap(handle_);
        }
    }

    void egl_surface::scale_and_bind(egl_context *context, drivers::graphics_driver *drv) {
        scale(context, drv);
        context->cmd_builder_.bind_bitmap(handle_);
    }

    void egl_context::destroy(drivers::graphics_driver *driver, drivers::graphics_command_builder &builder) {
        drivers::command_list retrieved = builder.retrieve_command_list();
        driver->submit_command_list(retrieved);
    }

    egl_controller::egl_controller(drivers::graphics_driver *driver)
        : driver_(driver)
        , es1_shaderman_(driver) {
    }

    void egl_controller::shutdown() {
        drivers::graphics_command_builder cmd_builder;
        bool freed_once = false;

        for (auto &ctx: contexts_) {
            if (ctx) {
                ctx->destroy(driver_, cmd_builder);
                freed_once = true;
            }
        }

        for (auto &surface: dsurfaces_) {
            if (surface) {
                surface->release_bitmap(cmd_builder);
            }
        }

        if (freed_once) {
            drivers::command_list list = cmd_builder.retrieve_command_list();
            driver_->submit_command_list(list);
        }

        contexts_.clear();
        dsurfaces_.clear();
        endpoints_.clear();
        images_.clear();
    }

    egl_controller::~egl_controller() {
        shutdown();
    }

    bool egl_controller::make_current(kernel::uid thread_id, const egl_context_handle handle) {
        auto *context_ptr = contexts_.get(handle);
        egl_context *context_to_set = (context_ptr ? (*context_ptr).get() : nullptr);

        auto ite = active_context_.find(thread_id);
        if ((ite != active_context_.end()) && ite->second && (ite->second != context_to_set)) {
            // Uploads still staged in the context's buffer pushers must reach the driver with its draws.
            if (ite->second->draw_surface_ && ite->second->read_surface_ && !ite->second->dead_pending_) {
                ite->second->flush_to_driver(*this, driver_);
            }

            if (ite->second->draw_surface_) {
                ite->second->draw_surface_->bounded_context_ = nullptr;
            }
            if (ite->second->read_surface_) {
                ite->second->read_surface_->bounded_context_ = nullptr;
            }
            if (ite->second->draw_surface_ && ite->second->draw_surface_->dead_pending_) {
                ite->second->draw_surface_->release_bitmap(ite->second->cmd_builder_);

                for (auto &var: dsurfaces_) {
                    if (var.get() == ite->second->draw_surface_) {
                        // Free slot
                        var = nullptr;
                    }
                }
            }

            if ((ite->second->draw_surface_ != ite->second->read_surface_) && ite->second->read_surface_ && ite->second->read_surface_->dead_pending_) {
                ite->second->read_surface_->release_bitmap(ite->second->cmd_builder_);

                for (auto &var: dsurfaces_) {
                    if (var.get() == ite->second->read_surface_) {
                        // Free slot
                        var = nullptr;
                    }
                }
            }

            ite->second->draw_surface_ = nullptr;
            ite->second->read_surface_ = nullptr;

            if (ite->second->dead_pending_) {
                ite->second->destroy(driver_, ite->second->cmd_builder_);
            } else {    
                // Submit pending works...
                drivers::command_list list = ite->second->cmd_builder_.retrieve_command_list();
                driver_->submit_command_list(list);
            }

            if (ite->second->dead_pending_) {
                for (auto &var: contexts_) {
                    if (var.get() == ite->second) {
                        // Free slot
                        var = nullptr;
                    }
                }
            }
        }

        if (context_to_set) {
            active_context_[thread_id] = context_to_set;

            context_to_set->associated_thread_uid_ = thread_id;
            context_to_set->on_being_set_current();
        } else {
            active_context_.erase(thread_id);
        }

        return true;
    }

    void egl_controller::clear_current(kernel::uid thread_id) {
        auto ite = active_context_.find(thread_id);
        if (ite != active_context_.end()) {
            active_context_.erase(ite);
        }
    }

    egl_context_handle egl_controller::add_context(egl_context_instance &instance) {
        egl_context *instance_ptr = instance.get();
        const egl_context_handle hh = static_cast<egl_context_handle>(contexts_.add(instance));
        if (hh != 0) {
            instance_ptr->my_id_ = hh;
        }

        return hh;
    }

    egl_context *egl_controller::get_context(const egl_context_handle handle) {
        auto *res = contexts_.get(handle);
        if (res == nullptr) {
            return nullptr;
        }

        return (*res).get();
    }

    std::uint32_t egl_controller::add_managed_surface(egl_surface_instance &dsurface) {
        return static_cast<std::uint32_t>(dsurfaces_.add(dsurface));
    }

    void egl_controller::destroy_managed_surface(const std::uint32_t handle) {
        egl_surface_instance *inst = dsurfaces_.get(handle);
        
        if (inst && inst->get()) {
            bool can_del_imm = true;

            for (auto ite = active_context_.begin(); ite != active_context_.end(); ite++) {
                if ((ite->second->draw_surface_ == inst->get()) || (ite->second->read_surface_ == inst->get())) {
                    inst->get()->dead_pending_ = true;
                    can_del_imm = false;

                    break;
                }
            }

            if (can_del_imm) {
                if ((*inst)->handle_) {
                    drivers::graphics_command_builder builder;
                    (*inst)->release_bitmap(builder);

                    drivers::command_list retrieved = builder.retrieve_command_list();
                    driver_->submit_command_list(retrieved);
                }

                dsurfaces_.remove(static_cast<std::size_t>(handle));
            }
        }
    }

    void egl_controller::remove_managed_surface_from_management(const egl_surface *surface) {
        for (auto &var: dsurfaces_) {
            if (var.get() == surface) {
                var = nullptr;
                break;
            }
        }
    }

    egl_image::~egl_image() {
        if (bitmap_ && driver_) {
            drivers::graphics_command_builder builder;
            builder.destroy_bitmap(bitmap_);
            drivers::command_list retrieved = builder.retrieve_command_list();
            driver_->submit_command_list(retrieved);
        }
    }

    std::uint32_t egl_controller::add_endpoint(std::unique_ptr<egl_endpoint> endpoint) {
        const std::uint32_t handle = next_endpoint_handle_++;
        endpoints_.emplace(handle, std::move(endpoint));
        return handle;
    }

    egl_endpoint *egl_controller::get_endpoint(const std::uint32_t handle) {
        auto ite = endpoints_.find(handle);
        return (ite == endpoints_.end()) ? nullptr : ite->second.get();
    }

    void egl_controller::remove_endpoint(const std::uint32_t handle) {
        endpoints_.erase(handle);
    }

    void egl_controller::notify_endpoints(const epoc::window_surface *surface, kernel_system *kern) {
        for (auto &[handle, endpoint]: endpoints_) {
            if ((endpoint->surface_.get() != surface) || endpoint->notify_.empty()) {
                continue;
            }
            if (kern->is_thread_alive(endpoint->notify_.requester)) {
                endpoint->notify_.complete(epoc::error_none);
            }
            endpoint->notify_ = epoc::notify_info();
        }
    }

    std::uint32_t egl_controller::add_image(std::shared_ptr<egl_image> image) {
        const std::uint32_t handle = next_image_handle_++;
        images_.emplace(handle, std::move(image));
        return handle;
    }

    std::shared_ptr<egl_image> egl_controller::get_image(const std::uint32_t handle) {
        auto ite = images_.find(handle);
        return (ite == images_.end()) ? nullptr : ite->second;
    }

    bool egl_controller::remove_image(const std::uint32_t handle) {
        return images_.erase(handle) != 0;
    }

    egl_surface *egl_controller::get_managed_surface(const std::uint32_t managed_handle) {
        auto *res = dsurfaces_.get(managed_handle);
        if (res == nullptr) {
            return nullptr;
        }

        return (*res).get();
    }

    void egl_controller::remove_context(const egl_context_handle handle) {
        auto *context_ptr = contexts_.get(handle);
        if (!context_ptr) {
            return;
        }

        bool can_del_imm = true;

        for (auto ite = active_context_.begin(); ite != active_context_.end(); ite++) {
            if (ite->second == context_ptr->get()) {
                ite->second->dead_pending_ = true;
                can_del_imm = false;

                break;
            }
        }

        if (can_del_imm) {
            drivers::graphics_command_builder builder;
            context_ptr->get()->destroy(driver_, builder);

            drivers::command_list retrieved = builder.retrieve_command_list();
            driver_->submit_command_list(retrieved);

            contexts_.remove(static_cast<std::size_t>(handle));
        }
    }

    void egl_controller::push_error(kernel::uid thread_id, const std::uint32_t error) {
        error_map_[thread_id] = error;
    }

    std::uint32_t egl_controller::pop_error(kernel::uid thread_id) {
        auto ite = error_map_.find(thread_id);
        if (ite == error_map_.end()) {
            return GL_NO_ERROR;
        }

        std::uint32_t result = ite->second;
        error_map_.erase(ite);

        return result;
    }

    void egl_controller::push_error(egl_context *context, const std::uint32_t error) {
        if (!context) {
            return;
        }

        push_error(context->associated_thread_uid_, error);
    }

    std::uint32_t egl_controller::pop_error(egl_context *context) {
        if (!context) {
            return GL_NO_ERROR;
        }

        return pop_error(context->associated_thread_uid_);
    }
    
    void egl_controller::push_egl_error(kernel::uid thread_id, const std::uint32_t error) {
        egl_error_map_[thread_id] = error;
    }

    std::uint32_t egl_controller::pop_egl_error(kernel::uid thread_id) {
        auto ite = egl_error_map_.find(thread_id);
        if (ite == egl_error_map_.end()) {
            return EGL_SUCCESS;
        }

        std::uint32_t result = ite->second;
        egl_error_map_.erase(ite);

        return result;
    }
    
    void egl_controller::set_graphics_driver(drivers::graphics_driver *driver) {
        driver_ = driver;
        es1_shaderman_.set_graphics_driver(driver);
    }

    void egl_controller::wait_gl(kernel::uid thread_id) {
        auto *context = current_context(thread_id);
        if (!context || !context->draw_surface_) {
            return;
        }

        if (context->draw_surface_->pixmap_readback_) {
            // Bitmap readback already submits and waits for the surface.
            (*context->draw_surface_->pixmap_readback_)();
        } else if (context->read_surface_ && context->context_type() != EGL_VG_CONTEXT && driver_) {
            context->flush_to_driver(*this, driver_);
            driver_->wait_for_draws();
        }
    }

    egl_context *egl_controller::current_context(kernel::uid thread_id) {
        auto ite = active_context_.find(thread_id);
        if (ite == active_context_.end()) {
            return nullptr;
        }

        return ite->second;
    }

    void egl_config::set_buffer_size(const std::uint8_t buffer_size) {
        config_ &= ~0b110;
        config_ |= ((((buffer_size >> 3) - 1) & 0b11) << 1);
    }

    std::uint8_t egl_config::buffer_size() const {
        return (((config_ >> 1) & 0b11) + 1) << 3;
    }

    egl_config::target_context_version egl_config::get_target_context_version() {
        return static_cast<target_context_version>((config_ >> 3) & 0b11);
    }

    void egl_config::set_target_context_version(const target_context_version ver) {
        config_ |= (ver & 0b11) << 3;
    }

    std::uint8_t egl_config::red_bits() const {
        return RED_SIZE_CONFIG_LOOKUP_TABLE[((config_ >> 1) & 0b11)];
    }

    std::uint8_t egl_config::green_bits() const {
        return GREEN_SIZE_CONFIG_LOOKUP_TABLE[((config_ >> 1) & 0b11)];
    }

    std::uint8_t egl_config::blue_bits() const {
        return BLUE_SIZE_CONFIG_LOOKUP_TABLE[((config_ >> 1) & 0b11)];
    }

    std::uint8_t egl_config::alpha_bits() const {
        return ALPHA_SIZE_CONFIG_LOOKUP_TABLE[((config_ >> 1) & 0b11)];
    }
}
