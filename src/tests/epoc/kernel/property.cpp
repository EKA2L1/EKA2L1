// Copyright (c) 2026 EKA2L1 Team.
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch.hpp>

#include <config/app_settings.h>
#include <config/config.h>
#include <kernel/kernel.h>
#include <kernel/property.h>
#include <system/epoc.h>

using namespace eka2l1;

TEST_CASE("undefined_property_outlives_its_definition_for_attached_references", "[kernel][property]") {
    config::state config;
    config.cpu_backend = "dyncom";
    config.cpu_load_save = false;
    config::app_settings settings(&config);
    system_create_components components;
    components.conf_ = &config;
    components.settings_ = &settings;

    eka2l1::system sys(components);
    sys.startup();
    auto *kernel = sys.get_kernel_system();

    auto *prop = kernel->create<service::property>();
    prop->first = 0x1234;
    prop->second = 5;
    prop->define(service::property_type::int_data, 0);
    REQUIRE(prop->set_int(42));

    auto *ref = kernel->create<service::property_reference>(prop);
    REQUIRE(ref->subscribe(epoc::notify_info{}));

    prop->undefine();
    REQUIRE_FALSE(ref->get_property_object()->is_defined());
    REQUIRE_FALSE(prop->set_int(1));
    // The pending subscription was completed, so there is nothing left to cancel.
    REQUIRE_FALSE(ref->cancel());

    // Defining the key again reaches the references attached before.
    REQUIRE(kernel->get_prop(0x1234, 5) == prop);
    prop->define(service::property_type::int_data, 0);
    REQUIRE(ref->get_property_object()->get_int() == 0);
}
