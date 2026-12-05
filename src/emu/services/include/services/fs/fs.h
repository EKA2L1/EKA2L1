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

#pragma once

#include <common/path_types.h>
#include <kernel/server.h>
#include <services/context.h>
#include <services/framework.h>
#include <utils/des.h>

#include <mem/ptr.h>

#include <atomic>
#include <clocale>
#include <memory>
#include <optional>
#include <regex>
#include <unordered_map>

namespace eka2l1::kernel {
    using uid = std::uint64_t;
}

namespace eka2l1::service {
    class property;
    class session;
}

namespace eka2l1 {
    namespace epoc {
        struct security_policy;
    }

    namespace epoc::fs {
        std::string get_server_name_through_epocver(const epocver ver);
    }

    struct entry_info;

    static constexpr std::uint32_t FS_UID = 0x100039E3;
    static constexpr std::uint32_t SYSTEM_DRIVE_KEY = 0x10283049;
    static constexpr std::uint32_t LEX_COMPONENTS = 0x4;
    static constexpr std::uint32_t DEFAULT_DRIVE_NUM = 0x7FFFFFFF;

    class io_system;
    class fs_server;

    struct file;
    using symfile = std::unique_ptr<file>;

    struct io_component;
    using io_component_ptr = std::unique_ptr<io_component>;

    enum class fs_file_attrib_flag {
        exclusive = 1 << 0,
        share_read = 1 << 1,
        share_write = 1 << 2,
        share_optional = 1 << 3
    };

    struct file_attrib;

    struct fs_node : public epoc::ref_count_object {
        io_component_ptr vfs_node;
        file_attrib *attrib;
        fs_server *serv;

        int mix_mode;
        int open_mode;
        bool temporary = false;

        kernel::uid process{ 0 };

        struct reopen_info {
            guest_path path;
            int mode;
            std::uint64_t position;
        };

        // Set while loading a snapshot, until the files are back to what they were
        std::optional<reopen_info> reopen;

        void deref() override;
        void snapshot_state(kernel::state_archive &ar) override;
        void on_retire() override;
        void on_discard() override;

        void reopen_file(io_system *io);
        ~fs_node() override;
    };

    enum class file_name_error : std::uint32_t {
        none,
        bad_character,
        bad_name,
        too_long
    };

    // RFs::TNameValidParam is packaged in IPC slot 3.
    struct file_name_validation_params {
        file_name_error error_;
        std::int32_t use_session_path_;
        std::uint32_t invalid_char_pos_;
    };

    static_assert(sizeof(file_name_validation_params) == 12);

    guest_path get_full_symbian_path(const guest_path &session_path, const guest_path &target_path);
    std::int32_t validate_file_name(const std::u16string &name, const guest_path &session_path,
        char16_t &bad_character, file_name_validation_params *params = nullptr);
    bool check_path_capabilities_pass(const guest_path &path, kernel::process *pr, epoc::security_policy &private_policy, epoc::security_policy &sys_policy, epoc::security_policy &resource_policy);

    struct fs_server_client : public service::typical_session {
        guest_path ss_path;

        fs_node *get_file_node(const int handle) {
            fs_node *node = dynamic_cast<fs_node *>(obj_table_.get_raw(handle));
            return (node && node->vfs_node) ? node : nullptr;
        }

        explicit fs_server_client(service::typical_server *srv, kernel::uid suid, epoc::version client_version, kernel::thread *own_thr);
        void fetch(service::ipc_context *ctx) override;
        void snapshot_state(kernel::state_archive &ar) override;

        void generic_close(service::ipc_context *ctx);

        void file_open(service::ipc_context *ctx);
        void file_create(service::ipc_context *ctx);
        void file_replace(service::ipc_context *ctx);
        void file_temp(service::ipc_context *ctx);
        void file_flush(service::ipc_context *ctx);
        void file_map_open(service::ipc_context *ctx);
        void file_map_flush(service::ipc_context *ctx);
        void file_close(service::ipc_context *ctx);
        void file_duplicate(service::ipc_context *ctx);
        void file_adopt(service::ipc_context *ctx);
        void file_drive(service::ipc_context *ctx);
        void file_name(service::ipc_context *ctx);
        void file_full_name(service::ipc_context *ctx);
        void file_att(service::ipc_context *ctx);
        void file_set_att(service::ipc_context *ctx);
        void file_lock(service::ipc_context *ctx);
        void file_unlock(service::ipc_context *ctx);

        enum exist_check_mode {
            exist_mode_dont_care = 0,
            exist_mode_neccessary = 1,
            exist_mode_must_not = 2
        };

        void new_file_subsession(service::ipc_context *ctx, const exist_check_mode existence,
            bool overwrite = false, bool temporary = false);

        void file_size(service::ipc_context *ctx);
        void file_set_size(service::ipc_context *ctx);
        void file_modified(service::ipc_context *ctx);
        void file_set_modified(service::ipc_context *ctx);

        void file_seek(service::ipc_context *ctx);
        void file_read(service::ipc_context *ctx);
        void file_write(service::ipc_context *ctx);

        void file_rename(service::ipc_context *ctx);

        void open_dir(service::ipc_context *ctx);
        void read_dir_packed(service::ipc_context *ctx);
        void read_dir(service::ipc_context *ctx);
        void close_dir(service::ipc_context *ctx);

        void session_path(service::ipc_context *ctx);
        void set_session_path(service::ipc_context *ctx);
        void set_session_to_private(service::ipc_context *ctx);
        void create_private_path(service::ipc_context *ctx);

        int new_node(io_system *io, kernel::thread *sender, guest_path name, int org_mode,
            bool overwrite = false, bool temporary = false, bool ignore_caps = false);

        void entry(service::ipc_context *ctx);
        void is_file_in_rom(service::ipc_context *ctx);
        void is_valid_name(service::ipc_context *ctx);

        void notify_change_ex(service::ipc_context *ctx);
        void notify_change(service::ipc_context *ctx);
        void notify_change_cancel_ex(service::ipc_context *ctx);
        void notify_change_cancel(service::ipc_context *ctx);
        void notify_dismount(service::ipc_context *ctx);
        void notify_dismount_cancel(service::ipc_context *ctx);

        void mkdir(service::ipc_context *ctx);
        void rmdir(service::ipc_context *ctx);
        void rename(service::ipc_context *ctx);
        void replace(service::ipc_context *ctx);
        void parse(service::ipc_context *ctx);

        void delete_entry(service::ipc_context *ctx);
        void set_entry(service::ipc_context *ctx);
        void set_should_notify_failure(service::ipc_context *ctx);

        void read_file_section(service::ipc_context *ctx);

        void query_drive_info_ext(service::ipc_context *ctx);
        void drive_list(service::ipc_context *ctx);
        void drive(service::ipc_context *ctx);
        void volume(service::ipc_context *ctx);
        void is_file_opened(service::ipc_context *ctx);
        void filesystem_name(service::ipc_context *ctx);

        bool is_file_opened_here(const guest_path &path);

        enum class notify_type {
            entry = 1,
            all = 2,
            file = 4,
            dir = 8,
            attrib = 0x10,
            write = 0x20,
            disk = 0x40
        };

        struct notify_entry {
            std::regex match_pattern;
            notify_type type;
            epoc::notify_info info;
        };

        std::vector<notify_entry> notify_entries;
        epoc::notify_info dismount_notify_;
        epoc::notify_info disk_space_notify_;

        void notify(const utf16_str &entry, const notify_type type);
        bool should_notify_failures;
    };

    enum file_wild {
        file_wild_name = 0x01,
        file_wild_ext = 0x02,
        file_wild_either = 0x04,
        file_wild_is_root = 0x08,
        file_wild_is_kmatch_one = 0x10,
        file_wild_is_kmatch_any = 0x20
    };

    struct file_sfield {
        std::uint8_t pos;
        std::uint8_t len;
        std::uint8_t present;
        std::uint8_t filler;
    };

    // Match EKA1 layout. Need to implement this on EKA1 only
    struct file_parse {
        std::int32_t wild;
        file_sfield fields[LEX_COMPONENTS];
        eka2l1::ptr<void> vtable;
        epoc::filename name_buf;
    };

    struct file_attrib {
        std::uint32_t flags{ 0 };
        kernel::uid owner{ 0 };
        std::uint32_t use_count{ 0 };

        bool is_exlusive() const {
            return flags & static_cast<std::uint32_t>(fs_file_attrib_flag::exclusive);
        }

        bool is_readable() const {
            return flags & static_cast<std::uint32_t>(fs_file_attrib_flag::share_read);
        }

        bool is_writeable() const {
            return flags & static_cast<std::uint32_t>(fs_file_attrib_flag::share_write);
        }

        bool is_readonly() const {
            return is_readable() && !is_writeable();
        }

        bool is_readable_and_writeable() const {
            return is_readable() && is_writeable();
        }

        bool is_optional() const {
            return flags & static_cast<std::uint32_t>(fs_file_attrib_flag::share_optional);
        }

        /**
         * \brief    Claim the exclusive for this file, to given process.
         * 
         * If the file attrib is not currently being claimed, the given process will claim it. If the file
         * is claimed by other process, this failed. Else, if the given process already claimed the file,
         * nothing happens. You can only unclaimed when use of this file for the process claimed it reached 0.
         * 
         * \returns  False, if a process already claimed this file.
         */
        bool claim_exclusive(const kernel::uid pr_uid);

        /**
         * \brief Increment usage of the attrib.
         * 
         * This only work with process UID that has already claimed this file attribute, or if this file attribute
         * has not been claimed.
         * 
         * \param pr_uid        UID of the process to increment use. 
         */
        void increment_use(const kernel::uid pr_uid);

        /**
         * \brief    Decrement use count of the given process.
         * 
         * If the given process UID currently exclusively decrement use of this attrib, when it reachs zero,
         * the claim will be freed. Any flags will also be cleared along.
         * 
         * This is used for situation where multiple file handles in a process all claimed for exclusive.
         * 
         * \param pr_uid The UID of target process.
         */
        void decrement_use(const kernel::uid pr_uid);
    };

    class fs_server : public service::typical_server {
        friend struct fs_server_client;
        friend struct fs_node;

        std::unordered_map<guest_path, file_attrib> attribs;
        service::property *system_drive_prop;
        guest_path default_sys_path;

        void connect(service::ipc_context &ctx) override;
        void disconnect(service::ipc_context &ctx) override;

        void synchronize_driver(service::ipc_context *ctx);
        void private_path(service::ipc_context *ctx);
        void set_default_system_path(service::ipc_context *ctx);
        void get_default_system_path(service::ipc_context *ctx);

        enum {
            FLAG_INITED = 1 << 0
        };

        std::uint32_t flags;
        std::set<guest_path> temporary_file_cleanset_;

        void init();

    public:
        explicit fs_server(system *sys);
        ~fs_server() override;

        void snapshot_state(kernel::state_archive &ar) override;

        service::uid get_owner_secure_uid() const override {
            return 0x100039E3;
        }

        service::uid get_owner_vendor_uid() const override {
            return 0x100039E3;
        }

        file *get_file(const kernel::uid session_uid, const std::uint32_t handle);
        bool is_file_opened(const guest_path &path);
        symfile get_temp_file(const guest_path &base_dir);

        fs_server_client *get_correspond_client(service::session *ss);
    };
}
