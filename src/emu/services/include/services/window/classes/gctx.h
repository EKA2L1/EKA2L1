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

#include <drivers/graphics/common.h>
#include <drivers/graphics/graphics.h>
#include <services/window/classes/winuser.h>

#include <common/linked.h>
#include <common/region.h>
#include <common/rgb.h>
#include <common/vecx.h>

#include <map>
#include <queue>
#include <string>

namespace eka2l1 {
    struct fbsfont;
    struct fbsbitmap;
}

namespace eka2l1::epoc {
    struct bitwise_bitmap;

    enum class brush_style {
        null = 0,
        solid = 1,
        pattern = 2,
        vertical_hatch = 3,
        foward_diagonal_hatch = 4,
        horizontal_hatch = 5,
        rearward_diagonal_hatch = 6,
        square_cross_hatch = 7,
        diamond_cross_hatch = 8
    };

    enum class pen_style {
        null = 0,
        solid = 1,
        dotted = 2,
        dashed = 3,
        dot_dash = 4,
        dot_dot_dash = 5
    };

    enum class draw_mode {
        invert_screen = 1,
        exclusive_or = 2,
        pen = 32
    };

    struct graphic_context : public window_client_obj {
        canvas_base *attached_window;

        common::double_linked_queue_element context_attach_link;
        fbsfont *text_font;

        bool recording{ false };
        bool flushed{ false };

        brush_style fill_mode;
        pen_style line_mode;
        draw_mode drawing_mode = draw_mode::pen;

        common::rgba brush_color;
        common::rgba pen_color;

        fbsbitmap *brush_pattern = nullptr;
        eka2l1::vec2 brush_origin;

        eka2l1::vec2 pen_size;
        eka2l1::vec2 origin;
        eka2l1::rect clipping_rect;
        common::region clipping_region;

        void submit_queue_commands(kernel::thread *rq);
        void on_command_batch_done(service::ipc_context &ctx) override;

        void snapshot_state(kernel::state_archive &ar) override;

        enum class set_color_type {
            brush,
            pen
        };

        void apply_origin(gdi_store_command &cmd) const;
        void add_draw_command(gdi_store_command &cmd);
        void set_origin(service::ipc_context &context, ws_cmd &cmd);
        void reset_internal_status();
        void reset_context();
        bool no_building() const;

        void do_command_draw_text(service::ipc_context &ctx, eka2l1::vec2 top_left,
            eka2l1::vec2 bottom_right, const std::u16string &text, epoc::text_alignment align,
            const int baseline_offset, const int margin, const bool fill_surrounding);

        void do_command_draw_bitmap(service::ipc_context &ctx, void *bitmap, eka2l1::rect source_rect, eka2l1::rect dest_rect, const std::uint8_t flags);
        bool get_brush_color(eka2l1::vec4 &color_brush);
        bool make_brush_fill_command(const eka2l1::rect &area, gdi_store_command &cmd);

        // True when the draw mode replays as gdi_store_command_xor_rect; adjusts the colour to what that blend needs.
        bool resolve_xor_color(eka2l1::vec4 &color) const;
        void set_brush_pattern(fbsbitmap *bitmap);
        bool get_pen_color_and_style(eka2l1::vec4 &pen_color, drivers::pen_style &style);

        void do_submit_clipping();

        void draw_mask_impl(void *source_bitmap, void *mask_bitmap, eka2l1::rect dest_rect, eka2l1::rect source_rect, const std::uint8_t flags);
        using span_map = std::map<int, std::vector<std::pair<int, int>>>;

        // With spans given, the spans are collected there instead of being drawn.
        void fill_polygon_impl(const eka2l1::point *points, const std::size_t count, const bool winding, const eka2l1::vec4 &color,
            span_map *spans = nullptr);
        void stroke_polyline_impl(const eka2l1::point *points, const std::size_t count);
        void draw_poly_line_impl(service::ipc_context &context, ws_cmd &cmd, const bool continued);

        void active(service::ipc_context &context, ws_cmd cmd);
        void deactive(service::ipc_context &context, ws_cmd &cmd);
        void draw_bitmap(service::ipc_context &context, ws_cmd &cmd);
        void draw_bitmap_2(service::ipc_context &context, ws_cmd &cmd);
        void draw_bitmap_3(service::ipc_context &context, ws_cmd &cmd);
        void ws_draw_bitmap_masked(service::ipc_context &context, ws_cmd &cmd);
        void draw_bitmap_masked(service::ipc_context &context, ws_cmd &cmd);
        void draw_poly_line(service::ipc_context &context, ws_cmd &cmd);
        void draw_poly_line_continued(service::ipc_context &context, ws_cmd &cmd);
        void draw_ellipse(service::ipc_context &context, ws_cmd &cmd);
        void draw_round_rect(service::ipc_context &context, ws_cmd &cmd);
        void draw_polygon(service::ipc_context &context, ws_cmd &cmd);
        void set_brush_color(service::ipc_context &context, ws_cmd &cmd);
        void set_brush_style(service::ipc_context &context, ws_cmd &cmd);
        void set_brush_origin(service::ipc_context &context, ws_cmd &cmd);
        void use_brush_pattern(service::ipc_context &context, ws_cmd &cmd);
        void discard_brush_pattern(service::ipc_context &context, ws_cmd &cmd);
        void set_pen_color(service::ipc_context &context, ws_cmd &cmd);
        void set_pen_style(service::ipc_context &context, ws_cmd &cmd);
        void set_pen_size(service::ipc_context &context, ws_cmd &cmd);
        void draw_line(service::ipc_context &context, ws_cmd &cmd);
        void draw_rect(service::ipc_context &context, ws_cmd &cmd);
        void clear(service::ipc_context &context, ws_cmd &cmd);
        void clear_rect(service::ipc_context &context, ws_cmd &cmd);
        void draw_text(service::ipc_context &context, ws_cmd &cmd);
        void draw_box_text_optimised1(service::ipc_context &context, ws_cmd &cmd);
        void draw_box_text_optimised2(service::ipc_context &context, ws_cmd &cmd);
        void draw_text_in_context(service::ipc_context &context, ws_cmd &cmd);
        void draw_box_text_in_context_optimised1(service::ipc_context &context, ws_cmd &cmd);
        void draw_box_text_in_context_optimised2(service::ipc_context &context, ws_cmd &cmd);
        void plot(service::ipc_context &context, ws_cmd &cmd);
        void set_underline_style(service::ipc_context &context, ws_cmd &cmd);
        void set_strikethrough_style(service::ipc_context &context, ws_cmd &cmd);
        void set_draw_mode(service::ipc_context &context, ws_cmd &cmd);

        void gdi_blt_impl(service::ipc_context &context, ws_cmd &cmd, const int ver, const bool ws);
        void gdi_blt_masked(service::ipc_context &context, ws_cmd &cmd);
        void gdi_blt2(service::ipc_context &context, ws_cmd &cmd);
        void gdi_blt3(service::ipc_context &context, ws_cmd &cmd);
        void gdi_ws_blt2(service::ipc_context &context, ws_cmd &cmd);
        void gdi_ws_blt3(service::ipc_context &context, ws_cmd &cmd);
        void gdi_ws_blt_masked(service::ipc_context &context, ws_cmd &cmd);

        void use_font(service::ipc_context &context, ws_cmd &cmd);
        void discard_font(service::ipc_context &context, ws_cmd &cmd);
        void reset(service::ipc_context &context, ws_cmd &cmd);
        void destroy(service::ipc_context &context, ws_cmd &cmd);
        void set_clipping_rect(service::ipc_context &context, ws_cmd &cmd);
        void set_clipping_region(service::ipc_context &context, ws_cmd &cmd);
        void cancel_clipping_rect(service::ipc_context &context, ws_cmd &cmd);
        void cancel_clipping_region(service::ipc_context &context, ws_cmd &cmd);
        void set_opaque(service::ipc_context &context, ws_cmd &cmd);

        bool execute_command(service::ipc_context &context, ws_cmd &cmd) override;

        explicit graphic_context(window_server_client_ptr client, epoc::window *attach_win = nullptr);
        ~graphic_context() override;
    };
}
