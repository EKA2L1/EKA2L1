/*
 * Copyright (c) 2019 EKA2L1 Team.
 * 
 * This file is part of EKA2L1 project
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
#include <common/arghandler.h>
#include <common/cvt.h>
#include <common/path.h>
#include <common/platform.h>
#include <common/pystr.h>
#include <qt/cmdhandler.h>
#include <qt/mainwindow.h>
#include <qt/state.h>
#include <system/devices.h>

#include <package/manager.h>

#if ENABLE_SCRIPTING
#include <scripting/manager.h>

#if ENABLE_PYTHON_SCRIPTING
#include <pybind11/embed.h>
#endif
#endif

#include <j2me/applist.h>
#include <j2me/interface.h>
#include <kernel/kernel.h>
#include <services/applist/applist.h>

#include <utils/apacmd.h>
#include <vfs/vfs.h>
#include <qt/utils.h>

#include <charconv>
#include <cstdio>
#include <cstring>
#include <iostream>

#if EKA2L1_PLATFORM(WIN32)
#include <Windows.h>
#include <io.h>

static void attach_command_line_console() {
    if (!AttachConsole(ATTACH_PARENT_PROCESS) && GetLastError() != ERROR_ACCESS_DENIED) {
        return;
    }

    // Keep inherited files and pipes; only bind streams that have no output handle.
    if (_fileno(stdout) < 0 || _get_osfhandle(_fileno(stdout)) == -1) {
        std::freopen("CONOUT$", "w", stdout);
        std::cout.clear();
    }
    if (_fileno(stderr) < 0 || _get_osfhandle(_fileno(stderr)) == -1) {
        std::freopen("CONOUT$", "w", stderr);
        std::cerr.clear();
    }
}
#endif

using namespace eka2l1;

void register_command_line_options(eka2l1::common::arg_parser &parser) {
    parser.add("--debug-control-port", "Enable the loopback HTTP control API on this port (1..65535). Disabled by default.", debug_control_option_handler);
    parser.add("--help, -h", "Display this help and exit", help_option_handler);
    parser.add("--listapp", "List all installed applications", list_app_option_handler);
    parser.add("--listdevices", "List all installed devices", list_devices_option_handler);
    parser.add("--app, -a, --run", "Run an app with given name or UID, or the absolute virtual path to executable.\n"
                                    "\t\t\t  See list of apps with --listapp.\n"
                                    "\t\t\t  Extra command line arguments can be passed to the application.\n"
                                    "\n"
                                    "\t\t\t  Some example:\n"
                                    "\t\t\t    eka2l1 --run C:\\sys\\bin\\BitmapTest.exe \"--hi --arg 5\"\n"
                                    "\t\t\t    eka2l1 --run Bounce\n"
                                    "\t\t\t    eka2l1 --run 0x200412ED\n",
        app_specifier_option_handler);
    parser.add("--device, -dvc", "Set a device to be ran, through the given firmware code. This device will also be saved in the configuration as the current device.\n"
                           "\t\t\t Example: --device RH-29",
        device_set_option_handler);
    parser.add("--install, -i", "Install a SIS.", app_install_option_handler);
    parser.add("--remove, -r", "Remove an package.", package_remove_option_handler);
    parser.add("--fullscreen, -f", "Display the emulator in fullscreen.", fullscreen_option_handler);
    parser.add("--mount, -m", "Load a folder/zip as a Game Card ROM.", mount_card_option_handler);
    parser.add("--keybindprofile, -kbp", "Set a keybind profile to associate with the emulator launch. Don't include any file extension here.\n"
                                          "\t Example: eka2l1 --kbp controller_for_octopus",
        keybind_profile_option_handler);
    parser.add("--mmcid, --cid, -cid", "Set the MMC-ID for the mounted card", set_mmcid_option_handler);
    parser.add("--runng, --appng, -rng, -ang", "Run a single N-Gage game inside the E drive", run_ngage_game_option_handler);
    parser.add("--jar", "Install a MIDP-1.0 JAR, or refresh the installed copy, and run it. S60v1 devices only.", run_jar_option_handler);

#if ENABLE_PYTHON_SCRIPTING
    parser.add("--gendocs", "Generate Python documentation", python_docgen_option_handler);
#endif
}

bool handle_command_line_help(const int argc, const char **argv) {
    // Later tokens may be arguments to a guest app, so only inspect the first option.
    if (argc <= 1 || (std::strcmp(argv[1], "--help") != 0 && std::strcmp(argv[1], "-h") != 0)) {
        return false;
    }

#if EKA2L1_PLATFORM(WIN32)
    attach_command_line_console();
#endif

    eka2l1::common::arg_parser parser(argc, argv);
    register_command_line_options(parser);
    help_option_handler(&parser, nullptr, nullptr);
    return true;
}

bool app_install_option_handler(eka2l1::common::arg_parser *parser, void *userdata, std::string *err) {
    const char *path = parser->next_token();

    if (!path) {
        *err = "Request to install a SIS, but path not given";
        return false;
    }

    desktop::emulator *emu = reinterpret_cast<desktop::emulator *>(userdata);

    // Since it's inconvenient for user to specify the drive (they are all the same on computer),
    // and it's better to install in C since there is many apps required
    // to be in it and hardcoded the drive, just hardcode drive E here.
    // An installation_result, where success is 0
    const int result = emu->symsys->install_package(eka2l1::host_path{path}, emu->symsys->get_default_install_drive());

    if (result != package::installation_result_success) {
        *err = "Installation of SIS failed";
        return false;
    }

    return true;
}

bool package_remove_option_handler(eka2l1::common::arg_parser *parser, void *userdata, std::string *err) {
    const char *uid = parser->next_token();

    if (!uid) {
        *err = "Request to remove a package, but UID not given";
        return false;
    }

    desktop::emulator *emu = reinterpret_cast<desktop::emulator *>(userdata);
    manager::packages *pkgmngr = emu->symsys->get_packages();
    std::uint32_t vuid = common::pystr(uid).as_int<std::uint32_t>();

    package::object *oobj = pkgmngr->package(vuid);
    bool result = true;

    if (oobj) {
        result = pkgmngr->uninstall_package(*oobj);
    } else {
        result = false;
    }

    if (!result) {
        *err = "Failed to remove package.";
        return false;
    }

    return true;
}

bool app_specifier_option_handler(eka2l1::common::arg_parser *parser, void *userdata, std::string *err) {
    const char *tok = parser->next_token();

    if (!tok) {
        *err = "No application specified";
        return false;
    }

    std::string tokstr = tok;

    const char *cmdline = parser->peek_token();

    std::string cmdlinestr = "";

    if (cmdline) {
        cmdlinestr = cmdline;

        if (cmdlinestr.substr(0, 2) == "--") {
            cmdlinestr = "";
        } else {
            parser->next_token();
        }
    }

    desktop::emulator *emu = reinterpret_cast<desktop::emulator *>(userdata);

    // Get app list server
    kernel_system *kern = emu->symsys->get_kernel_system();
    eka2l1::applist_server *svr = nullptr;

    if (kern) {
        svr = reinterpret_cast<eka2l1::applist_server *>(kern->get_by_name<service::server>(
            get_app_list_server_name_by_epocver(kern->get_epoc_version())));
    }

    if (!svr) {
        *err = "Can't get app list server!\n";
        return false;
    }

    // It's an UID if it's starting with 0x
    if (tokstr.length() > 2 && tokstr.substr(0, 2) == "0x") {
        const std::uint32_t uid = common::pystr(tokstr).as_int<std::uint32_t>();
        eka2l1::apa_app_registry *registry = svr->get_registration(uid);

        if (registry) {
            // Load the app
            epoc::apa::command_line cmdline;

            svr->launch_app(*registry, cmdline, nullptr, [emu](kernel::process *pr) {
                return emu->ui_main->get_process_exit_callback()(pr);
            });

            emu->app_launch_from_command_line = true;
            emu->launched_app_name_ = common::ucs2_to_utf8(registry->mandatory_info.long_caption.to_std_string(nullptr));

            return true;
        }

        // Load
        *err = "App with UID: ";
        *err += tokstr;
        *err += " doesn't exist";
    } else {
        if (eka2l1::has_root_dir(tokstr)) {
            process_ptr pr = kern->spawn_new_process(guest_path::from_utf8(tokstr), common::utf8_to_ucs2(cmdlinestr));

            if (!pr) {
                *err = "Unable to launch process: ";
                *err += tokstr;

                return false;
            }

            pr->logon([emu](kernel::process *pr) {
                return emu->ui_main->get_process_exit_callback()(pr);
            });

            pr->run();

            emu->app_launch_from_command_line = true;
            emu->launched_app_name_ = eka2l1::filename(tokstr);

            return true;
        }

        // Load with name
        std::vector<apa_app_registry> &regs = svr->get_registerations();

        for (auto &reg : regs) {
            if (common::ucs2_to_utf8(reg.mandatory_info.long_caption.to_std_string(nullptr))
                == tokstr) {
                // Load the app
                epoc::apa::command_line cmdline;

                emu->launched_app_name_ = tokstr;

                svr->launch_app(reg, cmdline, nullptr, [emu](kernel::process *pr) {
                    return emu->ui_main->get_process_exit_callback()(pr);
                });

                emu->app_launch_from_command_line = true;

                return true;
            }
        }

        *err = "No app name found with the name: ";
        *err += tokstr;
        *err += ". Make sure the name is right and try again.";
    }

    return false;
}

bool help_option_handler(eka2l1::common::arg_parser *parser, void *userdata, std::string *err) {
    std::cout << parser->get_help_string();
    return false;
}

bool list_app_option_handler(eka2l1::common::arg_parser *parser, void *userdata, std::string *err) {
    desktop::emulator *emu = reinterpret_cast<desktop::emulator *>(userdata);
    kernel_system *kern = emu->symsys->get_kernel_system();

    // Get app list server
    eka2l1::applist_server *svr = reinterpret_cast<eka2l1::applist_server *>(kern->get_by_name<service::server>(
        get_app_list_server_name_by_epocver(kern->get_epoc_version())));

    if (!svr) {
        *err = "Can't get app list server!\n";
        return false;
    }

    std::vector<apa_app_registry> &regs = svr->get_registerations();

    // The caption and the UID are the two forms --run accepts.
    for (std::size_t i = 0; i < regs.size(); i++) {
        const std::string name = common::ucs2_to_utf8(regs[i].mandatory_info.long_caption.to_std_string(nullptr));
        std::cout << fmt::format("{} : {} (0x{:08X})", i, name, regs[i].mandatory_info.uid) << std::endl;
    }

    return false;
}

bool list_devices_option_handler(eka2l1::common::arg_parser *parser, void *userdata, std::string *err) {
    desktop::emulator *emu = reinterpret_cast<desktop::emulator *>(userdata);
    auto &devices_list = emu->symsys->get_device_manager()->get_devices();

    for (std::size_t i = 0; i < devices_list.size(); i++) {
        std::cout << i << " : " << devices_list[i].model << " (" << devices_list[i].firmware_code << ", "
                  << devices_list[i].model << ", epocver:";

        switch (devices_list[i].ver) {
        case epocver::epocu6: {
            std::cout << " under 6.0";
            break;
        }

        case epocver::epoc6: {
            std::cout << " 6.0";
            break;
        }

        case epocver::epoc91: {
            std::cout << " 9.1";
            break;
        }

        case epocver::epoc93fp1: {
            std::cout << " 9.3 FP1";
            break;
        }

        case epocver::epoc93fp2: {
            std::cout << " 9.3 FP2";
            break;
        }

        case epocver::epoc94: {
            std::cout << " 9.4";
            break;
        }

        case epocver::epoc10: {
            std::cout << " 10.0";
            break;
        }

        default: {
            std::cout << " Unknown";
            break;
        }
        }

        std::cout << ")" << std::endl;
    }

    return false;
}

bool fullscreen_option_handler(eka2l1::common::arg_parser *parser, void *userdata, std::string *err) {
    desktop::emulator *emu = reinterpret_cast<desktop::emulator *>(userdata);

    emu->init_fullscreen = true;
    *err = "";

    return true;
}

bool mount_card_option_handler(eka2l1::common::arg_parser *parser, void *userdata, std::string *err) {
    desktop::emulator *emu = reinterpret_cast<desktop::emulator *>(userdata);
    const char *path = parser->next_token();

    if (!path) {
        *err = "No folder specified";
        return true;
    }

    bool writable_sd = false;

    if (eka2l1::common::compare_ignore_case("writeable", path) == 0) {
        writable_sd = true;
        path = parser->next_token();

        if (!path) {
            *err = "No folder specified";
            return true;
        }
    }

    eka2l1::io_system *io = emu->symsys->get_io_system();

    io->unmount(drive_e);

    if (eka2l1::common::is_dir(eka2l1::host_path{path})) {
        io->mount_physical_path(drive_e, drive_media::physical, io_attrib_removeable | (writable_sd ? 0 : io_attrib_write_protected), eka2l1::host_path{path});
    } else {
        std::cout << "Mounting in progress. Please wait..." << std::endl;

        eka2l1::zip_mount_error error = emu->symsys->mount_game_zip(drive_e, drive_media::physical, eka2l1::host_path{path}, (writable_sd ? 0 : io_attrib_write_protected));
        if (error != eka2l1::zip_mount_error_none) {
            switch (error) {
            case eka2l1::zip_mount_error_corrupt:
                *err = "The given ZIP file is corrupted!";
                break;

            case eka2l1::zip_mount_error_no_system_folder:
                *err = "The game dump does not have System folder in its root directory!";
                break;

            case eka2l1::zip_mount_error_not_zip:
                *err = "The given file is not a ZIP file!";
                break;

            default:
                *err = "Unidentified ZIP mount error.";
                break;
            }

            return false;
        }
    }

    std::optional<std::string> mmc_id_found = get_mmc_id_from_path(eka2l1::host_path(path));
    if (mmc_id_found.has_value()) {
        emu->conf.current_mmc_id = mmc_id_found.value();
    }

    return true;
}

bool device_set_option_handler(eka2l1::common::arg_parser *parser, void *userdata, std::string *err) {
    desktop::emulator *emu = reinterpret_cast<desktop::emulator *>(userdata);
    const char *device = parser->next_token();

    if (!device) {
        *err = "No device specified";
        return false;
    }

    auto &devices_list = emu->symsys->get_device_manager()->get_devices();
    bool found = false;

    for (std::size_t i = 0; i < devices_list.size(); i++) {
        if (device == devices_list[i].firmware_code) {
            if (emu->conf.device != static_cast<int>(i)) {
                emu->conf.device = static_cast<int>(i);
                emu->symsys->set_device(static_cast<std::uint8_t>(i));
            }

            found = true;
            break;
        }
    }

    if (!found) {
        *err = "No installed device has the firmware code: ";
        *err += device;
        *err += ". See list of devices with --listdevices.";
    }

    return found;
}

bool keybind_profile_option_handler(eka2l1::common::arg_parser *parser, void *userdata, std::string *err) {
    desktop::emulator *emu = reinterpret_cast<desktop::emulator *>(userdata);
    const char *profile = parser->next_token();

    if (!profile) {
        *err = "No keybind profile specified";
        return true;
    }

    // Check if profile exists
    const eka2l1::host_path profile_path(fmt::format("bindings//{}.yml", profile));
    if (!eka2l1::common::exists(profile_path)) {
        *err = "No profile with name {} exists";
        return true;
    }

    emu->conf.current_keybind_profile = profile;
    emu->conf.keybinds.deserialize(profile_path);

    return true;
}

bool set_mmcid_option_handler(eka2l1::common::arg_parser *parser, void *userdata, std::string *err) {
    desktop::emulator *emu = reinterpret_cast<desktop::emulator *>(userdata);
    const char *mmc_id = parser->next_token();

    if (!mmc_id) {
        *err = "No MMC-ID entered!";
        return true;
    }

    emu->conf.mmc_id = mmc_id;
    return true;
}

bool run_ngage_game_option_handler(eka2l1::common::arg_parser *parser, void *userdata, std::string *err) {
    desktop::emulator *emu = reinterpret_cast<desktop::emulator *>(userdata);
    eka2l1::apa_app_registry registry;

    if (!emu->symsys->get_ngage_game_info_mounted(registry)) {
        *err = "Can't find the game mounted in E drive! If you believe this is a mistake, contact the emulator developers!";
        return false;
    }

    kernel_system *kern = emu->symsys->get_kernel_system();
    eka2l1::applist_server *svr = nullptr;

    if (kern) {
        svr = reinterpret_cast<eka2l1::applist_server *>(kern->get_by_name<service::server>(
            get_app_list_server_name_by_epocver(kern->get_epoc_version())));
    }

    if (!svr) {
        *err = "Can't get app list server!\n";
        return false;
    }

    epoc::apa::command_line cmdline;

    if (!svr->launch_app(registry, cmdline, nullptr, [](kernel::process*) {
        exit(0);
    })) {
        *err = "Launch app failed!";
        return false;
    }

    emu->app_launch_from_command_line = true;
    return true;
}

bool run_jar_option_handler(eka2l1::common::arg_parser *parser, void *userdata, std::string *err) {
    const char *path = parser->next_token();

    if (!path) {
        *err = "Request to run a JAR, but path not given";
        return false;
    }

    desktop::emulator *emu = reinterpret_cast<desktop::emulator *>(userdata);

    // Installing again an installed JAR only refreshes its copy, so it keeps its id
    j2me::app_entry entry;
    const j2me::install_error result = j2me::install(emu->symsys.get(), eka2l1::host_path(path), entry);

    if (result != j2me::INSTALL_ERROR_JAR_SUCCESS) {
        switch (result) {
        case j2me::INSTALL_ERROR_JAR_NOT_FOUND:
            *err = "Can not find the JAR file";
            break;

        case j2me::INSTALL_ERROR_JAR_INVALID:
            *err = "The given file is not a valid JAR file";
            break;

        case j2me::INSTALL_ERROR_JAR_ONLY_MIDP1_SUPPORTED:
            *err = "The JAR needs MIDP-2.0, but only MIDP-1.0 JARs on S60v1 devices are supported";
            break;

        case j2me::INSTALL_ERROR_NOT_SUPPORTED_FOR_PLAT:
            *err = "JARs can only be run on S60v1 devices";
            break;

        default:
            *err = "Installation of JAR failed";
            break;
        }

        return false;
    }

    emu->symsys->get_j2me_applist()->flush();

    if (!j2me::launch(emu->symsys.get(), entry.id_, [emu](kernel::process *pr) {
        return emu->ui_main->get_process_exit_callback()(pr);
    })) {
        *err = "Launch of JAR failed";
        return false;
    }

    emu->app_launch_from_command_line = true;
    emu->launched_app_name_ = entry.title_;

    return true;
}

#if ENABLE_PYTHON_SCRIPTING
bool python_docgen_option_handler(eka2l1::common::arg_parser *parser, void *userdata, std::string *err) {
    try {
        pybind11::exec(
            "import os\n"
            "import sys\n"
            "if not hasattr(sys, 'argv'):\n"
            "   sys.argv = ['temp', '-b', 'html', 'scripts/source/', 'scripts/build/']\n"
            "import sphinx.cmd.build\n"
            "sphinx.cmd.build.build_main(['-b', 'html', 'scripts/source/', 'scripts/build/'])");
    } catch (pybind11::error_already_set &exec) {
        std::cout << std::string("Generate documents failed with error: ") + exec.what() << std::endl;
    }

    return false;
}
#endif

bool debug_control_option_handler(eka2l1::common::arg_parser *parser, void *userdata, std::string *err) {
    const char *value = parser->next_token();
    int port = 0;
    if (value) {
        auto end = value + std::strlen(value);
        auto parsed = std::from_chars(value, end, port);
        if (parsed.ec == std::errc{} && parsed.ptr == end && port > 0 && port <= 65535) {
            reinterpret_cast<desktop::emulator *>(userdata)->debug_control_port = port;
            return true;
        }
    }
    *err = "--debug-control-port requires a port between 1 and 65535";
    return false;
}
