#pragma once

#include <psp2/kernel/cpu.h>
#include <psp2/kernel/threadmgr/thread.h>


#include <drivers/audio/audio.h>
#include <psp2/audioout.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <thread>
#include <vector>
#include <cstdio>

namespace eka2l1::drivers {

class vita_output_stream final : public audio_output_stream {
    static constexpr int frames = 512;

    data_callback callback_;
    std::thread worker_;
    std::atomic<bool> running_{false};
    std::atomic<bool> paused_{false};
    std::atomic<float> volume_{1.0f};
    std::atomic<uint64_t> position_{0};

    int port_ = -1;

    void render() {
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
                "[AFFINITY] AUDIO before=0x%08X rc=0x%08X after=0x%08X\n",
                (unsigned)before,
                (unsigned)rc,
                (unsigned)after);
            fclose(f);
        }
    }

        std::vector<int16_t> buffer(frames * channels);

        const auto period = std::chrono::microseconds(
            frames * 1000000ULL / sample_rate);

        while (running_.load()) {
            auto deadline =
                std::chrono::steady_clock::now() + period;

            std::fill(buffer.begin(), buffer.end(), 0);

            size_t produced = 0;

            bool active = !paused_.load()
                && !driver_->suspending();

            if (active) {
                produced = std::min<size_t>(
                    callback_(buffer.data(), frames),
                    frames);

                std::fill(
                    buffer.begin() + produced * channels,
                    buffer.end(), 0);

                position_.fetch_add(produced);
            }

            if (port_ >= 0) {
                float gain = volume_.load();

                for (auto &sample : buffer) {
                    sample = static_cast<int16_t>(
                        sample * gain);
                }

                int result = sceAudioOutOutput(
                    port_, buffer.data());

                if (result < 0) {
                    sceAudioOutReleasePort(port_);
                    port_ = -1;
                }
            }

            if (port_ < 0) {
                std::this_thread::sleep_until(deadline);
            }

            if (active && produced < frames) {
                if (port_ >= 0)
                    sceAudioOutOutput(port_, nullptr);

                running_.store(false);

                if (drained_callback_)
                    drained_callback_();

                break;
            }
        }
    }

public:
    vita_output_stream(
        audio_driver *driver,
        uint32_t rate,
        uint8_t ch,
        data_callback callback)
        : audio_output_stream(driver, rate, ch),
          callback_(std::move(callback)) {}

    ~vita_output_stream() override {
        stop();
    }

    bool start() override {
        paused_.store(false);

        if (running_.load())
            return true;

        stop();

        port_ = sceAudioOutOpenPort(
            SCE_AUDIO_OUT_PORT_TYPE_BGM,
            frames,
            sample_rate,
            channels == 1
                ? SCE_AUDIO_OUT_MODE_MONO
                : SCE_AUDIO_OUT_MODE_STEREO);

        printf("[VITA AUDIO] rate=%u ch=%u port=%d\n",
            static_cast<unsigned>(sample_rate),
            static_cast<unsigned>(channels),
            port_);

        running_.store(true);

        try {
            worker_ = std::thread([this]() {
                render();
            });
        } catch (...) {
            stop();
            return false;
        }

        return true;
    }

    bool stop() override {
        running_.store(false);

        if (worker_.joinable())
            worker_.join();

        if (port_ >= 0) {
            sceAudioOutReleasePort(port_);
            port_ = -1;
        }

        paused_.store(false);
        return true;
    }

    void pause() override {
        paused_.store(true);
    }

    bool is_playing() override {
        return running_.load() && !paused_.load();
    }

    bool is_pausing() override {
        return paused_.load();
    }

    bool set_volume(float value) override {
        volume_.store(std::clamp(value, 0.0f, 1.0f));
        return true;
    }

    float get_volume() const override {
        return volume_.load();
    }

    bool current_frame_position(uint64_t *pos) override {
        if (!pos)
            return false;

        *pos = position_.load();
        return true;
    }
};

class vita_audio_driver final : public audio_driver {
public:
    vita_audio_driver(uint32_t volume, player_type midi)
        : audio_driver(volume, midi) {}

    std::unique_ptr<audio_output_stream>
    new_output_stream(
        uint32_t rate,
        uint8_t channels,
        data_callback callback) override {

        if (!rate || channels < 1 || channels > 2)
            return nullptr;

        return std::make_unique<vita_output_stream>(
            this, rate, channels, std::move(callback));
    }

    std::unique_ptr<audio_input_stream>
    new_input_stream(
        uint32_t rate,
        uint8_t channels,
        data_callback callback) override {
        return nullptr;
    }

    uint32_t native_sample_rate() override {
        return 48000;
    }
};

}
