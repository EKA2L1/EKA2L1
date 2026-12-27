// Copyright (c) 2026 EKA2L1 Team.
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch.hpp>

#include <config/app_settings.h>
#include <config/config.h>
#include <services/featmgr/featmgr.h>
#include <system/epoc.h>
#include <vfs/vfs.h>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

using namespace eka2l1;

TEST_CASE("feature data files decide before the default supported ranges", "[featmgr]") {
    const std::string root = "featmgr_test";
    const std::string folder = root + "/private/10205054/";
    std::filesystem::remove_all(root);
    std::filesystem::create_directories(folder);

    const auto write = [&](const std::string &name, const std::vector<std::uint32_t> &words) {
        std::ofstream(folder + name, std::ios::binary).write(reinterpret_cast<const char *>(words.data()), words.size() * 4);
    };

    // Header, (uid, flags, data) entries and (low, high) ranges
    write("features.dat", { 0x74616566, 1, 6, 1,
        0x2000, 1, 0, 0x2001, 0, 0, 0x2002, 0x11, 0, 0x2003, 0, 0, 0x2004, 1, 0, 0x2005, 8, 0,
        0x2000, 0x20FF });
    write("features_later.dat", { 0x74616566, 1, 3, 0,
        0x2003, 1, 0, 0x2004, 0, 0, 0x2005, 1, 0 });
    write("features_other_version.dat", { 0x74616566, 2, 1, 0, 0x3000, 1, 0 });

    config::state config;
    config.cpu_backend = "dyncom";
    config.cpu_load_save = false;
    config::app_settings settings(&config);
    system_create_components components;
    components.conf_ = &config;
    components.settings_ = &settings;

    {
        eka2l1::system sys(components);
        sys.startup();

        auto *io = sys.get_io_system();
        auto fs = create_physical_filesystem(epocver::epoc95, "");
        io->add_filesystem(fs);
        REQUIRE(io->mount_physical_path(drive_z, drive_media::physical, io_attrib_internal, host_path{ root }));

        auto server = std::make_unique<featmgr_server>(&sys);

        CHECK(server->is_feature_supported(&sys, 0x2000));
        CHECK_FALSE(server->is_feature_supported(&sys, 0x2001));
        CHECK_FALSE(server->is_feature_supported(&sys, 0x2002)); // Not initialized
        CHECK(server->is_feature_supported(&sys, 0x2003));
        CHECK_FALSE(server->is_feature_supported(&sys, 0x2004));
        CHECK_FALSE(server->is_feature_supported(&sys, 0x2005)); // Blacklisted
        CHECK(server->is_feature_supported(&sys, 0x20FF));
        CHECK_FALSE(server->is_feature_supported(&sys, 0x2100));
        CHECK_FALSE(server->is_feature_supported(&sys, 0x3000));
    }

    std::filesystem::remove_all(root);
}
