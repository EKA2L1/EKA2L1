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
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

#include <catch2/catch.hpp>
#include <common/chunkyseri.h>
#include <services/applist/applist.h>
#include <services/applist/op.h>
#include <utils/cardinality.h>

#include <cstdint>
#include <string>
#include <vector>

using namespace eka2l1;

namespace {
    apa_app_registry handler(epoc::uid uid, std::initializer_list<data_type> types) {
        apa_app_registry registry;
        registry.mandatory_info.uid = uid;
        registry.data_types = types;
        return registry;
    }
}

TEST_CASE("app_for_data_type_uses_the_sdk_packet_and_opcode", "applist") {
    REQUIRE(sizeof(applist_data_type) == 268);
    REQUIRE(applist_request_app_for_data_type == 14);
}

TEST_CASE("app_for_data_type_selects_registered_priority_or_null", "applist") {
    const std::vector<apa_app_registry> apps = {
        handler(1, {{-20000, "image/png"}}),
        handler(2, {{10000, "image/png"}}),
        handler(3, {{0, "image/png"}, {10000, "text/plain"}})
    };
    REQUIRE(find_data_type_handler(apps, "image/png") == 2);
    REQUIRE(find_data_type_handler(apps, "text/plain") == 3);
    REQUIRE(find_data_type_handler(apps, "application/unknown") == 0);
    REQUIRE(find_data_type_handler(apps, "x-epoc/x-app12345678", 0x12345678) == 0x12345678);
    REQUIRE(find_data_type_handler(apps, "image/png", 0x12345678) == 2);
}

TEST_CASE("app_for_data_type_matches_apparc_wildcard_priorities", "applist") {
    // CApaAppData::DataType lowers wildcard priority; system priority is reserved.
    std::vector<apa_app_registry> apps = {
        handler(1, {{10000, "image/*"}}), handler(2, {{10000, "image/png"}})
    };
    REQUIRE(find_data_type_handler(apps, "image/png") == 2);
    REQUIRE(find_data_type_handler(apps, "image/jpeg") == 1);
    REQUIRE(find_data_type_handler({handler(3, {{0, "image/png"}})}, "image/*") == 3);
    apps.insert(apps.begin(), handler(4, {{0xFFF9, "image/*"}}));
    apps.push_back(handler(5, {{0xFFF9, "image/png"}}));
    REQUIRE(find_data_type_handler(apps, "image/png") == 4);
    REQUIRE(find_data_type_handler({handler(6, {{0, "image/p?g"}})}, "image/png") == 6);
    REQUIRE(find_data_type_handler({handler(7, {{0, "application/*+xml"}})}, "application/atom+xml") == 7);
    REQUIRE(find_data_type_handler({handler(7, {{0, "application/*+xml"}})}, "application/atomxml") == 0);
}

TEST_CASE("supported_data_types_stream_matches_symbian_wire_format", "applist") {
    REQUIRE(applist_request_oldarch_get_data_types_phase1 == 22);
    REQUIRE(applist_request_oldarch_get_data_types_phase2 == 23);
    REQUIRE(applist_request_s60v2_get_data_types_phase1 == 23);
    REQUIRE(applist_request_s60v2_get_data_types_phase2 == 24);
    REQUIRE(applist_request_trans_get_data_types_phase1 == 23);
    REQUIRE(applist_request_trans_get_data_types_phase2 == 24);
    REQUIRE(applist_request_get_data_types_phase1 == 31);
    REQUIRE(applist_request_get_data_types_phase2 == 32);

    common::chunkyseri measurer(nullptr, 0, common::SERI_MODE_MEASURE);
    serialize_supported_data_types(measurer);

    std::vector<std::uint8_t> buf(measurer.size());
    common::chunkyseri writer(buf.data(), buf.size(), common::SERI_MODE_WRITE);
    serialize_supported_data_types(writer);
    REQUIRE(writer.size() == buf.size());

    common::chunkyseri reader(buf.data(), buf.size(), common::SERI_MODE_READ);
    utils::cardinality count;
    count.serialize(reader);
    REQUIRE(count.value() == 13);

    // TDataType::InternalizeL reads an 8-bit descriptor (header LSB == 1) with no trailing UID.
    std::vector<std::string> decoded;
    decoded.reserve(count.value());
    for (std::uint32_t i = 0; i < count.value(); ++i) {
        utils::cardinality header;
        header.serialize(reader);
        REQUIRE((header.value() & 1U) == 1U);

        const std::uint32_t len = header.value() >> 1;
        std::string item(len, '\0');
        reader.absorb_impl(reinterpret_cast<std::uint8_t *>(item.data()), len);
        decoded.push_back(std::move(item));
    }

    REQUIRE(reader.left() == 0);

    const std::vector<std::string> expected = {
        "image/png",
        "image/jpeg",
        "image/bmp",
        "audio/wav",
        "audio/mpeg",
        "audio/amr",
        "audio/amr-wb",
        "application/vnd.nokia.ringing-tone",
        "video/mp4",
        "text/html",
        "text/xml",
        "application/x-shockwave-flash",
        "application/octet-stream"
    };
    REQUIRE(decoded == expected);
}
