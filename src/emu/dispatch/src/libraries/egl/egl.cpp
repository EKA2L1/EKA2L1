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

#include <dispatch/libraries/egl/egl.h>
#include <dispatch/libraries/gles1/def.h>
#include <dispatch/libraries/gles2/def.h>
#include <dispatch/libraries/gles_shared/gles_shared.h>
#include <dispatch/libraries/vg/gnuVG_context.hh>
#include <dispatch/libraries/vg/gnuVG_emuutils.hh>
#include <dispatch/libraries/vg/gnuVG_image.hh>
#include <dispatch/dispatcher.h>
#include <kernel/kernel.h>

#include <system/epoc.h>
#include <services/window/window.h>
#include <services/window/classes/winuser.h>
#include <services/fbs/bitmap.h>
#include <services/fbs/fbs.h>

#include <drivers/itc.h>
#include <drivers/graphics/graphics.h>

#include <utils/guest/fbs.h>

namespace eka2l1::dispatch {
    // First bit is surface type, and second bit is buffer size bits
    static constexpr std::uint32_t EGL_EMU_CONFIG_LIST_VALS[] = {
        // GLES1
        0b100010, 0b010, 0b100100, 0b100, 0b100110, 0b110,
        // GLES2
        0b1010, 0b1100, 0b1110,
        // VG
        0b10010, 0b10100, 0b10110,
    };

    static constexpr std::uint32_t EGL_EMU_CONFIG_LIST_VALS_LENGTH = sizeof(EGL_EMU_CONFIG_LIST_VALS) / sizeof(std::uint32_t);

    void copy_egl_pixmap_pixels(const std::uint8_t *rgba, std::uint8_t *data, const eka2l1::vec2 &size,
        const std::int32_t stride, const epoc::display_mode mode) {
        for (int y = 0; y < size.y; y++) {
            auto *row = data + y * stride;
            const auto *source = rgba + (size.y - y - 1) * size.x * 4;
            for (int x = 0; x < size.x; x++, source += 4) {
                if (mode == epoc::display_mode::color64k) {
                    const std::uint16_t pixel = ((source[0] >> 3) << 11) | ((source[1] >> 2) << 5) | (source[2] >> 3);
                    std::memcpy(row + x * 2, &pixel, 2);
                } else {
                    const int bytes = mode == epoc::display_mode::color16m ? 3 : 4;
                    row[x * bytes] = source[2];
                    row[x * bytes + 1] = source[1];
                    row[x * bytes + 2] = source[0];
                    if (bytes == 4) {
                        row[x * bytes + 3] = mode == epoc::display_mode::color16ma ? source[3] : 255;
                    }
                }
            }
        }
    }

    static void egl_push_error(system *sys, const std::int32_t error) {
        dispatcher *dp = sys->get_dispatcher();
        kernel_system *kern = sys->get_kernel_system();
        kernel::thread *crr_thread = kern->crr_thread();
        dispatch::egl_controller &controller = dp->get_egl_controller();

        controller.push_egl_error(crr_thread->unique_id(), error);
    }

    BRIDGE_FUNC_LIBRARY(std::int32_t, egl_get_error) {
        dispatcher *dp = sys->get_dispatcher();
        kernel_system *kern = sys->get_kernel_system();
        kernel::thread *crr_thread = kern->crr_thread();
        dispatch::egl_controller &controller = dp->get_egl_controller();

        return controller.pop_egl_error(crr_thread->unique_id());
    }

    BRIDGE_FUNC_LIBRARY(egl_display, egl_get_display_emu, std::int32_t display_index) {
        dispatcher *dp = sys->get_dispatcher();

        if (display_index == 0) {
            return static_cast<egl_display>(dp->winserv_->get_current_focus_screen()->scr_config.screen_number + 1);
        }

        epoc::screen *scr = dp->winserv_->get_screen(display_index);
        if (scr) {
            return static_cast<egl_display>(display_index + 1);
        }

        return 0;
    }

    BRIDGE_FUNC_LIBRARY(egl_boolean, egl_initialize_emu, egl_display display, std::int32_t *major, std::int32_t *minor) {
        if (major) {
            *major = EGL_MAJOR_VERSION_EMU;
        }

        if (minor) {
            *minor = EGL_MINOR_VERSION_EMU;
        }

        return EGL_TRUE;
    }

    BRIDGE_FUNC_LIBRARY(egl_boolean, egl_terminate_emu, egl_display display) {
        // Every resource this display owns is released with the objects that hold
        // it, so there is nothing left to tear down here.
        return EGL_TRUE;
    }

    BRIDGE_FUNC_LIBRARY(egl_boolean, egl_get_configs_emu, egl_display display, egl_config *configs, std::int32_t config_array_size, std::int32_t *config_total_size) {        
        if (!config_total_size) {
            egl_push_error(sys, EGL_BAD_PARAMETER_EMU);
            return EGL_FALSE;
        }

        if (configs) {
            std::size_t length_to_fill = common::min(static_cast<std::uint32_t>(config_array_size), EGL_EMU_CONFIG_LIST_VALS_LENGTH);

            for (std::size_t i = 0; i < length_to_fill; i++) {
                configs[i].config_ = EGL_EMU_CONFIG_LIST_VALS[i];
            }
        }

        *config_total_size = EGL_EMU_CONFIG_LIST_VALS_LENGTH;
        return EGL_TRUE;
    }
    
    BRIDGE_FUNC_LIBRARY(egl_boolean, egl_choose_config_emu, egl_display display, std::int32_t *attrib_lists, egl_config *configs, std::int32_t config_array_size, std::int32_t *num_config_choosen) {
        if (!attrib_lists) {
            egl_push_error(sys, EGL_BAD_ATTRIBUTE_EMU);
            return EGL_FALSE;
        }

        if (!num_config_choosen) {
            egl_push_error(sys, EGL_BAD_PARAMETER_EMU);
            return EGL_FALSE;
        }

        std::int32_t surface_type = -1;
        std::int32_t total_color_bits_calculated = -1;
        std::int32_t total_color_bits_provided = -1;
        std::int32_t gles_context_type = EGL_OPENGL_ES1_BIT;
        std::int32_t depth_bits = 0;
        std::int32_t stencil_bits = 0;

        while (attrib_lists != nullptr) {
            std::uint32_t pname = *attrib_lists++;
            if ((pname == 0) || (pname == EGL_NONE_EMU)) {
                break;
            }
            std::int32_t param = *attrib_lists++;

            switch (pname) {
            case EGL_SURFACE_TYPE_EMU:
                surface_type = param;
                break;

            // Note: If this param is duplicated, it will break. Well, that's the user's problem right..
            case EGL_RED_SIZE_EMU:
            case EGL_GREEN_SIZE_EMU:
            case EGL_BLUE_SIZE_EMU:
            case EGL_ALPHA_SIZE_EMU:
                if (total_color_bits_calculated == -1) total_color_bits_calculated = param;
                else total_color_bits_calculated += param;

                break;

            case EGL_BUFFER_SIZE_EMU:
                total_color_bits_provided = param;
                break;

            case EGL_RENDERABLE_TYPE_EMU:
                gles_context_type = param;
                break;

            case EGL_DEPTH_SIZE_EMU:
                depth_bits = param;
                break;

            case EGL_STENCIL_SIZE_EMU:
                stencil_bits = param;
                break;

            default:
                break;
            }
        }

        if (total_color_bits_provided <= 0) {
            if (total_color_bits_calculated > 0) {
                total_color_bits_provided = total_color_bits_calculated;
            } else {
                total_color_bits_provided = 32;
            }
        }

        if (surface_type != -1) {
            if ((surface_type & (EGL_PBUFFER_BIT_EMU | EGL_WINDOW_BIT_EMU | EGL_PIXMAP_BIT_EMU)) == 0) {
                // This is not a fail. We don't support it now.
                *num_config_choosen = 0;
                return EGL_TRUE;
            }
        }

        std::uint32_t current_fill_index = 0;

        for (std::int32_t i = 0; i < EGL_EMU_CONFIG_LIST_VALS_LENGTH; i++) {
            egl_config config_parser(EGL_EMU_CONFIG_LIST_VALS[i]);
            if (config_parser.depth_bits() < depth_bits || config_parser.stencil_bits() < stencil_bits) {
                continue;
            }
            egl_config::target_context_version ver = config_parser.get_target_context_version();
            std::uint32_t egl_version_enum = EGL_OPENGL_ES1_BIT;

            if (ver == egl_config::EGL_TARGET_CONTEXT_ES2) {
                egl_version_enum = EGL_OPENGL_ES2_BIT;
            } else if (ver == egl_config::EGL_TARGET_CONTEXT_VG) {
                egl_version_enum = EGL_OPENVG_BIT;
            }

            if (gles_context_type & egl_version_enum) {
                if ((total_color_bits_provided <= 0) || (config_parser.buffer_size() >= total_color_bits_provided)) {
                    if (!configs) {
                        current_fill_index++;
                    } else {
                        if (current_fill_index < config_array_size) {
                            configs[current_fill_index++] = config_parser;
                        }
                    }
                }
            }
        }

        *num_config_choosen = current_fill_index;
        return EGL_TRUE;
    }

    namespace {
        struct guest_surface_configuration {
            std::uint32_t size;
            epoc::surface_id id;
            std::int32_t orientation;
            eka2l1::rect extent;
            eka2l1::rect viewport;
            std::uint32_t flip;
        };
        static_assert(sizeof(guest_surface_configuration) == 60);

        // Pushed below the caller's stack while the window learns its surface.
        struct window_attach_frame {
            address window;
            address set_background_surface;
            address return_address;
            egl_surface_handle surface;
            guest_surface_configuration configuration;
            std::uint32_t padding;
        };
        static_assert(sizeof(window_attach_frame) % 8 == 0);

        constexpr std::uint32_t EGL_WINDOW_ATTACH_DONE_FUNCTION = 0x146B;
        constexpr std::uint32_t SET_BACKGROUND_SURFACE_VTABLE_INDEX = 5;
    }

    // EGL_NOK_window_type_eglwindowbase: the surface becomes the window's background surface and
    // reaches the screen only through whoever observes the window.
    static egl_surface_handle create_eglwindowbase_surface(system *sys, address window_addr, egl_config config) {
        kernel_system *kern = sys->get_kernel_system();
        kernel::process *pr = kern->crr_process();
        dispatcher *dp = sys->get_dispatcher();
        dispatch::egl_controller &controller = dp->get_egl_controller();

        // REglStandAloneWindow (eglwindow.dll) keeps its state behind word 2; the size in pixels
        // sits at +4 there. No other REglWindowBase type ships on the supported firmware.
        const std::uint32_t *window = eka2l1::ptr<std::uint32_t>(window_addr).get(pr);
        const std::uint32_t *data = window ? eka2l1::ptr<std::uint32_t>(window[2]).get(pr) : nullptr;
        const std::uint32_t *vtable = window ? eka2l1::ptr<std::uint32_t>(window[0]).get(pr) : nullptr;
        if (!data || !vtable) {
            egl_push_error(sys, EGL_BAD_NATIVE_WINDOW_EMU);
            return EGL_NO_SURFACE_EMU;
        }

        const eka2l1::vec2 size(static_cast<std::int32_t>(data[1]), static_cast<std::int32_t>(data[2]));
        if ((size.x <= 0) || (size.y <= 0) || (size.x > 4096) || (size.y > 4096)) {
            egl_push_error(sys, EGL_BAD_NATIVE_WINDOW_EMU);
            return EGL_NO_SURFACE_EMU;
        }

        const address stub = dp->window_attach_stub(EGL_WINDOW_ATTACH_DONE_FUNCTION);
        drivers::handle hh = stub ? drivers::create_bitmap(sys->get_graphics_driver(), size, config.buffer_size(), config.depth_bits()) : 0;
        if (hh == 0) {
            egl_push_error(sys, EGL_BAD_ALLOC_EMU);
            return EGL_NO_SURFACE_EMU;
        }

        std::unique_ptr<egl_surface> result_surface = std::make_unique<egl_surface>(nullptr, nullptr, size, hh, config);
        result_surface->standalone_window_ = window_addr;
        result_surface->presented_ = std::make_shared<epoc::window_surface>();
        const epoc::surface_id surface_id = dp->winserv_->surfaces().add(result_surface->presented_);

        const egl_surface_handle result_handle = controller.add_managed_surface(result_surface);
        if (result_handle == EGL_NO_SURFACE_EMU) {
            egl_push_error(sys, EGL_BAD_ALLOC_EMU);
            return EGL_NO_SURFACE_EMU;
        }

        arm::core *cpu = sys->get_cpu();
        const address frame_addr = cpu->get_sp() - sizeof(window_attach_frame);
        window_attach_frame *frame = eka2l1::ptr<window_attach_frame>(frame_addr).get(pr);
        if (!frame) {
            controller.destroy_managed_surface(result_handle);
            egl_push_error(sys, EGL_BAD_ALLOC_EMU);
            return EGL_NO_SURFACE_EMU;
        }

        frame->window = window_addr;
        frame->set_background_surface = vtable[SET_BACKGROUND_SURFACE_VTABLE_INDEX];
        frame->return_address = cpu->get_lr();
        frame->surface = result_handle;
        frame->configuration = {};
        frame->configuration.size = sizeof(guest_surface_configuration);
        frame->configuration.id = surface_id;
        frame->configuration.extent = eka2l1::rect({ 0, 0 }, size);
        frame->configuration.extent.transform_to_symbian_rectangle();
        frame->configuration.viewport = frame->configuration.extent;

        cpu->set_sp(frame_addr);
        cpu->set_lr(stub);

        return result_handle;
    }

    BRIDGE_FUNC_LIBRARY(egl_surface_handle, egl_window_attach_done_emu, std::int32_t attach_result) {
        arm::core *cpu = sys->get_cpu();
        const address frame_addr = cpu->get_sp();
        window_attach_frame *frame = eka2l1::ptr<window_attach_frame>(frame_addr).get(sys->get_kernel_system()->crr_process());
        if (!frame) {
            return EGL_NO_SURFACE_EMU;
        }

        if (attach_result != epoc::error_none) {
            LOG_WARN(HLE_DISPATCHER, "EGL window rejected its background surface (error {})", attach_result);
        }

        cpu->set_lr(frame->return_address);
        cpu->set_sp(frame_addr + sizeof(window_attach_frame));
        return frame->surface;
    }

    BRIDGE_FUNC_LIBRARY(egl_surface_handle, egl_create_window_surface_emu, egl_display display, std::uint32_t choosen_config_value, address win_addr, std::int32_t *additional_attribs) {
        drivers::graphics_driver *driver = sys->get_graphics_driver();
        kernel_system *kern = sys->get_kernel_system();
        dispatcher *dp = sys->get_dispatcher();
        dispatch::egl_controller &controller = dp->get_egl_controller();

        egl_config choosen_config(choosen_config_value);

        if (choosen_config.buffer_size() > 32) {
            egl_push_error(sys, EGL_BAD_CONFIG);
            return EGL_NO_SURFACE_EMU;
        }
        
        utils::window_client_interface *win = eka2l1::ptr<utils::window_client_interface>(win_addr).get(kern->crr_process());
        if (!win) {
            egl_push_error(sys, EGL_BAD_NATIVE_WINDOW_EMU);
            return EGL_NO_SURFACE_EMU;
        }

        if (reinterpret_cast<const std::uint32_t *>(win)[1] == 0xFFFFFFFF) {
            return create_eglwindowbase_surface(sys, win_addr, choosen_config);
        }

        utils::window_session *ss = win->get_window_session(kern->crr_process());
        if (!ss) {
            egl_push_error(sys, EGL_BAD_NATIVE_WINDOW_EMU);
            return EGL_NO_SURFACE_EMU;
        }

        service::session *corresponded_session = kern->get<service::session>(ss->session_handle_);
        if (!corresponded_session) {
            egl_push_error(sys, EGL_BAD_NATIVE_WINDOW_EMU);
            return EGL_NO_SURFACE_EMU;
        }

        epoc::window_server_client *wclient = dp->winserv_->get_client(corresponded_session->unique_id());
        if (!wclient) {
            egl_push_error(sys, EGL_BAD_NATIVE_WINDOW_EMU);
            return EGL_NO_SURFACE_EMU;
        }

        epoc::canvas_base *canvas = reinterpret_cast<epoc::canvas_base*>(wclient->get_object(win->handle_));
        if (!canvas || (canvas->type != epoc::window_kind::client)) {
            egl_push_error(sys, EGL_BAD_NATIVE_WINDOW_EMU);
            return EGL_NO_SURFACE_EMU;
        }

        drivers::handle hh = drivers::create_bitmap(driver, canvas->size_for_egl_surface() * canvas->scr->display_scale_factor,
            choosen_config.buffer_size(), choosen_config.depth_bits());
        if (hh == 0) {
            egl_push_error(sys, EGL_BAD_CONFIG);
            return EGL_NO_SURFACE_EMU;
        }

        // NOTE: Symbian does not seems to check for surface created previously for this window (to throw EGL_BAD_ALLOC)
        std::unique_ptr<egl_surface> result_surface = std::make_unique<egl_surface>(canvas, canvas->scr, canvas->size_for_egl_surface(), hh, choosen_config);
        egl_surface_handle result_handle = controller.add_managed_surface(result_surface);

        if (result_handle == EGL_NO_SURFACE_EMU) {
            egl_push_error(sys, EGL_BAD_CONFIG);
            return EGL_NO_SURFACE_EMU;
        }

        return result_handle;
    }

    BRIDGE_FUNC_LIBRARY(egl_surface_handle, egl_create_pbuffer_surface_emu, egl_display display, std::uint32_t choosen_config_value, std::int32_t *additional_attribs) {
        if (!additional_attribs) {
            // I... Need .. To .. know .. the ... width... and ... weight .. of the surface !!!
            // ps: (given up on the three dots at the end)
            egl_push_error(sys, EGL_BAD_PARAMETER_EMU);
            return EGL_NO_SURFACE_EMU;
        }

        egl_config choosen_config(choosen_config_value);

        if (choosen_config.buffer_size() > 32) {
            egl_push_error(sys, EGL_BAD_CONFIG);
            return EGL_NO_SURFACE_EMU;
        }

        dispatcher *dp = sys->get_dispatcher();
        dispatch::egl_controller &controller = dp->get_egl_controller();

        epoc::screen *backed_screen = dp->winserv_->get_screen(display - 1);
        if (!backed_screen) {
            egl_push_error(sys, EGL_BAD_DISPLAY_EMU);
            return EGL_NO_SURFACE_EMU;
        }

        eka2l1::vec2 dim(0, 0);
        std::uint32_t texture_format = EGL_NO_TEXTURE_EMU;
        std::uint32_t texture_target = EGL_NO_TEXTURE_EMU;

        while (true) {
            std::int32_t pname = *additional_attribs++;
            if ((pname == 0) || (pname == EGL_NONE_EMU)) {
                break;
            }
            std::int32_t param = *additional_attribs++;
            switch (pname) {
            case EGL_WIDTH_EMU:
                dim.x = param;
                break;

            case EGL_HEIGHT_EMU:
                dim.y = param;
                break;

            case EGL_TEXTURE_FORMAT_EMU:
                texture_format = param;
                break;

            case EGL_TEXTURE_TARGET_EMU:
                texture_target = param;
                break;

            default:
                break;
            }
        }

        if ((dim.x == 0) || (dim.y == 0) || (dim.x > 2048) || (dim.y > 2048)) {
            egl_push_error(sys, EGL_BAD_ATTRIBUTE_EMU);
            return EGL_NO_SURFACE_EMU;
        }

        if ((texture_format == EGL_NO_TEXTURE_EMU) != (texture_target == EGL_NO_TEXTURE_EMU)) {
            egl_push_error(sys, EGL_BAD_MATCH_EMU);
            return EGL_NO_SURFACE_EMU;
        }

        drivers::graphics_driver *driver = sys->get_graphics_driver();

        drivers::handle hh = drivers::create_bitmap(driver, dim, choosen_config.buffer_size(), choosen_config.depth_bits());
        if (hh == 0) {
            egl_push_error(sys, EGL_BAD_CONFIG);
            return EGL_NO_SURFACE_EMU;
        }

        std::unique_ptr<egl_surface> result_surface = std::make_unique<egl_surface>(nullptr, backed_screen, dim, hh, choosen_config);

        result_surface->current_scale_ = 1.0f;
        result_surface->is_pbuffer_ = true;
        result_surface->texture_format_ = texture_format;
        egl_surface_handle result_handle = controller.add_managed_surface(result_surface);

        if (result_handle == EGL_NO_SURFACE_EMU) {
            egl_push_error(sys, EGL_BAD_CONFIG);
            return EGL_NO_SURFACE_EMU;
        }

        return result_handle;
    }
    
    BRIDGE_FUNC_LIBRARY(egl_surface_handle, egl_create_pbuffer_from_client_buffer_emu, egl_display display, std::uint32_t buffer_type,
        std::uint32_t buffer, std::uint32_t choosen_config_value, std::int32_t *attribs) {
        if (buffer_type != EGL_OPENVG_IMAGE_EMU) {
            egl_push_error(sys, EGL_BAD_PARAMETER_EMU);
            return EGL_NO_SURFACE_EMU;
        }

        dispatcher *dp = sys->get_dispatcher();
        dispatch::egl_controller &controller = dp->get_egl_controller();

        epoc::screen *backed_screen = dp->winserv_->get_screen(display - 1);
        if (!backed_screen) {
            egl_push_error(sys, EGL_BAD_DISPLAY_EMU);
            return EGL_NO_SURFACE_EMU;
        }

        gnuVG::GraphicState state;
        gnuVG::Context *vg_context = gnuVG::get_active_context(sys, &state);
        if (!vg_context) {
            egl_push_error(sys, EGL_BAD_ACCESS_EMU);
            return EGL_NO_SURFACE_EMU;
        }

        std::shared_ptr<gnuVG::Image> image = vg_context->get<gnuVG::Image>(static_cast<VGHandle>(buffer));
        if (!image) {
            egl_push_error(sys, EGL_BAD_PARAMETER_EMU);
            return EGL_NO_SURFACE_EMU;
        }

        egl_config choosen_config(choosen_config_value);
        const drivers::handle bitmap = image->share_as_bitmap(state, choosen_config.depth_bits());
        if (!bitmap) {
            egl_push_error(sys, EGL_BAD_ACCESS_EMU);
            return EGL_NO_SURFACE_EMU;
        }

        const gnuVG::Context::FrameBuffer *storage = image->get_framebuffer();
        std::unique_ptr<egl_surface> result_surface = std::make_unique<egl_surface>(nullptr, backed_screen,
            eka2l1::vec2(storage->width, storage->height), bitmap, choosen_config);

        result_surface->current_scale_ = 1.0f;
        result_surface->is_pbuffer_ = true;
        result_surface->client_buffer_ = image;

        const egl_surface_handle result_handle = controller.add_managed_surface(result_surface);
        if (result_handle == EGL_NO_SURFACE_EMU) {
            egl_push_error(sys, EGL_BAD_ALLOC_EMU);
        }

        return result_handle;
    }

    BRIDGE_FUNC_LIBRARY(egl_surface_handle, egl_create_pixmap_surface_emu, egl_display display, std::uint32_t config, utils::fbs_bitmap *pixmap, std::int32_t *attribs) {
        auto *kern = sys->get_kernel_system();
        auto *dp = sys->get_dispatcher();
        auto *screen = dp->winserv_->get_screen(display - 1);
        if (!screen) {
            egl_push_error(sys, EGL_BAD_DISPLAY_EMU);
            return EGL_NO_SURFACE_EMU;
        }
        if (std::find(std::begin(EGL_EMU_CONFIG_LIST_VALS), std::end(EGL_EMU_CONFIG_LIST_VALS), config)
            == std::end(EGL_EMU_CONFIG_LIST_VALS)) {
            egl_push_error(sys, EGL_BAD_CONFIG);
            return EGL_NO_SURFACE_EMU;
        }
        if (attribs && *attribs != EGL_NONE_EMU) {
            egl_push_error(sys, EGL_BAD_ATTRIBUTE_EMU);
            return EGL_NO_SURFACE_EMU;
        }
        auto *bitmap = pixmap ? pixmap->bitwise_bitmap_addr_.cast<epoc::bitwise_bitmap>().get(kern->crr_process()) : nullptr;
        auto *fbss = kern->get_by_name<fbs_server>(epoc::get_fbs_server_name_by_epocver(kern->get_epoc_version()));
        if (!bitmap || !fbss || fbss->readable_bytes_from(reinterpret_cast<const std::uint8_t *>(bitmap)) < sizeof(*bitmap)
            || bitmap->uid_ != epoc::bitwise_bitmap_uid || !bitmap->data_pointer(fbss)
            || bitmap->compression_type() != epoc::bitmap_file_no_compression) {
            egl_push_error(sys, EGL_BAD_NATIVE_PIXMAP_EMU);
            return EGL_NO_SURFACE_EMU;
        }
        const auto mode = bitmap->current_display_mode();
        const auto dim = bitmap->header_.size_pixels;
        egl_config chosen(config);
        if (dim.x <= 0 || dim.y <= 0 || dim.x > MAX_EGL_FB_WIDTH || dim.y > MAX_EGL_FB_HEIGHT
            || (mode != epoc::display_mode::color64k && mode != epoc::display_mode::color16m
                && mode != epoc::display_mode::color16mu && mode != epoc::display_mode::color16ma)
            || chosen.buffer_size() != bitmap->header_.bit_per_pixels) {
            egl_push_error(sys, EGL_BAD_MATCH_EMU);
            return EGL_NO_SURFACE_EMU;
        }
        const auto valid_pixels = [bitmap, fbss, dim, mode]() {
            if (bitmap->header_.size_pixels != dim || bitmap->current_display_mode() != mode
                || bitmap->byte_width_ != epoc::get_byte_width(dim.x, bitmap->header_.bit_per_pixels)
                || bitmap->compression_type() != epoc::bitmap_file_no_compression) {
                return false;
            }
            return fbss->readable_bytes_from(bitmap->data_pointer(fbss))
                >= static_cast<std::size_t>(bitmap->byte_width_) * dim.y;
        };
        if (!valid_pixels()) {
            egl_push_error(sys, EGL_BAD_NATIVE_PIXMAP_EMU);
            return EGL_NO_SURFACE_EMU;
        }
        auto *driver = sys->get_graphics_driver();
        const auto handle = drivers::create_bitmap(driver, dim, chosen.buffer_size(), chosen.depth_bits());
        if (!handle) {
            egl_push_error(sys, EGL_BAD_ALLOC_EMU);
            return EGL_NO_SURFACE_EMU;
        }
        auto surface = std::make_unique<egl_surface>(nullptr, screen, dim, handle, chosen);
        surface->current_scale_ = 1.0f;
        auto *target = surface.get();
        surface->pixmap_readback_ = std::make_shared<std::function<void()>>([sys, fbss, bitmap, target, mode, dim, valid_pixels]() {
            if (!valid_pixels()) {
                return;
            }
            auto *data = bitmap->data_pointer(fbss);
            if (!data) {
                return;
            }
            auto *driver = sys->get_graphics_driver();
            if (target->bounded_context_) {
                target->bounded_context_->flush_to_driver(sys->get_dispatcher()->get_egl_controller(), driver, true);
            }
            std::vector<std::uint8_t> rgba(dim.x * dim.y * 4);
            if (!drivers::read_bitmap(driver, target->handle_, { 0, 0 }, dim, 32, rgba.data())) {
                return;
            }
            copy_egl_pixmap_pixels(rgba.data(), data, dim, bitmap->byte_width_, mode);
        });
        if (!dp->winserv_->get_bitmap_cache()->set_bitmap_writer(bitmap, surface->pixmap_readback_)) {
            drivers::graphics_command_builder builder;
            builder.destroy_bitmap(handle);
            auto commands = builder.retrieve_command_list();
            driver->submit_command_list(commands);
            egl_push_error(sys, EGL_BAD_ALLOC_EMU);
            return EGL_NO_SURFACE_EMU;
        }
        surface->pixmap_upload_ = [sys, fbss, bitmap, target, dim, mode, valid_pixels]() {
            if (!valid_pixels()) {
                return;
            }
            if (target->bounded_context_) {
                target->bounded_context_->flush_to_driver(sys->get_dispatcher()->get_egl_controller(), sys->get_graphics_driver());
            }
            auto *data = bitmap->data_pointer(fbss);
            if (!data) {
                return;
            }
            const std::size_t pitch = bitmap->byte_width_;
            std::vector<std::uint8_t> native(pitch * dim.y);
            for (int y = 0; y < dim.y; y++) {
                auto *row = native.data() + y * pitch;
                std::memcpy(row, data + (dim.y - y - 1) * pitch, pitch);
                if (mode == epoc::display_mode::color16mu) {
                    for (int x = 0; x < dim.x; x++) {
                        row[x * 4 + 3] = 255;
                    }
                }
            }
            drivers::graphics_command_builder builder;
            builder.update_bitmap(target->handle_, reinterpret_cast<const char *>(native.data()), native.size(), { 0, 0 }, dim);
            auto commands = builder.retrieve_command_list();
            sys->get_graphics_driver()->submit_command_list(commands);
        };
        surface->pixmap_upload_();
        return dp->get_egl_controller().add_managed_surface(surface);
    }

    BRIDGE_FUNC_LIBRARY(egl_context_handle, egl_create_context_emu, egl_display display, std::uint32_t choosen_config_value, egl_context_handle shared_context, std::int32_t *additional_attribs_) {
        dispatcher *dp = sys->get_dispatcher();
        dispatch::egl_controller &controller = dp->get_egl_controller();

        egl_context *share_with = nullptr;
        if (shared_context) {
            share_with = controller.get_context(shared_context);
            if (!share_with) {
                egl_push_error(sys, EGL_BAD_CONTEXT_EMU);
                return EGL_NO_CONTEXT_EMU;
            }
        }

        egl_config choosen_config(choosen_config_value);
        egl_context_instance context_inst = nullptr;

        egl_config::target_context_version version = choosen_config.get_target_context_version();

        while (additional_attribs_ != nullptr) {
            std::uint32_t pname = *(additional_attribs_++);
            if ((pname == 0) || (pname == EGL_NONE_EMU)) {
                break;
            }
            std::uint32_t param = *(additional_attribs_++);

            if (pname == EGL_CONTEXT_MAJOR_VERSION_KHR_EMU) {
                if (param == 2) {
                    version = egl_config::EGL_TARGET_CONTEXT_ES2;
                } else {
                    version = egl_config::EGL_TARGET_CONTEXT_ES11;
                }
            }
        }

        std::shared_ptr<gles_object_namespace> shared_namespace;
        std::shared_ptr<gnuVG::Context::ObjectNamespace> shared_vg_namespace;
        if (share_with) {
            const egl_context_type wanted_type = (version == egl_config::EGL_TARGET_CONTEXT_ES2) ? EGL_GLES2_CONTEXT
                : ((version == egl_config::EGL_TARGET_CONTEXT_VG) ? EGL_VG_CONTEXT : EGL_GLES1_CONTEXT);

            if ((share_with->context_type() == EGL_VG_CONTEXT) != (wanted_type == EGL_VG_CONTEXT)) {
                // The share context must use the same client API.
                egl_push_error(sys, EGL_BAD_CONTEXT_EMU);
                return EGL_NO_CONTEXT_EMU;
            }

            if (share_with->context_type() != wanted_type) {
                LOG_ERROR(HLE_DISPATCHER, "Sharing objects is only supported between OpenGL ES contexts of the same version");
                egl_push_error(sys, EGL_BAD_MATCH_EMU);

                return EGL_NO_CONTEXT_EMU;
            }

            if (wanted_type == EGL_VG_CONTEXT) {
                shared_vg_namespace = static_cast<gnuVG::Context *>(share_with)->object_namespace();
            } else {
                shared_namespace = static_cast<egl_context_es_shared *>(share_with)->namespace_;
            }
        }

        switch (version) {
        case egl_config::EGL_TARGET_CONTEXT_ES11:
            context_inst = std::make_unique<egl_context_es1>(shared_namespace);
            break;

        case egl_config::EGL_TARGET_CONTEXT_ES2:
            context_inst = std::make_unique<egl_context_es2>(shared_namespace);
            break;

        case egl_config::EGL_TARGET_CONTEXT_VG:
            context_inst = std::make_unique<gnuVG::Context>(shared_vg_namespace);
            break;

        default:
            LOG_ERROR(HLE_DISPATCHER, "Context other than ES 1.1 is not yet supported!");
            egl_push_error(sys, EGL_BAD_CONFIG);

            return EGL_NO_CONTEXT_EMU;
        }

        egl_context_handle hh = controller.add_context(context_inst);
        if (!hh) {
            LOG_ERROR(HLE_DISPATCHER, "Fail to add GLES context to management!");
            egl_push_error(sys, EGL_BAD_CONFIG);

            return EGL_NO_CONTEXT_EMU;
        }

        return hh;
    }

    BRIDGE_FUNC_LIBRARY(egl_boolean, egl_make_current_emu, egl_display display, egl_surface_handle read_surface, egl_surface_handle write_surface, egl_context_handle context) {
        dispatcher *dp = sys->get_dispatcher();
        dispatch::egl_controller &controller = dp->get_egl_controller();
        kernel_system *kern = sys->get_kernel_system();

        // Destroyed handles are invalid at once, even while their deletion waits on a current binding.
        egl_context *requested_context = controller.get_context(context);
        if ((context != EGL_NO_CONTEXT_EMU) && (!requested_context || requested_context->dead_pending_)) {
            egl_push_error(sys, EGL_BAD_CONTEXT_EMU);
            return EGL_FALSE;
        }

        if ((context == EGL_NO_CONTEXT_EMU) && ((read_surface != EGL_NO_SURFACE_EMU) || (write_surface != EGL_NO_SURFACE_EMU))) {
            egl_push_error(sys, EGL_BAD_MATCH_EMU);
            return EGL_FALSE;
        }

        for (const egl_surface_handle handle: { read_surface, write_surface }) {
            if (handle == EGL_NO_SURFACE_EMU) {
                continue;
            }
            egl_surface *surface = controller.get_managed_surface(handle);
            if (!surface || surface->dead_pending_) {
                egl_push_error(sys, EGL_BAD_SURFACE_EMU);
                return EGL_FALSE;
            }
        }

        auto *previous = controller.current_context(kern->crr_thread()->unique_id());
        if (previous && previous->draw_surface_ && previous->draw_surface_->pixmap_readback_
            && (previous != controller.get_context(context) || previous->draw_surface_handle_ != write_surface)) {
            (*previous->draw_surface_->pixmap_readback_)();
        }

        egl_surface *read_surface_real = controller.get_managed_surface(read_surface);
        egl_surface *write_surface_real = controller.get_managed_surface(write_surface);

        egl_context *context_real = controller.get_context(context);

        if (!controller.make_current(kern->crr_thread()->unique_id(), context)) {
            egl_push_error(sys, EGL_BAD_CONTEXT_EMU);
            return EGL_FALSE;
        }

        if (context_real) {
            if (context_real->read_surface_ != read_surface_real) {
                if (context_real->read_surface_) {
                    context_real->read_surface_->bounded_context_ = nullptr;

                    if (context_real->read_surface_->dead_pending_) {
                        context_real->read_surface_->release_bitmap(context_real->cmd_builder_);
                        controller.remove_managed_surface_from_management(context_real->read_surface_);
                    }
                }
            }

            if (context_real->draw_surface_ != write_surface_real) {
                if (context_real->draw_surface_) {
                    context_real->draw_surface_->bounded_context_ = nullptr;
                    if ((context_real->read_surface_ != context_real->draw_surface_) && (context_real->draw_surface_->dead_pending_)) {
                        context_real->draw_surface_->release_bitmap(context_real->cmd_builder_);
                        controller.remove_managed_surface_from_management(context_real->draw_surface_);
                    }
                }
            }

            egl_surface *prev_read = context_real->read_surface_;
            egl_surface *prev_write = context_real->draw_surface_;

            context_real->read_surface_ = read_surface_real;
            context_real->draw_surface_ = write_surface_real;
            context_real->read_surface_handle_ = read_surface;
            context_real->draw_surface_handle_ = write_surface;

            context_real->on_surface_changed(sys->get_graphics_driver(), prev_read, prev_write);

            if (read_surface_real && write_surface_real) {
                read_surface_real->bounded_context_ = context_real;
                write_surface_real->bounded_context_ = context_real;

                context_real->cmd_builder_.bind_bitmap(write_surface_real->handle_, read_surface_real->handle_);
            }
        }

        return EGL_TRUE;
    }

    BRIDGE_FUNC_LIBRARY(egl_boolean, egl_destroy_context_emu, egl_display display, egl_context_handle handle) {
        dispatcher *dp = sys->get_dispatcher();
        dispatch::egl_controller &controller = dp->get_egl_controller();
        
        controller.remove_context(handle);
        return EGL_TRUE;
    }

    BRIDGE_FUNC_LIBRARY(egl_boolean, egl_destroy_surface_emu, egl_display display, egl_surface_handle handle) {
        dispatcher *dp = sys->get_dispatcher();
        dispatch::egl_controller &controller = dp->get_egl_controller();

        controller.destroy_managed_surface(handle);
        return EGL_TRUE;
    }
    
    BRIDGE_FUNC_LIBRARY(egl_boolean, egl_swap_buffers_emu, egl_display display, egl_surface_handle handle) {
        dispatcher *dp = sys->get_dispatcher();
        dispatch::egl_controller &controller = dp->get_egl_controller();

        egl_surface *surface = controller.get_managed_surface(handle);
        if (!surface) {
            egl_push_error(sys, EGL_BAD_SURFACE_EMU);
            return EGL_FALSE;
        }

        if (surface->pixmap_readback_) {
            return EGL_TRUE;
        }

        drivers::graphics_driver *drv = sys->get_graphics_driver();

        egl_context *ctx = surface->bounded_context_;
        if (surface->backed_window_ && ctx) {
            surface->scale(ctx, drv);
        }
        if (ctx) {
            ctx->flush_to_driver(controller, drv, true);
        }

        if (surface->standalone_window_) {
            if (ctx && surface->presented_->publish_bitmap(drv, surface->handle_, surface->dimension_)) {
                controller.notify_endpoints(surface->presented_.get(), sys->get_kernel_system());
            }
        }

        if (surface->backed_window_) {
            {
                const std::lock_guard<std::mutex> guard(surface->backed_screen_->screen_mutex);
                if (ctx && surface->presented_->publish_bitmap(drv, surface->handle_, surface->dimension_ * surface->current_scale_)) {
                    surface->backed_window_->content_changed(true);
                }
            }
            // Still publish the snapshot on the compositor's next boundary.
            // Interval zero lets the client prepare its next frame in parallel.
            surface->backed_window_->try_update(surface->wait_for_vsync_ ? sys->get_kernel_system()->crr_thread() : nullptr);
        }

        return EGL_TRUE;
    }
    
    BRIDGE_FUNC_LIBRARY(egl_boolean, egl_query_surface_emu, egl_display display, egl_surface_handle handle, std::uint32_t attribute, std::int32_t *value) {
        dispatcher *dp = sys->get_dispatcher();
        dispatch::egl_controller &controller = dp->get_egl_controller();

        egl_surface *surface = controller.get_managed_surface(handle);
        if (!surface) {
            egl_push_error(sys, EGL_BAD_SURFACE_EMU);
            return EGL_FALSE;
        }

        if (!value) {
            egl_push_error(sys, EGL_BAD_PARAMETER_EMU);
            return EGL_FALSE;
        }

        switch (attribute) {
        case EGL_WIDTH_EMU:
            *value = surface->dimension_.x;
            break;

        case EGL_HEIGHT_EMU:
            *value = surface->dimension_.y;
            break;

        default:
            LOG_ERROR(HLE_DISPATCHER, "Unrecognised/unhandled attribute to query 0x{:X}", attribute);
            egl_push_error(sys, EGL_BAD_ATTRIBUTE_EMU);

            return EGL_FALSE;
        }

        return EGL_TRUE;
    }
    
    BRIDGE_FUNC_LIBRARY(std::int32_t, egl_wait_native_emu, std::int32_t engine) {
        if (engine != EGL_CORE_NATIVE_ENGINE_EMU) {
            egl_push_error(sys, EGL_BAD_PARAMETER_EMU);
            return EGL_FALSE;
        }
        auto *context = sys->get_dispatcher()->get_egl_controller().current_context(
            sys->get_kernel_system()->crr_thread()->unique_id());
        if (context && context->draw_surface_ && context->draw_surface_->pixmap_upload_) {
            context->draw_surface_->pixmap_upload_();
        }
        if (context && context->read_surface_ && context->read_surface_ != context->draw_surface_
            && context->read_surface_->pixmap_upload_) {
            context->read_surface_->pixmap_upload_();
        }
        return EGL_TRUE;
    }
    
    BRIDGE_FUNC_LIBRARY(egl_boolean, egl_swap_interval_emu, egl_display display, std::int32_t interval) {
        dispatcher *dp = sys->get_dispatcher();
        dispatch::egl_controller &controller = dp->get_egl_controller();

        egl_context *crr = controller.current_context(sys->get_kernel_system()->crr_thread()->unique_id());
        if (!crr) {
            egl_push_error(sys, EGL_BAD_CONTEXT_EMU);
            return EGL_FALSE;
        }

        if (!crr->draw_surface_) {
            egl_push_error(sys, EGL_BAD_SURFACE_EMU);
            return EGL_FALSE;
        }

        crr->draw_surface_->set_swap_interval(interval);
        return EGL_TRUE;
    }

    BRIDGE_FUNC_LIBRARY(std::int32_t, egl_wait_gl_emu) {
        sys->get_dispatcher()->get_egl_controller().wait_gl(
            sys->get_kernel_system()->crr_thread()->unique_id());
        return EGL_TRUE;
    }
    
    BRIDGE_FUNC_LIBRARY(address, egl_query_string_emu, egl_display display, std::uint32_t param) {
        dispatcher *dp = sys->get_dispatcher();
        dispatch::egl_controller &controller = dp->get_egl_controller();

        if ((param != EGL_EXTENSIONS_EMU) && (param != EGL_VENDOR_EMU) && (param != EGL_VERSION_EMU) && (param != EGL_CLIENT_APIS_EMU)) {
            egl_push_error(sys, EGL_BAD_PARAMETER_EMU);
            return 0;
        }

        address res = dp->retrieve_static_string(param);
        if (res == 0) {
            egl_push_error(sys, EGL_BAD_PARAMETER_EMU);
        }
        return res;
    }
    
    BRIDGE_FUNC_LIBRARY(egl_boolean, egl_get_config_attrib_emu, egl_display display, std::uint32_t config, std::uint32_t attribute, std::uint32_t *value) {
        if (!value) {
            egl_push_error(sys, EGL_BAD_PARAMETER_EMU);
            return 0;
        }

        egl_config parser(config);

        switch (attribute) {
        case EGL_RENDERABLE_TYPE_EMU:
        case EGL_CONFORMANT_EMU: {
            const auto ver = parser.get_target_context_version();
            if (ver == egl_config::EGL_TARGET_CONTEXT_ES11) {
                *value = EGL_OPENGL_ES1_BIT;
            } else if (ver == egl_config::EGL_TARGET_CONTEXT_VG) {
                *value = EGL_OPENVG_BIT;
            } else {
                *value = EGL_OPENGL_ES2_BIT;
            }

            break;
        }

        case EGL_RED_SIZE_EMU:
            *value = parser.red_bits();
            break;
            
        case EGL_GREEN_SIZE_EMU:
            *value = parser.green_bits();
            break;

        case EGL_BLUE_SIZE_EMU:
            *value = parser.blue_bits();
            break;

        case EGL_ALPHA_SIZE_EMU:
            *value = parser.alpha_bits();
            break;

        case EGL_CONFIG_CAVEAT_EMU:
            *value = EGL_NONE_EMU;
            break;

        case EGL_DEPTH_SIZE_EMU:
            *value = parser.depth_bits();
            break;

        case EGL_STENCIL_SIZE_EMU:
            *value = parser.stencil_bits();
            break;
        
        case EGL_SURFACE_TYPE_EMU:
            *value = EGL_WINDOW_BIT_EMU | EGL_PBUFFER_BIT_EMU | EGL_PIXMAP_BIT_EMU;
            break;

        case EGL_MAX_PBUFFER_WIDTH_EMU:
            *value = MAX_EGL_FB_WIDTH;
            break;

        case EGL_MAX_PBUFFER_HEIGHT_EMU:
            *value = MAX_EGL_FB_HEIGHT;
            break;

        case EGL_BIND_TO_TEXTURE_RGB_EMU:
        case EGL_BIND_TO_TEXTURE_RGBA_EMU:
            *value = EGL_TRUE;
            break;

        case EGL_MIN_SWAP_INTERVAL_EMU:
            *value = 0;
            break;

        case EGL_MAX_SWAP_INTERVAL_EMU:
            *value = 1;
            break;

        case EGL_BUFFER_SIZE_EMU:
            *value = parser.red_bits() + parser.green_bits() + parser.blue_bits() + parser.alpha_bits();
            break;

        case EGL_CONFIG_ID_EMU:
            *value = config;
            break;

        case EGL_MAX_PBUFFER_PIXELS_EMU:
            *value = MAX_EGL_FB_WIDTH * MAX_EGL_FB_HEIGHT;
            break;

        case EGL_NATIVE_VISUAL_TYPE_EMU:
        case EGL_TRANSPARENT_TYPE_EMU:
            *value = EGL_NONE_EMU;
            break;

        case EGL_COLOR_BUFFER_TYPE_EMU:
            *value = EGL_RGB_BUFFER_EMU;
            break;

        case EGL_LEVEL_EMU:
        case EGL_NATIVE_RENDERABLE_EMU:
        case EGL_NATIVE_VISUAL_ID_EMU:
        case EGL_SAMPLES_EMU:
        case EGL_SAMPLE_BUFFERS_EMU:
        case EGL_TRANSPARENT_RED_VALUE_EMU:
        case EGL_TRANSPARENT_GREEN_VALUE_EMU:
        case EGL_TRANSPARENT_BLUE_VALUE_EMU:
        case EGL_LUMINANCE_SIZE_EMU:
        case EGL_ALPHA_MASK_SIZE_EMU:
            *value = 0;
            break;

        default:
            LOG_ERROR(HLE_DISPATCHER, "Unhandled config attribute getter 0x{:X}", attribute);
            egl_push_error(sys, EGL_BAD_ATTRIBUTE_EMU);

            return 0;
        }

        return 1;
    }
    
    BRIDGE_FUNC_LIBRARY(egl_context_handle, egl_get_current_context_emu) {
        dispatcher *dp = sys->get_dispatcher();
        dispatch::egl_controller &controller = dp->get_egl_controller();

        egl_context *crr = controller.current_context(sys->get_kernel_system()->crr_thread()->unique_id());
        if (!crr) {
            return EGL_NO_CONTEXT_EMU;
        }

        return crr->my_id_;
    }

    BRIDGE_FUNC_LIBRARY(egl_display, egl_get_current_display_emu) {
        dispatcher *dp = sys->get_dispatcher();
        dispatch::egl_controller &controller = dp->get_egl_controller();

        egl_context *crr = controller.current_context(sys->get_kernel_system()->crr_thread()->unique_id());
        if (!crr) {
            return 0;
        }

        if (crr->draw_surface_) {
            // Pbuffers and standalone windows have no screen; they belong to the default display.
            const epoc::screen *scr = crr->draw_surface_->backed_screen_;
            return static_cast<egl_display>((scr ? scr->number : dp->winserv_->get_current_focus_screen()->number) + 1);
        }

        return 0;
    }

    BRIDGE_FUNC_LIBRARY(egl_surface_handle, egl_get_current_surface_emu, std::uint32_t which) {
        dispatcher *dp = sys->get_dispatcher();
        dispatch::egl_controller &controller = dp->get_egl_controller();

        egl_context *crr = controller.current_context(sys->get_kernel_system()->crr_thread()->unique_id());
        if (!crr) {
            return 0;
        }

        if (which == EGL_DRAW_EMU) {
            return crr->draw_surface_handle_;
        }

        if (which == EGL_READ_EMU) {
            return crr->read_surface_handle_;
        }

        egl_push_error(sys, EGL_BAD_PARAMETER_EMU);
        return 0;
    }

    BRIDGE_FUNC_LIBRARY(egl_boolean, egl_copy_buffers_emu, egl_display display, egl_surface_handle handle, void *native_pixmap) {
        dispatcher *dp = sys->get_dispatcher();
        dispatch::egl_controller &controller = dp->get_egl_controller();

        if (!native_pixmap) {
            egl_push_error(sys, EGL_BAD_NATIVE_PIXMAP_EMU);
            return EGL_FALSE;
        }

        egl_surface *surface = controller.get_managed_surface(handle);
        if (!surface) {
            egl_push_error(sys, EGL_BAD_SURFACE_EMU);
            return EGL_FALSE;
        }

        // Try to grab the bitwise bitmap
        kernel_system *kern = sys->get_kernel_system();
        fbs_server *fbss = kern->get_by_name<fbs_server>(epoc::get_fbs_server_name_by_epocver(kern->get_epoc_version()));

        utils::fbs_bitmap *guest_bmp_ptr = reinterpret_cast<utils::fbs_bitmap*>(native_pixmap);
        epoc::bitwise_bitmap *bbmp = guest_bmp_ptr->bitwise_bitmap_addr_.cast<epoc::bitwise_bitmap>().get(kern->crr_process());

        if (!bbmp) {
            egl_push_error(sys, EGL_BAD_NATIVE_PIXMAP_EMU);
            return EGL_FALSE;
        }

        std::uint8_t *bbmp_data_ptr = bbmp->data_pointer(fbss);
        if (!bbmp_data_ptr) {
            egl_push_error(sys, EGL_BAD_NATIVE_PIXMAP_EMU);
            return EGL_FALSE;
        }

        drivers::graphics_driver *drv = sys->get_graphics_driver();
        if (surface->bounded_context_) {
            surface->bounded_context_->flush_to_driver(controller, drv, true);
        }

        eka2l1::object_size size_to_read = bbmp->header_.size_pixels;

        if (surface->dimension_.x < size_to_read.y) {
            size_to_read.x = surface->dimension_.x;
        }
        if (surface->dimension_.y < size_to_read.y) {
            size_to_read.y = surface->dimension_.y;
        }

        if (!drivers::read_bitmap(drv, surface->handle_, eka2l1::point(0, 0), size_to_read, bbmp->header_.bit_per_pixels,
            bbmp_data_ptr)) {
            LOG_ERROR(HLE_DISPATCHER, "Failed to syncrhonize EGL bitmap data to guest bitmap!");
            return EGL_FALSE;
        }

        // TODO: Make a surface cache associated with the bitmap address, so that when GDI calls try to 
        // draw these, we can use it. Maybe also for upscaling.
        std::uint32_t byte_width = bbmp->byte_width_;

        // Symbian bitmap stores things a bit different. Need to flip. Plus maybe color transformation
        switch (bbmp->header_.bit_per_pixels) {
        case 32: {
            std::uint32_t *data_u32 = reinterpret_cast<std::uint32_t*>(bbmp_data_ptr);
            std::uint32_t word_width = byte_width / 4;
            for (int lc = 0; lc < size_to_read.y / 2; lc++) {
                for (int x = 0; x < size_to_read.x; x++) {
                    int temp = (data_u32[lc * word_width + x] & 0xFF00FF00) | ((data_u32[lc * word_width + x] & 0xFF) << 16)
                        | (((data_u32[lc * word_width + x] & 0xFF0000) >> 16));

                    int revl = (size_to_read.y - lc - 1);

                    data_u32[lc * word_width + x] = (data_u32[revl * word_width + x] & 0xFF00FF00) | ((data_u32[revl * word_width + x] & 0xFF) << 16)
                        | (((data_u32[revl * word_width + x] & 0xFF0000) >> 16));

                    data_u32[revl * word_width + x] = temp;
                }
            }

            if (size_to_read.y & 1) {
                int y = size_to_read.y / 2;
                for (int x = 0; x < size_to_read.x; x++) {
                    data_u32[y * word_width + x] = (data_u32[y * word_width + x] & 0xFF00FF00) | ((data_u32[y * word_width + x] & 0xFF) << 16) |
                        (((data_u32[y * word_width + x] & 0xFF0000) >> 16));
                }
            }

            break;
        }

        default:
            LOG_WARN(HLE_DISPATCHER, "Unhandle FBSBMP transformation from GLES1 surface for bpp={}", bbmp->header_.bit_per_pixels);
            break;
        }

        return EGL_TRUE;
    }
    
    BRIDGE_FUNC_LIBRARY(address, egl_get_proc_address_emu, const char *procname) {
        // Safe check: Make sure it's not searching for anything else other than GL and EGL
        if (!procname) {
            return 0;
        }

        if ((strncmp(procname, "egl", 3) != 0) && (strncmp(procname, "gl", 2) != 0) && (strncmp(procname, "vg", 2) != 0)) {
            return 0;
        }

        return sys->get_dispatcher()->lookup_dispatcher_function_by_symbol(procname);
    }

    static dispatch::egl_endpoint *egl_lookup_endpoint(system *sys, const address handle) {
        dispatch::egl_endpoint *endpoint = sys->get_dispatcher()->get_egl_controller().get_endpoint(handle);
        if (!endpoint) {
            egl_push_error(sys, EGL_BAD_ENDPOINT_NOK_EMU);
        }
        return endpoint;
    }

    // EGL_NOK_image_endpoint2: consumers see a TSurfaceId-addressed surface as a stream of EGLImages.
    BRIDGE_FUNC_LIBRARY(address, egl_create_endpoint_nok_emu, egl_display display, std::uint32_t type, std::uint32_t source_type,
        address source, std::int32_t *attrib_list) {
        if ((type != EGL_ENDPOINT_TYPE_CONSUMER_NOK_EMU) || (source_type != EGL_TSURFACEID_NOK_EMU)) {
            egl_push_error(sys, EGL_BAD_PARAMETER_EMU);
            return 0;
        }

        if (attrib_list && (*attrib_list != EGL_NONE_EMU)) {
            egl_push_error(sys, EGL_BAD_ATTRIBUTE_EMU);
            return 0;
        }

        const epoc::surface_id *id = eka2l1::ptr<epoc::surface_id>(source).get(sys->get_kernel_system()->crr_process());
        window_server *winserv = sys->get_dispatcher()->winserv_;
        std::shared_ptr<epoc::window_surface> surface = (id && winserv) ? winserv->surfaces().find(*id) : nullptr;
        if (!surface) {
            egl_push_error(sys, EGL_BAD_PARAMETER_EMU);
            return 0;
        }

        auto endpoint = std::make_unique<dispatch::egl_endpoint>();
        endpoint->surface_ = std::move(surface);
        return sys->get_dispatcher()->get_egl_controller().add_endpoint(std::move(endpoint));
    }

    BRIDGE_FUNC_LIBRARY(egl_boolean, egl_destroy_endpoint_nok_emu, egl_display display, address endpoint) {
        dispatch::egl_endpoint *target = egl_lookup_endpoint(sys, endpoint);
        if (!target) {
            return EGL_FALSE;
        }

        kernel_system *kern = sys->get_kernel_system();
        if (!target->notify_.empty() && kern->is_thread_alive(target->notify_.requester)) {
            target->notify_.complete(epoc::error_cancel);
        }

        sys->get_dispatcher()->get_egl_controller().remove_endpoint(endpoint);
        return EGL_TRUE;
    }

    BRIDGE_FUNC_LIBRARY(std::int32_t, egl_get_endpoint_attrib_nok_emu, egl_display display, address endpoint, std::int32_t attrib) {
        dispatch::egl_endpoint *target = egl_lookup_endpoint(sys, endpoint);
        if (!target) {
            return 0;
        }

        switch (attrib) {
        case EGL_ENDPOINT_READY_NOK_EMU:
            return target->surface_->revision() > target->acquired_revision_;

        case EGL_DELAY_NOK_EMU:
            return target->delay_;

        default:
            break;
        }

        egl_push_error(sys, EGL_BAD_ATTRIBUTE_EMU);
        return 0;
    }

    BRIDGE_FUNC_LIBRARY(egl_boolean, egl_set_endpoint_attrib_nok_emu, egl_display display, address endpoint, std::int32_t attrib, std::int32_t value) {
        dispatch::egl_endpoint *target = egl_lookup_endpoint(sys, endpoint);
        if (!target) {
            return EGL_FALSE;
        }

        if (attrib != EGL_DELAY_NOK_EMU) {
            egl_push_error(sys, EGL_BAD_ATTRIBUTE_EMU);
            return EGL_FALSE;
        }

        target->delay_ = value;
        return EGL_TRUE;
    }

    BRIDGE_FUNC_LIBRARY(egl_boolean, egl_endpoint_begin_streaming_nok_emu, egl_display display, address endpoint) {
        dispatch::egl_endpoint *target = egl_lookup_endpoint(sys, endpoint);
        if (!target) {
            return EGL_FALSE;
        }

        target->streaming_ = true;
        return EGL_TRUE;
    }

    BRIDGE_FUNC_LIBRARY(egl_boolean, egl_endpoint_end_streaming_nok_emu, egl_display display, address endpoint) {
        dispatch::egl_endpoint *target = egl_lookup_endpoint(sys, endpoint);
        if (!target) {
            return EGL_FALSE;
        }

        target->streaming_ = false;
        return EGL_TRUE;
    }

    BRIDGE_FUNC_LIBRARY(address, egl_acquire_image_nok_emu, egl_display display, address endpoint) {
        dispatch::egl_endpoint *target = egl_lookup_endpoint(sys, endpoint);
        if (!target) {
            return 0;
        }

        drivers::graphics_driver *drv = sys->get_graphics_driver();
        dispatch::egl_controller &controller = sys->get_dispatcher()->get_egl_controller();
        egl_context *crr = controller.current_context(sys->get_kernel_system()->crr_thread()->unique_id());
        if (crr) {
            crr->flush_to_driver(controller, drv);
        }

        drivers::graphics_command_builder builder;
        const drivers::handle source = target->surface_->prepare(drv, builder);
        const eka2l1::vec2 size = target->surface_->size();

        auto image = std::make_shared<dispatch::egl_image>();
        image->driver_ = drv;
        image->size_ = size;
        image->bitmap_ = ((size.x > 0) && (size.y > 0)) ? drivers::create_bitmap(drv, size, 32) : 0;
        if (!image->bitmap_) {
            egl_push_error(sys, EGL_BAD_ACCESS_EMU);
            return 0;
        }

        // Window surfaces hold top-down pixels; images keep the bottom-up layout of EGL surfaces.
        builder.bind_bitmap(image->bitmap_);
        builder.set_feature(drivers::graphics_feature::clipping, false);
        builder.set_feature(drivers::graphics_feature::stencil_test, false);
        builder.set_feature(drivers::graphics_feature::depth_test, false);
        builder.set_feature(drivers::graphics_feature::blend, false);
        builder.set_feature(drivers::graphics_feature::cull, false);
        builder.set_color_mask(0xF);
        if (source) {
            builder.draw_bitmap(source, 0, eka2l1::rect({ 0, 0 }, size), eka2l1::rect({ 0, 0 }, size),
                { 0, 0 }, 0.0f, drivers::bitmap_draw_flag_flip);
        } else {
            builder.set_brush_color_detail({ 0, 0, 0, 0 });
            builder.clear({ 0, 0, 0, 0, 0, 0 }, drivers::draw_buffer_bit_color_buffer);
        }
        if (crr && crr->draw_surface_) {
            builder.bind_bitmap(crr->draw_surface_->handle_, crr->read_surface_ ? crr->read_surface_->handle_ : crr->draw_surface_->handle_);
        }

        auto commands = builder.retrieve_command_list();
        drv->submit_command_list(commands);

        target->acquired_revision_ = target->surface_->revision();
        return controller.add_image(std::move(image));
    }

    BRIDGE_FUNC_LIBRARY(egl_boolean, egl_release_image_nok_emu, egl_display display, address endpoint, address image, std::uint32_t api) {
        if (!egl_lookup_endpoint(sys, endpoint)) {
            return EGL_FALSE;
        }

        if (!sys->get_dispatcher()->get_egl_controller().remove_image(image)) {
            egl_push_error(sys, EGL_BAD_PARAMETER_EMU);
            return EGL_FALSE;
        }

        return EGL_TRUE;
    }

    BRIDGE_FUNC_LIBRARY(std::int32_t, egl_get_endpoint_dirty_area_nok_emu, egl_display display, address endpoint, std::int32_t *rects,
        std::int32_t start_rect, std::int32_t max_rects, egl_boolean collapse) {
        dispatch::egl_endpoint *target = egl_lookup_endpoint(sys, endpoint);
        if (!target) {
            return 0;
        }

        // Damage is not tracked, so the whole surface is reported as one dirty rectangle (x, y, w, h).
        if (!rects) {
            return 1;
        }

        if ((start_rect != 0) || (max_rects < 1)) {
            return 0;
        }

        const eka2l1::vec2 size = target->surface_->size();
        rects[0] = 0;
        rects[1] = 0;
        rects[2] = size.x;
        rects[3] = size.y;
        return 1;
    }

    BRIDGE_FUNC_LIBRARY(egl_boolean, egl_endpoint_request_notification_nok_emu, egl_display display, address endpoint, address sync) {
        dispatch::egl_endpoint *target = egl_lookup_endpoint(sys, endpoint);
        if (!target) {
            return EGL_FALSE;
        }

        if (!target->notify_.empty()) {
            egl_push_error(sys, EGL_BAD_ACCESS_EMU);
            return EGL_FALSE;
        }

        eka2l1::ptr<epoc::request_status> status(sync);
        target->notify_ = epoc::notify_info(status, sys->get_kernel_system()->crr_thread());
        target->notify_.pending();

        if (target->surface_->revision() > target->acquired_revision_) {
            target->notify_.complete(epoc::error_none);
            target->notify_ = epoc::notify_info();
        }

        return EGL_TRUE;
    }

    BRIDGE_FUNC_LIBRARY(egl_boolean, egl_endpoint_cancel_notification_nok_emu, egl_display display, address endpoint) {
        dispatch::egl_endpoint *target = egl_lookup_endpoint(sys, endpoint);
        if (!target) {
            return EGL_FALSE;
        }

        if (!target->notify_.empty()) {
            if (sys->get_kernel_system()->is_thread_alive(target->notify_.requester)) {
                target->notify_.complete(epoc::error_cancel);
            }
            target->notify_ = epoc::notify_info();
        }

        return EGL_TRUE;
    }

    BRIDGE_FUNC_LIBRARY(egl_boolean, egl_destroy_image_khr_emu, egl_display display, address image) {
        if (!sys->get_dispatcher()->get_egl_controller().remove_image(image)) {
            egl_push_error(sys, EGL_BAD_PARAMETER_EMU);
            return EGL_FALSE;
        }

        return EGL_TRUE;
    }

    BRIDGE_FUNC_LIBRARY(egl_boolean, egl_query_profiling_data_nok_emu, egl_display display,
        std::uint32_t query_bits, std::int32_t *data, std::int32_t data_size, std::int32_t *data_count) {
        if (!data_count || (query_bits & ~(EGL_PROF_QUERY_GLOBAL_BIT_NOK_EMU |
            EGL_PROF_QUERY_MEMORY_USAGE_BIT_NOK_EMU)) != 0) {
            egl_push_error(sys, EGL_BAD_PARAMETER_EMU);
            return EGL_FALSE;
        }

        // EGL_NOK_resource_profiling2 returns a flat attribute/value array and reports
        // its size in EGLint elements. There is no fixed GPU memory heap to report
        // here, so the answer is a stable budget with no tracked use.
        constexpr std::int32_t PROFILING_DATA[] = {
            EGL_PROF_TOTAL_MEMORY_NOK_EMU, 64 * 1024 * 1024,
            EGL_PROF_USED_MEMORY_NOK_EMU, 0
        };
        constexpr std::int32_t PROFILING_DATA_SIZE = sizeof(PROFILING_DATA) / sizeof(PROFILING_DATA[0]);

        *data_count = PROFILING_DATA_SIZE;
        if (!data) {
            return EGL_TRUE;
        }

        if (data_size < PROFILING_DATA_SIZE) {
            egl_push_error(sys, EGL_BAD_PARAMETER_EMU);
            return EGL_FALSE;
        }

        for (std::int32_t i = 0; i < PROFILING_DATA_SIZE; ++i) {
            data[i] = PROFILING_DATA[i];
        }

        return EGL_TRUE;
    }

    BRIDGE_FUNC_LIBRARY(egl_boolean, egl_bind_api_emu, const std::uint32_t bind_api) {
        /*switch (bind_api) {
        case EGL_OPENGL_API_EMU:
            LOG_ERROR(HLE_DISPATCHER, "OpenGL API is not supported in the emulator");
            break;

        case EGL_OPENVG_API_EMU:
            LOG_INFO(HLE_DISPATCHER, "Trying to bind OpenVG API!");
            break;

        case EGL_OPENGL_ES_API_EMU:
            LOG_INFO(HLE_DISPATCHER, "Trying to bind OpenGL ES API!");
            break;

        default:
            break;
        }*/
        return EGL_TRUE;
    }
    
    BRIDGE_FUNC_LIBRARY(egl_boolean, egl_surface_attrib_emu, egl_display display_h, egl_surface_handle surface_h,
        std::int32_t attribute, std::int32_t value) {
        dispatcher *dp = sys->get_dispatcher();
        dispatch::egl_controller &controller = dp->get_egl_controller();

        egl_surface *surface = controller.get_managed_surface(surface_h);
        if (!surface) {
            egl_push_error(sys, EGL_BAD_SURFACE_EMU);
            return EGL_FALSE;
        }

        switch (attribute) {
        case EGL_SWAP_BEHAVIOUR:
            // Don't care
            break;

        default:
            LOG_WARN(HLE_DISPATCHER, "Unknown EGL attribute 0x{:X} to set (valueToSet=0x{:X})", attribute, value);
            break;
        }

        egl_push_error(sys, EGL_SUCCESS);
        return EGL_TRUE;
    }

    static egl_surface *get_bindable_pbuffer(system *sys, egl_surface_handle surface_h, std::int32_t buffer) {
        egl_surface *surface = sys->get_dispatcher()->get_egl_controller().get_managed_surface(surface_h);
        if (!surface || !surface->is_pbuffer_) {
            egl_push_error(sys, EGL_BAD_SURFACE_EMU);
            return nullptr;
        }

        if (buffer != EGL_BACK_BUFFER_EMU) {
            egl_push_error(sys, EGL_BAD_PARAMETER_EMU);
            return nullptr;
        }

        if (surface->texture_format_ == EGL_NO_TEXTURE_EMU) {
            egl_push_error(sys, EGL_BAD_MATCH_EMU);
            return nullptr;
        }

        return surface;
    }

    BRIDGE_FUNC_LIBRARY(egl_boolean, egl_bind_tex_image_emu, egl_display display, egl_surface_handle surface_h, std::int32_t buffer) {
        egl_surface *surface = get_bindable_pbuffer(sys, surface_h, buffer);
        if (!surface) {
            return EGL_FALSE;
        }

        dispatch::egl_controller &controller = sys->get_dispatcher()->get_egl_controller();
        egl_context *current = controller.current_context(sys->get_kernel_system()->crr_thread()->unique_id());

        // Without a current OpenGL ES context there is no texture to bind to, and the call is ignored.
        if (!current || (current->context_type() == EGL_VG_CONTEXT)) {
            return EGL_TRUE;
        }

        // The default texture object (name 0) is not materialized, so there is nothing to attach the buffer to.
        egl_context_es_shared *es_context = static_cast<egl_context_es_shared *>(current);
        if (!es_context->binded_texture()) {
            return EGL_TRUE;
        }

        // The pbuffer cannot be rendered to while bound, so a snapshot of it is equivalent to sharing its storage.
        const std::uint32_t format = (surface->texture_format_ == EGL_TEXTURE_RGBA_EMU) ? GL_RGBA_EMU : GL_RGB_EMU;
        gl_tex_image_2d_emu(sys, GL_TEXTURE_2D_EMU, 0, format, surface->dimension_.x, surface->dimension_.y, 0, format,
            GL_UNSIGNED_BYTE_EMU, nullptr);

        gles_driver_texture *tex = es_context->binded_texture();
        if (!tex->handle_value()) {
            return EGL_TRUE;
        }

        eka2l1::rect source_rect(eka2l1::vec2(0, 0), surface->dimension_);
        source_rect.scale(surface->current_scale_);

        es_context->cmd_builder_.copy_framebuffer_to_texture(surface->handle_, tex->handle_value(), 2, 0, source_rect,
            eka2l1::rect(eka2l1::vec2(0, 0), surface->dimension_), false);

        if (tex->auto_regenerate_mipmap()) {
            es_context->cmd_builder_.regenerate_mips(tex->handle_value());
            tex->set_mipmap_generated(true);
        }

        return EGL_TRUE;
    }

    BRIDGE_FUNC_LIBRARY(egl_boolean, egl_release_tex_image_emu, egl_display display, egl_surface_handle surface_h, std::int32_t buffer) {
        return get_bindable_pbuffer(sys, surface_h, buffer) ? EGL_TRUE : EGL_FALSE;
    }
}
