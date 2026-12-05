/*
 * Copyright (c) 2018 EKA2L1 Team / Citra Team
 * 
 * This file is part of EKA2L1 project / Citra Emulator Project.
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

#pragma once

#include <kernel/kernel_obj.h>
#include <kernel/timing.h>

#include <utils/reqsts.h>

#include <memory>
#include <optional>

namespace eka2l1 {
    namespace kernel {
        class thread;
    }

    namespace kernel {
        class timer;

        struct signal_info {
            epoc::notify_info done_nof;
            timer *own_timer;
        };

        class timer : public kernel_obj {
            ntimer *timing;
            int callback_type;

            signal_info info;
            bool outstanding;
            int activate_defer_count_ = 0;
            std::optional<std::uint64_t> last_lock_tick_;
            bool lock_request_ = false;
            bool lock_synchronizing_ = false;

            // Whether the outstanding request may be completed now. Reschedules the
            // event and answers false while the guest has issued the request but not
            // yet made it active.
            bool fire_or_defer();

            bool schedule_at(kernel::thread *requester, eka2l1::ptr<epoc::request_status> sts,
                std::uint64_t deadline, bool lock_request = false);

        public:
            timer(kernel_system *kern, ntimer *timing, std::string name,
                kernel::access_type access = access_type::local_access);
            int destroy() override;
            void snapshot_state(state_archive &ar) override;

            bool after(kernel::thread *requester, eka2l1::ptr<epoc::request_status> sts,
                std::uint64_t us_signal);

            bool after_tick_queue(kernel::thread *requester, eka2l1::ptr<epoc::request_status> sts,
                std::int32_t interval);

            bool after_high_res(kernel::thread *requester, eka2l1::ptr<epoc::request_status> sts,
                std::uint32_t us_signal);

            bool after_ticks(kernel::thread *requester, eka2l1::ptr<epoc::request_status> sts,
                std::uint32_t tick_count);

            bool lock(kernel::thread *requester, eka2l1::ptr<epoc::request_status> sts,
                std::uint32_t fraction);

            bool request_finish();
            bool cancel_request();

            // Complete the outstanding request, unless it has to be deferred.
            // Must be called with the kernel lock held.
            void fire();
        };
    }
}
