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

#include <typeinfo>
#include <common/log.h>
#include <services/window/classes/wsobj.h>
#include <services/window/common.h>
#include <services/window/window.h> ///< Unwanted include

namespace eka2l1::epoc {
    window_client_obj::window_client_obj(window_server_client_ptr client, screen *scr)
        : client(client)
        , scr(scr)
        , id(0) {
        if (client) {
            id = client->get_ws().next_uid();
        } else {
            // Most likely root
            id = 0;
        }
    }

    bool window_client_obj::execute_command(eka2l1::service::ipc_context &ctx, eka2l1::ws_cmd &cmd) {
        LOG_ERROR(SERVICE_WINDOW, "Unimplemented command handler for object with handle: 0x{:x}", cmd.obj_handle);
        return false;
    }

    void window_client_obj::snapshot_shape(std::vector<std::uint64_t> &shape) const {
        shape.push_back(id);
        shape.push_back(reinterpret_cast<std::uintptr_t>(this));
        shape.push_back(typeid(*this).hash_code());
    }
}
