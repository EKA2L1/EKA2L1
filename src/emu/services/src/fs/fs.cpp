/*
 * Copyright (c) 2018 EKA2L1 Team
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

#include <services/fs/fs.h>
#include <services/fs/op.h>
#include <services/fs/parser.h>
#include <services/fs/std.h>
#include <services/fs/diag.h>

#include <utils/des.h>

#include <clocale>
#include <cwctype>
#include <memory>
#include <string_view>

#include <common/algorithm.h>
#include <common/cvt.h>
#include <common/log.h>
#include <common/path.h>
#include <common/wildcard.h>

#include <kernel/kernel.h>
#include <system/epoc.h>
#include <vfs/vfs.h>

#include <common/path.h>
#include <common/pystr.h>
#include <utils/err.h>

#include <services/fs/sec.h>

namespace eka2l1 {
    bool check_path_capabilities_pass(const std::u16string &path, kernel::process *pr, epoc::security_policy &private_policy, epoc::security_policy &sys_policy, epoc::security_policy &resource_policy) {
        if (!pr->get_kernel_object_owner()->support_capabilities()) {
            return true;
        }

        const std::u16string path_lowered = common::lowercase_ucs2_string(path);
        eka2l1::path_iterator_16 iterator(path_lowered);

        std::int8_t policy_checK_type = -1;

        // Skip the drive part...
        iterator++;

        if (iterator) {
            if (*iterator == u"private") {
                policy_checK_type = 0;
            } else if (*iterator == u"sys") {
                policy_checK_type = 1;
            } else if (*iterator == u"resource") {
                policy_checK_type = 2;
            }

            if (policy_checK_type != -1) {
                if (iterator)
                    iterator++;
            }
        }

        if ((!iterator) || (policy_checK_type == -1)) {
            // No more components up ahead, it's a nice pass
            return true;
        }

        switch (policy_checK_type) {
        case 0: {
            common::pystr16 hexstr(*iterator);
            const std::uint32_t sid_in_path = hexstr.as_int<std::uint32_t>(0, 16);

            if (sid_in_path != pr->get_sec_info().secure_id) {
                return pr->satisfy(private_policy);
            }

            return true;
        }

        case 1:
            return pr->satisfy(sys_policy);

        case 2:
            return pr->satisfy(resource_policy);

        default:
            break;
        }

        return true;
    }

    static std::u16string get_private_path_trim_uid(kernel::process *pr) {
        const std::uint32_t uid = pr->get_kernel_object_owner()->support_capabilities()
            ? pr->get_sec_info().secure_id : std::get<2>(pr->get_uid_type());
        const std::string hex_id = fmt::format("{:08X}", uid);

        return u"\\Private\\" + common::utf8_to_ucs2(hex_id) + u"\\";
    }

    static std::u16string get_private_path(kernel::process *pr, const drive_number drive) {
        const char16_t drive_dos_char = drive_to_char16(drive);
        const std::u16string drive_u16 = std::u16string(&drive_dos_char, 1) + u":";

        return drive_u16 + get_private_path_trim_uid(pr);
    }

    std::u16string get_full_symbian_path(const std::u16string &session_path, const std::u16string &target_path) {
        if (target_path.empty()) {
            return session_path;
        }

        // For some reasons some apps throw path with ton of spaces at the end
        // Windows is fine with it (probably through tons of fixes they have to do to ensure compatibilities!),
        // but not the case for other OSes
        if (is_separator(target_path[0])) {
            // Only append the root directory to the beginning
            return common::trim_spaces(eka2l1::absolute_path(target_path, eka2l1::root_name(session_path, true), true));
        }

        // Check if the path has a root directory
        if (!eka2l1::has_root_dir(target_path)) {
            return common::trim_spaces(eka2l1::absolute_path(target_path, session_path, true));
        }

        return common::trim_spaces(target_path);
    }

    size_t fs_path_case_insensitive_hasher::operator()(const utf16_str &key) const {
        utf16_str copy = common::lowercase_ucs2_string(key);
        return std::hash<utf16_str>()(copy);
    }

    bool fs_path_case_insensitive_comparer::operator()(const utf16_str &x, const utf16_str &y) const {
        return (common::compare_ignore_case(x, y) == -1);
    }

    fs_server_client::fs_server_client(service::typical_server *srv, kernel::uid suid, epoc::version client_version, kernel::thread *own_thr)
        : typical_session(srv, suid, client_version) {
        // Please don't remove the separator, absolute path needs this to determine root directory
        kernel::process *pr = own_thr ? own_thr->owning_process() : nullptr;

        if (server<fs_server>()->kern->is_eka1() || !pr) {
            ss_path = server<fs_server>()->default_sys_path;
        } else {
            // The default session path is private path with system drive, see sf_main.cpp in sfile module, line 122
            ss_path = get_private_path(pr, static_cast<drive_number>(server<fs_server>()->system_drive_prop->get_int()));
        }
    }

    fs_server::fs_server(system *sys)
        : service::typical_server(sys, epoc::fs::get_server_name_through_epocver(sys->get_symbian_version_use()))
        , flags(0) {
        // Create property references to system drive
        // TODO (pent0): Not hardcode the drive. Maybe dangerous, who knows.
        default_sys_path = u"C:\\";
        system_drive_prop = &(*sys->get_kernel_system()->create<service::property>());
        system_drive_prop->define(service::property_type::int_data, 0);
        system_drive_prop->set_int(drive_c);

        system_drive_prop->first = static_cast<int>(FS_UID);
        system_drive_prop->second = static_cast<int>(SYSTEM_DRIVE_KEY);
    }

    fs_server::~fs_server() {
        io_system *io = sys->get_io_system();
        for (const std::u16string &path: temporary_file_cleanset_) {
            io->delete_entry(path);
        }
    }

    void fs_server_client::fetch(service::ipc_context *ctx) {
        const epocver version = server<fs_server>()->sys->get_symbian_version_use();

        if (version < epocver::eka2) {
            if ((ctx->msg->function >= epoc::fs_msg_transition_begin) && (version >= epocver::epoc81a)) {
                const epoc::fs_message quick_lookup[] = {
                    epoc::fs_msg_swap_filesystem,
                    epoc::fs_msg_add_ext,
                    epoc::fs_msg_mount_ext,
                    epoc::fs_msg_dismount_ext,
                    epoc::fs_msg_remove_ext,
                    epoc::fs_msg_ext_name,
                    epoc::fs_msg_startup_init_complete,
                    epoc::fs_msg_raw_disk_write,
                    epoc::fs_msg_max_client_operations, // virus scanner opcode
                    epoc::fs_msg_session_to_private,
                    epoc::fs_msg_private_path,
                    epoc::fs_msg_create_private_path,
                    epoc::fs_msg_reserve_drive_space,
                    epoc::fs_msg_get_reserve_access,
                    epoc::fs_msg_release_reserve_access,
                    epoc::fs_msg_erase_password,

                    // Add some more for reservations of OOB
                    epoc::fs_msg_max_client_operations,
                    epoc::fs_msg_max_client_operations,
                    epoc::fs_msg_max_client_operations,
                    epoc::fs_msg_max_client_operations,
                    epoc::fs_msg_max_client_operations,
                    epoc::fs_msg_max_client_operations
                };

                ctx->msg->function = quick_lookup[ctx->msg->function - epoc::fs_msg_transition_begin];
            } else {
                // Base subclose, see RFsBase from devpedia
                if (ctx->msg->function > epoc::fs_msg_base_close) {
                    // Skip to open. EKA2 separate RFsBase into separate categories
                    ctx->msg->function += epoc::fs_msg_raw_subclose - epoc::fs_msg_base_close;
                }

                if (ctx->msg->function > epoc::fs_msg_debug_function) {
                    // No debug function opcode
                    ctx->msg->function -= 1;
                }
            }
        } else {
            if (version == epocver::epoc93fp2) {
                // FileWriteDirty does not exist
                if (ctx->msg->function >= epoc::fs_msg_file_write_dirty)
                    ctx->msg->function++;
            } else if ((version == epocver::epoc93fp1) || (version == epocver::epoc91)) {
                // From SetSystemDrive to FileWriteDirty, does not exist
                if (ctx->msg->function >= epoc::fs_msg_set_system_drive) {
                    ctx->msg->function += epoc::fs_msg_file_write_dirty - epoc::fs_msg_set_system_drive + 1;
                }
            }
        }

        switch (ctx->msg->function & 0xFF) {
// For debug purpose, uncomment the log
#define HANDLE_CLIENT_IPC(name, op, debug_func_str)                    \
    case (op): {                                                       \
        name(ctx); /*LOG_TRACE(SERVICE_EFSRV, "{}", debug_func_str);*/ \
        break;                                                         \
    }

            HANDLE_CLIENT_IPC(entry, epoc::fs_msg_entry, "Fs::Entry");
            HANDLE_CLIENT_IPC(file_open, epoc::fs_msg_file_open, "Fs::FileOpen");
            HANDLE_CLIENT_IPC(file_size, epoc::fs_msg_file_size, "Fs::FileSize");
            HANDLE_CLIENT_IPC(file_set_size, epoc::fs_msg_file_set_size, "Fs::FileSetSize");
            HANDLE_CLIENT_IPC(file_seek, epoc::fs_msg_file_seek, "Fs::FileSeek");
            HANDLE_CLIENT_IPC(file_read, epoc::fs_msg_file_read, "Fs::FileRead");
            HANDLE_CLIENT_IPC(file_write, epoc::fs_msg_file_write, "Fs::FileWrite");
            HANDLE_CLIENT_IPC(file_flush, epoc::fs_msg_file_flush, "Fs::FileFlush");
            HANDLE_CLIENT_IPC(file_map_open, epoc::fs_msg_file_map_open_name, "Fs::FileMapOpenName");
            HANDLE_CLIENT_IPC(file_map_open, epoc::fs_msg_file_map_open_handle, "Fs::FileMapOpenHandle");
            HANDLE_CLIENT_IPC(file_map_flush, epoc::fs_msg_file_map_flush, "Fs::FileMapFlush");
            HANDLE_CLIENT_IPC(file_temp, epoc::fs_msg_file_temp, "Fs::FileTemp");
            HANDLE_CLIENT_IPC(file_duplicate, epoc::fs_msg_file_duplicate, "Fs::FileDuplicate");
            HANDLE_CLIENT_IPC(file_adopt, epoc::fs_msg_file_adopt, "Fs::FileAdopt");
            HANDLE_CLIENT_IPC(file_rename, epoc::fs_msg_file_rename, "Fs::FileRename(Move)");
            HANDLE_CLIENT_IPC(file_replace, epoc::fs_msg_file_replace, "Fs::FileReplace");
            HANDLE_CLIENT_IPC(file_create, epoc::fs_msg_file_create, "Fs::FileCreate");
            HANDLE_CLIENT_IPC(file_close, epoc::fs_msg_file_subclose, "Fs::FileSubClose");
            HANDLE_CLIENT_IPC(file_drive, epoc::fs_msg_file_drive, "Fs::FileDrive");
            HANDLE_CLIENT_IPC(file_name, epoc::fs_msg_filename, "Fs::FileName");
            HANDLE_CLIENT_IPC(file_full_name, epoc::fs_msg_file_fullname, "Fs::FileFullName");
            HANDLE_CLIENT_IPC(file_att, epoc::fs_msg_file_att, "Fs::FileAtt");
            HANDLE_CLIENT_IPC(file_set_att, epoc::fs_msg_file_set_att, "Fs::FileSetAtt");
            HANDLE_CLIENT_IPC(file_modified, epoc::fs_msg_file_modified, "Fs::FileModified");
            HANDLE_CLIENT_IPC(file_set_modified, epoc::fs_msg_file_set_modified, "Fs::FileSetModified");
            HANDLE_CLIENT_IPC(file_lock, epoc::fs_msg_file_lock, "Fs::FileLock");
            HANDLE_CLIENT_IPC(file_unlock, epoc::fs_msg_file_unlock, "Fs::FileUnlock");
            HANDLE_CLIENT_IPC(is_file_in_rom, epoc::fs_msg_is_file_in_rom, "Fs::IsFileInRom");
            HANDLE_CLIENT_IPC(is_valid_name, epoc::fs_msg_is_valid_name, "Fs::IsValidName");
            HANDLE_CLIENT_IPC(open_dir, epoc::fs_msg_dir_open, "Fs::OpenDir");
            HANDLE_CLIENT_IPC(close_dir, epoc::fs_msg_dir_subclose, "Fs::CloseDir");
            HANDLE_CLIENT_IPC(read_dir, epoc::fs_msg_dir_read_one, "Fs::ReadDir");
            HANDLE_CLIENT_IPC(read_dir_packed, epoc::fs_msg_dir_read_packed, "Fs::ReadDirPacked");
            HANDLE_CLIENT_IPC(session_path, epoc::fs_msg_session_path, "Fs::SessionPath");
            HANDLE_CLIENT_IPC(set_session_path, epoc::fs_msg_set_session_path, "Fs::SetSessionPath");
            HANDLE_CLIENT_IPC(set_session_to_private, epoc::fs_msg_session_to_private, "Fs::SetSessionToPrivate");
            HANDLE_CLIENT_IPC(create_private_path, epoc::fs_msg_create_private_path, "Fs::CreatePrivatePath");
            HANDLE_CLIENT_IPC(notify_change_ex, epoc::fs_msg_notify_change_ex, "Fs::NotifyChangeEx");
            HANDLE_CLIENT_IPC(notify_change, epoc::fs_msg_notify_change, "Fs::NotifyChange");
            HANDLE_CLIENT_IPC(notify_change_cancel, epoc::fs_msg_notify_change_cancel, "Fs::NotifyChangeCancel"); // Same implementation on emulator.
            HANDLE_CLIENT_IPC(notify_change_cancel_ex, epoc::fs_msg_notify_change_cancel_ex, "Fs::NotifyChangeCancelEx");
            HANDLE_CLIENT_IPC(mkdir, epoc::fs_msg_mkdir, "Fs::MkDir");
            HANDLE_CLIENT_IPC(rmdir, epoc::fs_msg_rmdir, "Fs::RmDir");
            HANDLE_CLIENT_IPC(parse, epoc::fs_msg_parse, "Fs::Parse");
            HANDLE_CLIENT_IPC(delete_entry, epoc::fs_msg_delete, "Fs::Delete");
            HANDLE_CLIENT_IPC(set_entry, epoc::fs_msg_set_entry, "Fs::SetEntry");
            HANDLE_CLIENT_IPC(rename, epoc::fs_msg_rename, "Fs::Rename(Move)");
            HANDLE_CLIENT_IPC(replace, epoc::fs_msg_replace, "Fs::Replace");
            HANDLE_CLIENT_IPC(read_file_section, epoc::fs_msg_read_file_section, "Fs::ReadFileSection");
            HANDLE_CLIENT_IPC(set_should_notify_failure, epoc::fs_msg_set_notify_user, "Fs::SetShouldNotifyFailure");
            HANDLE_CLIENT_IPC(drive_list, epoc::fs_msg_drive_list, "Fs::DriveList");
            HANDLE_CLIENT_IPC(drive, epoc::fs_msg_drive, "Fs::Drive");
            HANDLE_CLIENT_IPC(server<fs_server>()->synchronize_driver, epoc::fs_msg_sync_drive_thread, "Fs::SyncDriveThread");
            HANDLE_CLIENT_IPC(server<fs_server>()->private_path, epoc::fs_msg_private_path, "Fs::PrivatePath");
            HANDLE_CLIENT_IPC(volume, epoc::fs_msg_volume, "Fs::Volume");
            HANDLE_CLIENT_IPC(query_drive_info_ext, epoc::fs_msg_query_volume_info_ext, "Fs::QueryVolumeInfoExt");
            HANDLE_CLIENT_IPC(server<fs_server>()->set_default_system_path, epoc::fs_msg_set_default_path, "Fs::SetDefaultPath");
            HANDLE_CLIENT_IPC(server<fs_server>()->get_default_system_path, epoc::fs_msg_default_path, "Fs::DefaultPath");
            HANDLE_CLIENT_IPC(is_file_opened, epoc::fs_msg_is_file_open, "Fs::IsFileOpen");
            HANDLE_CLIENT_IPC(filesystem_name, epoc::fs_msg_filesystem_name, "Fs::IsFileOpen");
            HANDLE_CLIENT_IPC(notify_dismount, epoc::fs_msg_notify_dismount, "Fs::NotifyDismount");
            HANDLE_CLIENT_IPC(notify_dismount_cancel, epoc::fs_msg_notify_dismount_cancel, "Fs::NotifyDismountCancel");

        case epoc::fs_msg_base_close:
            if (ctx->sys->get_symbian_version_use() < epocver::eka2) {
                generic_close(ctx);
            }

            break;

        // Legacy opcode from S60v3 fp1? Probably debug track, I'm unsure!
        case epoc::fs_msg_notification_open:
        case epoc::fs_msg_notification_buffer:
        case epoc::fs_msg_notification_remove:
        case epoc::fs_msg_notification_cancel:
        case epoc::fs_msg_notification_request:
        case epoc::fs_msg_notification_subclose:
            ctx->complete(epoc::error_none);
            break;

        // Free space never crosses the client's threshold here, since the emulator
        // never reports one, so the request stays outstanding the way it would on a
        // device with a quiet disk. Completing it instead makes a client that re-arms
        // on completion spin. The cancel is the only thing that ends it.
        case epoc::fs_msg_notify_disk_space:
            disk_space_notify_.complete(epoc::error_cancel);
            disk_space_notify_ = epoc::notify_info(ctx->msg->request_sts, ctx->msg->own_thr);
            break;

        case epoc::fs_msg_notify_disk_space_cancel:
            disk_space_notify_.complete(epoc::error_cancel);
            ctx->complete(epoc::error_none);
            break;

        default: {
            LOG_ERROR(SERVICE_EFSRV, "Unknown FSServer client opcode {}!", ctx->msg->function);

            // Every other request is one a real file server answers straight away, so
            // dropping it wedges the client: the harvester mounts its file-system
            // plugins with Fs::MountPlugin and waits for the reply that never came.
            ctx->complete(epoc::error_not_supported);
            break;
        }

#undef HANDLE_CLIENT_IPC
        }
    }

    void fs_server_client::replace(service::ipc_context *ctx) {
        auto given_path_target = ctx->get_argument_value<std::u16string>(0);
        auto given_path_dest = ctx->get_argument_value<std::u16string>(1);

        if (!given_path_target || !given_path_dest) {
            ctx->complete(epoc::error_argument);
            return;
        }

        auto target = get_full_symbian_path(ss_path, given_path_target.value());
        auto dest = get_full_symbian_path(ss_path, given_path_dest.value());

        io_system *io = ctx->sys->get_io_system();

        // If exists, delete it so the new file can be replaced
        if (io->exist(dest)) {
            io->delete_entry(dest);
        }

        bool res = io->rename(target, dest);

        if (!res) {
            ctx->complete(epoc::error_general);
            return;
        }

        // A new app list may be created
        ctx->complete(epoc::error_none);
    }

    void fs_server_client::rename(service::ipc_context *ctx) {
        auto given_path_target = ctx->get_argument_value<std::u16string>(0);
        auto given_path_dest = ctx->get_argument_value<std::u16string>(1);

        if (!given_path_target || !given_path_dest) {
            ctx->complete(epoc::error_argument);
            return;
        }

        std::u16string target = get_full_symbian_path(ss_path, given_path_target.value());
        std::u16string dest = get_full_symbian_path(ss_path, given_path_dest.value());

        io_system *io = ctx->sys->get_io_system();

        if (!io->exist(target)) {
            if (eka2l1::is_separator(target.back())) {
                // Want to rename a directory. It's path not found in this case
                ctx->complete(epoc::error_path_not_found);
            } else {
                ctx->complete(epoc::error_not_found);
            }

            return;
        }

        if (io->exist(dest)) {
            ctx->complete(epoc::error_already_exists);
            return;
        }

        bool res = io->rename(target, dest);

        if (!res) {
            ctx->complete(epoc::error_general);
            return;
        }

        // A new app list may be created
        ctx->complete(epoc::error_none);
    }

    void fs_server_client::delete_entry(service::ipc_context *ctx) {
        auto given_path = ctx->get_argument_value<std::u16string>(0);

        if (!given_path) {
            ctx->complete(epoc::error_argument);
            return;
        }

        auto path = get_full_symbian_path(ss_path, given_path.value());
        if (!check_path_capabilities_pass(path, ctx->msg->own_thr->owning_process(), epoc::fs::private_comp_access_policy, epoc::fs::sys_resource_modify_access_policy, epoc::fs::sys_resource_modify_access_policy)) {
            ctx->complete(epoc::error_permission_denied);
            return;
        }

        io_system *io = ctx->sys->get_io_system();

        bool success = io->delete_entry(path);

        if (!success) {
            ctx->complete(epoc::error_not_found);
            return;
        }

        ctx->complete(epoc::error_none);
    }

    void fs_server::synchronize_driver(service::ipc_context *ctx) {
        ctx->complete(epoc::error_none);
    }

    void fs_server::set_default_system_path(service::ipc_context *ctx) {
        auto new_path = ctx->get_argument_value<std::u16string>(0);

        if (!new_path) {
            ctx->complete(epoc::error_argument);
            return;
        }

        default_sys_path = std::move(new_path.value());
        ctx->complete(epoc::error_none);
    }

    void fs_server::get_default_system_path(service::ipc_context *ctx) {
        ctx->write_arg(0, default_sys_path);
        ctx->complete(epoc::error_none);
    }

    bool fs_server::is_file_opened(const std::u16string &path) {
        for (auto &[path_attrib, attrib] : attribs) {
            if (common::compare_ignore_case(path_attrib, path) == 0) {
                return true;
            }
        }

        return false;
    }

    void fs_server::init() {
        if (flags & FLAG_INITED) {
            return;
        }

        if (kern->is_eka1()) {
            // Create predictable directories if it does not exist
            std::u16string system_apps_dir = u"?:\\System\\Apps\\";
            std::u16string shared_data_dir = u"?:\\System\\SharedData\\";

            io_system *io = sys->get_io_system();

            // Ignore drive z.
            // Stepping one below drive_a would leave the enum's value range.
            for (int drv_index = drive_y; drv_index >= drive_a; drv_index--) {
                const drive_number drv = static_cast<drive_number>(drv_index);
                if (io->get_drive_entry(drv)) {
                    system_apps_dir[0] = drive_to_char16(drv);
                    shared_data_dir[0] = drive_to_char16(drv);

                    io->create_directories(system_apps_dir);
                    io->create_directories(shared_data_dir);
                }
            }

            // Composer saves new tones here (PathInfo::SimpleSoundsPath); retail ROMs leave it to the factory C: image.
            if (io->get_drive_entry(drive_c)) {
                io->create_directories(u"C:\\Nokia\\Sounds\\Simple\\");
            }
        } else if (io_system *io = sys->get_io_system(); io->get_drive_entry(drive_c)) {
            // PathInfo::OthersPath() normally exists in the factory C: image.
            io->create_directories(u"C:\\Data\\Others\\");
        }

        std::u16string temp_data_dir = u"?:\\System\\Temp\\";

        io_system *io = sys->get_io_system();

        // Ignore drive z.
        // Stepping one below drive_a would leave the enum's value range.
        for (int drv_index = drive_y; drv_index >= drive_a; drv_index--) {
            const drive_number drv = static_cast<drive_number>(drv_index);
            if (io->get_drive_entry(drv)) {
                temp_data_dir[0] = drive_to_char16(drv);

                if (auto dir = io->open_dir(temp_data_dir)) {
                    while (auto dir_entry = dir->get_next_entry()) {
                        if (dir_entry->type == io_component_type::file) {
                            io->delete_entry(common::utf8_to_ucs2(dir_entry->full_path));
                        }
                    }
                } else {
                    io->create_directories(temp_data_dir);
                }
            }
        }

        flags |= FLAG_INITED;
    }

    void fs_server::connect(service::ipc_context &ctx) {
        if (!(flags & FLAG_INITED)) {
            init();
        }

        fs_server_client *cli = create_session<fs_server_client>(&ctx, ctx.msg->own_thr);
        typical_server::connect(ctx);
    }

    void fs_server::disconnect(service::ipc_context &ctx) {
        typical_server::disconnect(ctx);
    }

    fs_server_client *fs_server::get_correspond_client(service::session *ss) {
        if (!(flags & FLAG_INITED)) {
            init();
        }

        auto result = sessions.find(ss->unique_id());
        if (result != sessions.end()) {
            return reinterpret_cast<fs_server_client*>(result->second.get());
        }

        return create_session_impl<fs_server_client>(ss->unique_id(), epoc::version{ 0 }, nullptr);
    }

    void fs_server_client::session_path(service::ipc_context *ctx) {
        ctx->write_arg(0, ss_path);
        ctx->complete(epoc::error_none);
    }

    void fs_server_client::set_session_path(service::ipc_context *ctx) {
        auto new_path = ctx->get_argument_value<std::u16string>(0);

        if (!new_path) {
            ctx->complete(epoc::error_argument);
            return;
        }

        // Symbian resolves the new path against the current session path: a rooted path without a
        // drive letter (the \Private\<SID>\ form RFs::PrivatePath hands out) lives on the drive of
        // the current session path, and a relative path is relative to it. Keeping the raw string
        // leaves ss_path without a drive, and get_full_symbian_path can then only copy the empty
        // root name of ss_path, so every later rooted operation fails with KErrPathNotFound.
        const std::u16string resolved_path = get_full_symbian_path(ss_path, new_path.value());

        kernel::process *own_pr = ctx->msg->own_thr ? ctx->msg->own_thr->owning_process() : nullptr;

        LOG_TRACE(SERVICE_EFSRV, "[FS-DIAG] set session path request={} resolved={} process={}",
            common::ucs2_to_utf8(new_path.value()), common::ucs2_to_utf8(resolved_path),
            own_pr ? own_pr->name() : "?");

        ss_path = resolved_path;
        ctx->complete(epoc::error_none);
    }

    void fs_server_client::set_session_to_private(service::ipc_context *ctx) {
        auto drive_ordinal = ctx->get_argument_value<std::int32_t>(0);

        if (!drive_ordinal) {
            ctx->complete(epoc::error_argument);
            return;
        }

        ss_path = get_private_path(ctx->msg->own_thr->owning_process(), static_cast<drive_number>(drive_ordinal.value()));
        ctx->complete(epoc::error_none);
    }

    void fs_server_client::create_private_path(service::ipc_context *ctx) {
        const std::u16string private_path = get_private_path(ctx->msg->own_thr->owning_process(),
            static_cast<drive_number>(ctx->get_argument_value<std::int32_t>(0).value()));

        eka2l1::io_system *io = ctx->sys->get_io_system();

        // What you want more? The doc does not say anything, and app wants this
        // Example: n-gage 2.0
        if (io->exist(private_path)) {
            ctx->complete(epoc::error_none);
            return;
        }

        if (!io->create_directory(private_path)) {
            ctx->complete(epoc::error_permission_denied);
            return;
        }

        ctx->complete(epoc::error_none);
    }

    void fs_server_client::is_file_in_rom(service::ipc_context *ctx) {
        std::optional<utf16_str> path = ctx->get_argument_value<utf16_str>(0);

        if (!path) {
            ctx->complete(epoc::error_argument);
            return;
        }

        auto final_path = get_full_symbian_path(ss_path, path.value());
        symfile f = ctx->sys->get_io_system()->open_file(final_path, READ_MODE);

        // The address must be written back even when the file does not exist at all: clients read it
        // unconditionally on KErrNone, so leaving it untouched hands them uninitialised stack as a ROM address.
        address addr = 0;

        if (f) {
            addr = f->rom_address();
            f->close();
        }

        ctx->write_data_to_descriptor_argument<address>(1, addr);
        ctx->complete(epoc::error_none);
    }

    std::int32_t validate_file_name(const std::u16string &name, const std::u16string &session_path,
        char16_t &bad_character, file_name_validation_params *params) {
        const auto invalid = [&](const char16_t character, const file_name_error error = file_name_error::bad_character) {
            bad_character = character;
            if (params) {
                params->error_ = error;
                const std::size_t pos = (character == u'.') ? name.find(character) : name.rfind(character);
                params->invalid_char_pos_ = (error == file_name_error::bad_character && pos != std::u16string::npos)
                    ? static_cast<std::uint32_t>(pos + 1) : 0;
            }
            return epoc::error_bad_name;
        };
        const auto valid = [&]() {
            bad_character = 0;
            if (params) {
                params->error_ = file_name_error::none;
                params->invalid_char_pos_ = 0;
            }
            return epoc::error_none;
        };

        if (name.empty()) {
            return invalid(u' ', file_name_error::bad_name);
        }
        const bool use_session_path = !params || params->use_session_path_;
        if (name.size() + ((params && use_session_path) ? session_path.size() : 0) > 256) {
            return invalid(u' ', file_name_error::too_long);
        }

        constexpr std::u16string_view illegal_characters(u"<>:\"/|\0", 7);
        const std::size_t drive_end = (name.size() >= 2 && name[1] == u':') ? 2 : 0;
        if (drive_end && !((name[0] >= u'A' && name[0] <= u'Z') || (name[0] >= u'a' && name[0] <= u'z'))) {
            return invalid(u':');
        }
        const std::u16string_view remainder(name.data() + drive_end, name.size() - drive_end);
        // TParse accepts rooted paths and bare filenames, but not relative directories.
        if (!remainder.empty() && remainder.front() != u'\\' && remainder.find(u'\\') != std::u16string_view::npos) {
            const std::size_t pos = name.find_last_of(illegal_characters);
            return (pos == std::u16string::npos) ? invalid(u' ', file_name_error::bad_name) : invalid(name[pos]);
        }

        const std::size_t filename_start = name.find_last_of(u'\\');
        const std::u16string_view filename = std::u16string_view(name).substr(
            filename_start == std::u16string::npos ? drive_end : filename_start + 1);
        for (const char16_t wildcard : { u'*', u'?' }) {
            if (filename.find(wildcard) != std::u16string_view::npos) {
                return invalid(wildcard);
            }
        }
        for (const char16_t wildcard : { u'?', u'*' }) {
            if (name.find(wildcard) != std::u16string::npos) {
                return invalid(wildcard);
            }
        }

        std::u16string path = name;
        if (use_session_path) {
            const std::size_t first_separator = session_path.find(u'\\');
            const std::size_t last_separator = session_path.rfind(u'\\');
            path = drive_end ? name.substr(0, 2) : eka2l1::root_name(session_path, true);
            if ((remainder.empty() || remainder.front() != u'\\') && first_separator != std::u16string::npos) {
                path += session_path.substr(first_separator, last_separator - first_separator + 1);
            }
            path += remainder;
        }
        if (path.size() > 256) {
            return invalid(u' ', file_name_error::too_long);
        }
        std::size_t start = (path.size() >= 2 && path[1] == u':') ? 2 : 0;
        if (start < path.size() && path[start] == u'\\') {
            ++start;
        }
        // TChar::IsSpace includes separator categories and U+0009..U+000D.
        constexpr std::u16string_view spaces = u" \t\n\r\f\v\u00a0\u1680\u180e"
            u"\u2000\u2001\u2002\u2003\u2004\u2005\u2006\u2007\u2008\u2009\u200a\u2028\u2029\u202f\u205f\u3000";
        while (start < path.size()) {
            const std::size_t separator = path.find(u'\\', start);
            const std::size_t end = (separator == std::u16string::npos) ? path.size() : separator;
            if (start == end) {
                return invalid(u'\\');
            }
            const std::u16string_view component(path.data() + start, end - start);
            const std::size_t last = component.find_last_not_of(spaces);
            if (last == std::u16string_view::npos) {
                return invalid(u' ', file_name_error::bad_name);
            }
            if (component[last] == u'.') {
                return invalid(u'.');
            }
            const std::size_t pos = component.find_last_of(illegal_characters);
            if (pos != std::u16string_view::npos) {
                return invalid(component[pos]);
            }
            if (separator == std::u16string::npos) {
                return valid();
            }
            start = separator + 1;
        }
        return (params && path.back() == u'\\') ? valid() : invalid(u' ', file_name_error::bad_name);
    }

    void fs_server_client::is_valid_name(service::ipc_context *ctx) {
        std::optional<utf16_str> path = ctx->get_argument_value<utf16_str>(0);

        if (!path) {
            ctx->complete(epoc::error_argument);
            return;
        }

        char16_t bad_character = 0;
        if (ctx->msg->args.args[3]) {
            auto params = ctx->get_argument_data_from_descriptor<file_name_validation_params>(3);
            if (!params) {
                ctx->complete(epoc::error_argument);
                return;
            }
            const std::int32_t result = validate_file_name(*path, ss_path, bad_character, &*params);
            ctx->write_data_to_descriptor_argument(3, *params);
            ctx->complete(result);
            return;
        }

        const std::int32_t result = validate_file_name(*path, ss_path, bad_character);
        const auto return_bad_character = ctx->get_argument_data_from_descriptor<std::uint32_t>(1);
        if (return_bad_character && *return_bad_character) {
            ctx->write_data_to_descriptor_argument<char16_t>(2, bad_character);
        }

        // RFs::IsValidName derives its boolean result from the IPC completion code.
        ctx->complete(result);
    }

    void fs_server_client::notify_change(service::ipc_context *ctx) {
        kernel_system *kern = ctx->sys->get_kernel_system();
        notify_entry entry;

        entry.match_pattern = ".*";
        entry.type = static_cast<notify_type>(*ctx->get_argument_value<std::int32_t>(0));
        entry.info = epoc::notify_info(ctx->msg->request_sts, ctx->msg->own_thr);

        if (kern->is_eka1()) {
            std::optional<address> notify_reqaddr = ctx->get_argument_value<address>(1);
            if (!notify_reqaddr.has_value()) {
                ctx->complete(epoc::error_argument);
                return;
            }

            entry.info.sts = notify_reqaddr.value();
            ctx->complete(epoc::error_none);
        }

        notify_entries.push_back(entry);
    }

    void fs_server_client::notify_change_ex(service::ipc_context *ctx) {
        kernel_system *kern = ctx->sys->get_kernel_system();
        std::optional<utf16_str> wildcard_match = ctx->get_argument_value<utf16_str>(1);

        if (!wildcard_match) {
            ctx->complete(epoc::error_argument);
            return;
        }

        notify_entry entry;
        entry.match_pattern = common::wildcard_to_regex_string(common::ucs2_to_utf8(*wildcard_match));
        entry.type = static_cast<notify_type>(*ctx->get_argument_value<std::int32_t>(0));
        entry.info = epoc::notify_info(ctx->msg->request_sts, ctx->msg->own_thr);

        if (kern->is_eka1()) {
            std::optional<address> notify_reqaddr = ctx->get_argument_value<address>(2);
            if (!notify_reqaddr.has_value()) {
                ctx->complete(epoc::error_argument);
                return;
            }

            entry.info.sts = notify_reqaddr.value();
            ctx->complete(epoc::error_none);
        }

        notify_entries.push_back(entry);

        LOG_TRACE(SERVICE_EFSRV, "Notify requested with wildcard: {}", common::ucs2_to_utf8(*wildcard_match));
    }

    void fs_server_client::notify_change_cancel(service::ipc_context *ctx) {
        for (auto it = notify_entries.begin(); it != notify_entries.end(); ++it) {
            it->info.complete(epoc::error_cancel);
        }

        notify_entries.clear();
        ctx->complete(epoc::error_none);
    }

    void fs_server_client::notify_change_cancel_ex(service::ipc_context *ctx) {
        address request_status_addr = ctx->get_argument_value<address>(0).value();
        for (auto it = notify_entries.begin(); it != notify_entries.end(); ++it) {
            notify_entry entry = *it;
            if (entry.info.sts.ptr_address() == request_status_addr) {
                entry.info.complete(epoc::error_cancel);
                notify_entries.erase(it);
                break;
            }
        }
        ctx->complete(epoc::error_none);
    }

    void fs_server_client::notify_dismount(service::ipc_context *ctx) {
        LOG_TRACE(SERVICE_EFSRV, "Notify dismount stubbed");
        dismount_notify_ = epoc::notify_info(ctx->msg->request_sts, ctx->msg->own_thr);
    }

    void fs_server_client::notify_dismount_cancel(service::ipc_context *ctx) {
        dismount_notify_.complete(epoc::error_cancel);
        ctx->complete(epoc::error_none);
    }

    bool is_e32img(symfile f) {
        int sig;

        f->seek(12, file_seek_mode::beg);
        f->read_file(&sig, 1, 4);

        if (sig != 0x434F5045) {
            return false;
        }

        return true;
    }

    void fs_server_client::mkdir(service::ipc_context *ctx) {
        std::optional<std::u16string> dir = ctx->get_argument_value<std::u16string>(0);

        if (!dir) {
            ctx->complete(epoc::error_argument);
            return;
        }

        dir.value() = get_full_symbian_path(ss_path, dir.value());

        if (!check_path_capabilities_pass(dir.value(), ctx->msg->own_thr->owning_process(), epoc::fs::private_comp_access_policy, epoc::fs::sys_resource_modify_access_policy, epoc::fs::sys_resource_modify_access_policy)) {
            ctx->complete(epoc::error_permission_denied);
            return;
        }

        io_system *io = ctx->sys->get_io_system();

        kernel::process *mkdir_own_pr = ctx->msg->own_thr ? ctx->msg->own_thr->owning_process() : nullptr;
        const bool mkdir_contact_diag = is_contact_diag_process(mkdir_own_pr) || is_contact_diag_path(common::ucs2_to_utf8(dir.value()));

        if (mkdir_contact_diag) {
            LOG_TRACE(SERVICE_EFSRV, "[FS-DIAG] mkdir path={} all={} process={}", common::ucs2_to_utf8(dir.value()),
                *ctx->get_argument_value<std::int32_t>(1) != 0, mkdir_own_pr ? mkdir_own_pr->name() : "?");
        }

        bool res = false;

        if (!io->exist(dir.value())) {
            if (*ctx->get_argument_value<std::int32_t>(1)) {
                res = io->create_directories(eka2l1::file_directory(*dir));
            } else {
                res = io->create_directory(eka2l1::file_directory(*dir));
            }
        }

        if (mkdir_contact_diag) {
            LOG_TRACE(SERVICE_EFSRV, "[FS-DIAG] mkdir result path={} ok={} process={}", common::ucs2_to_utf8(dir.value()),
                res, mkdir_own_pr ? mkdir_own_pr->name() : "?");
        }

        if (!res) {
            // The guide specified: if it's parent does not exist or the sub-directory
            // already created, this should returns
            ctx->complete(epoc::error_already_exists);
            return;
        }

        ctx->complete(epoc::error_none);
    }

    void fs_server_client::rmdir(service::ipc_context *ctx) {
        std::optional<std::u16string> dir = ctx->get_argument_value<std::u16string>(0);

        if (!dir) {
            ctx->complete(epoc::error_argument);
            return;
        }

        io_system *io = ctx->sys->get_io_system();
        io->delete_entry(dir.value());

        ctx->complete(epoc::error_none);
    }

    void fs_server_client::parse(service::ipc_context *ctx) {
        auto name = ctx->get_argument_value<std::u16string>(0);
        auto related = ctx->get_argument_value<std::u16string>(1);
        auto parse = ctx->get_argument_data_from_descriptor<file_parse>(2);

        if (!name || !parse) {
            ctx->complete(epoc::error_argument);
            return;
        }

        file_parser parser(name.value(), related.value_or(u""), parse.value());
        parser.parse(server<fs_server>()->default_sys_path);

        ctx->write_data_to_descriptor_argument(2, parser.get_result());
        ctx->complete(epoc::error_none);
    }

    void fs_server_client::entry(service::ipc_context *ctx) {
        std::optional<std::u16string> fname_op = ctx->get_argument_value<std::u16string>(0);

        if (!fname_op) {
            ctx->complete(epoc::error_argument);
            return;
        }

        std::u16string fname = std::move(*fname_op);
        fname = get_full_symbian_path(ss_path, fname);

        if (!check_path_capabilities_pass(fname, ctx->msg->own_thr->owning_process(), epoc::fs::private_comp_access_policy, epoc::fs::sys_read_only_access_policy, epoc::fs::resource_read_only_access_policy)) {
            ctx->complete(epoc::error_permission_denied);
            return;
        }

        LOG_INFO(SERVICE_EFSRV, "Get entry of: {}", common::ucs2_to_utf8(fname));

        bool dir = false;

        io_system *io = ctx->sys->get_io_system();

        std::optional<entry_info> entry_hle = io->get_entry_info(fname);

        kernel::process *entry_own_pr = ctx->msg->own_thr ? ctx->msg->own_thr->owning_process() : nullptr;
        const bool entry_contact_diag = is_contact_diag_server_process(entry_own_pr) || is_contact_diag_path(common::ucs2_to_utf8(fname));

        if (!entry_hle) {
            if (entry_contact_diag) {
                LOG_TRACE(SERVICE_EFSRV, "[FS-DIAG] stat FAILED path={} err=not_found(-2) process={}",
                    common::ucs2_to_utf8(fname), entry_own_pr ? entry_own_pr->name() : "?");
            }

            ctx->complete(epoc::error_not_found);
            return;
        }

        if (entry_contact_diag) {
            LOG_TRACE(SERVICE_EFSRV, "[FS-DIAG] stat ok path={} size={} process={}", common::ucs2_to_utf8(fname),
                entry_hle->size, entry_own_pr ? entry_own_pr->name() : "?");
        }

        epoc::fs::entry entry;
        epoc::fs::build_symbian_entry_from_emulator_entry(io, entry_hle.value(), entry);

        ctx->write_data_to_descriptor_argument<epoc::fs::entry>(1, entry, nullptr, true);
        ctx->complete(epoc::error_none);
    }

    void fs_server_client::set_entry(service::ipc_context *ctx) {
        std::optional<std::u16string> fname_op = ctx->get_argument_value<std::u16string>(0);
        std::optional<epoc::time> time = ctx->get_argument_data_from_descriptor<epoc::time>(1);
        std::uint32_t set_att_mask = *ctx->get_argument_value<std::uint32_t>(2);
        std::uint32_t clear_att_mask = *ctx->get_argument_value<std::uint32_t>(3);

        if (!fname_op) {
            ctx->complete(epoc::error_argument);
            return;
        }

        const std::u16string fname = get_full_symbian_path(ss_path, fname_op.value());
        LOG_INFO(SERVICE_EFSRV, "Set entry of: {}", common::ucs2_to_utf8(fname));

        io_system *io = ctx->sys->get_io_system();

        std::optional<entry_info> entry_hle = io->get_entry_info(fname);

        if (!entry_hle) {
            ctx->complete(epoc::error_not_found);
            return;
        }

        ctx->complete(epoc::error_none);
    }

    void fs_server::private_path(service::ipc_context *ctx) {
        std::u16string path = get_private_path_trim_uid(ctx->msg->own_thr->owning_process());

        ctx->write_arg(0, path);
        ctx->complete(epoc::error_none);
    }

    void fs_server_client::set_should_notify_failure(service::ipc_context *ctx) {
        should_notify_failures = static_cast<bool>(ctx->get_argument_value<std::int32_t>(0));
        ctx->complete(epoc::error_none);
    }

    void fs_server_client::generic_close(service::ipc_context *ctx) {
        std::optional<std::int32_t> handle_res = ctx->get_argument_value<std::int32_t>(3);

        if (!handle_res) {
            ctx->complete(epoc::error_argument);
            return;
        }

        fs_node *node = get_file_node(*handle_res);

        switch (node->vfs_node->type) {
        case io_component_type::file: {
            file_close(ctx);
            break;
        }

        case io_component_type::dir:
            close_dir(ctx);
            break;

        default:
            LOG_WARN(SERVICE_EFSRV, "Unhandled close type for node type {}", static_cast<int>(node->vfs_node->type));
            break;
        }
    }

    void fs_server_client::is_file_opened(service::ipc_context *ctx) {
        std::optional<utf16_str> path = ctx->get_argument_value<utf16_str>(0);

        if (!path) {
            ctx->complete(epoc::error_argument);
            return;
        }

        std::u16string final_path = get_full_symbian_path(ss_path, path.value());
        const std::int32_t result = server<fs_server>()->is_file_opened(final_path);

        ctx->write_data_to_descriptor_argument<std::int32_t>(1, result);
        ctx->complete(epoc::error_none);
    }

    void fs_server_client::filesystem_name(service::ipc_context *ctx) {
        std::optional<std::uint32_t> drv_val = ctx->get_argument_value<std::uint32_t>(1);

        if (!drv_val.has_value()) {
            ctx->complete(epoc::error_argument);
            return;
        }

        drive_number drv = static_cast<drive_number>(drv_val.value());
        std::u16string fs_stub_name = (drv == drive_z) ? u"ROFS" : u"FAT";

        ctx->write_arg(0, fs_stub_name);
        ctx->complete(epoc::error_none);
    }

    void fs_server_client::file_lock(service::ipc_context *ctx) {
        LOG_TRACE(SERVICE_EFSRV, "Locking file unimplemented!");
        ctx->complete(epoc::error_none);
    }

    void fs_server_client::file_unlock(service::ipc_context *ctx) {
        LOG_TRACE(SERVICE_EFSRV, "Unlocking file unimplemented!");
        ctx->complete(epoc::error_none);
    }
}
