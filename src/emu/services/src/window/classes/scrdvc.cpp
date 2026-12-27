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

#include <kernel/state_archive.h>
#include <services/window/classes/scrdvc.h>
#include <services/window/window.h>

#include <services/window/classes/winbase.h>
#include <services/window/classes/wingroup.h>

#include <services/window/op.h>
#include <services/window/opheader.h>
#include <utils/err.h>

#include <system/epoc.h>

namespace eka2l1::epoc {
    static epoc::graphics_orientation get_orientation_from_rotation(const int rotate) {
        switch (rotate) {
        case 0:
            return epoc::graphics_orientation::normal;

        case 90:
            return epoc::graphics_orientation::rotated90;

        case 180:
            return epoc::graphics_orientation::rotated180;

        case 270:
            return epoc::graphics_orientation::rotated270;

        default:
            break;
        }

        LOG_ERROR(SERVICE_WINDOW, "Cannot translate rotation {} to an orientation, returns default", rotate);
        return epoc::graphics_orientation::normal;
    }

    screen_device::screen_device(window_server_client_ptr client, epoc::screen *scr, const std::uint32_t client_pointer)
        : window_client_obj(client, scr)
        , local_screen_mode_(scr->crr_mode)
        , client_pointer_(client_pointer) {
    }

    void screen_device::set_screen_mode_and_rotation(eka2l1::service::ipc_context &ctx, eka2l1::ws_cmd &cmd) {
        pixel_twips_and_rot *info = reinterpret_cast<decltype(info)>(cmd.data_ptr);

        for (int i = 0; i < scr->scr_config.modes.size(); i++) {
            epoc::config::screen_mode &mode = scr->scr_config.modes[i];

            if (mode.defined && mode.size == info->pixel_size && number_to_orientation(mode.rotation) == info->orientation) {
                // Eureka... Bắt được mày rồi....
                local_screen_mode_ = i;

                ctx.complete(epoc::error_none);
                return;
            }
        }

        LOG_ERROR(SERVICE_WINDOW, "Unable to set size and orientation: mode not found!");
        ctx.complete(epoc::error_not_supported);
    }

    void screen_device::set_screen_mode_and_rotation2(eka2l1::service::ipc_context &ctx, eka2l1::ws_cmd &cmd) {
        pixel_and_rot *info = reinterpret_cast<decltype(info)>(cmd.data_ptr);

        for (int i = 0; i < scr->scr_config.modes.size(); i++) {
            epoc::config::screen_mode &mode = scr->scr_config.modes[i];

            if (mode.defined && mode.size == info->pixel_size && number_to_orientation(mode.rotation) == info->orientation) {
                // Eureka... Bắt được mày rồi....
                local_screen_mode_ = i;

                ctx.complete(epoc::error_none);
                return;
            }
        }

        LOG_ERROR(SERVICE_WINDOW, "Unable to set size and orientation: mode not found!");
        ctx.complete(epoc::error_not_supported);
    }

    void screen_device::set_screen_mode(eka2l1::service::ipc_context &ctx, eka2l1::ws_cmd &cmd) {
        const int mode = *reinterpret_cast<int *>(cmd.data_ptr);
        const epoc::config::screen_mode *mode_info = scr->mode_info(mode);
        if (!mode_info || !mode_info->defined) {
            ctx.complete(epoc::error_argument);
            return;
        }
        scr->set_screen_mode(&client->get_ws(), client->get_ws().get_graphics_driver(), mode);
        ctx.complete(epoc::error_none);
    }

    void screen_device::get_screen_size_mode_list(eka2l1::service::ipc_context &ctx, eka2l1::ws_cmd &cmd) {
        std::vector<int> modes;

        for (int i = 0; i < scr->scr_config.modes.size(); i++) {
            if (scr->scr_config.modes[i].defined) {
                modes.push_back(i);
            }
        }

        ctx.write_data_to_descriptor_argument(reply_slot, reinterpret_cast<std::uint8_t *>(modes.data()),
            static_cast<std::uint32_t>(sizeof(int) * modes.size()));

        ctx.complete(static_cast<int>(modes.size()));
    }

    void screen_device::get_screen_size_mode_and_rotation(eka2l1::service::ipc_context &ctx, eka2l1::ws_cmd &cmd,
        const bool bonus_the_twips) {
        const int mode = *reinterpret_cast<int *>(cmd.data_ptr);
        const epoc::config::screen_mode *scr_mode = scr->mode_info(mode);

        if (!scr_mode) {
            ctx.complete(epoc::error_argument);
            return;
        }

        if (bonus_the_twips) {
            pixel_twips_and_rot data;
            data.pixel_size = scr_mode->size;
            data.twips_size = scr_mode->size * epoc::get_approximate_pixel_to_twips_mul(ctx.sys->get_symbian_version_use());
            data.orientation = number_to_orientation(scr_mode->rotation);

            ctx.write_data_to_descriptor_argument(reply_slot, data);
        } else {
            pixel_and_rot data;
            data.pixel_size = scr_mode->size;
            data.orientation = number_to_orientation(scr_mode->rotation);

            ctx.write_data_to_descriptor_argument(reply_slot, data);
        }

        ctx.complete(epoc::error_none);
    }

    void screen_device::get_default_screen_size_and_rotation(eka2l1::service::ipc_context &ctx, eka2l1::ws_cmd &cmd,
        const bool twips) {
        const epoc::config::screen_mode &mode = scr->current_mode();
        if (twips) {
            pixel_twips_and_rot data;
            data.pixel_size = mode.size;
            data.twips_size = mode.size * epoc::get_approximate_pixel_to_twips_mul(ctx.sys->get_symbian_version_use());
            data.orientation = number_to_orientation(mode.rotation);

            ctx.write_data_to_descriptor_argument<pixel_twips_and_rot>(reply_slot, data);
        } else {
            pixel_and_rot data;
            data.pixel_size = mode.size;
            data.orientation = number_to_orientation(mode.rotation);

            ctx.write_data_to_descriptor_argument<pixel_and_rot>(reply_slot, data);
        }

        ctx.complete(0);
    }

    void screen_device::get_default_screen_mode_origin(eka2l1::service::ipc_context &ctx, eka2l1::ws_cmd &cmd) {
        // On emulator there is no physical scale nor coordinate
        ctx.write_data_to_descriptor_argument<eka2l1::vec2>(reply_slot, eka2l1::vec2(0, 0));
        ctx.complete(0);
    }

    void screen_device::get_current_screen_mode_scale(eka2l1::service::ipc_context &ctx, eka2l1::ws_cmd &cmd) {
        // On emulator there is no physical scale nor coordinate
        ctx.write_data_to_descriptor_argument<eka2l1::vec2>(reply_slot, eka2l1::vec2(1, 1));
        ctx.complete(0);
    }

    void screen_device::is_screen_mode_dynamic(eka2l1::service::ipc_context &ctx, eka2l1::ws_cmd &cmd) {
        const std::int32_t mode_invest = *reinterpret_cast<const std::int32_t *>(cmd.data_ptr);
        const epoc::config::screen_mode *mode = scr->mode_info((mode_invest < 0) ? local_screen_mode_ : mode_invest);

        if (!mode) {
            ctx.complete(epoc::error_not_found);
            return;
        }

        // The request code set is the boolean for whether screen mode is dynamic
        if ((mode->size.x == -1) && (mode->size.y == -1)) {
            // Dynamiccc!!!!
            ctx.complete(1);
            return;
        }

        ctx.complete(0);
    }

    void screen_device::get_rotation_list(eka2l1::service::ipc_context &ctx, eka2l1::ws_cmd &cmd) {
        // Each bit corresponds to its ordinal in graphics_orientation enum
        std::int32_t mode_list = 0;

        for (int i = 0; i < scr->total_screen_mode(); i++) {
            const epoc::config::screen_mode *mode = scr->mode_info(i);

            if (mode && mode->defined) {
                mode_list |= (1 << static_cast<std::int32_t>(get_orientation_from_rotation(mode->rotation)));
            }
        }

        ctx.complete(mode_list);
    }

    void screen_device::set_app_screen_mode(eka2l1::service::ipc_context &ctx, eka2l1::ws_cmd &cmd) {
        int mode = *reinterpret_cast<int*>(cmd.data_ptr);
        const auto *info = scr->mode_info(mode);
        if (!info || !info->defined) {
            ctx.complete(epoc::error_argument);
            return;
        }

        local_screen_mode_ = mode;
        ctx.complete(epoc::error_none);
    }

    bool screen_device::execute_command(eka2l1::service::ipc_context &ctx, eka2l1::ws_cmd &cmd) {
        ws_screen_device_opcode op = static_cast<decltype(op)>(cmd.header.op);
        bool quit = false;

        switch (op) {
        case ws_sd_op_pixel_size: {
            // This doesn't take any arguments
            const epoc::config::screen_mode *mode = scr->mode_info(local_screen_mode_);
            if (!mode) {
                ctx.complete(epoc::error_general);
                break;
            }

            ctx.write_data_to_descriptor_argument<eka2l1::vec2>(reply_slot, mode->size);
            ctx.complete(0);

            break;
        }

        case ws_sd_op_twips_size: {
            // This doesn't take any arguments
            const epoc::config::screen_mode *mode = scr->mode_info(local_screen_mode_);
            if (!mode) {
                ctx.complete(epoc::error_general);
                break;
            }

            eka2l1::vec2 screen_size = mode->size * epoc::get_approximate_pixel_to_twips_mul(ctx.sys->get_symbian_version_use());
            ctx.write_data_to_descriptor_argument<eka2l1::vec2>(reply_slot, screen_size);
            ctx.complete(0);

            break;
        }

        case ws_sd_op_get_default_screen_size_and_rotation:
            get_default_screen_size_and_rotation(ctx, cmd, true);
            break;

        case ws_sd_op_get_default_screen_size_and_rotation2:
            get_default_screen_size_and_rotation(ctx, cmd, false);
            break;

        case ws_sd_op_get_screen_mode_scale:
        case ws_sd_op_get_current_screen_mode_scale:
            get_current_screen_mode_scale(ctx, cmd);
            break;

        case ws_sd_op_get_default_screen_mode_origin:
            get_default_screen_mode_origin(ctx, cmd);
            break;

        case ws_sd_op_get_num_screen_modes: {
            ctx.complete(scr->total_screen_mode());
            break;
        }

        case ws_sd_op_get_screen_number: {
            ctx.complete(scr->number);
            break;
        }

        case ws_sd_op_set_screen_mode: {
            set_screen_mode(ctx, cmd);

            break;
        }

        case ws_sd_op_set_screen_size_and_rotation: {
            set_screen_mode_and_rotation(ctx, cmd);
            break;
        }

        case ws_sd_op_set_screen_size_and_rotation2: {
            set_screen_mode_and_rotation2(ctx, cmd);
            break;
        }

        case ws_sd_op_get_screen_size_mode_list: {
            get_screen_size_mode_list(ctx, cmd);
            break;
        }

        // This get the screen size in pixels + twips and orientation for the given mode
        case ws_sd_op_get_screen_mode_size_and_rotation: {
            get_screen_size_mode_and_rotation(ctx, cmd, true);
            break;
        }

        // This get the screen size in pixels and orientation for the given mode
        case ws_sd_op_get_screen_mode_size_and_rotation2: {
            get_screen_size_mode_and_rotation(ctx, cmd, false);
            break;
        }

        case ws_sd_op_get_screen_mode_display_mode: {
            const int mode = *reinterpret_cast<int *>(cmd.data_ptr);
            const auto *info = scr->mode_info(mode);
            ctx.complete(info ? static_cast<int>(info->disp_mode) : epoc::error_argument);

            break;
        }

        // Get the current screen mode. AknCapServer uses this, compare with the saved screen mode
        // to trigger the layout change event for registered app.
        case ws_sd_op_get_screen_mode: {
            ctx.complete(scr->crr_mode);
            break;
        }

        case ws_sd_op_get_current_screen_mode_attributes: {
            const epoc::config::screen_mode &mode = scr->current_mode();
            std::uint32_t alternative_rotations = 0;

            for (int i = 0; i < scr->total_screen_mode(); i++) {
                const epoc::config::screen_mode *candidate = scr->mode_info(i);
                if (candidate && candidate->defined) {
                    alternative_rotations |= 1U << static_cast<std::uint32_t>(
                        get_orientation_from_rotation(candidate->rotation));
                }
            }

            const screen_size_mode_attributes attributes = {
                number_to_orientation(mode.rotation),
                eka2l1::vec2(0, 0),
                mode.size,
                mode.size * epoc::get_approximate_pixel_to_twips_mul(ctx.sys->get_symbian_version_use()),
                alternative_rotations,
                eka2l1::rect(eka2l1::vec2(0, 0), mode.size),
                eka2l1::vec2(1, 1),
                scr->disp_mode
            };

            ctx.write_data_to_descriptor_argument(reply_slot, attributes);
            ctx.complete(epoc::error_none);
            break;
        }

        case ws_sd_op_palette_attributes:
            // Fixed/direct-colour panels still report their colour capacity.
            // Use the native panel layout, which can differ from the backing bitmap.
            // Leave ws_sd_op_setable_bit_flag clear: custom palettes are unsupported.
            ctx.complete(epoc::get_num_colors_from_display_mode(scr->current_mode().dsa_disp_mode));
            break;

        case ws_sd_op_display_mode: {
            ctx.complete(static_cast<int>(scr->disp_mode));
            break;
        }

        case ws_sd_op_free: {
            ctx.complete(epoc::error_none);
            client->delete_object(cmd.obj_handle);

            quit = true;
            break;
        }

        case ws_sd_op_is_screen_mode_dynamic:
            is_screen_mode_dynamic(ctx, cmd);
            break;

        case ws_sd_op_get_rotation_list:
            get_rotation_list(ctx, cmd);
            break;

        case ws_sd_op_set_app_screen_mode:
            set_app_screen_mode(ctx, cmd);
            break;

        case ws_sd_op_copy_screen_to_bitmap:
        case ws_sd_op_copy_screen_to_bitmap2:
            LOG_TRACE(SERVICE_WINDOW, "Copy screen to bitmap stubbed");
            ctx.complete(epoc::error_none);

            break;

        case ws_sd_op_get_scan_line:
            LOG_TRACE(SERVICE_WINDOW, "Get scanline stubbed");
            ctx.complete(epoc::error_none);
            break;

        case ws_sd_op_effect_parameter:
            ctx.complete(0);
            break;

        case ws_sd_op_extension_supported:
            // No display-control, display-mapping, or debug-composition
            // extensions are currently exposed by the HLE window server.
            ctx.complete(0);
            break;

        default: {
            LOG_WARN(SERVICE_WINDOW, "Unimplemented IPC call for screen driver: 0x{:x}", cmd.header.op);
            break;
        }
        }

        return quit;
    }

    void screen_device::snapshot_state(kernel::state_archive &ar) {
        window_client_obj::snapshot_state(ar);
        ar(scr, local_screen_mode_, client_pointer_);
    }
}
