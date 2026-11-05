/*
 * Copyright (c) 2019 EKA2L1 Team
 * 
 * This file is part of EKA2L1 project
 * (see bentokun.github.com/EKA2L1).
 * 
 * Initial contributor: pent0
 * Contributors:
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

#pragma once

#include <cstdint>
#include <memory>
#include <string>

namespace eka2l1::common {
    enum : uint64_t {
        microsecs_per_sec = 1000000,
        ad_epoc_dist_microsecs = 62168256000 * microsecs_per_sec,
        ad_win32_epoch_dist_microsecs = 50523782400 * microsecs_per_sec
    };

    inline std::uint64_t us_to_ns(const std::uint64_t us) {
        return us * 1000;
    }

    /**
     * @brief Get total seconds esclaped in microseconds since 1/1/1970.
     * @returns A 64-bit number indicates the total microseconds.
     */
    std::uint64_t get_current_utc_time_in_microseconds_since_epoch();

    /**
     * @brief Get total seconds esclaped in microseconds since 1/1/1970.
     * @returns A 64-bit number indicates the total microseconds.
     */
    std::uint64_t get_current_utc_time_in_nanoseconds_since_epoch();

    /**
     * @brief Get total seconds esclaped in microseconds since 0AD
     * @returns A 64-bit number indicates the total microseconds.
     */
    std::uint64_t get_current_utc_time_in_microseconds_since_0ad();
    std::uint64_t convert_microsecs_epoch_to_0ad(const std::uint64_t nsecs);
    std::uint64_t convert_microsecs_win32_1601_epoch_to_0ad(const std::uint64_t nsecs);

    /**
     * @brief Get host's UTC offset.
     */
    int get_current_utc_offset();

    struct local_time_zone_info {
        int offset_seconds;
        bool daylight_saving;
    };

    /**
     * @brief Get the host time-zone state at a Unix timestamp.
     */
    local_time_zone_info get_local_time_zone_info(std::int64_t unix_seconds);

    /**
     * @brief Get the host system time-zone identifier.
     *
     * IANA identifiers are returned on Apple and POSIX hosts where available.
     */
    std::string get_current_time_zone_name();

    /**
     * @brief Timer that translate host timing to a target frequency.
     */
    struct teletimer {
    public:
        virtual ~teletimer() {
        }

        virtual void start() = 0;
        virtual void stop() = 0;

        /**
         * @brief Continue counting from where stop() froze the timer.
         * @returns Microseconds the timer was frozen for, 0 if it was running.
         */
        virtual std::uint64_t resume() = 0;

        // Only has an effect while the timer is stopped.
        virtual void set_frozen_microseconds(const std::uint64_t us) = 0;

        virtual bool set_target_frequency(const std::uint32_t freq) = 0;

        // Rate the clock runs at against the host clock (1 = real time, 2 = twice as fast).
        virtual void set_speed(const double speed) = 0;
        virtual double get_speed() const = 0;

        virtual std::uint64_t ticks() = 0;
        virtual std::uint64_t microseconds() = 0;
        virtual std::uint64_t nanoseconds() = 0;
    };

    std::unique_ptr<teletimer> make_teletimer(const std::uint32_t target_frequency);

    struct high_resolution_timer_period_guard {
    private:
        bool set_;

    public:
        explicit high_resolution_timer_period_guard();
        ~high_resolution_timer_period_guard();

        void toogle();
    };
}
