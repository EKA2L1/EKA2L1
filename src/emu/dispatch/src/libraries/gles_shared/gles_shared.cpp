/*
 * Copyright (c) 2022 EKA2L1 Team.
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

#include <dispatch/libraries/gles_shared/def.h>
#include <dispatch/libraries/gles_shared/utils.h>
#include <dispatch/libraries/gles_shared/gles_shared.h>
#include <dispatch/libraries/gles2/consts.h>
#include <dispatch/libraries/gles2/def.h>
#include <dispatch/libraries/gles1/def.h>
#include <services/window/screen.h>

#include <dispatch/dispatcher.h>
#include <dispatch/libraries/egl/egl.h>
#include <drivers/graphics/graphics.h>
#include <system/epoc.h>
#include <kernel/kernel.h>
#include <algorithm>
#include <cmath>
#include <limits>
#include <type_traits>

namespace eka2l1::dispatch {
    bool decompress_palette_data(std::vector<std::uint8_t> &dest, std::vector<std::size_t> &out_size, const std::uint8_t *source, std::size_t source_size, std::int32_t width,
        std::int32_t height, std::uint32_t source_format, std::int32_t mip_count, drivers::texture_format &dest_format,
        drivers::texture_data_type &dest_data_type, std::uint32_t &dest_format_gl) {
        std::uint8_t bytes_per_pixel = 0;

        switch (source_format) {
        case GL_PALETTE4_R5_G6_B5_OES_EMU:
        case GL_PALETTE8_R5_G6_B5_OES_EMU:
            dest_format = drivers::texture_format::rgb;
            dest_data_type = drivers::texture_data_type::ushort_5_6_5;
            dest_format_gl = GL_RGB_EMU;
            bytes_per_pixel = 2;
            break;

        case GL_PALETTE4_RGB5_A1_OES_EMU:
        case GL_PALETTE8_RGB5_A1_OES_EMU:
            dest_format = drivers::texture_format::rgba;
            dest_data_type = drivers::texture_data_type::ushort_5_5_5_1;
            bytes_per_pixel = 2;
            dest_format_gl = GL_RGBA_EMU;
            break;

        case GL_PALETTE4_RGB8_OES_EMU:
        case GL_PALETTE8_RGB8_OES_EMU:
            dest_format = drivers::texture_format::rgb;
            dest_data_type = drivers::texture_data_type::ubyte;
            bytes_per_pixel = 3;
            dest_format_gl = GL_RGB_EMU;
            break;
        
        case GL_PALETTE4_RGBA8_OES_EMU:
        case GL_PALETTE8_RGBA8_OES_EMU:
            dest_format = drivers::texture_format::rgba;
            dest_data_type = drivers::texture_data_type::ubyte;
            bytes_per_pixel = 4;
            dest_format_gl = GL_RGBA_EMU;
            break;

        case GL_PALETTE4_RGBA4_OES_EMU:
        case GL_PALETTE8_RGBA4_OES_EMU:
            dest_format = drivers::texture_format::rgba;
            dest_data_type = drivers::texture_data_type::ushort_4_4_4_4;
            bytes_per_pixel = 2;
            dest_format_gl = GL_RGBA_EMU;
            break;

        default:
            return false;
        }

        dest.clear();
        out_size.clear();

        std::uint8_t palette_bits = 8;

        if ((source_format >= GL_PALETTE4_RGB8_OES_EMU) && (source_format <= GL_PALETTE4_RGB5_A1_OES_EMU)) {
            palette_bits = 4;
        }

        if (!source || width < 0 || height < 0 || width > GLES_EMU_MAX_TEXTURE_SIZE
            || height > GLES_EMU_MAX_TEXTURE_SIZE || mip_count <= 0) {
            return false;
        }
        std::int32_t max_mips = 1;
        for (std::int32_t size = GLES_EMU_MAX_TEXTURE_SIZE; size > 1; size /= 2) {
            ++max_mips;
        }
        if (mip_count > max_mips) {
            return false;
        }

        const std::size_t palette_size = (1 << palette_bits) * bytes_per_pixel;
        std::size_t required_size = palette_size;
        auto mip_width = width;
        auto mip_height = height;
        for (std::int32_t mip = 0; mip < mip_count; ++mip) {
            required_size += (static_cast<std::size_t>(mip_width) * mip_height * palette_bits + 7) / 8;
            mip_width = mip_width ? std::max(1, mip_width / 2) : 0;
            mip_height = mip_height ? std::max(1, mip_height / 2) : 0;
        }
        if (source_size != required_size) {
            return false;
        }

        const std::uint8_t *indices = source + palette_size;
        while (mip_count > 0) {
            const std::size_t pixel_count = static_cast<std::size_t>(width) * height;
            const std::size_t prev_size = dest.size();
            const std::size_t calculated_size = pixel_count * bytes_per_pixel;

            out_size.push_back(calculated_size);
            dest.resize(prev_size + calculated_size);

            for (std::size_t pixel = 0; pixel < pixel_count; ++pixel) {
                const std::uint8_t index = palette_bits == 8
                    ? indices[pixel]
                    : (indices[pixel / 2] >> ((pixel % 2 == 0) ? 4 : 0)) & 0xF;
                std::memcpy(dest.data() + prev_size + pixel * bytes_per_pixel,
                    source + index * bytes_per_pixel, bytes_per_pixel);
            }

            indices += (pixel_count * palette_bits + 7) / 8;
            --mip_count;
            width = width ? std::max(1, width / 2) : 0;
            height = height ? std::max(1, height / 2) : 0;
        }

        return true;
    }

    bool convert_gl_factor_to_driver_enum(const std::uint32_t value, drivers::blend_factor &dest) {
        switch (value) {
        case GL_ONE_EMU:
            dest = drivers::blend_factor::one;
            break;

        case GL_ZERO_EMU:
            dest = drivers::blend_factor::zero;
            break;

        case GL_SRC_ALPHA_EMU:
            dest = drivers::blend_factor::frag_out_alpha;
            break;

        case GL_ONE_MINUS_SRC_ALPHA_EMU:
            dest = drivers::blend_factor::one_minus_frag_out_alpha;
            break;

        case GL_DST_ALPHA_EMU:
            dest = drivers::blend_factor::current_alpha;
            break;

        case GL_ONE_MINUS_DST_ALPHA_EMU:
            dest = drivers::blend_factor::one_minus_current_alpha;
            break;

        case GL_SRC_COLOR_EMU:
            dest = drivers::blend_factor::frag_out_color;
            break;

        case GL_ONE_MINUS_SRC_COLOR_EMU:
            dest = drivers::blend_factor::one_minus_frag_out_color;
            break;

        case GL_DST_COLOR:
            dest = drivers::blend_factor::current_color;
            break;

        case GL_ONE_MINUS_DST_COLOR:
            dest = drivers::blend_factor::one_minus_current_color;
            break;

        case GL_SRC_ALPHA_SATURATE_EMU:
            dest = drivers::blend_factor::frag_out_alpha_saturate;
            break;

        case GL_CONSTANT_COLOR_EMU:
            dest = drivers::blend_factor::constant_colour;
            break;

        case GL_ONE_MINUS_CONSTANT_COLOR_EMU:
            dest = drivers::blend_factor::one_minus_constant_colour;
            break;

        case GL_CONSTANT_ALPHA_EMU:
            dest = drivers::blend_factor::constant_alpha;
            break;

        case GL_ONE_MINUS_CONSTANT_ALPHA_EMU:
            dest = drivers::blend_factor::one_minus_constant_alpha;
            break;

        default:
            return false;
        }

        return true;
    }

    static bool convert_gl_equation_to_driver_enum(const std::uint32_t value, drivers::blend_equation &eq) {
        switch (value) {
        case GL_FUNC_ADD_EMU:
            eq = drivers::blend_equation::add;
            break;
        
        case GL_FUNC_SUBTRACT_EMU:
            eq = drivers::blend_equation::sub;
            break;

        case GL_FUNC_REVERSE_SUBTRACT_EMU:
            eq = drivers::blend_equation::isub;
            break;

        default:
            return false;
        }

        return true;
    }

    // This will only works on GLES1, they don't have swizzle masks yet.
    static void get_data_type_to_upload(drivers::texture_format &internal_out, drivers::texture_format &format_out, drivers::texture_data_type &type_out,
        drivers::channel_swizzles &swizzles_out, const std::uint32_t format, const std::uint32_t data_type,
        bool stricted) {
        switch (format) {
        case GL_RGB_EMU:
            format_out = drivers::texture_format::rgb;
            internal_out = format_out;
            swizzles_out = { drivers::channel_swizzle::red, drivers::channel_swizzle::green, drivers::channel_swizzle::blue, drivers::channel_swizzle::one };
            break;

        case GL_RGBA_EMU:
            format_out = drivers::texture_format::rgba;
            internal_out = format_out;
            swizzles_out = { drivers::channel_swizzle::red, drivers::channel_swizzle::green, drivers::channel_swizzle::blue, drivers::channel_swizzle::alpha };
            break;

        case GL_BGRA_EXT_EMU:
            format_out = drivers::texture_format::bgra;
            internal_out = (stricted ? format_out : drivers::texture_format::rgba);
            swizzles_out = { drivers::channel_swizzle::red, drivers::channel_swizzle::green, drivers::channel_swizzle::blue, drivers::channel_swizzle::alpha };
            break;

        case GL_ALPHA_EMU:
            format_out = drivers::texture_format::r;
            internal_out = drivers::texture_format::r8;
            swizzles_out = { drivers::channel_swizzle::zero, drivers::channel_swizzle::zero, drivers::channel_swizzle::zero, drivers::channel_swizzle::red };
            break;

        case GL_LUMINANCE_EMU:
            format_out = drivers::texture_format::r;
            internal_out = drivers::texture_format::r8;
            swizzles_out = { drivers::channel_swizzle::red, drivers::channel_swizzle::red, drivers::channel_swizzle::red, drivers::channel_swizzle::one };
            break;
            
        case GL_LUMINANCE_ALPHA_EMU:
            format_out = drivers::texture_format::rg;
            internal_out = drivers::texture_format::rg8;
            swizzles_out = { drivers::channel_swizzle::red, drivers::channel_swizzle::red, drivers::channel_swizzle::red, drivers::channel_swizzle::green };
            break;

        default:
            break;
        }

        switch (data_type) {
        case GL_UNSIGNED_BYTE_EMU:
            type_out = drivers::texture_data_type::ubyte;
            break;

        case GL_UNSIGNED_SHORT_4_4_4_4_EMU:
            type_out = drivers::texture_data_type::ushort_4_4_4_4;
            break;

        case GL_UNSIGNED_SHORT_5_5_5_1_EMU:
            type_out = drivers::texture_data_type::ushort_5_5_5_1;
            break;

        case GL_UNSIGNED_SHORT_5_6_5_EMU:
            type_out = drivers::texture_data_type::ushort_5_6_5;
            break;

        default:
            break;
        }
    }

    static bool gl_enum_to_addressing_option(const std::uint32_t param, drivers::addressing_option &res) {
        switch (param) {
            case GL_REPEAT_EMU:
                res = drivers::addressing_option::repeat;
                break;

            case GL_CLAMP_TO_EDGE_EMU:
                res = drivers::addressing_option::clamp_to_edge;
                break;

            case GL_MIRRORED_REPEAT_EMU:
                res = drivers::addressing_option::mirrored_repeat;
                break;

            default:
                return false;
        }

        return true;
    }

    static bool gl_enum_to_mag_filter(const std::uint32_t param, drivers::filter_option &opt) {
        switch (param) {
        case GL_LINEAR_EMU:
            opt = drivers::filter_option::linear;
            break;

        case GL_NEAREST_EMU:
            opt = drivers::filter_option::nearest;
            break;

        default:
            return false;
        }

        return true;
    }

    static bool gl_enum_to_min_filter(const std::uint32_t param, drivers::filter_option &opt) {
        switch (param) {
        case GL_LINEAR_EMU:
            opt = drivers::filter_option::linear;
            break;

        case GL_NEAREST_EMU:
            opt = drivers::filter_option::nearest;
            break;

        case GL_LINEAR_MIPMAP_LINEAR_EMU:
            opt = drivers::filter_option::linear_mipmap_linear;
            break;

        case GL_LINEAR_MIPMAP_NEAREST_EMU:
            opt = drivers::filter_option::linear_mipmap_nearest;
            break;

        case GL_NEAREST_MIPMAP_NEAREST_EMU:
            opt = drivers::filter_option::nearest_mipmap_nearest;
            break;

        case GL_NEAREST_MIPMAP_LINEAR_EMU:
            opt = drivers::filter_option::nearest_mipmap_linear;
            break;

        default:
            return false;
        }

        return true;
    }

    bool cond_func_from_gl_enum(const std::uint32_t func, drivers::condition_func &drv_func) {
        switch (func) {
        case GL_ALWAYS_EMU:
            drv_func = drivers::condition_func::always;
            break;

        case GL_NEVER_EMU:
            drv_func = drivers::condition_func::never;
            break;

        case GL_GREATER_EMU:
            drv_func = drivers::condition_func::greater;
            break;

        case GL_GEQUAL_EMU:
            drv_func = drivers::condition_func::greater_or_equal;
            break;

        case GL_LESS_EMU:
            drv_func = drivers::condition_func::less;
            break;

        case GL_LEQUAL_EMU:
            drv_func = drivers::condition_func::less_or_equal;
            break;

        case GL_EQUAL_EMU:
            drv_func = drivers::condition_func::equal;
            break;

        case GL_NOTEQUAL_EMU:
            drv_func = drivers::condition_func::not_equal;
            break;

        default:
            return false;
        }

        return true;
    }

    bool stencil_action_from_gl_enum(const std::uint32_t func, drivers::stencil_action &action) {
        switch (func) {
        case GL_KEEP_EMU:
            action = drivers::stencil_action::keep;
            break;
        
        case GL_ZERO_EMU:
            action = drivers::stencil_action::set_to_zero;
            break;

        case GL_REPLACE_EMU:
            action = drivers::stencil_action::replace;
            break;

        case GL_INCR_EMU:
            action = drivers::stencil_action::increment;
            break;

        case GL_DECR_EMU:
            action = drivers::stencil_action::decrement;
            break;

        case GL_INVERT_EMU:
            action = drivers::stencil_action::invert;
            break;

        default:
            return false;
        }

        return true;
    }

    bool gl_enum_to_drivers_data_format(const std::uint32_t param, drivers::data_format &res) {
        switch (param) {
        case GL_BYTE_EMU:
            res = drivers::data_format::sbyte;
            break;

        case GL_SHORT_EMU:
            res = drivers::data_format::sword;
            break;

        case GL_FLOAT_EMU:
            res = drivers::data_format::sfloat;
            break;

        case GL_FIXED_EMU:
            res = drivers::data_format::fixed;
            break;

        case GL_UNSIGNED_BYTE_EMU:
            res = drivers::data_format::byte;
            break;

        case GL_UNSIGNED_SHORT_EMU:
            res = drivers::data_format::word;
            break;

        default:
            return false;
        }

        return true;
    }
    
    bool convert_gl_enum_to_primitive_mode(const std::uint32_t mode, drivers::graphics_primitive_mode &res) {
        switch (mode) {
        case GL_POINTS_EMU:
            res = drivers::graphics_primitive_mode::points;
            break;

        case GL_LINES_EMU:
            res = drivers::graphics_primitive_mode::lines;
            break;

        case GL_LINE_LOOP_EMU:
            res = drivers::graphics_primitive_mode::line_loop;
            break;

        case GL_LINE_STRIP_EMU:
            res = drivers::graphics_primitive_mode::line_strip;
            break;

        case GL_TRIANGLES_EMU:
            res = drivers::graphics_primitive_mode::triangles;
            break;

        case GL_TRIANGLE_STRIP_EMU:
            res = drivers::graphics_primitive_mode::triangle_strip;
            break;

        case GL_TRIANGLE_FAN_EMU:
            res = drivers::graphics_primitive_mode::triangle_fan;
            break;

        default:
            return false;
        }

        return true;
    }
    
    std::uint32_t driver_blend_factor_to_gl_enum(const drivers::blend_factor factor) {
        switch (factor) {
        case drivers::blend_factor::current_alpha:
            return GL_DST_ALPHA_EMU;

        case drivers::blend_factor::current_color:
            return GL_DST_COLOR;

        case drivers::blend_factor::frag_out_alpha:
            return GL_SRC_ALPHA_EMU;

        case drivers::blend_factor::frag_out_alpha_saturate:
            return GL_SRC_ALPHA_SATURATE_EMU;

        case drivers::blend_factor::frag_out_color:
            return GL_SRC_COLOR_EMU;

        case drivers::blend_factor::one:
            return GL_ONE_EMU;

        case drivers::blend_factor::one_minus_current_alpha:
            return GL_ONE_MINUS_DST_ALPHA_EMU;

        case drivers::blend_factor::one_minus_current_color:
            return GL_ONE_MINUS_DST_COLOR;

        case drivers::blend_factor::one_minus_frag_out_alpha:
            return GL_ONE_MINUS_SRC_ALPHA_EMU;

        case drivers::blend_factor::one_minus_frag_out_color:
            return GL_ONE_MINUS_SRC_COLOR_EMU;

        case drivers::blend_factor::constant_colour:
            return GL_CONSTANT_COLOR_EMU;

        case drivers::blend_factor::one_minus_constant_colour:
            return GL_ONE_MINUS_CONSTANT_COLOR_EMU;

        case drivers::blend_factor::constant_alpha:
            return GL_CONSTANT_ALPHA_EMU;

        case drivers::blend_factor::one_minus_constant_alpha:
            return GL_ONE_MINUS_CONSTANT_ALPHA_EMU;

        default:
            break;
        }

        return GL_ONE_EMU;
    }

    bool is_valid_gl_emu_func(const std::uint32_t func) {
        return ((func == GL_NEVER_EMU) || (func == GL_ALWAYS_EMU) || (func == GL_GREATER_EMU) || (func == GL_GEQUAL_EMU) ||
            (func == GL_LESS_EMU) || (func == GL_LEQUAL_EMU) || (func == GL_EQUAL_EMU) || (func == GL_NOTEQUAL_EMU));
    }

    bool assign_vertex_attrib_gles(gles_vertex_attrib &attrib, std::int32_t size, std::uint32_t type, std::int32_t stride, std::uint32_t offset, std::uint32_t buffer_obj) {
        drivers::data_format temp;
        if (!gl_enum_to_drivers_data_format(type, temp)) {
            return false;
        }

        attrib.data_type_ = type;
        attrib.offset_ = static_cast<std::uint32_t>(offset);
        attrib.size_ = size;
        attrib.stride_ = stride;
        attrib.buffer_obj_ = buffer_obj;

        return true;
    }

    bool egl_context_es_shared::prepare_for_clear(drivers::graphics_driver *driver, egl_controller &controller) {
        flush_state_changes();
        return true;    
    }

    void egl_context_es_shared::flush_to_driver(egl_controller &controller, drivers::graphics_driver *drv, const bool is_frame_swap_flush) {
        drivers::graphics_command_builder transfer_builder;
        vertex_buffer_pusher_.flush(transfer_builder);
        index_buffer_pusher_.flush(transfer_builder);

        drivers::command_list retrieved = transfer_builder.retrieve_command_list();
        drv->submit_command_list(retrieved);

        flush_state_changes();
        retrieved = cmd_builder_.retrieve_command_list();

        drv->submit_command_list(retrieved);
        init_context_state();

        // Vertex buffer bindings are host state too, and another context's batch may run before the next one.
        attrib_changed_ = true;

        if (is_frame_swap_flush) {
            vertex_buffer_pusher_.done_frame();
            index_buffer_pusher_.done_frame();
        }
    }

    void egl_context_es_shared::on_surface_changed(eka2l1::drivers::graphics_driver *driver, egl_surface *prev_read, egl_surface *prev_draw) {
        // Rebind viewport
        viewport_bl_.top = eka2l1::vec2(0, 0);
        viewport_bl_.size = eka2l1::vec2(-1, -1);

        scissor_bl_.top = eka2l1::vec2(0, 0);
        scissor_bl_.size = eka2l1::vec2(-1, -1);

        // A context that has never flushed has no state prefix, yet another context may have changed the shared host pipeline.
        if (draw_surface_ && read_surface_) {
            init_context_state();
        }
    }

    void egl_context_es_shared::flush_state_changes() {
        make_object_issuer();
        while (!texture_update_list_.empty()) {
            gles_driver_texture *tex = E_LOFF(texture_update_list_.first()->deque(), gles_driver_texture, update_link_);
            tex->update();
        }

        // Beside texture parameters still being submitted directly. This is the best for now. 
        if (state_change_tracker_ == 0) {
            return;
        }

        if (state_change_tracker_ & STATE_CHANGED_CULL_FACE) {
            cmd_builder_.set_cull_face(active_cull_face_);
        }

        if (state_change_tracker_ & STATE_CHANGED_SCISSOR_RECT) {
            if (scissor_bl_.size == eka2l1::vec2(-1, -1)) {
                scissor_bl_.size = draw_surface_->dimension_;
            }
            eka2l1::rect scissor_bl_scaled = scissor_bl_;
            scissor_bl_scaled.scale(draw_surface_->current_scale_);
            scissor_bl_scaled.size.y *= -1;

            cmd_builder_.clip_rect(scissor_bl_scaled);
        }

        if (state_change_tracker_ & STATE_CHANGED_FRONT_FACE_RULE) {
            cmd_builder_.set_front_face_rule(active_front_face_rule_);
        }

        if (state_change_tracker_ & STATE_CHANGED_VIEWPORT_RECT) {
            if (viewport_bl_.size == eka2l1::vec2(-1, -1)) {
                viewport_bl_.size = draw_surface_->dimension_;
            }
            eka2l1::rect viewport_transformed = viewport_bl_;

            // Make viewport bottom left
            viewport_transformed.scale(draw_surface_->current_scale_);
            viewport_transformed.size.y *= -1;

            cmd_builder_.set_viewport(viewport_transformed);
        }

        if (state_change_tracker_ & STATE_CHANGED_COLOR_MASK) {
            cmd_builder_.set_color_mask(color_mask_);
        }

        if (state_change_tracker_ & STATE_CHANGED_DEPTH_BIAS) {    
            cmd_builder_.set_depth_bias(polygon_offset_units_, 1.0, polygon_offset_factor_);
        }

        if (state_change_tracker_ & STATE_CHANGED_STENCIL_MASK_FRONT) {
            cmd_builder_.set_stencil_mask(drivers::rendering_face::front, stencil_mask_front_);
        }

        if (state_change_tracker_ & STATE_CHANGED_STENCIL_MASK_BACK) {
            cmd_builder_.set_stencil_mask(drivers::rendering_face::back, stencil_mask_back_);
        }

        if (state_change_tracker_ & STATE_CHANGED_BLEND_FACTOR) {
            cmd_builder_.blend_formula(blend_equation_rgb_, blend_equation_a_, source_blend_factor_rgb_, dest_blend_factor_rgb_,
                source_blend_factor_a_, dest_blend_factor_a_);
        }

        if (state_change_tracker_ & STATE_CHANGED_LINE_WIDTH) {    
            cmd_builder_.set_line_width(line_width_);
        }

        if (state_change_tracker_ & STATE_CHANGED_DEPTH_MASK) {    
            cmd_builder_.set_depth_mask(depth_mask_);
        }

        if (state_change_tracker_ & STATE_CHANGED_DEPTH_PASS_COND) {
            drivers::condition_func func;
            cond_func_from_gl_enum(depth_func_, func);

            cmd_builder_.set_depth_pass_condition(func);
        }

        if (state_change_tracker_ & STATE_CHANGED_DEPTH_RANGE) {
            cmd_builder_.set_depth_range(depth_range_min_, depth_range_max_);
        }

        if (state_change_tracker_ & STATE_CHANGED_STENCIL_FUNC_FRONT) {
            drivers::condition_func stencil_func_drv;
            cond_func_from_gl_enum(stencil_func_front_, stencil_func_drv);

            cmd_builder_.set_stencil_pass_condition(drivers::rendering_face::front, stencil_func_drv,
                stencil_func_ref_front_, stencil_func_mask_front_);
        }
        
        if (state_change_tracker_ & STATE_CHANGED_STENCIL_FUNC_BACK) {
            drivers::condition_func stencil_func_drv;
            cond_func_from_gl_enum(stencil_func_back_, stencil_func_drv);

            cmd_builder_.set_stencil_pass_condition(drivers::rendering_face::back, stencil_func_drv,
                stencil_func_ref_back_, stencil_func_mask_back_);
        }

        if (state_change_tracker_ & STATE_CHANGED_STENCIL_OP_FRONT) {
            drivers::stencil_action stencil_action_fail_drv, stencil_action_depth_fail_drv, stencil_action_depth_pass_drv;
            stencil_action_from_gl_enum(stencil_fail_action_front_, stencil_action_fail_drv);
            stencil_action_from_gl_enum(stencil_depth_fail_action_front_, stencil_action_depth_fail_drv);
            stencil_action_from_gl_enum(stencil_depth_pass_action_front_, stencil_action_depth_pass_drv);
    
            cmd_builder_.set_stencil_action(drivers::rendering_face::front, stencil_action_fail_drv,
                stencil_action_depth_fail_drv, stencil_action_depth_pass_drv);
        }
        
        if (state_change_tracker_ & STATE_CHANGED_STENCIL_OP_BACK) {
            drivers::stencil_action stencil_action_fail_drv, stencil_action_depth_fail_drv, stencil_action_depth_pass_drv;
            stencil_action_from_gl_enum(stencil_fail_action_back_, stencil_action_fail_drv);
            stencil_action_from_gl_enum(stencil_depth_fail_action_back_, stencil_action_depth_fail_drv);
            stencil_action_from_gl_enum(stencil_depth_pass_action_back_, stencil_action_depth_pass_drv);
    
            cmd_builder_.set_stencil_action(drivers::rendering_face::back, stencil_action_fail_drv,
                stencil_action_depth_fail_drv, stencil_action_depth_pass_drv);
        }

        if (state_change_tracker_ & STATE_CHANGED_BLEND_COLOUR) {
            cmd_builder_.set_blend_colour(blend_colour_);
        }

        state_change_tracker_ = 0;
    }

    void egl_context_es_shared::init_context_state() {
        cmd_builder_.bind_bitmap(draw_surface_->handle_, read_surface_->handle_);
        cmd_builder_.set_cull_face(active_cull_face_);
        cmd_builder_.set_front_face_rule(active_front_face_rule_);
        cmd_builder_.set_color_mask(color_mask_);
        cmd_builder_.set_stencil_mask(drivers::rendering_face::front, stencil_mask_front_);
        cmd_builder_.set_stencil_mask(drivers::rendering_face::back, stencil_mask_back_);
        cmd_builder_.set_blend_colour(blend_colour_);

        drivers::condition_func depth_func_drv;
        cond_func_from_gl_enum(depth_func_, depth_func_drv);

        drivers::condition_func stencil_func_drv_front;
        drivers::condition_func stencil_func_drv_back;
        cond_func_from_gl_enum(stencil_func_front_, stencil_func_drv_front);
        cond_func_from_gl_enum(stencil_func_back_, stencil_func_drv_back);

        drivers::stencil_action stencil_action_fail_drv_front, stencil_action_depth_fail_drv_front, stencil_action_depth_pass_drv_front,
            stencil_action_fail_drv_back, stencil_action_depth_fail_drv_back, stencil_action_depth_pass_drv_back;
        stencil_action_from_gl_enum(stencil_fail_action_front_, stencil_action_fail_drv_front);
        stencil_action_from_gl_enum(stencil_depth_fail_action_front_, stencil_action_depth_fail_drv_front);
        stencil_action_from_gl_enum(stencil_depth_pass_action_front_, stencil_action_depth_pass_drv_front);
        stencil_action_from_gl_enum(stencil_fail_action_back_, stencil_action_fail_drv_back);
        stencil_action_from_gl_enum(stencil_depth_fail_action_back_, stencil_action_depth_fail_drv_back);
        stencil_action_from_gl_enum(stencil_depth_pass_action_back_, stencil_action_depth_pass_drv_back);

        cmd_builder_.set_depth_pass_condition(depth_func_drv);
        cmd_builder_.set_depth_mask(depth_mask_);
        cmd_builder_.blend_formula(blend_equation_rgb_, blend_equation_a_, source_blend_factor_rgb_, dest_blend_factor_rgb_,
            source_blend_factor_a_, dest_blend_factor_a_);

        cmd_builder_.set_line_width(line_width_);
        cmd_builder_.set_depth_bias(polygon_offset_units_, 1.0, polygon_offset_factor_);
        cmd_builder_.set_depth_range(depth_range_min_, depth_range_max_);
        cmd_builder_.set_stencil_pass_condition(drivers::rendering_face::front, stencil_func_drv_front,
            stencil_func_ref_front_, stencil_func_mask_front_);
        cmd_builder_.set_stencil_pass_condition(drivers::rendering_face::back, stencil_func_drv_back,
            stencil_func_ref_back_, stencil_func_mask_back_);
        cmd_builder_.set_stencil_action(drivers::rendering_face::front, stencil_action_fail_drv_front,
            stencil_action_depth_fail_drv_front, stencil_action_depth_pass_drv_front);
        cmd_builder_.set_stencil_action(drivers::rendering_face::back, stencil_action_fail_drv_back,
            stencil_action_depth_fail_drv_back, stencil_action_depth_pass_drv_back);

        cmd_builder_.set_feature(drivers::graphics_feature::blend,
            (non_shader_statuses_ & NON_SHADER_STATE_BLEND_ENABLE) && !(non_shader_statuses_ & NON_SHADER_STATE_COLOR_LOGIC_OP_ENABLE));
        cmd_builder_.set_feature(drivers::graphics_feature::clipping, non_shader_statuses_ & NON_SHADER_STATE_SCISSOR_ENABLE);
        cmd_builder_.set_feature(drivers::graphics_feature::cull, non_shader_statuses_ & NON_SHADER_STATE_CULL_FACE_ENABLE);
        cmd_builder_.set_feature(drivers::graphics_feature::depth_test, non_shader_statuses_ & NON_SHADER_STATE_DEPTH_TEST_ENABLE);
        cmd_builder_.set_feature(drivers::graphics_feature::dither, non_shader_statuses_ & NON_SHADER_STATE_DITHER);
        cmd_builder_.set_feature(drivers::graphics_feature::line_smooth, non_shader_statuses_ & NON_SHADER_STATE_LINE_SMOOTH);
        cmd_builder_.set_feature(drivers::graphics_feature::multisample, non_shader_statuses_ & NON_SHADER_STATE_MULTISAMPLE);
        cmd_builder_.set_feature(drivers::graphics_feature::polygon_offset_fill, non_shader_statuses_ & NON_SHADER_STATE_POLYGON_OFFSET_FILL);
        cmd_builder_.set_feature(drivers::graphics_feature::sample_alpha_to_coverage, non_shader_statuses_ & NON_SHADER_STATE_SAMPLE_ALPHA_TO_COVERAGE);
        cmd_builder_.set_feature(drivers::graphics_feature::sample_alpha_to_one, non_shader_statuses_ & NON_SHADER_STATE_SAMPLE_ALPHA_TO_ONE);
        cmd_builder_.set_feature(drivers::graphics_feature::sample_coverage, non_shader_statuses_ & NON_SHADER_STATE_SAMPLE_COVERAGE);
        cmd_builder_.set_feature(drivers::graphics_feature::stencil_test, non_shader_statuses_ & NON_SHADER_STATE_STENCIL_TEST_ENABLE);

        if (viewport_bl_.size == eka2l1::vec2(-1, -1)) {
            viewport_bl_.size = draw_surface_->dimension_;
        }
    
        if (scissor_bl_.size == eka2l1::vec2(-1, -1)) {
            scissor_bl_.size = draw_surface_->dimension_;
        }

        eka2l1::rect viewport_transformed = viewport_bl_;
        eka2l1::rect clip_rect_transformed = scissor_bl_;

        viewport_transformed.scale(draw_surface_->current_scale_);
        viewport_transformed.size.y *= -1;

        // Scale and make scissor bottom left.
        clip_rect_transformed.scale(draw_surface_->current_scale_);
        clip_rect_transformed.size.y *= -1;

        cmd_builder_.clip_rect(clip_rect_transformed);
        cmd_builder_.set_viewport(viewport_transformed);
        
        // Some games have 0 alphas in some situation!
        // TODO: This is hack definitely. So removal is ideal.
        switch (draw_surface_->backed_screen_->disp_mode) {
        case epoc::display_mode::color16m:
        case epoc::display_mode::color16mu:
        case epoc::display_mode::color16ma:
            cmd_builder_.set_swizzle(draw_surface_->handle_, drivers::channel_swizzle::red, drivers::channel_swizzle::green,
                drivers::channel_swizzle::blue, drivers::channel_swizzle::one);

            break;

        default:
            break;
        }
    }

    void egl_context_es_shared::snapshot_state(kernel::state_archive &ar) {
        egl_context::snapshot_state(ar);

        ar(clear_color_, clear_depth_, clear_stencil_, active_texture_unit_, binded_array_buffer_handle_,
            binded_element_array_buffer_handle_, active_cull_face_, active_front_face_rule_, source_blend_factor_rgb_,
            dest_blend_factor_rgb_, source_blend_factor_a_, dest_blend_factor_a_, blend_equation_rgb_, blend_equation_a_,
            viewport_bl_, scissor_bl_, line_width_, non_shader_statuses_, state_change_tracker_, color_mask_,
            stencil_mask_front_, stencil_mask_back_, depth_mask_, depth_func_, stencil_func_front_,
            stencil_func_mask_front_, stencil_func_ref_front_, stencil_fail_action_front_,
            stencil_depth_fail_action_front_, stencil_depth_pass_action_front_, stencil_func_back_,
            stencil_func_mask_back_, stencil_func_ref_back_, stencil_fail_action_back_, stencil_depth_fail_action_back_,
            stencil_depth_pass_action_back_, polygon_offset_factor_, polygon_offset_units_, pack_alignment_,
            unpack_alignment_, depth_range_min_, depth_range_max_, blend_colour_);

        if (ar.loading()) {
            attrib_changed_ = true;
        }
    }

    void gles_driver_texture::snapshot_state(kernel::state_archive &ar) {
        ar(internal_format_, min_filter_, mag_filter_, wrap_s_, wrap_t_, max_anisotrophy_, current_scale_,
            auto_regen_mipmap_, mipmap_gened_, images_, size_, texture_type_);
    }

    bool gles_driver_texture::finish_restore(drivers::graphics_driver *driver) {
        update_link_.deque();
        change_flags_ = 0;

        if (driver_handle_) {
            change_flags_ = FLAG_MIN_FILTER_CHANGED | FLAG_MAG_FILTER_CHANGED | FLAG_WRAP_S_CHANGED | FLAG_WRAP_T_CHANGED;
            namespace_.texture_update_list_.push(&update_link_);
        }

        return true;
    }

    void gles_driver_buffer::snapshot_state(kernel::state_archive &ar) {
        ar(data_size_, index_data_, was_bound_);
    }

    void egl_context_es_shared::destroy(drivers::graphics_driver *driver, drivers::graphics_command_builder &builder) {
        if (namespace_.use_count() > 1) {
            // Shared objects outlive this context until the last context sharing them is destroyed.
            if (namespace_->issuer_ == this) {
                namespace_->issuer_ = nullptr;
            }
        } else {
            make_object_issuer();

            for (auto &obj: objects_) {
                if (obj) {
                    obj.reset();
                }
            }

            buffers_.clear();

            while (!texture_pools_2d_.empty()) {
                drivers::handle h = texture_pools_2d_.top();
                builder.destroy(h);

                texture_pools_2d_.pop();
            }

            while (!texture_pools_cube_.empty()) {
                drivers::handle h = texture_pools_cube_.top();
                builder.destroy(h);

                texture_pools_cube_.pop();
            }

            while (!buffer_pools_.empty()) {
                drivers::handle h = buffer_pools_.top();
                builder.destroy(h);

                buffer_pools_.pop();
            }
        }

        vertex_buffer_pusher_.destroy(builder);
        index_buffer_pusher_.destroy(builder);

        egl_context::destroy(driver, builder);
    }

    std::uint32_t get_gl_attrib_stride(const gles_vertex_attrib &attrib) {
        std::uint32_t stride = attrib.stride_;
        if (!stride) {
            switch (attrib.data_type_) {
            case GL_BYTE_EMU:
            case GL_UNSIGNED_BYTE_EMU:
                stride = 1;
                break;

            case GL_SHORT_EMU:
            case GL_UNSIGNED_SHORT_EMU:
                stride = 2;
                break;

            case GL_FLOAT_EMU:
                stride = 4;
                break;

            case GL_FIXED_EMU:
                stride = 4;
                break;

            default:
                return 0;
            }

            stride *= attrib.size_;
        }

        return stride;
    }

    egl_context_es_shared::egl_context_es_shared(std::shared_ptr<gles_object_namespace> shared_namespace)
        : egl_context()
        , clear_depth_(1.0f)
        , clear_stencil_(0)
        , active_texture_unit_(0)
        , binded_array_buffer_handle_(0)
        , binded_element_array_buffer_handle_(0)
        , active_cull_face_(drivers::rendering_face::back)
        , active_front_face_rule_(drivers::rendering_face_determine_rule::vertices_counter_clockwise)
        , source_blend_factor_rgb_(drivers::blend_factor::one)
        , dest_blend_factor_rgb_(drivers::blend_factor::zero)
        , source_blend_factor_a_(drivers::blend_factor::one)
        , dest_blend_factor_a_(drivers::blend_factor::zero)
        , blend_equation_rgb_(drivers::blend_equation::add)
        , blend_equation_a_(drivers::blend_equation::add)
        , namespace_(shared_namespace ? std::move(shared_namespace) : std::make_shared<gles_object_namespace>())
        , objects_(namespace_->objects_)
        , buffers_(namespace_->buffers_)
        , texture_pools_2d_(namespace_->texture_pools_2d_)
        , texture_pools_cube_(namespace_->texture_pools_cube_)
        , buffer_pools_(namespace_->buffer_pools_)
        , viewport_bl_(eka2l1::vec2(0, 0), eka2l1::vec2(0, 0))
        , scissor_bl_(eka2l1::vec2(0, 0), eka2l1::vec2(0, 0))
        , line_width_(1.0f)
        , non_shader_statuses_(0)
        , state_change_tracker_(0)
        , color_mask_(0b1111)
        , stencil_mask_front_(0xFFFFFFFF)
        , stencil_mask_back_(0xFFFFFFFF)
        , depth_mask_(0xFFFFFFFF)
        , depth_func_(GL_LESS_EMU)
        , stencil_func_front_(GL_ALWAYS_EMU)
        , stencil_func_mask_front_(0xFFFFFFFF)
        , stencil_func_ref_front_(0)
        , stencil_fail_action_front_(GL_KEEP_EMU)
        , stencil_depth_fail_action_front_(GL_KEEP_EMU)
        , stencil_depth_pass_action_front_(GL_KEEP_EMU)
        , stencil_func_back_(GL_ALWAYS_EMU)
        , stencil_func_mask_back_(0xFFFFFFFF)
        , stencil_func_ref_back_(0)
        , stencil_fail_action_back_(GL_KEEP_EMU)
        , stencil_depth_fail_action_back_(GL_KEEP_EMU)
        , stencil_depth_pass_action_back_(GL_KEEP_EMU)
        , polygon_offset_factor_(0.0f)
        , polygon_offset_units_(0.0f)
        , pack_alignment_(4)
        , unpack_alignment_(4)
        , depth_range_min_(0.0f)
        , depth_range_max_(1.0f)
        , attrib_changed_(false)
        , texture_update_list_(namespace_->texture_update_list_) {
        clear_color_[0] = 0.0f;
        clear_color_[1] = 0.0f;
        clear_color_[2] = 0.0f;
        clear_color_[3] = 0.0f;

        // Gives the share group a context to record into before any GL call has selected one.
        if (!namespace_->issuer_) {
            namespace_->issuer_ = this;
        }
    }

    gles_driver_object::gles_driver_object(egl_context_es_shared &ctx)
        : namespace_(*ctx.namespace_)
        , driver_handle_(0) {
    }

    egl_context_es_shared &gles_driver_object::context() {
        return *namespace_.issuer_;
    }

    gles_driver_texture::~gles_driver_texture() {
        if (driver_handle_ != 0) {
            namespace_.return_handle_to_pool(GLES_OBJECT_TEXTURE, driver_handle_, static_cast<int>(texture_type_));
        }

        for (gles_driver_texture_observer *observer: texture_observers_) {
            observer->on_texture_destruction(this);
        }

        update_link_.deque();
    }
    
    gles_driver_buffer::~gles_driver_buffer() {
        if (driver_handle_ != 0) {
            namespace_.return_handle_to_pool(GLES_OBJECT_BUFFER, driver_handle_);
        }
    }

    gles_driver_texture::gles_driver_texture(egl_context_es_shared &ctx)
        : gles_driver_object(ctx)
        , internal_format_(0)
        , min_filter_(GL_NEAREST_MIPMAP_LINEAR_EMU)
        , mag_filter_(GL_LINEAR_EMU)
        , wrap_s_(GL_REPEAT_EMU)
        , wrap_t_(GL_REPEAT_EMU)
        , auto_regen_mipmap_(false)
        , mipmap_gened_(false)
        , texture_type_(GLES_DRIVER_TEXTURE_TYPE_NONE)
        , max_anisotrophy_(-1.0f)
        , current_scale_(1.0f)
        , change_flags_(0) {
    }

    void gles_driver_texture::set_min_filter(const std::uint32_t min_filter) {
        if (min_filter_ != min_filter) {
            min_filter_ = min_filter;
            if (change_flags_ == 0) {
                namespace_.texture_update_list_.push(&update_link_);
            }
            change_flags_ |= FLAG_MIN_FILTER_CHANGED;
        }
    }

    void gles_driver_texture::set_mag_filter(const std::uint32_t mag_filter) {
        if (mag_filter_ != mag_filter) {
            mag_filter_ = mag_filter;
            if (change_flags_ == 0) {
                namespace_.texture_update_list_.push(&update_link_);
            }
            change_flags_ |= FLAG_MAG_FILTER_CHANGED;
        }
    }

    void gles_driver_texture::set_wrap_t(const std::uint32_t wrap_t) {
        if (wrap_t_ != wrap_t) {
            wrap_t_ = wrap_t;
            if (change_flags_ == 0) {
                namespace_.texture_update_list_.push(&update_link_);
            }
            change_flags_ |= FLAG_WRAP_T_CHANGED;
        }
    }

    void gles_driver_texture::set_wrap_s(const std::uint32_t wrap_s) {
        if (wrap_s_ != wrap_s) {
            wrap_s_ = wrap_s;
            if (change_flags_ == 0) {
                namespace_.texture_update_list_.push(&update_link_);
            }
            change_flags_ |= FLAG_WRAP_S_CHANGED;
        }
    }

    void gles_driver_texture::update() {
        if (change_flags_ & FLAG_MIN_FILTER_CHANGED) {
            drivers::filter_option opt;
            if (gl_enum_to_min_filter(min_filter_, opt)) {
                context().cmd_builder_.set_texture_filter(driver_handle_, true, opt);
            }
        }

        if (change_flags_ & FLAG_MAG_FILTER_CHANGED) {
            drivers::filter_option opt;
            if (gl_enum_to_mag_filter(mag_filter_, opt)) {
                context().cmd_builder_.set_texture_filter(driver_handle_, false, opt);
            }
        }

        if (change_flags_ & FLAG_WRAP_S_CHANGED) {
            drivers::addressing_option opt_s;
            gl_enum_to_addressing_option(wrap_s_, opt_s);

            context().cmd_builder_.set_texture_addressing_mode(driver_handle_, drivers::addressing_direction::s, opt_s);
        }

        if (change_flags_ & FLAG_WRAP_T_CHANGED) {
            drivers::addressing_option opt_t;
            gl_enum_to_addressing_option(wrap_t_, opt_t);

            context().cmd_builder_.set_texture_addressing_mode(driver_handle_, drivers::addressing_direction::t, opt_t);
        }

        change_flags_ = 0;
    }

    std::uint32_t gles_driver_texture::try_bind(const std::uint32_t type) {
        gles_driver_texture_type ttype = GLES_DRIVER_TEXTURE_TYPE_NONE;
        switch (type) {
        case GL_TEXTURE_2D_EMU:
            ttype = GLES_DRIVER_TEXTURE_TYPE_2D;
            break;

        case GL_TEXTURE_CUBE_MAP_EMU:
            ttype = GLES_DRIVER_TEXTURE_TYPE_CUBE;
            break;

        default:
            return GL_INVALID_ENUM;
        }

        if (texture_type_ == GLES_DRIVER_TEXTURE_TYPE_NONE) {
            texture_type_ = ttype;
            return 0;
        }

        if (texture_type_ != ttype) {
            return GL_INVALID_OPERATION;
        }

        return 0;
    }

    std::uint32_t gles_driver_texture::target_matched(const std::uint32_t type) {
        if (texture_type_ == GLES_DRIVER_TEXTURE_TYPE_NONE) {
            return GL_INVALID_OPERATION;
        }

        gles_driver_texture_type ttype = GLES_DRIVER_TEXTURE_TYPE_NONE;
        switch (type) {
        case GL_TEXTURE_2D_EMU:
            ttype = GLES_DRIVER_TEXTURE_TYPE_2D;
            break;

        case GL_TEXTURE_CUBE_MAP_EMU:
            ttype = GLES_DRIVER_TEXTURE_TYPE_CUBE;
            break;

        default:
            return GL_INVALID_ENUM;
        }

        if (texture_type_ != ttype) {
            return GL_INVALID_OPERATION;
        }

        return 0;
    }

    void gles_driver_texture::try_upscale() {
        float scale = context().draw_surface_->backed_screen_->display_scale_factor;

        if (!driver_handle_) {
            current_scale_ = scale;
            return;
        }

        if (current_scale_ == scale) {
            return;
        }

        current_scale_ = scale;
        for (auto &[key, image] : images_) {
            if (key.second == 0) {
                image.scale = scale;
            }
        }

        drivers::texture_format internal_format_driver;
        drivers::texture_format format_driver;
        drivers::texture_data_type dtype;
        drivers::channel_swizzles swizzles;

        eka2l1::vec2 size_upscaled = size_ * current_scale_;

        // In assumption no one actually use GL_BGRA as their FB base format (it's not allowed to anyway)
        get_data_type_to_upload(internal_format_driver, format_driver, dtype, swizzles, internal_format_, 0, false);

        if (texture_type_ == GLES_DRIVER_TEXTURE_TYPE_2D) {
            context().cmd_builder_.recreate_texture(driver_handle_, 2, 0, internal_format_driver, internal_format_driver,
                drivers::texture_data_type::ubyte, nullptr, 0, eka2l1::vec3(size_upscaled.x, size_upscaled.y, 0), 0,
                context().unpack_alignment_);
        } else {
            for (std::uint32_t i = 0; i < 6; i++) {
                context().cmd_builder_.recreate_texture(driver_handle_, 4 + i, 0, internal_format_driver, internal_format_driver,
                    drivers::texture_data_type::ubyte, nullptr, 0, eka2l1::vec3(size_upscaled.x, size_upscaled.y, 0), 0,
                    context().unpack_alignment_);
            }
        }
    }

    void gles_driver_texture::sync_parameters_with_driver() {
        if (!driver_handle_) {
            return;
        }

        drivers::addressing_option opt_s, opt_t;
        gl_enum_to_addressing_option(wrap_s_, opt_s);
        gl_enum_to_addressing_option(wrap_t_, opt_t);

        context().cmd_builder_.set_texture_addressing_mode(driver_handle_, drivers::addressing_direction::s, opt_s);
        context().cmd_builder_.set_texture_addressing_mode(driver_handle_, drivers::addressing_direction::t, opt_t);

        drivers::filter_option fil_mag, fil_min;
        gl_enum_to_mag_filter(mag_filter_, fil_mag);
        gl_enum_to_min_filter(min_filter_, fil_min);

        context().cmd_builder_.set_texture_filter(driver_handle_, true, fil_min);
        context().cmd_builder_.set_texture_filter(driver_handle_, false, fil_mag);
    }

    void gles_driver_texture::add_texture_observer(gles_driver_texture_observer *observer) {
        if (std::find(texture_observers_.begin(), texture_observers_.end(), observer) == texture_observers_.end()) {
            texture_observers_.push_back(observer);
        }
    }

    void gles_driver_texture::remove_texture_observer(gles_driver_texture_observer *observer) {
        auto ite = std::find(texture_observers_.begin(), texture_observers_.end(), observer);
        if (ite != texture_observers_.end()) {
            texture_observers_.erase(ite);
        }
    }

    gles_driver_buffer::gles_driver_buffer(egl_context_es_shared &ctx)
        : gles_driver_object(ctx)
        , data_size_(0) {
    }

    void gles_driver_buffer::assign_index_data(const std::uint32_t target, const void *data, const std::uint32_t size) {
        if (target != GL_ELEMENT_ARRAY_BUFFER_EMU) {
            index_data_.clear();
            return;
        }

        const std::uint8_t *data_bytes = reinterpret_cast<const std::uint8_t *>(data);
        if (data_bytes) {
            index_data_.assign(data_bytes, data_bytes + size);
        } else {
            index_data_.assign(size, 0);
        }
    }

    void gles_driver_buffer::update_index_data(const std::uint32_t offset, const void *data, const std::uint32_t size) {
        if (data && (index_data_.size() == data_size_) && (offset <= data_size_) && (size <= data_size_ - offset)) {
            std::memcpy(index_data_.data() + offset, data, size);
        }
    }

    std::int32_t gles_driver_buffer::max_index(const std::uint32_t offset, const std::int32_t count, const std::uint32_t index_type) const {
        const std::size_t index_size = (index_type == GL_UNSIGNED_SHORT_EMU) ? 2 : 1;
        if ((count <= 0) || (index_data_.size() != data_size_) || (offset > index_data_.size())
            || (static_cast<std::size_t>(count) > (index_data_.size() - offset) / index_size)) {
            return -1;
        }

        std::int32_t result = 0;
        for (std::int32_t i = 0; i < count; i++) {
            std::uint16_t index = 0;
            std::memcpy(&index, index_data_.data() + offset + i * index_size, index_size);
            result = common::max(result, static_cast<std::int32_t>(index));
        }

        return result;
    }

    std::uint32_t egl_context_es_shared::generate_buffer() {
        std::uint32_t name = 1;
        while (buffers_.find(name) != buffers_.end()) {
            ++name;
        }
        buffers_.emplace(name, std::make_unique<gles_driver_buffer>(*this));
        return name;
    }

    bool egl_context_es_shared::is_buffer(const std::uint32_t name) const {
        const auto buffer = buffers_.find(name);
        return buffer != buffers_.end() && buffer->second->was_bound_;
    }

    std::uint32_t egl_context_es_shared::bind_buffer(const std::uint32_t target, const std::uint32_t name) {
        if ((target != GL_ARRAY_BUFFER_EMU) && (target != GL_ELEMENT_ARRAY_BUFFER_EMU)) {
            return GL_INVALID_ENUM;
        }

        if (name != 0) {
            auto &buffer = buffers_[name];
            if (!buffer) {
                buffer = std::make_unique<gles_driver_buffer>(*this);
            }
            buffer->was_bound_ = true;
        }

        if (target == GL_ARRAY_BUFFER_EMU) {
            binded_array_buffer_handle_ = name;
        } else {
            binded_element_array_buffer_handle_ = name;
        }
        return 0;
    }

    void egl_context_es_shared::delete_buffer(const std::uint32_t name) {
        if (name == 0 || buffers_.find(name) == buffers_.end()) {
            return;
        }
        if (binded_array_buffer_handle_ == name) {
            binded_array_buffer_handle_ = 0;
        }
        if (binded_element_array_buffer_handle_ == name) {
            binded_element_array_buffer_handle_ = 0;
        }
        on_buffer_deleted(name);
        attrib_changed_ = true;
        buffers_.erase(name);
    }

    gles_driver_buffer *egl_context_es_shared::binded_buffer(const bool is_array_buffer) {
        const auto name = is_array_buffer ? binded_array_buffer_handle_ : binded_element_array_buffer_handle_;
        const auto buffer = buffers_.find(name);
        return buffer == buffers_.end() ? nullptr : buffer->second.get();
    }

    void gles_object_namespace::return_handle_to_pool(const gles_object_type type, const drivers::handle h, const int subtype) {
        switch (type) {
        case GLES_OBJECT_BUFFER:
            buffer_pools_.push(h);
            break;

        case GLES_OBJECT_TEXTURE:
            if (static_cast<gles_driver_texture_type>(subtype) == GLES_DRIVER_TEXTURE_TYPE_2D) {
                texture_pools_2d_.push(h);
            } else {
                texture_pools_cube_.push(h);
            }
            break;

        default:
            break;
        }
    }

    bool egl_context_es_shared::retrieve_vertex_buffer_slot(std::vector<drivers::handle> &vertex_buffers_alloc, drivers::graphics_driver *drv,
        kernel::process *crr_process, const gles_vertex_attrib &attrib, const std::int32_t first_index, const std::int32_t vcount,
        std::uint32_t &res, int &offset, bool &attrib_not_persistent) {
        drivers::handle buffer_handle_drv = 0;
        bool unpredictable = false;
        std::int32_t first_index_real = first_index;

        if (first_index_real == -1) {
            unpredictable = true;
            first_index_real = 0;
        }

        if (attrib.buffer_obj_ == 0) {
            std::uint32_t stride = get_gl_attrib_stride(attrib);
            std::size_t total_buffer_size = stride * vcount;

            std::uint8_t *data_raw = eka2l1::ptr<std::uint8_t>(attrib.offset_ + stride * first_index_real).get(crr_process);
            if (!data_raw) {
                LOG_ERROR(HLE_DISPATCHER, "Unable to retrieve raw pointer of non-buffer binded attribute!");
                return false;
            }

            memory_system *mem = crr_process->get_kernel_object_owner()->get_memory_system();
            const std::uint32_t psize = static_cast<std::uint32_t>(mem->get_page_size());

            // Check continuity in case we can't predict the indicies
            if (unpredictable) {
                address offset_rounded = (attrib.offset_ + stride * first_index_real) / psize * psize;
                address unalign = (attrib.offset_ + stride * first_index_real) % psize;

                for (std::size_t i = 1; i < (total_buffer_size + psize + unalign - 1) / psize; i++) {
                    if (eka2l1::ptr<std::uint8_t>(static_cast<address>(offset_rounded + i * psize)).get(crr_process) != (data_raw - unalign + i * psize)) {
                        // Stop here. Of course this is in guess that game data should be in one continous chunk in host mem
                        total_buffer_size = common::min<std::size_t>(static_cast<std::size_t>(i * psize - unalign), total_buffer_size);
                        break;
                    }
                }
            }

            if (!vertex_buffer_pusher_.is_initialized()) {
                vertex_buffer_pusher_.initialize(common::MB(4));
            }

            std::size_t offset_big = 0;
            buffer_handle_drv = vertex_buffer_pusher_.push_buffer(drv, data_raw, total_buffer_size, offset_big);

            offset = static_cast<int>(offset_big);

            if (!attrib_not_persistent) {
                attrib_not_persistent = true;
            }
        } else {
            offset = static_cast<int>(attrib.offset_);
            if (first_index_real) {
                offset += first_index_real * get_gl_attrib_stride(attrib);
            }
            const auto buffer = buffers_.find(attrib.buffer_obj_);
            if (buffer == buffers_.end()) {
                return false;
            }

            buffer_handle_drv = buffer->second->handle_value();
        }

        auto ite = std::find(vertex_buffers_alloc.begin(), vertex_buffers_alloc.end(), buffer_handle_drv);
        if (ite != vertex_buffers_alloc.end()) {
            res = static_cast<std::uint32_t>(std::distance(vertex_buffers_alloc.begin(), ite));
            return true;
        }

        vertex_buffers_alloc.push_back(buffer_handle_drv);
        res = static_cast<std::uint32_t>(vertex_buffers_alloc.size() - 1);

        return true;
    }

    egl_context_es_shared *get_es_shared_active_context(system *sys) {
        if (!sys) {
            return nullptr;
        }

        dispatcher *dp = sys->get_dispatcher();
        if (!dp) {
            return nullptr;
        }

        kernel_system *kern = sys->get_kernel_system();
        if (!kern) {
            return nullptr;
        }

        kernel::thread *crr_thread = kern->crr_thread();
        if (!crr_thread) {
            return nullptr;
        }

        dispatch::egl_controller &controller = dp->get_egl_controller();
        kernel::uid crr_thread_uid = crr_thread->unique_id();

        egl_context *context = controller.current_context(crr_thread_uid);
        if (!context) {
            // GL error state belongs to a context; with none current there is nowhere to record it.
            return nullptr;
        }

        egl_context_es_shared *es_context = reinterpret_cast<egl_context_es_shared*>(context);
        if (context->context_type() != EGL_VG_CONTEXT) {
            es_context->make_object_issuer();
        }

        return es_context;
    }

    bool egl_context_es_shared::enable(const std::uint32_t feature) {
        switch (feature) {
        case GL_BLEND_EMU:
            non_shader_statuses_ |= egl_context_es_shared::NON_SHADER_STATE_BLEND_ENABLE;
            cmd_builder_.set_feature(drivers::graphics_feature::blend, !(non_shader_statuses_ & NON_SHADER_STATE_COLOR_LOGIC_OP_ENABLE));

            break;

        case GL_CULL_FACE_EMU:
            non_shader_statuses_ |= egl_context_es_shared::NON_SHADER_STATE_CULL_FACE_ENABLE;
            cmd_builder_.set_feature(drivers::graphics_feature::cull, true);

            break;

        case GL_DEPTH_TEST_EMU:
            non_shader_statuses_ |= egl_context_es_shared::NON_SHADER_STATE_DEPTH_TEST_ENABLE;
            cmd_builder_.set_feature(drivers::graphics_feature::depth_test, true);

            break;

        case GL_STENCIL_TEST_EMU:
            non_shader_statuses_ |= egl_context_es_shared::NON_SHADER_STATE_STENCIL_TEST_ENABLE;
            cmd_builder_.set_feature(drivers::graphics_feature::stencil_test, true);

            break;

        case GL_LINE_SMOOTH_EMU:
            non_shader_statuses_ |= egl_context_es_shared::NON_SHADER_STATE_LINE_SMOOTH;
            cmd_builder_.set_feature(drivers::graphics_feature::line_smooth, true);

            break;

        case GL_DITHER_EMU:
            non_shader_statuses_ |= egl_context_es_shared::NON_SHADER_STATE_DITHER;
            cmd_builder_.set_feature(drivers::graphics_feature::dither, true);

            break;

        case GL_SCISSOR_TEST_EMU:
            non_shader_statuses_ |= egl_context_es_shared::NON_SHADER_STATE_SCISSOR_ENABLE;
            cmd_builder_.set_feature(drivers::graphics_feature::clipping, true);

            break;

        case GL_SAMPLE_COVERAGE_EMU:
            non_shader_statuses_ |= egl_context_es_shared::NON_SHADER_STATE_SAMPLE_COVERAGE;
            cmd_builder_.set_feature(drivers::graphics_feature::sample_coverage, true);

            break;

        case GL_MULTISAMPLE_EMU:
            non_shader_statuses_ |= egl_context_es_shared::NON_SHADER_STATE_MULTISAMPLE;
            cmd_builder_.set_feature(drivers::graphics_feature::multisample, true);

            break;

        case GL_SAMPLE_ALPHA_TO_COVERAGE_EMU:
            non_shader_statuses_ |= egl_context_es_shared::NON_SHADER_STATE_SAMPLE_ALPHA_TO_COVERAGE;
            cmd_builder_.set_feature(drivers::graphics_feature::sample_alpha_to_coverage, true);

            break;

        case GL_SAMPLE_ALPHA_TO_ONE_EMU:
            non_shader_statuses_ |= egl_context_es_shared::NON_SHADER_STATE_SAMPLE_ALPHA_TO_ONE;
            cmd_builder_.set_feature(drivers::graphics_feature::sample_alpha_to_one, true);

            break;

        case GL_POLYGON_OFFSET_FILL_EMU:
            non_shader_statuses_ |= egl_context_es_shared::NON_SHADER_STATE_POLYGON_OFFSET_FILL;
            cmd_builder_.set_feature(drivers::graphics_feature::polygon_offset_fill, true);

            break;

        default:
            return false;
        }

        return true;
    }

    bool egl_context_es_shared::disable(const std::uint32_t feature) {
        switch (feature) {
        case GL_BLEND_EMU:
            non_shader_statuses_ &= ~egl_context_es_shared::NON_SHADER_STATE_BLEND_ENABLE;
            cmd_builder_.set_feature(drivers::graphics_feature::blend, false);

            break;

        case GL_CULL_FACE_EMU:
            non_shader_statuses_ &= ~egl_context_es_shared::NON_SHADER_STATE_CULL_FACE_ENABLE;
            cmd_builder_.set_feature(drivers::graphics_feature::cull, false);

            break;

        case GL_DEPTH_TEST_EMU:
            non_shader_statuses_ &= ~egl_context_es_shared::NON_SHADER_STATE_DEPTH_TEST_ENABLE;
            cmd_builder_.set_feature(drivers::graphics_feature::depth_test, false);

            break;

        case GL_STENCIL_TEST_EMU:
            non_shader_statuses_ &= ~egl_context_es_shared::NON_SHADER_STATE_STENCIL_TEST_ENABLE;
            cmd_builder_.set_feature(drivers::graphics_feature::stencil_test, false);

            break;

        case GL_LINE_SMOOTH_EMU:
            non_shader_statuses_ &= ~egl_context_es_shared::NON_SHADER_STATE_LINE_SMOOTH;
            cmd_builder_.set_feature(drivers::graphics_feature::line_smooth, false);

            break;

        case GL_DITHER_EMU:
            non_shader_statuses_ &= ~egl_context_es_shared::NON_SHADER_STATE_DITHER;
            cmd_builder_.set_feature(drivers::graphics_feature::dither, false);

            break;

        case GL_SCISSOR_TEST_EMU:
            non_shader_statuses_ &= ~egl_context_es_shared::NON_SHADER_STATE_SCISSOR_ENABLE;
            cmd_builder_.set_feature(drivers::graphics_feature::clipping, false);

            break;

        case GL_SAMPLE_COVERAGE_EMU:
            non_shader_statuses_ &= ~egl_context_es_shared::NON_SHADER_STATE_SAMPLE_COVERAGE;
            cmd_builder_.set_feature(drivers::graphics_feature::sample_coverage, false);

            break;

        case GL_MULTISAMPLE_EMU:
            non_shader_statuses_ &= ~egl_context_es_shared::NON_SHADER_STATE_MULTISAMPLE;
            cmd_builder_.set_feature(drivers::graphics_feature::multisample, false);

            break;

        case GL_SAMPLE_ALPHA_TO_COVERAGE_EMU:
            non_shader_statuses_ &= ~egl_context_es_shared::NON_SHADER_STATE_SAMPLE_ALPHA_TO_COVERAGE;
            cmd_builder_.set_feature(drivers::graphics_feature::sample_alpha_to_coverage, false);

            break;

        case GL_SAMPLE_ALPHA_TO_ONE_EMU:
            non_shader_statuses_ &= ~egl_context_es_shared::NON_SHADER_STATE_SAMPLE_ALPHA_TO_ONE;
            cmd_builder_.set_feature(drivers::graphics_feature::sample_alpha_to_one, false);
            break;

        case GL_POLYGON_OFFSET_FILL_EMU:
            non_shader_statuses_ &= ~egl_context_es_shared::NON_SHADER_STATE_POLYGON_OFFSET_FILL;
            cmd_builder_.set_feature(drivers::graphics_feature::polygon_offset_fill, false);

            break;

        default:
            return false;
        }

        return true;
    }

    bool egl_context_es_shared::is_enabled(const std::uint32_t feature, bool &enabled) {
        switch (feature) {
        case GL_BLEND_EMU:
            enabled = (non_shader_statuses_ & egl_context_es_shared::NON_SHADER_STATE_BLEND_ENABLE) ? 1 : 0;
            break;

        case GL_CULL_FACE_EMU:
            enabled = (non_shader_statuses_ & egl_context_es_shared::NON_SHADER_STATE_CULL_FACE_ENABLE) ? 1 : 0;
            break;

        case GL_DEPTH_TEST_EMU:
            enabled = (non_shader_statuses_ & egl_context_es_shared::NON_SHADER_STATE_DEPTH_TEST_ENABLE) ? 1 : 0;
            break;

        case GL_STENCIL_TEST_EMU:
            enabled = (non_shader_statuses_ & egl_context_es_shared::NON_SHADER_STATE_STENCIL_TEST_ENABLE) ? 1 : 0;
            break;

        case GL_LINE_SMOOTH_EMU:
            enabled = (non_shader_statuses_ & egl_context_es_shared::NON_SHADER_STATE_LINE_SMOOTH) ? 1 : 0;
            break;

        case GL_DITHER_EMU:
            enabled = (non_shader_statuses_ & egl_context_es_shared::NON_SHADER_STATE_DITHER) ? 1 : 0;
            break;

        case GL_SCISSOR_TEST_EMU:
            enabled = (non_shader_statuses_ & egl_context_es_shared::NON_SHADER_STATE_SCISSOR_ENABLE) ? 1 : 0;
            break;

        case GL_SAMPLE_COVERAGE_EMU:
            enabled = (non_shader_statuses_ & egl_context_es_shared::NON_SHADER_STATE_SAMPLE_COVERAGE) ? 1 : 0;
            break;

        case GL_MULTISAMPLE_EMU:
            enabled = (non_shader_statuses_ & egl_context_es_shared::NON_SHADER_STATE_MULTISAMPLE) ? 1 : 0;
            break;

        case GL_SAMPLE_ALPHA_TO_COVERAGE_EMU:
            enabled = (non_shader_statuses_ & egl_context_es_shared::NON_SHADER_STATE_SAMPLE_ALPHA_TO_COVERAGE) ? 1 : 0;
            break;

        case GL_SAMPLE_ALPHA_TO_ONE_EMU:
            enabled = (non_shader_statuses_ & egl_context_es_shared::NON_SHADER_STATE_SAMPLE_ALPHA_TO_ONE) ? 1 : 0;
            break;

        case GL_POLYGON_OFFSET_FILL_EMU:
            enabled = (non_shader_statuses_ & egl_context_es_shared::NON_SHADER_STATE_POLYGON_OFFSET_FILL) ? 1 : 0;
            break;

        default:
            return false;
        }

        return true;
    }
    
    template <typename T, typename U>
    static T convert_query_value(U value, bool normalized = false) {
        if constexpr (std::is_same_v<T, bool> || std::is_same_v<T, float>) {
            return static_cast<T>(value);
        } else {
            double converted = static_cast<double>(value);
            if constexpr (std::is_same_v<T, gl_fixed>) {
                converted *= 65536.0;
            } else if constexpr (std::is_floating_point_v<U>) {
                if (normalized) {
                    converted *= std::numeric_limits<std::int32_t>::max();
                }
                converted = std::round(converted);
            }
            return static_cast<T>(static_cast<std::int32_t>(std::clamp(converted,
                static_cast<double>(std::numeric_limits<std::int32_t>::min()),
                static_cast<double>(std::numeric_limits<std::int32_t>::max()))));
        }
    }

    template <typename T>
    bool get_data_impl(egl_context_es_shared *ctx, drivers::graphics_driver *drv, std::uint32_t pname, T *params, std::uint32_t scale_factor) {
        bool enabled = false;
        if (ctx->is_enabled(pname, enabled)) {
            *params = convert_query_value<T>(enabled);
            return true;
        }

        switch (pname) {
        case GL_DEPTH_WRITEMASK_EMU:
            *params = convert_query_value<T>(ctx->depth_mask_ != 0);
            break;

        case GL_DEPTH_FUNC_EMU:
            *params = static_cast<T>(ctx->depth_func_);
            break;

        case GL_DEPTH_RANGE_EMU:
            params[0] = convert_query_value<T>(ctx->depth_range_min_, true);
            params[1] = convert_query_value<T>(ctx->depth_range_max_, true);
            break;

        case GL_FRONT_FACE_EMU:
            *params = static_cast<T>(ctx->active_front_face_rule_ == drivers::rendering_face_determine_rule::vertices_clockwise
                ? GL_CLOCKWISE_EMU : GL_COUNTER_CLOCKWISE_EMU);
            break;

        case GL_SCISSOR_BOX_EMU: {
            const eka2l1::vec2 size = (ctx->scissor_bl_.size == eka2l1::vec2(-1, -1) && ctx->draw_surface_)
                ? ctx->draw_surface_->dimension_ : ctx->scissor_bl_.size;
            params[0] = convert_query_value<T>(ctx->scissor_bl_.top.x);
            params[1] = convert_query_value<T>(ctx->scissor_bl_.top.y);
            params[2] = convert_query_value<T>(size.x);
            params[3] = convert_query_value<T>(size.y);
            break;
        }

        case GL_POLYGON_OFFSET_FACTOR_EMU:
            *params = convert_query_value<T>(ctx->polygon_offset_factor_);
            break;

        case GL_POLYGON_OFFSET_UNITS_EMU:
            *params = convert_query_value<T>(ctx->polygon_offset_units_);
            break;

        case GL_ACTIVE_TEXTURE_EMU:
            *params = static_cast<T>(ctx->active_texture_unit_ + GL_TEXTURE0_EMU);
            break;

        case GL_ARRAY_BUFFER_BINDING_EMU:
            *params = static_cast<T>(ctx->binded_array_buffer_handle_);
            break;

        case GL_BLEND_DST_EMU:
            *params = static_cast<T>(driver_blend_factor_to_gl_enum(ctx->dest_blend_factor_rgb_));
            break;

        case GL_VIEWPORT_EMU: {
            const eka2l1::vec2 size = (ctx->viewport_bl_.size == eka2l1::vec2(-1, -1) && ctx->draw_surface_)
                ? ctx->draw_surface_->dimension_ : ctx->viewport_bl_.size;
            params[0] = convert_query_value<T>(ctx->viewport_bl_.top.x);
            params[1] = convert_query_value<T>(ctx->viewport_bl_.top.y);
            params[2] = convert_query_value<T>(size.x);
            params[3] = convert_query_value<T>(size.y);
            break;
        }

        case GL_BLEND_SRC_EMU:
            *params = static_cast<T>(driver_blend_factor_to_gl_enum(ctx->source_blend_factor_rgb_));
            break;

        case GL_COLOR_CLEAR_VALUE_EMU:
            params[0] = static_cast<T>(ctx->clear_color_[0] * scale_factor);
            params[1] = static_cast<T>(ctx->clear_color_[1] * scale_factor);
            params[2] = static_cast<T>(ctx->clear_color_[2] * scale_factor);
            params[3] = static_cast<T>(ctx->clear_color_[3] * scale_factor);
            break;

        case GL_COLOR_WRITEMASK_EMU:
            params[0] = convert_query_value<T>((ctx->color_mask_ & 1) != 0);
            params[1] = convert_query_value<T>((ctx->color_mask_ & 2) != 0);
            params[2] = convert_query_value<T>((ctx->color_mask_ & 4) != 0);
            params[3] = convert_query_value<T>((ctx->color_mask_ & 8) != 0);

            break;

        case GL_CULL_FACE_MODE_EMU:
            *params = static_cast<T>((ctx->active_cull_face_ == drivers::rendering_face::front) ? GL_FRONT_EMU : GL_BACK_EMU);
            break;

        case GL_DEPTH_CLEAR_EMU:
            *params = static_cast<T>(ctx->clear_depth_ * scale_factor);
            break;

        case GL_MAX_VIEWPORT_DIMS_EMU:
        case GL_MAX_TEXTURE_SIZE_EMU:
            // We clamp on this
            *params = static_cast<T>(GLES_EMU_MAX_TEXTURE_SIZE);
            break;

        case GL_SMOOTH_LINE_WIDTH_RANGE_EMU:
            params[0] = static_cast<T>(1);
            params[1] = static_cast<T>(1);
            break;

        case GL_MAX_TEXTURE_MAX_ANISOTROPHY_EMU: {
            float query_val = 1.0f;
            if (!drv->support_extension(drivers::graphics_driver_extension_anisotrophy_filtering)) {
                return false;
            }

            drv->query_extension_value(drivers::graphics_driver_extension_query_max_texture_max_anisotrophy, &query_val);
            *params = static_cast<T>(query_val);

            break;
        }

        case GL_UNPACK_ALIGNMENT_EMU:
            *params = static_cast<T>(ctx->unpack_alignment_);
            break;

        case GL_PACK_ALIGNMENT_EMU:
            *params = static_cast<T>(ctx->pack_alignment_);
            break;

        case GL_ELEMENT_ARRAY_BUFFER_BINDING_EMU:
            *params = static_cast<T>(ctx->binded_element_array_buffer_handle_);
            break;

        case GL_NUM_COMPRESSED_TEXTURE_FORMATS_EMU:
            *params = convert_query_value<T>(GLES_EMU_COMPRESSED_TEX_FORMAT_COUNT);
            break;

        case GL_COMPRESSED_TEXTURE_FORMATS_EMU:
            for (std::size_t i = 0; i < GLES_EMU_COMPRESSED_TEX_FORMAT_COUNT; ++i) {
                params[i] = static_cast<T>(GLES_EMU_COMPRESSED_TEX_FORMATS[i]);
            }
            break;

        default:
            return false;
        }

        return true;
    }

    bool egl_context_es_shared::get_data(drivers::graphics_driver *drv, const std::uint32_t feature, void *data, gles_get_data_type data_type) {
        switch (data_type) {
        case GLES_GET_DATA_TYPE_BOOLEAN:
            return get_data_impl<bool>(this, drv, feature, reinterpret_cast<bool*>(data), 1);

        case GLES_GET_DATA_TYPE_FIXED:
            return get_data_impl<gl_fixed>(this, drv, feature, reinterpret_cast<gl_fixed*>(data), 65536);

        case GLES_GET_DATA_TYPE_FLOAT:
            return get_data_impl<float>(this, drv, feature, reinterpret_cast<float*>(data), 1);

        case GLES_GET_DATA_TYPE_INTEGER:
            return get_data_impl<std::uint32_t>(this, drv, feature, reinterpret_cast<std::uint32_t*>(data), 255);

        default:
            break;
        }

        return false;
    }
    
    BRIDGE_FUNC_LIBRARY(void, gl_clear_color_emu, float red, float green, float blue, float alpha) {
        egl_context_es_shared *ctx = get_es_shared_active_context(sys);
        if (!ctx) {
            return;
        }

        ctx->clear_color_[0] = red;
        ctx->clear_color_[1] = green;
        ctx->clear_color_[2] = blue;
        ctx->clear_color_[3] = alpha;
    }

    BRIDGE_FUNC_LIBRARY(void, gl_clear_colorx_emu, gl_fixed red, gl_fixed green, gl_fixed blue, gl_fixed alpha) {
        gl_clear_color_emu(sys, FIXED_32_TO_FLOAT(red), FIXED_32_TO_FLOAT(green), FIXED_32_TO_FLOAT(blue), FIXED_32_TO_FLOAT(alpha));
    }

    BRIDGE_FUNC_LIBRARY(void, gl_clear_depthf_emu, float depth) {
        egl_context_es_shared *ctx = get_es_shared_active_context(sys);
        if (!ctx) {
            return;
        }

        ctx->clear_depth_ = depth;
    }

    BRIDGE_FUNC_LIBRARY(void, gl_clear_depthx_emu, gl_fixed depth) {
        gl_clear_depthf_emu(sys, FIXED_32_TO_FLOAT(depth));
    }

    BRIDGE_FUNC_LIBRARY(void, gl_clear_stencil, std::int32_t s) {
        egl_context_es_shared *ctx = get_es_shared_active_context(sys);
        if (!ctx) {
            return;
        }

        ctx->clear_stencil_ = s;
    }
    
    BRIDGE_FUNC_LIBRARY(void, gl_clear_emu, std::uint32_t bits) {
        egl_context_es_shared *ctx = get_es_shared_active_context(sys);
        if (!ctx) {
            return;
        }

        if (bits == 0) {
            return;
        }

        eka2l1::vecx<float, 6> clear_parameters;

        std::uint32_t flags_driver = 0;
        if (bits & GL_COLOR_BUFFER_BIT_EMU) {
            flags_driver |= drivers::draw_buffer_bit_color_buffer;

            clear_parameters[0] = ctx->clear_color_[0];
            clear_parameters[1] = ctx->clear_color_[1];
            clear_parameters[2] = ctx->clear_color_[2];
            clear_parameters[3] = ctx->clear_color_[3];
        }

        if (bits & GL_DEPTH_BUFFER_BIT_EMU) {
            flags_driver |= drivers::draw_buffer_bit_depth_buffer;
            clear_parameters[4] = ctx->clear_depth_;
        }

        if (bits & GL_STENCIL_BUFFER_BIT_EMU) {
            flags_driver |= drivers::draw_buffer_bit_stencil_buffer;
            clear_parameters[5] = ctx->clear_stencil_ / 255.0f;
        }

        if (!ctx->prepare_for_clear(sys->get_graphics_driver(), sys->get_dispatcher()->get_egl_controller())) {
            return;
        }

        ctx->cmd_builder_.clear(clear_parameters, flags_driver);

        if (ctx->cmd_builder_.need_flush()) {
            ctx->flush_to_driver(sys->get_dispatcher()->get_egl_controller(), sys->get_graphics_driver());
        }
    }

    BRIDGE_FUNC_LIBRARY(std::uint32_t, gl_get_error_emu) {
        dispatcher *dp = sys->get_dispatcher();
        kernel_system *kern = sys->get_kernel_system();

        if (!dp || !kern) {
            return GL_INVALID_OPERATION;
        }

        kernel::thread *crr_thread = kern->crr_thread();
        if (!crr_thread) {
            return GL_INVALID_OPERATION;
        }

        dispatch::egl_controller &controller = dp->get_egl_controller();
        return controller.pop_error(crr_thread->unique_id());
    }
    

    BRIDGE_FUNC_LIBRARY(void, gl_cull_face_emu, std::uint32_t mode) {
        egl_context_es_shared *ctx = get_es_shared_active_context(sys);
        if (!ctx) {
            return;
        }

        dispatcher *dp = sys->get_dispatcher();
        dispatch::egl_controller &controller = dp->get_egl_controller();

        switch (mode) {
        case GL_BACK_EMU:
            ctx->active_cull_face_ = drivers::rendering_face::back;
            break;

        case GL_FRONT_EMU:
            ctx->active_cull_face_ = drivers::rendering_face::front;
            break;

        case GL_FRONT_AND_BACK_EMU:
            ctx->active_cull_face_ = drivers::rendering_face::back_and_front;
            break;

        default:
            controller.push_error(ctx, GL_INVALID_VALUE);
            return;
        }

        ctx->state_change_tracker_ |= egl_context_es_shared::STATE_CHANGED_CULL_FACE;
    }
    
    BRIDGE_FUNC_LIBRARY(void, gl_scissor_emu, std::int32_t x, std::int32_t y, std::int32_t width, std::int32_t height) {
        egl_context_es_shared *ctx = get_es_shared_active_context(sys);
        if (!ctx) {
            return;
        }

        // Emulator graphics abstraction use top-left as origin.
        ctx->scissor_bl_.top = eka2l1::vec2(x, y);
        ctx->scissor_bl_.size = eka2l1::vec2(width, height);

        ctx->state_change_tracker_ |= egl_context_es_shared::STATE_CHANGED_SCISSOR_RECT;
    }

    BRIDGE_FUNC_LIBRARY(void, gl_front_face_emu, std::uint32_t mode) {
        egl_context_es_shared *ctx = get_es_shared_active_context(sys);
        if (!ctx) {
            return;
        }

        dispatcher *dp = sys->get_dispatcher();
        dispatch::egl_controller &controller = dp->get_egl_controller();

        switch (mode) {
        case GL_CLOCKWISE_EMU:
            ctx->active_front_face_rule_ = drivers::rendering_face_determine_rule::vertices_clockwise;
            break;

        case GL_COUNTER_CLOCKWISE_EMU:
            ctx->active_front_face_rule_ = drivers::rendering_face_determine_rule::vertices_counter_clockwise;
            break;

        default:
            controller.push_error(ctx, GL_INVALID_VALUE);
            return;
        }

        ctx->state_change_tracker_ |= egl_context_es_shared::STATE_CHANGED_FRONT_FACE_RULE;
    }
    
    BRIDGE_FUNC_LIBRARY(bool, gl_is_texture_emu, std::uint32_t name) {
        egl_context_es_shared *ctx = get_es_shared_active_context(sys);
        if (!ctx) {
            return false;
        }

        gles_driver_object_instance *obj = ctx->objects_.get(name);
        return obj && ((*obj)->object_type() == GLES_OBJECT_TEXTURE);
    }

    BRIDGE_FUNC_LIBRARY(bool, gl_is_buffer_emu, std::uint32_t name) {
        egl_context_es_shared *ctx = get_es_shared_active_context(sys);
        if (!ctx) {
            return false;
        }

        return ctx->is_buffer(name);
    }
    
    static void gen_gles_objects_generic(system *sys, gles_object_type obj_type, std::int32_t n, std::uint32_t *texs) {
        egl_context_es_shared *ctx = get_es_shared_active_context(sys);
        if (!ctx) {
            return;
        }

        dispatcher *dp = sys->get_dispatcher();
        dispatch::egl_controller &controller = dp->get_egl_controller();

        if (n < 0 || !texs) {
            controller.push_error(ctx, GL_INVALID_VALUE);
            return;
        }

        if (n == 0) {
            return;
        }

        gles_driver_object_instance stub_obj;

        for (std::int32_t i = 0; i < n; i++) {
            switch (obj_type) {
            case GLES_OBJECT_TEXTURE:
                stub_obj = std::make_unique<gles_driver_texture>(*ctx);
                break;

            case GLES_OBJECT_BUFFER:
                texs[i] = ctx->generate_buffer();
                continue;

            default:
                break;
            }
            texs[i] = static_cast<std::uint32_t>(ctx->objects_.add(stub_obj));
        }
    }

    void delete_gles_objects_generic(system *sys, gles_object_type obj_type, std::int32_t n, std::uint32_t *names) {
        egl_context_es_shared *ctx = get_es_shared_active_context(sys);
        if (!ctx) {
            return;
        }

        dispatcher *dp = sys->get_dispatcher();
        dispatch::egl_controller &controller = dp->get_egl_controller();
        drivers::graphics_driver *drv = sys->get_graphics_driver();

        if (n < 0 || !names) {
            controller.push_error(ctx, GL_INVALID_VALUE);
            return;
        }

        if (n == 0) {
            return;
        }

        for (std::int32_t i = 0; i < n; i++) {
            if (obj_type == GLES_OBJECT_BUFFER) {
                ctx->delete_buffer(names[i]);
                continue;
            }

            auto *obj = ctx->objects_.get(names[i]);
            if (obj && *obj && ((*obj)->object_type() == obj_type)) {
                ctx->objects_.remove(names[i]);
            }
        }
    }

    BRIDGE_FUNC_LIBRARY(void, gl_gen_textures_emu, std::int32_t n, std::uint32_t *texs) {
        gen_gles_objects_generic(sys, GLES_OBJECT_TEXTURE, n, texs);
    }

    BRIDGE_FUNC_LIBRARY(void, gl_gen_buffers_emu, std::int32_t n, std::uint32_t *buffers) {
        gen_gles_objects_generic(sys, GLES_OBJECT_BUFFER, n, buffers);
    }
    
    BRIDGE_FUNC_LIBRARY(void, gl_delete_textures_emu, std::int32_t n, std::uint32_t *texs) {
        delete_gles_objects_generic(sys, GLES_OBJECT_TEXTURE, n, texs);
    }

    BRIDGE_FUNC_LIBRARY(void, gl_delete_buffers_emu, std::int32_t n, std::uint32_t *buffers) {
        delete_gles_objects_generic(sys, GLES_OBJECT_BUFFER, n, buffers);
    }

    BRIDGE_FUNC_LIBRARY(void, gl_bind_buffer_emu, std::uint32_t target, std::uint32_t name) {
        egl_context_es_shared *ctx = get_es_shared_active_context(sys);
        if (!ctx) {
            return;
        }

        dispatcher *dp = sys->get_dispatcher();
        dispatch::egl_controller &controller = dp->get_egl_controller();

        const auto error = ctx->bind_buffer(target, name);
        if (error != 0) {
            controller.push_error(ctx, error);
        }
    }

    static inline std::uint32_t is_format_and_data_type_ok(const std::uint32_t format, const std::uint32_t data_type) {
        if ((format != GL_ALPHA_EMU) && (format != GL_RGB_EMU) && (format != GL_RGBA_EMU) && (format != GL_LUMINANCE_EMU)
            && (format != GL_LUMINANCE_ALPHA_EMU) && (format != GL_BGRA_EXT_EMU)) {
            return GL_INVALID_ENUM;
        }

        if ((data_type != GL_UNSIGNED_BYTE_EMU) && (data_type != GL_UNSIGNED_SHORT_4_4_4_4_EMU) && (data_type != GL_UNSIGNED_SHORT_5_5_5_1_EMU)
            && (data_type != GL_UNSIGNED_SHORT_5_6_5_EMU)) {
            return GL_INVALID_ENUM;
        }

        if ((data_type == GL_UNSIGNED_SHORT_5_6_5_EMU) && (format != GL_RGB_EMU)) {
            return GL_INVALID_OPERATION;
        }

        if (((data_type == GL_UNSIGNED_SHORT_5_5_5_1_EMU) || (data_type == GL_UNSIGNED_SHORT_4_4_4_4_EMU)) && (format != GL_RGBA_EMU)) {
            return GL_INVALID_OPERATION;
        }

        return 0;
    }

    static std::uint32_t calculate_possible_upload_size(const eka2l1::vec2 size, const std::uint32_t format, const std::uint32_t data_type,
        const std::uint32_t unpack_alignment) {
        std::uint32_t bytes_per_pixel = 0;

        if ((format == GL_LUMINANCE_EMU) || (format == GL_ALPHA_EMU)) {
            bytes_per_pixel = 1;
        } else if (format == GL_LUMINANCE_ALPHA_EMU) {
            bytes_per_pixel = 2;
        } else if (format == GL_RGB_EMU) {
            bytes_per_pixel = (data_type == GL_UNSIGNED_BYTE_EMU) ? 3 : 2;
        } else if ((format == GL_RGBA_EMU) || (format == GL_BGRA_EXT_EMU)) {
            bytes_per_pixel = (data_type == GL_UNSIGNED_BYTE_EMU) ? 4 : 2;
        }

        if (!bytes_per_pixel || (size.x <= 0) || (size.y <= 0)) {
            return 0;
        }

        // Rows are padded to the unpack alignment, except that the last row is read only up to its pixels.
        const std::uint32_t row_size = size.x * bytes_per_pixel;
        const std::uint32_t alignment = unpack_alignment ? unpack_alignment : 1;
        const std::uint32_t row_stride = (row_size + alignment - 1) / alignment * alignment;

        return row_stride * (size.y - 1) + row_size;
    }

    BRIDGE_FUNC_LIBRARY(void, gl_compressed_tex_image_2d_emu, std::uint32_t target, std::int32_t level, std::int32_t internal_format,
        std::int32_t width, std::int32_t height, std::int32_t border, std::uint32_t image_size, void *data_pixels) {
        egl_context_es_shared *ctx = get_es_shared_active_context(sys);
        if (!ctx) {
            return;
        }

        dispatcher *dp = sys->get_dispatcher();
        dispatch::egl_controller &controller = dp->get_egl_controller();

        if ((width < 0) || (height < 0) || (width > GLES_EMU_MAX_TEXTURE_SIZE) || (height > GLES_EMU_MAX_TEXTURE_SIZE) || !data_pixels) {
            controller.push_error(ctx, GL_INVALID_VALUE);
            return;
        }

        gles_driver_texture *tex = ctx->binded_texture();
        if (!tex) {
            controller.push_error(ctx, GL_INVALID_OPERATION);
            return;
        }
        
        std::uint32_t target_match_err = tex->target_matched(target);
        if (target_match_err != 0) {
            controller.push_error(ctx, target_match_err);
            return;
        }

        if ((target >= GL_TEXTURE_CUBE_MAP_POSITIVE_X_EMU) && (target <= GL_TEXTURE_CUBE_MAP_NEGATIVE_Z_EMU)) {
            if (width != height) {
                controller.push_error(ctx, GL_INVALID_VALUE);
                return;
            }
        }

        bool need_reinstantiate = true;
        bool need_set_params = false;

        drivers::texture_format internal_format_driver;
        std::uint8_t dimension = (target == GL_TEXTURE_2D_EMU) ? 2 : static_cast<std::uint8_t>(target - GL_TEXTURE_CUBE_MAP_POSITIVE_X_EMU + 4);
        drivers::channel_swizzles swizz = { drivers::channel_swizzle::red, drivers::channel_swizzle::green, drivers::channel_swizzle::blue, drivers::channel_swizzle::alpha };

        if ((internal_format >= GL_PALETTE4_RGB8_OES_EMU) && (internal_format <= GL_PALETTE8_RGB5_A1_OES_EMU)) {
            std::int32_t max_mips = 1;
            for (std::int32_t size = GLES_EMU_MAX_TEXTURE_SIZE; size > 1; size /= 2) {
                ++max_mips;
            }
            if (level > 0 || level <= -max_mips) {
                controller.push_error(ctx, GL_INVALID_VALUE);
                return;
            }
            if (border != 0) {
                controller.push_error(ctx, GL_INVALID_OPERATION);
                return;
            }
            level = 1 - level;

            std::vector<std::uint8_t> decompressed_data;
            std::vector<std::size_t> out_size;

            std::uint32_t format_gl = 0;
            drivers::texture_data_type dtype;

            if (!decompress_palette_data(decompressed_data, out_size, reinterpret_cast<const std::uint8_t*>(data_pixels), image_size, width, height, internal_format,
                level, internal_format_driver, dtype, format_gl)) {
                controller.push_error(ctx, GL_INVALID_VALUE);
                return;
            }

            std::uint8_t *data_to_pass = decompressed_data.data();

            if (!tex->handle_value()) {
                need_set_params = true;

                if ((dimension > 3) && (!ctx->texture_pools_cube_.empty())) {
                    tex->assign_handle(ctx->texture_pools_cube_.top());
                    ctx->texture_pools_cube_.pop();
                } else if ((dimension == 2) && (!ctx->texture_pools_2d_.empty())) {
                    tex->assign_handle(ctx->texture_pools_2d_.top());
                    ctx->texture_pools_2d_.pop();
                } else {
                    drivers::graphics_driver *drv = sys->get_graphics_driver();
                    drivers::handle new_h = drivers::create_texture(drv, dimension, 0, internal_format_driver,
                        internal_format_driver, dtype, data_to_pass, out_size[0], eka2l1::vec3(width, height, 0),
                        0, 1);

                    if (!new_h) {
                        controller.push_error(ctx, GL_INVALID_OPERATION);
                        return;
                    }

                    need_reinstantiate = false;
                    tex->assign_handle(new_h);
                }
            }

            if (need_reinstantiate) {
                ctx->cmd_builder_.recreate_texture(tex->handle_value(), dimension, 0, internal_format_driver,
                    internal_format_driver, dtype, data_to_pass, out_size[0], eka2l1::vec3(width, height, 0),
                    0, 1);
            }

            if (need_set_params) {
                tex->sync_parameters_with_driver();
            }

            tex->define_image(target, 0, eka2l1::vec2(width, height), internal_format, true);
            if (out_size[0]) data_to_pass += out_size[0];

            for (std::size_t i = 1; i < out_size.size(); i++) {
                width = width ? std::max(1, width / 2) : 0;
                height = height ? std::max(1, height / 2) : 0;

                ctx->cmd_builder_.recreate_texture(tex->handle_value(), dimension, static_cast<std::uint8_t>(i), internal_format_driver,
                    internal_format_driver, dtype, data_to_pass, out_size[i], eka2l1::vec3(width, height, 0), 0, 1);
                tex->define_image(target, static_cast<std::int32_t>(i), eka2l1::vec2(width, height), internal_format, true);
                if (out_size[i]) data_to_pass += out_size[i];
            }
        } else {
            // Pass to driver as normal
            switch (internal_format) {
            case GL_ETC1_RGB8_OES_EMU:
                // Backwards compatible!!!
                internal_format_driver = drivers::texture_format::etc2_rgb8;
                swizz[3] = drivers::channel_swizzle::one;
                break;

            case GL_COMPRESSED_RGB_PVRTC_4BPPV1_EMU:
                internal_format_driver = drivers::texture_format::pvrtc_4bppv1_rgb;
                swizz[3] = drivers::channel_swizzle::one;
                break;

            case GL_COMPRESSED_RGBA_PVRTC_4BPPV1_EMU:
                internal_format_driver = drivers::texture_format::pvrtc_4bppv1_rgba;
                break;

            case GL_COMPRESSED_RGB_PVRTC_2BPPV1_EMU:
                internal_format_driver = drivers::texture_format::pvrtc_2bppv1_rgb;
                swizz[3] = drivers::channel_swizzle::one;
                break;

            case GL_COMPRESSED_RGBA_PVRTC_2BPPV1_EMU:
                internal_format_driver = drivers::texture_format::pvrtc_2bppv1_rgba;
                break;

            default:
                LOG_ERROR(HLE_DISPATCHER, "Unrecognised internal format 0x{:X} for compressed texture!", internal_format);
                controller.push_error(ctx, GL_INVALID_ENUM);

                return;
            }

            if (level < 0) {
                controller.push_error(ctx, GL_INVALID_VALUE);
                return;
            }
            
            if (!tex->handle_value()) {
                need_set_params = true;

                if ((dimension > 3) && (!ctx->texture_pools_cube_.empty())) {
                    tex->assign_handle(ctx->texture_pools_cube_.top());
                    ctx->texture_pools_cube_.pop();
                } else if ((dimension == 2) && (!ctx->texture_pools_2d_.empty())) {
                    tex->assign_handle(ctx->texture_pools_2d_.top());
                    ctx->texture_pools_2d_.pop();
                } else {
                    drivers::graphics_driver *drv = sys->get_graphics_driver();
                    drivers::handle new_h = drivers::create_texture(drv, 2, static_cast<std::uint8_t>(level), internal_format_driver,
                        internal_format_driver, drivers::texture_data_type::compressed, data_pixels, image_size, eka2l1::vec3(width, height, 0),
                        0, ctx->unpack_alignment_);

                    if (!new_h) {
                        controller.push_error(ctx, GL_INVALID_OPERATION);
                        return;
                    }

                    need_reinstantiate = false;
                    tex->assign_handle(new_h);
                }
            }

            if (need_reinstantiate) {
                ctx->cmd_builder_.recreate_texture(tex->handle_value(), 2, static_cast<std::uint8_t>(level), internal_format_driver,
                    internal_format_driver, drivers::texture_data_type::compressed, data_pixels, image_size, eka2l1::vec3(width, height, 0),
                    0, ctx->unpack_alignment_);
            }

            if (need_set_params) {
                tex->sync_parameters_with_driver();
            }
            tex->define_image(target, level, eka2l1::vec2(width, height), internal_format, true);
        }

        tex->set_internal_format(internal_format);
        tex->set_size(eka2l1::vec2(width, height));
        tex->set_mipmap_generated(false);

        if (tex->auto_regenerate_mipmap()) {
            ctx->cmd_builder_.regenerate_mips(tex->handle_value());
            tex->set_mipmap_generated(true);
        }
    
        ctx->cmd_builder_.set_swizzle(tex->handle_value(), swizz[0], swizz[1], swizz[2], swizz[3]);
    }

    BRIDGE_FUNC_LIBRARY(void, gl_tex_image_2d_emu, std::uint32_t target, std::int32_t level, std::int32_t internal_format,
        std::int32_t width, std::int32_t height, std::int32_t border, std::uint32_t format, std::uint32_t data_type,
        void *data_pixels) {
        egl_context_es_shared *ctx = get_es_shared_active_context(sys);
        if (!ctx) {
            return;
        }

        dispatcher *dp = sys->get_dispatcher();
        dispatch::egl_controller &controller = dp->get_egl_controller();

        if ((level < 0) || (level > GLES_EMU_MAX_TEXTURE_MIP_LEVEL) || (width < 0) || (height < 0) || (width > GLES_EMU_MAX_TEXTURE_SIZE)
            || (height > GLES_EMU_MAX_TEXTURE_SIZE)) {
            controller.push_error(ctx, GL_INVALID_VALUE);
            return;
        }

        if (internal_format != format) {
            controller.push_error(ctx, GL_INVALID_OPERATION);
            return;
        }

        const std::uint32_t error = is_format_and_data_type_ok(format, data_type);
        if (error != 0) {
            controller.push_error(ctx, error);
            return;
        }

        gles_driver_texture *tex = ctx->binded_texture();
        if (!tex) {
            controller.push_error(ctx, GL_INVALID_OPERATION);
            return;
        }

        std::uint32_t target_match_err = tex->target_matched(target);
        if (target_match_err != 0) {
            controller.push_error(ctx, target_match_err);
            return;
        }

        if ((target >= GL_TEXTURE_CUBE_MAP_POSITIVE_X_EMU) && (target <= GL_TEXTURE_CUBE_MAP_NEGATIVE_Z_EMU)) {
            if (width != height) {
                controller.push_error(ctx, GL_INVALID_VALUE);
                return;
            }
        }

        bool need_reinstantiate = true;
        bool need_set_params = false;

        std::uint8_t dimension = (target == GL_TEXTURE_2D_EMU) ? 2 : static_cast<std::uint8_t>(target - GL_TEXTURE_CUBE_MAP_POSITIVE_X_EMU + 4);

        drivers::texture_format internal_format_driver;
        drivers::texture_format format_driver;
        drivers::texture_data_type dtype;
        drivers::channel_swizzles swizzles;

        drivers::graphics_driver *drv = sys->get_graphics_driver();
        get_data_type_to_upload(internal_format_driver, format_driver, dtype, swizzles, format, data_type, drv->is_stricted());

        const std::size_t needed_size = calculate_possible_upload_size(eka2l1::vec2(width, height), format, data_type, ctx->unpack_alignment_);

        // TODO: border is ignored!
        if (!tex->handle_value()) {
            need_set_params = true;

            if ((dimension > 3) && (!ctx->texture_pools_cube_.empty())) {
                tex->assign_handle(ctx->texture_pools_cube_.top());
                ctx->texture_pools_cube_.pop();
            } else if ((dimension == 2) && (!ctx->texture_pools_2d_.empty())) {
                tex->assign_handle(ctx->texture_pools_2d_.top());
                ctx->texture_pools_2d_.pop();
            } else {
                drivers::handle new_h = drivers::create_texture(drv, dimension, static_cast<std::uint8_t>(level), internal_format_driver,
                    format_driver, dtype, data_pixels, needed_size, eka2l1::vec3(width, height, 0), 0, ctx->unpack_alignment_);

                if (!new_h) {
                    controller.push_error(ctx, GL_INVALID_OPERATION);
                    return;
                }

                need_reinstantiate = false;
                tex->assign_handle(new_h);
            }
        }

        if (need_reinstantiate) {
            ctx->cmd_builder_.recreate_texture(tex->handle_value(), dimension, static_cast<std::uint8_t>(level), internal_format_driver,
                format_driver, dtype, data_pixels, needed_size, eka2l1::vec3(width, height, 0), 0, ctx->unpack_alignment_);
        }

        if (need_set_params) {
            tex->sync_parameters_with_driver();
        }

        tex->define_image(target, level, eka2l1::vec2(width, height), format);
        tex->set_internal_format(format);
        tex->set_size(eka2l1::vec2(width, height));
        tex->set_mipmap_generated(false);

        if (tex->auto_regenerate_mipmap()) {
            ctx->cmd_builder_.regenerate_mips(tex->handle_value());
            tex->set_mipmap_generated(true);
        }

        ctx->cmd_builder_.set_swizzle(tex->handle_value(), swizzles[0], swizzles[1], swizzles[2], swizzles[3]);
    }
    
    BRIDGE_FUNC_LIBRARY(void, gl_tex_sub_image_2d_emu, std::uint32_t target, std::int32_t level, std::int32_t xoffset,
        std::int32_t yoffset, std::int32_t width, std::int32_t height, std::uint32_t format, std::uint32_t data_type,
        void *data_pixels) {
        egl_context_es_shared *ctx = get_es_shared_active_context(sys);
        if (!ctx) {
            return;
        }

        dispatcher *dp = sys->get_dispatcher();
        dispatch::egl_controller &controller = dp->get_egl_controller();

        if ((level < 0) || (level > GLES_EMU_MAX_TEXTURE_MIP_LEVEL) || (width < 0) || (height < 0) || (width > GLES_EMU_MAX_TEXTURE_SIZE)
            || (height > GLES_EMU_MAX_TEXTURE_SIZE) || !data_pixels) {
            controller.push_error(ctx, GL_INVALID_VALUE);
        }

        const std::uint32_t error = is_format_and_data_type_ok(format, data_type);
        if (error != 0) {
            controller.push_error(ctx, error);
            return;
        }

        gles_driver_texture *tex = ctx->binded_texture();
        if (!tex || !tex->handle_value()) {
            controller.push_error(ctx, GL_INVALID_OPERATION);
            return;
        }

        std::uint32_t target_match_err = tex->target_matched(target);
        if (target_match_err != 0) {
            controller.push_error(ctx, target_match_err);
            return;
        }

        if ((xoffset < 0) || (yoffset < 0) || (xoffset + width > tex->size().x) || (yoffset + height > tex->size().y)) {
            controller.push_error(ctx, GL_INVALID_VALUE);
            return;
        }

        // On GLES3 this is true, unsure with GLES1, but still put here for our ease.
        if (tex->internal_format() != format) {
            LOG_ERROR(HLE_GLES1, "Internal format and format passed to texture update does not match!");
            controller.push_error(ctx, GL_INVALID_OPERATION);

            return;
        }

        bool need_reinstantiate = true;

        drivers::texture_format internal_format_driver;
        drivers::texture_format format_driver;
        drivers::texture_data_type dtype;
        drivers::channel_swizzles swizzles;

        get_data_type_to_upload(internal_format_driver, format_driver, dtype, swizzles, format, data_type, sys->get_graphics_driver()->is_stricted());

        const std::size_t needed_size = calculate_possible_upload_size(eka2l1::vec2(width, height), format, data_type, ctx->unpack_alignment_);
        ctx->cmd_builder_.update_texture(tex->handle_value(), reinterpret_cast<const char*>(data_pixels), needed_size,
            static_cast<std::uint8_t>(level), format_driver, dtype, eka2l1::vec3(xoffset, yoffset, 0), eka2l1::vec3(width, height, 0),
            0, ctx->unpack_alignment_);

        tex->set_mipmap_generated(false);

        if (tex->auto_regenerate_mipmap()) {
            ctx->cmd_builder_.regenerate_mips(tex->handle_value());
            tex->set_mipmap_generated(true);
        }
    }

    void gles_driver_texture::define_image(std::uint32_t target, std::int32_t level,
        const eka2l1::vec2 &size, std::uint32_t format, bool compressed) {
        images_[{target, level}] = {size, format, compressed, 1.0f};
        if (level == 0) {
            current_scale_ = 1.0f;
        }
    }

    void gles_driver_texture::set_mipmap_generated(const bool opt) {
        mipmap_gened_ = opt;
        if (!opt) {
            return;
        }
        for (const auto &[key, base] : images_) {
            if (key.second != 0) {
                continue;
            }
            auto size = base.size;
            for (int level = 1; size.x > 1 || size.y > 1; ++level) {
                size = eka2l1::vec2(std::max(1, size.x / 2), std::max(1, size.y / 2));
                define_image(key.first, level, size, base.format, base.compressed);
                images_[{key.first, level}].scale = base.scale;
            }
        }
    }

    std::uint32_t gles_driver_texture::copy_sub_image(egl_controller &controller, drivers::graphics_driver *driver,
        std::uint32_t target, std::int32_t level, const eka2l1::vec2 &offset,
        const eka2l1::vec2 &source_pos, const eka2l1::vec2 &size) {
        auto &ctx = context();
        const bool cube_face = target >= GL_TEXTURE_CUBE_MAP_POSITIVE_X_EMU && target <= GL_TEXTURE_CUBE_MAP_NEGATIVE_Z_EMU;
        if (target != GL_TEXTURE_2D_EMU && !(cube_face && ctx.context_type() == EGL_GLES2_CONTEXT)) {
            return GL_INVALID_ENUM;
        }
        const auto target_error = target_matched(cube_face ? GL_TEXTURE_CUBE_MAP_EMU : target);
        if (target_error) {
            return target_error;
        }
        if (level < 0 || level > 31 || (GLES_EMU_MAX_TEXTURE_SIZE >> level) == 0
            || size.x < 0 || size.y < 0 || offset.x < 0 || offset.y < 0) {
            return GL_INVALID_VALUE;
        }
        const auto image = images_.find({target, level});
        if (!handle_value() || image == images_.end() || image->second.compressed) {
            return GL_INVALID_OPERATION;
        }
        const auto &info = image->second;
        if (offset.x > info.size.x || offset.y > info.size.y
            || size.x > info.size.x - offset.x || size.y > info.size.y - offset.y) {
            return GL_INVALID_VALUE;
        }
        const bool needs_alpha = info.format == GL_ALPHA_EMU || info.format == GL_LUMINANCE_ALPHA_EMU
            || info.format == GL_RGBA_EMU || info.format == GL_BGRA_EXT_EMU;
        bool source_has_alpha = ctx.read_surface_->config_.alpha_bits() != 0;
        drivers::handle source = ctx.read_surface_->handle_;
        float scale = ctx.read_surface_->current_scale_;
        if (ctx.context_type() == EGL_GLES2_CONTEXT) {
            auto &es2 = static_cast<egl_context_es2 &>(ctx);
            if (es2.binded_framebuffer_) {
                auto *obj = es2.objects_.get(es2.binded_framebuffer_);
                if (!obj || !*obj || (*obj)->object_type() != GLES_OBJECT_FRAMEBUFFER) {
                    return GL_INVALID_FRAMEBUFFER_OPERATION;
                }
                auto *fb = static_cast<gles_framebuffer_object *>(obj->get());
                std::uint32_t format, type;
                if (fb->completed() != GL_FRAMEBUFFER_COMPLETE_EMU || !fb->get_pair_read_specs(format, type)
                    || fb->ready_for_draw(controller, driver) != 0) {
                    return GL_INVALID_FRAMEBUFFER_OPERATION;
                }
                source_has_alpha = format == GL_RGBA_EMU;
                source = fb->handle_value();
                scale = ctx.draw_surface_->backed_screen_->display_scale_factor;
            }
        }
        if (needs_alpha && !source_has_alpha) {
            return GL_INVALID_OPERATION;
        }
        if (!size.x || !size.y) {
            return 0;
        }
        const double scaled_x = static_cast<float>(source_pos.x) * scale;
        const double scaled_y = static_cast<float>(source_pos.y) * scale;
        const double scaled_width = static_cast<float>(size.x) * scale;
        const double scaled_height = static_cast<float>(size.y) * scale;
        if (scaled_x < std::numeric_limits<int>::min() || scaled_y < std::numeric_limits<int>::min()
            || scaled_x + scaled_width > std::numeric_limits<int>::max()
            || scaled_y + scaled_height > std::numeric_limits<int>::max()) {
            return 0;
        }
        eka2l1::rect source_rect(source_pos, size);
        eka2l1::rect dest_rect(offset, size);
        source_rect.scale(scale);
        dest_rect.scale(info.scale);
        const auto dimension = cube_face ? target - GL_TEXTURE_CUBE_MAP_POSITIVE_X_EMU + 4 : 2;
        ctx.cmd_builder_.copy_framebuffer_to_texture(source, handle_value(), dimension, level, source_rect, dest_rect,
            info.format == GL_ALPHA_EMU || info.format == GL_LUMINANCE_ALPHA_EMU);
        set_mipmap_generated(false);
        if (auto_regenerate_mipmap() && level == 0) {
            ctx.cmd_builder_.regenerate_mips(handle_value());
            set_mipmap_generated(true);
        }
        return 0;
    }

    BRIDGE_FUNC_LIBRARY(void, gl_copy_tex_sub_image_2d_emu, std::uint32_t target, std::int32_t level,
        std::int32_t xoffset, std::int32_t yoffset, std::int32_t x, std::int32_t y, std::int32_t width, std::int32_t height) {
        auto *ctx = get_es_shared_active_context(sys);
        if (!ctx) {
            return;
        }
        auto &controller = sys->get_dispatcher()->get_egl_controller();
        auto *tex = ctx->binded_texture();
        const auto error = tex ? tex->copy_sub_image(controller, sys->get_graphics_driver(), target, level,
            eka2l1::vec2(xoffset, yoffset), eka2l1::vec2(x, y), eka2l1::vec2(width, height)) : GL_INVALID_OPERATION;
        if (error) {
            controller.push_error(ctx, error);
        }
    }

    BRIDGE_FUNC_LIBRARY(void, gl_active_texture_emu, std::uint32_t unit) {
        egl_context_es_shared *ctx = get_es_shared_active_context(sys);
        if (!ctx) {
            return;
        }

        dispatcher *dp = sys->get_dispatcher();
        dispatch::egl_controller &controller = dp->get_egl_controller();

        if ((unit < GL_TEXTURE0_EMU) || (unit >= (GL_TEXTURE0_EMU + ((ctx->context_type() == EGL_GLES2_CONTEXT) ? GLES2_EMU_MAX_TEXTURE_UNIT_COUNT : GLES1_EMU_MAX_TEXTURE_COUNT)))) {
            controller.push_error(ctx, GL_INVALID_ENUM);
            return;
        }

        ctx->active_texture_unit_ = unit - GL_TEXTURE0_EMU;
    }

    BRIDGE_FUNC_LIBRARY(void, gl_bind_texture_emu, std::uint32_t target, std::uint32_t name) {
        egl_context_es_shared *ctx = get_es_shared_active_context(sys);
        if (!ctx) {
            return;
        }

        dispatcher *dp = sys->get_dispatcher();
        dispatch::egl_controller &controller = dp->get_egl_controller();

        std::uint32_t res = ctx->bind_texture(target, name);
        if (res != 0) {
            controller.push_error(ctx, res);
        }
    }

    BRIDGE_FUNC_LIBRARY(void, gl_buffer_data_emu, std::uint32_t target, std::int32_t size, const void *data, std::uint32_t usage) {
        egl_context_es_shared *ctx = get_es_shared_active_context(sys);
        if (!ctx) {
            return;
        }

        dispatcher *dp = sys->get_dispatcher();
        dispatch::egl_controller &controller = dp->get_egl_controller();

        gles_driver_buffer *buffer = ctx->binded_buffer(target == GL_ARRAY_BUFFER_EMU);
        if (!buffer) {
            controller.push_error(ctx, GL_INVALID_OPERATION);
            return;
        }

        if (size < 0) {
            controller.push_error(ctx, GL_INVALID_VALUE);
            return;
        }

        drivers::buffer_upload_hint upload_hint;

        switch (usage) {
        case GL_STATIC_DRAW_EMU:
            upload_hint = static_cast<drivers::buffer_upload_hint>(drivers::buffer_upload_static | drivers::buffer_upload_draw);
            break;

        case GL_DYNAMIC_DRAW_EMU:
            upload_hint = static_cast<drivers::buffer_upload_hint>(drivers::buffer_upload_dynamic | drivers::buffer_upload_draw);
            break;

        default:
            controller.push_error(ctx, GL_INVALID_ENUM);
            return;
        }

        bool need_reinstantiate = true;

        if (buffer->handle_value() == 0) {
            if (!ctx->buffer_pools_.empty()) {
                buffer->assign_handle(ctx->buffer_pools_.top());
                ctx->buffer_pools_.pop();
            } else {
                drivers::graphics_driver *drv = sys->get_graphics_driver();
                drivers::handle new_h = drivers::create_buffer(drv, data, size, upload_hint);

                if (!new_h) {
                    controller.push_error(ctx, GL_INVALID_OPERATION);
                    return;
                }

                need_reinstantiate = false;
                buffer->assign_handle(new_h);
            }
        }

        if (need_reinstantiate) {
            ctx->cmd_builder_.recreate_buffer(buffer->handle_value(), data, size, upload_hint);
        }

        buffer->assign_data_size(static_cast<std::uint32_t>(size));
        buffer->assign_index_data(target, data, static_cast<std::uint32_t>(size));
    }

    BRIDGE_FUNC_LIBRARY(void, gl_buffer_sub_data_emu, std::uint32_t target, std::int32_t offset, std::int32_t size, const void *data) {
        egl_context_es_shared *ctx = get_es_shared_active_context(sys);
        if (!ctx) {
            return;
        }

        dispatcher *dp = sys->get_dispatcher();
        dispatch::egl_controller &controller = dp->get_egl_controller();

        gles_driver_buffer *buffer = ctx->binded_buffer(target == GL_ARRAY_BUFFER_EMU);
        if (!buffer || !buffer->handle_value()) {
            controller.push_error(ctx, GL_INVALID_OPERATION);
            return;
        }

        if ((size < 0) || (offset < 0) || ((offset + size) > static_cast<std::int32_t>(buffer->data_size()))) {
            controller.push_error(ctx, GL_INVALID_VALUE);
            return;
        }

        std::uint32_t size_upload_casted = static_cast<std::uint32_t>(size);
        ctx->cmd_builder_.update_buffer_data(buffer->handle_value(), static_cast<std::size_t>(offset), 1,
            &data, &size_upload_casted);
        buffer->update_index_data(static_cast<std::uint32_t>(offset), data, size_upload_casted);
    }

    BRIDGE_FUNC_LIBRARY(void, gl_color_mask_emu, std::uint8_t red, std::uint8_t green, std::uint8_t blue, std::uint8_t alpha) {
        egl_context_es_shared *ctx = get_es_shared_active_context(sys);
        if (!ctx) {
            return;
        }

        ctx->color_mask_ = 0;
        if (red) ctx->color_mask_ |= 1;
        if (green) ctx->color_mask_ |= 2;
        if (blue) ctx->color_mask_ |= 4;
        if (alpha) ctx->color_mask_ |= 8;

        ctx->state_change_tracker_ |= egl_context_es_shared::STATE_CHANGED_COLOR_MASK;
    }
    
    BRIDGE_FUNC_LIBRARY(void, gl_blend_func_emu, std::uint32_t source_factor, std::uint32_t dest_factor) {
        egl_context_es_shared *ctx = get_es_shared_active_context(sys);
        if (!ctx) {
            return;
        }

        dispatcher *dp = sys->get_dispatcher();
        dispatch::egl_controller &controller = dp->get_egl_controller();

        drivers::blend_factor source_factor_driver;
        drivers::blend_factor dest_factor_driver;

        if (!convert_gl_factor_to_driver_enum(source_factor, source_factor_driver) || !convert_gl_factor_to_driver_enum(dest_factor, dest_factor_driver)) {
            controller.push_error(ctx, GL_INVALID_ENUM);
            return;
        }

        ctx->source_blend_factor_rgb_ = ctx->source_blend_factor_a_ = source_factor_driver;
        ctx->dest_blend_factor_rgb_ = ctx->dest_blend_factor_a_ = dest_factor_driver;

        ctx->state_change_tracker_ |= egl_context_es_shared::STATE_CHANGED_BLEND_FACTOR;
    }
    
    BRIDGE_FUNC_LIBRARY(void, gl_stencil_mask_emu, std::uint32_t mask) {
        egl_context_es_shared *ctx = get_es_shared_active_context(sys);
        if (!ctx) {
            return;
        }

        if (ctx->stencil_mask_front_ != mask) {
            ctx->state_change_tracker_ |= egl_context_es_shared::STATE_CHANGED_STENCIL_MASK_FRONT;
        }

        if (ctx->stencil_mask_back_ != mask) {
            ctx->state_change_tracker_ |= egl_context_es_shared::STATE_CHANGED_STENCIL_MASK_BACK;
        }

        ctx->stencil_mask_front_ = ctx->stencil_mask_back_ = mask;
    }

    BRIDGE_FUNC_LIBRARY(void, gl_stencil_mask_separate_emu, std::uint32_t face, std::uint32_t mask) {
        egl_context_es_shared *ctx = get_es_shared_active_context(sys);
        if (!ctx) {
            return;
        }
        
        drivers::condition_func func_drv = drivers::condition_func::always;
        dispatcher *dp = sys->get_dispatcher();
        dispatch::egl_controller &controller = dp->get_egl_controller();

        if ((face != GL_FRONT_EMU) && (face != GL_BACK_EMU) && (face != GL_FRONT_AND_BACK_EMU)) {
            controller.push_error(ctx, GL_INVALID_ENUM);
            return;
        }

        if ((face == GL_FRONT_EMU) || (face == GL_FRONT_AND_BACK_EMU)) {
            if (ctx->stencil_mask_front_ != mask) {
                ctx->state_change_tracker_ |= egl_context_es_shared::STATE_CHANGED_STENCIL_MASK_FRONT;
            }

            ctx->stencil_mask_front_ = mask;
        }

        if ((face == GL_BACK_EMU) || (face == GL_FRONT_AND_BACK_EMU)) {
            if (ctx->stencil_mask_back_ != mask) {
                ctx->state_change_tracker_ |= egl_context_es_shared::STATE_CHANGED_STENCIL_MASK_BACK;
            }

            ctx->stencil_mask_back_ = mask;
        }
    }

    BRIDGE_FUNC_LIBRARY(void, gl_depth_mask_emu, std::uint32_t mask) {
        egl_context_es_shared *ctx = get_es_shared_active_context(sys);
        if (!ctx) {
            return;
        }

        if (ctx->depth_mask_ != mask) {
            ctx->state_change_tracker_ |= egl_context_es_shared::STATE_CHANGED_DEPTH_MASK;
        }

        ctx->depth_mask_ = mask;
    }
    
    BRIDGE_FUNC_LIBRARY(void, gl_depth_func_emu, std::uint32_t func) {
        egl_context_es_shared *ctx = get_es_shared_active_context(sys);
        if (!ctx) {
            return;
        }

        drivers::condition_func func_drv = drivers::condition_func::always;
        dispatcher *dp = sys->get_dispatcher();
        dispatch::egl_controller &controller = dp->get_egl_controller();

        if (!cond_func_from_gl_enum(func, func_drv)) {
            controller.push_error(ctx, GL_INVALID_ENUM);
            return;
        }

        if (ctx->depth_func_ != func) {
            ctx->state_change_tracker_ |= egl_context_es_shared::STATE_CHANGED_DEPTH_PASS_COND;
        }

        ctx->depth_func_ = func;
    }
    
    BRIDGE_FUNC_LIBRARY(void, gl_stencil_func_emu, std::uint32_t func, std::int32_t ref, std::uint32_t mask) {
        gl_stencil_func_separate_emu(sys, GL_FRONT_AND_BACK_EMU, func, ref, mask);
    }

    BRIDGE_FUNC_LIBRARY(void, gl_stencil_func_separate_emu, std::uint32_t face, std::uint32_t func, std::int32_t ref, std::uint32_t mask) {
        egl_context_es_shared *ctx = get_es_shared_active_context(sys);
        if (!ctx) {
            return;
        }

        drivers::condition_func func_drv = drivers::condition_func::always;
        dispatcher *dp = sys->get_dispatcher();
        dispatch::egl_controller &controller = dp->get_egl_controller();

        if ((face != GL_FRONT_EMU) && (face != GL_BACK_EMU) && (face != GL_FRONT_AND_BACK_EMU)) {
            controller.push_error(ctx, GL_INVALID_ENUM);
            return;
        }

        if (!cond_func_from_gl_enum(func, func_drv)) {
            controller.push_error(ctx, GL_INVALID_ENUM);
            return;
        }

        if ((face == GL_FRONT_EMU) || (face == GL_FRONT_AND_BACK_EMU)) {
            if ((ctx->stencil_func_front_ != func) || (ctx->stencil_func_ref_front_ != ref) || (ctx->stencil_func_mask_front_ != mask)) {
                ctx->state_change_tracker_ |= egl_context_es_shared::STATE_CHANGED_STENCIL_FUNC_FRONT;
            }

            ctx->stencil_func_front_ = func;
            ctx->stencil_func_ref_front_ = ref;
            ctx->stencil_func_mask_front_ = mask;
        }
        
        if ((face == GL_BACK_EMU) || (face == GL_FRONT_AND_BACK_EMU)) {
            if ((ctx->stencil_func_back_ != func) || (ctx->stencil_func_ref_back_ != ref) || (ctx->stencil_func_mask_back_ != mask)) {
                ctx->state_change_tracker_ |= egl_context_es_shared::STATE_CHANGED_STENCIL_FUNC_BACK;
            }

            ctx->stencil_func_back_ = func;
            ctx->stencil_func_ref_back_ = ref;
            ctx->stencil_func_mask_back_ = mask;
        }
    }

    BRIDGE_FUNC_LIBRARY(void, gl_stencil_op_emu, std::uint32_t fail, std::uint32_t depth_fail, std::uint32_t depth_pass) {
        gl_stencil_op_separate_emu(sys, GL_FRONT_AND_BACK_EMU, fail, depth_fail, depth_pass);
    }
    
    BRIDGE_FUNC_LIBRARY(void, gl_stencil_op_separate_emu, std::uint32_t face, std::uint32_t fail, std::uint32_t depth_fail, std::uint32_t depth_pass) {
        egl_context_es_shared *ctx = get_es_shared_active_context(sys);
        if (!ctx) {
            return;
        }

        dispatcher *dp = sys->get_dispatcher();
        dispatch::egl_controller &controller = dp->get_egl_controller();

        if ((face != GL_FRONT_EMU) && (face != GL_BACK_EMU) && (face != GL_FRONT_AND_BACK_EMU)) {
            controller.push_error(ctx, GL_INVALID_ENUM);
            return;
        }

        drivers::stencil_action action_temp = drivers::stencil_action::keep;
        if (!stencil_action_from_gl_enum(fail, action_temp) || !stencil_action_from_gl_enum(depth_fail, action_temp) ||
            !stencil_action_from_gl_enum(depth_pass, action_temp)) {
            controller.push_error(ctx, GL_INVALID_ENUM);
            return;
        }

        if ((face == GL_FRONT_EMU) || (face == GL_FRONT_AND_BACK_EMU)) {
            if ((ctx->stencil_fail_action_front_ != fail) || (ctx->stencil_depth_fail_action_front_ != depth_fail) ||
                (ctx->stencil_depth_pass_action_front_ != depth_pass)) {
                ctx->state_change_tracker_ |= egl_context_es_shared::STATE_CHANGED_STENCIL_OP_FRONT;
            }

            ctx->stencil_fail_action_front_ = fail;
            ctx->stencil_depth_fail_action_front_ = depth_fail;
            ctx->stencil_depth_pass_action_front_ = depth_pass;
        }
        
        if ((face == GL_BACK_EMU) || (face == GL_FRONT_AND_BACK_EMU)) {
            if ((ctx->stencil_fail_action_back_ != fail) || (ctx->stencil_depth_fail_action_back_ != depth_fail) ||
                (ctx->stencil_depth_pass_action_back_ != depth_pass)) {
                ctx->state_change_tracker_ |= egl_context_es_shared::STATE_CHANGED_STENCIL_OP_BACK;
            }

            ctx->stencil_fail_action_back_ = fail;
            ctx->stencil_depth_fail_action_back_ = depth_fail;
            ctx->stencil_depth_pass_action_back_ = depth_pass;
        }
    }
    
    BRIDGE_FUNC_LIBRARY(void, gl_viewport_emu, std::int32_t x, std::int32_t y, std::int32_t width, std::int32_t height) {
        egl_context_es_shared *ctx = get_es_shared_active_context(sys);
        if (!ctx) {
            return;
        }

        ctx->viewport_bl_.top = eka2l1::vec2(x, y);
        ctx->viewport_bl_.size = eka2l1::vec2(width, height);

        ctx->state_change_tracker_ |= egl_context_es_shared::STATE_CHANGED_VIEWPORT_RECT;
    }

    BRIDGE_FUNC_LIBRARY(void, gl_tex_parameter_i_emu, std::uint32_t target, std::uint32_t pname, std::int32_t param) {
        egl_context_es_shared *ctx = get_es_shared_active_context(sys);
        if (!ctx) {
            return;
        }

        gles_driver_texture *tex = ctx->binded_texture();
        dispatcher *dp = sys->get_dispatcher();
        dispatch::egl_controller &controller = dp->get_egl_controller();
        drivers::graphics_driver *drv = sys->get_graphics_driver();

        if (target != GL_TEXTURE_2D_EMU) {
            controller.push_error(ctx, GL_INVALID_ENUM);
            return;
        }

        // Name 0 is the default texture object, which is legal to configure but never materialized.
        if (!tex) {
            return;
        }

        switch (pname) {
        case GL_TEXTURE_MAG_FILTER_EMU: {
            drivers::filter_option opt;
            if (!gl_enum_to_mag_filter(param, opt)) {
                controller.push_error(ctx, GL_INVALID_ENUM);
                return;
            }

            tex->set_mag_filter(param);
            break;
        }

        case GL_TEXTURE_MIN_FILTER_EMU: {
            drivers::filter_option opt;
            if (!gl_enum_to_min_filter(param, opt)) {
                controller.push_error(ctx, GL_INVALID_ENUM);
                return;
            }

            tex->set_min_filter(param);
            break;
        }

        case GL_TEXTURE_WRAP_S_EMU: {
            drivers::addressing_option opt;
            if (!gl_enum_to_addressing_option(param, opt)) {
                controller.push_error(ctx, GL_INVALID_ENUM);
                return;
            }

            tex->set_wrap_s(param);
            break;
        }
        
        case GL_TEXTURE_WRAP_T_EMU: {
            drivers::addressing_option opt;
            if (!gl_enum_to_addressing_option(param, opt)) {
                controller.push_error(ctx, GL_INVALID_ENUM);
                return;
            }

            tex->set_wrap_t(param);
            break;
        }

        case GL_GENERATE_MIPMAP_EMU:
            tex->set_auto_regenerate_mipmap(param != 0);
            break;

        case GL_TEXTURE_MAX_ANISOTROPHY_EMU: {
            if (!drv->support_extension(drivers::graphics_driver_extension_anisotrophy_filtering)) {
                controller.push_error(ctx, GL_INVALID_ENUM);
                return;
            }

            float max_max_ani = 1.0f;
            drv->query_extension_value(drivers::graphics_driver_extension_query_max_texture_max_anisotrophy, &max_max_ani);

            if (tex->max_anisotrophy() != param) {
                if ((param > max_max_ani) || (param < 1.0f)) {
                    controller.push_error(ctx, GL_INVALID_VALUE);
                    return;
                }

                ctx->cmd_builder_.set_texture_anisotrophy(tex->handle_value(), static_cast<float>(param));
                tex->set_max_anisotrophy(static_cast<float>(param));
            }

            break;
        }

        default:
            controller.push_error(ctx, GL_INVALID_ENUM);
            return;
        }
    }

    BRIDGE_FUNC_LIBRARY(void, gl_tex_parameter_f_emu, std::uint32_t target, std::uint32_t pname, float param) {
        if (pname == GL_TEXTURE_MAX_ANISOTROPHY_EMU) {
            egl_context_es_shared *ctx = get_es_shared_active_context(sys);
            if (!ctx) {
                return;
            }

            gles_driver_texture *tex = ctx->binded_texture();
            dispatcher *dp = sys->get_dispatcher();
            dispatch::egl_controller &controller = dp->get_egl_controller();
            drivers::graphics_driver *drv = sys->get_graphics_driver();

            if (!tex) {
                return;
            }

            if (!drv->support_extension(drivers::graphics_driver_extension_anisotrophy_filtering)) {
                controller.push_error(ctx, GL_INVALID_ENUM);
                return;
            }

            float max_max_ani = 1.0f;
            drv->query_extension_value(drivers::graphics_driver_extension_query_max_texture_max_anisotrophy, &max_max_ani);

            if (tex->max_anisotrophy() != param) {
                if ((param > max_max_ani) || (param < 1.0f)) {
                    controller.push_error(ctx, GL_INVALID_VALUE);
                    return;
                }

                ctx->cmd_builder_.set_texture_anisotrophy(tex->handle_value(), param);
                tex->set_max_anisotrophy(param);
            }
        } else {
            gl_tex_parameter_i_emu(sys, target, pname, static_cast<std::int32_t>(param));
        }
    }

    BRIDGE_FUNC_LIBRARY(void, gl_tex_parameter_x_emu, std::uint32_t target, std::uint32_t pname, gl_fixed param) {
        if (pname == GL_TEXTURE_MAX_ANISOTROPHY_EMU) {
            gl_tex_parameter_f_emu(sys, target, pname, FIXED_32_TO_FLOAT(param));
            return;
        }

        gl_tex_parameter_i_emu(sys, target, pname, static_cast<std::int32_t>(param));
    }

    BRIDGE_FUNC_LIBRARY(void, gl_tex_parameter_iv_emu, std::uint32_t target, std::uint32_t pname, std::int32_t* param) {
        gl_tex_parameter_i_emu(sys, target, pname, *param);
    }

    BRIDGE_FUNC_LIBRARY(void, gl_tex_parameter_fv_emu, std::uint32_t target, std::uint32_t pname, float* param) {
        gl_tex_parameter_i_emu(sys, target, pname, static_cast<std::int32_t>(*param));
    }

    BRIDGE_FUNC_LIBRARY(void, gl_tex_parameter_xv_emu, std::uint32_t target, std::uint32_t pname, gl_fixed* param) {
        gl_tex_parameter_i_emu(sys, target, pname, static_cast<std::int32_t>(*param));
    }

    BRIDGE_FUNC_LIBRARY(void, gl_line_width_emu, float width) {
        egl_context_es_shared *ctx = get_es_shared_active_context(sys);
        if (!ctx) {
            return;
        }

        dispatcher *dp = sys->get_dispatcher();
        dispatch::egl_controller &controller = dp->get_egl_controller();

        if (width < 0) {
            controller.push_error(ctx, GL_INVALID_VALUE);
            return;
        }

        ctx->line_width_ = width;
        ctx->state_change_tracker_ |= egl_context_es_shared::STATE_CHANGED_LINE_WIDTH;
    }

    BRIDGE_FUNC_LIBRARY(void, gl_line_widthx_emu, gl_fixed width) {
        gl_line_width_emu(sys, FIXED_32_TO_FLOAT(width));
    }

    
    BRIDGE_FUNC_LIBRARY(void, gl_finish_emu) {
        egl_wait_gl_emu(sys);
    }
    
    BRIDGE_FUNC_LIBRARY(void, gl_flush_emu) {
        egl_context_es_shared *ctx = get_es_shared_active_context(sys);
        if (!ctx) {
            return;
        }

        ctx->flush_to_driver(sys->get_dispatcher()->get_egl_controller(), sys->get_graphics_driver());
    }
    
    BRIDGE_FUNC_LIBRARY(void, gl_polygon_offset_emu, float factors, float units) {
        egl_context_es_shared *ctx = get_es_shared_active_context(sys);
        if (!ctx) {
            return;
        }

        ctx->polygon_offset_factor_ = factors;
        ctx->polygon_offset_units_ = units;

        ctx->state_change_tracker_ |= egl_context_es_shared::STATE_CHANGED_DEPTH_BIAS;
    }

    BRIDGE_FUNC_LIBRARY(void, gl_polygon_offsetx_emu, gl_fixed factors, gl_fixed units) {
        gl_polygon_offset_emu(sys, FIXED_32_TO_FLOAT(factors), FIXED_32_TO_FLOAT(units));
    }

    BRIDGE_FUNC_LIBRARY(void, gl_pixel_storei_emu, std::uint32_t pname, std::int32_t param) {
        egl_context_es_shared *ctx = get_es_shared_active_context(sys);
        if (!ctx) {
            return;
        }
        
        dispatcher *dp = sys->get_dispatcher();
        dispatch::egl_controller &controller = dp->get_egl_controller();

        if ((param != 1) && (param != 2) && (param != 4) && (param != 8)) {
            controller.push_error(ctx, GL_INVALID_VALUE);
            return;
        }

        switch (pname) {
        case GL_PACK_ALIGNMENT_EMU:
            ctx->pack_alignment_ = static_cast<std::uint32_t>(param);
            break;

        case GL_UNPACK_ALIGNMENT_EMU:
            ctx->unpack_alignment_ = static_cast<std::uint32_t>(param);
            break;

        default:
            controller.push_error(ctx, GL_INVALID_ENUM);
            return;
        }
    }
    
    BRIDGE_FUNC_LIBRARY(void, gl_depth_rangef_emu, float near, float far) {
        egl_context_es_shared *ctx = get_es_shared_active_context(sys);
        if (!ctx) {
            return;
        }

        if ((ctx->depth_range_max_ != far) || (ctx->depth_range_min_ != near)) {
            ctx->state_change_tracker_ |= egl_context_es_shared::STATE_CHANGED_DEPTH_RANGE;
        }

        ctx->depth_range_min_ = near;
        ctx->depth_range_max_ = far;
    }

    BRIDGE_FUNC_LIBRARY(void, gl_depth_rangex_emu, gl_fixed near, gl_fixed far) {
        gl_depth_rangef_emu(sys, FIXED_32_TO_FLOAT(near), FIXED_32_TO_FLOAT(far));
    }

    BRIDGE_FUNC_LIBRARY(void, gl_get_tex_parameter_iv_emu, std::uint32_t target, std::uint32_t pname, std::uint32_t *param) {
        egl_context_es_shared *ctx = get_es_shared_active_context(sys);
        if (!ctx) {
            return;
        }
        
        dispatcher *dp = sys->get_dispatcher();
        dispatch::egl_controller &controller = dp->get_egl_controller();

        if (target != GL_TEXTURE_2D_EMU) {
            controller.push_error(ctx, GL_INVALID_ENUM);
            return;
        }

        gles_driver_texture *tex = ctx->binded_texture();
        if (!tex) {
            controller.push_error(ctx, GL_INVALID_OPERATION);
            return;
        }

        switch (pname) {
        case GL_TEXTURE_MIN_FILTER_EMU:
            *param = tex->get_min_filter();
            break;

        case GL_TEXTURE_MAG_FILTER_EMU:
            *param = tex->get_mag_filter();
            break;

        case GL_TEXTURE_WRAP_S_EMU:
            *param = tex->get_wrap_s();
            break;

        case GL_TEXTURE_WRAP_T_EMU:
            *param = tex->get_wrap_t();
            break;

        case GL_GENERATE_MIPMAP_EMU:
            *param = (tex->auto_regenerate_mipmap() ? 1 : 0);
            break;

        default:
            controller.push_error(ctx, GL_INVALID_ENUM);
            return;
        }
    }
    
    BRIDGE_FUNC_LIBRARY(void, gl_get_tex_parameter_fv_emu, std::uint32_t target, std::uint32_t pname, float *param) {
        std::uint32_t value_real = 0;
        gl_get_tex_parameter_iv_emu(sys, target, pname, &value_real);

        *param = static_cast<float>(value_real);
    }

    BRIDGE_FUNC_LIBRARY(void, gl_get_tex_parameter_xv_emu, std::uint32_t target, std::uint32_t pname, gl_fixed *param) {
        std::uint32_t value_real = 0;
        gl_get_tex_parameter_iv_emu(sys, target, pname, &value_real);

        *param = static_cast<gl_fixed>(value_real);
    }
    
    BRIDGE_FUNC_LIBRARY(void, gl_draw_arrays_emu, std::uint32_t mode, std::int32_t first_index, std::int32_t count) {
        egl_context_es_shared *ctx = get_es_shared_active_context(sys);
        if (!ctx) {
            return;
        }

        dispatcher *dp = sys->get_dispatcher();
        dispatch::egl_controller &controller = dp->get_egl_controller();
        drivers::graphics_driver *drv = sys->get_graphics_driver();

        drivers::graphics_primitive_mode prim_mode_drv;
        if (!convert_gl_enum_to_primitive_mode(mode, prim_mode_drv)) {
            controller.push_error(ctx, GL_INVALID_ENUM);
            return;
        }

        if (count < 0) {
            controller.push_error(ctx, GL_INVALID_VALUE);
            return;
        }

        if (count == 0) {
            return;
        }
        if (!ctx->prepare_for_draw(drv, controller, sys->get_kernel_system()->crr_process(), first_index, count, prim_mode_drv)) {
            LOG_ERROR(HLE_DISPATCHER, "Error while preparing GLES draw. This should not happen!");
            return;
        }

        auto *es1 = ctx->context_type() == EGL_GLES1_CONTEXT ? static_cast<egl_context_es1 *>(ctx) : nullptr;
        if (es1 && es1->needs_logic_op_emulation()) {
            es1->draw_logic_op(drv, controller, prim_mode_drv, count);
        } else {
            ctx->cmd_builder_.draw_arrays(prim_mode_drv, 0, count, false);
        }
 
        if (ctx->cmd_builder_.need_flush()) {
            ctx->flush_to_driver(controller, drv);
        }
    }

    BRIDGE_FUNC_LIBRARY(void, gl_draw_elements_emu, std::uint32_t mode, std::int32_t count, const std::uint32_t index_type,
        std::uint32_t indices_ptr) {
        egl_context_es_shared *ctx = get_es_shared_active_context(sys);
        if (!ctx) {
            return;
        }

        dispatcher *dp = sys->get_dispatcher();
        dispatch::egl_controller &controller = dp->get_egl_controller();
        drivers::graphics_driver *drv = sys->get_graphics_driver();

        drivers::graphics_primitive_mode prim_mode_drv;
        if (!convert_gl_enum_to_primitive_mode(mode, prim_mode_drv)) {
            controller.push_error(ctx, GL_INVALID_ENUM);
            return;
        }

        if (count < 0) {
            controller.push_error(ctx, GL_INVALID_VALUE);
            return;
        }

        drivers::data_format index_format_drv;
        std::size_t size_ibuffer = 0;

        switch (index_type) {
        case GL_UNSIGNED_BYTE_EMU:
            index_format_drv = drivers::data_format::byte;
            size_ibuffer = static_cast<std::size_t>(count);
            break;

        case GL_UNSIGNED_SHORT_EMU:
            index_format_drv = drivers::data_format::word;
            size_ibuffer = static_cast<std::size_t>(count * 2);
            break;

        default:
            controller.push_error(ctx, GL_INVALID_ENUM);
            return;
        }

        if (count == 0) {
            return;
        }

        kernel_system *kern = sys->get_kernel_system();
        std::uint8_t *indicies_data_raw = nullptr;

        std::int32_t total_vert = count;
        std::int32_t min_vert_index = 0x7FFFFFFF;
        bool relocated_indicies = false;

        static constexpr std::int32_t RELOCATE_INDICES_THRESHOLD = 200;

        if (ctx->binded_element_array_buffer_handle_ == 0) {
            indicies_data_raw = reinterpret_cast<std::uint8_t*>(kern->crr_process()->get_ptr_on_addr_space(indices_ptr));
 
            if (indicies_data_raw) {
                std::int32_t max_vert_index = 0;

                for (std::int32_t i = 0; i < count; i++) {
                    std::int32_t index = 0;
                    if (index_type == GL_UNSIGNED_BYTE_EMU) {
                        index = static_cast<std::int32_t>((reinterpret_cast<const std::uint8_t*>(indicies_data_raw))[i]);
                    } else {
                        index = static_cast<std::int32_t>((reinterpret_cast<const std::uint16_t*>(indicies_data_raw))[i]);
                    }

                    max_vert_index = common::max(index, max_vert_index);
                    min_vert_index = common::min(min_vert_index, index);
                }

                total_vert = max_vert_index + 1;
                
                if (min_vert_index >= RELOCATE_INDICES_THRESHOLD) {
                    std::uint8_t *normalized_indicies = reinterpret_cast<std::uint8_t*>(malloc((index_type == GL_UNSIGNED_BYTE_EMU) ? count : count * 2));
                    
                    for (std::int32_t i = 0; i < count; i++) {
                        if (index_type == GL_UNSIGNED_BYTE_EMU) {
                            (reinterpret_cast<std::uint8_t*>(normalized_indicies))[i] = static_cast<std::uint8_t>((reinterpret_cast<const std::uint8_t*>(indicies_data_raw))[i] - min_vert_index);
                        } else {
                            (reinterpret_cast<std::uint16_t*>(normalized_indicies))[i] = static_cast<std::uint16_t>((reinterpret_cast<const std::uint16_t*>(indicies_data_raw))[i] - min_vert_index);
                        }
                    }

                    indicies_data_raw = normalized_indicies;
                    total_vert -= min_vert_index;

                    relocated_indicies = true;
                } else {
                    min_vert_index = 0;
                }
            }
        } else {
            // Client-side attribute arrays must cover the highest referenced vertex, not just count vertices.
            const gles_driver_buffer *index_buffer = ctx->binded_buffer(false);
            const std::int32_t max_vert_index = index_buffer ? index_buffer->max_index(indices_ptr, count, index_type) : -1;

            if (max_vert_index >= 0) {
                min_vert_index = 0;
                total_vert = max_vert_index + 1;
            } else {
                min_vert_index = -1;
            }
        }

        auto *es1 = ctx->context_type() == EGL_GLES1_CONTEXT ? static_cast<egl_context_es1 *>(ctx) : nullptr;
        if (es1 && es1->needs_logic_op_emulation()) {
            auto *buffer = ctx->binded_buffer(false);
            const auto *indices = buffer ? buffer->index_data(indices_ptr) : indicies_data_raw;
            if (min_vert_index < 0 || !indices) {
                controller.push_error(ctx, GL_INVALID_OPERATION);
            } else if (ctx->prepare_for_draw(drv, controller, kern->crr_process(), min_vert_index, total_vert, prim_mode_drv)) {
                es1->draw_logic_op(drv, controller, prim_mode_drv, count, indices, index_type == GL_UNSIGNED_SHORT_EMU ? 2 : 1);
            }
            if (relocated_indicies) {
                free(indicies_data_raw);
            }
            if (ctx->cmd_builder_.need_flush()) {
                ctx->flush_to_driver(controller, drv);
            }
            return;
        }

        gles_driver_buffer *binded_elem_buffer_managed = ctx->binded_buffer(false);

        if (!binded_elem_buffer_managed) {
            // Upload it to a temp buffer (sadly!)
            if (!indicies_data_raw) {
                LOG_ERROR(HLE_DISPATCHER, "Interpreting indices pointer as a real pointer, but invalid!");
                controller.push_error(ctx, GL_INVALID_OPERATION);

                return;
            }

            if (!ctx->index_buffer_pusher_.is_initialized()) {
                ctx->index_buffer_pusher_.initialize(common::MB(2));
            }

            std::size_t offset_bytes = 0;
            drivers::handle to_bind = ctx->index_buffer_pusher_.push_buffer(drv, indicies_data_raw, size_ibuffer, offset_bytes);

            ctx->cmd_builder_.set_index_buffer(to_bind);
            indices_ptr = static_cast<std::uint32_t>(offset_bytes);

            if (relocated_indicies) {
                free(indicies_data_raw);
            }
        } else {
            ctx->cmd_builder_.set_index_buffer(binded_elem_buffer_managed->handle_value());
        }

        if (!ctx->prepare_for_draw(drv, controller, sys->get_kernel_system()->crr_process(), min_vert_index, total_vert, prim_mode_drv)) {
            LOG_ERROR(HLE_DISPATCHER, "Error while preparing GLES draw. This should not happen!");
            return;
        }

        ctx->cmd_builder_.draw_indexed(prim_mode_drv, count, index_format_drv, static_cast<int>(indices_ptr), 0);

        if (ctx->cmd_builder_.need_flush()) {
            ctx->flush_to_driver(controller, drv);
        }
    }

    BRIDGE_FUNC_LIBRARY(void, gl_blend_func_separate_emu, std::uint32_t source_rgb, std::uint32_t dest_rgb, std::uint32_t source_a, std::uint32_t dest_a) {
        egl_context_es_shared *ctx = get_es_shared_active_context(sys);
        if (!ctx) {
            return;
        }

        dispatcher *dp = sys->get_dispatcher();
        dispatch::egl_controller &controller = dp->get_egl_controller();

        drivers::blend_factor source_factor_driver;
        drivers::blend_factor dest_factor_driver;

        if (!convert_gl_factor_to_driver_enum(source_rgb, source_factor_driver) || !convert_gl_factor_to_driver_enum(dest_rgb, dest_factor_driver)) {
            controller.push_error(ctx, GL_INVALID_ENUM);
            return;
        }

        ctx->source_blend_factor_rgb_ = source_factor_driver;
        ctx->dest_blend_factor_rgb_ = dest_factor_driver;
        
        if (!convert_gl_factor_to_driver_enum(source_a, source_factor_driver) || !convert_gl_factor_to_driver_enum(dest_a, dest_factor_driver)) {
            controller.push_error(ctx, GL_INVALID_ENUM);
            return;
        }
        
        ctx->source_blend_factor_a_ = source_factor_driver;
        ctx->dest_blend_factor_a_ = dest_factor_driver;

        ctx->state_change_tracker_ |= egl_context_es_shared::STATE_CHANGED_BLEND_FACTOR;
    }

    BRIDGE_FUNC_LIBRARY(void, gl_blend_equation_emu, std::uint32_t mode) {
        egl_context_es_shared *ctx = get_es_shared_active_context(sys);
        if (!ctx) {
            return;
        }

        dispatcher *dp = sys->get_dispatcher();
        dispatch::egl_controller &controller = dp->get_egl_controller();
        drivers::blend_equation driver_equation = drivers::blend_equation::add;

        if (!convert_gl_equation_to_driver_enum(mode, driver_equation)) {
            controller.push_error(ctx, GL_INVALID_ENUM);
            return;
        }

        ctx->blend_equation_rgb_ = ctx->blend_equation_a_ = driver_equation;
        ctx->state_change_tracker_ |= egl_context_es_shared::STATE_CHANGED_BLEND_FACTOR;
    }

    BRIDGE_FUNC_LIBRARY(void, gl_blend_equation_separate_emu, std::uint32_t rgb_mode, std::uint32_t a_mode) {
        egl_context_es_shared *ctx = get_es_shared_active_context(sys);
        if (!ctx) {
            return;
        }

        dispatcher *dp = sys->get_dispatcher();
        dispatch::egl_controller &controller = dp->get_egl_controller();
        drivers::blend_equation driver_equation_rgb = drivers::blend_equation::add;
        drivers::blend_equation driver_equation_a = drivers::blend_equation::add;

        if (!convert_gl_equation_to_driver_enum(rgb_mode, driver_equation_rgb) ||
            !convert_gl_equation_to_driver_enum(a_mode, driver_equation_a)) {
            controller.push_error(ctx, GL_INVALID_ENUM);
            return;
        }

        ctx->blend_equation_rgb_ = driver_equation_rgb;
        ctx->blend_equation_a_ = driver_equation_a;

        ctx->state_change_tracker_ |= egl_context_es_shared::STATE_CHANGED_BLEND_FACTOR;
    }

    BRIDGE_FUNC_LIBRARY(address, gl_get_string_emu, std::uint32_t pname) {
        egl_context_es_shared *ctx = get_es_shared_active_context(sys);
        if (!ctx) {
            return 0;
        }

        dispatcher *dp = sys->get_dispatcher();
        dispatch::egl_controller &controller = dp->get_egl_controller();

        if ((pname != GL_EXTENSIONS) && (pname != GL_VENDOR) && (pname != GL_RENDERER) && (pname != GL_VERSION) && (pname != GL_SHADING_LANGUAGE_VERSION_EMU)) {
            controller.push_error(ctx, GL_INVALID_ENUM);
            return 0;
        }

        // Move to ES2 enumerators!
        if ((ctx->context_type() == EGL_GLES2_CONTEXT) && (pname != GL_SHADING_LANGUAGE_VERSION_EMU)) {
            pname = (pname - GLES_STATIC_STRING_KEY_VENDOR) + GLES_STATIC_STRING_KEY_VENDOR_ES2;
        }

        address res = dp->retrieve_static_string(pname);
        if (res == 0) {
            controller.push_error(ctx, GL_INVALID_ENUM);
        }
        return res;
    }
    
    // NOTE: boolean cast not handled!
    void gl_get_implv_emu(eka2l1::system *sys, std::uint32_t pname, void *params, gles_get_data_type data_type) {
        egl_context_es_shared *ctx = get_es_shared_active_context(sys);
        if (!ctx) {
            return;
        }

        dispatcher *dp = sys->get_dispatcher();
        dispatch::egl_controller &controller = dp->get_egl_controller();
        drivers::graphics_driver *drv = sys->get_graphics_driver();
        
        if (!params) {
            controller.push_error(ctx, GL_INVALID_VALUE);
            return;
        }

        if (!ctx->get_data(drv, pname, params, data_type)) {
            controller.push_error(ctx, GL_INVALID_ENUM);
            return;
        }
    }

    BRIDGE_FUNC_LIBRARY(void, gl_get_floatv_emu, std::uint32_t pname, float *params) {
        gl_get_implv_emu(sys, pname, params, GLES_GET_DATA_TYPE_FLOAT);
    }

    BRIDGE_FUNC_LIBRARY(void, gl_get_integerv_emu, std::uint32_t pname, std::uint32_t *params) {
        gl_get_implv_emu(sys, pname, params, GLES_GET_DATA_TYPE_INTEGER);
    }
    
    BRIDGE_FUNC_LIBRARY(void, gl_get_fixedv_emu, std::uint32_t pname, gl_fixed *params) {
        gl_get_implv_emu(sys, pname, params, GLES_GET_DATA_TYPE_FIXED);
    }

    BRIDGE_FUNC_LIBRARY(void, gl_get_booleanv_emu, std::uint32_t pname, std::uint8_t *params) {
        gl_get_implv_emu(sys, pname, params, GLES_GET_DATA_TYPE_BOOLEAN);
    }

    BRIDGE_FUNC_LIBRARY(void, gl_enable_emu, std::uint32_t cap) {
        egl_context_es_shared *ctx = get_es_shared_active_context(sys);
        if (!ctx) {
            return;
        }

        dispatcher *dp = sys->get_dispatcher();
        dispatch::egl_controller &controller = dp->get_egl_controller();

        if (!ctx->enable(cap)) {
            controller.push_error(ctx, GL_INVALID_ENUM);
        }
    }

    BRIDGE_FUNC_LIBRARY(void, gl_disable_emu, std::uint32_t cap) {
        egl_context_es_shared *ctx = get_es_shared_active_context(sys);
        if (!ctx) {
            return;
        }

        dispatcher *dp = sys->get_dispatcher();
        dispatch::egl_controller &controller = dp->get_egl_controller();

        if (!ctx->disable(cap)) {
            controller.push_error(ctx, GL_INVALID_ENUM);
        }
    }

    BRIDGE_FUNC_LIBRARY(std::int32_t, gl_is_enabled_emu, std::uint32_t cap) {
        egl_context_es_shared *ctx = get_es_shared_active_context(sys);
        if (!ctx) {
            return 0;
        }
        
        dispatcher *dp = sys->get_dispatcher();
        dispatch::egl_controller &controller = dp->get_egl_controller();

        bool is_enabled_result = false;
        if (!ctx->is_enabled(cap, is_enabled_result)) {
            controller.push_error(ctx, GL_INVALID_ENUM);
            return 0;
        }

        return static_cast<std::int32_t>(is_enabled_result);
    }
    
    BRIDGE_FUNC_LIBRARY(void, gl_blend_color_emu, float red, float green, float blue, float alpha) {
        egl_context_es_shared *ctx = get_es_shared_active_context(sys);
        if (!ctx) {
            return;
        }

        ctx->blend_colour_[0] = red;
        ctx->blend_colour_[1] = green;
        ctx->blend_colour_[2] = blue;
        ctx->blend_colour_[3] = alpha;
        ctx->state_change_tracker_ |= egl_context_es_shared::STATE_CHANGED_BLEND_COLOUR;
    }
    
    BRIDGE_FUNC_LIBRARY(void, gl_generate_mipmap_emu, std::uint32_t pname) {
        egl_context_es_shared *ctx = get_es_shared_active_context(sys);
        if (!ctx) {
            return;
        }

        dispatcher *dp = sys->get_dispatcher();
        dispatch::egl_controller &controller = dp->get_egl_controller();
        gles_driver_texture *tex = ctx->binded_texture();
        std::uint32_t match_result = tex->target_matched(pname);

        if (match_result != 0) {
            controller.push_error(ctx, match_result);
            return;
        }

        if (!tex->is_mipmap_generated()) {
            ctx->cmd_builder_.regenerate_mips(tex->handle_value());
            tex->set_mipmap_generated(true);
        }
    }
}
