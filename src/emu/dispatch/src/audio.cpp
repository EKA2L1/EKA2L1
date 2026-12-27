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

#include <common/path_types.h>
#include <dispatch/audio.h>
#include <dispatch/dispatcher.h>
#include <vfs/vfs.h>

#include <drivers/audio/audio.h>
#include <drivers/audio/ringtone.h>
#include <system/epoc.h>

#include <kernel/kernel.h>
#include <kernel/process.h>
#include <kernel/timing.h>
#include <utils/err.h>
#include <utils/reqsts.h>

#include <common/buffer.h>
#include <common/cvt.h>
#include <common/log.h>
#include <common/path.h>

#include <common/time.h>

#include <utils/des.h>

#include <algorithm>
#include <chrono>
#include <thread>
#include <utility>

using namespace std::literals::chrono_literals;

namespace eka2l1::dispatch {
    dsp_epoc_audren_sema::dsp_epoc_audren_sema()
        : own_(0) {
    }

    bool dsp_epoc_audren_sema::destroy() const {
        return !own_.load();
    }

    // Argument reserved
    void dsp_epoc_audren_sema::acquire(void * /* owner */) {
        own_++;
    }

    void dsp_epoc_audren_sema::release(void * /* owner */) {
        own_--;
    }

    dsp_manager::dsp_manager()
        : audren_sema_(nullptr) {
        audren_sema_ = std::make_unique<dsp_epoc_audren_sema>();
    }

    dsp_medium::dsp_medium(dsp_manager *manager, const dsp_medium_type type)
        : manager_(manager)
        , logical_volume_(10)
        , type_(type)
        , owner_process_id_(0) {
    }

    dsp_epoc_stream::dsp_epoc_stream(std::unique_ptr<drivers::dsp_stream> &stream, dsp_manager *manager)
        : dsp_medium(manager, DSP_MEDIUM_TYPE_EPOC_STREAM)
        , ll_stream_(std::move(stream)) {
    }

    dsp_epoc_stream::~dsp_epoc_stream() {
        if (ll_stream_) {
            ll_stream_->stop();
            // stop() above is only a virtual stop; the backend keeps pulling the
            // data callback, which re-enters our more-buffer lambda and locks
            // lock_. Destroy the stream here, while lock_ and copied_info_ are
            // still alive — the backend destructor stops the hardware stream and
            // waits out any callback in flight. Default member destruction order
            // would tear the mutex down first (render thread then throws off a
            // destroyed mutex and aborts in std::terminate).
            ll_stream_.reset();
        }
    }

    void dsp_epoc_stream::save_state(dsp_medium_state &state) {
        state.volume_ = volume();
        state.playing_ = ll_stream_->is_playing();
        state.freq_ = ll_stream_->frequency();
        state.channels_ = ll_stream_->channel_count();
        state.format_ = ll_stream_->format();
        state.samples_played_ = ll_stream_->samples_played();
        state.samples_copied_ = ll_stream_->samples_copied();

        const std::lock_guard<std::mutex> guard(lock_);
        state.notify_ = copied_info_;
    }

    void dsp_epoc_stream::restore_state(const dsp_medium_state &state, drivers::audio_driver *driver) {
        {
            const std::lock_guard<std::mutex> guard(lock_);
            copied_info_ = state.notify_;
        }

        auto *out_stream = dynamic_cast<drivers::dsp_output_stream *>(ll_stream_.get());

        if (!out_stream) {
            return;
        }

        // Queued audio is dropped, which makes a started stream ask for more
        out_stream->stop();

        if (out_stream->format() != state.format_) {
            out_stream->format(state.format_);
        }

        out_stream->set_properties(state.freq_, static_cast<std::uint8_t>(state.channels_));
        volume(state.volume_);

        if (state.playing_) {
            out_stream->start();
        }

        out_stream->restore_stat(state.samples_played_, state.samples_copied_);
    }

    void dsp_epoc_stream::retire() {
        {
            const std::lock_guard<std::mutex> guard(lock_);
            copied_info_ = epoc::notify_info{};
        }

        ll_stream_->stop();
    }

    void dsp_epoc_stream::volume(const std::uint32_t volume) {
        drivers::dsp_output_stream &out_stream = static_cast<drivers::dsp_output_stream &>(*ll_stream_);
        logical_volume_ = volume;

        out_stream.volume(logical_volume_);
    }

    std::uint32_t dsp_epoc_stream::max_volume() const {
        drivers::dsp_output_stream &out_stream = static_cast<drivers::dsp_output_stream &>(*ll_stream_);
        return out_stream.max_volume();
    }

    dsp_epoc_player::dsp_epoc_player(dsp_manager *manager, const std::uint32_t init_flags)
        : dsp_medium(manager, DSP_MEDIUM_TYPE_EPOC_PLAYER)
        , flags_(init_flags)
        , stored_repeat_times(0)
        , stored_trailing_silence_us(0) {
    }

    dsp_epoc_player::~dsp_epoc_player() {
        // Same shape as ~dsp_epoc_stream: the driver's notify-done lambda
        // dereferences this object (eplayer->impl_->...) from the render
        // thread, and unique_ptr nulls impl_ before running the deleter, so
        // default member destruction leaves a window where the callback reads
        // a null impl_. Stop the hardware stream (waits out any callback in
        // flight) and destroy the player while the rest of us is still alive.
        stop_recording();

        if (impl_) {
            impl_->stop();
            impl_.reset();
        }
    }

    static std::uint64_t next_source_id() {
        static std::uint64_t last_id = 0;
        return ++last_id;
    }

    bool dsp_epoc_player::open_url(drivers::audio_driver *driver, const std::string &url) {
        bool supplied = impl_ && impl_->open_url(url);

        if (!supplied) {
            for (const drivers::player_type type : driver->get_suitable_player_types(url)) {
                if (impl_ && (impl_->get_player_type() == type)) {
                    continue;
                }

                auto new_player = drivers::new_audio_player(driver, type);

                if (new_player && new_player->open_url(url)) {
                    impl_ = std::move(new_player);
                    supplied = true;
                    break;
                }
            }
        }

        if (!supplied) {
            return false;
        }

        source_url_ = url;
        source_id_ = next_source_id();

        impl_->set_volume(volume());
        impl_->set_repeat(stored_repeat_times, stored_trailing_silence_us);

        return true;
    }

    namespace {
        // A sound converted on the host, for the players that take a read write stream
        class converted_sound_stream : public common::rw_stream {
            std::vector<std::uint8_t> data_;
            common::ro_buf_stream reader_;

        public:
            explicit converted_sound_stream(std::vector<std::uint8_t> &&data)
                : data_(std::move(data))
                , reader_(data_.data(), data_.size()) {
            }

            void seek(const std::int64_t amount, common::seek_where wh) override {
                reader_.seek(amount, wh);
            }

            bool valid() override {
                return reader_.valid();
            }

            std::uint64_t left() override {
                return reader_.left();
            }

            std::uint64_t tell() override {
                return reader_.tell();
            }

            std::uint64_t size() override {
                return reader_.size();
            }

            std::uint64_t read(void *buf, const std::uint64_t read_size) override {
                return reader_.read(buf, read_size);
            }

            std::uint64_t write(const void *, const std::uint64_t) override {
                return 0;
            }
        };

        // The tone sounds of J2ME games are Nokia ringing tones, which no host decoder reads: play them as MIDI.
        std::unique_ptr<common::rw_stream> convert_unplayable_sound(common::rw_stream &stream) {
            std::uint8_t header[3];

            stream.seek(0, common::seek_where::beg);
            const bool is_ringtone = (stream.read(header, sizeof(header)) == sizeof(header)) && drivers::is_nokia_ringtone(header, sizeof(header));
            stream.seek(0, common::seek_where::beg);

            if (!is_ringtone) {
                return nullptr;
            }

            std::vector<std::uint8_t> data(stream.size());
            data.resize(stream.read(data.data(), data.size()));
            stream.seek(0, common::seek_where::beg);

            std::vector<std::uint8_t> midi;
            if (!drivers::nokia_ringtone_to_midi(data.data(), data.size(), midi)) {
                LOG_WARN(HLE_DISPATCHER, "The sound looks like a Nokia ringing tone, but it could not be read");
                return nullptr;
            }

            LOG_TRACE(HLE_DISPATCHER, "Playing a Nokia ringing tone as MIDI");
            return std::make_unique<converted_sound_stream>(std::move(midi));
        }
    }

    bool dsp_epoc_player::open_buffer(drivers::audio_driver *driver, const std::shared_ptr<epoc::rw_des_stream> &buffer) {
        // The player reads from the previous buffer until it is given this one
        const std::shared_ptr<epoc::rw_des_stream> previous = std::exchange(custom_stream_, buffer);
        const std::unique_ptr<common::rw_stream> previous_converted = std::exchange(converted_stream_, convert_unplayable_sound(*buffer));
        common::rw_stream *stream = converted_stream_ ? converted_stream_.get() : buffer.get();

        bool supplied = impl_ && impl_->open_custom(stream);

        if (!supplied) {
            for (const drivers::player_type type : driver->get_suitable_player_types(*stream)) {
                if (impl_ && (impl_->get_player_type() == type)) {
                    continue;
                }

                auto new_player = drivers::new_audio_player(driver, type);
                stream->seek(0, common::seek_where::beg);

                if (new_player && new_player->open_custom(stream)) {
                    impl_ = std::move(new_player);
                    supplied = true;
                    break;
                }
            }
        }

        if (!supplied) {
            return false;
        }

        source_url_.clear();
        source_id_ = next_source_id();

        impl_->set_volume(volume());
        impl_->set_repeat(stored_repeat_times, stored_trailing_silence_us);

        return true;
    }

    void dsp_epoc_player::save_state(dsp_medium_state &state) {
        state.volume_ = volume();
        state.repeat_times_ = stored_repeat_times;
        state.trailing_silence_us_ = stored_trailing_silence_us;

        if (!impl_) {
            return;
        }

        state.source_url_ = source_url_;
        state.source_buffer_ = custom_stream_;
        state.source_id_ = source_id_;
        state.playing_ = impl_->is_playing();
        state.position_us_ = impl_->position();

        const std::lock_guard<std::mutex> guard(impl_->lock_);

        if (std::uint8_t *data = impl_->get_notify_userdata(nullptr)) {
            state.notify_ = *reinterpret_cast<epoc::notify_info *>(data);
            state.notify_callback_ = impl_->get_finish_callback();
        }
    }

    void dsp_epoc_player::restore_state(const dsp_medium_state &state, drivers::audio_driver *driver) {
        stop_recording();

        logical_volume_ = state.volume_;
        stored_repeat_times = state.repeat_times_;
        stored_trailing_silence_us = state.trailing_silence_us_;
        last_position_query_us_ = 0;

        if (impl_) {
            const std::lock_guard<std::mutex> guard(impl_->lock_);
            impl_->clear_notify_done();
        }

        if (!state.source_id_) {
            if (impl_) {
                impl_->stop();
                impl_.reset();
            }

            return;
        }

        if (!impl_ || (source_id_ != state.source_id_)) {
            if (impl_) {
                impl_->stop();
            }

            const bool opened = state.source_url_.empty() ? open_buffer(driver, state.source_buffer_)
                                                          : open_url(driver, state.source_url_);

            if (!opened) {
                LOG_ERROR(HLE_AUD, "The source of a saved player can't be opened again!");
                return;
            }

            source_id_ = state.source_id_;
        }

        impl_->set_volume(state.volume_);
        impl_->set_repeat(state.repeat_times_, state.trailing_silence_us_);

        if (!state.notify_.empty()) {
            epoc::notify_info info = state.notify_;
            impl_->notify_any_done(state.notify_callback_, reinterpret_cast<std::uint8_t *>(&info), sizeof(info));
        }

        if (state.playing_ && impl_->is_playing()) {
            impl_->set_position(state.position_us_);
            return;
        }

        impl_->stop();
        impl_->set_position(state.position_us_);

        if (state.playing_ && !impl_->play()) {
            // Not every source can be started halfway
            impl_->stop();
            impl_->play();
        }
    }

    void dsp_epoc_player::retire() {
        stop_recording();

        if (impl_) {
            impl_->stop();

            const std::lock_guard<std::mutex> guard(impl_->lock_);
            impl_->clear_notify_done();
        }
    }

    void dsp_epoc_player::volume(const std::uint32_t volume) {
        logical_volume_ = volume;
        if (impl_) {
            impl_->set_volume(logical_volume_);
        }
    }

    std::uint32_t dsp_epoc_player::max_volume() const {
        if (impl_) {
            return impl_->max_volume();
        }
        return 0;
    }

    bool dsp_epoc_player::open_record_clip(const eka2l1::host_path &file_path) {
        if (is_recording()) {
            return false;
        }

        record_clip_ = drivers::new_clip_writer(eka2l1::host_path{file_path});
        record_clip_path_ = file_path;

        return record_clip_ != nullptr;
    }

    bool dsp_epoc_player::start_recording(drivers::audio_driver *driver, const eka2l1::host_path &file_path) {
        if (record_stream_ || !driver) {
            return false;
        }

        if ((!record_clip_ || (record_clip_path_ != file_path)) && !open_record_clip(file_path)) {
            LOG_ERROR(HLE_AUD, "Unable to record into {}: its format cannot be written or appended to", file_path);
            return false;
        }

        if (!record_clip_->begin()) {
            LOG_ERROR(HLE_AUD, "Unable to open {} for recording", file_path);
            return false;
        }

        const drivers::clip_record_format format = record_clip_->format();

        {
            const std::lock_guard<std::mutex> guard(record_lock_);
            pending_samples_.clear();
            recorded_frame_count_ = record_clip_->total_frames();
        }

        record_stream_ = driver->new_input_stream(format.sample_rate, static_cast<std::uint8_t>(format.channels),
            [this, channels = format.channels](std::int16_t *buffer, std::size_t frames) {
                const std::lock_guard<std::mutex> guard(record_lock_);
                pending_samples_.insert(pending_samples_.end(), buffer, buffer + frames * channels);
                recorded_frame_count_ += frames;

                return frames;
            });

        if (!record_stream_ || !record_stream_->start()) {
            LOG_ERROR(HLE_AUD, "Unable to start the audio input stream for recording");
            record_stream_.reset();
            record_clip_->end();

            return false;
        }

        return true;
    }

    bool dsp_epoc_player::flush_recording() {
        if (!record_stream_) {
            return false;
        }

        std::vector<std::int16_t> pending;

        {
            const std::lock_guard<std::mutex> guard(record_lock_);
            pending.swap(pending_samples_);
        }

        if (pending.empty()) {
            return true;
        }

        return record_clip_->write(pending.data(), pending.size() / record_clip_->format().channels);
    }

    bool dsp_epoc_player::stop_recording() {
        if (!record_stream_) {
            return false;
        }

        record_stream_->stop();

        const bool written = flush_recording();
        record_stream_.reset();

        return record_clip_->end() && written;
    }

    std::uint64_t dsp_epoc_player::recorded_duration_us() {
        const std::lock_guard<std::mutex> guard(record_lock_);
        return recorded_frame_count_ * 1000000ULL / record_clip_->format().sample_rate;
    }

    BRIDGE_FUNC_DISPATCHER(eka2l1::ptr<void>, eaudio_player_inst, const std::uint32_t init_flags) {
        dispatch::dispatcher *dispatcher = sys->get_dispatcher();
        drivers::audio_driver *aud_driver = sys->get_audio_driver();

        dispatch::dsp_manager &manager = dispatcher->get_dsp_manager();
        std::unique_ptr<dsp_medium> player_epoc = std::make_unique<dsp_epoc_player>(&manager, init_flags);

        kernel::process *pr = sys->get_kernel_system()->crr_process();
        if (pr) {
            player_epoc->owner_process_id(pr->unique_id());
        }

        return manager.add_object(player_epoc);
    }

    BRIDGE_FUNC_DISPATCHER(std::int32_t, eaudio_player_destroy, eka2l1::ptr<void> handle) {
        dispatch::dispatcher *dispatcher = sys->get_dispatcher();
        dispatch::dsp_manager &manager = dispatcher->get_dsp_manager();

        dsp_epoc_player *eplayer = manager.get_object<dsp_epoc_player>(handle.ptr_address());

        if (!eplayer) {
            return epoc::error_bad_handle;
        }

        if (eplayer->impl_ && eplayer->impl_->is_playing()) {
            eplayer->impl_->stop();
            manager.audio_renderer_semaphore()->release(eplayer);
        }

        if (!manager.remove_object(handle.ptr_address())) {
            return epoc::error_general;
        }

        return epoc::error_none;
    }

    static bool is_local_audio_url(const std::u16string &url) {
        const std::u16string root = eka2l1::root_path(url, true);
        return (root.length() >= 2) && (root[1] == u':');
    }

    static std::u16string resolve_audio_url(system *sys, const std::uint16_t *url, const std::uint32_t url_length) {
        std::u16string url_str(reinterpret_cast<const char16_t *>(url), url_length);

        if (is_local_audio_url(url_str)) {
            // It should be a local path. Transform it to host path
            std::optional<eka2l1::host_path> native_path = sys->get_io_system()->get_raw_path(eka2l1::guest_path{url_str});

            if (native_path.has_value()) {
                url_str = native_path->utf16();
            }
        }

        return url_str;
    }

    static std::optional<host_path> resolve_audio_file(system *sys, const std::uint16_t *url, const std::uint32_t length) {
        std::u16string text(reinterpret_cast<const char16_t *>(url), length);
        if (text.find(u'\0') != text.npos) return std::nullopt;
        return sys->get_io_system()->get_raw_path(guest_path(std::move(text)));
    }

    BRIDGE_FUNC_DISPATCHER(std::int32_t, eaudio_player_supply_url, eka2l1::ptr<void> handle,
        const std::uint16_t *url, const std::uint32_t url_length, std::uint64_t *duration_us) {
        const std::u16string guest_url(reinterpret_cast<const char16_t *>(url), url_length);
        if (is_local_audio_url(guest_url) && !sys->get_io_system()->exist(eka2l1::guest_path{guest_url})) {
            return epoc::error_not_found;
        }

        std::u16string url_str = resolve_audio_url(sys, url, url_length);

        // Proceed with the current URL
        dispatch::dispatcher *dispatcher = sys->get_dispatcher();
        dispatch::dsp_manager &manager = dispatcher->get_dsp_manager();
        dsp_epoc_player *eplayer = manager.get_object<dsp_epoc_player>(handle.ptr_address());

        if (!eplayer) {
            return epoc::error_bad_handle;
        }

        const std::string url_u8 = common::ucs2_to_utf8(url_str);

        if (!eplayer->open_url(sys->get_audio_driver(), url_u8)) {
            return epoc::error_not_supported;
        }

        if (duration_us) {
            *duration_us = eplayer->impl_->duration();
        } else {
            LOG_WARN(HLE_DISPATCHER, "Audio duration pointer is supposed to not be null!");
        }

        return epoc::error_none;
    }

    BRIDGE_FUNC_DISPATCHER(std::int32_t, eaudio_player_supply_buffer, eka2l1::ptr<void> handle, epoc::des8 *buffer, std::uint64_t *duration_us) {
        kernel::process *pr = sys->get_kernel_system()->crr_process();

        dispatch::dispatcher *dispatcher = sys->get_dispatcher();
        dispatch::dsp_manager &manager = dispatcher->get_dsp_manager();
        dsp_epoc_player *eplayer = manager.get_object<dsp_epoc_player>(handle.ptr_address());

        if (!eplayer) {
            return epoc::error_bad_handle;
        }

        if (!eplayer->open_buffer(sys->get_audio_driver(), std::make_shared<epoc::rw_des_stream>(buffer, pr))) {
            return epoc::error_not_supported;
        }

        if (duration_us) {
            *duration_us = eplayer->impl_->duration();
        } else {
            LOG_WARN(HLE_DISPATCHER, "Audio duration pointer is supposed to not be null!");
        }

        return epoc::error_none;
    }

    BRIDGE_FUNC_DISPATCHER(std::int32_t, eaudio_player_play, eka2l1::ptr<void> handle) {
        dispatch::dispatcher *dispatcher = sys->get_dispatcher();
        dispatch::dsp_manager &manager = dispatcher->get_dsp_manager();
        dsp_epoc_player *eplayer = manager.get_object<dsp_epoc_player>(handle.ptr_address());

        if (!eplayer) {
            return epoc::error_bad_handle;
        }

        if (!eplayer->impl_) {
            return epoc::error_not_ready;
        }

        if (!eplayer->impl_->play()) {
            return epoc::error_general;
        }

        manager.audio_renderer_semaphore()->acquire(eplayer);
        return epoc::error_none;
    }

    BRIDGE_FUNC_DISPATCHER(std::int32_t, eaudio_player_stop, eka2l1::ptr<void> handle) {
        dispatch::dispatcher *dispatcher = sys->get_dispatcher();
        dispatch::dsp_manager &manager = dispatcher->get_dsp_manager();
        dsp_epoc_player *eplayer = manager.get_object<dsp_epoc_player>(handle.ptr_address());

        if (!eplayer) {
            return epoc::error_bad_handle;
        }

        if (eplayer->is_recording()) {
            return eplayer->stop_recording() ? epoc::error_none : epoc::error_general;
        }

        if (eplayer->impl_) {
            if (!eplayer->impl_->stop()) {
                return epoc::error_general;
            }

            manager.audio_renderer_semaphore()->destroy();
        }

        return (sys->get_symbian_version_use() <= epocver::eka2) ? 1 : epoc::error_none;
    }

    BRIDGE_FUNC_DISPATCHER(std::int32_t, eaudio_player_record, eka2l1::ptr<void> handle, const std::uint16_t *url,
        const std::uint32_t url_length) {
        dispatch::dispatcher *dispatcher = sys->get_dispatcher();
        dispatch::dsp_manager &manager = dispatcher->get_dsp_manager();
        dsp_epoc_player *eplayer = manager.get_object<dsp_epoc_player>(handle.ptr_address());

        if (!eplayer) {
            return epoc::error_bad_handle;
        }

        if (!url || (url_length == 0)) {
            return epoc::error_argument;
        }

        if (eplayer->is_recording()) {
            return epoc::error_in_use;
        }

        // The clip may still be open for playback from the previous take; release it before recording into it.
        if (eplayer->impl_) {
            eplayer->impl_->stop();
            eplayer->impl_.reset();
        }

        const auto file_path = resolve_audio_file(sys, url, url_length);
        if (!file_path) return epoc::error_not_found;

        if (!eplayer->start_recording(sys->get_audio_driver(), *file_path)) {
            return epoc::error_not_supported;
        }

        return epoc::error_none;
    }

    BRIDGE_FUNC_DISPATCHER(std::int32_t, eaudio_player_pause, eka2l1::ptr<void> handle) {
        dispatch::dispatcher *dispatcher = sys->get_dispatcher();
        dispatch::dsp_manager &manager = dispatcher->get_dsp_manager();
        dsp_epoc_player *eplayer = manager.get_object<dsp_epoc_player>(handle.ptr_address());

        if (!eplayer) {
            return epoc::error_bad_handle;
        }

        if (eplayer->impl_)
            eplayer->impl_->pause();

        return epoc::error_none;
    }

    BRIDGE_FUNC_DISPATCHER(std::int32_t, eaudio_player_max_volume, eka2l1::ptr<void> handle) {
        dispatch::dispatcher *dispatcher = sys->get_dispatcher();
        dispatch::dsp_manager &manager = dispatcher->get_dsp_manager();
        dsp_epoc_player *eplayer = manager.get_object<dsp_epoc_player>(handle.ptr_address());

        if (!eplayer) {
            return epoc::error_bad_handle;
        }

        return eplayer->max_volume();
    }

    BRIDGE_FUNC_DISPATCHER(std::int32_t, eaudio_player_get_volume, eka2l1::ptr<void> handle) {
        dispatch::dispatcher *dispatcher = sys->get_dispatcher();
        dispatch::dsp_manager &manager = dispatcher->get_dsp_manager();
        dsp_epoc_player *eplayer = manager.get_object<dsp_epoc_player>(handle.ptr_address());

        if (!eplayer) {
            return epoc::error_bad_handle;
        }

        return eplayer->volume();
    }

    BRIDGE_FUNC_DISPATCHER(std::int32_t, eaudio_player_set_volume, eka2l1::ptr<void> handle, const std::int32_t volume) {
        dispatch::dispatcher *dispatcher = sys->get_dispatcher();
        dispatch::dsp_manager &manager = dispatcher->get_dsp_manager();
        dsp_epoc_player *eplayer = manager.get_object<dsp_epoc_player>(handle.ptr_address());

        if (!eplayer) {
            return epoc::error_bad_handle;
        }

        if (volume > eplayer->max_volume()) {
            return epoc::error_argument;
        }

        eplayer->volume(volume);
        return epoc::error_none;
    }

    BRIDGE_FUNC_DISPATCHER(std::int32_t, eaudio_player_set_balance, eka2l1::ptr<void> handle, const std::int32_t balance) {
        dispatch::dispatcher *dispatcher = sys->get_dispatcher();
        dispatch::dsp_manager &manager = dispatcher->get_dsp_manager();
        dsp_epoc_player *eplayer = manager.get_object<dsp_epoc_player>(handle.ptr_address());

        if (!eplayer) {
            return epoc::error_bad_handle;
        }

        if (!eplayer->impl_) {
            return epoc::error_not_ready;
        }

        return eplayer->impl_->set_balance(balance) ? epoc::error_none : epoc::error_argument;
    }

    BRIDGE_FUNC_DISPATCHER(std::int32_t, eaudio_player_get_balance, eka2l1::ptr<void> handle) {
        dispatch::dispatcher *dispatcher = sys->get_dispatcher();
        dispatch::dsp_manager &manager = dispatcher->get_dsp_manager();
        dsp_epoc_player *eplayer = manager.get_object<dsp_epoc_player>(handle.ptr_address());

        if (!eplayer) {
            return epoc::error_bad_handle;
        }

        return eplayer->impl_ ? eplayer->impl_->balance() : 0;
    }

    // The audio/DSP driver fires buffer-ready notifications on its own render thread,
    // which can race with the guest thread that armed the request being torn down (app
    // exit, player/stream death). notify_info::complete() dereferences notify_info::requester,
    // so completing a notification whose requester thread has already been destroyed is a
    // use-after-free (observed crashing in notify_info::complete on the CoreAudio render
    // thread). Validate the requester against the kernel's live thread list under the kernel
    // lock and drop the stale notification instead of dereferencing a dangling pointer.
    static void complete_audio_notify_if_alive_locked(kernel_system *kern, epoc::notify_info &info) {
        if (!info.empty() && kern->is_thread_alive(info.requester)) {
            info.complete(epoc::error_none);
        } else {
            // Requester is gone; drop the stale notification without signalling it.
            info.sts = 0;
        }
    }

    BRIDGE_FUNC_DISPATCHER(std::int32_t, eaudio_player_notify_any_done, eka2l1::ptr<void> handle, eka2l1::ptr<epoc::request_status> sts) {
        dispatch::dispatcher *dispatcher = sys->get_dispatcher();
        dispatch::dsp_manager &manager = dispatcher->get_dsp_manager();
        dsp_epoc_player *eplayer = manager.get_object<dsp_epoc_player>(handle.ptr_address());

        if (!eplayer) {
            return epoc::error_bad_handle;
        }

        if (!eplayer->impl_) {
            return epoc::error_not_ready;
        }

        epoc::notify_info info;

        info.requester = sys->get_kernel_system()->crr_thread();
        info.sts = sts;

        kernel_system *kern = sys->get_kernel_system();
        const std::uint32_t player_handle = handle.ptr_address();

        // The play-done callback runs on the audio backend's render thread, which must never
        // block on the kernel lock: the guest stops or destroys a player from a dispatch call
        // that runs under that lock, and the host stop waits for the render callback in flight
        // to return (AudioOutputUnitStop is synchronous). Blocking here deadlocks the two, and
        // with them every other thread that wants the kernel lock afterwards - seen on iOS as a
        // scene-update watchdog kill with the guest inside eaudio_player_play, which stops the
        // previous stream first. Complete only when the lock happens to be free, and otherwise
        // let the emulation thread do it.
        if (!eplayer->impl_->notify_any_done([eplayer, kern, dispatcher, player_handle](std::uint8_t *data) {
                if (!kern->try_lock()) {
                    dispatcher->defer_player_notify(player_handle);
                    return;
                }

                epoc::notify_info *info = reinterpret_cast<epoc::notify_info *>(data);
                complete_audio_notify_if_alive_locked(kern, *info);

                kern->unlock();

                eplayer->impl_->clear_notify_done();
            },
                reinterpret_cast<std::uint8_t *>(&info), sizeof(epoc::notify_info))) {
            return epoc::error_general;
        }

        return epoc::error_none;
    }

    BRIDGE_FUNC_DISPATCHER(std::int32_t, eaudio_player_cancel_notify_done, eka2l1::ptr<void> handle) {
        dispatch::dispatcher *dispatcher = sys->get_dispatcher();
        dispatch::dsp_manager &manager = dispatcher->get_dsp_manager();
        dsp_epoc_player *eplayer = manager.get_object<dsp_epoc_player>(handle.ptr_address());

        if (!eplayer) {
            return epoc::error_bad_handle;
        }

        if (!eplayer->impl_) {
            return epoc::error_none;
        }

        const std::lock_guard<std::mutex> guard(eplayer->impl_->lock_);
        std::uint8_t *notify = eplayer->impl_->get_notify_userdata(nullptr);

        if (!notify) {
            return epoc::error_none;
        }

        reinterpret_cast<epoc::notify_info *>(notify)->complete(epoc::error_cancel);
        eplayer->impl_->clear_notify_done();

        return epoc::error_none;
    }

    BRIDGE_FUNC_DISPATCHER(std::int32_t, eaudio_player_set_repeats, eka2l1::ptr<void> handle, const std::int32_t times, const std::uint32_t silence_interval_micros_low,
        const std::int32_t silence_micros_high) {
        dispatch::dispatcher *dispatcher = sys->get_dispatcher();
        dispatch::dsp_manager &manager = dispatcher->get_dsp_manager();
        dsp_epoc_player *eplayer = manager.get_object<dsp_epoc_player>(handle.ptr_address());

        if (!eplayer) {
            return epoc::error_bad_handle;
        }

        eplayer->stored_repeat_times = times;
        eplayer->stored_trailing_silence_us = silence_interval_micros_low | (static_cast<std::int64_t>(silence_micros_high) << 32);

        if (eplayer->impl_)
            eplayer->impl_->set_repeat(times, eplayer->stored_trailing_silence_us);

        return epoc::error_none;
    }

    BRIDGE_FUNC_DISPATCHER(std::int32_t, eaudio_player_get_dest_sample_rate, eka2l1::ptr<void> handle) {
        dispatch::dispatcher *dispatcher = sys->get_dispatcher();
        dispatch::dsp_manager &manager = dispatcher->get_dsp_manager();
        dsp_epoc_player *eplayer = manager.get_object<dsp_epoc_player>(handle.ptr_address());

        if (!eplayer) {
            return epoc::error_bad_handle;
        }

        if (eplayer->record_clip_) {
            return static_cast<std::int32_t>(eplayer->record_clip_->format().sample_rate);
        }

        if (!eplayer->impl_) {
            return epoc::error_not_ready;
        }

        return static_cast<std::int32_t>(eplayer->impl_->get_dest_freq());
    }

    BRIDGE_FUNC_DISPATCHER(std::int32_t, eaudio_player_set_dest_sample_rate, eka2l1::ptr<void> handle, const std::int32_t sample_rate) {
        dispatch::dispatcher *dispatcher = sys->get_dispatcher();
        dispatch::dsp_manager &manager = dispatcher->get_dsp_manager();
        dsp_epoc_player *eplayer = manager.get_object<dsp_epoc_player>(handle.ptr_address());

        if (!eplayer) {
            return epoc::error_bad_handle;
        }

        if (eplayer->record_clip_) {
            return eplayer->record_clip_->set_sample_rate(sample_rate) ? epoc::error_none : epoc::error_not_supported;
        }

        if (!eplayer->impl_) {
            return epoc::error_not_ready;
        }

        // Keeping the current format needs no encoder.
        if (static_cast<std::uint32_t>(sample_rate) == eplayer->impl_->get_dest_freq()) {
            return epoc::error_none;
        }

        if (!eplayer->impl_->set_dest_freq(sample_rate)) {
            return epoc::error_argument;
        }

        return epoc::error_none;
    }

    BRIDGE_FUNC_DISPATCHER(std::int32_t, eaudio_player_get_dest_channel_count, eka2l1::ptr<void> handle) {
        dispatch::dispatcher *dispatcher = sys->get_dispatcher();
        dispatch::dsp_manager &manager = dispatcher->get_dsp_manager();
        dsp_epoc_player *eplayer = manager.get_object<dsp_epoc_player>(handle.ptr_address());

        if (!eplayer) {
            return epoc::error_bad_handle;
        }

        if (eplayer->record_clip_) {
            return static_cast<std::int32_t>(eplayer->record_clip_->format().channels);
        }

        if (!eplayer->impl_) {
            return epoc::error_not_ready;
        }

        return static_cast<std::int32_t>(eplayer->impl_->get_dest_channel_count());
    }

    BRIDGE_FUNC_DISPATCHER(std::int32_t, eaudio_player_set_dest_channel_count, eka2l1::ptr<void> handle, const std::int32_t channel_count) {
        dispatch::dispatcher *dispatcher = sys->get_dispatcher();
        dispatch::dsp_manager &manager = dispatcher->get_dsp_manager();
        dsp_epoc_player *eplayer = manager.get_object<dsp_epoc_player>(handle.ptr_address());

        if (!eplayer) {
            return epoc::error_bad_handle;
        }

        if (eplayer->record_clip_) {
            return eplayer->record_clip_->set_channel_count(channel_count) ? epoc::error_none : epoc::error_not_supported;
        }

        if (!eplayer->impl_) {
            return epoc::error_not_ready;
        }

        if (static_cast<std::uint32_t>(channel_count) == eplayer->impl_->get_dest_channel_count()) {
            return epoc::error_none;
        }

        if (!eplayer->impl_->set_dest_channel_count(channel_count)) {
            return epoc::error_argument;
        }

        return epoc::error_none;
    }

    BRIDGE_FUNC_DISPATCHER(std::int32_t, eaudio_player_get_dest_encoding, eka2l1::ptr<void> handle, std::uint32_t *encoding) {
        dispatch::dispatcher *dispatcher = sys->get_dispatcher();
        dispatch::dsp_manager &manager = dispatcher->get_dsp_manager();
        dsp_epoc_player *eplayer = manager.get_object<dsp_epoc_player>(handle.ptr_address());

        if (!eplayer) {
            return epoc::error_bad_handle;
        }

        if (!encoding) {
            return epoc::error_argument;
        }

        if (eplayer->record_clip_) {
            *encoding = eplayer->record_clip_->codec_four_cc();
        } else if (eplayer->impl_) {
            *encoding = eplayer->impl_->get_dest_encoding();
        } else {
            return epoc::error_not_ready;
        }

        return epoc::error_none;
    }

    BRIDGE_FUNC_DISPATCHER(std::int32_t, eaudio_player_set_dest_encoding, eka2l1::ptr<void> handle, const std::uint32_t encoding) {
        dispatch::dispatcher *dispatcher = sys->get_dispatcher();
        dispatch::dsp_manager &manager = dispatcher->get_dsp_manager();
        dsp_epoc_player *eplayer = manager.get_object<dsp_epoc_player>(handle.ptr_address());

        if (!eplayer) {
            return epoc::error_bad_handle;
        }

        // A recorder's data type follows from the clip format.
        if (eplayer->record_clip_) {
            return (encoding == eplayer->record_clip_->codec_four_cc()) ? epoc::error_none : epoc::error_not_supported;
        }

        if (!eplayer->impl_) {
            return epoc::error_not_ready;
        }

        if (!eplayer->impl_->set_dest_encoding(encoding)) {
            return epoc::error_argument;
        }

        return epoc::error_none;
    }

    BRIDGE_FUNC_DISPATCHER(std::int32_t, eaudio_player_set_dest_container_format, eka2l1::ptr<void> handle, const std::uint32_t container_format) {
        dispatch::dispatcher *dispatcher = sys->get_dispatcher();
        dispatch::dsp_manager &manager = dispatcher->get_dsp_manager();
        dsp_epoc_player *eplayer = manager.get_object<dsp_epoc_player>(handle.ptr_address());

        if (!eplayer) {
            return epoc::error_bad_handle;
        }

        if (eplayer->impl_) {
            eplayer->impl_->set_dest_container_format(container_format);
        }
        return epoc::error_none;
    }

    BRIDGE_FUNC_DISPATCHER(std::int32_t, eaudio_player_open_record_clip, eka2l1::ptr<void> handle, const std::uint16_t *url,
        const std::uint32_t url_length) {
        dispatch::dispatcher *dispatcher = sys->get_dispatcher();
        dispatch::dsp_manager &manager = dispatcher->get_dsp_manager();
        dsp_epoc_player *eplayer = manager.get_object<dsp_epoc_player>(handle.ptr_address());

        if (!eplayer) {
            return epoc::error_bad_handle;
        }

        if (!url || (url_length == 0)) {
            return epoc::error_argument;
        }

        if (eplayer->is_recording()) {
            return epoc::error_in_use;
        }

        const auto file_path = resolve_audio_file(sys, url, url_length);
        if (!file_path) return epoc::error_not_found;
        if (!eplayer->open_record_clip(*file_path)) {
            return epoc::error_not_supported;
        }

        return epoc::error_none;
    }

    BRIDGE_FUNC_DISPATCHER(std::int32_t, eaudio_player_get_dest_bit_rate, eka2l1::ptr<void> handle) {
        dispatch::dispatcher *dispatcher = sys->get_dispatcher();
        dispatch::dsp_manager &manager = dispatcher->get_dsp_manager();
        dsp_epoc_player *eplayer = manager.get_object<dsp_epoc_player>(handle.ptr_address());

        if (!eplayer) {
            return epoc::error_bad_handle;
        }

        if (!eplayer->record_clip_) {
            return epoc::error_not_ready;
        }

        return static_cast<std::int32_t>(eplayer->record_clip_->format().bit_rate);
    }

    BRIDGE_FUNC_DISPATCHER(std::int32_t, eaudio_player_set_dest_bit_rate, eka2l1::ptr<void> handle, const std::uint32_t bit_rate) {
        dispatch::dispatcher *dispatcher = sys->get_dispatcher();
        dispatch::dsp_manager &manager = dispatcher->get_dsp_manager();
        dsp_epoc_player *eplayer = manager.get_object<dsp_epoc_player>(handle.ptr_address());

        if (!eplayer) {
            return epoc::error_bad_handle;
        }

        if (!eplayer->record_clip_) {
            return epoc::error_not_ready;
        }

        if (eplayer->is_recording()) {
            return epoc::error_in_use;
        }

        return eplayer->record_clip_->set_bit_rate(bit_rate) ? epoc::error_none : epoc::error_not_supported;
    }

    enum dest_value_kind {
        DEST_VALUE_SAMPLE_RATE = 0,
        DEST_VALUE_CHANNEL_COUNT = 1,
        DEST_VALUE_BIT_RATE = 2,
        DEST_VALUE_DATA_TYPE = 3
    };

    // Fills up to max_count values and returns how many there are in total.
    BRIDGE_FUNC_DISPATCHER(std::int32_t, eaudio_player_get_supported_dest_values, eka2l1::ptr<void> handle, const std::int32_t kind,
        std::uint32_t *values, const std::int32_t max_count) {
        dispatch::dispatcher *dispatcher = sys->get_dispatcher();
        dispatch::dsp_manager &manager = dispatcher->get_dsp_manager();
        dsp_epoc_player *eplayer = manager.get_object<dsp_epoc_player>(handle.ptr_address());

        if (!eplayer) {
            return epoc::error_bad_handle;
        }

        if (!eplayer->record_clip_) {
            return epoc::error_not_ready;
        }

        if ((max_count < 0) || (!values && (max_count != 0))) {
            return epoc::error_argument;
        }

        std::vector<std::uint32_t> supported;

        switch (kind) {
        case DEST_VALUE_SAMPLE_RATE:
            supported = eplayer->record_clip_->supported_sample_rates();
            break;

        case DEST_VALUE_CHANNEL_COUNT:
            supported = eplayer->record_clip_->supported_channel_counts();
            break;

        case DEST_VALUE_BIT_RATE:
            supported = eplayer->record_clip_->supported_bit_rates();
            break;

        case DEST_VALUE_DATA_TYPE:
            supported = { eplayer->record_clip_->codec_four_cc() };
            break;

        default:
            return epoc::error_argument;
        }

        const std::size_t copied = std::min<std::size_t>(supported.size(), static_cast<std::size_t>(max_count));
        std::copy(supported.begin(), supported.begin() + copied, values);

        return static_cast<std::int32_t>(supported.size());
    }

    BRIDGE_FUNC_DISPATCHER(std::int32_t, eaudio_player_set_position, eka2l1::ptr<void> handle, std::uint64_t pos_in_micros) {
        dispatch::dispatcher *dispatcher = sys->get_dispatcher();
        dispatch::dsp_manager &manager = dispatcher->get_dsp_manager();
        dsp_epoc_player *eplayer = manager.get_object<dsp_epoc_player>(handle.ptr_address());

        if (!eplayer) {
            return epoc::error_bad_handle;
        }

        if (eplayer->impl_)
            eplayer->impl_->set_position(pos_in_micros);

        return epoc::error_none;
    }

    BRIDGE_FUNC_DISPATCHER(std::int32_t, eaudio_player_get_position, eka2l1::ptr<void> handle, std::uint64_t *pos_get) {
        dispatch::dispatcher *dispatcher = sys->get_dispatcher();
        dispatch::dsp_manager &manager = dispatcher->get_dsp_manager();
        dsp_epoc_player *eplayer = manager.get_object<dsp_epoc_player>(handle.ptr_address());

        if (!eplayer) {
            return epoc::error_bad_handle;
        }

        if (!pos_get) {
            return epoc::error_argument;
        }

        if (eplayer->is_recording()) {
            eplayer->flush_recording();
            *pos_get = eplayer->recorded_duration_us();
        } else {
            *pos_get = eplayer->impl_ ? eplayer->impl_->position() : 0;
        }

        // On a device this is a round trip to the MMF controller. Answering a tight poll instantly
        // lets Qt spin its event loop fast enough for its 8-bit iteration count to strand timers.
        static constexpr std::uint64_t MIN_POSITION_POLL_INTERVAL_US = 2000;

        const std::uint64_t now = sys->get_ntimer()->microseconds();
        const std::uint64_t next_poll = eplayer->last_position_query_us_ + MIN_POSITION_POLL_INTERVAL_US;

        // The clock goes back when a saved state is loaded
        if ((eplayer->last_position_query_us_ != 0) && (now < next_poll)
            && (next_poll - now <= MIN_POSITION_POLL_INTERVAL_US * 2)) {
            sys->get_kernel_system()->crr_thread()->sleep(static_cast<std::uint32_t>(next_poll - now));
            eplayer->last_position_query_us_ = next_poll;
        } else {
            eplayer->last_position_query_us_ = now;
        }
        return epoc::error_none;
    }

    eka2l1::ptr<void> eaudio_dsp_stream_create_impl(system *sys, bool in_stream) {
        dispatch::dispatcher *dispatcher = sys->get_dispatcher();
        drivers::audio_driver *aud_driver = sys->get_audio_driver();

        auto ll_stream = in_stream ? drivers::new_dsp_in_stream(aud_driver, drivers::dsp_stream_backend_ffmpeg)
            : drivers::new_dsp_out_stream(aud_driver, drivers::dsp_stream_backend_ffmpeg);

        if (!ll_stream) {
            LOG_ERROR(HLE_AUD, "Unable to create new DSP out stream!");
            return 0;
        }

        dispatch::dsp_manager &manager = dispatcher->get_dsp_manager();
        std::unique_ptr<dsp_medium> stream_new = std::make_unique<dsp_epoc_stream>(ll_stream, &manager);

        dsp_epoc_stream *stream_org_new = reinterpret_cast<dsp_epoc_stream *>(stream_new.get());

        kernel_system *kern = sys->get_kernel_system();

        kernel::process *owner_pr = kern->crr_process();
        if (owner_pr) {
            stream_new->owner_process_id(owner_pr->unique_id());
        }

        // Registered after the stream is in the manager so the callback can name it by handle.
        // Nothing can fire it in between: the stream has not been started yet.
        const std::uint32_t stream_handle = manager.add_object(stream_new);

        stream_org_new->ll_stream_->register_callback(
            drivers::dsp_stream_notification_more_buffer, [kern, dispatcher, stream_handle](void *userdata) {
                dsp_epoc_stream *epoc_stream = reinterpret_cast<dsp_epoc_stream *>(userdata);

                // The buffer-ready callback runs on the audio backend's render thread, which must
                // never block on the kernel lock (see eaudio_player_notify_any_done for the
                // deadlock this avoids). Hand the notification to the emulation thread instead of
                // dropping it: the driver would only retry one hardware buffer later, and a title
                // that streams small buffers - Asphalt 2 writes 32ms at a time - runs its ring
                // buffer dry after a couple of missed turns, which is heard as stuttering audio.
                if (!kern->try_lock()) {
                    dispatcher->defer_stream_buffer_notify(stream_handle);
                    return true;
                }

                {
                    const std::lock_guard<std::mutex> guard(epoc_stream->lock_);
                    complete_audio_notify_if_alive_locked(kern, epoc_stream->copied_info_);
                }

                kern->unlock();
                return true;
            },
            stream_org_new);

        return stream_handle;
    }

    // DSP streams
    BRIDGE_FUNC_DISPATCHER(eka2l1::ptr<void>, eaudio_dsp_out_stream_create, void *) {
        return eaudio_dsp_stream_create_impl(sys, false);
    }

    BRIDGE_FUNC_DISPATCHER(eka2l1::ptr<void>, eaudio_dsp_in_stream_create, void *) {
        return eaudio_dsp_stream_create_impl(sys, true);
    }

    BRIDGE_FUNC_DISPATCHER(std::int32_t, eaudio_dsp_stream_destroy, eka2l1::ptr<void> handle) {
        dispatch::dispatcher *dispatcher = sys->get_dispatcher();
        dispatch::dsp_manager &manager = dispatcher->get_dsp_manager();
        dsp_epoc_stream *stream = manager.get_object<dsp_epoc_stream>(handle.ptr_address());

        if (!stream) {
            return epoc::error_bad_handle;
        }

        if (stream->ll_stream_->is_playing() || stream->ll_stream_->is_recording()) {
            stream->ll_stream_->stop();
            manager.audio_renderer_semaphore()->release(stream);
        }

        manager.remove_object(handle.ptr_address());
        return epoc::error_none;
    }

    BRIDGE_FUNC_DISPATCHER(std::int32_t, eaudio_dsp_stream_set_properties, eka2l1::ptr<void> handle, const std::uint32_t freq, const std::uint32_t channels) {
        dispatch::dispatcher *dispatcher = sys->get_dispatcher();
        dispatch::dsp_manager &manager = dispatcher->get_dsp_manager();
        dsp_epoc_stream *stream = manager.get_object<dsp_epoc_stream>(handle.ptr_address());

        if (!stream) {
            return epoc::error_bad_handle;
        }

        if (!stream->ll_stream_->set_properties(freq, channels)) {
            return epoc::error_not_supported;
        }

        return epoc::error_none;
    }

    BRIDGE_FUNC_DISPATCHER(std::int32_t, eaudio_dsp_stream_start, eka2l1::ptr<void> handle) {
        dispatch::dispatcher *dispatcher = sys->get_dispatcher();
        dispatch::dsp_manager &manager = dispatcher->get_dsp_manager();
        dsp_epoc_stream *stream = manager.get_object<dsp_epoc_stream>(handle.ptr_address());

        if (!stream) {
            return epoc::error_bad_handle;
        }

        if (!stream->ll_stream_->start()) {
            return epoc::error_general;
        }

        manager.audio_renderer_semaphore()->acquire(stream);
        return epoc::error_none;
    }

    BRIDGE_FUNC_DISPATCHER(std::int32_t, eaudio_dsp_stream_stop, eka2l1::ptr<void> handle) {
        dispatch::dispatcher *dispatcher = sys->get_dispatcher();
        dispatch::dsp_manager &manager = dispatcher->get_dsp_manager();
        dsp_epoc_stream *stream = manager.get_object<dsp_epoc_stream>(handle.ptr_address());

        if (!stream) {
            return epoc::error_bad_handle;
        }

        if (!stream->ll_stream_->stop()) {
            return epoc::error_general;
        }

        manager.audio_renderer_semaphore()->release(stream);

        // Preserve the input-stream completion selector. Output streams choose
        // legacy MDA or MMF callback semantics in their guest factory instead.
        return (sys->get_symbian_version_use() <= epocver::epoc6) ? 1 : epoc::error_none;
    }

    BRIDGE_FUNC_DISPATCHER(std::int32_t, eaudio_dsp_out_stream_write, eka2l1::ptr<void> handle, const std::uint8_t *data, const std::uint32_t data_size) {
        dispatch::dispatcher *dispatcher = sys->get_dispatcher();
        dispatch::dsp_manager &manager = dispatcher->get_dsp_manager();
        dsp_epoc_stream *stream = manager.get_object<dsp_epoc_stream>(handle.ptr_address());

        if (!stream) {
            return epoc::error_bad_handle;
        }

        drivers::dsp_output_stream &out_stream = static_cast<drivers::dsp_output_stream &>(*stream->ll_stream_);

        if (!out_stream.write(data, data_size)) {
            return epoc::error_not_ready;
        }

        return epoc::error_none;
    }

    BRIDGE_FUNC_DISPATCHER(std::int32_t, eaudio_dsp_stream_notify_buffer_ready, eka2l1::ptr<void> handle, eka2l1::ptr<epoc::request_status> req) {
        dispatch::dispatcher *dispatcher = sys->get_dispatcher();
        dispatch::dsp_manager &manager = dispatcher->get_dsp_manager();
        dsp_epoc_stream *stream = manager.get_object<dsp_epoc_stream>(handle.ptr_address());

        if (!stream) {
            return epoc::error_bad_handle;
        }

        const std::lock_guard<std::mutex> guard(stream->lock_);

        stream->copied_info_ = epoc::notify_info{ req, sys->get_kernel_system()->crr_thread() };
        return epoc::error_none;
    }

    BRIDGE_FUNC_DISPATCHER(std::int32_t, eaudio_dsp_stream_notify_buffer_ready_cancel, eka2l1::ptr<void> handle) {
        dispatch::dispatcher *dispatcher = sys->get_dispatcher();
        dispatch::dsp_manager &manager = dispatcher->get_dsp_manager();
        dsp_epoc_stream *stream = manager.get_object<dsp_epoc_stream>(handle.ptr_address());

        if (!stream) {
            return epoc::error_bad_handle;
        }

        const std::lock_guard<std::mutex> guard(stream->lock_);

        stream->copied_info_.complete(epoc::error_cancel);
        return epoc::error_none;
    }

    BRIDGE_FUNC_DISPATCHER(std::int32_t, eaudio_dsp_out_stream_max_volume, eka2l1::ptr<void> handle) {
        dispatch::dispatcher *dispatcher = sys->get_dispatcher();
        dispatch::dsp_manager &manager = dispatcher->get_dsp_manager();
        dsp_epoc_stream *stream = manager.get_object<dsp_epoc_stream>(handle.ptr_address());

        if (!stream) {
            return epoc::error_bad_handle;
        }

        return static_cast<std::int32_t>(stream->max_volume());
    }

    BRIDGE_FUNC_DISPATCHER(std::int32_t, eaudio_dsp_out_stream_volume, eka2l1::ptr<void> handle) {
        dispatch::dispatcher *dispatcher = sys->get_dispatcher();
        dispatch::dsp_manager &manager = dispatcher->get_dsp_manager();
        dsp_epoc_stream *stream = manager.get_object<dsp_epoc_stream>(handle.ptr_address());

        if (!stream) {
            return epoc::error_bad_handle;
        }

        return static_cast<std::int32_t>(stream->volume());
    }

    BRIDGE_FUNC_DISPATCHER(std::int32_t, eaudio_dsp_out_stream_set_volume, eka2l1::ptr<void> handle, std::uint32_t vol) {
        dispatch::dispatcher *dispatcher = sys->get_dispatcher();
        dispatch::dsp_manager &manager = dispatcher->get_dsp_manager();
        dsp_epoc_stream *stream = manager.get_object<dsp_epoc_stream>(handle.ptr_address());

        if (!stream) {
            return epoc::error_bad_handle;
        }

        if (vol > stream->max_volume()) {
            return epoc::error_argument;
        }

        stream->volume(vol);
        return epoc::error_none;
    }

    BRIDGE_FUNC_DISPATCHER(std::int32_t, eaudio_dsp_stream_bytes_rendered, eka2l1::ptr<void> handle, std::uint64_t *bytes) {
        dispatch::dispatcher *dispatcher = sys->get_dispatcher();
        dispatch::dsp_manager &manager = dispatcher->get_dsp_manager();
        dsp_epoc_stream *stream = manager.get_object<dsp_epoc_stream>(handle.ptr_address());

        if (!stream) {
            return epoc::error_bad_handle;
        }

        *bytes = stream->ll_stream_->bytes_rendered();
        return epoc::error_none;
    }

    BRIDGE_FUNC_DISPATCHER(std::int32_t, eaudio_dsp_stream_position, eka2l1::ptr<void> handle, std::uint64_t *the_time) {
        dispatch::dispatcher *dispatcher = sys->get_dispatcher();
        dispatch::dsp_manager &manager = dispatcher->get_dsp_manager();
        dsp_epoc_stream *stream = manager.get_object<dsp_epoc_stream>(handle.ptr_address());

        if (!stream) {
            return epoc::error_bad_handle;
        }

        kernel_system *kern = sys->get_kernel_system();

        if (kern->is_eka1()) {
            // Simulate IPC latency
            std::this_thread::sleep_for(1us);
        }

        // Well weird enough this position is calculated from the total sample copied
        // This is related to THPS. Where it checks for the duration when the buffer has just been copied.
        // If the duration played drains the buffer, only at that time it starts to supply more audio data.
        *the_time = stream->ll_stream_->real_time_position();
        return epoc::error_none;
    }

    BRIDGE_FUNC_DISPATCHER(std::int32_t, eaudio_dsp_stream_reset_stat, eka2l1::ptr<void> handle) {
        dispatch::dispatcher *dispatcher = sys->get_dispatcher();
        dispatch::dsp_manager &manager = dispatcher->get_dsp_manager();
        dsp_epoc_stream *stream = manager.get_object<dsp_epoc_stream>(handle.ptr_address());

        if (!stream) {
            return epoc::error_bad_handle;
        }

        stream->ll_stream_->reset_stat();
        return epoc::error_none;
    }
    
    BRIDGE_FUNC_DISPATCHER(std::int32_t, eaudio_dsp_stream_set_format, eka2l1::ptr<void> handle, const std::int32_t four_cc) {
        dispatch::dispatcher *dispatcher = sys->get_dispatcher();
        dispatch::dsp_manager &manager = dispatcher->get_dsp_manager();
        dsp_epoc_stream *stream = manager.get_object<dsp_epoc_stream>(handle.ptr_address());

        if (!stream) {
            return epoc::error_bad_handle;
        }

        if (!stream->ll_stream_->format(four_cc)) {
            return epoc::error_not_supported;
        }

        return epoc::error_none;
    }
    
    BRIDGE_FUNC_DISPATCHER(std::int32_t, eaudio_dsp_stream_get_format, eka2l1::ptr<void> handle, std::int32_t *four_cc_val) {
        dispatch::dispatcher *dispatcher = sys->get_dispatcher();
        dispatch::dsp_manager &manager = dispatcher->get_dsp_manager();
        dsp_epoc_stream *stream = manager.get_object<dsp_epoc_stream>(handle.ptr_address());

        if (!stream) {
            return epoc::error_bad_handle;
        }

        if (!four_cc_val) {
            return epoc::error_argument;
        }

        *four_cc_val = static_cast<std::int32_t>(stream->ll_stream_->format());
        return epoc::error_none;
    }

    BRIDGE_FUNC_DISPATCHER(std::int32_t, eaudio_dsp_out_stream_set_balance, eka2l1::ptr<void> handle, std::uint32_t balance) {
        dispatch::dispatcher *dispatcher = sys->get_dispatcher();
        dispatch::dsp_manager &manager = dispatcher->get_dsp_manager();
        dsp_epoc_stream *stream = manager.get_object<dsp_epoc_stream>(handle.ptr_address());

        if (!stream) {
            return epoc::error_bad_handle;
        }

        // Stub for now
        // TODO: Implement
        return epoc::error_none;
    }

    dsp_epoc_tone::dsp_epoc_tone(dsp_manager *manager)
        : dsp_medium(manager, DSP_MEDIUM_TYPE_EPOC_TONE) {
    }

    dsp_epoc_tone::~dsp_epoc_tone() {
        stop();
    }

    void dsp_epoc_tone::play(drivers::audio_driver *driver) {
        stop();

        if (!driver || !driver->native_sample_rate()) {
            return;
        }

        const std::uint32_t sample_rate = driver->native_sample_rate();
        generator_ = std::make_unique<tone_generator>(program_, sample_rate, repeats_, trailing_silence_us_);

        tone_generator *generator = generator_.get();
        stream_ = driver->new_output_stream(sample_rate, 1, [generator](std::int16_t *samples, std::size_t frames) {
            return generator->generate(samples, frames);
        });

        if (stream_) {
            stream_->set_volume(static_cast<float>(volume()) / static_cast<float>(max_volume()));
        }

        if (!stream_ || !stream_->start()) {
            LOG_ERROR(HLE_AUD, "Unable to start the audio output stream for a tone");

            stream_.reset();
            generator_.reset();
        }
    }

    void dsp_epoc_tone::stop() {
        if (stream_) {
            stream_->stop();
            stream_.reset();
        }

        generator_.reset();
    }

    void dsp_epoc_tone::save_state(dsp_medium_state &state) {
        state.volume_ = volume();
        state.playing_ = (stream_ != nullptr);
        state.notify_ = done_info_;
        state.program_ = program_;
        state.tone_repeats_ = repeats_;
        state.tone_trailing_silence_us_ = trailing_silence_us_;
        state.dtmf_tone_on_us_ = dtmf_tone_on_us_;
        state.dtmf_tone_off_us_ = dtmf_tone_off_us_;
        state.dtmf_pause_us_ = dtmf_pause_us_;
        state.play_generation_ = play_generation_;
    }

    void dsp_epoc_tone::restore_state(const dsp_medium_state &state, drivers::audio_driver *driver) {
        // A tone is too short to resume halfway; its completion is a timing event
        if (!state.playing_ || (state.play_generation_ != play_generation_)) {
            stop();
        }

        volume(state.volume_);

        done_info_ = state.notify_;
        program_ = state.program_;
        repeats_ = state.tone_repeats_;
        trailing_silence_us_ = state.tone_trailing_silence_us_;
        dtmf_tone_on_us_ = state.dtmf_tone_on_us_;
        dtmf_tone_off_us_ = state.dtmf_tone_off_us_;
        dtmf_pause_us_ = state.dtmf_pause_us_;
        play_generation_ = state.play_generation_;
    }

    void dsp_epoc_tone::retire() {
        done_info_ = epoc::notify_info{};
        stop();
    }

    void dsp_epoc_tone::volume(const std::uint32_t volume) {
        logical_volume_ = volume;

        if (stream_) {
            stream_->set_volume(static_cast<float>(volume) / static_cast<float>(max_volume()));
        }
    }

    static dsp_epoc_tone *get_tone(system *sys, const std::uint32_t handle) {
        return sys->get_dispatcher()->get_dsp_manager().get_object<dsp_epoc_tone>(handle);
    }

    static void complete_tone(system *sys, dsp_epoc_tone *tone, const int code) {
        if (!tone->done_info_.empty() && sys->get_kernel_system()->is_thread_alive(tone->done_info_.requester)) {
            tone->done_info_.complete(code);
        }

        tone->done_info_ = epoc::notify_info();
    }

    static std::uint64_t make_tone_done_userdata(const std::uint32_t handle, const std::uint32_t generation) {
        return handle | (static_cast<std::uint64_t>(generation) << 32);
    }

    // Completion follows the emulator clock rather than the host stream, so it does not depend on
    // the audio backend being present or on its latency.
    static int get_tone_done_event(system *sys) {
        ntimer *timing = sys->get_ntimer();
        int event = timing->get_register_event("ToneDoneEvent");

        if (event == -1) {
            event = timing->register_event("ToneDoneEvent", [sys](const std::uint64_t userdata, const int) {
                kernel_system *kern = sys->get_kernel_system();
                kern->lock();

                // The tone may have been stopped, replayed or destroyed while this event was in flight.
                dsp_epoc_tone *tone = get_tone(sys, static_cast<std::uint32_t>(userdata));
                if (tone && (tone->play_generation_ == static_cast<std::uint32_t>(userdata >> 32))) {
                    complete_tone(sys, tone, epoc::error_none);
                }

                kern->unlock();
            }, true);
        }

        return event;
    }

    static void cancel_tone_done(system *sys, const std::uint32_t handle, dsp_epoc_tone *tone) {
        sys->get_ntimer()->unschedule_event(get_tone_done_event(sys), make_tone_done_userdata(handle, tone->play_generation_));
        tone->play_generation_++;
    }

    BRIDGE_FUNC_DISPATCHER(eka2l1::ptr<void>, etone_player_inst) {
        dispatch::dsp_manager &manager = sys->get_dispatcher()->get_dsp_manager();
        std::unique_ptr<dsp_medium> tone = std::make_unique<dsp_epoc_tone>(&manager);

        kernel::process *pr = sys->get_kernel_system()->crr_process();
        if (pr) {
            tone->owner_process_id(pr->unique_id());
        }

        return manager.add_object(tone);
    }

    BRIDGE_FUNC_DISPATCHER(std::int32_t, etone_player_destroy, eka2l1::ptr<void> handle) {
        dsp_epoc_tone *tone = get_tone(sys, handle.ptr_address());
        if (!tone) {
            return epoc::error_bad_handle;
        }

        cancel_tone_done(sys, handle.ptr_address(), tone);

        if (!sys->get_dispatcher()->get_dsp_manager().remove_object(handle.ptr_address())) {
            return epoc::error_general;
        }

        return epoc::error_none;
    }

    BRIDGE_FUNC_DISPATCHER(std::int32_t, etone_player_notify_any_done, eka2l1::ptr<void> handle, eka2l1::ptr<epoc::request_status> sts) {
        dsp_epoc_tone *tone = get_tone(sys, handle.ptr_address());
        if (!tone) {
            return epoc::error_bad_handle;
        }

        tone->done_info_.requester = sys->get_kernel_system()->crr_thread();
        tone->done_info_.sts = sts;

        return epoc::error_none;
    }

    BRIDGE_FUNC_DISPATCHER(std::int32_t, etone_player_get_fixed_sequence_count, eka2l1::ptr<void> handle) {
        return get_tone(sys, handle.ptr_address()) ? 0 : epoc::error_bad_handle;
    }

    BRIDGE_FUNC_DISPATCHER(std::int32_t, etone_player_set_volume, eka2l1::ptr<void> handle, const std::int32_t volume) {
        dsp_epoc_tone *tone = get_tone(sys, handle.ptr_address());
        if (!tone) {
            return epoc::error_bad_handle;
        }

        // DevSound clamps the volume to its range rather than rejecting it.
        tone->volume(static_cast<std::uint32_t>(std::clamp<std::int32_t>(volume, 0, tone->max_volume())));
        return epoc::error_none;
    }

    BRIDGE_FUNC_DISPATCHER(std::int32_t, etone_player_get_volume, eka2l1::ptr<void> handle) {
        dsp_epoc_tone *tone = get_tone(sys, handle.ptr_address());
        return tone ? static_cast<std::int32_t>(tone->volume()) : epoc::error_bad_handle;
    }

    BRIDGE_FUNC_DISPATCHER(std::int32_t, etone_player_max_volume, eka2l1::ptr<void> handle) {
        dsp_epoc_tone *tone = get_tone(sys, handle.ptr_address());
        return tone ? static_cast<std::int32_t>(tone->max_volume()) : epoc::error_bad_handle;
    }

    BRIDGE_FUNC_DISPATCHER(std::int32_t, etone_player_set_repeats, eka2l1::ptr<void> handle, const std::int32_t times,
        const std::uint32_t silence_micros_low, const std::int32_t silence_micros_high) {
        dsp_epoc_tone *tone = get_tone(sys, handle.ptr_address());
        if (!tone) {
            return epoc::error_bad_handle;
        }

        const std::int64_t silence_us = silence_micros_low | (static_cast<std::int64_t>(silence_micros_high) << 32);

        tone->repeats_ = times;
        tone->trailing_silence_us_ = static_cast<std::uint64_t>(std::max<std::int64_t>(silence_us, 0));

        return epoc::error_none;
    }

    static void set_tone_sequence(dsp_epoc_tone *tone, const std::uint8_t *data, const std::size_t size) {
        if (!parse_nokia_tone_sequence(data, size, tone->program_)
            && !parse_smart_messaging_ringtone(data, size, tone->program_)) {
            // Kept playable for the guest's sake: it completes at once, silently.
            LOG_WARN(HLE_AUD, "Tone sequence format not supported ({} bytes), it will play as silence", size);
            tone->program_.clear();
        }
    }

    BRIDGE_FUNC_DISPATCHER(std::int32_t, etone_player_set_buffer_sequence, eka2l1::ptr<void> handle, epoc::desc8 *sequence) {
        dsp_epoc_tone *tone = get_tone(sys, handle.ptr_address());
        if (!tone) {
            return epoc::error_bad_handle;
        }

        if (!sequence) {
            return epoc::error_argument;
        }

        const std::string data = sequence->to_std_string(sys->get_kernel_system()->crr_process());
        set_tone_sequence(tone, reinterpret_cast<const std::uint8_t *>(data.data()), data.size());

        return epoc::error_none;
    }

    BRIDGE_FUNC_DISPATCHER(std::int32_t, etone_player_set_file_sequence, eka2l1::ptr<void> handle, epoc::desc16 *filename) {
        dsp_epoc_tone *tone = get_tone(sys, handle.ptr_address());
        if (!tone) {
            return epoc::error_bad_handle;
        }

        if (!filename) {
            return epoc::error_argument;
        }

        const std::u16string path = filename->to_std_string(sys->get_kernel_system()->crr_process());
        symfile file = sys->get_io_system()->open_file(eka2l1::guest_path{path}, READ_MODE | BIN_MODE);

        if (!file) {
            return epoc::error_not_found;
        }

        std::vector<std::uint8_t> data(static_cast<std::size_t>(file->size()));
        const std::size_t read = data.empty() ? 0 : file->read_file(data.data(), 1, static_cast<std::uint32_t>(data.size()));
        file->close();

        if (read != data.size()) {
            return epoc::error_corrupt;
        }

        set_tone_sequence(tone, data.data(), data.size());
        return epoc::error_none;
    }

    BRIDGE_FUNC_DISPATCHER(std::int32_t, etone_player_set_fixed_sequence, eka2l1::ptr<void> handle, const std::int32_t index) {
        dsp_epoc_tone *tone = get_tone(sys, handle.ptr_address());
        if (!tone) {
            return epoc::error_bad_handle;
        }

        // No fixed sequences are offered (the count is zero); kept playable as silence like an unknown sequence.
        tone->program_.clear();
        return epoc::error_none;
    }

    BRIDGE_FUNC_DISPATCHER(std::int32_t, etone_player_set_single_tone, eka2l1::ptr<void> handle, const std::int32_t frequency,
        const std::uint32_t duration_micros_low, const std::int32_t duration_micros_high) {
        dsp_epoc_tone *tone = get_tone(sys, handle.ptr_address());
        if (!tone) {
            return epoc::error_bad_handle;
        }

        const std::int64_t duration_us = duration_micros_low | (static_cast<std::int64_t>(duration_micros_high) << 32);

        tone->program_ = make_tone_program(static_cast<std::uint32_t>(std::max<std::int32_t>(frequency, 0)), 0,
            static_cast<std::uint64_t>(std::max<std::int64_t>(duration_us, 0)));

        return epoc::error_none;
    }

    BRIDGE_FUNC_DISPATCHER(std::int32_t, etone_player_set_dual_tone, eka2l1::ptr<void> handle, const std::int32_t frequency_one,
        const std::int32_t frequency_two, const std::uint32_t duration_micros_low, const std::int32_t duration_micros_high) {
        dsp_epoc_tone *tone = get_tone(sys, handle.ptr_address());
        if (!tone) {
            return epoc::error_bad_handle;
        }

        const std::int64_t duration_us = duration_micros_low | (static_cast<std::int64_t>(duration_micros_high) << 32);

        tone->program_ = make_tone_program(static_cast<std::uint32_t>(std::max<std::int32_t>(frequency_one, 0)),
            static_cast<std::uint32_t>(std::max<std::int32_t>(frequency_two, 0)),
            static_cast<std::uint64_t>(std::max<std::int64_t>(duration_us, 0)));

        return epoc::error_none;
    }

    BRIDGE_FUNC_DISPATCHER(std::int32_t, etone_player_set_dtmf_string, eka2l1::ptr<void> handle, epoc::desc16 *digits) {
        dsp_epoc_tone *tone = get_tone(sys, handle.ptr_address());
        if (!tone) {
            return epoc::error_bad_handle;
        }

        if (!digits) {
            return epoc::error_argument;
        }

        const std::u16string digit_string = digits->to_std_string(sys->get_kernel_system()->crr_process());

        if (!make_dtmf_tone_program(digit_string, tone->dtmf_tone_on_us_, tone->dtmf_tone_off_us_, tone->dtmf_pause_us_, tone->program_)) {
            return epoc::error_corrupt;
        }

        return epoc::error_none;
    }

    BRIDGE_FUNC_DISPATCHER(std::int32_t, etone_player_set_dtmf_lengths, eka2l1::ptr<void> handle, const std::int32_t tone_on_us,
        const std::int32_t tone_off_us, const std::int32_t pause_us) {
        dsp_epoc_tone *tone = get_tone(sys, handle.ptr_address());
        if (!tone) {
            return epoc::error_bad_handle;
        }

        // Clamped as CMMFDevSoundSvrImp::SetDTMFLengths does; -1 keeps meaning "until stopped".
        tone->dtmf_tone_on_us_ = (tone_on_us < -1) ? 0 : tone_on_us;
        tone->dtmf_tone_off_us_ = static_cast<std::uint32_t>(std::max<std::int32_t>(tone_off_us, 0));
        tone->dtmf_pause_us_ = static_cast<std::uint32_t>(std::max<std::int32_t>(pause_us, 0));

        return epoc::error_none;
    }

    BRIDGE_FUNC_DISPATCHER(std::int32_t, etone_player_set_balance, eka2l1::ptr<void> handle) {
        return get_tone(sys, handle.ptr_address()) ? epoc::error_none : epoc::error_bad_handle;
    }

    BRIDGE_FUNC_DISPATCHER(std::int32_t, etone_player_play, eka2l1::ptr<void> handle) {
        dsp_epoc_tone *tone = get_tone(sys, handle.ptr_address());
        if (!tone) {
            return epoc::error_bad_handle;
        }

        cancel_tone_done(sys, handle.ptr_address(), tone);
        tone->play(sys->get_audio_driver());

        const std::optional<std::uint64_t> duration_us = tone_program_duration_us(tone->program_, tone->repeats_,
            tone->trailing_silence_us_);

        if (duration_us.has_value()) {
            sys->get_ntimer()->schedule_event(static_cast<std::int64_t>(duration_us.value()), get_tone_done_event(sys),
                make_tone_done_userdata(handle.ptr_address(), tone->play_generation_));
        }

        return epoc::error_none;
    }

    BRIDGE_FUNC_DISPATCHER(std::int32_t, etone_player_stop, eka2l1::ptr<void> handle) {
        dsp_epoc_tone *tone = get_tone(sys, handle.ptr_address());
        if (!tone) {
            return epoc::error_bad_handle;
        }

        cancel_tone_done(sys, handle.ptr_address(), tone);
        tone->stop();

        // The guest cancels by waiting on its request, so a pending notification must complete here.
        complete_tone(sys, tone, epoc::error_cancel);
        return epoc::error_none;
    }

    BRIDGE_FUNC_DISPATCHER(std::int32_t, etone_player_get_balance, eka2l1::ptr<void> handle) {
        return get_tone(sys, handle.ptr_address()) ? 0 : epoc::error_bad_handle;
    }

    BRIDGE_FUNC_DISPATCHER(std::int32_t, etone_player_get_fixed_sequence_name) {
        return epoc::error_not_supported;
    }
}
