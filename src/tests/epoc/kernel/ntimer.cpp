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
#include <kernel/timing.h>

#include <atomic>
#include <chrono>
#include <thread>

using namespace eka2l1;
using namespace std::chrono_literals;

template <typename F>
static bool wait_until(F condition) {
    for (int i = 0; (i < 2000) && !condition(); i++) {
        std::this_thread::sleep_for(1ms);
    }

    return condition();
}

TEST_CASE("a paused ntimer freezes its clock", "[ntimer]") {
    ntimer timer(1000000);
    timer.reset();
    std::this_thread::sleep_for(5ms);

    REQUIRE(timer.set_paused(false) == 0);
    timer.set_paused(true);

    const std::uint64_t frozen = timer.microseconds();
    std::this_thread::sleep_for(500ms);
    timer.set_paused(true);
    REQUIRE(timer.microseconds() == frozen);

    const std::uint64_t frozen_us = timer.set_paused(false);
    REQUIRE(frozen_us >= 490000);

    REQUIRE(timer.microseconds() >= frozen);
    REQUIRE(timer.microseconds() < frozen + frozen_us);
}

TEST_CASE("pending events wait out a pause and fire after it", "[ntimer]") {
    ntimer timer(1000000);
    timer.reset();

    std::atomic<int> fired = 0;
    const int evt = timer.register_event("Test", [&](std::uint64_t, int) { fired++; });

    timer.schedule_event(200000, evt, 1);
    timer.set_paused(true);
    timer.schedule_event(0, evt, 2);

    std::this_thread::sleep_for(300ms);
    REQUIRE(fired == 0);

    timer.set_paused(false);
    REQUIRE(wait_until([&]() { return fired == 2; }));
}

TEST_CASE("pausing waits for a running event callback", "[ntimer]") {
    ntimer timer(1000000);
    timer.reset();

    std::atomic<bool> entered = false;
    std::atomic<bool> left = false;
    const int evt = timer.register_event("Test", [&](std::uint64_t, int) {
        entered = true;
        std::this_thread::sleep_for(50ms);
        left = true;
    });

    timer.schedule_event(0, evt, 0);
    REQUIRE(wait_until([&]() { return entered.load(); }));

    timer.set_paused(true);
    REQUIRE(left);
}

TEST_CASE("an event callback may pause its own timer", "[ntimer]") {
    ntimer timer(1000000);
    timer.reset();

    std::atomic<bool> done = false;
    const int evt = timer.register_event("Test", [&](std::uint64_t, int) {
        timer.set_paused(true);
        done = true;
    });

    timer.schedule_event(0, evt, 0);
    REQUIRE(wait_until([&]() { return done.load(); }));
    REQUIRE(timer.is_paused());
}

TEST_CASE("a paused ntimer can be stopped and restarted", "[ntimer]") {
    ntimer timer(1000000);
    timer.reset();
    timer.set_paused(true);
    timer.stop();
    timer.reset();

    std::atomic<bool> fired = false;
    const int evt = timer.register_event("Test", [&](std::uint64_t, int) { fired = true; });
    timer.schedule_event(0, evt, 0);

    REQUIRE_FALSE(timer.is_paused());
    REQUIRE(wait_until([&]() { return fired.load(); }));
}
