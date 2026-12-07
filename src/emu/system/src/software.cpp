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

#include <common/path_types.h>
#include <system/software.h>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <map>
#include <vector>

#include <common/buffer.h>
#include <common/dynamicfile.h>
#include <common/fileutils.h>
#include <common/ini.h>
#include <common/log.h>
#include <common/path.h>
#include <common/pystr.h>

#include <optional>

namespace eka2l1::loader {
    static bool determine_rpkg_symbian_version_through_platform_file(const host_path &extracted_path, epocver &ver) {
        const host_path platform_ini_path(extracted_path.resolve_guest(eka2l1::guest_path::from_utf8("resource\\versions\\platform.txt")));
        common::ini_file platform_ini;

        if (platform_ini.load(platform_ini_path) != 0) {
            LOG_ERROR(SYSTEM, "Unable to load platform.txt in Z:\\Resources\\Versions.");
            return false;
        }

        // Parse the SIS
        std::uint8_t major = 9;
        std::uint8_t minor = 4;

        auto major_node = platform_ini.find("SymbianOSMajorVersion");
        auto minor_node = platform_ini.find("SymbianOSMinorVersion");

        if (major_node && minor_node) {
            major = major_node->get_as<common::ini_pair>()->get<common::ini_value>(0)->get_as_native<std::uint8_t>();
            minor = minor_node->get_as<common::ini_pair>()->get<common::ini_value>(0)->get_as_native<std::uint8_t>();

            switch (major) {
            case 5: {
                // TODO: Separation
                ver = epocver::epocu6;
                break;
            }

            case 6: {
                ver = epocver::epoc6;
                break;
            }

            case 9: {
                switch (minor) {
                case 1: {
                    ver = epocver::epoc91;
                    break;
                }

                case 3: {
                    // Note: This should be detected through SIS!
                    ver = epocver::epoc93fp2;
                    break;
                }

                case 4: {
                    ver = epocver::epoc94;
                    break;
                }

                case 5: {
                    ver = epocver::epoc95;
                    break;
                }
                }

                break;
            }

            case 100:
            case 101: {
                ver = epocver::epoc10;
                break;
            }

            default: {
                LOG_WARN(SYSTEM, "Unsupport Symbian version {}, will default to 9.4", major, minor);
                break;
            }
            }
        } else {
            LOG_ERROR(SYSTEM, "Symbian platform.txt found, but one of two needed nodes weren't present");
            LOG_ERROR(SYSTEM, "SymbianOSMajorVersion and SymbianOSMinorVersion. Report to developers for investigation.");
        }

        return true;
    }

    static std::optional<epocver> get_epocver_through_sis_name_version(const int major, const int minor) {
        switch (major) {
        case 5:
            if (minor == 0)
                return epocver::epoc94;
            else if (minor < 3)
                return epocver::epoc95;
            else
                return epocver::epoc10;

        case 3:
            if (minor == 0) {
                return epocver::epoc91;
            }

            if (minor == 1) {
                return epocver::epoc93fp1;
            }

            return epocver::epoc93fp2;

        case 2:
            // S60 2nd Ed (v2.0) and FP1 (v2.1) run Symbian OS 7.0s; FP2 (v2.6) moved to 8.0a.
            if (minor < 6)
                return epocver::epoc7;
            else if (minor < 8)
                return epocver::epoc80;
            else if (minor == 8)
                return epocver::epoc81a;
            else
                return epocver::epoc81b;

        case 1:
            return epocver::epoc6;

        case 0:
            return epocver::epocu6;

        default:
            break;
        }

        return std::nullopt;
    }

    static bool determine_rpkg_symbian_version_through_series60_sis(const host_path &extracted_path, epocver &ver) {
        host_path sis_path(extracted_path.resolve_guest(eka2l1::guest_path::from_utf8("system\\install\\")));

        auto directory = common::make_directory_iterator(sis_path, "series60v*.sis");
        if (!directory) {
            return false;
        }

        common::dir_entry entry;

        bool found = false;

        while (directory->next_entry(entry) >= 0) {
            if (common::is_dir(sis_path.join(entry.name))) {
                continue;
            }

            const common::pystr sis_filename(entry.name.filename().utf8());
            auto version_strings = sis_filename.split('.');

            if (version_strings.size() < 2) {
                LOG_ERROR(SYSTEM, "Unable to extract symbian version from second method! Default to v94");
            } else {
                // Try to strip series60v. 9 is the length of that.
                version_strings[0] = version_strings[0].substr(9, std::string::npos);

                const int major = version_strings[0].as_int<int>();
                const int minor = version_strings[1].as_int<int>();

                const std::optional<epocver> discovered = get_epocver_through_sis_name_version(major, minor);
                if (discovered && (!found || (discovered.value() > ver))) {
                    ver = discovered.value();
                    found = true;
                }
            }
        }

        if (!found) {
            if (common::exists(eka2l1::host_path{extracted_path.resolve_guest(eka2l1::guest_path::from_utf8("system\\install\\series80v20.sis"))})) {
                // It's funny))
                ver = epocver::epoc7;
                return true;
            } else if (common::exists(eka2l1::host_path{extracted_path.resolve_guest(eka2l1::guest_path::from_utf8("system\\install\\series80v10.sis"))})) {
                ver = epocver::epoc6;
                return true;
            }
        }

        return found;
    }
    
    static bool does_epoc_version_need_series60_check(const epocver ver) {
        return (ver == epocver::epoc93fp2);
    }

    epocver determine_rpkg_symbian_version(const host_path &extracted_path) {
        if (common::exists(eka2l1::host_path{extracted_path.resolve_guest(eka2l1::guest_path::from_utf8("system\\install\\uiq21platform.sis"))})) {
            return epocver::epoc70;
        }

        if (common::exists(eka2l1::host_path{extracted_path.resolve_guest(eka2l1::guest_path::from_utf8("system\\install\\uiq30platform.sis"))})) {
            return epocver::epoc91;
        }

        if (common::exists(eka2l1::host_path{extracted_path.resolve_guest(eka2l1::guest_path::from_utf8("system\\install\\series90v10.sis"))})
            || common::exists(eka2l1::host_path{extracted_path.resolve_guest(eka2l1::guest_path::from_utf8("system\\install\\series90v11.sis"))})) {
            return epocver::epoc7;
        }

        epocver target_ver = epocver::epoc94;

        // Some shipped s60v3 firmware some reason includes series60v5 SIS into install directory
        // So we will check for platform file first. And if the version is suspicous, we can reconfirm
        // with series SIS
        if (!determine_rpkg_symbian_version_through_platform_file(extracted_path, target_ver)) {
            LOG_WARN(SYSTEM, "First method determining Symbian version failed, second one begins");

            if (!determine_rpkg_symbian_version_through_series60_sis(extracted_path, target_ver)) {
                LOG_ERROR(SYSTEM, "Second method determining Symbian version failed! Default version is 9.4!");
                LOG_INFO(SYSTEM, "You can manually edit the Symbian version in devices.yml after this device successfully installed.");
                LOG_INFO(SYSTEM, "Contact the developer to help improve the automation this process");
            }
        } else {
            if (does_epoc_version_need_series60_check(target_ver)) {
                epocver temp_ver;
                if (determine_rpkg_symbian_version_through_series60_sis(extracted_path, temp_ver)) {
                    if (target_ver == epocver::epoc93fp2) {
                        target_ver = (temp_ver > epocver::epoc93fp2) ? epocver::epoc93fp2 : temp_ver;
                    }
                }
            }
        }

        return target_ver;
    }

    static bool determine_rpkg_product_info_from_platform_txt(const host_path &extracted_path,
        std::string &manufacturer, std::string &firmcode, std::string &model) {
        const host_path version_folder(extracted_path.resolve_guest(eka2l1::guest_path::from_utf8("resource\\versions\\")));
        host_path product_ini_path(version_folder.resolve_guest(eka2l1::guest_path::from_utf8("product.txt")));
        common::ini_file product_ini;

        if (product_ini.load(product_ini_path, false) != 0) {
            LOG_ERROR(SYSTEM, "Failed to load the file.");
            return false;
        }

        manufacturer = product_ini.find("Manufacturer")->get_as<common::ini_pair>()->get<common::ini_value>(0)->get_value();
        firmcode = product_ini.find("Product")->get_as<common::ini_pair>()->get<common::ini_value>(0)->get_value();
        model = product_ini.find("Model")->get_as<common::ini_pair>()->get<common::ini_value>(0)->get_value();

        return true;
    }

    static bool determine_rpkg_product_info_from_various_txts(const host_path &extracted_path,
        std::string &manufacturer, std::string &firmcode, std::string &model) {
        host_path version_folder(extracted_path.resolve_guest(eka2l1::guest_path::from_utf8("resource\\versions\\")));

        if (!common::exists(version_folder)) {
            version_folder = extracted_path.resolve_guest(eka2l1::guest_path::from_utf8("system\\versions\\"));
        }

        if (!common::exists(version_folder)) {
            return false;
        }

        common::dynamic_ifile sw_file(eka2l1::host_path{version_folder.resolve_guest(eka2l1::guest_path::from_utf8("sw.txt"))});
        std::string line_buffer;

        if (sw_file.fail()) {
            sw_file = common::dynamic_ifile(eka2l1::host_path{version_folder.resolve_guest(eka2l1::guest_path::from_utf8("langsw.txt"))});

            if (sw_file.fail()) {
                LOG_ERROR(SYSTEM, "Can't load langsw.txt!");
                return false;
            }
        }

        sw_file.getline(line_buffer);

        common::pystr sw_line_py(line_buffer);
        auto sw_infos = sw_line_py.split("\\n");

        firmcode = sw_infos[2].strip_reserverd().std_str();
        manufacturer = "Unknown";

        if (sw_infos.size() >= 4) {
            // Not really... But better then nothing.
            manufacturer = sw_infos[3].strip_reserverd().std_str();
        }

        common::dynamic_ifile model_file(eka2l1::host_path{version_folder.resolve_guest(eka2l1::guest_path::from_utf8("model.txt"))});
        if (model_file.fail()) {
            LOG_ERROR(SYSTEM, "Can't load model.txt, use backup!");
            model = sw_infos[0].std_str();
        } else {
            model_file.getline(model);
        }

        return true;
    }

    static bool determine_rpkg_product_info_from_sis(const host_path &extracted_path, std::string &manufacturer, std::string &firmcode, std::string &model) {
        host_path sis_path(extracted_path.resolve_guest(eka2l1::guest_path::from_utf8("system\\install\\")));

        auto directory = common::make_directory_iterator(sis_path, "dev*.sis");
        if (!directory) {
            return false;
        }

        common::dir_entry entry;
        bool found = false;

        while (directory->next_entry(entry) >= 0) {
            if (common::is_dir(sis_path.join(entry.name))) {
                continue;
            }

            const common::pystr sis_filename(entry.name.filename().utf8());
            auto device_filename_parts = sis_filename.split('.');

            if (device_filename_parts.size() < 2) {
                LOG_ERROR(SYSTEM, "Unable to extract symbian device from SIS skimming method!");
            } else {
                device_filename_parts[0] = device_filename_parts[0].substr(3, std::string::npos);

                if (device_filename_parts[0] == "9300") {
                    manufacturer = "Nokia";
                    firmcode = "RAE-6";
                    model = "Nokia 9300";

                    return true;
                }
            }
        }

        LOG_ERROR(SYSTEM, "Unable to extract symbian device from SIS skimming method! No file found in system/install with the dev*.sis file name format!");
        return false;
    }

    std::uint32_t determine_rpkg_machine_uid(const host_path &extracted_path) {
        // hal.dll stores its attribute defaults, indexed by HALData number, right after the
        // "HAL-UserHal" name descriptor. Attribute 5 is EMachineUid.
        static const char *HAL_PATHS[] = { "system\\libs\\hal.dll", "sys\\bin\\hal.dll" };
        static const std::uint8_t HAL_NAME[] = {
            0x0B, 0x00, 0x00, 0x00,
            'H', 0, 'A', 0, 'L', 0, '-', 0, 'U', 0, 's', 0, 'e', 0, 'r', 0, 'H', 0, 'a', 0, 'l', 0,
            0x00, 0x00
        };
        static constexpr std::size_t MACHINE_UID_ATTRIBUTE = 5;

        for (const char *hal_path : HAL_PATHS) {
            common::ro_std_file_stream hal_file(eka2l1::host_path{extracted_path.resolve_guest(eka2l1::guest_path::from_utf8(hal_path))}, true);

            if (!hal_file.valid()) {
                continue;
            }

            std::vector<std::uint8_t> content(static_cast<std::size_t>(hal_file.left()));
            if (hal_file.read(content.data(), content.size()) != content.size()) {
                continue;
            }

            const auto attributes = std::search(content.begin(), content.end(),
                std::begin(HAL_NAME), std::end(HAL_NAME));

            if (attributes == content.end()) {
                continue;
            }

            const std::size_t uid_offset = std::distance(content.begin(), attributes)
                + sizeof(HAL_NAME) + MACHINE_UID_ATTRIBUTE * sizeof(std::uint32_t);

            if (uid_offset + sizeof(std::uint32_t) > content.size()) {
                continue;
            }

            std::uint32_t machine_uid = 0;
            std::memcpy(&machine_uid, content.data() + uid_offset, sizeof(machine_uid));

            return machine_uid;
        }

        LOG_WARN(SYSTEM, "Unable to read the machine UID from this dump's HAL library");
        return 0;
    }

    const std::vector<std::string> &device_naming_files() {
        // Keep in step with determine_rpkg_product_info().
        static const std::vector<std::string> files = {
            "resource\\versions\\product.txt",
            "resource\\versions\\sw.txt",
            "resource\\versions\\langsw.txt",
            "system\\versions\\sw.txt",
            "system\\versions\\langsw.txt",
            "system\\install\\sonyericssonp90xplatform.sis"
        };

        return files;
    }

    static bool determine_product_info_from_machine_uid(const host_path &extracted_path,
        std::string &manufacturer, std::string &firmcode, std::string &model) {
        // UIQ has no naming file (devinf still says P800 on a P900 ROM), so name it by machine
        // UID. The pairs are the ones MOPHUN.DLL tests.
        struct device_name {
            const char *manufacturer_;
            const char *firmcode_;
            const char *model_;
        };

        static const std::map<std::uint32_t, device_name> NAMES = {
            { 0x101F408B, { "Sony Ericsson", "P800", "Sony Ericsson P800" } },
            { 0x101FB2AE, { "Sony Ericsson", "P900", "Sony Ericsson P900" } }
        };

        const auto named = NAMES.find(determine_rpkg_machine_uid(extracted_path));

        if (named == NAMES.end()) {
            return false;
        }

        manufacturer = named->second.manufacturer_;
        firmcode = named->second.firmcode_;
        model = named->second.model_;

        return true;
    }

    static bool determine_product_info_from_semc_product_ini(const host_path &extracted_path,
        std::string &manufacturer, std::string &firmcode, std::string &model) {
        // Sony Ericsson UIQ 3 lists its HAL attributes as "<HALData number>=<decimal value>" lines.
        common::dynamic_ifile product_file(eka2l1::host_path{extracted_path.resolve_guest(eka2l1::guest_path::from_utf8("resource\\apps\\productinfo.ini"))});
        if (product_file.fail()) {
            return false;
        }

        static constexpr int MODEL_ATTRIBUTE = 4;
        std::string line;

        while (product_file.getline(line)) {
            const std::size_t separator = line.find('=');
            if ((separator == std::string::npos) || line.empty() || !std::isdigit(static_cast<unsigned char>(line[0]))) {
                continue;
            }

            if (std::atoi(line.substr(0, separator).c_str()) != MODEL_ATTRIBUTE) {
                continue;
            }

            // EModel packs the name as 0xAABBBCCD: series letter, 12-bit number, market letter.
            const std::uint32_t packed = static_cast<std::uint32_t>(std::strtoul(line.c_str() + separator + 1, nullptr, 10));
            const char series = static_cast<char>(packed >> 24);
            const std::uint32_t number = (packed >> 12) & 0xFFF;
            const char market = static_cast<char>((packed >> 4) & 0xFF);

            if (!std::isalpha(static_cast<unsigned char>(series))) {
                return false;
            }

            firmcode = fmt::format("{}{}", series, number);
            if (std::isalnum(static_cast<unsigned char>(market))) {
                firmcode += market;
            }

            manufacturer = "Sony Ericsson";
            model = manufacturer + " " + firmcode;
            return true;
        }

        return false;
    }

    bool determine_rpkg_product_info(const host_path &extracted_path, std::string &manufacturer, std::string &firmcode, std::string &model) {
        if (common::exists(eka2l1::host_path{extracted_path.resolve_guest(eka2l1::guest_path::from_utf8("system\\install\\sonyericssonp90xplatform.sis"))})) {
            if (determine_product_info_from_machine_uid(extracted_path, manufacturer, firmcode, model)) {
                return true;
            }
            manufacturer = "Sony Ericsson";
            firmcode = "P90x";
            model = "Sony Ericsson P90x";
            return true;
        }

        if (common::exists(eka2l1::host_path{extracted_path.resolve_guest(eka2l1::guest_path::from_utf8("system\\install\\uiq30platform.sis"))})
            && determine_product_info_from_semc_product_ini(extracted_path, manufacturer, firmcode, model)) {
            return true;
        }

        if (!determine_rpkg_product_info_from_platform_txt(extracted_path, manufacturer, firmcode, model)) {
            LOG_WARN(SYSTEM, "First method of determining product info failed, start the second one.");

            if (!determine_rpkg_product_info_from_various_txts(extracted_path, manufacturer, firmcode, model)) {
                LOG_ERROR(SYSTEM, "Second method of determining product info failed! Start the third one");
                if (!determine_rpkg_product_info_from_sis(extracted_path, manufacturer, firmcode, model)) {  
                    LOG_ERROR(SYSTEM, "Third method of determining product info failed! End product info scanning");
                    return false;
                }
            }
        }

        return true;
    }
}
