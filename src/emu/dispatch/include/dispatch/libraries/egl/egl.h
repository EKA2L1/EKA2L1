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

#pragma once

#include <dispatch/libraries/egl/def.h>
#include <utils/guest/fbs.h>
#include <dispatch/def.h>

#include <utils/guest/window.h>

namespace eka2l1::dispatch {
    void copy_egl_pixmap_pixels(const std::uint8_t *rgba, std::uint8_t *data, const eka2l1::vec2 &size,
        std::int32_t stride, epoc::display_mode mode);
    BRIDGE_FUNC_LIBRARY(egl_display, egl_get_display_emu, std::int32_t display_index);
    BRIDGE_FUNC_LIBRARY(egl_boolean, egl_initialize_emu, egl_display display, std::int32_t *major, std::int32_t *minor);
    BRIDGE_FUNC_LIBRARY(egl_boolean, egl_terminate_emu, egl_display display);
    BRIDGE_FUNC_LIBRARY(egl_boolean, egl_get_configs_emu, egl_display display, egl_config *configs, std::int32_t config_array_size, std::int32_t *config_total_size);
    BRIDGE_FUNC_LIBRARY(egl_boolean, egl_choose_config_emu, egl_display display, std::int32_t *attrib_lists, egl_config *configs, std::int32_t config_array_size, std::int32_t *num_config_choosen);
    BRIDGE_FUNC_LIBRARY(egl_surface_handle, egl_create_window_surface_emu, egl_display display, std::uint32_t choosen_config_value, address win_addr, std::int32_t *additional_attribs);
    BRIDGE_FUNC_LIBRARY(egl_surface_handle, egl_window_attach_done_emu, std::int32_t attach_result);
    BRIDGE_FUNC_LIBRARY(egl_surface_handle, egl_create_pbuffer_surface_emu, egl_display display, std::uint32_t choosen_config_value, std::int32_t *additional_attribs);
    BRIDGE_FUNC_LIBRARY(egl_surface_handle, egl_create_pbuffer_from_client_buffer_emu, egl_display display, std::uint32_t buffer_type, std::uint32_t buffer, std::uint32_t choosen_config_value, std::int32_t *attribs);
    BRIDGE_FUNC_LIBRARY(egl_surface_handle, egl_create_pixmap_surface_emu, egl_display display, std::uint32_t config, utils::fbs_bitmap *pixmap, std::int32_t *attribs);
    BRIDGE_FUNC_LIBRARY(egl_context_handle, egl_create_context_emu, egl_display display, std::uint32_t choosen_config_value, egl_context_handle shared_context, std::int32_t *additional_attribs_);
    BRIDGE_FUNC_LIBRARY(egl_boolean, egl_make_current_emu, egl_display display, egl_surface_handle read_surface, egl_surface_handle write_surface, egl_context_handle context);
    BRIDGE_FUNC_LIBRARY(egl_boolean, egl_destroy_context_emu, egl_display display, egl_context_handle handle);
    BRIDGE_FUNC_LIBRARY(egl_boolean, egl_destroy_surface_emu, egl_display display, egl_surface_handle handle);
    BRIDGE_FUNC_LIBRARY(egl_boolean, egl_swap_buffers_emu, egl_display display, egl_surface_handle handle);
    BRIDGE_FUNC_LIBRARY(egl_boolean, egl_swap_interval_emu, egl_display display, std::int32_t interval);
    BRIDGE_FUNC_LIBRARY(egl_boolean, egl_query_surface_emu, egl_display display, egl_surface_handle handle, std::uint32_t attribute, std::int32_t *value);
    BRIDGE_FUNC_LIBRARY(std::int32_t, egl_get_error);
    BRIDGE_FUNC_LIBRARY(std::int32_t, egl_wait_native_emu, std::int32_t engine);
    BRIDGE_FUNC_LIBRARY(std::int32_t, egl_wait_gl_emu);
    BRIDGE_FUNC_LIBRARY(address, egl_query_string_emu, egl_display display, std::uint32_t param);
    BRIDGE_FUNC_LIBRARY(egl_boolean, egl_get_config_attrib_emu, egl_display display, std::uint32_t config, std::uint32_t attribute, std::uint32_t *value);
    BRIDGE_FUNC_LIBRARY(egl_context_handle, egl_get_current_context_emu);
    BRIDGE_FUNC_LIBRARY(egl_display, egl_get_current_display_emu);
    BRIDGE_FUNC_LIBRARY(egl_surface_handle, egl_get_current_surface_emu, std::uint32_t which);
    BRIDGE_FUNC_LIBRARY(egl_boolean, egl_copy_buffers_emu, egl_display display, egl_surface_handle handle, void *native_pixmap);
    BRIDGE_FUNC_LIBRARY(address, egl_get_proc_address_emu, const char *procname);
    BRIDGE_FUNC_LIBRARY(egl_boolean, egl_query_profiling_data_nok_emu, egl_display display,
        std::uint32_t query_bits, std::int32_t *data, std::int32_t data_size, std::int32_t *data_count);
    BRIDGE_FUNC_LIBRARY(egl_boolean, egl_bind_api_emu, const std::uint32_t bind_api);
    BRIDGE_FUNC_LIBRARY(egl_boolean, egl_surface_attrib_emu, egl_display display, egl_surface_handle read_surface,
        std::int32_t attribute, std::int32_t value);
    BRIDGE_FUNC_LIBRARY(egl_boolean, egl_bind_tex_image_emu, egl_display display, egl_surface_handle surface_h, std::int32_t buffer);
    BRIDGE_FUNC_LIBRARY(egl_boolean, egl_release_tex_image_emu, egl_display display, egl_surface_handle surface_h, std::int32_t buffer);
    BRIDGE_FUNC_LIBRARY(address, egl_create_endpoint_nok_emu, egl_display display, std::uint32_t type, std::uint32_t source_type,
        address source, std::int32_t *attrib_list);
    BRIDGE_FUNC_LIBRARY(egl_boolean, egl_destroy_endpoint_nok_emu, egl_display display, address endpoint);
    BRIDGE_FUNC_LIBRARY(std::int32_t, egl_get_endpoint_attrib_nok_emu, egl_display display, address endpoint, std::int32_t attrib);
    BRIDGE_FUNC_LIBRARY(egl_boolean, egl_set_endpoint_attrib_nok_emu, egl_display display, address endpoint, std::int32_t attrib, std::int32_t value);
    BRIDGE_FUNC_LIBRARY(egl_boolean, egl_endpoint_begin_streaming_nok_emu, egl_display display, address endpoint);
    BRIDGE_FUNC_LIBRARY(egl_boolean, egl_endpoint_end_streaming_nok_emu, egl_display display, address endpoint);
    BRIDGE_FUNC_LIBRARY(address, egl_acquire_image_nok_emu, egl_display display, address endpoint);
    BRIDGE_FUNC_LIBRARY(egl_boolean, egl_release_image_nok_emu, egl_display display, address endpoint, address image, std::uint32_t api);
    BRIDGE_FUNC_LIBRARY(std::int32_t, egl_get_endpoint_dirty_area_nok_emu, egl_display display, address endpoint, std::int32_t *rects,
        std::int32_t start_rect, std::int32_t max_rects, egl_boolean collapse);
    BRIDGE_FUNC_LIBRARY(egl_boolean, egl_endpoint_request_notification_nok_emu, egl_display display, address endpoint, address sync);
    BRIDGE_FUNC_LIBRARY(egl_boolean, egl_endpoint_cancel_notification_nok_emu, egl_display display, address endpoint);
    BRIDGE_FUNC_LIBRARY(egl_boolean, egl_destroy_image_khr_emu, egl_display display, address image);
}
