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
#include <services/window/classes/plugins/clickdll.h>
#include <services/window/op.h>
#include <services/window/window.h>

#include <common/cvt.h>
#include <common/log.h>

#include <utils/err.h>

namespace eka2l1::epoc {
    bool click_dll::execute_command(service::ipc_context &ctx, ws_cmd &cmd) {
        ws_click_op op = static_cast<decltype(op)>(cmd.header.op);
        bool quit = false;

        switch (op) {
        case ws_click_is_loaded: {
            ctx.complete(loaded ? 0 : 0x1);
            break;
        }

        case ws_click_load: {
            int dll_click_name_length = *reinterpret_cast<int *>(cmd.data_ptr);
            char16_t *dll_click_name_ptr = reinterpret_cast<char16_t *>(
                reinterpret_cast<std::uint8_t *>(cmd.data_ptr) + 4);

            std::u16string dll_click_name(dll_click_name_ptr, dll_click_name_length);
            LOG_TRACE(SERVICE_WINDOW, "Stubbed EWsClickOpLoad (loading click DLL {})", common::ucs2_to_utf8(dll_click_name));

            ctx.complete(epoc::error_none);

            break;
        }

        case ws_click_command_reply: {
            LOG_TRACE(SERVICE_WINDOW, "ClickOpCommandReply stubbed with KErrNone");
            ctx.complete(epoc::error_none);

            break;
        }

        case ws_click_unload:
            loaded = false;
            ctx.complete(epoc::error_none);

            break;

        case ws_click_set_key_click:
        case ws_click_set_pen_click:
            // The plugin itself is stubbed out, so there is no click to toggle.
            ctx.complete(epoc::error_none);

            break;

        case ws_click_key_click_enabled:
        case ws_click_pen_click_enabled:
            ctx.complete(0);

            break;

        case ws_click_free:
            ctx.complete(epoc::error_none);
            client->delete_object(cmd.obj_handle);

            quit = true;
            break;

        default: {
            LOG_ERROR(SERVICE_WINDOW, "Unimplemented ClickDll opcode: 0x{:x}", cmd.header.op);
            break;
        }
        }

        return quit;
    }

    void click_dll::snapshot_state(kernel::state_archive &ar) {
        window_client_obj::snapshot_state(ar);
        ar(loaded);
    }
}
