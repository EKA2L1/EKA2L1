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

#include <services/audio/mmf/common.h>
#include <services/audio/mmf/dev.h>
#include <utils/err.h>

#include <config/config.h>

#include <kernel/kernel.h>
#include <system/epoc.h>

#include <common/algorithm.h>
#include <common/log.h>

#include <optional>

namespace eka2l1 {
    static const char *MMF_DEV_SERVER_NAME = "!MMFDevServer";
    static constexpr std::uint32_t MMF_BUFFER_SIZE_ALIGN = 0x800;
    static constexpr std::uint32_t MMF_BUFFER_SIZE_MIN = 0x800;
    static constexpr std::uint32_t MMF_BUFFER_SIZE_MAX = 0x4000;
    static constexpr std::uint32_t MMF_BUFFER_SIZE_DEFAULT = 0x1000;

    static std::uint32_t recommended_mono_buffer_size(const std::uint32_t sample_rate) {
        if (sample_rate < 16000) {
            return MMF_BUFFER_SIZE_MIN;
        }

        if (sample_rate < 24000) {
            return 0x1000;
        }

        if (sample_rate < 44100) {
            return 0x2000;
        }

        if (sample_rate < 88200) {
            return 0x3000;
        }

        return MMF_BUFFER_SIZE_MAX;
    }

    // Keeps the buffer duration independent of the channel count: clients that fill a fixed
    // fraction of the buffer once per frame underrun at stereo otherwise.
    static std::uint32_t recommended_buffer_size(const std::uint32_t sample_rate, const std::uint32_t channels) {
        return common::clamp<std::uint32_t>(MMF_BUFFER_SIZE_MIN, MMF_BUFFER_SIZE_MAX,
            recommended_mono_buffer_size(sample_rate) * common::max<std::uint32_t>(channels, 1));
    }

    const std::uint32_t freq_enum_to_number(const epoc::mmf_sample_rate rate) {
        switch (rate) {
        case epoc::mmf_sample_rate_8000hz:
            return 8000;

        case epoc::mmf_sample_rate_11025hz:
            return 11025;

        case epoc::mmf_sample_rate_12000hz:
            return 12000;

        case epoc::mmf_sample_rate_16000hz:
            return 16000;

        case epoc::mmf_sample_rate_22050hz:
            return 22050;

        case epoc::mmf_sample_rate_24000hz:
            return 24000;

        case epoc::mmf_sample_rate_32000hz:
            return 32000;

        case epoc::mmf_sample_rate_44100hz:
            return 44100;

        case epoc::mmf_sample_rate_48000hz:
            return 48000;

        case epoc::mmf_sample_rate_64000hz:
            return 64000;

        case epoc::mmf_sample_rate_88200hz:
            return 88200;

        case epoc::mmf_sample_rate_96000hz:
            return 96000;

        default:
            break;
        }

        return 8000;
    }

    const std::optional<std::uint32_t> mmf_format_to_fourcc(const std::uint32_t format) {
        std::uint32_t target_fourcc = 0;

        switch (format) {
        case epoc::mmf_encoding_8bit_pcm:
            target_fourcc = drivers::PCM8_FOUR_CC_CODE;
            break;

        case epoc::mmf_encoding_16bit_pcm:
            target_fourcc = drivers::PCM16_FOUR_CC_CODE;
            break;

        default:
            return std::nullopt;
        }

        return target_fourcc;
    }

    inline std::uint32_t duration_to_samples(const std::uint32_t duration_ms, const epoc::mmf_sample_rate rate) {
        static constexpr std::uint64_t MS_PER_SEC = 1000;
        return static_cast<std::uint32_t>(static_cast<std::uint64_t>(duration_ms * freq_enum_to_number(rate) / MS_PER_SEC));
    }

    inline std::uint32_t samples_to_bytes(const std::uint32_t sample_count, const epoc::mmf_capabilities &caps) {
        return caps.average_bytes_per_sample() * sample_count;
    }

    inline std::uint32_t duration_to_bytes(const std::uint32_t duration_ms, const epoc::mmf_capabilities &caps) {
        return duration_to_samples(duration_ms, static_cast<epoc::mmf_sample_rate>(caps.rate_)) * caps.average_bytes_per_sample();
    }

    std::uint32_t epoc::mmf_capabilities::average_bytes_per_sample() const {
        std::uint8_t bb = 0;

        switch (encoding_) {
        case epoc::mmf_encoding_8bit_pcm:
        case epoc::mmf_encoding_8bit_alaw:
        case epoc::mmf_encoding_8bit_mulaw:
            bb = 1;
            break;

        case epoc::mmf_encoding_16bit_pcm:
            bb = 2;
            break;

        default:
            return 0;
        }

        return bb * channels_;
    }

    std::uint32_t epoc::mmf_capabilities::buffer_size_recommended() const {
        return common::align(average_bytes_per_sample() * freq_enum_to_number(static_cast<epoc::mmf_sample_rate>(rate_)) / 4, MMF_BUFFER_SIZE_ALIGN, 0);
    }

    mmf_dev_server::mmf_dev_server(eka2l1::system *sys)
        : service::typical_server(sys, MMF_DEV_SERVER_NAME) {
        config::state *state = sys->get_config();
        if (state && state->report_mmfdev_underflow) {
            flags_ |= FLAG_ENABLE_UNDERFLOW_REPORT;
        }
    }

    void mmf_dev_server::connect(service::ipc_context &context) {
        create_session<mmf_dev_server_session>(&context);
        context.complete(epoc::error_none);
    }

    mmf_dev_server_session::mmf_dev_server_session(service::typical_server *serv, kernel::uid client_ss_uid, epoc::version client_version)
        : service::typical_session(serv, client_ss_uid, client_version)
        , last_buffer_(0)
        , buffer_chunk_(nullptr)
        , last_buffer_handle_(0)
        , record_chunk_published_(false)
        , stream_state_(epoc::mmf_state_idle)
        , desired_state_(epoc::mmf_state_idle)
        , stream_(nullptr)
        , volume_(5)
        , left_balance_(50)
        , right_balance_(50)
        , underflow_event_(-1)
        , volume_ramp_us_(0)
        , buffer_buf_(nullptr)
        , evt_msg_queue_(nullptr) {
        conf_.channels_ = 1;
        conf_.rate_ = epoc::mmf_sample_rate_8000hz;
        conf_.buffer_size_ = MMF_BUFFER_SIZE_DEFAULT;
        conf_.encoding_ = epoc::mmf_encoding_16bit_pcm; 
    }

    mmf_dev_server_session::~mmf_dev_server_session() {
        mmf_dev_server *serv = server<mmf_dev_server>();
        kernel_system *kern = serv->get_kernel_object_owner();
        ntimer *timing = kern->get_ntimer();
        
        if (stream_)
            stream_->stop();

        if (serv->report_inactive_underflow()) {
            timing->unschedule_event(underflow_event_, static_cast<std::uint64_t>(client_ss_uid_));
        }

        set_event_msg_queue(nullptr);
    }

    void mmf_dev_server_session::snapshot_state(kernel::state_archive &ar) {
        typical_session::snapshot_state(ar);

        const std::lock_guard<std::mutex> guard(dev_access_lock_);

        const bool was_recording = is_recording_stream();
        bool has_stream = (stream_ != nullptr);
        std::uint64_t played = stream_ ? stream_->samples_played() : 0;
        std::uint64_t copied = stream_ ? stream_->samples_copied() : 0;
        drivers::four_cc format = stream_ ? stream_->format() : 0;

        // Chunks and queues are the kernel's, their sets have to match for a load
        ar(pri_, last_buffer_, four_ccs_, conf_, input_cc_, stream_state_, desired_state_, buffer_chunk_,
            last_buffer_handle_, record_chunk_published_, finish_info_, buffer_info_, buffer_buf_, volume_,
            volume_ramp_us_, left_balance_, right_balance_, evt_msg_queue_, has_stream, played, copied, format);

        if (!ar.loading()) {
            return;
        }

        if (stream_) {
            // Queued audio is dropped, which makes a started stream ask for more
            stream_->stop();
        }

        if (!has_stream) {
            stream_.reset();
            return;
        }

        if (!stream_ || (was_recording != is_recording_stream())) {
            init_stream_through_state();
        }

        if (!stream_) {
            return;
        }

        if (stream_->format() != format) {
            stream_->format(format);
        }

        stream_->set_properties(freq_enum_to_number(static_cast<epoc::mmf_sample_rate>(conf_.rate_)),
            static_cast<std::uint8_t>(conf_.channels_));

        if (!is_recording_stream()) {
            static_cast<drivers::dsp_output_stream *>(stream_.get())->volume(volume_ * 10);
        }

        if (stream_state_ != epoc::mmf_state_idle) {
            stream_->start();
        }

        stream_->restore_stat(played, copied);
    }

    void mmf_dev_server_session::set_event_msg_queue(kernel::msg_queue *queue) {
        // The server opens its own handle to the queue, so it outlives the client's.
        if (queue) {
            queue->increase_access_count();
        }

        if (evt_msg_queue_) {
            evt_msg_queue_->decrease_access_count();
        }

        evt_msg_queue_ = queue;
    }

    void mmf_dev_server_session::complete_play(const std::int32_t error) {
        stop();

        if (evt_msg_queue_) {
            send_event_to_msg_queue(epoc::mmf_dev_sound_queue_item(epoc::mmf_dev_newarch_play_error_evt, error));
        } else {
            finish_info_.complete(error);
        }
    }

    void mmf_dev_server_session::complete_record(const std::int32_t error) {
        stop();

        if (evt_msg_queue_) {
            send_event_to_msg_queue(epoc::mmf_dev_sound_queue_item(epoc::mmf_dev_newarch_record_error_evt, error));
        } else {
            finish_info_.complete(error);
        }
    }

    void mmf_dev_server_session::init_stream_through_state() {
        drivers::audio_driver *drv = server<mmf_dev_server>()->get_system()->get_audio_driver();

        // TODO: Add callback to report underflow (data completed playing, but no new data supplied)
        switch (desired_state_) {
        case epoc::mmf_state_playing:
        case epoc::mmf_state_tone_playing:
            stream_ = drivers::new_dsp_out_stream(drv, drivers::dsp_stream_backend::dsp_stream_backend_ffmpeg);
            stream_->set_properties(freq_enum_to_number(static_cast<epoc::mmf_sample_rate>(conf_.rate_)),
                static_cast<std::uint8_t>(conf_.channels_));

            reinterpret_cast<drivers::dsp_output_stream *>(stream_.get())->volume(volume_ * 10);

            // Register complete callback
            stream_->register_callback(
                drivers::dsp_stream_notification_more_buffer, [this](void *userdata) {
                    kernel_system *kern = server<mmf_dev_server>()->get_kernel_object_owner();
                    // RAII so the kernel lock is released even if the completion
                    // body throws: this callback runs on the host audio render
                    // thread, whose noexcept boundary swallows the exception, so
                    // a manual unlock would leak the kernel lock and wedge the
                    // whole emulator (os/timing/input threads block on it).
                    std::unique_lock<kernel_system> kern_guard(*kern, std::try_to_lock);
                    if (!kern_guard.owns_lock()) {
                        return false;
                    }

                    {
                        // Keep the established kernel -> session lock order.
                        const std::lock_guard<std::mutex> guard(dev_access_lock_);
                        if (stream_state_ == epoc::mmf_state_idle) {
                            // A render callback that lost the race with Stop must not reach the client.
                            return true;
                        }

                        if (last_buffer_) {
                            complete_play(epoc::error_underflow);
                        } else {
                            do_report_buffer_to_be_filled();
                        }
                    }

                    return true;
                },
                nullptr);

            break;

        case epoc::mmf_state_recording:
            stream_ = drivers::new_dsp_in_stream(drv, drivers::dsp_stream_backend::dsp_stream_backend_ffmpeg);
            stream_->set_properties(freq_enum_to_number(static_cast<epoc::mmf_sample_rate>(conf_.rate_)),
                static_cast<std::uint8_t>(conf_.channels_));

            // Register complete callback
            stream_->register_callback(
                drivers::dsp_stream_notification_more_buffer, [this](void *userdata) {
                    kernel_system *kern = server<mmf_dev_server>()->get_kernel_object_owner();
                    // RAII so the kernel lock is released even if the completion
                    // body throws (see the playback path above).
                    std::unique_lock<kernel_system> kern_guard(*kern, std::try_to_lock);
                    if (!kern_guard.owns_lock()) {
                        return false;
                    }

                    {
                        // Keep the established kernel -> session lock order.
                        const std::lock_guard<std::mutex> guard(dev_access_lock_);
                        if (stream_state_ == epoc::mmf_state_idle) {
                            return true;
                        }

                        if (last_buffer_) {
                            complete_record(epoc::error_underflow);
                        } else {
                            do_report_buffer_to_be_emptied();
                        }
                    }

                    return true;
                },
                nullptr);

            break;

        default:
            LOG_ERROR(SERVICE_MMFAUD, "Unsupported MMF state {}", static_cast<int>(desired_state_));
            break;
        }
    }

    void mmf_dev_server_session::max_volume(service::ipc_context *ctx) {
        std::optional<epoc::mmf_dev_sound_proxy_settings> settings
            = ctx->get_argument_data_from_descriptor<epoc::mmf_dev_sound_proxy_settings>(2);

        if (!settings) {
            ctx->complete(epoc::error_argument);
            return;
        }

        settings->max_vol_ = 10;

        ctx->write_data_to_descriptor_argument<epoc::mmf_dev_sound_proxy_settings>(2, settings.value());
        ctx->complete(epoc::error_none);
    }

    void mmf_dev_server_session::volume(service::ipc_context *ctx) {
        std::optional<epoc::mmf_dev_sound_proxy_settings> settings
            = ctx->get_argument_data_from_descriptor<epoc::mmf_dev_sound_proxy_settings>(2);

        if (!settings) {
            ctx->complete(epoc::error_argument);
            return;
        }

        settings->vol_ = volume_;

        ctx->write_data_to_descriptor_argument<epoc::mmf_dev_sound_proxy_settings>(2, settings.value());
        ctx->complete(epoc::error_none);
    }

    void mmf_dev_server_session::set_priority_settings(service::ipc_context *ctx) {
        std::optional<epoc::mmf_priority_settings> pri_settings = ctx->get_argument_data_from_descriptor<epoc::mmf_priority_settings>(1);

        if (!pri_settings) {
            ctx->complete(epoc::error_argument);
            return;
        }

        pri_ = std::move(pri_settings.value());
        ctx->complete(epoc::error_none);
    }

    void mmf_dev_server_session::set_volume(service::ipc_context *ctx) {
        std::optional<epoc::mmf_dev_sound_proxy_settings> settings
            = ctx->get_argument_data_from_descriptor<epoc::mmf_dev_sound_proxy_settings>(1);

        if (!settings) {
            ctx->complete(epoc::error_argument);
            return;
        }

        volume_ = common::clamp<std::uint32_t>(0, 10, settings->vol_);

        if (stream_)
            (reinterpret_cast<drivers::dsp_output_stream *>(stream_.get()))->volume(volume_);

        ctx->complete(epoc::error_none);
    }

    void mmf_dev_server_session::set_gain(service::ipc_context *ctx) {
        std::optional<epoc::mmf_dev_sound_proxy_settings> settings
            = ctx->get_argument_data_from_descriptor<epoc::mmf_dev_sound_proxy_settings>(1);

        if (!settings) {
            ctx->complete(epoc::error_argument);
            return;
        }

        if (!is_recording_stream()) {
            ctx->complete(epoc::error_not_supported);
            return;
        }

        if (stream_) {
            recording_stream()->gain(static_cast<std::uint8_t>(settings->gain_));
        }

        ctx->complete(epoc::error_none);
    }

    void mmf_dev_server_session::gain(service::ipc_context *ctx) {
        std::optional<epoc::mmf_dev_sound_proxy_settings> settings
            = ctx->get_argument_data_from_descriptor<epoc::mmf_dev_sound_proxy_settings>(2);

        if (!settings || !stream_) {
            ctx->complete(epoc::error_argument);
            return;
        }

        if (!is_recording_stream()) {
            ctx->complete(epoc::error_not_supported);
            return;
        }

        settings->gain_ = recording_stream()->gain();

        ctx->write_data_to_descriptor_argument<epoc::mmf_dev_sound_proxy_settings>(2, settings.value());
        ctx->complete(epoc::error_none);
    }

    void mmf_dev_server_session::max_gain(service::ipc_context *ctx) {
        std::optional<epoc::mmf_dev_sound_proxy_settings> settings
            = ctx->get_argument_data_from_descriptor<epoc::mmf_dev_sound_proxy_settings>(2);

        if (!settings || !stream_) {
            ctx->complete(epoc::error_argument);
            return;
        }

        if (!is_recording_stream()) {
            ctx->complete(epoc::error_not_supported);
            return;
        }

        settings->max_gain_ = recording_stream()->max_gain();

        ctx->write_data_to_descriptor_argument<epoc::mmf_dev_sound_proxy_settings>(2, settings.value());
        ctx->complete(epoc::error_none);
    }

    void mmf_dev_server_session::play_balance(service::ipc_context *ctx) {
        std::optional<epoc::mmf_dev_sound_proxy_settings> settings
            = ctx->get_argument_data_from_descriptor<epoc::mmf_dev_sound_proxy_settings>(2);

        if (!settings) {
            ctx->complete(epoc::error_argument);
            return;
        }

        settings->left_percentage_ = left_balance_;
        settings->right_percentage_ = right_balance_;

        ctx->write_data_to_descriptor_argument<epoc::mmf_dev_sound_proxy_settings>(2, settings.value());
        ctx->complete(epoc::error_none);
    }

    void mmf_dev_server_session::set_play_balance(service::ipc_context *ctx) {
        std::optional<epoc::mmf_dev_sound_proxy_settings> settings
            = ctx->get_argument_data_from_descriptor<epoc::mmf_dev_sound_proxy_settings>(1);

        if (!settings) {
            ctx->complete(epoc::error_argument);
            return;
        }

        // TODO: Mixing audio with this arguments in stream
        left_balance_ = settings->left_percentage_;
        right_balance_ = settings->right_percentage_;

        ctx->complete(epoc::error_none);
    }

    bool mmf_dev_server_session::open_event_msg_queue(service::ipc_context *ctx) {
        kernel_system *kern = ctx->sys->get_kernel_system();
        auto *queue = kern->get_kernel_obj_raw(ctx->msg->args.args[2], ctx->msg->own_thr);
        if (!queue || queue->get_object_type() != kernel::object_type::msg_queue) {
            ctx->complete(epoc::error_bad_handle);
            return false;
        }

        set_event_msg_queue(static_cast<kernel::msg_queue *>(queue));
        return true;
    }

    void mmf_dev_server_session::init3(service::ipc_context *ctx, bool uses_event_queue) {
        if (stream_ && stream_->is_playing()) {
            ctx->complete(epoc::error_in_use);
            return;
        }

        std::optional<epoc::mmf_dev_sound_proxy_settings> state_settings
            = ctx->get_argument_data_from_descriptor<epoc::mmf_dev_sound_proxy_settings>(1);

        if (!state_settings.has_value()) {
            ctx->complete(epoc::error_argument);
            return;
        }

        epoc::mmf_state state_wanted = static_cast<epoc::mmf_state>(state_settings->state_);
        if ((state_wanted != epoc::mmf_state_playing) && (state_wanted != epoc::mmf_state_tone_playing)
            && (state_wanted != epoc::mmf_state_recording) && (state_wanted != epoc::mmf_state_playing_recording)) {
            ctx->complete(epoc::error_not_supported);
            return;
        }

        if (uses_event_queue && !open_event_msg_queue(ctx)) {
            return;
        }

        std::uint32_t target_fourcc = state_settings->four_cc_;

        desired_state_ = state_wanted;
        init_stream_through_state();

        if (!stream_->format(target_fourcc)) {
            LOG_ERROR(SERVICE_MMFAUD, "Failed to set target audio format");

            if (!evt_msg_queue_) {
                ctx->complete(epoc::error_general);
            } else {
                send_event_to_msg_queue(epoc::mmf_dev_sound_queue_item(epoc::mmf_dev_newarch_init_complete_evt,
                    epoc::error_general));

                ctx->complete(epoc::error_none);
            }

            return;
        }

        send_event_to_msg_queue(epoc::mmf_dev_sound_queue_item(epoc::mmf_dev_newarch_init_complete_evt));
        ctx->complete(epoc::error_none);
    }

    void mmf_dev_server_session::send_event_to_msg_queue(const epoc::mmf_dev_sound_queue_item &item) {
        if (!evt_msg_queue_) {
            return;
        }

        evt_msg_queue_->send(&item, sizeof(epoc::mmf_dev_sound_queue_item));
    }

    void mmf_dev_server_session::init0(service::ipc_context *ctx, bool uses_event_queue) {
        if (stream_ && stream_->is_playing()) {
            ctx->complete(epoc::error_in_use);
            return;
        }

        std::optional<epoc::mmf_dev_sound_proxy_settings> state_settings
            = ctx->get_argument_data_from_descriptor<epoc::mmf_dev_sound_proxy_settings>(1);

        if (!state_settings.has_value()) {
            ctx->complete(epoc::error_argument);
            return;
        }

        epoc::mmf_state state_wanted = static_cast<epoc::mmf_state>(state_settings->state_);
        if ((state_wanted != epoc::mmf_state_playing) && (state_wanted != epoc::mmf_state_tone_playing)
            && (state_wanted != epoc::mmf_state_recording) && (state_wanted != epoc::mmf_state_playing_recording)) {
            ctx->complete(epoc::error_not_supported);
            return;
        }

        if (uses_event_queue && !open_event_msg_queue(ctx)) {
            return;
        }

        desired_state_ = state_wanted;
        init_stream_through_state();
        send_event_to_msg_queue(epoc::mmf_dev_sound_queue_item(epoc::mmf_dev_newarch_init_complete_evt));

        ctx->complete(epoc::error_none);
    }

    epoc::mmf_capabilities mmf_dev_server_session::get_caps() {
        epoc::mmf_capabilities caps;

        // Capabilities use a mono/stereo bitmask, unlike the configured channel count.
        caps.channels_ = is_recording_stream() ? 1 : (1 | 2);
        caps.encoding_ = epoc::mmf_encoding_16bit_pcm;
        caps.rate_ = epoc::mmf_sample_rate_8000hz | epoc::mmf_sample_rate_11025hz | 
            epoc::mmf_sample_rate_12000hz | epoc::mmf_sample_rate_16000hz | epoc::mmf_sample_rate_22050hz |
            epoc::mmf_sample_rate_24000hz | epoc::mmf_sample_rate_32000hz | epoc::mmf_sample_rate_44100hz |
            epoc::mmf_sample_rate_48000hz | epoc::mmf_sample_rate_64000hz | epoc::mmf_sample_rate_88200hz |
            epoc::mmf_sample_rate_96000hz;

        caps.buffer_size_ = MMF_BUFFER_SIZE_DEFAULT;

        return caps;
    }

    void mmf_dev_server_session::capabilities(service::ipc_context *ctx) {
        std::optional<epoc::mmf_dev_sound_proxy_settings> settings
            = ctx->get_argument_data_from_descriptor<epoc::mmf_dev_sound_proxy_settings>(2);

        if (!settings) {
            ctx->complete(epoc::error_argument);
            return;
        }

        settings->caps_ = get_caps();

        ctx->write_data_to_descriptor_argument<epoc::mmf_dev_sound_proxy_settings>(2, settings.value());
        ctx->complete(epoc::error_none);
    }

    void mmf_dev_server_session::set_config(service::ipc_context *ctx) {
        if (!stream_) {
            ctx->complete(epoc::error_not_ready);
            return;
        }

        std::optional<epoc::mmf_dev_sound_proxy_settings> settings
            = ctx->get_argument_data_from_descriptor<epoc::mmf_dev_sound_proxy_settings>(1);

        if (!settings) {
            ctx->complete(epoc::error_argument);
            return;
        }

        conf_ = settings->conf_;

        const std::uint32_t freq = freq_enum_to_number(static_cast<epoc::mmf_sample_rate>(conf_.rate_));

        conf_.buffer_size_ = static_cast<std::int32_t>(recommended_buffer_size(freq, conf_.channels_));

        stream_->set_properties(freq, conf_.channels_);
        ctx->complete(epoc::error_none);
    }

    void mmf_dev_server_session::get_config(service::ipc_context *ctx) {
        std::optional<epoc::mmf_dev_sound_proxy_settings> settings
            = ctx->get_argument_data_from_descriptor<epoc::mmf_dev_sound_proxy_settings>(2);

        if (!settings) {
            ctx->complete(epoc::error_argument);
            return;
        }

        settings->conf_ = conf_;

        ctx->write_data_to_descriptor_argument<epoc::mmf_dev_sound_proxy_settings>(2, settings.value());
        ctx->complete(epoc::error_none);
    }

    void mmf_dev_server_session::get_supported_input_data_types() {
        four_ccs_.clear();
        four_ccs_.push_back(PCM8_CC);
        four_ccs_.push_back(PCM16_CC);
        four_ccs_.push_back(MP3_CC);
        four_ccs_.push_back(AAC_CC);
        four_ccs_.push_back(WAV_CC);
    }

    void mmf_dev_server_session::get_supported_input_data_types(service::ipc_context *ctx) {
        get_supported_input_data_types();
        ctx->write_data_to_descriptor_argument<int>(2, static_cast<int>(four_ccs_.size()));
        ctx->complete(epoc::error_none);
    }

    void mmf_dev_server_session::copy_fourcc_array(service::ipc_context *ctx) {
        ctx->write_data_to_descriptor_argument(2, reinterpret_cast<const std::uint8_t *>(four_ccs_.data()),
            static_cast<std::uint32_t>(four_ccs_.size() * sizeof(std::uint32_t)));

        ctx->complete(epoc::error_none);
    }

    void mmf_dev_server_session::set_volume_ramp(service::ipc_context *ctx) {
        std::optional<epoc::mmf_dev_sound_proxy_settings> settings
            = ctx->get_argument_data_from_descriptor<epoc::mmf_dev_sound_proxy_settings>(2);

        if (!settings) {
            ctx->complete(epoc::error_argument);
            return;
        }

        volume_ramp_us_ = settings->duration_;
        ctx->complete(epoc::error_none);
    }

    void mmf_dev_server_session::samples_played(service::ipc_context *ctx) {
        ctx->write_data_to_descriptor_argument<std::uint32_t>(2, stream_->samples_played());
        ctx->complete(epoc::error_none);
    }

    void mmf_dev_server_session::samples_recorded(service::ipc_context *ctx) {
        if (!stream_ || !is_recording_stream()) {
            ctx->complete(epoc::error_not_ready);
            return;
        }

        ctx->write_data_to_descriptor_argument<std::uint32_t>(2, stream_->samples_played());
        ctx->complete(epoc::error_none);
    }

    void mmf_dev_server_session::stop() {
        if (stream_) {
            stream_->stop();
        }
        stream_state_ = epoc::mmf_state_idle;

        mmf_dev_server *serv = server<mmf_dev_server>();

        if (serv->report_inactive_underflow()) {
            kernel_system *kern = serv->get_kernel_object_owner();
            ntimer *timing = kern->get_ntimer();
            
            timing->unschedule_event(underflow_event_, static_cast<std::uint64_t>(client_ss_uid_));
        }

        // Done waiting for all notifications to be completed/ignored, it's time to do deref buffer chunk
        deref_audio_buffer_chunk();
    }

    void mmf_dev_server_session::stop(service::ipc_context *ctx) {
        stop();

        // Events queued before the stop are dropped, the client must not see them afterwards.
        if (evt_msg_queue_) {
            epoc::mmf_dev_sound_queue_item stale(0);
            while (evt_msg_queue_->receive(&stale, sizeof(epoc::mmf_dev_sound_queue_item))) {
            }
        }

        ctx->complete(epoc::error_none);
    }

    void mmf_dev_server_session::close(service::ipc_context *ctx) {
        // Same for now
        stop(ctx);
    }

    void mmf_dev_server_session::play_init(service::ipc_context *ctx) {
        if (stream_state_ != epoc::mmf_state_idle) {
            if ((stream_state_ == epoc::mmf_state_playing) || (stream_state_ == epoc::mmf_state_playing_recording)) {
                ctx->complete(epoc::error_none);
            } else {
                ctx->complete(epoc::error_not_ready);
            }

            return;
        }

        stream_state_ = desired_state_;

        // The client owns the first buffer until it plays it, so the render callback must not ask again.
        if (desired_state_ == epoc::mmf_state_playing) {
            static_cast<drivers::dsp_output_stream *>(stream_.get())->reserve_buffer_request();
        }
        do_report_buffer_to_be_filled();
        stream_->start();

        ctx->complete(epoc::error_none);
    }

    void mmf_dev_server_session::record_init(service::ipc_context *ctx) {
        if (stream_state_ != epoc::mmf_state_idle) {
            if ((stream_state_ == epoc::mmf_state_recording) || (stream_state_ == epoc::mmf_state_playing_recording)) {
                ctx->complete(epoc::error_none);
            } else {
                ctx->complete(epoc::error_not_ready);
            }

            return;
        }

        stream_state_ = desired_state_;

        // Queue buffer to receive the recorded data
        do_submit_buffer_data_receive();
        stream_->start();

        ctx->complete(epoc::error_none);
    }

    void mmf_dev_server_session::async_command(service::ipc_context *ctx) {
        auto pack = ctx->get_argument_data_from_descriptor<epoc::mmf_msg_destination>(0);
        std::optional<std::string> arg1 = ctx->get_argument_value<std::string>(1);
        std::optional<std::string> arg2 = ctx->get_argument_value<std::string>(2);

        LOG_TRACE(SERVICE_MMFAUD, "Async command stubbed");
    }

    void mmf_dev_server_session::request_resource_notification(service::ipc_context *ctx) {
        LOG_TRACE(SERVICE_MMFAUD, "Request resource notification stubbed");
        ctx->complete(epoc::error_none);
    }

    void mmf_dev_server_session::cancel_complete_error(service::ipc_context *ctx) {
        const std::lock_guard<std::mutex> guard(dev_access_lock_);

        finish_info_.complete(epoc::error_cancel);
        ctx->complete(epoc::error_none);
    }

    void mmf_dev_server_session::cancel_get_buffer(service::ipc_context *ctx) {
        const std::lock_guard<std::mutex> guard(dev_access_lock_);

        buffer_info_.complete(epoc::error_cancel);
        ctx->complete(epoc::error_none);
    }

    void mmf_dev_server_session::deref_audio_buffer_chunk() {
        kernel_system *kern = server<mmf_dev_server>()->get_kernel_object_owner();

        if (buffer_chunk_) {
            buffer_chunk_->decrease_access_count();
            if (buffer_chunk_->get_access_count() == 0) {
                kern->destroy(buffer_chunk_);
            }

            // Don't care about it, not our problem anymore
            buffer_chunk_ = nullptr;
        }
    }

    void mmf_dev_server_session::do_report_buffer_to_be_emptied() {
        mmf_dev_server *serv = server<mmf_dev_server>();

        kernel_system *kern = serv->get_kernel_object_owner();
        epocver ver_use = kern->get_epoc_version();

        bool first_time = !buffer_chunk_;

        if (evt_msg_queue_) {
            send_event_to_msg_queue(epoc::mmf_dev_sound_queue_item(epoc::mmf_dev_newarch_btbe_evt));
        } else {
            if (buffer_info_.empty()) {
                return;
            }

            // Info already filled, it's just passing it as complete now!
            buffer_info_.complete(last_buffer_handle_);
        }
    }

    void mmf_dev_server_session::do_report_buffer_to_be_filled() {
        mmf_dev_server *serv = server<mmf_dev_server>();

        kernel_system *kern = serv->get_kernel_object_owner();
        epocver ver_use = kern->get_epoc_version();

        bool first_time = !buffer_chunk_;

        if (evt_msg_queue_) {
            send_event_to_msg_queue(epoc::mmf_dev_sound_queue_item(epoc::mmf_dev_newarch_btbf_evt));
        } else {
            if (buffer_info_.empty()) {
                return;
            }

            do_set_buffer_to_be_filled();
        }

        if (!first_time && serv->report_inactive_underflow()) {
            ntimer *timing = kern->get_ntimer();
            if (underflow_event_ < 0) {
                underflow_event_ = timing->get_register_event("MMFUnderflowEvent");
            }

            if (underflow_event_ < 0) {
                underflow_event_ = timing->register_event("MMFUnderflowEvent", [kern](std::uint64_t userdata, const int late) {
                    const std::lock_guard<kernel_system> guard(*kern);

                    auto *dev_server = reinterpret_cast<mmf_dev_server *>(kern->get_by_name<service::server>(MMF_DEV_SERVER_NAME));
                    auto *session = dev_server ? dev_server->session<mmf_dev_server_session>(static_cast<kernel::uid>(userdata)) : nullptr;

                    if (session) {
                        session->complete_play(epoc::error_underflow);
                    }
                }, true);
            }

            timing->schedule_event(100000, underflow_event_, static_cast<std::uint64_t>(client_ss_uid_));
        }
    }

    bool mmf_dev_server_session::prepare_audio_buffer_chunk() {
        mmf_dev_server *serv = server<mmf_dev_server>();
        kernel_system *kern = serv->get_kernel_object_owner();

        if (!buffer_chunk_ || (buffer_chunk_->max_size() < conf_.buffer_size_)) {
            deref_audio_buffer_chunk();

            // Recreate a new chunk that satisify the configuration
            // overwrite the buffer, the client side will close and destroy it laterz
            buffer_chunk_ = kern->create<kernel::chunk>(kern->get_memory_system(), nullptr,
                fmt::format("MMFBufferDevChunk{}", client_ss_uid_), 0, conf_.buffer_size_,
                conf_.buffer_size_, prot_read_write, kernel::chunk_type::normal,
                kernel::chunk_access::kernel_mapping, kernel::chunk_attrib::none);

            buffer_chunk_->increase_access_count();
            record_chunk_published_ = false;

            return true;
        }

        return false;
    }

    kernel::handle mmf_dev_server_session::do_set_buffer_buf_and_get_return_value() {
        mmf_dev_server *serv = server<mmf_dev_server>();
        kernel_system *kern = serv->get_kernel_object_owner();
        epocver ver_use = kern->get_epoc_version();

        kernel::handle return_value = 0;

        if (prepare_audio_buffer_chunk()) {
            last_buffer_handle_ = kern->open_handle_with_thread(buffer_info_.requester, buffer_chunk_, kernel::owner_type::thread);
            return_value = last_buffer_handle_;

            if (ver_use <= epocver::epoc94) {
                (reinterpret_cast<epoc::mmf_dev_hw_buf_v1 *>(buffer_buf_))->chunk_op_ = epoc::mmf_dev_chunk_op_open;
            } else {
                buffer_buf_->chunk_op_ = epoc::mmf_dev_chunk_op_open;
            }
        } else {
            last_buffer_handle_ = 0;

            if (ver_use <= epocver::epoc94) {
                (reinterpret_cast<epoc::mmf_dev_hw_buf_v1 *>(buffer_buf_))->chunk_op_ = epoc::mmf_dev_chunk_op_none;
            } else {
                buffer_buf_->chunk_op_ = epoc::mmf_dev_chunk_op_none;
            }
        }

        if (last_buffer_handle_ == kernel::INVALID_HANDLE) {
            return last_buffer_handle_;
        }

        const std::uint32_t max_request_size_align = common::align(conf_.buffer_size_, MMF_BUFFER_SIZE_ALIGN, 1);

        if (ver_use <= epocver::epoc94) {
            auto buf_old = (reinterpret_cast<epoc::mmf_dev_hw_buf_v1 *>(buffer_buf_));

            buf_old->buffer_size_ = max_request_size_align;
            buf_old->request_size_ = max_request_size_align;
        } else {
            buffer_buf_->buffer_size_ = max_request_size_align;
            buffer_buf_->request_size_ = max_request_size_align;
        }

        return return_value;
    }

    void mmf_dev_server_session::do_set_buffer_to_be_filled() {
        if (buffer_info_.empty()) {
            return;
        }

        kernel::handle return_value = do_set_buffer_buf_and_get_return_value();
        if (return_value == kernel::INVALID_HANDLE) {
            buffer_info_.complete(epoc::error_general);
            return;
        }

        buffer_info_.complete(return_value);
    }

    void mmf_dev_server_session::do_submit_buffer_data_receive() {
        if (evt_msg_queue_) {
            // A3F: the client has no outstanding request to hang the buffer on. It only
            // learns about a filled buffer from the BufferToBeEmptied event and then
            // fetches its description with BufferToBeEmptiedData, so the chunk has to
            // exist before recording starts.
            prepare_audio_buffer_chunk();
        } else {
            if (buffer_info_.empty()) {
                return;
            }

            // Stored in the last buffer handle value
            do_set_buffer_buf_and_get_return_value();
        }

        recording_stream()->read(reinterpret_cast<std::uint8_t*>(buffer_chunk_->host_base()),
            common::align(conf_.buffer_size_, MMF_BUFFER_SIZE_ALIGN, 1));
    }

    void mmf_dev_server_session::get_recorded_buffer(service::ipc_context *ctx) {
        const std::lock_guard<std::mutex> guard(dev_access_lock_);

        if (!buffer_chunk_) {
            ctx->complete(epoc::error_bad_handle);
            return;
        }

        epoc::mmf_dev_hw_buf_v2 *buf = reinterpret_cast<epoc::mmf_dev_hw_buf_v2 *>(
            ctx->get_descriptor_argument_ptr(2));

        if (!buf) {
            ctx->complete(epoc::error_argument);
            return;
        }

        const std::int32_t recorded_size = static_cast<std::int32_t>(
            common::align(conf_.buffer_size_, MMF_BUFFER_SIZE_ALIGN, 1));

        buf->buffer_size_ = recorded_size;
        buf->request_size_ = recorded_size;
        buf->last_buffer_ = 0;

        // Completing with the chunk handle makes the client map the recording chunk. It
        // keeps that mapping until the chunk is recreated, so ask for a remap only once.
        kernel::handle result = 0;

        if (!record_chunk_published_) {
            kernel_system *kern = server<mmf_dev_server>()->get_kernel_object_owner();
            result = kern->open_handle_with_thread(ctx->msg->own_thr, buffer_chunk_,
                kernel::owner_type::thread);

            if (result == kernel::INVALID_HANDLE) {
                buf->chunk_op_ = epoc::mmf_dev_chunk_op_none;
                ctx->complete(epoc::error_general);
                return;
            }

            buf->chunk_op_ = epoc::mmf_dev_chunk_op_open;
            record_chunk_published_ = true;
        } else {
            buf->chunk_op_ = epoc::mmf_dev_chunk_op_none;
        }

        ctx->complete(static_cast<int>(result));
    }

    void mmf_dev_server_session::get_buffer(service::ipc_context *ctx) {
        if (!buffer_info_.empty()) {
            // A pending CompleteError is here.
            ctx->complete(epoc::error_bad_handle);
            return;
        }

        const std::lock_guard<std::mutex> guard(dev_access_lock_);

        buffer_info_ = epoc::notify_info(ctx->msg->request_sts, ctx->msg->own_thr);
        buffer_buf_ = reinterpret_cast<epoc::mmf_dev_hw_buf_v2 *>(ctx->get_descriptor_argument_ptr(2));

        if (!buffer_buf_) {
            buffer_info_.complete(epoc::error_argument);
            return;
        }

        mmf_dev_server *serv = server<mmf_dev_server>();
        kernel_system *kern = serv->get_kernel_object_owner();

        if (kern->get_epoc_version() >= epocver::epoc95) {
            // This must be called after a BTBF is reported
            if (!is_recording_stream()) {
                do_set_buffer_to_be_filled();
            }
        }
    }

    void mmf_dev_server_session::complete_error(service::ipc_context *ctx) {
        const std::lock_guard<std::mutex> guard(dev_access_lock_);
        finish_info_ = epoc::notify_info(ctx->msg->request_sts, ctx->msg->own_thr);
    }

    void mmf_dev_server_session::record_data(service::ipc_context *ctx) {
        if ((stream_state_ != epoc::mmf_state_recording) && (stream_state_ != epoc::mmf_state_playing_recording)) {
            ctx->complete(epoc::error_not_supported);
            return;
        }

        const std::lock_guard<std::mutex> guard(dev_access_lock_);

        // Unlike play data, just record with your own pace! :D
        do_submit_buffer_data_receive();
        ctx->complete(epoc::error_none);
    }

    void mmf_dev_server_session::play_data(service::ipc_context *ctx) {
        if ((stream_state_ != epoc::mmf_state_playing) && (stream_state_ != epoc::mmf_state_playing_recording)) {
            ctx->complete(epoc::error_not_supported);
            return;
        }

        const std::lock_guard<std::mutex> guard(dev_access_lock_);

        mmf_dev_server *serv = server<mmf_dev_server>();
        kernel_system *kern = serv->get_kernel_object_owner();

        if (serv->report_inactive_underflow()) {
            ntimer *timing = kern->get_ntimer();
            timing->unschedule_event(underflow_event_, static_cast<std::uint64_t>(client_ss_uid_));
        }

        epocver ver_use = kern->get_epoc_version();

        std::uint32_t supplied_size = 0;
        if (ver_use <= epocver::epoc94) {
            std::optional<epoc::mmf_dev_hw_buf_v1> buf_old = ctx->get_argument_data_from_descriptor<epoc::mmf_dev_hw_buf_v1>(1);
            if (!buf_old.has_value()) {
                ctx->complete(epoc::error_argument);
                return;
            }

            supplied_size = buf_old->buffer_size_;
            last_buffer_ = buf_old->last_buffer_;
        } else {
            std::optional<epoc::mmf_dev_hw_buf_v2> buf_new = ctx->get_argument_data_from_descriptor<epoc::mmf_dev_hw_buf_v2>(1);
            if (!buf_new.has_value()) {
                ctx->complete(epoc::error_argument);
                return;
            }

            supplied_size = buf_new->buffer_size_;
            last_buffer_ = buf_new->last_buffer_;
        }

        drivers::dsp_output_stream *out_stream = reinterpret_cast<drivers::dsp_output_stream *>(stream_.get());
        out_stream->write(reinterpret_cast<std::uint8_t *>(buffer_chunk_->host_base()), supplied_size);

        // Work around for Space Impact N-Gage 2.0
        // TODO: Why it is submitting 16 times smaller bytes
        // Maybe on real phone it just requests more each time it nears drain
        if (((supplied_size * 16) == conf_.buffer_size_) && (out_stream->format() == drivers::PCM16_FOUR_CC_CODE)) {
            conf_.buffer_size_ = common::clamp<std::int32_t>(MMF_BUFFER_SIZE_MIN, MMF_BUFFER_SIZE_MAX,
                conf_.buffer_size_ * 16);
        }

        ctx->complete(epoc::error_none);

        // DevSound asks for the next buffer while its hardware queue still has room, rather than
        // making the client wait for the next render callback.
        const bool can_report = evt_msg_queue_ || !buffer_info_.empty();
        if (!last_buffer_ && can_report && out_stream->claim_more_buffer_request()) {
            do_report_buffer_to_be_filled();
        }
    }

    void mmf_dev_server_session::fetch(service::ipc_context *ctx) {
        const epocver ver = server<mmf_dev_server>()->get_kernel_object_owner()->get_epoc_version();

        if (ver == epocver::epoc91 && ctx->msg->function == epoc::mmf_dev_v91_set_priority_settings) {
            set_priority_settings(ctx);
            return;
        }

        if ((ver == epocver::epoc91) || (ver == epocver::epoc93fp1) || (ver == epocver::epoc93fp2) || (ver == epocver::epoc94)) {
            switch (ctx->msg->function) {
            case epoc::mmf_dev_init0:
                init0(ctx, false);
                break;

            case epoc::mmf_dev_init3:
                init3(ctx, false);
                break;

            case epoc::mmf_dev_config:
                get_config(ctx);
                break;

            case epoc::mmf_dev_set_config:
                set_config(ctx);
                break;

            case epoc::mmf_dev_capabilities:
                capabilities(ctx);
                break;

            case epoc::mmf_dev_volume:
                volume(ctx);
                break;

            case epoc::mmf_dev_max_volume:
                max_volume(ctx);
                break;

            case epoc::mmf_dev_set_volume:
                set_volume(ctx);
                break;

            case epoc::mmf_dev_get_buffer:
                get_buffer(ctx);
                break;

            case epoc::mmf_dev_complete_notify:
                complete_error(ctx);
                break;

            case epoc::mmf_dev_play_init:
                play_init(ctx);
                break;

            case epoc::mmf_dev_play_data:
                play_data(ctx);
                break;

            case epoc::mmf_dev_set_priority_settings:
                set_priority_settings(ctx);
                break;

            case epoc::mmf_dev_stop:
                stop(ctx);
                break;

            case epoc::mmf_dev_cancel_complete_notify:
                cancel_complete_error(ctx);
                break;

            case epoc::mmf_dev_cancel_get_buffer:
                cancel_get_buffer(ctx);
                break;

            case epoc::mmf_dev_play_balance:
                play_balance(ctx);
                break;

            case epoc::mmf_dev_set_play_balance:
                set_play_balance(ctx);
                break;

            case epoc::mmf_dev_samples_played:
                samples_played(ctx);
                break;

            case epoc::mmf_dev_get_supported_input_data_types:
                get_supported_input_data_types(ctx);
                break;

            case epoc::mmf_dev_copy_fourcc_array:
                copy_fourcc_array(ctx);
                break;

            case epoc::mmf_dev_set_volume_ramp:
                set_volume_ramp(ctx);
                break;

            case epoc::mmf_dev_gain:
                gain(ctx);
                break;

            case epoc::mmf_dev_set_gain:
                set_gain(ctx);
                break;

            case epoc::mmf_dev_max_gain:
                max_gain(ctx);
                break;

            case epoc::mmf_dev_record_init:
                record_init(ctx);
                break;

            case epoc::mmf_dev_record_data:
                record_data(ctx);
                break;

            case 52:
                ctx->complete(epoc::error_none);
                break;

            default:
                LOG_ERROR(SERVICE_MMFAUD, "Unimplemented MMF dev server session opcode {}", ctx->msg->function);
                ctx->complete(epoc::error_not_supported);
                
                break;
            }
        } else {
            switch (ctx->msg->function) {
            case epoc::mmf_dev_newarch_post_open:
                // Nothing todo... :D
                ctx->complete(epoc::error_none);
                break;

            case epoc::mmf_dev_newarch_init0:
                init0(ctx, true);
                break;

            case epoc::mmf_dev_newarch_init3:
                init3(ctx, true);
                break;

            case epoc::mmf_dev_newarch_config:
                get_config(ctx);
                break;

            case epoc::mmf_dev_newarch_set_config:
                set_config(ctx);
                break;

            case epoc::mmf_dev_newarch_capabilities:
                capabilities(ctx);
                break;

            case epoc::mmf_dev_newarch_volume:
                volume(ctx);
                break;

            case epoc::mmf_dev_newarch_max_volume:
                max_volume(ctx);
                break;

            case epoc::mmf_dev_newarch_set_volume:
                set_volume(ctx);
                break;

            case epoc::mmf_dev_newarch_max_gain:
                max_gain(ctx);
                break;

            case epoc::mmf_dev_newarch_gain:
                gain(ctx);
                break;

            case epoc::mmf_dev_newarch_set_gain:
                set_gain(ctx);
                break;

            case epoc::mmf_dev_newarch_play_balance:
                play_balance(ctx);
                break;

            case epoc::mmf_dev_newarch_set_play_balance:
                set_play_balance(ctx);
                break;

            case epoc::mmf_dev_newarch_play_init:
                play_init(ctx);
                break;

            case epoc::mmf_dev_newarch_record_init:
                record_init(ctx);
                break;

            case epoc::mmf_dev_newarch_play_data:
                play_data(ctx);
                break;

            case epoc::mmf_dev_newarch_record_data:
                record_data(ctx);
                break;

            case epoc::mmf_dev_newarch_stop:
                stop(ctx);
                break;

            case epoc::mmf_dev_newarch_set_volume_ramp:
                set_volume_ramp(ctx);
                break;

            case epoc::mmf_dev_newarch_get_supported_input_data_types:
                get_supported_input_data_types(ctx);
                break;

            case epoc::mmf_dev_newarch_copy_fourcc_array_data:
                copy_fourcc_array(ctx);
                break;

            case epoc::mmf_dev_newarch_btbf_data:
                get_buffer(ctx);
                break;

            case epoc::mmf_dev_newarch_btbe_data:
                get_recorded_buffer(ctx);
                break;

            case epoc::mmf_dev_newarch_samples_played:
                samples_played(ctx);
                break;

            case epoc::mmf_dev_newarch_samples_recorded:
                samples_recorded(ctx);
                break;

            case epoc::mmf_dev_newarch_set_priority_settings:
                set_priority_settings(ctx);
                break;

            case epoc::mmf_dev_newarch_close:
                close(ctx);
                break;

            case epoc::mmf_dev_newarch_set_client_thread_info:
                // The native A3F server uses this to associate its separate audio
                // process with the client. EKA2L1 renders audio in-process, so no
                // process bookkeeping is needed, but the synchronous IPC must finish.
                ctx->complete(epoc::error_none);
                break;

            default:
                LOG_ERROR(SERVICE_MMFAUD, "Unimplemented MMF dev server session opcode {}", ctx->msg->function);
                ctx->complete(epoc::error_not_supported);
                break;
            }
        }
    }
}
