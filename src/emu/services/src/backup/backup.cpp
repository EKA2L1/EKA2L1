/*
 * Copyright (c) 2022 EKA2L1 Team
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

#include <services/backup/backup.h>
#include <system/epoc.h>
#include <utils/err.h>

namespace eka2l1 {
    enum backup_old_opcode : std::int32_t {
        backup_old_op_event_ready = 0x14,
        backup_old_op_get_event = 0x15,
        backup_old_op_close_all_files = 0x16,
        backup_old_op_restart_all = 0x17,
        backup_old_op_close_file = 0x18,
        backup_old_op_restart_file = 0x19,
        backup_old_op_notify_lock_change = 0x1A,
        backup_old_op_notify_lock_change_cancel = 0x1B,
        backup_old_op_close_server = 0x1C,
        backup_old_op_notify_backup_operation = 0x1D,
        backup_old_op_cancel_outstanding_backup_op_event = 0x1E,
        backup_old_op_get_backup_operation_state = 0x1F,
        backup_old_op_backup_operation_event_ready = 0x20,
        backup_old_op_get_backup_operation_event = 0x21,
        backup_old_op_set_backup_op_observer_present = 0x22,
        backup_old_op_stop_notifications = 0x23
    };

    backup_old_server::backup_old_server(eka2l1::system *sys)
        : service::typical_server(sys, "BackupServer") {
    }

    void backup_old_server::connect(service::ipc_context &context) {
        create_session<backup_old_session>(&context);
        context.complete(epoc::error_none);
    }

    backup_old_session::backup_old_session(service::typical_server *serv, const kernel::uid ss_id,
        epoc::version client_version)
        : service::typical_session(serv, ss_id, client_version) {
    }

    void backup_old_session::fetch(service::ipc_context *ctx) {
        switch (ctx->msg->function) {
        case backup_old_op_event_ready:
            lock_change_notify_ = epoc::notify_info(ctx->msg->request_sts, ctx->msg->own_thr);
            break;

        case backup_old_op_get_event:
            ctx->complete(epoc::error_not_found);
            break;

        case backup_old_op_close_all_files:
        case backup_old_op_restart_all:
        case backup_old_op_close_file:
        case backup_old_op_restart_file:
        case backup_old_op_notify_lock_change:
        case backup_old_op_notify_lock_change_cancel:
        case backup_old_op_notify_backup_operation:
            ctx->complete(epoc::error_none);
            break;

        case backup_old_op_close_server:
            ctx->complete(epoc::error_not_supported);
            break;

        case backup_old_op_cancel_outstanding_backup_op_event:
            backup_op_observer_present_ = false;
            if (!backup_op_notify_.empty()) {
                backup_op_notify_.complete(epoc::error_cancel);
            }
            ctx->complete(epoc::error_none);
            break;

        case backup_old_op_get_backup_operation_state: {
            const std::int32_t running = 0;
            ctx->write_data_to_descriptor_argument<std::int32_t>(0, running);
            ctx->complete(epoc::error_none);
            break;
        }

        case backup_old_op_backup_operation_event_ready:
            if (backup_op_observer_present_) {
                backup_op_notify_ = epoc::notify_info(ctx->msg->request_sts, ctx->msg->own_thr);
            } else {
                ctx->complete(epoc::error_none);
            }
            break;

        case backup_old_op_get_backup_operation_event: {
            const std::uint32_t attrs[2] = { 0, 0 };
            ctx->write_data_to_descriptor_argument(0, reinterpret_cast<const std::uint8_t *>(attrs), sizeof(attrs));
            ctx->complete(epoc::error_none);
            break;
        }

        case backup_old_op_set_backup_op_observer_present:
            backup_op_observer_present_ = (ctx->get_argument_value<std::int32_t>(0).value_or(0) != 0);
            ctx->complete(epoc::error_none);
            break;

        case backup_old_op_stop_notifications:
            if (!lock_change_notify_.empty()) {
                lock_change_notify_.complete(epoc::error_none);
            }
            ctx->complete(epoc::error_none);
            break;

        default:
            LOG_ERROR(SERVICE_BACKUP, "Unimplemented opcode for Old Backup server 0x{:X}", ctx->msg->function);
            ctx->complete(epoc::error_not_supported);
            break;
        }
    }
}
