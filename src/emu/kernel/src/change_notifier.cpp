/*
 * Copyright (c) 2018 EKA2L1 Team.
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
#include <mem/mem.h>
#include <mem/ptr.h>

#include <kernel/change_notifier.h>

#include <common/chunkyseri.h>
#include <common/cvt.h>
#include <common/random.h>

#include <utils/err.h>

#include <utility>

namespace eka2l1 {
    namespace kernel {
        change_notifier::change_notifier(kernel_system *kern)
            : eka2l1::kernel::kernel_obj(kern, "changenotifier" + common::to_string(eka2l1::random()),
                nullptr, kernel::access_type::local_access) {
            obj_type = object_type::change_notifier;

            // A new notifier reports every change, so the first logon completes at once with this mask.
            static constexpr std::uint32_t CHANGES_UP_TO_OUT_OF_MEMORY = 0x7F;
            static constexpr std::uint32_t CHANGES_THRASH_LEVEL = 0x100;
            changes_ = CHANGES_UP_TO_OUT_OF_MEMORY | ((kern->get_epoc_version() >= epocver::epoc95) ? CHANGES_THRASH_LEVEL : 0);
        }

        bool change_notifier::logon(eka2l1::ptr<epoc::request_status> request_sts) {
            // If this is already logon
            if (req_info_.sts) {
                return false;
            }

            req_info_.requester = kern->crr_thread();
            req_info_.sts = request_sts;

            // NOTE: EKA1's change notifier does not change status to pending in euser.dll
            // So we need to do extra check here. So far this seems like the only instance in the library
            // This should fix stray signal
            req_info_.pending();

            if (changes_) {
                req_info_.complete(static_cast<int>(std::exchange(changes_, 0)));
            }

            return true;
        }

        bool change_notifier::logon_cancel() {
            if (req_info_.empty()) {
                return false;
            }

            req_info_.complete(epoc::error_cancel);
            return true;
        }

        void change_notifier::notify_change_requester() {
            req_info_.complete(epoc::error_none);
        }

        void change_notifier::snapshot_state(state_archive &ar) {
            kernel_obj::snapshot_state(ar);
            ar(req_info_, changes_);
        }

        void change_notifier::do_state(common::chunkyseri &seri) {
            req_info_.do_state(seri);
            seri.absorb(changes_);
        }
    }
}
