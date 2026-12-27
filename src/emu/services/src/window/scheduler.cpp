#include <cstdio>
/*
 * Copyright (c) 2019 EKA2L1 Team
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

#include <kernel/kernel.h>
#include <kernel/timing.h>
#include <services/window/scheduler.h>
#include <services/window/screen.h>

#include <cassert>


#if defined(__vita__)
static void vita_ws_trace(const char *event, const void *driver) {
    if (FILE *f = fopen("ux0:data/eka2l1/core.log", "a")) {
        fprintf(f, "[WS SCHED] %s driver=%p\n", event, driver);
        fclose(f);
    }
}
#endif

namespace eka2l1::epoc {
    animation_scheduler::animation_scheduler(kernel_system *kern, ntimer *timing, const int total_screen)
        : kern_(kern)
        , timing_(timing)
        , scan_driver_(nullptr)
        , callback_scheduled_(false) {
        anim_due_evt_ = timing_->register_event("anim_sched_anim_due_evt", [this](std::uint64_t screen_number, int) {
            invoke_due_animation(due_drivers_[screen_number], static_cast<int>(screen_number));
        });
        callback_evt_ = timing->register_event("anim_sched_callback_evt", [this](std::uint64_t, int) {
            idle_callback(scan_driver_);
        });

        // Make callback data
        schedules_.resize(total_screen);
        states_.resize(total_screen);
        due_drivers_.resize(total_screen);

        for (int i = 0; i < total_screen; i++) {
            schedules_[i].scheduled = false;
            states_[i].flags = screen_state::inactive;
        }
    }

    animation_scheduler::~animation_scheduler() {
        cancel_all();
    }

    bool animation_scheduler::cancel_all() {
        const std::lock_guard<std::mutex> guard(lock_);

        if (callback_evt_ == 0) {
            return false;
        }

        if (callback_scheduled_) {
            timing_->unschedule_event(callback_evt_, 0);
        }

        for (std::size_t i = 0; i < states_.size(); i++) {
            if (states_[i].flags == screen_state::scheduled) {
                timing_->unschedule_event(anim_due_evt_, i);
            }
        }

        timing_->remove_event(callback_evt_);
        timing_->remove_event(anim_due_evt_);

        callback_evt_ = 0;
        anim_due_evt_ = 0;

        return true;
    }

    void animation_scheduler::schedule(drivers::graphics_driver *driver, screen *scr, const std::uint64_t time) {
#if defined(__vita__)
        static unsigned trace_count = 0;
        if (++trace_count <= 30)
            vita_ws_trace("Schedule", driver);
#endif

        const std::lock_guard<std::mutex> guard(lock_);

        // Get screen number
        if (schedules_.size() <= scr->number) {
            return;
        }

        // Get the schedule
        anim_schedule sched;
        sched.scr = scr;
        sched.time = time;
        sched.scheduled = true;

        if (schedules_[scr->number].scheduled) {
            // Readjust the time
            schedules_[scr->number].time = time;
        } else {
            // Replace with our new sched
            schedules_[scr->number] = sched;
        }

        schedule_scans(driver);
    }

    void animation_scheduler::unschedule(const int screen_number) {
        const std::lock_guard<std::mutex> guard(lock_);

        if (schedules_.size() <= screen_number) {
            return;
        }

        schedules_[screen_number].scheduled = false;
    }

    animation_scheduler::anim_schedule *animation_scheduler::get_scheduled_screen_update(const int scr_num) {
        if (schedules_.size() <= scr_num) {
            return nullptr;
        }

        if (!schedules_[scr_num].scheduled) {
            return nullptr;
        }

        return &(schedules_[scr_num]);
    }

    std::int64_t animation_scheduler::get_due_delta(const bool force_redraw, const std::uint64_t due) {
        if (force_redraw) {
            // use granularity
            // For now, 0
            // TODO: Split animation vs redraw grace granularity
            return 0;
        }

        // TODO: Clamp to not bigger than 30 mins maybe?
        return std::max<std::int64_t>(due - timing_->microseconds(), 0);
    }

    void animation_scheduler::scan_for_redraw(drivers::graphics_driver *driver, const int screen_number, const bool force_redraw) {
        if (!driver) {
            return;
        }

        anim_schedule *sched = get_scheduled_screen_update(screen_number);

        if (sched) {
            // Get screen state, check if it's active
            // This is for future, for now we are doing all sync
            screen_state &scr_state = states_[screen_number];

            if (scr_state.flags != screen_state::active) {
                // Get the due
                const std::int64_t until_due = get_due_delta(force_redraw, sched->time);
                bool should_update = true;

                const std::uint64_t now = timing_->microseconds();

                if (scr_state.flags == screen_state::scheduled) {
                    // The screen update has been scheduled before. In that case, we need to check the time
                    // the redraw was supposed to be trigger.
                    //
                    // If the due of this schedule is sooner, cancel the existing screen redraw schedule
                    // and replace with our due.
                    //
                    // Else, wait for the existing update to finish, then do redraw.
                    if (until_due < static_cast<std::int64_t>(scr_state.time_expected_redraw) - static_cast<std::int64_t>(now)) {
                        // Cancel the schedule
                        timing_->unschedule_event(anim_due_evt_, screen_number);
                    } else {
                        should_update = false;
                    }
                }

                if (should_update) {
                    due_drivers_[screen_number] = driver;

                    if (until_due == 0) {
                        // Invoke the due right away.
                        scr_state.time_expected_redraw = now;

                        lock_.unlock();
                        invoke_due_animation(driver, screen_number);
                        lock_.lock();
                    } else {
                        scr_state.time_expected_redraw = now + until_due;
                        scr_state.flags = screen_state::scheduled;
                        timing_->schedule_event(static_cast<int64_t>(until_due), anim_due_evt_, screen_number);
                    }
                }
            }
        }
    }

    void animation_scheduler::invoke_due_animation(drivers::graphics_driver *driver, const int screen_number) {
#if defined(__vita__)
        static unsigned trace_count = 0;
        if (++trace_count <= 30)
            vita_ws_trace("Invoke redraw", driver);
#endif

        if (!driver) {
            return;
        }

        lock_.lock();

        anim_schedule *sched = get_scheduled_screen_update(screen_number);
        epoc::screen *scr = sched->scr;

        assert(sched && "The returned schedule should not be nullptr");

        sched->scheduled = false;

        lock_.unlock();

        {
            kern_->lock();

            bool full_redraw = false;

            // Do redraw, now!
            {
                const std::lock_guard<std::mutex> guard(scr->screen_mutex);
                full_redraw = scr->flags_ & epoc::screen::FLAG_SERVER_REDRAW_PENDING;
                scr->redraw(driver);
            }

            // A mapping can outlive the window. Only active DSA regions survive a normal redraw.
            if (full_redraw && (scr->active_dsa_count_ > 0)) {
                const eka2l1::rect whole(eka2l1::vec2(0, 0), scr->current_mode().size);
                scr->present_framebuffer(driver, kern_, &whole, 1);
            } else if (scr->mapped_frame == screen::mapped_frame_state::restore_pending) {
                scr->mapped_frame = screen::mapped_frame_state::hidden;
                scr->present_framebuffer(driver, kern_);
            }

            kern_->unlock();
        }

        // Transtition the state to inactive.
        {
            const std::lock_guard<std::mutex> guard(lock_);
            states_[screen_number].flags = screen_state::inactive;
        }
    }

    void animation_scheduler::idle_callback(drivers::graphics_driver *driver) {
#if defined(__vita__)
        static unsigned trace_count = 0;
        if (++trace_count <= 30)
            vita_ws_trace("Idle callback", driver);
#endif

        lock_.lock();
        callback_scheduled_ = false;

        for (int screen_num = 0; screen_num < states_.size(); screen_num++) {
            scan_for_redraw(driver, screen_num, false);
        }

        lock_.unlock();
    }

    void animation_scheduler::schedule_scans(drivers::graphics_driver *driver) {
#if defined(__vita__)
        static unsigned trace_count = 0;
        if (++trace_count <= 30)
            vita_ws_trace("Schedule scan", driver);
#endif

        // Schedule scan, create some screen update delay to be correspond with hardware.
        // TODO: Maybe get rid of this function?
        static constexpr std::uint16_t scheduled_us = 500;

        if (!callback_scheduled_) {
            // Schedule it
            scan_driver_ = driver;

            timing_->schedule_event(scheduled_us, callback_evt_, 0);
            callback_scheduled_ = true;
        }
    }

    void animation_scheduler::forget_due_times() {
        const std::lock_guard<std::mutex> guard(lock_);

        for (std::size_t i = 0; i < states_.size(); i++) {
            if (states_[i].flags == screen_state::scheduled) {
                timing_->unschedule_event(anim_due_evt_, i);
                states_[i].flags = screen_state::inactive;
            }

            schedules_[i].scheduled = false;
        }
    }
}
