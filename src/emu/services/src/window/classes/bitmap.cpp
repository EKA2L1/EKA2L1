/*
 * Copyright (c) 2020 EKA2L1 Team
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

#include <kernel/state_archive.h>
#include <services/fbs/fbs.h>
#include <services/window/classes/bitmap.h>
#include <services/window/window.h>

#include <utils/err.h>

namespace eka2l1::epoc {
    wsbitmap::wsbitmap(window_server_client_ptr client, epoc::bitwise_bitmap *bmp, fbsbitmap *parent)
        : window_client_obj(client, nullptr)
        , bitmap_(bmp)
        , parent_(parent) {
        if (parent_) {
            parent_->ref();
        }
    }

    wsbitmap::~wsbitmap() {
        if (parent_) {
            parent_->deref();
        }
    }

    fbsbitmap *wsbitmap::get_and_update_parent() {
        fbsbitmap *previous_parent = parent_;
        fbsbitmap *clean = previous_parent->final_clean();

        if (clean != previous_parent) {
            clean->ref();
            previous_parent->deref();

            parent_ = clean;
        }

        return parent_;
    }

    bool wsbitmap::execute_command(service::ipc_context &context, ws_cmd &cmd) {
        bool quit = false;

        if (cmd.header.op == 0) {
            // Destroy
            context.complete(epoc::error_none);
            client->delete_object(cmd.obj_handle);

            quit = true;
        } else {
            LOG_ERROR(SERVICE_WINDOW, "Unimplemented wsbitmap opcode {}", cmd.header.op);
        }

        return quit;
    }

    void wsbitmap::snapshot_state(kernel::state_archive &ar) {
        window_client_obj::snapshot_state(ar);
        ar(bitmap_, parent_);
    }
}
