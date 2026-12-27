/*
 * Copyright (c) 2020 EKA2L1 Team.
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

#pragma once

#include <common/queue.h>
#include <common/sync.h>
#include <common/time.h>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

namespace eka2l1 {
    using mhz_change_callback = std::function<void()>;
    using timed_callback = std::function<void(uint64_t, int)>;

    enum {
        MAX_SLICE_LENGTH = 20000,
        INITIAL_SLICE_LENGTH = 20000
    };

    enum realtime_level {
        realtime_level_low = 0,
        realtime_level_mid = 1,
        realtime_level_high = 2
    };

    struct event_type {
        timed_callback callback;
        std::string name;
        bool in_snapshot;
    };

    struct event {
        int event_type;
        uint64_t event_time;
        uint64_t event_user_data;
    };

    namespace common {
        class chunkyseri;
    }

    class ntimer;

    /**
     * @brief Nanokernel timer.
     */
    class ntimer {
    private:
        std::vector<event> events_;
        std::mutex lock_;

        common::event new_event_evt_;
        common::event pause_evt_;

        std::unique_ptr<common::teletimer> teletimer_;
        std::unique_ptr<std::thread> timer_thread_; ///< Timer thread to executes callbacks

        std::vector<event_type> event_types_;
        std::uint32_t CPU_HZ_;

        std::atomic<bool> should_stop_;
        std::atomic<bool> should_paused_;

        bool callback_running_;
        std::condition_variable callback_done_;

        common::high_resolution_timer_period_guard res_guard_;
        std::atomic<realtime_level> acc_level_;

    protected:
        void loop();
        void wipeout();

    public:
        explicit ntimer(const std::uint32_t cpu_hz);
        ~ntimer();

        void reset();

        /**
         * @brief Stop the timer thread and drop all pending events.
         *
         * Event callbacks fire on the timer thread and reach deep into kernel and
         * service state, so the thread must be joined before any of that state is
         * torn down. Safe to call multiple times; reset() restarts the thread.
         */
        void stop();

        inline int64_t ms_to_cycles(int ms) {
            return CPU_HZ_ / 1000 * ms;
        }

        inline int64_t ms_to_cycles(uint64_t ms) {
            return CPU_HZ_ / 1000 * ms;
        }

        inline int64_t ms_to_cycles(float ms) {
            return (int64_t)(CPU_HZ_ * ms * (0.001f));
        }

        inline int64_t ms_to_cycles(double ms) {
            return (int64_t)(CPU_HZ_ * ms * (0.001));
        }

        inline int64_t us_to_cycles(float us) {
            return (int64_t)(CPU_HZ_ * us * (0.000001f));
        }

        inline int64_t us_to_cycles(int us) {
            return (CPU_HZ_ / 1000000 * (int64_t)us);
        }

        inline int64_t us_to_cycles(int64_t us) {
            return (CPU_HZ_ / 1000000 * us);
        }

        inline int64_t us_to_cycles(uint64_t us) {
            return (int64_t)(CPU_HZ_ / 1000000 * us);
        }

        inline int64_t cycles_to_us(int64_t cycles) {
            return cycles / (CPU_HZ_ / 1000000);
        }

        inline int64_t ns_to_cycles(uint64_t us) {
            return (int64_t)(CPU_HZ_ / 1000000000 * us);
        }

        const std::uint64_t ticks();
        const std::uint64_t microseconds();

        bool is_paused() const;

        /**
         * @brief Freeze or continue the timer.
         *
         * Pausing returns once no event callback is running, so the caller must not hold a lock
         * that a callback may need (notably the kernel lock).
         *
         * @returns Microseconds the timer was frozen for when resuming, 0 otherwise.
         */
        std::uint64_t set_paused(const bool should_pause);

        /**
         * @brief       Advance the timer.
         * @returns     Nanoseconds to next timer.
         */
        std::optional<std::uint64_t> advance();

        // Pending events of an in_snapshot type are part of a kernel snapshot.
        int register_event(const std::string &name, timed_callback callback, const bool in_snapshot = false);
        int get_register_event(const std::string &name);
        void unregister_all_events();
        void remove_event(int event_type);

        void schedule_event(int64_t us_into_future, int event_type, std::uint64_t userdata);
        void schedule_event_at(std::uint64_t deadline, int event_type, std::uint64_t userdata);
        bool unschedule_event(int event_type, uint64_t userdata);

        std::vector<event> snapshot_events();

        /**
         * @brief Set the frozen clock to another time, with the pending snapshot events of that time.
         *
         * Other pending events keep the time they have left. The timer must be paused.
         */
        void rewind(const std::uint64_t time_us, const std::vector<event> &events);

        /**
         * @brief Run guest time faster or slower than the host clock (fast-forward).
         *
         * Every guest clock reading and timer deadline goes through this timer, so
         * scaling it speeds up tick counts, timers and the window server frame
         * pacing together. The reading stays continuous across a change.
         */
        void set_speed(const double speed);
        double get_speed() const;

        bool set_clock_frequency_mhz(const std::uint32_t cpu_mhz);
        std::uint32_t get_clock_frequency_mhz();

        void set_realtime_level(const realtime_level lvl);
        realtime_level get_realtime_level() const {
            return acc_level_;
        }
    };

    realtime_level get_realtime_level_from_string(const char *c);
    const char *get_string_of_realtime_level(const realtime_level lvl);
}
