/*
 * Copyright (c) 2019 EKA2L1 Team.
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
#include <common/path_types.h>
#include <services/fbs/fbs.h>
#include <services/ui/skin/common.h>
#include <services/ui/skin/ops.h>
#include <services/ui/skin/server.h>
#include <services/ui/skin/skn.h>
#include <services/ui/skin/utils.h>
#include <vfs/vfs.h>

#include <common/cvt.h>
#include <common/log.h>
#include <utils/err.h>

#include <kernel/kernel.h>
#include <system/epoc.h>
#include <loader/e32img.h>

namespace eka2l1 {
    static const epoc::pid DEFAULT_ALWAYS_EXIST_SKIN_PID = epoc::pid(0x101F84B9, 0);

    akn_skin_server_session::akn_skin_server_session(service::typical_server *svr, kernel::uid client_ss_uid, epoc::version client_version)
        : service::typical_session(svr, client_ss_uid, client_version) {
    }

    void akn_skin_server_session::do_set_notify_handler(service::ipc_context *ctx) {
        // The notify handler does nothing rather than guarantee that the client already has a handle mechanic
        // to the request notification later.
        client_handler_ = *ctx->get_argument_value<std::uint32_t>(0);
        ctx->complete(epoc::error_none);
    }

    void akn_skin_server_session::check_icon_config(service::ipc_context *ctx) {
        const std::optional<epoc::uid> id = ctx->get_argument_data_from_descriptor<epoc::uid>(0);

        if (!id) {
            ctx->complete(epoc::error_argument);
            return;
        }

        // Check if icon is configured
        ctx->complete(server<akn_skin_server>()->is_icon_configured(id.value()));
    }

    void akn_skin_server_session::store_scalable_gfx(service::ipc_context *ctx) {
        // Message parameters
        // 0. ItemID
        // 1. LayoutType & size
        // 2. bitmap handle
        // 3. mask handle
        const std::optional<epoc::pid> item_id = ctx->get_argument_data_from_descriptor<epoc::pid>(0);
        const std::optional<epoc::skn_layout_info> layout_info = ctx->get_argument_data_from_descriptor<epoc::skn_layout_info>(1);
        const std::optional<std::int32_t> bmp_handle = ctx->get_argument_value<std::int32_t>(2);
        const std::optional<std::int32_t> msk_handle = ctx->get_argument_value<std::int32_t>(3);

        if (!(item_id && layout_info && bmp_handle && msk_handle)) {
            ctx->complete(epoc::error_argument);
            return;
        }
        server<akn_skin_server>()->store_scalable_gfx(
            *item_id,
            *layout_info,
            *bmp_handle,
            *msk_handle);

        ctx->complete(epoc::error_none);
    }

    void akn_skin_server_session::do_next_event(service::ipc_context *ctx) {
        if (flags & ASS_FLAG_CANCELED) {
            // Clear the nof list
            while (!nof_list_.empty()) {
                nof_list_.pop();
            }

            // Set the notifier and both the next one getting the event to cancel
            ctx->complete(epoc::error_cancel);
            nof_info_.complete(epoc::error_cancel);

            return;
        }

        // Check the notify list count
        if (nof_list_.size() > 0) {
            // The notification list is not empty.
            // Take the first element in the queue, and than signal the client with that code.
            const epoc::akn_skin_server_change_handler_notification nof_code = std::move(nof_list_.front());
            nof_list_.pop();

            ctx->complete(static_cast<int>(nof_code));
        } else {
            // There is no notification pending yet.
            // We have to wait for it, so let's get this client as the one to signal.
            nof_info_.requester = ctx->msg->own_thr;
            nof_info_.sts = ctx->msg->request_sts;
        }
    }

    void akn_skin_server_session::do_cancel(service::ipc_context *ctx) {
        // If a handler is set and no pending notifications
        if (client_handler_ && nof_list_.empty()) {
            nof_info_.complete(epoc::error_cancel);
        }

        ctx->complete(epoc::error_none);
    }

    void akn_skin_server_session::fetch(service::ipc_context *ctx) {
        switch (ctx->msg->function) {
        case epoc::akn_skin_server_set_notify_handler: {
            do_set_notify_handler(ctx);
            break;
        }

        case epoc::akn_skin_server_next_event: {
            do_next_event(ctx);
            break;
        }

        case epoc::akn_skin_server_cancel: {
            do_cancel(ctx);
            break;
        }

        case epoc::akn_skin_server_store_scalable_gfx: {
            store_scalable_gfx(ctx);
            break;
        }

        case epoc::akn_skin_server_check_icon_config: {
            check_icon_config(ctx);
            break;
        }

        default: {
            LOG_ERROR(SERVICE_UI, "Unimplemented opcode: {}", epoc::akn_skin_server_opcode_to_str(static_cast<const epoc::akn_skin_server_opcode>(ctx->msg->function)));

            break;
        }
        }
    }

    akn_skin_server::akn_skin_server(eka2l1::system *sys)
        : service::typical_server(sys, "!AknSkinServer")
        , settings_(nullptr) {
    }

    void akn_skin_server::connect(service::ipc_context &ctx) {
        if (!settings_) {
            do_initialisation();
        }

        create_session<akn_skin_server_session>(&ctx);
        ctx.complete(epoc::error_none);
    }

    int akn_skin_server::is_icon_configured(const epoc::uid app_uid) {
        return icon_config_map_->is_icon_configured(app_uid);
    }

    void akn_skin_server::merge_active_skin(eka2l1::io_system *io) {
        epoc::pid skin_pid = settings_->active_skin_pid();
        if (skin_pid.first == 0) {
            epoc::pid default_pid = settings_->default_skin_pid();
            if (default_pid.first == 0) {
                // Pick one and save to setting
                std::optional<epoc::pid> picked = epoc::pick_first_skin(io);
                if (!picked) {
                    LOG_ERROR(SERVICE_UI, "Unable to pick a skin as default (no skin folder fits requirements)!");
                    return;
                }

                settings_->active_skin_pid(picked.value());
                settings_->default_skin_pid(picked.value());

                skin_pid = picked.value();
            } else {
                settings_->active_skin_pid(default_pid);
                skin_pid = default_pid;
            }
        }

        std::optional<guest_path> skin_path = epoc::find_skin_file(io, skin_pid);
        if (!skin_path.has_value()) {
            skin_pid = DEFAULT_ALWAYS_EXIST_SKIN_PID;
            skin_path = epoc::find_skin_file(io, skin_pid);
            
            if (!skin_path.has_value()) {
                // What?
                LOG_ERROR(SERVICE_UI, "Unable to find active skin file!");
                return;
            }
        }

        // Like AknsSrv, lay the S60 default skin down first so items a theme leaves out still resolve.
        if (skin_pid != DEFAULT_ALWAYS_EXIST_SKIN_PID) {
            std::optional<guest_path> default_skin_path = epoc::find_skin_file(io, DEFAULT_ALWAYS_EXIST_SKIN_PID);
            if (default_skin_path.has_value()) {
                import_skin(io, DEFAULT_ALWAYS_EXIST_SKIN_PID, default_skin_path.value());
            }
        }

        import_skin(io, skin_pid, skin_path.value());
    }

    void akn_skin_server::import_skin(eka2l1::io_system *io, const epoc::pid skin_pid, const guest_path &skin_path) {
        std::optional<guest_path> resource_path = epoc::get_resource_path_of_skin(io, skin_pid);

        symfile skin_file_obj = io->open_file(skin_path, READ_MODE | BIN_MODE);
        if (!skin_file_obj) {
            LOG_ERROR(SERVICE_UI, "Unable to open skin file {}", common::ucs2_to_utf8(skin_path));
            return;
        }

        eka2l1::ro_file_stream skin_file_stream(skin_file_obj.get());
        epoc::skn_file skin_parser(reinterpret_cast<common::ro_stream *>(&skin_file_stream));

        chunk_maintainer_->import(skin_parser, resource_path.value_or(guest_path{}));
    }

    void akn_skin_server::do_initialisation() {
        kernel_system *kern = sys->get_kernel_system();
        server_ptr svr = kern->get_by_name<service::server>("!CentralRepository");

        // Older versions dont use cenrep.
        settings_ = std::make_unique<epoc::akn_ss_settings>(sys->get_io_system(), !svr ? nullptr : reinterpret_cast<central_repo_server *>(&(*svr)));

        icon_config_map_ = std::make_unique<epoc::akn_skin_icon_config_map>(!svr ? nullptr : reinterpret_cast<central_repo_server *>(&(*svr)),
            sys->get_device_manager(), sys->get_io_system(), sys->get_system_language());

        fbss = reinterpret_cast<fbs_server *>(&(*kern->get_by_name<service::server>(
            epoc::get_fbs_server_name_by_epocver(kern->get_epoc_version()))));

        // Create skin chunk
        skin_chunk_ = kern->create_and_add<kernel::chunk>(kernel::owner_type::kernel,
                              sys->get_memory_system(), nullptr, "AknsSrvSharedMemoryChunk",
                              0, 384 * 1024, 384 * 1024, prot_read_write, kernel::chunk_type::normal,
                              kernel::chunk_access::global, kernel::chunk_attrib::none)
                          .second;

        // Create semaphores and mutexes
        skin_chunk_sema_ = kern->create_and_add<kernel::semaphore>(kernel::owner_type::kernel,
                                   nullptr, "AknsSrvWaitSemaphore", 127, kernel::access_type::global_access)
                               .second;

        // Render mutex. Use when render skins
        skin_chunk_render_mut_ = kern->create_and_add<kernel::mutex>(kernel::owner_type::kernel,
                                         sys->get_ntimer(), nullptr, "AknsSrvRenderSemaphore", false,
                                         kernel::access_type::global_access)
                                     .second;

        std::uint32_t flags = 0;

        if (sys->get_symbian_version_use() > epocver::epoc94) {
            flags |= epoc::akn_skin_chunk_maintainer_lookup_use_linked_list;
        } else if (sys->get_symbian_version_use() == epocver::epoc94) {
            // Some Symbian version changes some binary struct.
            // It should be the new one if ... it is not in rom
            const guest_path dll_path(u"z:\\sys\\bin\\aknskinsrv.dll");

            symfile dll_file = sys->get_io_system()->open_file(dll_path, READ_MODE | BIN_MODE | PREFER_PHYSICAL);
            if (dll_file) {
                ro_file_stream dll_file_stream(dll_file.get());
                if (loader::is_e32img(&dll_file_stream)) {
                    flags |= epoc::akn_skin_chunk_maintainer_lookup_use_linked_list;
                }
            }
        }

        // Create chunk maintainer
        chunk_maintainer_ = std::make_unique<epoc::akn_skin_chunk_maintainer>(skin_chunk_,
            4 * 1024, flags);

        // Merge the active skin as the first step
        merge_active_skin(sys->get_io_system());
    }

    void akn_skin_server::store_scalable_gfx(
        const epoc::pid item_id,
        const epoc::skn_layout_info layout_info,
        const std::uint32_t bmp_handle,
        const std::uint32_t msk_handle) {
        fbsbitmap *bmp = fbss->get<fbsbitmap>(bmp_handle);
        fbsbitmap *msk = msk_handle ? fbss->get<fbsbitmap>(msk_handle) : nullptr;

        bmp = bmp->final_clean();
        if (msk) {
            msk = msk->final_clean();
        }

        chunk_maintainer_->store_scalable_gfx(item_id, layout_info, bmp, msk);
    }

    void akn_skin_server_session::snapshot_state(kernel::state_archive &ar) {
        service::typical_session::snapshot_state(ar);
        ar(client_handler_, nof_info_, nof_list_, flags);
    }

    void akn_skin_server::snapshot_shape(std::vector<std::uint64_t> &shape) const {
        service::typical_server::snapshot_shape(shape);
        shape.push_back(chunk_maintainer_ != nullptr);
    }

    void akn_skin_server::snapshot_state(kernel::state_archive &ar) {
        service::typical_server::snapshot_state(ar);

        if (chunk_maintainer_) {
            chunk_maintainer_->snapshot_state(ar);
        }
    }
}
