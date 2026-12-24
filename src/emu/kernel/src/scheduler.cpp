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

#include <algorithm>

#include <common/algorithm.h>
#include <common/configure.h>
#include <common/log.h>

#include <functional>
#include <mutex>
#include <kernel/kernel.h>
#include <kernel/scheduler.h>
#include <kernel/thread.h>
#include <kernel/timing.h>
#include <mem/mem.h>
#include <mem/mmu.h>
#include <mem/process.h>

namespace eka2l1::kernel {
    thread_scheduler::thread_scheduler(kernel_system *kern, ntimer *timing, arm::core *cpu)
        : kern(kern)
        , timing(timing)
        , run_core(cpu)
        , core_mmu(nullptr)
        , crr_thread(nullptr)
        , crr_process(nullptr) {
        wakeup_evt = timing->get_register_event("SchedulerWakeUpThread");

        if (wakeup_evt == -1) {
            wakeup_evt = timing->register_event("SchedulerWakeUpThread", [kern](std::uint64_t userdata, std::uint64_t cycles_late) {
                const std::lock_guard<kernel_system> guard(*kern);
                kernel::thread *thr = kern->get_by_id<kernel::thread>(static_cast<kernel::uid>(userdata));

                if (thr && thr->get_exit_type() == entity_exit_type::pending) {
                    thr->notify_sleep(0);
                }
            }, true);
        }

        // !!!
        std::fill(readys, readys + sizeof(readys) / sizeof(readys[0]), nullptr);
        idle_event.reset();
    }

    thread_scheduler::~thread_scheduler() {
        stop_idling();
    }

    void thread_scheduler::stop_idling() {
        if (kern->should_core_idle_when_inactive()) {
            idle_event.set();
        }
    }

    void thread_scheduler::switch_context(kernel::thread *oldt, kernel::thread *newt) {
        if (oldt) {
            oldt->real_time_active_end();
            run_core->save_context(oldt->ctx);

            // The remaining timeslice is kept, so a thread that never blocks still
            // gets rotated behind its equal-priority peers once the slice runs out.
            if (oldt->state == thread_state::run) {
                oldt->state = thread_state::ready;
            }

            oldt->decrease_access_count();
        }

        memory_system *mem = kern->get_memory_system();

        if (!core_mmu) {
            core_mmu = mem->get_mmu(run_core);
        }

        if (newt) {
            // cancel wake up
            // timing->unschedule_event(wakeup_evt, newt->unique_id());
            crr_thread = newt;
            crr_thread->state = thread_state::run;
            crr_thread->increase_access_count();
            crr_thread->real_time_active_begin();

            mem::mem_model_process *mm_process = crr_process ? crr_process->get_mem_model() : nullptr;

            if (crr_process != newt->owning_process()) {
                // Call the callbacks and release the process, no longerneed to read it
                kern->call_process_switch_callbacks(run_core, crr_process, newt->owning_process());

                if (crr_process)
                    crr_process->decrease_access_count();

                // Reference the use of the new process here
                crr_process = newt->owning_process();
                crr_process->increase_access_count();

                mm_process = crr_process->get_mem_model();

                core_mmu->set_current_addr_space(mm_process->address_space_id());

                run_core->flush_tlb();

                // Let the core tag its translation cache with the new address
                // space so blocks survive this switch instead of being discarded.
                run_core->set_asid(mm_process->address_space_id());
            }

            run_core->load_context(crr_thread->ctx);
            //LOG_TRACE(KERNEL, "Switched to {}", crr_thread->name());
        } else {
            // No current thread is eligible to run. Let the core that this scheduler currently handle sleeps.
            crr_thread = nullptr;

            // Let free access to kernel now
            if (kern->should_core_idle_when_inactive()) {
                kern->unlock();
                idle_event.wait();
                kern->lock();
            }
        }
    }

    kernel::thread *thread_scheduler::next_ready_thread() {
        if (ready_mask[0] != 0) {
            // Check the most significant bit and get the non-empty read queue
            int non_empty = common::find_most_significant_bit_one(ready_mask[0]);

            if (non_empty > 0) {
                return readys[non_empty - 1];
            }
        }

        if (ready_mask[1] == 0) {
            return nullptr;
        }

        const int non_empty = common::find_most_significant_bit_one(ready_mask[1]);

        if (non_empty > 0) {
            return readys[non_empty + 31];
        }

        return nullptr;
    }

    void thread_scheduler::reschedule() {
        kernel::thread *crr_thread = current_thread();
        kernel::thread *next_thread = next_ready_thread();

        if (next_thread && next_thread->time == 0) {
            // A timeslice only yields to ready threads at the same priority.
            if (next_thread->scheduler_link.next != next_thread || next_thread->scheduler_link.previous != next_thread) {
                next_thread->time = next_thread->timeslice;
                // Move it to the end, and get the new thread next to it.
                readys[next_thread->real_priority] = next_thread->scheduler_link.next;
                next_thread = next_thread->scheduler_link.next;
            }
        }

        // A ready thread can briefly outlive its process's memory model during a
        // multi-step teardown. Drop the stale entries so switch_context receives a
        // runnable thread with a valid address space.
        while (next_thread) {
            kernel::process *owner = next_thread->owning_process();
            if (owner && owner->get_mem_model()) {
                break;
            }

            dequeue_thread_from_ready(next_thread);
            next_thread = next_ready_thread();
        }

        switch_context(crr_thread, next_thread);
    }

    void thread_scheduler::queue_thread_ready(kernel::thread *thr) {
        // If the ready queue at the target's thread priority is empty, add it
        if (readys[thr->real_priority] == nullptr) {
            readys[thr->real_priority] = thr;
            ready_mask[thr->real_priority >> 5] |= (1 << (thr->real_priority & 31));

            thr->scheduler_link.next = thr;
            thr->scheduler_link.previous = thr;

            // Well no need to idle anymore :D
            if (kern->should_core_idle_when_inactive() && !crr_thread)
                idle_event.set();

            return;
        }

        // Add it to the end.
        // The first thread in the queue has previous link linked to the last element
        thr->scheduler_link.previous = readys[thr->real_priority]->scheduler_link.previous;

        // Since our target thread is the last in the ready queue, the next pointer of our target thread
        // should points to the beginning of the ready queue
        thr->scheduler_link.next = readys[thr->real_priority];

        thr->scheduler_link.previous->scheduler_link.next = thr;
        readys[thr->real_priority]->scheduler_link.previous = thr;

        // Well no need to idle anymore :D
        if (kern->should_core_idle_when_inactive() && !crr_thread)
            idle_event.set();
    }

    void thread_scheduler::dequeue_thread_from_ready(kernel::thread *thr) {
        if (!(ready_mask[thr->real_priority >> 5] & (1 << (thr->real_priority & 31)))) {
            // The ready queue for this priority is empty. So what the hell
            return;
        }

        if (thr->scheduler_link.next == thr && thr->scheduler_link.previous == thr) {
            // Only one thread left for the queue. Empty the queue
            thr->scheduler_link.next = nullptr;
            thr->scheduler_link.previous = nullptr;

            readys[thr->real_priority] = nullptr;
            ready_mask[thr->real_priority >> 5] &= ~(1 << (thr->real_priority & 31));

            return;
        }

        // Dequeue
        thr->scheduler_link.next->scheduler_link.previous = thr->scheduler_link.previous;
        thr->scheduler_link.previous->scheduler_link.next = thr->scheduler_link.next;

        if (thr == readys[thr->real_priority]) {
            // The ready queue at the priority has the target thread as first element, before
            // it being removed. So let's set the first element to next robin-rounded thread
            // of the target thread
            readys[thr->real_priority] = thr->scheduler_link.next;
        }

        // Empty the link
        thr->scheduler_link.next = nullptr;
        thr->scheduler_link.previous = nullptr;
    }

    // Put the thread into the ready queue to run in the next core timing yeid
    bool thread_scheduler::schedule(kernel::thread *thr) {
        if (thr->state == thread_state::run || thr->state == thread_state::ready || thr->state == thread_state::hold_mutex_pending) {
            return false;
        }

        thr->state = thread_state::ready;

        queue_thread_ready(thr);
        kern->prepare_reschedule();

        return true;
    }

    bool thread_scheduler::sleep(kernel::thread *thr, uint32_t sl_time, const bool deque) {
        return sleep_until(thr, timing->microseconds() + static_cast<std::uint64_t>(sl_time), deque);
    }

    bool thread_scheduler::sleep_until(kernel::thread *thr, std::uint64_t deadline, const bool deque) {
        if (crr_thread != thr) {
            return false;
        }

        if (deque) {
            // It's already waiting
            if (thr->state == thread_state::wait || thr->state == thread_state::ready) {
                return false;
            }

            thr->state = thread_state::wait;
            dequeue_thread_from_ready(thr);
            kern->prepare_reschedule();
        }

        // Schedule the thread to be waken up
        timing->schedule_event_at(deadline, wakeup_evt, thr->unique_id());

        return true;
    }

    void thread_scheduler::rotate_ready_queue(kernel::thread *thr) {
        if (crr_thread != thr) {
            return;
        }

        kernel::thread *head = readys[thr->real_priority];
        if (!head || head->scheduler_link.next == head) {
            return;
        }

        head->time = head->timeslice;
        readys[thr->real_priority] = head->scheduler_link.next;

        if (head == crr_thread) {
            kern->prepare_reschedule();
        }
    }

    void thread_scheduler::unschedule_wakeup() {
        timing->unschedule_event(wakeup_evt, crr_thread->unique_id());
    }

    bool thread_scheduler::wait(kernel::thread *thr) {
        // It's already waiting
        if (thr->state == thread_state::wait || thr->state == thread_state::ready
            || thr->state == thread_state::wait_fast_sema || thr->state == thread_state::wait_mutex) {
            return false;
        }

        dequeue_thread_from_ready(thr);
        kern->prepare_reschedule();

        return true;
    }

    bool thread_scheduler::dewait(kernel::thread *thr) {
        if (thr->scheduler_link.next != nullptr || thr->scheduler_link.previous != nullptr) {
            return false;
        }

        switch (thr->state) {
        case thread_state::ready:
        case thread_state::run:
        case thread_state::stop:
            return false;

        default:
            break;
        }

        thr->state = thread_state::ready;
        thr->time = thr->timeslice;

        queue_thread_ready(thr);

        kern->prepare_reschedule();

        return true;
    }

    void thread_scheduler::snapshot_state(state_archive &ar) {
        ar(readys, ready_mask, crr_thread, crr_process);
    }

    void thread_scheduler::save_current_context() {
        if (crr_thread) {
            run_core->save_context(crr_thread->ctx);
        }
    }

    void thread_scheduler::reload_current_context() {
        if (crr_process && crr_process->get_mem_model()) {
            if (!core_mmu) {
                core_mmu = kern->get_memory_system()->get_mmu(run_core);
            }

            const mem::asid id = crr_process->get_mem_model()->address_space_id();
            core_mmu->set_current_addr_space(id);
            run_core->set_asid(id);
        }

        run_core->flush_tlb();
        run_core->clear_instruction_cache();

        if (crr_thread) {
            run_core->load_context(crr_thread->ctx);
        }

        stop_idling();
    }

    void thread_scheduler::unschedule(kernel::thread *thr) {
        if (thr->scheduler_link.next == nullptr && thr->scheduler_link.previous == nullptr) {
            return;
        }

        dequeue_thread_from_ready(thr);
    }

    bool thread_scheduler::stop(kernel::thread *thr) {
        if (wakeup_evt)
            timing->unschedule_event(wakeup_evt, thr->unique_id());

        if (thr->state == thread_state::ready) {
            unschedule(thr);
        } else if (thr->state == thread_state::run) {
            dequeue_thread_from_ready(thr);
        } else if (thr->state == thread_state::wait || thr->state == thread_state::wait_fast_sema) {
            if (thr->scheduler_link.next == nullptr && thr->scheduler_link.previous == nullptr) {
                return false;
            }

            dequeue_thread_from_ready(thr);
        }

        thr->state = thread_state::stop;

        if (crr_thread == thr) {
            kern->prepare_reschedule();
        }

        return true;
    }
}
