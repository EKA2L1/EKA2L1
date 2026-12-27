#ifdef __vita__

#include <psp2/kernel/cpu.h>
#include <psp2/kernel/threadmgr/thread.h>
#endif
#include <cstdio>
/*
 * Copyright (c) 2018 EKA2L1 Team.
 * 
 * This file is part of EKA2L1 project 
 * (see bentokun.github.com/EKA2L1).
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

#include <common/algorithm.h>
#include <common/chunkyseri.h>
#include <common/log.h>
#include <common/platform.h>
#include <common/thread.h>

#include <kernel/timing.h>

#include <algorithm>
#include <mutex>
#include <thread>
#include <vector>

namespace eka2l1 {
    ntimer::ntimer(const std::uint32_t cpu_hz) {
        CPU_HZ_ = cpu_hz;
        should_stop_ = false;
        should_paused_ = false;
        callback_running_ = false;
        acc_level_ = realtime_level_low;

        teletimer_ = common::make_teletimer(cpu_hz);
        set_realtime_level(realtime_level_mid);
    }

    ntimer::~ntimer() {
        wipeout();
    }

    void ntimer::wipeout() {
        should_stop_ = true;
        should_paused_ = false;

        new_event_evt_.set();
        pause_evt_.set();

        if (timer_thread_) {
            if (timer_thread_->joinable()) {
                timer_thread_->join();
            }

            timer_thread_.reset();
        }

        events_.clear();
        teletimer_->stop();
    }

    void ntimer::stop() {
        wipeout();
    }

    void ntimer::reset() {
        wipeout();

        should_stop_ = false;

        new_event_evt_.reset();
        pause_evt_.reset();

        // Start the teletimer before the thread that reads it. The loop calls
        // advance() -> microseconds() straight away, so starting it afterwards
        // races the timestamp initialisation and can hand the loop a stale
        // start_ from the previous run.
        teletimer_->start();

        timer_thread_ = std::make_unique<std::thread>([this]() {
            loop();
        });
    }

    void ntimer::set_realtime_level(const realtime_level lvl) {
        std::unique_lock<std::mutex> unq(lock_);

        if (acc_level_ == lvl) {
            return;
        }

        if (acc_level_ == realtime_level_low) {
            res_guard_.toogle();
        }

        switch (lvl) {
        case realtime_level_low:
            res_guard_.toogle();
            break;

        default:
            break;
        }

        acc_level_ = lvl;
    }

    void ntimer::loop() {
#ifdef __vita__

    {
        const auto tid = sceKernelGetThreadId();
        const int before =
            sceKernelGetThreadCpuAffinityMask(tid);
        const int rc =
            sceKernelChangeThreadCpuAffinityMask(
                tid, SCE_KERNEL_CPU_MASK_USER_2);
        const int after =
            sceKernelGetThreadCpuAffinityMask(tid);

        if (FILE *f = fopen(
                "ux0:data/eka2l1/affinity.log", "a")) {
            fprintf(f,
                "[AFFINITY] TIMER before=0x%08X rc=0x%08X after=0x%08X\n",
                (unsigned)before,
                (unsigned)rc,
                (unsigned)after);
            fclose(f);
        }
    }

#endif

#ifdef __vita__
        if (FILE *f = fopen("ux0:data/eka2l1/core.log", "a")) {
            fprintf(f, "[TIMER] Thread started\\n");
            fclose(f);
        }
#endif
        static const char *TIMING_THREAD_NAME = "Timing thread";

        common::set_thread_name(TIMING_THREAD_NAME);
        common::set_thread_priority(common::thread_priority_very_high);

        while (!should_stop_) {
            while (!should_stop_ && !should_paused_) {
                const std::optional<std::uint64_t> next_microseconds = advance();

                if (next_microseconds.has_value()) {
#if EKA2L1_PLATFORM(ANDROID)
                    // Snail speed, let it sleep more.
                    constexpr std::uint64_t IGNORE_AND_GO_PASS_MICROSECS = 16;
#else
                    constexpr std::uint64_t IGNORE_AND_GO_PASS_MICROSECS = 32;
#endif

                    if (*next_microseconds > IGNORE_AND_GO_PASS_MICROSECS) {
                        // High accuracy wakes a little early and polls up to the deadline.
                        const std::uint64_t margin = (acc_level_ == realtime_level_high) ? IGNORE_AND_GO_PASS_MICROSECS : 0;
                        new_event_evt_.wait_for(*next_microseconds - margin);
                    }
                } else {
                    new_event_evt_.wait();
                }
            }

            if (should_paused_) {
                pause_evt_.wait();
            }
        }
    }

    const std::uint64_t ntimer::ticks() {
        return teletimer_->ticks();
    }

    const std::uint64_t ntimer::microseconds() {
        return teletimer_->microseconds();
    }

    std::optional<std::uint64_t> ntimer::advance() {
        std::unique_lock<std::mutex> unq(lock_);
        std::uint64_t global_timer = teletimer_->microseconds();

        while (!should_paused_ && !events_.empty() && events_.back().event_time <= global_timer) {
            event evt = std::move(events_.back());
            events_.pop_back();

            std::stable_sort(events_.begin(), events_.end(), [](const event &lhs, const event &rhs) {
                return lhs.event_time > rhs.event_time;
            });

            // Copy under the lock: register_event may grow the vector meanwhile
            timed_callback callback = event_types_[evt.event_type].callback;
            
#if defined(__vita__)
            LOG_TRACE(KERNEL,
                "[VITA TIMER] name={} type={} late_us={}",
                event_types_[evt.event_type].name,
                evt.event_type,
                global_timer - evt.event_time);
#endif
            callback_running_ = true;

            unq.unlock();

            if (callback) {
#ifdef __vita__
                static unsigned long fired = 0;
                ++fired;
                if (fired <= 50 || fired % 1000 == 0) {
                    if (FILE *f = fopen("ux0:data/eka2l1/core.log", "a")) {
                        fprintf(f,
                            "[TIMER] Fired #%lu type=%d now=%llu\\n",
                            fired, evt.event_type,
                            static_cast<unsigned long long>(global_timer));
                        fclose(f);
                    }
                }
#endif
                callback(evt.event_user_data, static_cast<int>(global_timer - evt.event_time));
            }

            unq.lock();
            callback_running_ = false;
            callback_done_.notify_all();
        }

        // set_paused wakes the loop on resume
        if (!should_paused_ && !events_.empty()) {
            // A callback can block on the kernel lock past the next deadline.
            const std::uint64_t now = teletimer_->microseconds();
            const std::uint64_t due = events_.back().event_time;
            return (due > now) ? (due - now) : 0;
        }

        return std::nullopt;
    }

    void ntimer::schedule_event(int64_t us_into_future, int event_type, std::uint64_t userdata) {
        schedule_event_at(teletimer_->microseconds() + us_into_future, event_type, userdata);
    }

    void ntimer::schedule_event_at(std::uint64_t deadline, int event_type, std::uint64_t userdata) {
        const std::lock_guard<std::mutex> guard(lock_);

#if defined(__vita__)
        static const unsigned timer_scale = []() {
            unsigned value = 1;

            if (FILE *f = fopen(
                    "ux0:data/eka2l1/timer_scale.txt", "r")) {
                unsigned requested = 0;
                if (fscanf(f, "%u", &requested) == 1 &&
                    requested >= 1 && requested <= 4)
                    value = requested;
                fclose(f);
            }

            return value;
        }();

        if (timer_scale != 1 &&
            event_type >= 0 &&
            static_cast<std::size_t>(event_type) < event_types_.size() &&
            event_types_[event_type].name == "TimerCallback") {

            const auto now = teletimer_->microseconds();
            const auto delay = deadline > now ? deadline - now : 0;
            deadline = now + delay * timer_scale;
        }
#endif

        event evt;

        evt.event_time = deadline;
        evt.event_type = event_type;
        evt.event_user_data = userdata;

        bool should_nof = (events_.empty()) || (events_.back().event_time > evt.event_time);
        events_.push_back(evt);

        std::stable_sort(events_.begin(), events_.end(), [](const event &lhs, const event &rhs) {
            return lhs.event_time > rhs.event_time;
        });

        if (should_nof) {
            new_event_evt_.set();
        }
    }

    bool ntimer::unschedule_event(int event_type, uint64_t userdata) {
        const std::lock_guard<std::mutex> guard(lock_);

        auto res = std::find_if(events_.begin(), events_.end(),
            [&](auto evt) { return (evt.event_type == event_type) && (evt.event_user_data == userdata); });

        if (res != events_.end()) {
            events_.erase(res);

            std::stable_sort(events_.begin(), events_.end(), [](const event &lhs, const event &rhs) {
                return lhs.event_time > rhs.event_time;
            });

            return true;
        }

        return false;
    }

    std::vector<event> ntimer::snapshot_events() {
        const std::lock_guard<std::mutex> guard(lock_);
        std::vector<event> result;

        std::copy_if(events_.begin(), events_.end(), std::back_inserter(result), [this](const event &evt) {
            return event_types_[evt.event_type].in_snapshot;
        });

        return result;
    }

    void ntimer::rewind(const std::uint64_t time_us, const std::vector<event> &events) {
        const std::lock_guard<std::mutex> guard(lock_);
        const std::uint64_t now = teletimer_->microseconds();

        events_.erase(std::remove_if(events_.begin(), events_.end(), [this](const event &evt) {
            return event_types_[evt.event_type].in_snapshot;
        }), events_.end());

        for (event &evt : events_) {
            evt.event_time = time_us + ((evt.event_time > now) ? (evt.event_time - now) : 0);
        }

        events_.insert(events_.end(), events.begin(), events.end());

        std::stable_sort(events_.begin(), events_.end(), [](const event &lhs, const event &rhs) {
            return lhs.event_time > rhs.event_time;
        });

        teletimer_->set_frozen_microseconds(time_us);
    }

    bool ntimer::set_clock_frequency_mhz(const std::uint32_t cpu_mhz) {
        if (teletimer_->set_target_frequency(cpu_mhz * 10000000)) {
            CPU_HZ_ = cpu_mhz * 10000000;
            return true;
        }

        return false;
    }

    std::uint32_t ntimer::get_clock_frequency_mhz() {
        return static_cast<std::uint32_t>(CPU_HZ_ / 1000000);
    }

    int ntimer::register_event(const std::string &name, timed_callback callback, const bool in_snapshot) {
        const std::lock_guard<std::mutex> guard(lock_);

        event_type evtype;

        evtype.name = name;
        evtype.callback = callback;
        evtype.in_snapshot = in_snapshot;

        for (std::size_t i = 0; i < event_types_.size(); i++) {
            if (event_types_[i].callback == nullptr) {
                event_types_[i] = evtype;
                return static_cast<int>(i);
            }
        }

        event_types_.push_back(evtype);
        return static_cast<int>(event_types_.size() - 1);
    }

    void ntimer::remove_event(int event_type) {
        const std::lock_guard<std::mutex> guard(lock_);
        if (event_types_.size() <= event_type) {
            return;
        }

        event_types_[event_type].callback = nullptr;

        // The slot is reused by the next registration, so pending events must not outlive it
        events_.erase(std::remove_if(events_.begin(), events_.end(),
                          [event_type](const event &evt) { return evt.event_type == event_type; }),
            events_.end());
    }

    int ntimer::get_register_event(const std::string &name) {
        const std::lock_guard<std::mutex> guard(lock_);

        for (uint32_t i = 0; i < event_types_.size(); i++) {
            if ((event_types_[i].name == name) && (event_types_[i].callback != nullptr)) {
                return i;
            }
        }

        return -1;
    }

    void ntimer::unregister_all_events() {
        event_types_.clear();
    }

    bool ntimer::is_paused() const {
        return should_paused_.load();
    }

    std::uint64_t ntimer::set_paused(const bool should_pause) {
        std::unique_lock<std::mutex> unq(lock_);

        if (should_pause) {
            should_paused_ = true;
            teletimer_->stop();

            // A callback pausing its own timer cannot wait for itself
            if (timer_thread_ && (timer_thread_->get_id() != std::this_thread::get_id())) {
                callback_done_.wait(unq, [this]() { return !callback_running_; });
            }

            return 0;
        }

        if (!should_paused_) {
            return 0;
        }

        const std::uint64_t frozen_us = teletimer_->resume();
        should_paused_ = false;

        new_event_evt_.set();
        pause_evt_.set();

        return frozen_us;
    }

    realtime_level get_realtime_level_from_string(const char *c) {
        const std::string str = common::lowercase_string(std::string(c));

        if (str == "low") {
            return realtime_level_low;
        }

        if (str == "mid") {
            return realtime_level_mid;
        }

        if (str == "high") {
            return realtime_level_high;
        }

        return realtime_level_mid;
    }

    const char *get_string_of_realtime_level(const realtime_level lvl) {
        switch (lvl) {
        case realtime_level_low:
            return "low";

        case realtime_level_high:
            return "high";

        case realtime_level_mid:
            return "mid";

        default:
            break;
        }

        return nullptr;
    }
}
