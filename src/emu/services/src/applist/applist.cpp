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

#include <common/path_types.h>
#include <services/applist/applist.h>
#include <services/applist/op.h>
#include <services/fs/fs.h>
#include <services/context.h>
#include <services/fbs/fbs.h>

#include <common/benchmark.h>
#include <common/algorithm.h>
#include <common/cvt.h>
#include <common/log.h>
#include <common/path.h>
#include <common/pystr.h>
#include <common/types.h>

#include <common/common.h>
#include <kernel/kernel.h>
#include <loader/rsc.h>
#include <loader/mbm.h>
#include <system/epoc.h>
#include <utils/apacmd.h>
#include <utils/bafl.h>
#include <utils/des.h>
#include <vfs/vfs.h>

#include <algorithm>
#include <functional>
#include <utils/err.h>

#include <config/config.h>

namespace eka2l1 {
    static const std::array<std::u16string, 13> RECOG_MIME_TYPES = {
        u"image/png",
        u"image/jpeg",
        u"image/bmp",
        u"audio/wav",
        u"audio/mpeg",
        u"audio/amr",
        u"audio/amr-wb",
        u"application/vnd.nokia.ringing-tone",
        u"video/mp4",
        u"text/html",
        u"text/xml",
        u"application/x-shockwave-flash",
        u"application/octet-stream"
    };

    static void serialize_mime_arrays(common::chunkyseri &seri) {
        utils::cardinality card(static_cast<std::uint32_t>(RECOG_MIME_TYPES.size()));
        card.serialize(seri);

        std::uint32_t uid = 0;

        // Make copy
        for (auto mime: RECOG_MIME_TYPES) {
            epoc::absorb_des_string(mime, seri, true);
            seri.absorb(uid);
        }
    } 

    static void populate_owned_files(common::chunkyseri &seri, apa_app_registry *reg) {
        std::uint32_t count = static_cast<std::uint32_t>(reg->ownership_list.size());
        seri.absorb(count);
        for (auto &file : reg->ownership_list) {
            epoc::absorb_des_string(file, seri, true);
        }
    }

    static void populate_icon_sizes(common::chunkyseri &seri, apa_app_registry *reg) {
        std::uint32_t size = reg->app_icons.size();
        seri.absorb(size);
        for (const auto &icon : reg->app_icons) {
            seri.absorb(icon.bmp_->bitmap_->header_.size_pixels.x);
            seri.absorb(icon.bmp_->bitmap_->header_.size_pixels.y);
        }
    }

    const std::string get_app_list_server_name_by_epocver(const epocver ver) {
        if (ver < epocver::epoc81a) {
            return "AppListServer";
        }

        return "!AppListServer";
    }

    static const char16_t *APA_APP_RUNNER = u"apprun.exe";

    // Which of two registrations for the same app uid to keep. An installed copy
    // supersedes the one in ROM, the way it does on a device; otherwise the drive the
    // scan reaches first wins, so the answer does not depend on scan order.
    static bool should_replace_duplicate_registry(const apa_app_registry &replacement, const apa_app_registry &existing) {
        if (replacement.mandatory_info.uid != existing.mandatory_info.uid) {
            return false;
        }

        if ((existing.land_drive == drive_z) != (replacement.land_drive == drive_z)) {
            return existing.land_drive == drive_z;
        }

        return replacement.land_drive < existing.land_drive;
    }

    // load_registry() checks for a registration of the same path before it starts
    // reading, but the read happens outside the lock, so two workers can both get past
    // that check. Repeat it here, where the entry actually goes in, and settle app uids
    // claimed by more than one registration file while we hold the lock.
    static bool commit_registry(std::vector<apa_app_registry> &regs, apa_app_registry &&reg) {
        auto same_path = std::find_if(regs.begin(), regs.end(), [&reg](const apa_app_registry &existing) {
            return (existing.rsc_path == reg.rsc_path);
        });

        if (same_path != regs.end()) {
            if (same_path->last_rsc_modified == reg.last_rsc_modified) {
                return false;
            }

            regs.erase(same_path);
        }

        if (reg.mandatory_info.uid != 0) {
            auto same_uid = std::find_if(regs.begin(), regs.end(), [&reg](const apa_app_registry &existing) {
                return existing.mandatory_info.uid == reg.mandatory_info.uid;
            });

            if (same_uid != regs.end()) {
                if (!should_replace_duplicate_registry(reg, *same_uid)) {
                    return false;
                }

                regs.erase(same_uid);
            }
        }

        regs.push_back(std::move(reg));
        return true;
    }

    applist_server::applist_server(system *sys)
        : service::typical_server(sys, get_app_list_server_name_by_epocver(sys->get_symbian_version_use()))
        , drive_change_handle_(0)
        , fbsserv(nullptr)
        , fsserv(nullptr)
        , loading_thread_pool_(std::thread::hardware_concurrency() <= 0 ? 4 : std::thread::hardware_concurrency()) {
    }

    applist_server::~applist_server() {
        io_system *io = sys->get_io_system();
        io->remove_drive_change_notify(drive_change_handle_);
    }

    bool applist_server::load_registry_oldarch(eka2l1::io_system *io, const guest_path &path, drive_number land_drive,
        const language ideal_lang) {
        symfile f = io->open_file(eka2l1::guest_path{path}, READ_MODE | BIN_MODE);

        if (!f) {
            return false;
        }

        std::uint64_t last_mof = 0;

        {
            const std::lock_guard<std::mutex> guard(list_access_mut_);

            auto existed = std::find_if(regs.begin(), regs.end(), [=](const apa_app_registry &reg) {
                return (reg.rsc_path == path);
            });

            last_mof = f->last_modify_since_0ad();

            if (existed != regs.end()) {
                if (existed->last_rsc_modified != last_mof) {
                    regs.erase(existed);
                } else {
                    return false;
                }
            }
        }

        eka2l1::ro_file_stream std_rsc_raw(f.get());
        if (!std_rsc_raw.valid()) {
            LOG_ERROR(SERVICE_APPLIST, "Registry file {} is invalid!", common::ucs2_to_utf8(path));
            return false;
        }

        apa_app_registry reg;

        reg.land_drive = land_drive;
        reg.rsc_path = path;
        reg.last_rsc_modified = last_mof;
        reg.mandatory_info.app_path = path.with_extension(u".app").utf16(); // It seems so.

        if (!read_registeration_info_aif(reinterpret_cast<common::ro_stream *>(&std_rsc_raw), reg, land_drive,
                ideal_lang)) {
            return false;
        }

        if (reg.mandatory_info.short_caption.get_length() == 0) {
            // Use the filename of the register file as the caption
            const std::u16string caption_to_use = path.filename().with_extension(u"").utf16();

            reg.mandatory_info.short_caption.assign(nullptr, caption_to_use);
            reg.mandatory_info.long_caption.assign(nullptr, caption_to_use);
        }

        address romaddr = static_cast<address>(f->seek(0, file_seek_mode::address));

        if (romaddr == 0xFFFFFFFF) {
            romaddr = 0;
        }

        f->seek(0, file_seek_mode::beg);

        {
            // Icon creation modifies kernel and services (creating bitmap)
            // So we use a mutex to safeguard it
            const std::lock_guard<std::mutex> guard(list_access_mut_);

            if (!read_icon_data_aif(reinterpret_cast<common::ro_stream *>(&std_rsc_raw), fbsserv, reg.app_icons,
                                    romaddr)) {
                return false;
            }
        }

        guest_path caption_file_path(eka2l1::replace_extension(path, u"") + u"_caption.rsc");
        caption_file_path = utils::get_nearest_lang_file(io, caption_file_path, ideal_lang, land_drive);

        f = io->open_file(caption_file_path, READ_MODE | BIN_MODE);

        if (f) {
            eka2l1::ro_file_stream caption_file_stream(f.get());
            if (!caption_file_stream.valid()) {
                LOG_INFO(SERVICE_APPLIST, "Caption file for {} is corrupted!", common::ucs2_to_utf8(reg.mandatory_info.short_caption.to_std_string(nullptr)));
            } else {
                if (!read_caption_data_oldarch(reinterpret_cast<common::ro_stream *>(&caption_file_stream), reg)) {
                    LOG_INFO(SERVICE_APPLIST, "Failed to read caption file for {}", common::ucs2_to_utf8(reg.mandatory_info.short_caption.to_std_string(nullptr)));
                }
            }
        }

        if (reg.mandatory_info.short_caption.get_length() == 0) {
            reg.caps.is_hidden = true;
        }

        const std::lock_guard<std::mutex> guard(list_access_mut_);
        return commit_registry(regs, std::move(reg));
    }

    bool applist_server::load_registry(eka2l1::io_system *io, const guest_path &path, drive_number land_drive,
        const language ideal_lang) {
        // common::benchmarker marker(__FUNCTION__);
        const guest_path nearest_path(utils::get_nearest_lang_file(io, eka2l1::guest_path{path}, ideal_lang, land_drive));
        symfile f = io->open_file(nearest_path, READ_MODE | BIN_MODE);

        if (!f) {
            return false;
        }

        std::uint64_t last_modified = 0;

        {
            const std::lock_guard<std::mutex> guard(list_access_mut_);

            auto find_result = std::find_if(regs.begin(), regs.end(), [=](const apa_app_registry &reg) {
                return (reg.rsc_path == nearest_path);
            });

            last_modified = f->last_modify_since_0ad();

            if (find_result != regs.end()) {
                if (find_result->last_rsc_modified != last_modified) {
                    regs.erase(find_result);
                } else {
                    return false;
                }
            }
        }

        apa_app_registry reg;

        reg.land_drive = land_drive;
        reg.rsc_path = nearest_path;
        reg.last_rsc_modified = last_modified;

        auto read_rsc_from_file = [](symfile &f, const int id, const bool confirm_sig, std::uint32_t *uid3) -> std::vector<std::uint8_t> {
            eka2l1::ro_file_stream std_rsc_raw(f.get());
            if (!std_rsc_raw.valid()) {
                return {};
            }

            loader::rsc_file std_rsc(reinterpret_cast<common::ro_stream *>(&std_rsc_raw));

            if (confirm_sig) {
                std_rsc.confirm_signature();
            }

            if (uid3) {
                *uid3 = std_rsc.get_uid(3);
            }

            return std_rsc.read(id);
        };

        // Open the file
        auto dat = read_rsc_from_file(f, 1, false, &reg.mandatory_info.uid);

        if (dat.empty()) {
            return false;
        }

        common::ro_buf_stream app_info_resource_stream(&dat[0], dat.size());
        bool result = read_registeration_info(reinterpret_cast<common::ro_stream *>(&app_info_resource_stream),
            reg, land_drive, kern->get_epoc_version() < epocver::epoc95);

        if (!result) {
            return false;
        }

        if (reg.localised_info_rsc_path.empty()) {
            // Localisable resources are optional, including for background app services.
            const std::lock_guard<std::mutex> guard(list_access_mut_);
            return commit_registry(regs, std::move(reg));
        }

        // Absolute the localised info path
        reg.localised_info_rsc_path = eka2l1::absolute_path(reg.localised_info_rsc_path,
            eka2l1::root_dir(path), true);

        const auto localised_path = utils::get_nearest_lang_file(io, eka2l1::guest_path{reg.localised_info_rsc_path},
            ideal_lang, land_drive);

        if (localised_path.empty()) {
            // Localised resources are optional. Dropping the registration here
            // made every app whose _reg.rsc has no matching localised .rsc
            // disappear from AppArc (including several Settings sub-apps).
            const std::lock_guard<std::mutex> guard(list_access_mut_);
            return commit_registry(regs, std::move(reg));
        }

        f = io->open_file(eka2l1::guest_path{localised_path}, READ_MODE | BIN_MODE);
        dat = read_rsc_from_file(f, reg.localised_info_rsc_id, true, nullptr);

        if (!dat.empty()) {
            common::ro_buf_stream localised_app_info_resource_stream(&dat[0], dat.size());

            // Read localised info
            // Ignore result
            if (localised_app_info_resource_stream.valid()) {
                read_localised_registration_info(reinterpret_cast<common::ro_stream *>(&localised_app_info_resource_stream),
                    reg, land_drive);
            }
        }

        LOG_INFO(SERVICE_APPLIST, "Found app: {}, uid: 0x{:X}",
            common::ucs2_to_utf8(reg.mandatory_info.long_caption.to_std_string(nullptr)),
            reg.mandatory_info.uid);

        if (!eka2l1::is_absolute(reg.icon_file_path, guest_path(u"c:\\"), true)) {
            // Try to absolute icon path
            // Search the registration file drive, and than the localizable registration file
            guest_path try_1 = eka2l1::absolute_path(reg.icon_file_path,
                std::u16string(1, drive_to_char16(land_drive)) + u":\\", true);

            if (io->exist(try_1)) {
                reg.icon_file_path = try_1;
            } else {
                try_1.replace(0, 1, std::u16string(1, localised_path[0]));

                if (io->exist(try_1)) {
                    reg.icon_file_path = try_1;
                } else {
                    reg.icon_file_path.clear();
                }
            }
        }

        const std::lock_guard<std::mutex> guard(list_access_mut_);
        return commit_registry(regs, std::move(reg));
    }

    bool applist_server::delete_registry(const guest_path &rsc_path) {
        const std::lock_guard<std::mutex> guard(list_access_mut_);

        auto result = std::find_if(regs.begin(), regs.end(), [rsc_path](const apa_app_registry &reg) {
            return reg.rsc_path == rsc_path;
        });

        if (result == regs.end()) {
            return false;
        }

        regs.erase(result);
        return true;
    }

    void applist_server::sort_registry_list() {
        std::sort(regs.begin(), regs.end(), [](const apa_app_registry &lhs, const apa_app_registry &rhs) {
            return lhs.mandatory_info.uid < rhs.mandatory_info.uid;
        });
    }

    void applist_server::remove_registries_on_drive(const drive_number drv) {
        common::erase_elements(regs, [drv](const apa_app_registry &reg) {
            return reg.land_drive == drv;
        });
    }

    static const char *OLDARCH_REG_FILE_EXT = ".aif";
    static const char *NEWARCH_REG_FILE_EXT = ".r??";
    static const char16_t *NEWARCH_REG_FILE_SEARCH_WILDCARD16 = u"*.r??";

    void applist_server::on_drive_change(void *userdata, drive_number drv, drive_action act) {
        const std::lock_guard<std::mutex> rescan_guard(rescan_mut_);

        io_system *io = reinterpret_cast<io_system *>(userdata);
        std::atomic_bool modified = false;

        switch (act) {
        case drive_action_mount: {
            avail_drives_ |= 1 << (drv - drive_a);
            std::vector<guest_path> register_file_paths;

            if (kern->is_eka1()) {
                rescan_registries_on_drive_oldarch(io, drv, register_file_paths);
            } else {
                rescan_registries_on_drive_newarch(io, drv, register_file_paths);
            }

            auto load_registry_task = loading_thread_pool_.submit_loop<std::size_t>(0, register_file_paths.size(),
                [this, &register_file_paths, &modified, io, drv](std::size_t idx) {
                    bool entry_modified = false;

                    if (kern->is_eka1()) {
                        entry_modified = load_registry_oldarch(io, register_file_paths[idx], drv, language::en);
                    } else {
                        entry_modified = load_registry(io, register_file_paths[idx], drv, language::en);
                    }

                    if (entry_modified) {
                        modified = true;
                    }
                });

            load_registry_task.wait();
            break;
        }

        case drive_action_unmount:
            avail_drives_ &= ~(1 << (drv - drive_a));

            {
                const std::lock_guard<std::mutex> guard(list_access_mut_);
                remove_registries_on_drive(drv);
            }

            modified = true;

            break;

        default:
            break;
        }

        if (modified) {
            const std::lock_guard<std::mutex> guard(list_access_mut_);
            sort_registry_list();
        }
    }

    void applist_server::rescan_registries_on_drive_oldarch(eka2l1::io_system *io, const drive_number drv,
        std::vector<guest_path> &register_file_paths) {
        const guest_path base_dir(std::u16string(1, drive_to_char16(drv)) + u":\\System\\Apps\\");
        auto reg_dir = io->open_dir(base_dir, {}, io_attrib_include_dir);

        if (reg_dir) {
            while (auto ent = reg_dir->get_next_entry()) {
                if ((ent->type == io_component_type::dir) && (ent->name != u".") && (ent->name != u"..")) {
                    const guest_path aif_reg_file = ent->full_path.join(ent->name + guest_path::from_utf8(OLDARCH_REG_FILE_EXT));

                    register_file_paths.push_back(aif_reg_file);
                }
            }
        }
    }

    void applist_server::rescan_registries_on_drive_newarch(eka2l1::io_system *io, const drive_number drv,
        std::vector<guest_path> &register_file_paths) {
        const guest_path import_rsc_path(std::u16string(1, drive_to_char16(drv)) + u":\\Private\\10003a3f\\import\\apps\\" + NEWARCH_REG_FILE_SEARCH_WILDCARD16);
        const guest_path rom_rscs_path(std::u16string(1, drive_to_char16(drv)) + u":\\Private\\10003a3f\\apps\\" + NEWARCH_REG_FILE_SEARCH_WILDCARD16);

        // Supposedly to only scan in ROM, but it's not really that strict on the emulator ;)
        rescan_registries_on_drive_newarch_with_path(io, drv, rom_rscs_path, register_file_paths);
        rescan_registries_on_drive_newarch_with_path(io, drv, import_rsc_path, register_file_paths);
    }

    void applist_server::rescan_registries_on_drive_newarch_with_path(eka2l1::io_system *io, const drive_number drv, const guest_path &path,
        std::vector<guest_path> &results) {
        auto reg_dir = io->open_dir(eka2l1::guest_path{path}, {}, io_attrib_include_file);
        bool modded = false;

        if (reg_dir) {
            while (auto ent = reg_dir->get_next_entry()) {
                if (ent->type == io_component_type::file) {
                    results.push_back(ent->full_path);
                }
            }
        }
    }

    bool applist_server::rescan_registries(eka2l1::io_system *io) {
        // A guest IPC and the frontend app list can both reach init() at boot, and a drive
        // change can rescan later. Two overlapping rescans used to rewrite regs concurrently.
        const std::lock_guard<std::mutex> rescan_guard(rescan_mut_);

        LOG_INFO(SERVICE_APPLIST, "Loading app registries");

        std::atomic_bool global_modified = false;

        if (avail_drives_ == 0) {
            // Stepping one below drive_a would leave the enum's value range.
            for (int drv_index = drive_z; drv_index >= drive_a; drv_index--) {
                const drive_number drv = static_cast<drive_number>(drv_index);
                if (io->get_drive_entry(drv)) {
                    avail_drives_ |= 1 << (drv - drive_a);
                }
            }
        }

        // Delete entries that no longer exist...
        std::size_t prev = 0;

        {
            const std::lock_guard<std::mutex> guard(list_access_mut_);
            prev = regs.size();

            common::erase_elements(regs, [io](const apa_app_registry &reg) {
                return !io->exist(eka2l1::guest_path{reg.rsc_path});
            });
        }

        if (prev != regs.size()) {
            global_modified = true;
        }

        std::vector<guest_path> register_file_paths;

        for (std::uint8_t i = 0; i < drive_count; i++) {
            if (avail_drives_ & (1 << i)) {
                drive_number drv = static_cast<drive_number>(static_cast<int>(drive_a) + i);

                if (kern->is_eka1()) {
                    rescan_registries_on_drive_oldarch(io, drv, register_file_paths);
                } else {
                    rescan_registries_on_drive_newarch(io, drv, register_file_paths);
                }
            }
        }

        auto current_lang = kern->get_current_language();

        auto load_registry_task = loading_thread_pool_.submit_loop<std::size_t>(0, register_file_paths.size(),
            [this, &register_file_paths, &global_modified, io, current_lang](std::size_t idx) {
                bool modified = false;

                auto path = register_file_paths[idx];
                drive_number drv = char16_to_drive(path[0]);

                if (kern->is_eka1()) {
                    modified = load_registry_oldarch(io, register_file_paths[idx], drv, current_lang);
                } else {
                    modified = load_registry(io, register_file_paths[idx], drv, current_lang);
                }

                if (modified) {
                    global_modified = true;
                }
            });

        load_registry_task.wait();

        if (global_modified) {
            const std::lock_guard<std::mutex> guard(list_access_mut_);
            sort_registry_list();
        }

        // Register drive change callback
        if (!drive_change_handle_) {
            drive_change_handle_ = io->register_drive_change_notify([this](void *userdata, drive_number drv, drive_action act) {
                return on_drive_change(userdata, drv, act);
            }, io);
        }

        LOG_INFO(SERVICE_APPLIST, "Done loading!");
        return global_modified.load();
    }

    int applist_server::legacy_level() {
        if (kern->get_epoc_version() < epocver::epoc7) {
            return APA_LEGACY_LEVEL_OLD;
        } else if (kern->get_epoc_version() < epocver::epoc81a) {
            return APA_LEGACY_LEVEL_S60V2;
        } else if (kern->get_epoc_version() < epocver::eka2) {
            return APA_LEGACY_LEVEL_TRANSITION;
        }

        return APA_LEGACY_LEVEL_MORDEN;
    }

    void applist_server::connect(service::ipc_context &ctx) {
        create_session<applist_session>(&ctx);
        server::connect(ctx);
    }

    void applist_server::ensure_inited() {
        std::call_once(init_once_, [this]() {
            init();
        });
    }

    void applist_server::init() {
        fbsserv = reinterpret_cast<fbs_server *>(kern->get_by_name<service::server>(
            epoc::get_fbs_server_name_by_epocver(kern->get_epoc_version())));

        fsserv = kern->get_by_name<eka2l1::fs_server>(epoc::fs::get_server_name_through_epocver(
            kern->get_epoc_version()));

        rescan_registries(sys->get_io_system());

        config::state *conf = kern->get_config();

        // The registry scan is the first point where every icon container is
        // known. In phone mode decode the missing colour/mask pairs now, while
        // Startup is still covering the screen, instead of letting Menu stall
        // on a separate decode for each tile.
        if (conf && conf->boot_startup_sequence && (conf->boot_startup_entry == "phone")) {
            const std::size_t prepared_icons = preload_guest_icons_impl();
            if (prepared_icons != 0) {
                LOG_INFO(SERVICE_APPLIST, "Preloaded {} app icon pairs before first Menu request", prepared_icons);
            }
        }

        flags |= AL_INITED;
    }

    std::vector<apa_app_registry> applist_server::get_registerations() {
        ensure_inited();

        const std::lock_guard<std::mutex> guard(list_access_mut_);
        return regs;
    }

    apa_app_registry *applist_server::get_registration(const std::uint32_t uid) {
        ensure_inited();

        const std::lock_guard<std::mutex> guard(list_access_mut_);

        auto result = std::lower_bound(regs.begin(), regs.end(), uid, [](const apa_app_registry &lhs, const std::uint32_t rhs) {
            return lhs.mandatory_info.uid < rhs;
        });

        if (result != regs.end() && result->mandatory_info.uid == uid) {
            return &(*result);
        }

        return nullptr;
    }

    void applist_server::is_accepted_to_run(service::ipc_context &ctx) {
        auto exe_name = ctx.get_argument_value<std::u16string>(0);

        if (!exe_name) {
            ctx.complete(false);
            return;
        }

        LOG_TRACE(SERVICE_APPLIST, "Asking permission to launch: {}, accepted", common::ucs2_to_utf8(*exe_name));
        ctx.complete(true);
    }

    void applist_server::default_screen_number(service::ipc_context &ctx) {
        const epoc::uid app_uid = *ctx.get_argument_value<epoc::uid>(0);
        apa_app_registry *reg = get_registration(app_uid);

        if (!reg) {
            ctx.complete(epoc::error_not_found);
            return;
        }

        ctx.complete(reg->default_screen_number);
    }

    void applist_server::app_language(service::ipc_context &ctx) {
        // Apparc derives this from the phone language -- "Get application language
        // for current phone language" in aplappinforeader.cpp, which then narrows it
        // to the nearest localised resource file the app actually ships. Answering a
        // constant here pins every app's UI to English whatever the locale says.
        // EKA2L1 has no per-app resource set to narrow against, so the phone language
        // is the whole answer; keep the old reply for the values that are not one
        // (ELangTest and the internal "any").
        language app_lang = kern->get_current_language();
        if ((app_lang < language::en) || (app_lang == language::any)) {
            app_lang = language::en;
        }

        ctx.write_data_to_descriptor_argument<language>(1, app_lang);
        ctx.complete(0);
    }

    void applist_server::get_app_type(service::ipc_context &ctx) {
        const std::optional<epoc::uid> app_uid = ctx.get_argument_value<epoc::uid>(0);
        if (!app_uid) {
            ctx.complete(epoc::error_argument);
            return;
        }

        apa_app_registry *reg = get_registration(*app_uid);
        if (!reg) {
            ctx.complete(epoc::error_not_found);
            return;
        }

        // Native applications have type 0. The HLE does not register non-native
        // AppArc types, so report 0 instead of KErrNotSupported. Menu queries this
        // for every entry while constructing its icon grid; an error aborts the
        // population and leaves the default (puzzle) icons.
        ctx.write_data_to_descriptor_argument<epoc::uid>(1, epoc::uid{ 0 });
        ctx.complete(epoc::error_none);
    }

    void applist_server::app_count(service::ipc_context &ctx) {
        // Apparc answers with the count as the completion code, and leaves control panel
        // items out of the application list.
        std::int32_t count = 0;

        for (const auto &reg : regs) {
            if (!(reg.caps.flags & apa_capability::control_panel_item)) {
                count++;
            }
        }

        ctx.complete(count);
    }

    void applist_server::get_app_info(service::ipc_context &ctx) {
        const epoc::uid app_uid = *ctx.get_argument_value<epoc::uid>(0);
        apa_app_registry *reg = get_registration(app_uid);

        if (!reg) {
            ctx.complete(epoc::error_not_found);
            return;
        }
        
        apa_app_info info_copy = reg->mandatory_info;
        auto map_to_host_ite = uids_app_to_executable.find(app_uid);

        if (map_to_host_ite != uids_app_to_executable.end()) {
            info_copy.app_path = std::u16string(MAPPED_EXECUTABLE_HEAD_STRING) + u"_" + map_to_host_ite->second +
                UNIQUE_MAPPED_EXTENSION_STRING;
        }

        ctx.write_data_to_descriptor_argument<apa_app_info>(1, info_copy);
        ctx.complete(epoc::error_none);
    }

    void applist_server::get_app_icon_file_name(service::ipc_context &ctx) {
        const epoc::uid app_uid = *ctx.get_argument_value<epoc::uid>(0);
        apa_app_registry *reg = get_registration(app_uid);

        // Either the registeration doesn't exist, or the icon file doesn't exist
        if (!reg) {
            ctx.complete(epoc::error_not_found);
            return;
        }

        if (reg->icon_file_path.empty()) {
            ctx.complete(epoc::error_not_supported);
            return;
        }

        epoc::filename fname_des(reg->icon_file_path.utf16());
        ctx.write_data_to_descriptor_argument<epoc::filename>(1, fname_des);
        ctx.complete(epoc::error_none);
    }

    struct app_icon_handles {
        std::uint32_t bmp_handle;
        std::uint32_t mask_bmp_handle;
    };

    bool applist_server::ensure_guest_icons(apa_app_registry &reg) {
        if (reg.app_icons.size() >= 2 && reg.app_icons[0].bmp_ && reg.app_icons[1].bmp_)
            return true;
        if (!fbsserv)
            return false;

        config::state *conf = kern->get_config();
        auto host = get_host_icon(reg, conf ? add_path(conf->storage, "cache/icons") : host_path());
        if (!host || host->size.x <= 0 || host->size.y <= 0) {
            return false;
        }

        const std::size_t pixels = static_cast<std::size_t>(host->size.x) * host->size.y;
        std::vector<std::uint8_t> colour(pixels * 4);
        std::vector<std::uint8_t> mask(pixels);
        for (std::size_t i = 0; i < pixels; i++) {
            const std::uint8_t *src = host->pixels.data() + i * 4;
            const std::uint8_t a = src[3];
            const auto unpremultiply = [a](std::uint8_t v) -> std::uint8_t {
                return (a == 0) ? 0 : static_cast<std::uint8_t>(std::min<int>(255, (v * 255 + a / 2) / a));
            };
            std::uint8_t *dst = colour.data() + i * 4;
            dst[0] = unpremultiply(src[2]);
            dst[1] = unpremultiply(src[1]);
            dst[2] = unpremultiply(src[0]);
            dst[3] = 255;
            mask[i] = a;
        }

        fbs_bitmap_data_info colour_info;
        colour_info.size_ = host->size;
        colour_info.dpm_ = epoc::display_mode::color16mu;
        colour_info.data_ = colour.data();
        colour_info.data_size_ = colour.size();
        fbsbitmap *colour_bitmap = fbsserv->create_bitmap(colour_info, true, false, false);

        fbs_bitmap_data_info mask_info;
        mask_info.size_ = host->size;
        mask_info.dpm_ = epoc::display_mode::gray256;
        mask_info.data_ = mask.data();
        mask_info.data_size_ = mask.size();
        fbsbitmap *mask_bitmap = fbsserv->create_bitmap(mask_info, true, false, false);
        if (!colour_bitmap || !mask_bitmap)
            return false;

        reg.app_icons.clear();
        reg.app_icons.resize(2);
        reg.app_icons[0].number_ = 0;
        reg.app_icons[0].bmp_ = colour_bitmap;
        reg.app_icons[0].bmp_rom_addr_ = 0;
        reg.app_icons[1].number_ = 0;
        reg.app_icons[1].bmp_ = mask_bitmap;
        reg.app_icons[1].bmp_rom_addr_ = 0;
        return true;
    }

    std::size_t applist_server::preload_guest_icons() {
        ensure_inited();
        return preload_guest_icons_impl();
    }

    std::size_t applist_server::preload_guest_icons_impl() {
        std::size_t prepared = 0;
        const std::lock_guard<std::mutex> guard(list_access_mut_);
        for (auto &reg : regs) {
            if (reg.app_icons.size() < 2 || !reg.app_icons[0].bmp_ || !reg.app_icons[1].bmp_) {
                if (ensure_guest_icons(reg))
                    ++prepared;
            }


        }

        return prepared;
    }

    void applist_server::get_app_icon(service::ipc_context &ctx, const bool by_index) {
        std::optional<epoc::uid> app_uid = ctx.get_argument_value<epoc::uid>(0);
        std::optional<std::int32_t> icon_size_width = std::nullopt;
        std::optional<std::int32_t> icon_size_height = std::nullopt;

        if (by_index) {
            static constexpr std::int32_t LEGACY_ICON_SIDES[] = { 24, 32, 48 };
            const auto index = ctx.get_argument_value<std::int32_t>(1);
            if (!index || *index < 0 || *index >= 3) {
                ctx.complete(epoc::error_argument);
                return;
            }
            icon_size_width = icon_size_height = LEGACY_ICON_SIDES[*index];
        } else if (legacy_level() == APA_LEGACY_LEVEL_OLD) {
            std::optional<eka2l1::vec2> size_vec = ctx.get_argument_data_from_descriptor<eka2l1::vec2>(1);
            if (size_vec.has_value()) {
                icon_size_width = size_vec->x;
                icon_size_height = size_vec->y;
            }
        } else {
            icon_size_width = ctx.get_argument_value<std::int32_t>(1);
            icon_size_height = ctx.get_argument_value<std::int32_t>(2);
        }

        if (!app_uid || !icon_size_width || !icon_size_height) {
            ctx.complete(epoc::error_argument);
            return;
        }

        apa_app_registry *reg = get_registration(app_uid.value());

        if (!reg) {
            ctx.complete(epoc::error_not_found);
            return;
        }

        if (reg->app_icons.size() < 2) {
            // Registration icons can be absent for MIF-only apps; publish a decoded
            // colour/mask pair through FBS instead of letting Menu use its placeholder.
            ensure_guest_icons(*reg);
        }

        if (reg->app_icons.size() < 2) {
            // Usually it must have 1
            ctx.complete(epoc::error_not_supported);
            return;
        }

        std::size_t pair = 0;
        if (by_index) {
            const auto icon = get_icon_by_size(*reg, { *icon_size_width, *icon_size_height });
            if (!icon) {
                ctx.complete(epoc::error_not_found);
                return;
            }

            for (; pair < reg->app_icons.size() / 2; pair++) {
                const auto candidate = get_icon(*reg, pair);
                if (candidate == icon) {
                    break;
                }
            }
        }

        const auto get_handle = [](const apa_app_icon &icon) {
            return icon.bmp_rom_addr_ ? icon.bmp_rom_addr_ : (icon.bmp_ ? icon.bmp_->id : 0);
        };
        const app_icon_handles handles{ get_handle(reg->app_icons[pair * 2]), get_handle(reg->app_icons[pair * 2 + 1]) };
        bool written;
        if (!by_index && legacy_level() == APA_LEGACY_LEVEL_OLD) {
            written = ctx.write_data_to_descriptor_argument<std::uint32_t>(2, handles.bmp_handle)
                && ctx.write_data_to_descriptor_argument<std::uint32_t>(3, handles.mask_bmp_handle);
        } else {
            written = ctx.write_data_to_descriptor_argument<app_icon_handles>(by_index ? 2 : 3, handles);
        }
        ctx.complete(written ? epoc::error_none : epoc::error_bad_descriptor);
    }

    void applist_server::get_app_icon_sizes(service::ipc_context &ctx, const bool check_client_size) {
        std::optional<epoc::uid> app_uid = ctx.get_argument_value<epoc::uid>(0);

        if (!app_uid) {
            ctx.complete(epoc::error_argument);
            return;
        }

        apa_app_registry *reg = get_registration(app_uid.value());

        if (!reg) {
            ctx.complete(epoc::error_not_found);
            return;
        }

        if (reg->app_icons.size() < 2) {
            ensure_guest_icons(*reg);
        }

        if (reg->app_icons.size() < 2) {
            ctx.complete(epoc::error_not_supported);
            return;
        }

        if (check_client_size) {
            // SendArrayL: a positive completion asks the client to retry with a buffer of that size.
            std::optional<std::int32_t> client_buf_size = ctx.get_argument_value<std::int32_t>(1);
            const std::int32_t size_required = 4 + static_cast<std::int32_t>(reg->app_icons.size()) * 8;
            if (!client_buf_size) {
                ctx.complete(epoc::error_argument);
                return;
            }
            if (size_required > client_buf_size.value()) {
                ctx.complete(size_required);
                return;
            }
        }

        std::vector<std::uint8_t> buf;
        common::chunkyseri seri(nullptr, 0, common::SERI_MODE_MEASURE);
        populate_icon_sizes(seri, reg);

        buf.resize(seri.size());
        seri = common::chunkyseri(buf.data(), buf.size(), common::SERI_MODE_WRITE);
        populate_icon_sizes(seri, reg);

        ctx.write_data_to_descriptor_argument(2, buf.data(), static_cast<std::uint32_t>(buf.size()));
        ctx.complete(epoc::error_none);
    }

    void applist_server::get_app_owned_files(service::ipc_context &ctx) {
        std::optional<epoc::uid> app_uid = ctx.get_argument_value<epoc::uid>(0);
        std::optional<std::int32_t> client_buf_size = ctx.get_argument_value<std::int32_t>(1);

        if (!app_uid || !client_buf_size) {
            ctx.complete(epoc::error_argument);
            return;
        }

        apa_app_registry *reg = get_registration(app_uid.value());

        if (!reg) {
            ctx.complete(epoc::error_not_found);
            return;
        }

        // The server reserves a TFileName per entry; a positive completion asks the client to retry with that size.
        constexpr std::int32_t TFILENAME_SIZE = 8 + 256 * 2;
        const std::int32_t size_required = 4 + static_cast<std::int32_t>(reg->ownership_list.size()) * TFILENAME_SIZE;

        if (size_required > client_buf_size.value()) {
            ctx.complete(size_required);
            return;
        }

        std::vector<std::uint8_t> buf;
        common::chunkyseri seri(nullptr, 0, common::SERI_MODE_MEASURE);
        populate_owned_files(seri, reg);

        buf.resize(seri.size());
        seri = common::chunkyseri(buf.data(), buf.size(), common::SERI_MODE_WRITE);
        populate_owned_files(seri, reg);

        ctx.write_data_to_descriptor_argument(2, buf.data(), static_cast<std::uint32_t>(buf.size()));
        ctx.complete(epoc::error_none);
    }

    void applist_server::launch_app(service::ipc_context &ctx, const bool return_thread_id) {
        std::optional<std::u16string> cmd_line = ctx.get_argument_value<std::u16string>(0);
        if (!cmd_line) {
            LOG_ERROR(SERVICE_APPLIST, "Failed to launch a new app! Command line is not available.");
            ctx.complete(epoc::error_argument);

            return;
        }

        common::pystr16 cmd_line_py(cmd_line.value());
        auto arguments = cmd_line_py.split();

        if (arguments.empty()) {
            ctx.complete(epoc::error_argument);
            return;
        }

        // Simply load only
        codeseg_ptr seg = kern->get_lib_manager()->load(guest_path(arguments[0].std_str()));
        guest_path app_launch(APA_APP_RUNNER);

        if (std::get<0>(seg->get_uids()) == epoc::EXECUTABLE_UID) {
            app_launch = guest_path(arguments[0].std_str());
        }

        kernel::uid thread_id = 0;
        if (!launch_app(app_launch, cmd_line.value(), &thread_id, ctx.msg->own_thr->owning_process())) {
            LOG_ERROR(SERVICE_APPLIST, "Failed to create new app process (command line: {})", common::ucs2_to_utf8(cmd_line.value()));
            ctx.complete(epoc::error_no_memory);

            return;
        }

        if (return_thread_id) {
            if (kern->is_eka1()) {
                ctx.write_data_to_descriptor_argument<kernel::uid_eka1>(1, static_cast<kernel::uid_eka1>(thread_id));
            } else {
                ctx.write_data_to_descriptor_argument<kernel::uid>(1, thread_id);
            }
        }

        ctx.complete(epoc::error_none);
    }

    void applist_server::is_program(service::ipc_context &ctx) {
        std::optional<guest_path> path = ctx.get_path_argument(0);

        if (!path.has_value()) {
            ctx.complete(epoc::error_argument);
            return;
        }

        hle::lib_manager *lmngr = kern->get_lib_manager();
        std::int32_t is_program = false;

        if (lmngr->load(path.value())) {
            is_program = true;
        }

        ctx.write_data_to_descriptor_argument<std::int32_t>(1, is_program);
        ctx.complete(epoc::error_none);
    }

    void applist_server::get_native_executable_name_if_non_native(service::ipc_context &ctx) {
        std::optional<guest_path> path = ctx.get_path_argument(1);

        if (!path.has_value()) {
            ctx.complete(epoc::error_argument);
            return;
        }

        if ((path->find(MAPPED_EXECUTABLE_HEAD_STRING) == 0) && (path->find(UNIQUE_MAPPED_EXTENSION_STRING) != std::u16string::npos)) {
            ctx.write_arg(0, kernel::BRIDAGED_EXECUTABLE_NAME);
            ctx.complete(epoc::error_none);

            return;
        }

        hle::lib_manager *lmngr = kern->get_lib_manager();

        if (!lmngr->load(path.value())) {
            LOG_TRACE(SERVICE_APPLIST, "The file requested is non-native! Stubbed");
        }

        ctx.set_descriptor_argument_length(0, 0);

        LOG_TRACE(SERVICE_APPLIST, "No opaque data is written (stubbed).");
        ctx.complete(0);
    }

    void applist_server::app_info_provided_by_reg_file(service::ipc_context &ctx) {
        std::optional<epoc::uid> app_uid = ctx.get_argument_value<epoc::uid>(0);
        if (!app_uid.has_value()) {
            ctx.complete(epoc::error_argument);
            return;
        }

        apa_app_registry *reg = get_registration(app_uid.value());
        if (!reg) {
            ctx.complete(epoc::error_not_found);
            return;
        }

        const bool reg_file_available = !reg->rsc_path.empty();

        ctx.write_data_to_descriptor_argument(1, reg_file_available);
        ctx.complete(epoc::error_none);
    }

    void applist_server::get_preferred_buf_size(service::ipc_context &ctx) {
        LOG_TRACE(SERVICE_APPLIST, "AppList::GetPreferredBufSize stubbed to 0");

        std::uint32_t buf_size = 0;
        ctx.complete(buf_size);
    }

    static bool matches_data_type(const std::string &text, const std::string &pattern) {
        std::size_t position = 0, token = 0, star = std::string::npos, retry = 0;
        while (position < text.size()) {
            if (token < pattern.size() && pattern[token] != '*'
                && (pattern[token] == '?' || pattern[token] == text[position])) {
                ++position;
                ++token;
            } else if (token < pattern.size() && pattern[token] == '*') {
                star = token++;
                retry = position;
            } else if (star != std::string::npos) {
                token = star + 1;
                position = ++retry;
            } else {
                return false;
            }
        }
        while (token < pattern.size() && pattern[token] == '*') {
            ++token;
        }
        return token == pattern.size();
    }

    epoc::uid find_data_type_handler(const std::vector<apa_app_registry> &registries,
        const std::string &mime_type, epoc::uid native_uid) {
        epoc::uid result = 0;
        std::int32_t highest_priority = -32768;
        for (const auto &registry : registries) {
            for (const auto &type : registry.data_types) {
                std::int32_t priority = type.priority_;
                if (type.type_ != mime_type) {
                    if (!matches_data_type(mime_type, type.type_) && !matches_data_type(type.type_, mime_type)) {
                        continue;
                    }
                    // AppArc lowers wildcard matches by one, except system-priority handlers.
                    if (priority != 0xFFF9) {
                        priority = static_cast<std::int16_t>(static_cast<std::uint32_t>(priority) - 1);
                    }
                }
                if (priority > highest_priority) {
                    highest_priority = priority;
                    result = registry.mandatory_info.uid;
                }
                break;
            }
        }
        return result ? result : native_uid;
    }

    void applist_server::get_app_for_data_type(service::ipc_context &ctx) {
        if (ctx.get_argument_data_size(0) != sizeof(applist_data_type)) {
            ctx.complete(epoc::error_argument);
            return;
        }
        const auto type = ctx.get_argument_data_from_descriptor<applist_data_type>(0);
        if (!type || type->data_type.get_length() > sizeof(type->data_type.data)) {
            ctx.complete(epoc::error_argument);
            return;
        }
        const std::string mime_type(type->data_type.data, type->data_type.get_length());
        const epoc::uid uid = find_data_type_handler(regs, mime_type, type->uid);
        ctx.complete(ctx.write_data_to_descriptor_argument(1, uid) ? epoc::error_none : epoc::error_argument);
    }

    void applist_server::get_app_for_document_impl(service::ipc_context &ctx, const guest_path &path) {
        applist_app_for_document app;
        app.uid = 0;
        app.data_type.uid = 0;

        config::state *conf = kern->get_config();
        symfile document = sys->get_io_system()->open_file(eka2l1::guest_path{path}, READ_MODE | BIN_MODE);
        data_recog_result recognised{};
        std::string recognised_type;

        if (document) {
            ro_file_stream stream(document.get());
            recognised = recognize_data_impl(stream, path);
            recognised_type = recognised.type_.type_name_.to_std_string(nullptr);
            document->close();
        }

        if (!recognised_type.empty() && (recognised_type != "application/octet-stream")) {
            app.data_type.data_type = recognised.type_.type_name_;
            app.uid = find_data_type_handler(regs, recognised_type, 0);
        } else if (conf && conf->mime_detection) {
            LOG_TRACE(SERVICE_APPLIST, "AppList::AppForDocument datatype stubbed with file extension");

            const guest_path ext = path.extension();
            if (!ext.empty()) {
                if (ext == u".swf") {
                    app.data_type.data_type.assign(nullptr, "application/x-shockwave-flash");
                } else {
                    app.data_type.data_type.assign(nullptr, common::uppercase_string(common::ucs2_to_utf8(ext.substr(1))));
                }
            } else {
                app.data_type.data_type.assign(nullptr, "UNK");
            }
        } else {
            LOG_TRACE(SERVICE_APPLIST, "AppList::AppForDocument datatype left empty!");
        }

        if (legacy_level() == APA_LEGACY_LEVEL_OLD) {
            // 6.x/7.0 clients take the UID and the TDataType in separate buffers in slots 1 and 2.
            const bool written = ctx.write_data_to_descriptor_argument<epoc::uid>(1, app.uid)
                && ctx.write_data_to_descriptor_argument<applist_data_type>(2, app.data_type);
            ctx.complete(written ? epoc::error_none : epoc::error_argument);
            return;
        }

        const int result_slot = (legacy_level() == APA_LEGACY_LEVEL_S60V2) ? 1 : 0;
        ctx.complete(ctx.write_data_to_descriptor_argument<applist_app_for_document>(result_slot, app)
            ? epoc::error_none : epoc::error_argument);
    }

    void applist_server::get_app_for_document_by_file_handle(service::ipc_context &ctx) {
        session_ptr fs_target_session = ctx.sys->get_kernel_system()->get<service::session>(*(ctx.get_argument_value<std::int32_t>(2)));
        const std::uint32_t fs_file_handle = *(ctx.get_argument_value<std::uint32_t>(3));
        file *source_file = fsserv->get_file(fs_target_session->unique_id(), fs_file_handle);

        if (!source_file) {
            ctx.complete(epoc::error_argument);
            return;
        }

        get_app_for_document_impl(ctx, source_file->file_name());
    }

    void applist_server::get_app_for_document(service::ipc_context &ctx) {
        // The 6.x-8.0 clients send the filename in slot 0; 7.0s/8.0 take the 272-byte result in slot 1.
        const int filename_slot = (legacy_level() <= APA_LEGACY_LEVEL_S60V2) ? 0 : 2;
        std::optional<guest_path> path = ctx.get_path_argument(filename_slot);
        if (!path.has_value()) {
            ctx.complete(epoc::error_argument);
            return;
        }

        get_app_for_document_impl(ctx, path.value());
    }

    data_recog_result applist_server::recognize_data_impl(common::ro_stream &stream, const guest_path &name) {
        data_recog_result result{};
        const guest_path extension = name.extension();

        // Match the S60 web recognizer. It identifies XHTML as text/html; it
        // does not advertise a separate application/xhtml+xml data type.
        if ((extension == u".html")
            || (extension == u".htm")
            || (extension == u".shtml")
            || (extension == u".shtm")
            || (extension == u".xhtml")) {
            result.type_.type_name_.assign(nullptr, "text/html");
            result.confidence_rating_ = data_recognition_confidence_probable;
            return result;
        }

        if (extension == u".xml") {
            result.type_.type_name_.assign(nullptr, "text/xml");
            result.confidence_rating_ = data_recognition_confidence_probable;
            return result;
        }

        std::uint8_t magic4[4] = { 0, 0, 0, 0 };

        stream.seek(0, common::seek_where::beg);
        stream.read(magic4, 4);

        if ((extension == u".swf")
            || (((magic4[0] == 'F') || (magic4[0] == 'C') || (magic4[0] == 'Z'))
                && (magic4[1] == 'W') && (magic4[2] == 'S'))) {
            result.type_.type_name_.assign(nullptr, "application/x-shockwave-flash");
            result.confidence_rating_ = data_recognition_confidence_probable;
            return result;
        }

        // MP3
        if ((magic4[0] == 0xFF) && ((magic4[1] == 0xFB) || (magic4[1] == 0xF3) || (magic4[1] == 0xF2))) {
            result.type_.type_name_.assign(nullptr, "audio/mpeg");
            result.confidence_rating_ = data_recognition_confidence_probable;
            return result;
        }

        // MP3 ver2
        if ((magic4[0] == 0x49) && (magic4[1] == 0x44) && (magic4[2] == 0x33)) {
            result.type_.type_name_.assign(nullptr, "audio/mpeg");
            result.confidence_rating_ = data_recognition_confidence_probable;
            return result;
        }

        std::uint8_t magic8[8] = { 0, 0, 0, 0, 0, 0, 0, 0 };
        stream.read(magic8, 8);

        // RIFF size occupies bytes 4-7, followed by the WAVE form type.
        if ((memcmp(magic4, "RIFF", 4) == 0) && (memcmp(magic8 + 4, "WAVE", 4) == 0)) {
            result.type_.type_name_.assign(nullptr, "audio/wav");
            result.confidence_rating_ = data_recognition_confidence_certain;
            return result;
        }

        if ((memcmp(magic4, "#!AM", 4) == 0) && (memcmp(magic8, "R\n", 2) == 0)) {
            result.type_.type_name_.assign(nullptr, "audio/amr");
            result.confidence_rating_ = data_recognition_confidence_certain;
            return result;
        }

        if ((memcmp(magic4, "#!AM", 4) == 0) && (memcmp(magic8, "R-WB\n", 5) == 0)) {
            result.type_.type_name_.assign(nullptr, "audio/amr-wb");
            result.confidence_rating_ = data_recognition_confidence_certain;
            return result;
        }

        // Nokia smart messaging ringing tone: one to three command parts, the first ringing-tone programming.
        if ((extension == u".rng") && (magic4[0] >= 1) && (magic4[0] <= 3)
            && ((magic4[1] >> 1) == 0x25)) {
            result.type_.type_name_.assign(nullptr, "application/vnd.nokia.ringing-tone");
            result.confidence_rating_ = data_recognition_confidence_probable;
            return result;
        }

        if (memcmp(magic8, "ftypmp42", 8) == 0) {
            result.type_.type_name_.assign(nullptr, "video/mp4");
            result.confidence_rating_ = data_recognition_confidence_probable;
            return result;
        }

        // Probable, not possible: EPossible is numerically zero, which a client reads
        // as "nothing recognised this" and answers by taking another path entirely.
        result.type_.type_name_.assign(nullptr, "application/octet-stream");
        result.confidence_rating_ = data_recognition_confidence_probable;
        return result;
    }

    void applist_server::recognize_data(service::ipc_context &ctx) {
        std::uint8_t *data = ctx.get_descriptor_argument_ptr(2);
        const std::size_t data_size = ctx.get_argument_data_size(2);
        const std::optional<std::u16string> name = ctx.get_argument_value<std::u16string>(1);

        if (!data && data_size != 0) {
            ctx.complete(epoc::error_argument);
            return;
        }

        std::uint8_t empty_data = 0;
        common::ro_buf_stream stream(data ? data : &empty_data, data_size);
        const data_recog_result result = recognize_data_impl(stream, guest_path(name.value_or(std::u16string())));

        ctx.write_data_to_descriptor_argument<data_recog_result>(0, result);
        ctx.complete(epoc::error_none);
    }

    void applist_server::recognize_data_by_file_handle(service::ipc_context &ctx) {
        session_ptr fs_target_session = ctx.sys->get_kernel_system()->get<service::session>(*(ctx.get_argument_value<std::int32_t>(1)));
        const std::uint32_t fs_file_handle = *(ctx.get_argument_value<std::uint32_t>(2));
        file *source_file = fsserv->get_file(fs_target_session->unique_id(), fs_file_handle);

        if (!source_file) {
            ctx.complete(epoc::error_argument);
            return;
        }

        const std::uint64_t current_pos = source_file->tell();
        ro_file_stream stream_read(source_file);

        const data_recog_result result = recognize_data_impl(stream_read, source_file->file_name());
        source_file->seek(current_pos, file_seek_mode::beg);

        if (result.type_.type_name_.get_length() == 0) {
            LOG_WARN(SERVICE_APPLIST, "File MIME data is not recognizable (filename: {})!", common::ucs2_to_utf8(source_file->file_name()));
            ctx.complete(epoc::error_not_supported);
            return;
        }

        ctx.write_data_to_descriptor_argument<data_recog_result>(0, result);
        ctx.complete(epoc::error_none);
    }

    void applist_server::get_supported_data_types_phase1(service::ipc_context &ctx) {
        common::chunkyseri seri(nullptr, 0, common::SERI_MODE_MEASURE);
        serialize_mime_arrays(seri);

        ctx.complete(static_cast<int>(seri.size()));
    }

    void applist_server::get_supported_data_types_phase2(service::ipc_context &ctx) {
        std::uint8_t *data_ptr = ctx.get_descriptor_argument_ptr(0);
        std::size_t data_max_size = ctx.get_argument_max_data_size(0);

        if (!data_ptr || !data_max_size) {
            ctx.complete(epoc::error_argument);
            return;
        }

        common::chunkyseri seri(nullptr, data_max_size, common::SERI_MODE_MEASURE);
        serialize_mime_arrays(seri);

        if (seri.size() > data_max_size) {
            ctx.complete(epoc::error_overflow);
            return;
        }

        seri = common::chunkyseri(data_ptr, data_max_size, common::SERI_MODE_WRITE);
        serialize_mime_arrays(seri);

        ctx.set_descriptor_argument_length(0, static_cast<std::uint32_t>(seri.size()));
        ctx.complete(epoc::error_none);
    }

    void applist_server::get_capability(service::ipc_context &ctx) {
        const epoc::uid app_uid = *ctx.get_argument_value<epoc::uid>(1);
        apa_app_registry *reg = get_registration(app_uid);

        if (!reg) {
            ctx.complete(epoc::error_not_found);
            return;
        }

        ctx.write_data_to_descriptor_argument<apa_capability>(0, reg->caps, nullptr, true);
        ctx.complete(epoc::error_none);
    }

    void applist_server::get_app_executable_name_given_app_uid(service::ipc_context &ctx) {
        std::optional<epoc::uid> app_uid = ctx.get_argument_value<epoc::uid>(2);

        if (!app_uid.has_value()) {
            ctx.complete(epoc::error_argument);
            return;
        }

        get_app_executable_name(ctx, *app_uid);
    }

    void applist_server::get_app_executable_name_given_document(service::ipc_context &ctx) {
        const auto name = ctx.get_argument_value<std::u16string>(2);
        auto *data = ctx.get_descriptor_argument_ptr(3);
        const auto size = ctx.get_argument_data_size(3);
        if (!name || (!data && size != 0)) {
            ctx.complete(epoc::error_argument);
            return;
        }

        std::uint8_t empty = 0;
        common::ro_buf_stream stream(data ? data : &empty, size);
        auto recognised = recognize_data_impl(stream, guest_path(*name));
        get_app_executable_name(ctx, find_data_type_handler(regs, recognised.type_.type_name_.to_std_string(nullptr), 0));
    }

    void applist_server::get_app_executable_name(service::ipc_context &ctx, epoc::uid app_uid) {
        auto executable_map_result = uids_app_to_executable.find(app_uid);
        if (executable_map_result != uids_app_to_executable.end()) {
            const bool written = ctx.write_arg(0, kernel::BRIDAGED_EXECUTABLE_NAME)
                && ctx.write_arg(1, executable_map_result->second);
            ctx.complete(written ? 0 : epoc::error_bad_descriptor);
            
            return;
        }

        apa_app_registry *reg = get_registration(app_uid);

        if (!reg) {
            ctx.complete(epoc::error_not_found);
            return;
        }

        // Native apps leave slot 0 empty; completion carries the opaque-data length.
        ctx.complete(ctx.write_arg(1, reg->mandatory_info.app_path.to_std_string(nullptr))
            ? 0 : epoc::error_bad_descriptor);
    }

    applist_session::applist_session(service::typical_server *svr, kernel::uid client_ss_uid, epoc::version client_ver)
        : typical_session(svr, client_ss_uid, client_ver)
        , filter_method_(APP_FILTER_NONE) {
    }

    void applist_session::set_list_change_notify(service::ipc_context &ctx) {
        if (!list_change_notify_.empty()) {
            ctx.complete(epoc::error_in_use);
            return;
        }

        // Registries are scanned synchronously, so no scan is ever impending when a client asks.
        std::optional<std::int32_t> complete_if_no_scan = ctx.get_argument_value<std::int32_t>(0);
        if (complete_if_no_scan && complete_if_no_scan.value()) {
            ctx.complete(epoc::error_none);
            return;
        }

        list_change_notify_ = epoc::notify_info(ctx.msg->request_sts, ctx.msg->own_thr);
    }

    void applist_session::cancel_list_change_notify(service::ipc_context &ctx) {
        list_change_notify_.complete(epoc::error_cancel);
        ctx.complete(epoc::error_none);
    }

    void applist_session::get_filtered_apps_by_flags(service::ipc_context &ctx) {
        std::optional<std::uint32_t> screen_mode = ctx.get_argument_value<std::uint32_t>(0);
        std::optional<std::uint32_t> flags_mask = ctx.get_argument_value<std::uint32_t>(1);
        std::optional<std::uint32_t> flags_value = ctx.get_argument_value<std::uint32_t>(2);
    
        if (!screen_mode.has_value() || !flags_mask.has_value() || !flags_value.has_value()) {
            ctx.complete(epoc::error_argument);
            return;
        }

        filter_method_ = APP_FILTER_BY_FLAGS;
        flags_mask_ = flags_mask.value();
        flags_match_value_ = flags_value.value();
        requested_screen_mode_ = screen_mode.value();
        current_index_ = 0;

        ctx.complete(epoc::error_none);
    }

    void applist_session::init_server_applist(service::ipc_context &ctx) {
        // RApaLsSession::GetServerApps is a "call to initialize" request: the completion code is
        // the number of server applications that implement the requested service, and the client
        // then walks them with GetNextApp. EKA2L1 does not model app services, so the truthful
        // answer is an empty list. Answering is mandatory - leaving the request unanswered hangs
        // the caller's synchronous SendReceive, which is how the AIW provider froze Search.
        filter_method_ = APP_FILTER_NONE;
        current_index_ = 0;

        ctx.complete(0);
    }

    void applist_session::get_next_app(service::ipc_context &ctx) {
        if (filter_method_ == APP_FILTER_NONE) {
            ctx.complete(epoc::error_not_ready);
            return;
        }

        auto &registries = server<applist_server>()->regs;
        for (; current_index_ < registries.size(); current_index_++) {
            if (!registries[current_index_].supports_screen_mode(requested_screen_mode_)) {
                continue;
            }
            
            if (filter_method_ == APP_FILTER_BY_FLAGS) {
                if ((registries[current_index_].caps.flags & flags_mask_) == flags_match_value_) {
                    ctx.write_data_to_descriptor_argument<apa_app_info>(1, registries[current_index_].mandatory_info);
                    ctx.complete(epoc::error_none);

                    current_index_++;

                    return;
                }
            }
        }

        ctx.complete(epoc::error_not_found);
    }

    // Every dispatched request must be answered. An unknown opcode used to be logged and then
    // dropped, which leaves the client's synchronous SendReceive pending forever - the guest has
    // no timeout and simply freezes. Symbian answers an unimplemented opcode with
    // KErrNotSupported, so do the same and name the caller to make the next gap easy to find.

    void applist_session::fetch(service::ipc_context *ctx) {
        const int llevel = server<applist_server>()->legacy_level();
        if (llevel == APA_LEGACY_LEVEL_OLD) {
            switch (ctx->msg->function) {
            case applist_request_oldarch_app_info:
                server<applist_server>()->get_app_info(*ctx);
                break;

            case applist_request_oldarch_start_app:
                server<applist_server>()->launch_app(*ctx, true);
                break;

            case applist_request_oldarch_is_program:
                server<applist_server>()->is_program(*ctx);
                break;

            case applist_request_oldarch_app_for_document:
                server<applist_server>()->get_app_for_document(*ctx);
                break;

            case applist_request_oldarch_app_icon_by_uid_and_size:
                server<applist_server>()->get_app_icon(*ctx);
                break;

            case applist_request_oldarch_get_app_icon_sizes:
                server<applist_server>()->get_app_icon_sizes(*ctx);
                break;

            default:
                LOG_ERROR(SERVICE_APPLIST, "Unimplemented applist opcode {}", ctx->msg->function);
                ctx->complete(epoc::error_not_supported);
                break;
            }
        } else if (llevel == APA_LEGACY_LEVEL_S60V2) {
            switch (ctx->msg->function) {
            case applist_request_s60v2_app_for_document:
                server<applist_server>()->get_app_for_document(*ctx);
                break;

            case applist_request_s60v2_app_info:
                server<applist_server>()->get_app_info(*ctx);
                break;

            case applist_request_s60v2_app_icon_by_uid_and_size:
                server<applist_server>()->get_app_icon(*ctx);
                break;

            default:
                LOG_ERROR(SERVICE_APPLIST, "Unimplemented applist opcode {}", ctx->msg->function);
                ctx->complete(epoc::error_not_supported);
                break;
            }
        } else if (llevel == APA_LEGACY_LEVEL_TRANSITION) {
            switch (ctx->msg->function) {
            case applist_request_get_app_type:
                server<applist_server>()->get_app_type(*ctx);
                break;

            case applist_request_trans_app_info:
                server<applist_server>()->get_app_info(*ctx);
                break;

            case applist_request_trans_app_capability:
                server<applist_server>()->get_capability(*ctx);
                break;

            case applist_request_trans_app_icon_filename:
                server<applist_server>()->get_app_icon_file_name(*ctx);
                break;

            case applist_request_trans_app_info_provide_by_reg_file:
                server<applist_server>()->app_info_provided_by_reg_file(*ctx);
                break;

            case applist_request_trans_app_icon_by_uid_and_size:
                server<applist_server>()->get_app_icon(*ctx);
                break;

            case applist_request_trans_start_app_without_returning_thread_id:
                server<applist_server>()->launch_app(*ctx, false);
                break;

            case applist_request_notify_on_data_mapping_change:
                // Newarch opcode used by FP2 Menu even though the session level is
                // classified as transition. Keep it pending like the real server.
                break;

            case applist_request_cancel_request_notify_on_data_mapping_change:
                ctx->complete(epoc::error_cancel);
                break;

            case applist_request_register_non_native_app_type:
            case applist_request_deregister_non_native_app_type:
                // WidgetRegistry probes this during Menu construction. No non-native
                // app type is registered in this HLE, so acknowledge the no-op.
                ctx->complete(epoc::error_none);
                break;

            default:
                LOG_ERROR(SERVICE_APPLIST, "Unimplemented applist opcode 0x{:X}", ctx->msg->function);
                ctx->complete(epoc::error_not_supported);
                break;
            }
        } else {
            switch (ctx->msg->function) {
            case applist_request_get_app_type:
                server<applist_server>()->get_app_type(*ctx);
                break;

            case applist_request_get_default_screen_number:
                server<applist_server>()->default_screen_number(*ctx);
                break;

            case applist_request_app_language:
                server<applist_server>()->app_language(*ctx);
                break;

            case applist_request_app_count:
                server<applist_server>()->app_count(*ctx);
                break;

            case applist_request_rule_based_launching:
                server<applist_server>()->is_accepted_to_run(*ctx);
                break;

            case applist_request_app_info:
                server<applist_server>()->get_app_info(*ctx);
                break;

            case applist_request_app_capability:
                server<applist_server>()->get_capability(*ctx);
                break;

            case applist_request_app_icon_filename:
                server<applist_server>()->get_app_icon_file_name(*ctx);
                break;

            case applist_request_get_executable_name_if_non_native:
                server<applist_server>()->get_native_executable_name_if_non_native(*ctx);
                break;

            case applist_request_app_info_provide_by_reg_file:
                server<applist_server>()->app_info_provided_by_reg_file(*ctx);
                break;

            case applist_request_app_icon_by_uid_and_size:
                server<applist_server>()->get_app_icon(*ctx);
                break;

            case applist_request_app_icon_by_uid:
                server<applist_server>()->get_app_icon(*ctx, true);
                break;

            case applist_request_preferred_buf_size:
                server<applist_server>()->get_preferred_buf_size(*ctx);
                break;

            case applist_request_notify_on_data_mapping_change:
                // Data mapping never changes in this emulator. Leave the async
                // notification pending instead of returning immediately (an
                // immediate completion makes Menu treat the list as changed and
                // abort its icon population).
                break;

            case applist_request_cancel_request_notify_on_data_mapping_change:
                ctx->complete(epoc::error_cancel);
                break;

            case applist_request_register_non_native_app_type:
            case applist_request_deregister_non_native_app_type:
                ctx->complete(epoc::error_none);
                break;

            case applist_request_app_for_document:
                server<applist_server>()->get_app_for_document(*ctx);
                break;

            case applist_request_app_for_data_type:
                server<applist_server>()->get_app_for_data_type(*ctx);
                break;

            case applist_request_app_for_document_passed_by_file_handle:
                server<applist_server>()->get_app_for_document_by_file_handle(*ctx);
                break;

            case applist_request_recognize_data:
                server<applist_server>()->recognize_data(*ctx);
                break;

            case applist_request_recognize_data_passed_by_file_handle:
                server<applist_server>()->recognize_data_by_file_handle(*ctx);
                break;

            case applist_request_get_executable_name_given_app_uid:
                server<applist_server>()->get_app_executable_name_given_app_uid(*ctx);
                break;

            case applist_request_get_executable_name_given_document:
                server<applist_server>()->get_app_executable_name_given_document(*ctx);
                break;

            case applist_request_get_data_types_phase1:
                server<applist_server>()->get_supported_data_types_phase1(*ctx);
                break;
                
            case applist_request_get_data_types_phase2:
                server<applist_server>()->get_supported_data_types_phase2(*ctx);
                break;

            case applsit_request_init_attr_filtered_list:
                get_filtered_apps_by_flags(*ctx);
                break;

            case applist_request_get_next_app:
                get_next_app(*ctx);
                break;

            case applist_request_init_server_applist:
                init_server_applist(*ctx);
                break;

            case applist_request_get_ownership_infos:
                server<applist_server>()->get_app_owned_files(*ctx);
                break;

            case applist_request_get_app_icon_sizes:
                server<applist_server>()->get_app_icon_sizes(*ctx, true);
                break;

            case applist_request_set_notify:
                set_list_change_notify(*ctx);
                break;

            case applist_request_cancel_notify:
                cancel_list_change_notify(*ctx);
                break;

            // Registries are scanned before any guest process runs, so the first scan is
            // always complete already and the observer is satisfied as it registers.
            case applist_request_register_list_population_complete_observer:
            case applist_request_cancel_list_population_complete_observer:
                ctx->complete(epoc::error_none);
                break;

            default:
                LOG_ERROR(SERVICE_APPLIST, "Unimplemented applist opcode 0x{:X}", ctx->msg->function);
                ctx->complete(epoc::error_not_supported);
                break;
            }
        }
    }

    bool apa_app_registry::supports_screen_mode(const int mode_num) {
        if (mode_num < 0) {
            return true;
        }

        if (view_datas.size() == 0) {
            return (mode_num == 0);
        }

        for (std::size_t i = 0; i < view_datas.size(); i++) {
            if (view_datas[i].screen_mode_ == mode_num) {
                return true;
            }
        }

        return false;
    }

    void apa_app_registry::get_launch_parameter(guest_path &native_executable_path, epoc::apa::command_line &args) {
        const guest_path app_path(mandatory_info.app_path.to_std_string(nullptr));

        if (caps.flags & apa_capability::built_as_dll) {
            native_executable_path = guest_path(APA_APP_RUNNER);
        } else {
            native_executable_path = guest_path(mandatory_info.app_path.to_std_string(nullptr));
        }

        args.document_name_ = app_path.filename().with_extension(u"").utf16();
        args.executable_path_ = app_path;
        args.default_screen_number_ = default_screen_number;
    }

    static constexpr std::uint8_t ENVIRONMENT_SLOT_MAIN = 1;

    bool applist_server::launch_app(const guest_path &exe_path, const std::u16string &cmd, kernel::uid *thread_id,
                                    kernel::process *requester, const epoc::uid known_uid, std::function<void(kernel::process*)> app_exit_callback,
                                    const std::string *environment_main) {
        static constexpr std::size_t MINIMAL_LAUNCH_STACK_SIZE = 0x10000;
        static constexpr std::size_t MINIMAL_LAUNCH_STACK_SIZE_S3 = 0x80000;

        // Some S^3 and other OS apps has very low stack size for some reason. So we replace the stack size if it's too low
        // Note that on the actual source code, app is launched with possible stack override
        // For reference: see variable KMinApplicationStackSize and this line at file:
        // https://github.com/SymbianSource/oss.FCL.sf.mw.appsupport/blob/master/appfw/apparchitecture/apgrfx/apgstart.cpp#L164
        // Value of S^3 is based on the proud Doodle Farm (for some reason using 0.3mb of stack in a single function when in EXE it ask for 0.1mb)
        process_ptr pr = kern->spawn_new_process(exe_path, (legacy_level() < APA_LEGACY_LEVEL_MORDEN) ? cmd : u"",
            0, (kern->get_epoc_version() >= epocver::epoc95) ? MINIMAL_LAUNCH_STACK_SIZE_S3 : MINIMAL_LAUNCH_STACK_SIZE);

        if (!pr) {
            return false;
        }

        // Symbian 9.1 reads the command line from process environment slot 1.
        if (environment_main && !environment_main->empty()) {
            pr->set_arg_slot(ENVIRONMENT_SLOT_MAIN, reinterpret_cast<std::uint8_t *>(
                const_cast<char *>(environment_main->data())), environment_main->length());
        }

        if (thread_id)
            *thread_id = pr->get_primary_thread()->unique_id();

        if (requester) {
            requester->add_child_process(pr);
        }

        if (app_exit_callback) {
            guest_path app_directory;
            if (legacy_level() < APA_LEGACY_LEVEL_MORDEN) {
                if (auto *reg = get_registration(known_uid)) {
                    app_directory = guest_path(reg->mandatory_info.app_path.to_std_string(nullptr)).parent();
                }
            }
            pr->logon([app_exit_callback, app_directory, this](kernel::process *pr) {
                // Write down why the app went away before the frontend reacts. The Android
                // frontend kills the whole host process from this callback, so trace lines still
                // sitting in the spdlog buffer never reach the log file and the exit reason is
                // lost; debug level forces the flush.
                LOG_DEBUG(SERVICE_APPLIST, "Emulated app process {} exited with type {}, category {}, reason 0x{:X}",
                    pr->name(), static_cast<int>(pr->get_exit_type()), common::ucs2_to_utf8(pr->get_exit_category()), pr->get_exit_reason());

                auto child_processes = pr->get_child_processes();

                // Handle case where a subsequence UI process is spawned
                if (!child_processes.empty()) {
                    bool deferred_exit = false;

                    for (auto &child : child_processes) {
                        if (child->get_exit_type() == kernel::entity_exit_type::pending) {
                            auto pid = child->get_uid();

                            // EKA1 application DLLs can hand off to an unregistered EXE in their own directory.
                            const bool bundled_executable = !app_directory.empty()
                                && app_directory == file_directory(child->get_exe_path(), true);
                            if (get_registration(pid) || bundled_executable) {
                                child->logon([app_exit_callback](kernel::process *pr) {
                                    app_exit_callback(pr);
                                });

                                deferred_exit = true;
                            }
                        }
                    }

                    if (!deferred_exit) {
                        app_exit_callback(pr);
                    }
                } else {
                    app_exit_callback(pr);
                }
            });
        }

        if ((kern->get_epoc_version() < epocver::eka2) && known_uid) {
            kernel::process_uid_type current_uid_type = pr->get_uid_type();
            std::get<2>(current_uid_type) = known_uid;

            pr->set_uid_type(current_uid_type);
        }

        return kern->run_after_boot_servers(pr);
    }

    bool applist_server::launch_app(apa_app_registry &registry, epoc::apa::command_line &parameter, kernel::uid *thread_id,
                                    std::function<void(kernel::process*)> app_exit_callback) {
        // OPL game check
        io_system *io = sys->get_io_system();
        symfile app_file = io->open_file(eka2l1::guest_path{registry.mandatory_info.app_path.to_std_string(nullptr)}, READ_MODE | BIN_MODE);

        if (app_file != nullptr) {
            static constexpr std::uint32_t OPL_APP_UID2 = 0x100055C1;
            static constexpr std::uint32_t OPL_LAUNCHER_UID = 0x10005D2E;

            std::uint32_t uid = 0;
            if (app_file->read_file(4, &uid, 1, 4) == 4) {
                if (uid == OPL_APP_UID2) {
                    std::u16string processed_app_path(registry.mandatory_info.app_path.to_std_string(nullptr));
                    if (processed_app_path.find_first_of(' ') != std::string::npos) {
                        processed_app_path.insert(processed_app_path.begin(), u'\"');
                        processed_app_path += u'\"';
                    }

                    // Put our app path in tail end
                    epoc::apa::command_line new_parameter = parameter;
                    new_parameter.tail_end_.resize((processed_app_path.length() + 1) * 2);

                    // OPL command: run no IPC
                    static constexpr std::uint8_t OPL_COMMAND_RUN_NO_IPC = 82;

                    new_parameter.tail_end_[0] = 0x00;
                    new_parameter.tail_end_[1] = OPL_COMMAND_RUN_NO_IPC;

                    std::memcpy(new_parameter.tail_end_.data() + 2, processed_app_path.data(), new_parameter.tail_end_.length());

                    apa_app_registry *launcher_reg = get_registration(OPL_LAUNCHER_UID);
                    if (!launcher_reg) {
                        LOG_ERROR(SERVICE_APPLIST, "OPL is not installed! Please install it!");
                        return false;
                    }

                    // Launch the OPL launcher
                    return launch_app(*launcher_reg, new_parameter, thread_id, app_exit_callback);
                }
            }
        }

        guest_path executable_to_run;
        registry.get_launch_parameter(executable_to_run, parameter);

        const bool oldarch = (legacy_level() < APA_LEGACY_LEVEL_MORDEN);

        std::u16string apacmddat = parameter.to_string(oldarch);
        std::string environment_main;

        if (!oldarch && (kern->get_epoc_version() == epocver::epoc91)) {
            epoc::apa::command_line environment_parameter = parameter;
            environment_parameter.launch_cmd_ = epoc::apa::command_run;
            environment_parameter.document_name_.clear();

            environment_main = environment_parameter.to_buffer();
        }

        return launch_app(executable_to_run, apacmddat, thread_id, nullptr, registry.mandatory_info.uid, app_exit_callback,
            environment_main.empty() ? nullptr : &environment_main);
    }

    std::optional<apa_app_masked_icon_bitmap> applist_server::get_icon(apa_app_registry &registry, const std::size_t index) {
        epoc::bitwise_bitmap *real_bmp = nullptr;
        epoc::bitwise_bitmap *real_mask_bmp = nullptr;

        if (index >= registry.app_icons.size() / 2) {
            return std::nullopt;
        }

        if (registry.app_icons[index * 2].bmp_)
            real_bmp = registry.app_icons[index * 2].bmp_->bitmap_;
        else
            real_bmp = eka2l1::ptr<epoc::bitwise_bitmap>(registry.app_icons[index * 2].bmp_rom_addr_).get(sys->get_memory_system());

        if (!real_bmp) {
            return std::nullopt;
        }

        if (registry.app_icons[index * 2 + 1].bmp_)
            real_mask_bmp = registry.app_icons[index * 2 + 1].bmp_->bitmap_;
        else
            real_mask_bmp = eka2l1::ptr<epoc::bitwise_bitmap>(registry.app_icons[index * 2 + 1].bmp_rom_addr_).get(sys->get_memory_system());

        return std::make_optional(std::make_pair(real_bmp, real_mask_bmp));
    }

    std::optional<apa_app_masked_icon_bitmap> applist_server::get_icon_by_size(apa_app_registry &registry, const eka2l1::vec2 &size) {
        const std::size_t pair_count = registry.app_icons.size() / 2;
        std::optional<apa_app_masked_icon_bitmap> chosen;

        for (std::size_t i = 0; i < pair_count; i++) {
            std::optional<apa_app_masked_icon_bitmap> candidate = get_icon(registry, i);

            if (candidate.has_value() && (candidate->first->header_.size_pixels == size)) {
                chosen = candidate;
            }
        }

        if (chosen.has_value()) {
            return chosen;
        }

        const std::int64_t wanted_area = static_cast<std::int64_t>(size.x) * size.y;
        std::int64_t smallest_diff = 0;

        for (std::size_t i = 0; i < pair_count; i++) {
            std::optional<apa_app_masked_icon_bitmap> candidate = get_icon(registry, i);

            if (!candidate.has_value()) {
                continue;
            }

            const eka2l1::vec2 candidate_size = candidate->first->header_.size_pixels;
            const std::int64_t diff = wanted_area - static_cast<std::int64_t>(candidate_size.x) * candidate_size.y;

            if ((diff >= 0) && (!chosen.has_value() || (diff < smallest_diff))) {
                smallest_diff = diff;
                chosen = candidate;
            }
        }

        return chosen;
    }

    std::optional<apa_app_masked_icon_bitmap> applist_server::get_list_icon(apa_app_registry &registry) {
        // S60 AIFs distinguish list and context icons by size, not by pair order.
        static const eka2l1::vec2 LEGACY_LIST_ICON_SIZE(42, 29);

        if (registry.rsc_path.has_extension(u".aif")) {
            std::optional<apa_app_masked_icon_bitmap> icon = get_icon_by_size(registry, LEGACY_LIST_ICON_SIZE);

            if (icon.has_value()) {
                return icon;
            }
        }

        // Preserve host launcher icons when no legacy list size fits or the resource is not an AIF.
        return get_icon(registry, 0);
    }

    void applist_server::add_app_uid_to_host_launch_name(const epoc::uid app_uid, const std::u16string &host_launch_name) {
        uids_app_to_executable.emplace(app_uid, host_launch_name);
    }
}
