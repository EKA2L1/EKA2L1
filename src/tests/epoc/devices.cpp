/*
 * Copyright (c) 2026 EKA2L1 Team.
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

#include <catch2/catch.hpp>

#include <common/fileutils.h>
#include <common/path.h>
#include <config/config.h>
#include <system/devices.h>
#include <system/software.h>
#include <system/installation/rpkg.h>
#include "../../emu/ios/Bridge/DeviceInstallation.h"

#include <algorithm>
#include <fstream>
#include <string_view>

using namespace eka2l1;

static bool lists_path(const std::vector<host_path> &paths, const host_path &wanted) {
    return std::find(paths.begin(), paths.end(), wanted) != paths.end();
}

TEST_CASE("per_device_paths_cover_rom_and_shared_drive_state", "devices") {
    const std::vector<host_path> paths = per_device_storage_paths("rm-320");

    // The device's own drive Z, ROM image and isolated drives.
    REQUIRE(lists_path(paths, eka2l1::host_path{"drives/z/rm-320/"}));
    REQUIRE(lists_path(paths, eka2l1::host_path{"drives/rm-320/"}));
    REQUIRE(lists_path(paths, eka2l1::host_path{"roms/rm-320/"}));

    // What the servers leave on the drives every device shares. Drive C is where
    // these actually land today, but a repository resides on whichever writable
    // drive it was loaded from, so D and E have to be covered too.
    REQUIRE(lists_path(paths, eka2l1::host_path{"drives/c/private/10202be9/persists/rm-320/"}));
    REQUIRE(lists_path(paths, eka2l1::host_path{"drives/d/private/10202be9/persists/rm-320/"}));
    REQUIRE(lists_path(paths, eka2l1::host_path{"drives/e/private/10202be9/persists/rm-320/"}));
    REQUIRE(lists_path(paths, eka2l1::host_path{"drives/c/private/1000484b/mail2/rm-320/"}));
    REQUIRE(lists_path(paths, eka2l1::host_path{"drives/c/system/mail/rm-320/"}));
    REQUIRE(lists_path(paths, eka2l1::host_path{"drives/c/system/mtm/rm-320/"}));
}

TEST_CASE("device_drive_folder_follows_isolation", "devices") {
    REQUIRE(device_drive_folder("RM-707", false, drive_c) == "drives/c/");
    REQUIRE(device_drive_folder("RM-707", false, drive_e) == "drives/e/");
    REQUIRE(device_drive_folder("RM-707", true, drive_c) == "drives/rm-707/c/");
    REQUIRE(device_drive_folder("RM-707", true, drive_d) == "drives/rm-707/d/");
    REQUIRE(device_drive_folder("RM-707", true, drive_e) == "drives/rm-707/e/");
}

TEST_CASE("per_device_paths_lowercase_the_firmware_code", "devices") {
    // devices.yml stores the code as the ROM spells it ("RM-320"), while everything
    // written to disk goes through common::lowercase_string.
    const std::vector<host_path> paths = per_device_storage_paths("RM-320");

    REQUIRE(lists_path(paths, eka2l1::host_path{"drives/z/rm-320/"}));
    REQUIRE(lists_path(paths, eka2l1::host_path{"drives/c/private/10202be9/persists/rm-320/"}));

    for (const host_path &path : paths) {
        REQUIRE(path.find("RM-320") == std::string::npos);
        REQUIRE(path.back() == '/');
    }
}

namespace {
    // A throwaway data root holding state for two devices, plus state shared by both.
    struct storage_test_env {
        host_path root;

        explicit storage_test_env(const std::string &name)
            : root(add_path("devicestestenv", name + eka2l1::get_separator())) {
            common::delete_folder(root);
            common::create_directories(root);
        }

        ~storage_test_env() {
            common::delete_folder(root);
        }

        void write_file(const host_path &relative, std::string_view contents = "data") {
            const host_path full = add_path(root, relative);
            common::create_directories(eka2l1::host_path{eka2l1::file_directory(full)});

            std::ofstream stream(full.c_str(), std::ios::binary);
            REQUIRE(stream.good());
            stream << contents;
        }

        bool has(const host_path &relative) const {
            return common::exists(eka2l1::host_path{add_path(root, relative)});
        }

        void delete_device_state(const std::string &firmcode) {
            delete_device_storage(root, firmcode);
        }
    };
}

TEST_CASE("deleting_a_device_leaves_no_state_behind", "devices") {
    storage_test_env env("delete_one_device");

    env.write_file(eka2l1::host_path{"drives/z/rm-320/sys/bin/euser.dll"});
    env.write_file(eka2l1::host_path{"roms/rm-320/SYM.ROM"});
    env.write_file(eka2l1::host_path{"drives/c/private/10202be9/persists/rm-320/101f876f.cre"});
    env.write_file(eka2l1::host_path{"drives/c/private/1000484b/mail2/rm-320/messaging.db"});
    env.write_file(eka2l1::host_path{"drives/e/private/10202be9/persists/rm-320/101f876f.cre"});

    // A second device, and state that belongs to no device in particular. The
    // deletion has no business touching either.
    env.write_file(eka2l1::host_path{"drives/z/rm-409/sys/bin/euser.dll"});
    env.write_file(eka2l1::host_path{"roms/rm-409/SYM.ROM"});
    env.write_file(eka2l1::host_path{"drives/c/private/10202be9/persists/rm-409/101f876f.cre"});
    env.write_file(eka2l1::host_path{"drives/c/private/10202be9/20008bb7.txt"});
    env.write_file(eka2l1::host_path{"drives/c/private/1000484b/mtm registry v2"});
    env.write_file(eka2l1::host_path{"drives/e/system/apps/mygame/mygame.exe"});

    env.delete_device_state("rm-320");

    REQUIRE_FALSE(env.has(eka2l1::host_path{"drives/z/rm-320/sys/bin/euser.dll"}));
    REQUIRE_FALSE(env.has(eka2l1::host_path{"roms/rm-320/SYM.ROM"}));
    REQUIRE_FALSE(env.has(eka2l1::host_path{"drives/c/private/10202be9/persists/rm-320/101f876f.cre"}));
    REQUIRE_FALSE(env.has(eka2l1::host_path{"drives/c/private/1000484b/mail2/rm-320/messaging.db"}));
    REQUIRE_FALSE(env.has(eka2l1::host_path{"drives/e/private/10202be9/persists/rm-320/101f876f.cre"}));

    REQUIRE(env.has(eka2l1::host_path{"drives/z/rm-409/sys/bin/euser.dll"}));
    REQUIRE(env.has(eka2l1::host_path{"roms/rm-409/SYM.ROM"}));
    REQUIRE(env.has(eka2l1::host_path{"drives/c/private/10202be9/persists/rm-409/101f876f.cre"}));
    REQUIRE(env.has(eka2l1::host_path{"drives/c/private/10202be9/20008bb7.txt"}));
    REQUIRE(env.has(eka2l1::host_path{"drives/c/private/1000484b/mtm registry v2"}));
    REQUIRE(env.has(eka2l1::host_path{"drives/e/system/apps/mygame/mygame.exe"}));
}

TEST_CASE("deleting_a_device_that_wrote_nothing_is_fine", "devices") {
    storage_test_env env("delete_untouched_device");

    env.write_file(eka2l1::host_path{"drives/z/rm-320/sys/bin/euser.dll"});

    // Only drive Z exists: a device installed but never booted has no repository
    // persists or message store yet, and the missing folders must not upset it.
    env.delete_device_state("rm-320");

    REQUIRE_FALSE(env.has(eka2l1::host_path{"drives/z/rm-320/sys/bin/euser.dll"}));
}

TEST_CASE("Series 90 markers select the OS 7.0s contracts", "devices") {
    for (const std::string marker : { "series90v10.sis", "series90v11.sis" }) {
        storage_test_env env(marker);
        env.write_file(eka2l1::host_path{"system/install/" + marker});
        REQUIRE(loader::determine_rpkg_symbian_version(eka2l1::host_path{env.root}) == epocver::epoc7);
    }
}

TEST_CASE("Series 60 2nd Edition markers select their Symbian OS contracts", "devices") {
    const struct {
        const char *name;
        std::vector<const char *> markers;
        epocver expected;
    } cases[] = {
        { "s60v2_0", { "Series60v2.0.sis" }, epocver::epoc7 },
        { "s60v2_1", { "Series60v2.0.sis", "Series60v2.1.sis" }, epocver::epoc7 },
        { "s60v2_6", { "Series60v2.1.sis", "Series60v2.6.sis" }, epocver::epoc80 },
        { "s60v2_8", { "Series60v2.6.sis", "Series60v2.8.sis" }, epocver::epoc81a },
    };

    for (const auto &entry : cases) {
        storage_test_env env(entry.name);
        const host_path directory_marker = env.root.join(eka2l1::host_path{"system/install/Series60v5.2.sis"});
        common::create_directories(directory_marker);
        REQUIRE(common::is_dir(directory_marker));
        for (const char *marker : entry.markers) {
            env.write_file(eka2l1::host_path{std::string("system/install/") + marker});
        }
        REQUIRE(loader::determine_rpkg_symbian_version(eka2l1::host_path{env.root}) == entry.expected);
    }
}

TEST_CASE("SIS product detection ignores directories named like markers", "devices") {
    storage_test_env env("sis_product_marker");
    const host_path marker{"system/install/dev9300.sis"};
    const host_path marker_path = env.root.join(marker);
    common::create_directories(marker_path);
    REQUIRE(common::is_dir(marker_path));

    std::string manufacturer, firmcode, model;
    REQUIRE_FALSE(loader::determine_rpkg_product_info(env.root, manufacturer, firmcode, model));

    common::delete_folder(marker_path);
    env.write_file(marker);
    REQUIRE(loader::determine_rpkg_product_info(env.root, manufacturer, firmcode, model));
    REQUIRE(firmcode == "RAE-6");
}

TEST_CASE("deleting_an_isolated_device_takes_its_drives", "devices") {
    storage_test_env env("delete_isolated_device");

    env.write_file(eka2l1::host_path{"drives/z/rm-707/sys/bin/euser.dll"});
    env.write_file(eka2l1::host_path{"drives/rm-707/c/private/10202be9/persists/101f876f.cre"});
    env.write_file(eka2l1::host_path{"drives/rm-707/e/system/apps/mygame/mygame.exe"});
    env.write_file(eka2l1::host_path{"drives/rm-409/e/system/apps/othergame/othergame.exe"});
    env.write_file(eka2l1::host_path{"drives/e/system/apps/sharedgame/sharedgame.exe"});

    env.delete_device_state("rm-707");

    REQUIRE_FALSE(env.has(eka2l1::host_path{"drives/rm-707/c/private/10202be9/persists/101f876f.cre"}));
    REQUIRE_FALSE(env.has(eka2l1::host_path{"drives/rm-707/e/system/apps/mygame/mygame.exe"}));

    REQUIRE(env.has(eka2l1::host_path{"drives/rm-409/e/system/apps/othergame/othergame.exe"}));
    REQUIRE(env.has(eka2l1::host_path{"drives/e/system/apps/sharedgame/sharedgame.exe"}));
}

TEST_CASE("isolated_drives_persist_in_devices_yml", "devices") {
    storage_test_env env("isolated_drives_yml");

    config::state conf;
    conf.storage = eka2l1::host_path{env.root};

    {
        device_manager manager(&conf);
        REQUIRE(manager.add_new_device("RM-707", "X7-00", "Nokia", epocver::epoc10, 0, true) == add_device_none);
        REQUIRE(manager.add_new_device("RM-409", "5320", "Nokia", epocver::epoc94, 0, false) == add_device_none);
        manager.save_devices();
    }

    // The folder is how a rescan tells the device apart, so it exists from the start.
    REQUIRE(common::is_dir(eka2l1::host_path{add_path(env.root, "drives/rm-707/")}));
    REQUIRE_FALSE(common::exists(eka2l1::host_path{add_path(env.root, "drives/rm-409/")}));

    device_manager reloaded(&conf);
    REQUIRE(reloaded.total() == 2);
    REQUIRE(reloaded.get("RM-707")->isolated_drives);
    REQUIRE_FALSE(reloaded.get("RM-409")->isolated_drives);
}

TEST_CASE("device reload reads the language list from a mixed-case ROM path", "[devices]") {
    storage_test_env env("rom_languages");
    constexpr char languages[] = "\xff\xfe" "3\0" "1\0,\0d\0\r\0\n\0";
    env.write_file(host_path{"drives/z/rh-29/System/BootData/Languages.txt"},
        std::string_view(languages, sizeof(languages) - 1));

    config::state conf;
    conf.storage = env.root;
    {
        device_manager manager(&conf);
        REQUIRE(manager.add_new_device("RH-29", "N-Gage QD", "Nokia", epocver::epoc6, 0, false) == add_device_none);
        const auto *qd = manager.get("RH-29");
        REQUIRE(qd);
        REQUIRE(qd->languages == std::vector<int>{31});
        REQUIRE(qd->default_language_code == 31);
        manager.save_devices();
    }

    device_manager reloaded(&conf);
    const auto *qd = reloaded.get("RH-29");
    REQUIRE(qd);
    REQUIRE(qd->languages == std::vector<int>{31});
    REQUIRE(qd->default_language_code == 31);
}

TEST_CASE("devices_yml_without_isolation_key_is_shared", "devices") {
    storage_test_env env("legacy_devices_yml");

    {
        std::ofstream stream(add_path(env.root, "devices.yml").c_str(), std::ios::binary | std::ios::trunc);
        stream << "RM-409:\n  platver: epoc94\n  manufacturer: Nokia\n  firmcode: RM-409\n  model: \"5320\"\n  machine-uid: 536926810\n";
    }

    config::state conf;
    conf.storage = eka2l1::host_path{env.root};

    device_manager manager(&conf);
    REQUIRE(manager.total() == 1);
    REQUIRE_FALSE(manager.get("RM-409")->isolated_drives);
}

TEST_CASE("device_marked_for_deletion_goes_on_next_load", "devices") {
    storage_test_env env("marked_for_deletion");

    config::state conf;
    conf.storage = eka2l1::host_path{env.root};

    {
        device_manager manager(&conf);
        REQUIRE(manager.add_new_device("RM-707", "X7-00", "Nokia", epocver::epoc10, 0, true) == add_device_none);
        REQUIRE(manager.add_new_device("RM-409", "5320", "Nokia", epocver::epoc94, 0, false) == add_device_none);
        manager.save_devices();

        env.write_file(eka2l1::host_path{"drives/z/rm-707/sys/bin/euser.dll"});
        env.write_file(eka2l1::host_path{"roms/rm-707/SYM.ROM"});
        env.write_file(eka2l1::host_path{"drives/rm-707/e/sys/bin/game.exe"});
        env.write_file(eka2l1::host_path{"drives/z/rm-409/sys/bin/euser.dll"});

        REQUIRE(manager.mark_for_deletion("RM-707"));
        REQUIRE_FALSE(manager.mark_for_deletion("RM-000"));

        // Nothing goes while the device may still be running.
        REQUIRE(env.has(eka2l1::host_path{"drives/rm-707/e/sys/bin/game.exe"}));
    }

    device_manager reloaded(&conf);
    REQUIRE(reloaded.total() == 1);
    REQUIRE(reloaded.get("RM-409"));

    REQUIRE_FALSE(env.has(eka2l1::host_path{"drives/z/rm-707/sys/bin/euser.dll"}));
    REQUIRE_FALSE(env.has(eka2l1::host_path{"roms/rm-707/SYM.ROM"}));
    REQUIRE_FALSE(env.has(eka2l1::host_path{"drives/rm-707/"}));
    REQUIRE(env.has(eka2l1::host_path{"drives/z/rm-409/sys/bin/euser.dll"}));

    // The reload rewrote devices.yml without the device.
    device_manager again(&conf);
    REQUIRE(again.total() == 1);
}

TEST_CASE("iOS device replacement retains writable drives and isolation", "[ios-install]") {
    for (const bool isolated : {false, true}) {
        storage_test_env env(isolated ? "replace_isolated" : "replace_shared");
        storage_test_env staging("replacement_staging");
        config::state conf;
        conf.storage = eka2l1::host_path{env.root};
        device_manager manager(&conf);
        REQUIRE(manager.add_new_device("RA-2", "Old", "Nokia", epocver::epoc7, 1, isolated) == add_device_none);
        REQUIRE(manager.add_new_device("Other", "Control", "Nokia", epocver::epoc7, 2, false) == add_device_none);
        manager.set_current("Other");
        env.write_file(eka2l1::host_path{"drives/z/ra-2/obsolete"});
        env.write_file(eka2l1::host_path{"roms/ra-2/SYM.ROM"});
        for (const auto drive : {drive_c, drive_d, drive_e}) {
            env.write_file(eka2l1::host_path{device_drive_folder("RA-2", isolated, drive) + "saved-data"});
        }
        staging.write_file(eka2l1::host_path{"drives/z/ra-2/replacement"});
        staging.write_file(eka2l1::host_path{"roms/ra-2/SYM.ROM"});
        device imported(epocver::epoc7, "ra-2", "Nokia", "Replacement");
        imported.machine_uid = 42;
        imported.isolated_drives = !isolated;
        bool discard = true;
        REQUIRE(ios::commit_device_install(manager, imported, staging.root, env.root, discard));
        REQUIRE(discard);
        REQUIRE(manager.total() == 2);
        REQUIRE(manager.get_current_index() == 0);
        REQUIRE(manager.get_current()->firmware_code == "RA-2");
        REQUIRE(manager.get_current()->isolated_drives == isolated);
        REQUIRE(manager.get_current()->machine_uid == 42);
        REQUIRE_FALSE(env.has(eka2l1::host_path{"drives/z/ra-2/obsolete"}));
        REQUIRE(env.has(eka2l1::host_path{"drives/z/ra-2/replacement"}));
        for (const auto drive : {drive_c, drive_d, drive_e}) {
            REQUIRE(env.has(eka2l1::host_path{device_drive_folder("RA-2", isolated, drive) + "saved-data"}));
        }
        device_manager reloaded(&conf);
        REQUIRE(reloaded.total() == 2);
        REQUIRE(reloaded.get("RA-2")->isolated_drives == isolated);
    }
}

TEST_CASE("iOS device replacement rolls back if the ROM cannot be moved", "[ios-install]") {
    storage_test_env env("replace_rollback");
    storage_test_env staging("rollback_staging");
    config::state conf;
    conf.storage = eka2l1::host_path{env.root};
    device_manager manager(&conf);
    REQUIRE(manager.add_new_device("RA-2", "Old", "Nokia", epocver::epoc7, 1, true) == add_device_none);
    env.write_file(eka2l1::host_path{"drives/z/ra-2/original"});
    env.write_file(eka2l1::host_path{"roms/ra-2/SYM.ROM"});
    env.write_file(eka2l1::host_path{"drives/ra-2/c/saved-data"});
    staging.write_file(eka2l1::host_path{"drives/z/ra-2/replacement"});
    staging.write_file(eka2l1::host_path{"roms/ra-2/SYM.ROM"});
    staging.write_file(eka2l1::host_path{"previous-rom/blocker"});
    device imported(epocver::epoc7, "RA-2", "Nokia", "Replacement");
    bool discard = true;
    REQUIRE_FALSE(ios::commit_device_install(manager, imported, staging.root, env.root, discard));
    REQUIRE(discard);
    REQUIRE(env.has(eka2l1::host_path{"drives/z/ra-2/original"}));
    REQUIRE_FALSE(env.has(eka2l1::host_path{"drives/z/ra-2/replacement"}));
    REQUIRE(env.has(eka2l1::host_path{"roms/ra-2/SYM.ROM"}));
    REQUIRE(env.has(eka2l1::host_path{"drives/ra-2/c/saved-data"}));
    REQUIRE(manager.get("RA-2")->model == "Old");
    REQUIRE(manager.get("RA-2")->isolated_drives);
}

TEST_CASE("iOS new isolated device retains its storage marker", "[ios-install]") {
    storage_test_env env("import_new");
    storage_test_env staging("new_staging");
    config::state conf;
    conf.storage = eka2l1::host_path{env.root};
    device_manager manager(&conf);
    staging.write_file(eka2l1::host_path{"drives/z/ra-2/new"});
    staging.write_file(eka2l1::host_path{"roms/ra-2/SYM.ROM"});
    device imported(epocver::epoc7, "RA-2", "Nokia", "New");
    imported.isolated_drives = true;
    bool discard = true;
    REQUIRE(ios::commit_device_install(manager, imported, staging.root, env.root, discard));
    REQUIRE(env.has(eka2l1::host_path{"drives/ra-2/"}));
    REQUIRE(manager.total() == 1);
    REQUIRE(manager.get_current()->firmware_code == "RA-2");
}

TEST_CASE("Truncated RPKGs cannot register a partially extracted device", "[ios-install]") {
    for (const bool partial_entry : {false, true}) {
        storage_test_env env(partial_entry ? "rpkg_partial_entry" : "rpkg_missing_entry");
        const host_path rpkg_path = add_path(env.root, "truncated.rpkg");
        {
            std::ofstream rpkg(rpkg_path.c_str(), std::ios::binary);
            const std::uint32_t header[] = {'R', 'P', 'K', '2', 0, 3, 32, 0x101F8DDB};
            rpkg.write(reinterpret_cast<const char *>(header), sizeof(header));
            for (const auto &path : {u"Z:\\system\\install\\Dev9300.sis",
                     u"Z:\\system\\install\\Series80v20.sis", u"Z:\\system\\last.bin"}) {
                const std::u16string name(path);
                if (name.find(u"last.bin") != std::u16string::npos && !partial_entry) {
                    break;
                }
                const std::uint64_t entry[] = {0, 0, name.size()};
                const std::uint64_t size = 4;
                rpkg.write(reinterpret_cast<const char *>(entry), sizeof(entry));
                rpkg.write(reinterpret_cast<const char *>(name.data()), name.size() * 2);
                rpkg.write(reinterpret_cast<const char *>(&size), sizeof(size));
                if (name.find(u"last.bin") != std::u16string::npos) {
                    rpkg.write("x", 1);
                } else {
                    rpkg.write("data", 4);
                }
            }
        }
        config::state conf;
        conf.storage = eka2l1::host_path{env.root};
        device_manager manager(&conf);
        std::string code;
        REQUIRE(loader::install_rpkg(&manager, rpkg_path, eka2l1::host_path{add_path(env.root, "drives/z/")},
            code, true, nullptr, nullptr) == device_installation_rpkg_corrupt);
        REQUIRE(manager.total() == 0);
        REQUIRE_FALSE(env.has(eka2l1::host_path{"drives/z/temp/"}));
        REQUIRE_FALSE(env.has(eka2l1::host_path{"drives/z/ra-2/"}));
    }
}

TEST_CASE("Legacy RPKG imports do not require a valid entry count", "[ios-install]") {
    storage_test_env env("legacy_rpkg_count");
    const host_path path = add_path(env.root, "legacy.rpkg");
    {
        std::ofstream rpkg(path.c_str(), std::ios::binary);
        const std::uint32_t header[] = {'R', 'P', 'K', 'G', 0, 0x801EEF37};
        rpkg.write(reinterpret_cast<const char *>(header), sizeof(header));
        const std::u16string name = u"Z:\\system\\install\\Dev9300.sis";
        const std::uint64_t entry[] = {0, 0, name.size()};
        const std::uint64_t size = 4;
        rpkg.write(reinterpret_cast<const char *>(entry), sizeof(entry));
        rpkg.write(reinterpret_cast<const char *>(name.data()), name.size() * 2);
        rpkg.write(reinterpret_cast<const char *>(&size), sizeof(size));
        rpkg.write("data", 4);
    }
    config::state conf;
    conf.storage = eka2l1::host_path{env.root};
    device_manager manager(&conf);
    std::string code;
    REQUIRE(loader::install_rpkg(&manager, eka2l1::host_path{path}, eka2l1::host_path{add_path(env.root, "drives/z/")},
        code, false, nullptr, nullptr) == device_installation_none);
    REQUIRE(manager.total() == 1);
    REQUIRE(code == "rae-6");
}
