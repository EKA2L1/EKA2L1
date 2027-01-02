// Copyright (c) 2026 EKA2L1 Team. Licensed under GPLv2 or later.
#include <catch2/catch.hpp>

#include <common/queue.h>
#include <drivers/graphics/graphics.h>
#include <drivers/itc.h>

#include <atomic>
#include <chrono>
#include <future>
#include <memory>
#include <thread>

using namespace eka2l1;
using namespace std::chrono_literals;

namespace {
    // Queues, runs and aborts command lists like ogl_graphics_driver. A bitmap read stays in dispatch until released.
    class held_driver : public drivers::graphics_driver {
        request_queue<drivers::command_list> list_queue_;
        std::atomic_bool should_stop_{ false };

    public:
        std::promise<void> queued;
        std::promise<void> dispatching;
        std::promise<void> release;

        held_driver()
            : graphics_driver(drivers::graphic_api::opengl) {
            // Not set by the queue itself, and a queue with room for nothing blocks every push
            list_queue_.max_pending_count_ = 128;
        }

        void run() override {
            while (!should_stop_) {
                std::optional<drivers::command_list> list = list_queue_.pop();
                if (!list) {
                    break;
                }

                for (std::size_t i = 0; i < list->size_; i++) {
                    dispatching.set_value();
                    release.get_future().wait();

                    *reinterpret_cast<std::uint8_t *>(list->base_[i].data_[4]) = 0xAB;
                    finish(list->base_[i].status_, 1);
                }

                delete[] list->base_;
            }

            {
                std::lock_guard<std::mutex> lock(mut_);
                stopped_ = true;
            }
            cond_.notify_all();
        }

        void abort() override {
            list_queue_.abort();
            {
                std::lock_guard<std::mutex> lock(mut_);
                should_stop_ = true;
            }
            cond_.notify_all();
        }

        bool aborted() const override { return should_stop_; }

        void submit_command_list(drivers::command_list &list) override {
            list_queue_.push(list);
            queued.set_value();
        }

        void update_bitmap(drivers::handle, std::size_t, const vec2 &, const vec2 &, const void *, std::size_t) override {}
        void set_viewport(const rect &) override {}
        void update_surface(void *) override {}
        void update_surface_size(const vec2 &) override {}
        void set_upscale_shader(const std::string &) override {}
        std::string get_active_upscale_shader() const override { return {}; }
        bool support_extension(drivers::graphics_driver_extension) override { return false; }
        bool query_extension_value(drivers::graphics_driver_extension_query, void *) override { return false; }
    };

    struct pending_read {
        std::shared_ptr<held_driver> driver = std::make_shared<held_driver>();
        std::shared_ptr<std::uint8_t> pixel = std::make_shared<std::uint8_t>(std::uint8_t(0));
        std::future<bool> result;

        // Detached, so that a read that never returns fails the test instead of hanging it.
        void start() {
            std::packaged_task<bool()> task([driver = driver, pixel = pixel]() {
                return drivers::read_bitmap(driver.get(), 1, point(0, 0), object_size(1, 1), 8, pixel.get());
            });

            result = task.get_future();
            std::thread(std::move(task)).detach();
        }
    };
}

TEST_CASE("A sync command the aborted driver never runs fails instead of hanging", "[drivers][sync-command]") {
    pending_read read;
    read.start();
    REQUIRE(read.driver->queued.get_future().wait_for(10s) == std::future_status::ready);

    read.driver->abort();
    read.driver->run();

    REQUIRE(read.result.wait_for(10s) == std::future_status::ready);
    REQUIRE_FALSE(read.result.get());
}

TEST_CASE("A sync command in dispatch when the driver aborts completes before its caller returns", "[drivers][sync-command]") {
    pending_read read;
    std::thread graphics([driver = read.driver]() { driver->run(); });
    read.start();
    const bool dispatched = read.driver->dispatching.get_future().wait_for(10s) == std::future_status::ready;

    read.driver->abort();
    const bool returned_early = read.result.wait_for(200ms) == std::future_status::ready;

    read.driver->release.set_value();
    graphics.join();

    REQUIRE(dispatched);
    REQUIRE_FALSE(returned_early);
    REQUIRE(read.result.wait_for(10s) == std::future_status::ready);
    REQUIRE(read.result.get());
    REQUIRE(*read.pixel == 0xAB);
}
