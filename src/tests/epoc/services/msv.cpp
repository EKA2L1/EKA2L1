/*
 * Copyright (c) 2026 EKA2L1 Team.
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include <catch2/catch.hpp>
#include <services/msv/registry.h>

#include <array>

TEST_CASE("EKA1 registered MTM records match the MSGS reader stride", "[msv]") {
    using namespace eka2l1;
    for (const auto ver : { epocver::epoc6, epocver::epoc70, epocver::epoc7, epocver::epoc80, epocver::epoc81a }) {
        CAPTURE(static_cast<int>(ver));
        std::array<std::uint32_t, 74> words{};
        common::chunkyseri writer(reinterpret_cast<std::uint8_t *>(words.data()), sizeof(words), common::SERI_MODE_WRITE);
        epoc::msv::mtm_group group{};
        group.cap_send_ = 1;
        group.cap_body_ = 2;
        group.cap_avail_ = 4;
        group.comps_.name_ = u"SMS";

        epoc::msv::write_mtm_record(writer, ver, group, group.comps_);
        group.mtm_uid_ = 0x1000102C;
        epoc::msv::write_mtm_record(writer, ver, group, group.comps_);

        const std::size_t stride = (ver == epocver::epoc6) ? 136 : 148;
        REQUIRE(writer.size() == 2 * stride);
        REQUIRE(words[stride / 4] == group.mtm_uid_);
        if (ver != epocver::epoc6) {
            REQUIRE(words[34] == 1);
            REQUIRE(words[35] == 2);
            REQUIRE(words[36] == 4);
        }
    }
}
