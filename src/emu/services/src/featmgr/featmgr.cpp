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

#include <common/log.h>

#include <services/context.h>
#include <services/featmgr/featmgr.h>
#include <services/featmgr/op.h>
#include <system/epoc.h>
#include <utils/des.h>
#include <utils/err.h>
#include <vfs/vfs.h>

#include <map>
#include <set>

namespace eka2l1 {
    featmgr_server::featmgr_server(system *sys)
        : service::server(sys->get_kernel_system(), sys, nullptr, "!FeatMgrServer", true) {
        REGISTER_IPC(featmgr_server, feature_supported, EFeatMgrFeatureSupported, "FeatMgr::FeatureSupported");
    }

    enum feature_id : epoc::uid {
        feature_id_opengl_es_3d_api = 10,
        feature_id_svgt = 77,
        feature_id_side_volume_key = 207,
        feature_id_pen = 410,
        feature_id_vibra = 411,
        feature_id_korean = 180,
        feature_id_japanese = 1080,
        feature_id_thai = 1081,
        feature_id_chinese = 1096,
        feature_id_flash_lite_viewer = 1145,
        feature_id_flash_lite_browser_plugin = 1146,
        feature_id_pen_calibration = 1658,
        feature_id_tactile_feedback = 1718,
        feature_id_help = 1012
    };

    void featmgr_server::do_feature_scanning(system *sys) {
        // TODO: There is a lot of features.
        // See in here: https://github.com/SymbianSource/oss.FCL.sf.os.deviceplatformrelease/blob/master/foundation_system/sf_config/config/inc/publicruntimeids.hrh

        // 1. We always welcome rendering with OpenGL ES and Flash
        enable_features.push_back(feature_id_opengl_es_3d_api);
        enable_features.push_back(feature_id_flash_lite_viewer);
        enable_features.push_back(feature_id_side_volume_key);
        enable_features.push_back(feature_id_pen);
        enable_features.push_back(feature_id_vibra);
        enable_features.push_back(feature_id_pen_calibration);

        // Every S60 device ships the help application, and AVKON adjusts a menu pane
        // depending on whether it is there. A ROM's featreg.cfg is usually near-empty
        // here, so anything not listed reads as unsupported: the Calculator's Options
        // menu then panics with EIKCOCTL 8 instead of opening.
        enable_features.push_back(feature_id_help);

        // Browser-hosted Flash Lite is a separate feature from the standalone viewer
        // below, so report it only when the ROM carries the browser plug-in itself.
        if (sys->get_io_system()->exist(eka2l1::guest_path{u"z:\\sys\\bin\\npflashlite.dll"})) {
            enable_features.push_back(feature_id_flash_lite_browser_plugin);
        }

        // 2. Are we welcoming SVG? Check for OpenVG, cause it should be there if this feature is available
        if (sys->get_io_system()->exist(eka2l1::guest_path{u"z:\\sys\\bin\\libopenvg.dll"})) {
            enable_features.push_back(feature_id_svgt);
        }

        // 3. Check for system language. User have responsibility to be honest :D
        // I like automatic detection, but it's not really easy thogh
        switch (sys->get_system_language()) {
        case language::zh: {
            enable_features.push_back(feature_id_chinese);
            break;
        }

        case language::jp: {
            enable_features.push_back(feature_id_japanese);
            break;
        }

        case language::ko: {
            enable_features.push_back(feature_id_korean);
            break;
        }

        case language::th: {
            enable_features.push_back(feature_id_thai);
            break;
        }

        default:
            break;
        }

        // 4: Add stuff you like here.
    }

    bool featmgr_server::load_featmgr_configs(io_system *io) {
        symfile cfg_file = io->open_file(eka2l1::guest_path{u"Z:\\private\\102744CA\\featreg.cfg"}, READ_MODE | BIN_MODE);

        if (!cfg_file) {
            LOG_WARN(SERVICE_FEATMGR, "Feature registration config file not present!");
            return false;
        }

        featmgr_config_header header;
        cfg_file->read_file(&header, 1, sizeof(featmgr_config_header));

        // Check magic header
        if (strncmp(header.magic, "feat", 4) != 0) {
            return false;
        }

        {
            featmgr_config_entry temp_entry;

            for (uint32_t i = 0; i < header.num_entry; i++) {
                cfg_file->read_file(&temp_entry, 1, sizeof(featmgr_config_entry));

                if (temp_entry.info > 0) {
                    enable_features.push_back(temp_entry.uid);
                }
            }
        }

        {
            featmgr_config_range temp_range;

            for (uint32_t i = 0; i < header.num_range; i++) {
                cfg_file->read_file(&temp_range, 1, sizeof(featmgr_config_entry));
                enable_feature_ranges.push_back(temp_range);
            }
        }

        return true;
    }

    void featmgr_server::load_feature_data_files(io_system *io) {
        // Feature Manager server data (S60 3.2+): "feat" header, then (uid, flags, data) entries and uid ranges.
        static constexpr std::uint32_t FEATURE_FILE_TYPE = 0x74616566;
        static constexpr std::uint32_t FEATURE_FILE_VERSION_AND_FLAGS = 1;
        static constexpr std::uint32_t FEATURE_FLAG_SUPPORTED = 1 << 0;
        static constexpr std::uint32_t FEATURE_FLAG_BLACKLISTED = 1 << 3;
        static constexpr std::uint32_t FEATURE_FLAG_UNINITIALIZED = 1 << 4;

        auto dir = io->open_dir(eka2l1::guest_path{u"Z:\\private\\10205054\\feature*"}, {}, io_attrib_include_file);
        if (!dir) {
            return;
        }

        // The order of the names decides which file is the later one.
        std::set<eka2l1::guest_path> paths;
        while (std::optional<entry_info> info = dir->get_next_entry()) {
            paths.insert(info->full_path);
        }

        // An entry replaces the one of an earlier file, unless that one is blacklisted.
        std::map<epoc::uid, std::uint32_t> features;

        for (const eka2l1::guest_path &path : paths) {
            symfile data_file = io->open_file(path, READ_MODE | BIN_MODE);
            if (!data_file) {
                continue;
            }

            std::uint32_t header[4] = {};
            if ((data_file->read_file(header, sizeof(header), 1) != sizeof(header)) || (header[0] != FEATURE_FILE_TYPE)
                || (header[1] != FEATURE_FILE_VERSION_AND_FLAGS)) {
                continue;
            }

            for (std::uint32_t i = 0; i < header[2]; i++) {
                std::uint32_t entry[3] = {};
                if (data_file->read_file(entry, sizeof(entry), 1) != sizeof(entry)) {
                    break;
                }
                const auto [feature, added] = features.try_emplace(entry[0], entry[1]);
                if (!added && !(feature->second & FEATURE_FLAG_BLACKLISTED)) {
                    feature->second = entry[1];
                }
            }

            for (std::uint32_t i = 0; i < header[3]; i++) {
                featmgr_config_range range;
                if (data_file->read_file(&range, sizeof(range), 1) != sizeof(range)) {
                    break;
                }
                enable_feature_ranges.push_back(range);
            }
        }

        for (const auto &[uid, flags] : features) {
            if ((flags & (FEATURE_FLAG_SUPPORTED | FEATURE_FLAG_UNINITIALIZED)) == FEATURE_FLAG_SUPPORTED) {
                enable_features.push_back(uid);
            } else {
                disable_features.insert(uid);
            }
        }
    }

    void featmgr_server::load_features(system *sys) {
        if (config_loaded) {
            return;
        }

        if (!load_featmgr_configs(sys->get_io_system())) {
            LOG_ERROR(SERVICE_FEATMGR, "Error loading feature manager server config!");
        }

        load_feature_data_files(sys->get_io_system());
        do_feature_scanning(sys);
        std::sort(enable_features.begin(), enable_features.end());

        config_loaded = true;
    }

    bool featmgr_server::is_feature_supported(system *sys, const epoc::uid feature_id) {
        load_features(sys);

        if (std::binary_search(enable_features.begin(), enable_features.end(), feature_id)) {
            return true;
        }

        // The ranges only speak for features that no entry mentions.
        if (disable_features.count(feature_id)) {
            return false;
        }

        for (const auto &feature_range : enable_feature_ranges) {
            if ((feature_range.low_uid <= feature_id) && (feature_id <= feature_range.high_uid)) {
                return true;
            }
        }

        return false;
    }

    void featmgr_server::feature_supported(service::ipc_context &ctx) {
        epoc::uid feature_id = 0;

        // NOTE: Newer version of this server use TFeatureEntry struct. Care about this note when this server
        // mess things up.
        if (ctx.sys->get_symbian_version_use() >= epocver::epoc95) {
            std::optional<feature_entry> entry = ctx.get_argument_data_from_descriptor<feature_entry>(0);
            if (!entry.has_value()) {
                ctx.complete(epoc::error_argument);
                return;
            }

            feature_id = entry->feature_id_;
        } else {
            feature_id = *ctx.get_argument_value<epoc::uid>(0);
        }

        const int result = is_feature_supported(ctx.sys, feature_id) ? 1 : 0;
        ctx.write_data_to_descriptor_argument(1, result);
        ctx.complete(epoc::error_none);
    }
}
