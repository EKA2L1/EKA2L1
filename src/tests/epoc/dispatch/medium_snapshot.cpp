// Copyright (c) 2026 EKA2L1 Team.
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch.hpp>
#include <dispatch/dispatcher.h>

using namespace eka2l1;
using namespace eka2l1::dispatch;

namespace {
    struct fake_output : public drivers::dsp_output_stream {
        bool playing = false;
        int drops = 0;

        std::uint64_t position() override { return 0; }
        std::uint64_t real_time_position() override { return 0; }
        void get_supported_formats(std::vector<drivers::four_cc> &) override {}
        bool write(const std::uint8_t *, const std::uint32_t) override { return true; }
        bool is_playing() const override { return playing; }

        bool set_properties(const std::uint32_t freq, const std::uint8_t channels) override {
            freq_ = freq;
            channels_ = channels;
            return true;
        }

        bool start() override {
            playing = true;
            return true;
        }

        bool stop() override {
            playing = false;
            drops++;
            return true;
        }
    };

    struct stream_rig {
        dsp_manager manager;
        fake_output *output;
        std::unique_ptr<dsp_epoc_stream> stream;

        stream_rig() {
            std::unique_ptr<drivers::dsp_stream> driver_stream = std::make_unique<fake_output>();
            output = static_cast<fake_output *>(driver_stream.get());
            stream = std::make_unique<dsp_epoc_stream>(driver_stream, &manager);

            output->set_properties(16000, 2);
            output->format(drivers::PCM16_FOUR_CC_CODE);
            output->restore_stat(1000, 2000);
            stream->volume(7);
            output->start();
            stream->copied_info_.sts = 0x1234;
        }
    };
}

TEST_CASE("A stream the guest stopped later plays again after a load", "[medium_snapshot]") {
    stream_rig rig;
    dsp_medium_state state;
    rig.stream->save_state(state);

    rig.stream->retire();
    CHECK_FALSE(rig.output->is_playing());
    CHECK(rig.stream->copied_info_.empty());

    rig.output->set_properties(8000, 1);
    rig.output->format(drivers::MP3_FOUR_CC_CODE);
    rig.output->restore_stat(5, 6);
    rig.stream->volume(1);

    rig.stream->restore_state(state, nullptr);

    CHECK(rig.output->is_playing());
    CHECK(rig.output->frequency() == 16000);
    CHECK(rig.output->channel_count() == 2);
    CHECK(rig.output->format() == drivers::PCM16_FOUR_CC_CODE);
    CHECK(rig.output->samples_played() == 1000);
    CHECK(rig.output->samples_copied() == 2000);
    CHECK(rig.output->volume() == 7);
    CHECK(rig.stream->copied_info_.sts.ptr_address() == 0x1234);
}

TEST_CASE("A stream started later is silent after a load", "[medium_snapshot]") {
    stream_rig rig;
    rig.output->stop();

    dsp_medium_state state;
    rig.stream->save_state(state);
    rig.output->start();
    rig.stream->restore_state(state, nullptr);

    CHECK_FALSE(rig.output->is_playing());
}

TEST_CASE("A running stream drops what was queued after the save", "[medium_snapshot]") {
    stream_rig rig;
    dsp_medium_state state;
    rig.stream->save_state(state);

    const int drops = rig.output->drops;
    rig.stream->restore_state(state, nullptr);

    CHECK(rig.output->drops > drops);
    CHECK(rig.output->is_playing());
}

TEST_CASE("Saved mediums return to their handles", "[medium_snapshot]") {
    dsp_manager manager;

    std::unique_ptr<dsp_medium> first = std::make_unique<dsp_epoc_tone>(&manager);
    dsp_medium *saved = first.get();
    const auto handle = manager.add_object(first);
    const auto mediums = manager.mediums();

    manager.remove_object(handle);
    REQUIRE_FALSE(manager.get_object<dsp_medium>(handle));

    std::unique_ptr<dsp_medium> second = std::make_unique<dsp_epoc_tone>(&manager);
    REQUIRE(manager.add_object(second) == handle);

    manager.mediums(mediums);
    CHECK(manager.get_object<dsp_medium>(handle) == saved);
}

TEST_CASE("A tone goes back to what the guest had set up", "[medium_snapshot]") {
    dsp_manager manager;
    dsp_epoc_tone tone(&manager);
    tone.program_ = make_tone_program(440, 0, 100000);
    tone.repeats_ = 2;
    tone.volume(4);

    dsp_medium_state state;
    tone.save_state(state);

    tone.program_.clear();
    tone.repeats_ = 0;
    tone.play_generation_++;
    tone.volume(9);
    tone.restore_state(state, nullptr);

    CHECK(tone.program_.size() == 1);
    CHECK(tone.repeats_ == 2);
    CHECK(tone.volume() == 4);
    CHECK(tone.play_generation_ == state.play_generation_);
}
