/*
 * Copyright (c) 2019 EKA2L1 Team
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

#include <services/window/classes/winbase.h>
#include <services/window/classes/gstore.h>
#include <services/window/common.h>
#include <services/window/surface.h>

#include <common/linked.h>
#include <common/region.h>

#include <functional>
#include <memory>
#include <optional>

namespace eka2l1 {
    struct fbsbitmap;
    struct fbsfont;

    namespace drivers {
        class graphics_command_builder;
    }
}

namespace eka2l1::epoc {
    struct graphic_context;
    struct window_group;
    struct dsa;
    struct canvas_interface;

    struct canvas_observer {
    public:
        virtual void on_window_size_changed(canvas_interface *obj) = 0;

        // Observers hold raw pointers to the window; the canvas destructor
        // fires this so they can drop theirs. The window may outlive its
        // client (app exit destroys windows while EGL surfaces linger in the
        // dispatcher), so an unnotified observer dangles.
        virtual void on_window_destroyed(canvas_interface *obj) = 0;
    };

    struct canvas_interface : public epoc::window {
        virtual std::uint32_t redraw_priority(int *shift = nullptr) = 0;
        virtual eka2l1::vec2 absolute_position() const = 0;

        explicit canvas_interface(window_server_client_ptr client, screen *scr, window *parent)
            : window(client, scr, parent) {
        }

        explicit canvas_interface(window_server_client_ptr client, screen *scr, window *parent, window_kind type)
            : window(client, scr, parent, type) {
        }
    };

    struct canvas_base : public canvas_interface {
        epoc::display_mode dmode;
        epoc::window_type win_type;

        // The position
        eka2l1::vec2 pos{ 0, 0 };
        eka2l1::rect abs_rect;

        bool resize_needed;
        bool clear_color_enable;
        bool surface_transparent_ = false;

        common::roundabout attached_contexts;

        std::uint32_t clear_color;
        std::uint32_t filter;

        eka2l1::vec2 cursor_pos;

        common::region visible_region;
        common::region shape_region;

        int shadow_height;

        std::int32_t pointer_capture_priority_ = 0;

        std::uint32_t max_pointer_buffer_;
        std::vector<epoc::event> pointer_buffer_;

        std::uint64_t last_draw_;
        std::uint64_t last_fps_sync_;
        std::uint64_t fps_count_;

        bool in_visibility_delay_report_;
        std::uint64_t visibility_report_id_ = 0;

        // NOTE: If you ever want to access this and call a function that can directly affect this list elements, copy it first
        std::vector<dsa*> directs_;

        drivers::graphics_command_builder driver_builder_;
        std::unique_ptr<epoc::gdi_store_command_segment> pending_segment_;
        // A draw may consume pending_segment_ mid-sequence; the next one must start under the same clip.
        epoc::gdi_store_command last_clip_command_;
        std::vector<canvas_observer*> observers_;

        window_surface_attachment background_surface_;
        // Pre-ScreenPlay direct rendering does not replace a GCE background.
        window_surface_attachment direct_surface_;

        explicit canvas_base(window_server_client_ptr client, screen *scr, window *parent, const epoc::window_type type_of_window, const epoc::display_mode dmode, const std::uint32_t client_handle);
        virtual ~canvas_base() override;

        virtual bool draw(drivers::graphics_command_builder &builder) = 0;

        virtual void on_activate() = 0;
        virtual void requeue_pending_redraw() {}
        void on_shown();
        virtual void handle_extent_changed(const eka2l1::vec2 &new_size, const eka2l1::vec2 &new_pos) = 0;
        virtual void add_draw_command(gdi_store_command &command);
        virtual void prepare_for_draw() {}

        void snapshot_state(kernel::state_archive &ar) override;
        // Host pictures of the content are from before the snapshot was loaded.
        virtual void on_snapshot_restored() {}

        void attach_surface(const std::shared_ptr<window_surface> &surface, const surface_configuration &config, bool direct = false);
        void detach_surface(const std::shared_ptr<window_surface> &surface);
        void configure_surface(const std::shared_ptr<window_surface> &surface, const surface_configuration &config);
        bool draw_surface(drivers::graphics_command_builder &builder, window_surface_attachment &attachment);
        bool surface_changed() const;
        bool surface_streaming() const;
        void surface_damage();

        virtual bool scroll(eka2l1::rect clip_space, const eka2l1::vec2 offset, eka2l1::rect source_rect) {
            return true;
        }

        void add_canvas_observer(canvas_observer *ob);
        void remove_canvas_observer(canvas_observer *ob);

        epoc::display_mode display_mode() const;
        eka2l1::vec2 absolute_position() const override;

        std::uint32_t redraw_priority(int *shift = nullptr) override;
        eka2l1::rect bounding_rect() const;
        eka2l1::rect absolute_rect() const;
        eka2l1::vec2 size() const;
        eka2l1::vec2 size_for_egl_surface() const;

        /**
         * \brief Set window extent in screen space.
         * 
         * \param top   The position of the window on the screen coords, in pixels.
         * \param size  The size of the window, in pixel.
         */
        void set_extent(const eka2l1::vec2 &top, const eka2l1::vec2 &size);
        void recalculate_absolute_position(const eka2l1::vec2 &diff);
        void report_visiblity_change(const bool forced = false);

        bool is_visible() const;
        bool is_translucent() const;
        bool can_be_physically_seen() const;

        common::region descendants_visible_region() const;
        common::region surface_visible_region() const;

        bool is_faded() const {
            return (flags & flags_faded);
        }

        bool content_changed() const {
            return (flags & flag_content_changed);
        }

        void content_changed(const bool changed) {
            if (changed) {
                flags |= flag_content_changed;
            } else {
                flags &= ~flag_content_changed;
            }
        }

        bool is_dsa_active() const;

        void add_dsa_active(dsa *dsa);
        void remove_dsa_active(dsa *dsa);

        /**
         * @brief Set window visibility.
         * 
         * This will trigger a screen redraw if the visibility is changed.
         */
        void set_visible(const bool vis);

        /**
         * @brief Try update the window does when its content is modified.
         * 
         * @returns Usually the time in microseconds until next screen update.
         */
        virtual std::uint64_t try_update(kernel::thread *drawer);

        /**
         * @param recomposite_if_occluded Recomposite the whole screen when occluded, so this
         *                                window's client draws cannot bleed over the windows above.
         */
        std::uint64_t schedule_update(kernel::thread *drawer, const bool recomposite_if_occluded);

        void queue_event(const epoc::event &evt) override;

        void set_non_fading(service::ipc_context &context, ws_cmd &cmd);
        void set_size(service::ipc_context &context, ws_cmd &cmd);
        void set_transparency_alpha_channel(service::ipc_context &context, ws_cmd &cmd);
        void activate(service::ipc_context &context, ws_cmd &cmd);
        void destroy(service::ipc_context &context, ws_cmd &cmd);
        void alloc_pointer_buffer(service::ipc_context &context, ws_cmd &cmd);
        void scroll(service::ipc_context &context, ws_cmd &cmd);
        void set_shape(service::ipc_context &context, ws_cmd &cmd);
        void enable_visiblity_change_events(service::ipc_context &ctx, eka2l1::ws_cmd &cmd);
        void fix_native_orientation(service::ipc_context &ctx, eka2l1::ws_cmd &cmd);
        /**
         * \brief Handler for InquireOffset opcode.
         * 
         * The offset calculates origin distance between this window and a targeted window given by the handle.
         */
        void inquire_offset(service::ipc_context &ctx, ws_cmd &cmd);


        epoc::window_group *get_group();

        bool execute_command_detail(service::ipc_context &ctx, ws_cmd &cmd, bool &did);
        bool execute_command(service::ipc_context &ctx, ws_cmd &cmd) override;
    };

    struct top_canvas : public canvas_interface {
        explicit top_canvas(window_server_client_ptr client, screen *scr, window *parent);

        std::uint32_t redraw_priority(int *shift = nullptr) override;
        eka2l1::vec2 absolute_position() const override;
    };

    struct blank_canvas : public canvas_base {
        explicit blank_canvas(window_server_client_ptr client, screen *scr, window *parent,
            const epoc::display_mode dmode, const std::uint32_t client_handle);

        void on_activate() override {}
        void handle_extent_changed(const eka2l1::vec2 &new_size, const eka2l1::vec2 &new_pos) override {}
        
        bool draw(drivers::graphics_command_builder &builder) override;
    };

    // Canvas that data is backed using a bitmap
    // These are not upscaled, given the usage that is usually to upload some native drawn thing to CPU.
    struct bitmap_backed_canvas: public canvas_base {
        std::uint64_t driver_win_id;
        std::uint64_t ping_pong_driver_win_id;

        fbsbitmap *bitmap_;

        void create_backed_bitmap();

        void on_activate() override;
        void handle_extent_changed(const eka2l1::vec2 &new_size, const eka2l1::vec2 &new_pos) override;

        explicit bitmap_backed_canvas(window_server_client_ptr client, screen *scr, window *parent,
            const epoc::display_mode dmode, const std::uint32_t client_handle);

        ~bitmap_backed_canvas() override;

        void bitmap_handle(service::ipc_context &context, ws_cmd &cmd);
        void update_screen(service::ipc_context &context, ws_cmd &cmd);
        bool execute_command(service::ipc_context &context, ws_cmd &cmd) override;
        std::uint64_t try_update(kernel::thread *drawer) override;
        bool scroll(eka2l1::rect clip_space, const eka2l1::vec2 offset, eka2l1::rect source_rect) override;

        void sync_from_bitmap(std::optional<common::region> region = std::nullopt);
        bool draw(drivers::graphics_command_builder &builder) override;

        void add_draw_command(gdi_store_command &command) override;
        void prepare_for_draw() override;

        void snapshot_state(kernel::state_archive &ar) override;
        void on_snapshot_restored() override;
    };

    struct redraw_msg_canvas : public canvas_base {
        drivers::handle surface_ui_ = 0;
        eka2l1::vec2 surface_ui_size_{ 0, 0 };
        float surface_ui_scale_ = 1.0f;

        common::region redraw_region;
        common::region background_region;           // Region to paint background on screen
        eka2l1::rect redraw_rect_curr;

        gdi_store_command_collection redraw_segments_;
        std::vector<fbsfont*> using_fonts_;
        std::size_t pending_commands_before_redraw_ = 0;

        explicit redraw_msg_canvas(window_server_client_ptr client, screen *scr, window *parent,
            const epoc::display_mode dmode, const std::uint32_t client_handle);
        ~redraw_msg_canvas() override;
        void update_surface_ui(drivers::graphics_command_builder &builder);
        bool draw_surface_window(drivers::graphics_command_builder &builder);
        std::unique_ptr<gdi_store_command_segment> flatten_segments(const std::unique_ptr<gdi_store_command_segment> *segments,
            const std::size_t count);

        void invalidate(const eka2l1::rect &irect);
        void on_activate() override;
        void requeue_pending_redraw() override;
        void snapshot_state(kernel::state_archive &ar) override;
        void handle_extent_changed(const eka2l1::vec2 &new_size, const eka2l1::vec2 &new_pos) override;
        void add_draw_command(gdi_store_command &command) override;
        bool scroll(eka2l1::rect clip_space, const eka2l1::vec2 offset, eka2l1::rect source_rect) override;
        std::uint64_t try_update(kernel::thread *drawer) override;

        // ===================== OPCODE IMPLEMENTATIONS ===========================
        void begin_redraw(service::ipc_context &context, ws_cmd &cmd);
        void end_redraw(service::ipc_context &context, ws_cmd &cmd);
        bool clear_redraw_store();
        void store_draw_commands(service::ipc_context &context, ws_cmd &cmd);
        void invalidate(service::ipc_context &context, ws_cmd &cmd);
        void get_invalid_region_count(service::ipc_context &context, ws_cmd &cmd);
        void get_invalid_region(service::ipc_context &context, ws_cmd &cmd);

        bool execute_command(service::ipc_context &context, ws_cmd &cmd) override;
        bool draw(drivers::graphics_command_builder &builder) override;
    };
}
